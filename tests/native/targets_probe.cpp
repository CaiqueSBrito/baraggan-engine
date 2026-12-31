// Banco de prova dos alvos da cena e da partida salva sem ocorrência: Studio::update, Exploration, SceneTargets e session
// de verdade numa sala sintética, sem GPU. Roteiro JSON pela entrada padrão; sai uma lista com a resposta de cada passo.
// Compilado e conferido por test_targets.py e test_session_save.py. Quem prova um domínio inclui este arquivo com
// VENN_BENCH_ONLY e acrescenta o sistema dele à mesma sala.
#include "../../src/world/vg10.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/world/navigation.hpp"
#include "../../src/blueprint/nodes/tela.hpp"
#include "../../src/gameplay/scene_targets.hpp"
#include "../../src/gameplay/session.hpp"
#include "../../src/gameplay/snapshot.hpp"
#include "../../src/world/studio.hpp"
#include "../../src/render/view.hpp"
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_timer.h>
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
static std::size_t allocations = 0;
extern "C" void* __wrap__Znwm(size_t size) { return ++allocations, __real__Znwm(size); }

extern "C" Uint64 SDL_GetTicksNS() { return 0; } // O relógio de trace.hpp, que ninguém lê.

// A pasta de dados, para o nome do arquivo de sessionPath. Nada é gravado nela.
extern "C" char* SDL_GetPrefPath(const char*, const char*) { return strdup("/dados/"); }
extern "C" void SDL_free(void* memory) { std::free(memory); }

// Som falso: nada toca. Sem elenco, ninguém cai.
namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) {}
void Audio::tread(glm::vec3, glm::vec3, float, float) {}
float Audio::seconds(int, std::string_view) const { return 0; }
// Os aparelhos são de `Case`; aqui basta a tabela.
DeviceKind deviceKind(std::string_view) { return DeviceKind::Television; }
bool Fallen::empty() const { return true; }
nlohmann::json Fallen::save(const OriginFrame&) const { return {}; }
void Fallen::load(const nlohmann::json&, const Room&, const View&) {}
void Fallen::check(const nlohmann::json&, const Room&, const View&) const {}
void Fallen::clear() {}
} // namespace venn

// Bilhetes do nó demorado de blueprint_probe_park.cpp, na ordem em que esperaram.
std::vector<venn::Ticket> parked;

