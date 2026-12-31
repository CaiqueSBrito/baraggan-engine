// Banco de prova do domínio criaturas (nodes/criaturas.* + domains/criaturas.* + Creature + Habitat + Session),
// sem GPU/Vulkan. Recebe um roteiro JSON por stdin e escreve uma lista JSON com o resultado de cada passo em stdout.
#include "../../src/world/vg10.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/actors/actors.hpp"
#include "../../src/actors/creature.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/blueprint/domains/criaturas.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/actors/fallen.hpp"
#include "../../src/actors/habitat.hpp"
#include "../../src/world/navigation.hpp"
#include "../../src/blueprint/nodes/criaturas.hpp"
#include "../../src/blueprint/nodes/tela.hpp"
#include "../../src/render/dust.hpp"
#include "../../src/render/renderer.hpp"
#include "../../src/gameplay/scene_targets.hpp"
#include "../../src/gameplay/session.hpp"
#include "../../src/gameplay/snapshot.hpp"
#include "../../src/world/studio.hpp"
#include "../../src/render/view.hpp"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_timer.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Json = nlohmann::json;
constexpr std::string_view alertClip = "aviso-percepcao-sonda";
struct Playback {
    std::string name;
    glm::vec3 point;
    float volume;
};
bool gCountingAllocs = false;
uint64_t gAllocCount = 0;
venn::Room* gCurrentRoom = nullptr;
int gTreadCount = 0;
std::vector<Playback> gPlayback;
} // namespace

extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) {
    if (gCountingAllocs) ++gAllocCount;
    return __real__Znwm(size);
}
extern "C" Uint64 SDL_GetTicksNS() { return 0; }
extern "C" char* SDL_GetPrefPath(const char*, const char*) { return strdup("/dados/"); }
extern "C" void SDL_free(void* memory) { std::free(memory); }

namespace venn {
struct Renderer::State {
    Room* room = nullptr;
};
Renderer::Renderer(SDL_Window*, std::shared_ptr<GPU>, bool, EditMesh*, const char*, const Actors*, const std::function<void()>&)
    : state(std::make_unique<State>()) {
    state->room = gCurrentRoom;
}
Renderer::~Renderer() = default;
const Room& Renderer::room() const { return *state->room; }
Room& Renderer::world() { return *state->room; }

Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) {}
void Audio::tread(glm::vec3, glm::vec3, float, float) { ++gTreadCount; }
float Audio::seconds(int, std::string_view) const { return 0; }
bool Audio::has(std::string_view name) const { return name == alertClip; }
bool Audio::play(std::string_view name, glm::vec3 point, float volume, float) {
    gPlayback.push_back({std::string(name), point, volume});
    return has(name);
}
bool Audio::ui(std::string_view name, float) { return has(name); }
void Audio::effect(int, glm::vec3, float) {}
int Audio::loop(std::string_view, glm::vec3, bool) { return 0; }
bool Audio::setLoop(int, float, float, glm::vec3) { return false; }
void Audio::stopLoop(int) {}

DeviceKind deviceKind(std::string_view) { return DeviceKind::Television; }
bool Fallen::empty() const { return true; }
nlohmann::json Fallen::save(const OriginFrame&) const { return {}; }
void Fallen::load(const nlohmann::json&, const Room&, const View&) {}
void Fallen::check(const nlohmann::json&, const Room&, const View&) const {}
void Fallen::clear() {}
} // namespace venn

namespace {
using namespace venn;
constexpr float dt = 1.f / 60.f;

glm::vec3 spot(const Json& p) { return {p[0].get<float>(), p[1].get<float>(), p[2].get<float>()}; }
Json list(glm::vec3 p) { return {p.x, p.y, p.z}; }

struct Hands final : Actions {
    std::map<std::string, ActionId, std::less<>> map;
    std::optional<ActionId> find(std::string_view id) const override {
        const auto found = map.find(id);
        return found == map.end() ? std::nullopt : std::optional(found->second);
    }
    bool held(ActionId) const override { return false; }
    ActionId ensure(const std::string& id) {
        const auto found = map.find(id);
        if (found != map.end()) return found->second;
        const auto next = static_cast<ActionId>(map.size() + 1);
        map.emplace(id, next);
        return next;
    }
};

struct Place final : Clock, Screen, Domain {
    double now() const override { return seconds; }
    double start() const override { return 0; }
    double step() const override { return passed_; }
    void notice(std::string_view text, float) override { shown.push_back(std::string(text)); }
    void hint(std::string_view text, std::string_view) override { tip = text; }
    std::string_view key() const override { return "lugar"; }
    void advance(float passed) override { seconds += passed_ = passed; }
    void save(Json& out) const override { out = {{"dica", tip}, {"segundos", seconds}}; }
    void check(const Json& in) const override {
        if (!in.contains("segundos")) throw std::invalid_argument("falta a hora");
    }
    void load(const Json& in) override {
        tip = in.is_null() ? std::string() : in.at("dica").get<std::string>();
        seconds = in.is_null() ? 0.0 : in.at("segundos").get<double>();
    }
    std::string tip;
    double seconds = 0, passed_ = 0;
    Json shown = Json::array();
};

Room buildRoom(bool withObstacle) {
    Room room;
    vg10::layout(room);
    room.doors = 0;
    room.hasNavigation = true;
    const auto solid = [&](float x0, float z0, float x1, float z1, float bottom, float top) {
        room.bodies.push_back({{(x0 + x1) * .5f, (z0 + z1) * .5f}, {(x1 - x0) * .5f, (z1 - z0) * .5f}, {1, 0}, bottom, top});
    };
    // Sala ampla de 16 x 16 m para testes de perseguição, fuga, lançamento e cobertura.
    solid(-8.2f, -8.2f, -8.0f, 8.2f, 0.f, 3.f);
    solid(8.0f, -8.2f, 8.2f, 8.2f, 0.f, 3.f);
    solid(-8.2f, -8.2f, 8.2f, -8.0f, 0.f, 3.f);
    solid(-8.2f, 8.0f, 8.2f, 8.2f, 0.f, 3.f);
    if (withObstacle) {
        // Pilar central pequeno para permitir testar linha de visão e colisão de bote com a casa.
        solid(1.2f, -0.4f, 1.8f, 0.4f, 0.f, 2.5f);
    }
    room.slabs = {{{-8.f, -8.f}, {8.f, 8.f}, -.12f, 0.f}};
    room.zones.push_back({{-8.f, -8.f}, {8.f, 8.f}, 0.f, "Sala"});
    vg10::Points points;
    points.fill({-3.f, -10.f, -2.f});
    vg10::readClues(room,points);
    return room;
}

const char* orderName(Creature::OrderKind k) {
    switch (k) {
    case Creature::OrderKind::Flee: return "fugir";
    case Creature::OrderKind::Investigate: return "investigar";
    case Creature::OrderKind::Return: return "voltar";
    case Creature::OrderKind::Launch: return "lançar";
    default: return "nenhuma";
    }
}

struct Bench {
    explicit Bench(const Json& plan)
        : room(buildRoom(plan.value("obstaculo", false))) {
        gTreadCount = 0;
        gPlayback.clear();
        studio.baseBodies = room.bodies.size();
        studio.models = {{0, 0, {-.4f, 0, -.4f}, {.4f, 1, .4f}}};
        studio.update(room, {}, plan.at("cena"));
        // A planta pode apresentar o mesmo elenco em outra ordem, sem mudar seus IDs.
        if (plan.value("inverter_npcs", false)) std::ranges::reverse(room.npcs);
        view.origin = room.frame;
        acoustics.emplace(room);
        gCurrentRoom = &room;
        renderer.emplace(nullptr, nullptr, false);
        view.eye = spot(plan.value("olho", Json::array({0.f, 1.6f, 0.f})));
        view.forward = glm::normalize(spot(plan.value("olhar", Json::array({0.f, 0.f, 1.f}))));
        view.daylight = {1.f, 0.f, 0.f};
        view.motion.fill({1, 0, 0, 0});
        for (const auto& name : plan.value("acoes", std::vector<std::string>{"usar"})) hands.ensure(name);
        Playable who;
        who.id = plan.value("jogador", "viajante");
        who.name = plan.value("jogador_nome", "Viajante");
        player.emplace(room, view, who, plan.value("citadas", std::vector<std::string>{}));
        const auto* machine = player->blueprintMachine();
        room.controlled = machine ? machine->controlled() : LightMask{};
        scene.targets = &targets;
        scene.actions = &hands;
        scene.clock = &place;
        scene.screen = &place;
        scene.domains = {&place, &targets};
        player->join(&scene);
        targets.open(*player, room, view, [&](std::string_view, glm::vec3, float, float) {});
        acoustics->update(view);
        const std::filesystem::path folder = plan.value("cognicao", std::string{});
        package = folder / "casa.vig";
        const SceneStage stage{scene, *player, *renderer, *acoustics, audio, view, dust, package, targets, nullptr};
        soundsDomain = openSounds(stage);
        scene.domains.push_back(soundsDomain.get());
        if (!folder.empty()) {
            player->bindCognition(folder);
            memoryDomain = openIntelligence(stage);
            scene.domains.push_back(memoryDomain.get());
        }
        if (!plan.value("sem_beasts", false)) {
            beastsDomain = openBeasts(stage);
            scene.domains.push_back(beastsDomain.get());
            targets.add([&](std::vector<Being>& out) {
                if (scene.beasts) beastsBeings(*scene.beasts, out);
            });
        }
    }