namespace {
using namespace venn;
using Json = nlohmann::json;
constexpr float dt = 1/60.f;

glm::vec3 spot(const Json& p) { return {p[0].get<float>(),p[1].get<float>(),p[2].get<float>()}; }
Json list(glm::vec3 p) { return {p.x,p.y,p.z}; }

// A única ação do jogador: "usar", que ele não segura.
struct Hands final : Actions {
    std::optional<ActionId> find(std::string_view id) const override {
        return id == "usar" ? std::optional(ActionId{1}) : std::nullopt;
    }
    bool held(ActionId) const override { return false; }
};

// O que main.cpp oferece à cena sem ocorrência: relógio, avisos e dica, com o estado no save.
struct Place final : Clock, Screen, Domain {
    double now() const override { return seconds; }
    double start() const override { return 0; }
    void notice(std::string_view text, float) override { shown.push_back(std::string(text)); }
    void hint(std::string_view text, std::string_view owner) override {
        tips.put(text,owner);
    }
    std::string_view key() const override { return "lugar"; }
    double step() const override { return seconds - before; }
    void advance(float passed) override { before = last; last = seconds += 12.*passed; }
    void save(Json& out) const override { out = {{"dicas",tips.all},{"segundos",seconds}}; }
    void check(const Json& in) const override {
        if (!in.contains("segundos")) throw std::invalid_argument("falta a hora");
    }
    void load(const Json& in) override {
        tips.all = in.is_null() ? decltype(tips.all){} : in.at("dicas").get<decltype(tips.all)>();
        seconds = in.is_null() ? 0 : in.at("segundos").get<double>();
    }
    Tips tips;
    double seconds = 0, last = 0, before = 0; // `last`: ao fim do quadro anterior.
    Json shown = Json::array();
};

// Sala de 10 x 6 m com uma parede em x = 0. A porta (corpo 0) fecha a abertura entre z = 1 e z = 1.9. Os quatro
// seguintes são mesa, poltrona, tapete e radiola; depois vêm as paredes e um armário de dois corpos. As portas além da
// primeira ficam soltas no terreno, fora da sala.
Room build(int doors) {
    Room room;
    vg10::layout(room);
    room.doors = doors;
    room.hasNavigation = true;
    const auto solid = [&](float x0, float z0, float x1, float z1, float bottom, float top) {
        room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},bottom,top});
    };
    room.bodies.push_back({{0,1.45f},{.42f,.05f},{0,1},.015f,2.1f}); // Com a folga de que a folha precisa para girar.
    for (int i = 1; i < doors; ++i) solid(20+2*i-.42f,-.05f,20+2*i+.42f,.05f,.015f,2.1f);
    solid(-3.4f,-2.3f,-2.6f,-1.7f,0,.75f);
    solid(4,-2.6f,4.6f,-2,0,.9f);
    solid(1,-1,2,0,0,.02f);
    solid(4.4f,2.4f,4.8f,2.8f,0,.8f);
    solid(-.1f,-3,.1f,1,0,2.84f);
    solid(-.1f,1.9f,.1f,3,0,2.84f);
    solid(-5.2f,-3.2f,-5,3.2f,0,2.84f);
    solid(5,-3.2f,5.2f,3.2f,0,2.84f);
    solid(-5.2f,-3.2f,5.2f,-3,0,2.84f);
    solid(-5.2f,3,5.2f,3.2f,0,2.84f);
    solid(-5,2.4f,-4.4f,3,0,2);
    solid(-4.4f,2.4f,-4,3,0,1);
    room.slabs = {{{-5,-3},{5,3},-.12f,0}};
    room.zones.push_back({{-5,-3},{5,3},0,"Sala"});
    vg10::Points points;
    points.fill({-3,-10,-2});
    vg10::readClues(room,points);
    return room;
}

struct Bench {
    explicit Bench(const Json& plan) : room(build(plan.value("portas",1))) {
        studio.baseBodies = room.bodies.size();
        studio.models = {{0,0,{-.4f,0,-.4f},{.4f,1,.4f}}}; // Todo modelo da Biblioteca é esta caixa.
        studio.update(room,{},plan.at("cena"));
        if (plan.value("campo",false)) { // Terreno de bairro, com um quintal murado de 12 m em volta de (-60, 0).
            room.slabs.push_back({{-200,-200},{200,200},-.12f,0});
            for (const float side : {-6.f,6.f}) {
                room.bodies.push_back({{-60+side,0},{.1f,6.1f},{1,0},0,2.84f});
                room.bodies.push_back({{-60,side},{6.1f,.1f},{1,0},0,2.84f});
            }
            room.removed.resize(room.bodies.size());
        }
        if (plan.value("grade_extensa",false)) {
            auto grid = std::make_shared<HeightGrid>();
            grid->origin = {-16384., -16384.};
            grid->spacing = 32768.;
            grid->nx = grid->nz = 1;
            grid->heights.assign(4, 0.f);
            room.heightGrid = std::move(grid);
        }
        view.eye = spot(plan.value("inicio",Json{-2,1.6,0}));
        view.forward = {0,0,1};
        view.motion.fill({1,0,0,0});
        Playable who;
        who.id = who.name = plan.value("jogador","bane");
        player.emplace(room,view,who,plan.value("citadas",std::vector<std::string>{}));
        player->clearStart(view);
        const auto* machine = player->blueprintMachine();
        room.controlled = machine ? machine->controlled() : LightMask{};
        original = room;
        scene.targets = &targets;
        scene.actions = &hands;
        scene.clock = &place;
        scene.screen = &place;
        scene.domains = {&place,&targets};
        player->join(&scene);
        targets.open(*player,room,view,[&](std::string_view id, glm::vec3 at, float yaw, float scale) {
            drawn.push_back({id,list(at),yaw,scale});
        });
        targets.add([&](std::vector<Being>& out) {
            ++counted;
            for (const auto& one : beings)
                out.push_back({one.at("id").get_ref<const std::string&>(),one.at("nome").get_ref<const std::string&>(),
                    one.at("tipo") == "npc" ? Target::Kind::Npc : Target::Kind::Creature,one.value("indice",0u),
                    one.value("serial",0u),spot(one.at("pes")),0,one.value("altura",1.7f),one.value("raio",.25f),one.value("visivel",true),{},one.value("viva",true)});
        });
    }
    // O que main.cpp entrega aos domínios. Quem não usa o desenho, a acústica, a poeira ou o pacote os omite: aí a referência
    // só preenche a `SceneStage`.
    SceneStage stage(Renderer* renderer = nullptr, Acoustics* acoustics = nullptr, DustEffects* dust = nullptr,
                     const std::filesystem::path* package = nullptr) {
        [[maybe_unused]] alignas(16) static std::byte unused[16];
        const auto or_unused = [&]<class T>(T* given) -> T& { return given ? *given : reinterpret_cast<T&>(unused); };
        return {scene,*player,or_unused(renderer),or_unused(acoustics),audio,view,or_unused(dust),or_unused(package),targets,nullptr};
    }
    Target the(const Json& who) const {
        if (who.is_array()) return {.kind = Target::Kind::Point,.point = spot(who)};
        const auto found = targets.named(who.get_ref<const std::string&>());
        if (!found) throw std::runtime_error("alvo inexistente: " + who.get<std::string>());
        return *found;
    }
    void frames(int count, Movement input = {}) {
        for (int i = 0; i < count; ++i) {
            for (Domain* one : scene.domains) one->advance(dt);
            player->circuits(view,dt);
            player->advance(view,input,dt,audio);
            targets.frame(view);
        }
    }
    void look(const Json& at) {
        view.forward = glm::normalize(spot(at)-view.eye);
        targets.frame(view);
    }
    Json play(const std::string& verb, const Json& with) {
        if (verb == "tabela") {
            Json out = Json::object();
            for (const auto& one : room.things)
                out[one.id] = {{"nome",one.name},{"tipo",int(one.kind)},{"lugar",list(one.at)},{"corpo",one.body},{"corpos",one.bodies},
                               {"caixa",one.box.has_value()},{"aparelho",one.device},{"biblioteca",one.placed}};
            return out;
        }
        if (verb == "quadros") return frames(with), Json();
        if (verb == "olhar") return look(with), Json();
        if (verb == "olho") return view.eye = spot(with), targets.frame(view), Json();
        if (verb == "mira") {
            const auto& aim = targets.aim();
            return {{"alvo",targets.saved(aim.target)},{"metros",aim.metres},{"ponto",list(aim.point)},
                    {"superficie",aim.surface},{"parede",aim.wall}};
        }
        if (verb == "ve") return targets.sees(the(with[0]),the(with[1]),with[2],with[3]);
        if (verb == "alcanca") return targets.reaches(the(with[0]),the(with[1]));
        if (verb == "grupo") {
            Json out = Json::array();
            targets.each(with.get<std::string>(),[&](const Target& one) {
                if (!targets.in(one,with.get<std::string>())) throw std::runtime_error("each e in discordam");
                out.push_back(targets.saved(one));
            });
            return out;
        }
        if (verb == "volta") { // ID → alvo → ID, com o nome.
            const auto found = targets.named(with.get<std::string>());
            return found ? Json{targets.saved(*found),targets.name(*found)} : Json();
        }
        if (verb == "lugar") {
            const auto at = targets.at(the(with));
            return at ? list(*at) : Json();
        }
        if (verb == "outro") { // O mesmo alvo com outro serial.
            Target other = the(with);
            ++other.serial;
            return {targets.at(other).has_value(),targets.saved(other),targets.name(other),targets.in(other,"objeto"),
                    targets.sees(targets.player(),other,100,360),targets.show(other,false),targets.move(other,targets.player())};
        }
        if (verb == "mover") return targets.move(the(with[0]),the(with[1]));
        if (verb == "mostrar") return targets.show(the(with[0]),with[1]);
        if (verb == "pulsar") return targets.pulse(the(with[0]),with[1],with[2]);
        if (verb == "raio") {
            const glm::vec3 from = spot(with[0]), way = spot(with[1])-from;
            return player->sweep(from,glm::normalize(way),glm::length(way)).body;
        }
        if (verb == "corpo") {
            const auto& body = room.bodies[room.thing(with.get<std::string>())->body];
            return {body.center.x,body.center.y,body.half.x,body.half.y,body.bottom,body.top};
        }
        if (verb == "abrir") return player->open(with), frames(60), Json();
        if (verb == "trancar") {
            const std::vector<uint8_t> bolts{uint8_t(with.get<bool>())};
            return player->bar(bolts), Json();
        }
        if (verb == "arrastar") return frames(with,{.direction = {0,-1},.grab = true}), Json();
        if (verb == "encarnar") return player->reserve([id = with.get<std::string>()](std::string_view npc) { return npc == id; }), Json();
        if (verb == "seres") return beings = with, targets.frame(view), Json();
        if (verb == "contagem") return counted;
        if (verb == "pessoas") {
            Json out = Json::array();
            for (const auto& one : player->npcs()) out.push_back(one.id);
            return out;
        }
        if (verb == "usar") { // O E de sempre, com a mira do jogador.
            frames(1);
            if (!player->action()) return Json();
            const std::string shown = player->action();
            player->interact();
            frames(1);
            return shown;
        }
        if (verb == "responder") return player->resume(parked.at(with),0);
        if (verb == "demolir") { // Como Incident::rebuild.
            original.follow(room);
            room = original;
            return targets.frame(view), Json();
        }
        if (verb == "pedir") return player->request(ActionId{1},with);
        if (verb == "pedir_outra") return player->request(ActionId{2},with);
        if (verb == "uso") { // Se o E de sempre faria algo aqui, e se há algo perto na mira.
            frames(1);
            return {player->usable(),player->pointing()};
        }
        if (verb == "acao") { // O que a tela mostra agora, sem passar tempo: a partida está pausada.
            targets.frame(view);
            return player->action() ? player->action() : "";
        }
        if (verb == "luzes") {
            Json out = Json::object();
            for (std::size_t i = 0; i < room.lights.size(); ++i) out[room.lightIds[i]] = room.lit(view,int(i)) > 0;
            return out;
        }
        if (verb == "falha") return player->failure();
        if (verb == "desenhos") return std::exchange(drawn,Json::array());
        if (verb == "refazer") return studio.update(room,{},with), Json(); // O editor mexeu na casa com a partida aberta.
        if (verb == "fechar") return targets.close(), Json();
        if (verb == "salvar") return saveSession(with.get<std::string>(),{*player,view,nullptr});
        if (verb == "carregar") {
            const std::string problem = loadSession(with.get<std::string>(),{*player,view,nullptr});
            if (problem.empty()) player->returned(view);
            return problem;
        }
        if (verb == "arquivo") return sessionPath(with[0].get<std::string>(),with[1]).string();
        if (verb == "partida") { // Tudo o que iria para o arquivo agora.
            Json out;
            Snapshot::save(out,*player,view);
            return out;
        }
        if (verb == "folha") { // Onde está a folha da porta.
            const auto& leaf = player->solid(with);
            return {leaf.center.x,leaf.center.y};
        }
        if (verb == "avisos") return place.shown;
        if (verb == "dica") return place.tips.top();
        throw std::runtime_error("passo desconhecido: " + verb);
    }

    Room room, original;
    Studio studio;
    View view;
    Audio audio;
    Hands hands;
    Place place;
    Systems scene;
    SceneTargets targets;
    std::optional<Exploration> player;
    Json drawn = Json::array(), beings = Json::array();
    int counted = 0; // Vezes em que alguém pediu a lista de seres.
};
} // namespace

#ifndef VENN_BENCH_ONLY
int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    Bench bench(plan);
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
#endif