    ~Bench() {
        beastsDomain.reset();
        memoryDomain.reset();
        soundsDomain.reset();
        targets.close();
        if (gCurrentRoom == &room) gCurrentRoom = nullptr;
    }

    uint64_t frames(int count) {
        gAllocCount = 0;
        gCountingAllocs = true;
        for (int i = 0; i < count; ++i) {
            place.advance(dt);
            targets.frame(view);
            player->circuits(view, dt);
            soundsDomain->advance(dt);
            if (memoryDomain) memoryDomain->advance(dt);
            if (beastsDomain) beastsDomain->advance(dt);
            player->advance(view, {}, dt, audio);
        }
        gCountingAllocs = false;
        return gAllocCount;
    }

    Json creatureInfo(std::string_view id) {
        if (!scene.beasts) return nullptr;
        Habitat* hab = beastsHabitat(*scene.beasts);
        for (size_t i = 0; i < hab->size(); ++i) {
            if (hab->id(i) != id) continue;
            const Creature& c = hab->creature(i);
            const Species& s = c.species();
            Json lost = Json::array();
            for (size_t p = 0; p < s.parts.size(); ++p)
                if (c.wounds().lost(int(p))) lost.push_back(s.parts[p].id);
            const std::string form = c.form() >= 0 && c.form() < int(s.forms.size()) ? s.forms[c.form()].id : "";
            const std::string exposedPart = c.exposedPart() >= 0 ? s.parts[c.exposedPart()].id : "";
            Json percepts = Json::array(), recollections = Json::array();
            for (const auto& p : c.percepts())
                percepts.push_back({{"sentido", idOf(p.sense)}, {"presenca", p.presence}, {"identificada", p.source() >= 0},
                                    {"ameaca", p.threat}, {"ponto", snapshot::writePoint(view.origin, p.point)}});
            for (const auto& m : c.memory())
                recollections.push_back({{"guarda", idOf(m.keep)}, {"identificada", m.token >= 0},
                                         {"ponto", snapshot::writePoint(view.origin, m.point)}});
            return {
                {"viva", c.alive()},
                {"visivel", c.manifested()},
                {"vida", std::max(0.f, c.wounds().life())},
                {"fazendo", c.activity()},
                {"pes", list(c.feet())},
                {"yaw", c.yaw()},
                {"hospedada", c.hosted()},
                {"escondida", c.hidden()},
                {"parte_exposta", exposedPart},
                {"ordem", orderName(c.activeOrder())},
                {"forma", form},
                {"mutacao", c.mutation()},
                {"mutacao_progresso", c.mutationProgress()},
                {"perdidas", lost},
                {"hospedeiro", hab->host(i)},
                {"decisao_ponto", snapshot::writePoint(view.origin, c.decision().point)},
                {"perceptos", std::move(percepts)},
                {"memoria_perceptiva", std::move(recollections)},
            };
        }
        return nullptr;
    }

    Json perceptionSignals() {
        Json result = Json::array();
        const auto event = eventNamed("criatura.percebeu");
        const auto point = [&](const Target& target) -> Json {
            if (target.kind != Target::Kind::Point) return nullptr;
            return snapshot::writePoint(view.origin, target.point);
        };
        // Consome os sinais crus. A prova do efeito não usa este caminho.
        while (const auto* signal = scene.signals.next()) {
            if (signal->event != event) continue;
            result.push_back({{"sentido", signal->filter}, {"alvo", point(signal->out[1].target)},
                              {"ponto", point(signal->out[3].target)}, {"viu_jogador", signal->out[4].boolean}});
        }
        return result;
    }

    Json play(const std::string& verb, const Json& with) {
        if (verb == "quadros") return frames(with.get<int>());
        if (verb == "alocacoes") return gAllocCount;
        if (verb == "passos_som") return gTreadCount;
        if (verb == "toques") {
            Json result = Json::array();
            for (const auto& played : gPlayback)
                result.push_back({{"som", played.name}, {"ponto", snapshot::writePoint(view.origin, played.point)},
                                  {"volume", played.volume}});
            return result;
        }
        if (verb == "sinais_percepcao") return perceptionSignals();
        if (verb == "ordem_npcs") {
            Json result = Json::array();
            for (const auto& npc : room.npcs) result.push_back(npc.id);
            return result;
        }
        if (verb == "olhar") {
            view.forward = glm::normalize(spot(with));
            targets.frame(view);
            return nullptr;
        }
        if (verb == "olho" || verb == "mover") {
            player->put(view, spot(with));
            targets.frame(view);
            acoustics->update(view);
            return list(player->feet());
        }
        if (verb == "pedir") {
            const std::string action = with.is_string() ? with.get<std::string>() : with.at("acao").get<std::string>();
            const bool early = with.is_object() ? with.value("cedo", false) : false;
            return player->request(hands.ensure(action), early);
        }
        if (verb == "emitir") {
            const std::string nome = with.at("nome").get<std::string>();
            Signal sig;
            sig.event = eventNamed("evento.recebido");
            sig.filter = nome;
            if (with.contains("alvo")) {
                if (with.at("alvo").is_array()) sig.out[0].target = {.kind = Target::Kind::Point, .point = spot(with.at("alvo"))};
                else if (const auto t = targets.named(with.at("alvo").get<std::string>())) sig.out[0].target = *t;
            }
            if (with.contains("valor")) sig.out[1].number = with.at("valor").get<double>();
            return scene.signals.push(sig);
        }
        if (verb == "sinal_criatura") {
            const std::string nome = with.at("o_que").get<std::string>();
            const Target c = *scene.targets->named("criatura/" + with.at("criatura").get<std::string>());
            Signal sig;
            sig.event = eventNamed("criatura.fez");
            sig.filter = nome;
            sig.about = c;
            sig.out[0].target = c;
            sig.out[1].target = c;
            sig.out[2].number = with.value("valor", 0.0);
            const std::string extra = with.value("nome", std::string{});
            sig.out[3].text = extra;
            return scene.signals.push(sig);
        }
        if (verb == "estado") return creatureInfo(with.get<std::string>());
        if (verb == "avisos") return place.shown;
        if (verb == "limpar_avisos") {
            place.shown = Json::array();
            return nullptr;
        }
        if (verb == "dica") return place.tip;
        if (verb == "falha") return player->failure();
        if (verb == "falha_em") {
            const auto& h = player->haltedAt();
            return {{"objeto", h.object}, {"grafo", h.graph}, {"no", h.node}};
        }
        if (verb == "alvos") {
            Json out = Json::array();
            scene.targets->each(with.get<std::string>(), [&](const Target& t) { out.push_back(scene.targets->saved(t)); });
            return out;
        }
        if (verb == "lugar") {
            const auto t = scene.targets->named(with.get<std::string>());
            if (!t) return nullptr;
            const auto p = scene.targets->at(*t);
            return p ? list(*p) : Json(nullptr);
        }
        if (verb == "mostrar") {
            const auto t = scene.targets->named(with[0].get<std::string>());
            if (!t) return "alvo ausente";
            const std::string problem(scene.targets->show(*t, with[1].get<bool>()));
            targets.frame(view);
            return problem;
        }
        if (verb == "salvar") return saveSession(with.get<std::string>(), {*player, view, nullptr});
        if (verb == "carregar") {
            auto result = loadSession(with.get<std::string>(), {*player, view, nullptr});
            if (result.empty()) {
                targets.frame(view);
                acoustics->update(view);
            }
            return result;
        }
        if (verb == "partida") {
            Json out;
            Snapshot::save(out, *player, view);
            return out;
        }
        if (verb == "ferir_direto") {
            const auto id = with[0].get<std::string>();
            const auto partId = with[1].get<std::string>();
            const float amount = with[2].get<float>();
            const auto agent = *fromId<Agent>(with[3].get<std::string>());
            Habitat* hab = beastsHabitat(*scene.beasts);
            for (size_t i = 0; i < hab->size(); ++i) {
                if (hab->id(i) != id) continue;
                auto& c = hab->creature(i);
                int pIdx = -1;
                if (!partId.empty()) {
                    const auto& parts = c.species().parts;
                    const auto it = std::ranges::find(parts, partId, &Species::Part::id);
                    if (it != parts.end()) pIdx = int(it - parts.begin());
                }
                c.hit(pIdx, amount, agent);
                return creatureInfo(id);
            }
            return nullptr;
        }
        if (verb == "mover_npc") {
            const std::string npcId = with[0].get<std::string>();
            const glm::vec3 p = spot(with[1]);
            player->put(npcId, p);
            targets.frame(view);
            return nullptr;
        }
        throw std::runtime_error("passo desconhecido: " + verb);
    }

    Room room;
    Studio studio;
    std::optional<Acoustics> acoustics;
    std::optional<Renderer> renderer;
    View view;
    Audio audio;
    Hands hands;
    Place place;
    Systems scene;
    SceneTargets targets;
    std::optional<Exploration> player;
    DustEffects dust;
    std::filesystem::path package;
    std::unique_ptr<Domain> soundsDomain, memoryDomain, beastsDomain;
};
} // namespace

int main() {
    std::string context = "abrindo a sonda";
    try {
        const Json plan = Json::parse(std::cin);
        Json out = Json::array();
        Bench bench(plan);
        for (const auto& step : plan.at("passos")) {
            context = "passo " + std::to_string(out.size() + 1) + ": " + step.dump();
            out.push_back(bench.play(step.begin().key(), step.begin().value()));
        }
        std::cout << out << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << context << ": " << e.what() << '\n';
        return 1;
    }
}
