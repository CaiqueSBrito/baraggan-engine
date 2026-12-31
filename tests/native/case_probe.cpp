// Banco de prova do save do personagem (`caso.jogador`): o Case de verdade grava e carrega uma sessão numa sala sintética.
// Som, GPU e Incident são dublês de ligação; a pasta de salvamento vem de VIGILIA_PASTA_SALVA, nunca a do jogador.
// Compilado e conferido por test_case_save.py. Uso: `probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]`; sai uma
// linha JSON. `salvar` grava de (5, 5); `carregar` começa de (12, 20), para o load mostrar a posição que restaura. A nota é
// o estado de um sistema da cena, que só existe com o argumento.
// `noite <quem> ficha=ARQ` percorre a rotina do elenco numa cena preparada; conferido por test_case_routine.py.
#include "../../src/world/vg10.hpp"
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_surface.h>

// Sem `private` nem `protected` no caminho: o probe lê o inventário do Case de verdade, como panel_probe.cpp.
#define private public
#define protected public
#include "../../src/audio/acoustics.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/case/case.hpp"
#include "../../src/gameplay/case_actions.hpp"
#include "../../src/blueprint/domain.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/gameplay/playable.hpp"
#include "../../src/gameplay/player_actions.hpp"
#include "../../src/case/incident.hpp"
#include "../../src/physics/ragdoll.hpp"
#include "../../src/render/renderer.hpp"
#include "../../src/physics/rubble.hpp"
#include "venn_case.hpp"
#undef private
#undef protected
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/gameplay/driving.hpp"
#include "../../src/case/journey.hpp"
#include "../../src/render/dust.hpp"
#include "../../src/blueprint/nodes/casa.hpp"
#include "../../src/blueprint/nodes/criaturas.hpp"
#include "../../src/blueprint/nodes/som.hpp"
#include "../../src/world/studio.hpp"
#include "../../src/blueprint/nodes/energia.hpp"
#include "../../src/blueprint/nodes/tela.hpp"
#include "../../src/gameplay/scene_targets.hpp"
#include "../../src/intelligence/intelligence.hpp"
#include "../../src/world/scene.hpp"
#include "fake_renderer.hpp"

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

// A pasta de salvamento é a que o teste manda.
extern "C" char* SDL_GetPrefPath(const char*, const char*) {
    const std::string dir = std::string(std::getenv("VIGILIA_PASTA_SALVA")) + "/";
    char* out = static_cast<char*>(std::malloc(dir.size() + 1));
    std::memcpy(out, dir.c_str(), dir.size() + 1);
    return out;
}
extern "C" void SDL_free(void* memory) { std::free(memory); }

// Dublês de SDL, quedas e escombros. O veículo usa o Jolt de verdade.
// Nenhum escombro ou queda existe aqui; o que pedir a física ou a imagem falha alto ou recusa.
extern "C" const char* SDL_GetError() { return "SDL indisponível neste banco de prova"; }
extern "C" SDL_Surface* SDL_CreateSurfaceFrom(int, int, SDL_PixelFormat, void*, int) { return nullptr; }
extern "C" void SDL_DestroySurface(SDL_Surface*) {}
extern "C" SDL_Surface* SDL_ConvertSurface(SDL_Surface*, SDL_PixelFormat) { return nullptr; }
extern "C" bool SDL_SavePNG(SDL_Surface*, const char*) { return false; }
extern "C" std::uint64_t SDL_GetTicksNS() { return 0; }
extern "C" SDL_Surface* SDL_LoadPNG(const char*) { return nullptr; }
extern "C" SDL_Keymod SDL_GetModState(void) { return 0; }
extern "C" void SDL_SetModState(SDL_Keymod) {}

namespace venn {
// Nenhuma prova deste banco rompe a casa: quem chegar aqui falha.
[[noreturn]] void intact() { throw std::logic_error("estrutura sem física neste banco de prova"); }

struct Rubble::Impl {};
Rubble::Rubble(const Room&) { intact(); }
Rubble::~Rubble() = default;
void Rubble::replaceRoom(const Room&) { intact(); }
void Rubble::follow(const Room&) { intact(); }
void Rubble::collapse(std::span<const Fragment>, const Snapshot*) { intact(); }
Rubble::Snapshot Rubble::snapshot() const { intact(); }
void Rubble::advance(float) { intact(); }
void Rubble::sync(Room&) { intact(); }
void Rubble::publish(Room&, Room&&) noexcept { intact(); } // noexcept: a exceção encerra o banco na hora.
bool Rubble::clear(glm::vec3, glm::vec3, float) { intact(); }

struct Demolition::Impl {};
Demolition::Demolition(std::unique_ptr<Impl> data) : impl(std::move(data)) {}
Demolition::~Demolition() = default;
Demolition::Demolition(Demolition&&) noexcept = default;
Demolition Demolition::load(const std::filesystem::path&, const std::filesystem::path&) { intact(); }
Demolition::Result Demolition::rebuild(std::span<const Impact>, size_t, uint32_t) { intact(); }
bool Demolition::embed(glm::vec3&, float) const { intact(); }

} // namespace venn

namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::effect(int, glm::vec3, float) {}
bool Audio::play(std::string_view, glm::vec3, float, float) { return true; }
bool Audio::ui(std::string_view, float) { return true; }
int Audio::loop(std::string_view, glm::vec3, bool) { return 0; }
bool Audio::setLoop(int, float, float, glm::vec3) { return true; }
void Audio::stopLoop(int) {}
float Audio::seconds(int, std::string_view) const { return 0.f; }
void Audio::feedback(glm::vec3, float) {}
Utterance Audio::voice(int, glm::vec3, const char*, float) { return {}; }
void Audio::tread(glm::vec3, glm::vec3, float, float) {}
void Audio::step(glm::vec3, bool, float) {}
void Audio::cutVoice(int) const {}
void Audio::setEnclosed(bool) {}
bool Audio::has(std::string_view) const { return true; }
const char* padHint(const char* text) { return text; }
const char* padHint(const char* keyboard, const char*) { return keyboard; }
const char* padKeys(const char* text) { return text; }
const char* padGuide() { return nullptr; }

namespace {
// Sala de 40 x 60 m. `ana` é a escolhida da cena quando `comAna`; ela não carrega a câmera de vigilância.
Room cena(bool comAna) {
    Room room;
    vg10::layout(room);
    room.bodies.assign(4, Body{{-15,50},{.01f,.01f},{1,0},-.1f,-.05f});
    room.removed.assign(room.bodies.size(), 0);
    room.zones.push_back({{-20,-20},{20,60},0,"sala"});
    if (comAna) {
        room.players = playablesOf(nlohmann::json::parse(R"({"ana": {"name": "Ana", "plays": true,
            "carries": ["lanterna", "sensor", "gravador", "microfone", "uv", "termica", "kit_amostras",
                        "espingarda", "martelo", "armadilha", "pessoa"]}})"));
    }
    room.items = itemsOf(nlohmann::json::parse(R"({"municao": {"nome": "Munição"}})"));
    room.reindex();
    return room;
}

} // namespace

// Dublê de ligação do Incident: o real precisa de GPU e de som. A carga só pede o rebuild, que aqui não muda nada.
Incident::Incident(const std::filesystem::path&, Renderer& target, Acoustics& paths, Audio&, const OccurrenceSpec& spec)
    : opened(Case::open(target.room(), spec, usualPlayable())), game(*opened), renderer(target), acoustics(paths), ruins_(target, Demolition(std::unique_ptr<Demolition::Impl>{}), 0) {}
void Incident::rebuild(std::vector<Case::Impact>&, bool, const Rubble::Snapshot*) {}
void Incident::reroute() {}
std::optional<bool> Incident::strike(glm::vec3&, glm::vec3, int, float, const Target&) { return std::nullopt; }
} // namespace venn

namespace {
using namespace venn;
using Json = nlohmann::json;

OccurrenceSpec occurrence() {
    OccurrenceSpec spec;
    spec.id = "tst-001";
    return spec;
}

View viewAt(float x, float z) {
    View view;
    view.motion.fill({1, 0, 0, 0}); // Repouso, como o renderer.initial do jogo: o save recusa zeros.
    view.eye = {x, 1.6f, z};
    view.forward = {0, 0, 1};
    return view;
}

// Sistema da cena com um texto. Vazio, não grava nada.
struct Note final : Domain {
    std::string_view key() const override { return "nota"; }
    void save(Json& out) const override { if (!text.empty()) out = text; }
    void check(const Json& in) const override { if (!in.is_string()) throw std::invalid_argument("a nota não é um texto"); }
    void load(const Json& in) override { text = in.is_null() ? "" : in.get<std::string>(); }
    std::string text;
};

Json vec2(glm::vec3 point) { return Json::array({point.x, point.z}); }

// O relógio parado da ocorrência: nenhum quadro passa neste banco.
struct ProbeClock final : Clock {
    explicit ProbeClock(const Case& occurrence) : game(occurrence) {}
    double now() const override { return game.seconds(); }
    double start() const override { return game.startSecond(); }
    double step() const override { return game.step(); }
    double played() const override { return game.played(); }
    const Case& game;
};

// Sessão do banco de prova: a pasta do save é a da ocorrência. Pular tempo, céu e bilhetes não existem aqui.
struct ProbeSession final : Session {
    explicit ProbeSession(const Case& occurrence) : game(occurrence) {}
    // Como a sessão real: a marcha fica registrada.
    void hurry(double times, double until) override {
        marcha = times;
        ate = until;
    }
    void skip(double) override { throw std::logic_error("relógio sem partida neste banco de prova"); }
    void sky(int) override { throw std::logic_error("céu sem partida neste banco de prova"); }
    void store(const Ticket&, bool) override { throw std::logic_error("bilhete sem partida neste banco de prova"); }
    std::filesystem::path file() const override { return game.file(); }
    bool pay(std::string_view, std::string_view, double value) override {
        ++payAttempts;
        if (refusePay) return false;
        return game.recordPayment(int(value));
    }
    double fact(std::string_view name) const override { return game.fact(name); }
    const Case& game;
    double marcha = 1;
    double ate = never;
    bool refusePay = false;
    int payAttempts = 0;
};

struct ProbePower final : Power {
    bool on() const override { return true; }
    void set(bool) override {}
};

struct ProbeScreen final : Screen {
    explicit ProbeScreen(Case& occurrence) : game(occurrence) {}
    void notice(std::string_view text, float seconds) override { game.notice(text, seconds); }
    void hint(std::string_view, std::string_view) override {}
    std::string_view shown() const override { return game.shown(); }
    Case& game;
};

// A sala e as peças de uma cena preparada, sem GPU, como em IntelligenceStage.
Room packaged(const std::filesystem::path& path) {
    Room room;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = file.tellg();
    if (!file || bytes < 0) throw std::runtime_error("cena indisponível: " + path.string());
    file.seekg(0);
    Header header{};
    std::vector<Batch> batches;
    std::vector<LightVolume> volumes;
    readRoomPackagePrefix(file, bytes, header, room, batches, volumes);
    Sectors sectors;
    auto beside = path;
    sectors.open(beside.replace_extension(".sectors"), std::uint64_t(bytes));
    Studio studio;
    studio.load(room, batches, sectors, beside.replace_extension(".studio"));
    room.drive.reset(); // Quem joga fica a pé; o veículo não entra nesta prova.
    return room;
}

glm::vec3 xyzOf(const Json& v) { return {v.at(0).get<float>(), v.at(1).get<float>(), v.at(2).get<float>()}; }

// O que o perfil de um morador decidiu; sem perfil, vazio.
Json mindOf(const Exploration& player, std::string_view npc) {
    Json out{{"regra",""},{"serial",0}};
    const auto* machine = player.blueprintMachine();
    const auto status = machine ? machine->intelligenceStatus(npc) : std::nullopt;
    if (!status) return out;
    using intelligence::Phase, intelligence::Reason;
    out["regra"] = status->rule;
    out["serial"] = status->serial;
    out["andando"] = status->phase == Phase::Running;
    out["concluida"] = status->phase == Phase::Completed;
    out["interrompida"] = status->phase == Phase::Interrupted;
    out["reservado"] = status->reason == Reason::Reserved;
    out["motivo"] = int(status->reason);
    const auto order = machine->npcDirective(npc);
    out["ordem"] = order ? Json(order->target) : Json();
    return out;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3) throw std::runtime_error("uso: probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]");
    Playable usual;
    usual.id = "bane";
    usual.name = "Bane";
    caseContent = &vennContent(); // O elenco das fichas de prova; sem `elenco` no manifesto, ele não entra.
    setUsualPlayable(usual); // O personagem de sempre do teste: o id, sem corpo próprio.
    const std::string mode = argv[1];
    bool comAna = true;
    bool comNota = false;
    std::string_view result;
    Note note;
    Json fixture;
    if (mode != "banco") {
        for (int i = 3; i < argc; ++i) {
            const std::string_view extra = argv[i];
            if (extra == "sem-ana") comAna = false;
            else if (extra.starts_with("nota=")) {
                note.text = extra.substr(5);
                comNota = true;
            } else if (extra.starts_with("ficha=")) {
                std::ifstream input(std::string(extra.substr(6)));
                fixture = Json::parse(input);
            } else if (extra.starts_with("resultado=")) result = extra.substr(10);
            else throw std::runtime_error("argumento desconhecido: " + std::string(extra));
        }
    }
    const bool night = mode == "noite";
    Room room = night ? packaged(fixture.at("pacote").get<std::string>()) : cena(comAna);
    canvas.room = &room;
    OccurrenceSpec spec = night ? OccurrenceSpec::load(fixture.at("ocorrencia").get<std::string>()) : occurrence();
    const bool travel = mode == "viagem";
    const auto step = travel ? fixture.at("passo").get<std::string>() : std::string{};
    const bool freeWorld = travel && (step == "aceitar" || step == "suspender");
    if (travel) {
        spec.cab = fixture.value("cabine",true);
        spec.parking = OccurrenceParking{{8,fixture.value("altura",0.f),12},0};
    }
    if (mode == "veiculo" || travel) {
        room.drive = parseVehicleProfile(travel ? fixture.at("perfil") : fixture);
        room.hasNavigation = true;
        room.slabs.push_back({{-20,-20},{20,60},-.12f,0});
        room.reindex();
    } else if (!night && !fixture.is_null()) {
        Studio studio;
        studio.baseBodies = room.bodies.size();
        studio.update(room,{},fixture.at("cena"));
        room.slabs.push_back({{-20,-20},{20,60},-.12f,0});
        room.hasNavigation = true;
        room.reindex();
        for (const auto& id : fixture.at("cena").at("studio").at("rules").items()) spec.rules.push_back(id.key());
        if (!fixture.value("sem_ameaca",false)) {
            const auto species = std::make_shared<const Species>(Species::parse(fixture.at("especie")));
            if (fixture.at("manifesto") == true) spec.creatures.push_back({species,Individual::parse(fixture.at("individuo"))});
            spec.cast = "venn";
            spec.castSpecies = species;
        } else {
            spec.traces.push_back({"placa", "Placa", "Pista sintética da bancada", {5,0,5}, 2.f});
        }
    }
    if (mode == "desfecho") spec.payment = 750;
    if (mode == "banco") {
        if (argc < 4) throw std::runtime_error("uso: probe banco <quem> <caminho-pagamento.json>");
        std::ifstream bpFile(argv[3]);
        if (!bpFile) throw std::runtime_error(std::string("não abriu: ") + argv[3]);
        const Json bp = Json::parse(bpFile);
        room.blueprints = std::make_shared<const Json>(Json{
            {"graphs", {{"Pagamento", bp.at("graph")}}},
            {"rules", {{"A/regra/pagamento", {{"auto", false}}}}},
            {"bindings", {{"A/regra/pagamento", {
                {"graph", "Pagamento"},
                {"refs", Json::object()},
                {"values", {
                    {"grupo", "pagador"},
                    {"valor", 0.0},
                    {"valor_parcial", 0.0},
                    {"desconto", 0.0},
                    {"dica", ""},
                    {"aviso", "Recompensa do contrato registrada: R$ {n},00."},
                    {"aviso_falha", "Falha ao gravar recibo."},
                    {"tempo_aviso", 6.0},
                }},
            }}}},
        });
        spec.id = "vig-001";
        spec.cast = "venn";
        spec.payment = 750;
        spec.damageDiscount = 20;
        spec.rules = {"A/regra/pagamento"};
    }
    Renderer gpu(nullptr, nullptr, false);
    Acoustics acoustics(room);
    Audio audio;
    std::optional<Incident> destination;
    if (travel && !freeWorld) destination.emplace(std::filesystem::path{},gpu,acoustics,audio,spec);
    const auto played = destination ? nullptr : Case::open(room, spec, Case::playerIn(room, argv[2]));
    Case& game = destination ? destination->game : *played;
    ProbeSession session(game);
    ProbeClock clock(game);
    ProbeScreen screen(game);
    ProbePower power;
    PlayerActions actions;
    View view = mode == "carregar" ? viewAt(12, 20) : viewAt(5, 5);
    if (night) {
        view.origin = room.frame;
        view.eye = spec.eye;
        view.forward = spec.forward;
        view.daylight = {0, 0, 1};
        if (room.heightGrid) room.heightGrid->prefetch(view.origin.toGlobal(LocalXZ{{view.eye.x,view.eye.z}}).value);
    }
    Exploration player(room, view, game.who(), spec.rules);
    // Só a inteligência existe na pasta: o caminho de ligação é o do jogo.
    if (night) player.bindAnimations(fixture.contains("inteligencia")
        ? std::filesystem::path(fixture.at("inteligencia").get<std::string>()).parent_path()
        : std::filesystem::path(std::getenv("VIGILIA_PASTA_SALVA")));
    // A poeira só seria usada por uma estrutura que não é dublê.
    alignas(DustEffects) std::byte dustSlot[sizeof(DustEffects)]{};
    DustEffects& dust = *reinterpret_cast<DustEffects*>(dustSlot);
    SceneTargets targets;
    targets.open(player, room, view, [](std::string_view, glm::vec3, float, float) {});
    Systems systems;
    systems.session = &session;
    systems.clock = &clock;
    systems.targets = &targets;
    actions.adopt(room.blueprints.get());
    systems.actions = &actions;
    systems.power = &power;
    systems.screen = &screen;
    if (comNota) systems.domains.push_back(&note);
    const std::filesystem::path package;
    std::unique_ptr<Driving> car;
    if (room.drive) {
        car = std::make_unique<Driving>(*room.drive,room,player,view,systems);
        game.drives(car.get());
    }
    const WorldRegion region{"pátio",{1,-4,20,4}};
    const SceneStage stage{systems, player, gpu, acoustics, audio, view, dust, package, targets, nullptr, &spec.creatures,
                           car.get(),std::span(&region,1),spec.id};
    std::vector<std::unique_ptr<Domain>> opened;
    for (const OpenDomain make : freeWorld ? domainOpeners : occurrenceOpeners) {
        opened.push_back(make(stage));
        systems.domains.push_back(opened.back().get());
    }
    player.join(&systems);
    player.reserve([&](std::string_view id) { return game.claims(id); },
                   [&](std::string_view id) { return game.puppet(id); });
    targets.add([&](std::vector<Being>& out) { beastsBeings(*systems.beasts,out); });
    targets.add([&](std::vector<Being>& out) { game.beings(out); },
                [&](glm::vec3 from, glm::vec3 way, float reach) { return game.touch(from,way,reach); });
    targets.add([&](std::vector<Being>& out) { systems.people->beings(out); });
    // Como no jogo: `arrive` liga o Case ao sistema da cena antes do save e do load.
    if (destination) systems.house->share(*destination);
    if (!freeWorld) game.arrive(player);
    if (mode != "banco" && !travel && !night) systems.items->change("camera", Items::hand, 1); // Ana não a carrega.
    Json out{{"quem", game.who().id}};
    if (travel) {
        const auto campaign = std::make_shared<CampaignSpec>();
        campaign->occurrences.push_back(spec);
        Journey journey(std::filesystem::path(std::getenv("VIGILIA_PASTA_SALVA"))/"viagem.json",campaign);
        const JourneyScene scene{player,view,nullptr,destination ? &*destination : nullptr,
                                 freeWorld ? std::string_view{} : spec.id,car.get()};
        const auto require = [](const std::string& error) {
            if (!error.empty()) throw std::runtime_error(error);
        };
        if (step == "aceitar") {
            require(journey.move(spec.id,ContractState::Offered));
            require(journey.move(spec.id,ContractState::Accepted));
            car->setHeadlights(true);
            if (fixture.value("embarcado",false)) {
                player.put(view,room.drive->exit);
                require(car->board(false));
            }
        } else {
            require(journey.reload());
            if (step == "reabrir") require(journey.restore(scene,nullptr));
            else {
                out["recusa"] = journey.transfer(scene,nullptr,GlobalPoint{{5,0,5}});
                if (out["recusa"] == "") require(journey.move(spec.id,freeWorld ? ContractState::Suspended : ContractState::Running));
            }
        }
        if (out.value("recusa",std::string{}).empty()) {
            car->follow(0);
            out["chegada"] = car->save();
            out["embarcado"] = player.riding();
            out["pes"] = vec2(player.feet());
            if (fixture.value("descer",false)) require(car->leave());
            if (fixture.value("passageiro",false)) {
                auto other = room.drive->exit;
                other.z = -other.z;
                player.put(view,car->position()+other);
                require(car->board(true));
            }
            player.returned(view);
            require(journey.capture(scene));
            require(journey.save());
            out["partida"] = car->save();
        }
    } else if (mode == "veiculo") {
        const SessionScene scene{player,view,nullptr,car.get()};
        const auto file = std::filesystem::path(std::getenv("VIGILIA_PASTA_SALVA"))/"livre.json";
        const auto events = [&] {
            Json list = Json::array();
            for (auto& domain : opened) if (domain->key() == "eventos_veiculo") domain->advance(1.f/60);
            while (const auto* event = systems.signals.next()) {
                if (event->event == eventNamed("veiculo.entrou_regiao")) list.push_back(event->out[0].text);
                if (event->event == eventNamed("veiculo.embarcou")) list.push_back("embarcou");
            }
            systems.signals.clear();
            return list;
        };
        const auto advance = [&](DriveControls controls, int frames) {
            for (int i = 0; i < frames; ++i) {
                car->advance(1.f/60,controls,1.f,{});
                car->follow(1.f/60);
            }
        };
        out["longe"] = car->board(false);
        player.put(view,room.drive->exit);
        out["embarque"] = systems.vehicle->board(false);
        out["motor"] = systems.vehicle->ignition(true);
        car->setHeadlights(true);
        advance({.throttle=1},100);
        out["recusa"] = car->leave();
        out["em_movimento"] = car->speed();
        const auto moving = car->save();
        out["vaga_invalida"] = car->park({0,8,0},0);
        out["sem_deslocamento"] = moving == car->save();
        out["eventos"] = events();
        advance({.brake=1,.handbrake=true},150);
        const glm::vec3 look = glm::normalize(glm::vec3(1.f,-.2f,.65f));
        view.forward = look;
        out["antes"] = car->save();
        out["salvar"] = saveSession(file,scene);
        out["saida"] = car->leave();
        car->setHeadlights(false);
        car->ignition(false);
        out["carregar"] = loadSession(file,scene);
        out["depois"] = car->save();
        out["erro_olhar"] = glm::distance(view.forward,look);
        out["repetidos"] = events();
        Json other;
        std::ifstream(file) >> other;
        car->setHeadlights(false);
        other["veiculo"]["id"] = "outro";
        out["identidade"] = applySession(other,scene);
        out["farois_troca"] = car->headlights();
        other["veiculo"] = out.at("antes");
        other["veiculo"]["rotacao"] = {0,0,0,0};
        out["adulterado"] = applySession(other,scene);
        out["farois"] = car->headlights();
        auto& legacy = other["veiculo"];
        legacy = out.at("antes");
        legacy["motor"] = false;
        legacy["combustivel"] = 0;
        legacy["gasto"] = 50;
        out["legado"] = applySession(other,scene);
        out["partida"] = car->ignition(true);
        advance({.throttle=1},100);
        out["velocidade_legado"] = car->speed();
        out["atualizado"] = car->save();
    } else if (mode == "criaturas") {
        Incident incident({}, gpu, acoustics, audio, spec);
        systems.house->share(incident);
        auto& wild = *game.habitat();
        if (spec.hasCast()) {
            for (auto& actor : game.state.actors) actor.visible = false;
            game.state.actors[Mara].visible = true;
            game.state.actors[Mara].feet = {16,0,20};
            game.state.actors[Parasite].visible = true;
            game.state.actors[Parasite].feet = {-16,0,20};
        }
        if (!wild.empty()) {
            const Habitat::PartBox part{1, {-.2f,.2f,-.2f}, {.2f,.9f,.2f}};
            wild.shape(wild.creature(0).species().id,std::span(&part,1));
        }
        const auto xyz = [](glm::vec3 v) { return Json::array({v.x,v.y,v.z}); };
        const auto at = [&](const Json& v) { return glm::vec3(v.at(0),v.at(1),v.at(2)); };
        const auto target = [&](const Json& id) { return targets.named(id.get_ref<const std::string&>()).value(); };
        const auto frame = [&] {
            constexpr float dt = 1.f / 60.f;
            targets.frame(view);
            player.circuits(view,dt);
            game.advance(player,view,audio,incident,dt,[&] {
                for (Domain* domain : systems.domains) domain->advance(dt);
            });
        };
        const auto frames = [&](int n) { while (n-- > 0) frame(); };
        const auto inspect = [&] {
            targets.frame(view);
            Json result{{"vida_jogador",game.clinic().life()},{"feridas_jogador",systems.health->state().wounds},
                        {"desfecho",game.story().result()},
                        {"alvos",Json::object()},{"pessoas",Json::object()},{"amostras",Json::array()},{"rombos",Json::array()},
                        {"aviso",game.shown()},{"falha",player.failure()}};
            targets.each("criatura",[&](const Target& who) {
                BeastState state;
                if (const auto cause = systems.beasts->state(who,state); !cause.empty()) throw std::runtime_error(cause);
                result["alvos"][targets.saved(who)] = {{"indice",who.index},{"viva",state.alive},{"visivel",state.visible},
                                                      {"vida",state.life},{"fazendo",state.activity},{"pes",xyz(*targets.at(who))}};
            });
            targets.each("npc",[&](const Target& who) {
                const auto state = systems.people->state(who).value();
                result["pessoas"][targets.saved(who)] = {{"estado",nameOf(state.condition)},{"causa",nameOf(state.harm)},
                                                       {"pes",xyz(*targets.at(who))}};
            });
            for (const auto& sample : game.samples_) result["amostras"].push_back({sample.kind,sample.actor});
            for (const auto& hit : game.impacts) result["rombos"].push_back({hit.destruction,hit.centimeters,hit.creature});
            std::vector<Downed> falling;
            beastsDowned(*systems.beasts,falling);
            for (const auto& body : falling) result["caidos"][body.id] = xyz(body.feet);
            if (!wild.empty()) {
                result["parte_ferida"] = wild.creature(0).wounds().wound(1);
                result["hospedeiro"] = wild.host(0);
            }
            return result;
        };
        auto& results = out["roteiro"] = Json::array();
        for (const auto& step : fixture.at("passos")) {
            const auto& verb = step.at(0).get_ref<const std::string&>();
            const auto& arg = step.at(1);
            if (verb == "quadros") frames(arg.get<int>());
            else if (verb == "pulo") {
                game.skip(arg.get<double>());
                frame();
            } else if (verb == "invalidos") {
                Json errors = Json::array();
                BeastState state;
                for (const Target target : {Target{Target::Kind::Creature,uint32_t(wild.size()),7},
                                            Target{Target::Kind::Creature,uint32_t(wild.size()+1)},targets.player()})
                    errors.push_back(systems.beasts->state(target,state));
                results.push_back(std::move(errors));
            } else if (verb == "estado") results.push_back(inspect());
            else if (verb == "acao") {
                const auto action = actions.find(arg.get_ref<const std::string&>());
                if (!action) throw std::runtime_error("ação de prova desconhecida");
                player.request(*action,false);
                frames(5);
            } else if (verb == "evento") {
                Signal signal{.event = eventNamed("evento.recebido"),.filter = arg.at(0).get_ref<const std::string&>()};
                if (arg.size() > 1) signal.out[0].target = target(arg[1]);
                if (arg.size() > 2) signal.out[1].number = arg[2];
                systems.signals.push(signal);
                frames(5);
            } else if (verb == "ate_contato") {
                const auto from = wild.creature(0).feet();
                int n = 0;
                for (; n < 480; ++n) {
                    frame();
                    if (std::ranges::any_of(wild.events(),[&](const HabitatEvent& hit) {
                            return hit.event.kind == CreatureEvent::Kind::Contact &&
                                   beastsPresence(*systems.beasts,hit.event.presence) == arg.get_ref<const std::string&>();
                        })) break;
                }
                frames(5);
                results.push_back({{"contato",n < 480},{"percurso",glm::distance(from,wild.creature(0).feet())}});
            } else if (verb == "mover") {
                const auto& who = arg.at(0).get_ref<const std::string&>();
                if (who == "jogador") player.put(view,at(arg.at(1)));
                else if (who == "A/npc/mara") game.state.actors[Mara].feet = at(arg.at(1));
                else player.put(who,at(arg.at(1)));
            } else if (verb == "aparelho") {
                const auto& item = arg.get_ref<const std::string&>();
                const Target point{.kind = Target::Kind::Point,.point = wild.creature(0).feet() - glm::vec3(0,0,.5f),.normal = {0,1,0}};
                systems.items->change(item,Items::hand,1);
                const auto placed = systems.items->place(item,point);
                if (!placed) throw std::runtime_error("não pôs o aparelho " + item);
                systems.items->watch(*placed,{.group = "criatura",.reach = 2.f,.every = 100.f});
            } else if (verb == "tiro") {
                view.eye = wild.creature(0).center() - glm::vec3(0,0,2);
                view.forward = {0,0,1};
                targets.frame(view);
                systems.items->strike({.reach = 10,.shots = arg.get<int>()});
                frames(5);
            } else if (verb == "caido") {
                if (!beastsLay(*systems.beasts,"fera",at(arg))) throw std::runtime_error("não acomodou o corpo");
            } else if (verb == "salvar") results.push_back(game.save(player,view,nullptr));
            else if (verb == "carregar") results.push_back(game.load(player,view,incident,game));
            else throw std::runtime_error("passo desconhecido: " + verb);
        }
    } else if (night) {
        constexpr float dt = 1.f/60;
        constexpr std::array names{"mara", "daren", "lia", "nilo"};
        const auto contents = [&] {
            std::ifstream file(game.file(), std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(file), {});
        };
        Incident incident({}, gpu, acoustics, audio, spec);
        systems.house->share(incident);
        auto& venn = static_cast<VennCase&>(game);
        venn.inhabit(acoustics);
        const auto idOf = [&](int who) { return std::string_view(game.castOf(who)->id); };
        const auto residentOf = [&](const Json& step) {
            const auto found = std::ranges::find(names,step.at("quem").get_ref<const std::string&>());
            if (found == names.end()) throw std::runtime_error("morador desconhecido");
            return int(found-names.begin());
        };
        const auto stationOf = [&](int who) -> const char* {
            constexpr std::array places{"casa", "tarefa", "cama"};
            const auto feet = game.state.actors[who].feet;
            for (std::size_t i = 0; i < places.size(); ++i) {
                const auto at = xyzOf(fixture.at("postos").at(names[who]).at(i));
                if (glm::distance(xz(at),xz(feet)) < .6f && std::abs(at.y-feet.y) < .6f) return places[i];
            }
            return "andando";
        };
        const auto now = [&] { return game.startSecond()+game.seconds(); };
        const auto stand = xyzOf(fixture.at("jogador"));
        player.put(view,{stand.x,player.ground(stand).value_or(stand.y),stand.z});
        player.circuits(view,0); // Como na entrada da ocorrência.
        std::optional<glm::vec3> bang; // Um estrondo neste ponto, só neste quadro.
        const auto frame = [&] {
            if (room.heightGrid) room.heightGrid->prefetch(view.origin.toGlobal(LocalXZ{{view.eye.x,view.eye.z}}).value);
            targets.frame(view);
            view.time += dt;
            player.circuits(view,dt);
            player.advance(view,{},dt,audio);
            if (bang) game.state.noise = 1;
            game.advance(player,view,audio,incident,dt,[&] {
                for (Domain* domain : systems.domains) domain->advance(dt);
            });
            acoustics.update(view);
            if (bang) {
                View beside = view;
                beside.eye = *std::exchange(bang,std::nullopt);
                game.behave(player,beside,dt);
            } else game.behave(player,view,dt);
            for (int who = Mara; who < Parasite; ++who)
                if (const int door = game.state.actors[who].door; door >= 0) player.open(door);
        };
        Json& timeline = out["linha"] = Json::object();
        const auto sample = [&] {
            for (int who = Mara; who < Parasite; ++who) {
                auto& list = timeline[names[who]];
                const auto mind = mindOf(player,idOf(who));
                const char* station = stationOf(who);
                if (list.is_null() || list.back()["posto"] != station || list.back()["regra"] != mind["regra"] ||
                    list.back()["serial"] != mind["serial"])
                    list.push_back({{"de",now()},{"posto",station},{"regra",mind["regra"]},{"serial",mind["serial"]}});
                list.back()["ate"] = now();
            }
        };
        auto& results = out["roteiro"] = Json::array();
        const auto act = [&](const Json& step) {
            const auto& verb = step.at("verbo").get_ref<const std::string&>();
            if (verb == "estado") {
                Json all{{"hora",now()}};
                for (int who = Mara; who < Parasite; ++who) {
                    auto mind = mindOf(player,idOf(who));
                    const auto feet = game.state.actors[who].feet;
                    mind["pes"] = {feet.x,feet.y,feet.z};
                    mind["posto"] = stationOf(who);
                    all[names[who]] = std::move(mind);
                }
                results.push_back(std::move(all));
            } else if (verb == "falar") {
                const int who = residentOf(step);
                venn.speakLine(who,"Fala de prova.",step.at("segundos"));
            } else if (verb == "soltar") venn.stopTalking();
            else if (verb == "condicao") {
                const bool critical = step.at("critico");
                venn.change(idOf(residentOf(step)),critical ? Condition::Critical : Condition::Healthy,
                            critical ? Harm::Collapse : Harm::None);
            } else if (verb == "susto") bang = game.state.actors[residentOf(step)].feet+glm::vec3(.6f,1.2f,0);
            else if (verb == "salvar") results.push_back(game.save(player,view,nullptr));
            else if (verb == "arquivo") results.push_back(contents());
            else if (verb == "adulterar") {
                auto document = Json::parse(contents());
                document.at(Json::json_pointer(step.at("campo").get<std::string>())) = step.at("valor");
                std::ofstream(game.file(), std::ios::binary) << document.dump();
            } else if (verb == "recarregar") {
                // Outro pacote, ou nenhum: a máquina que a carga cria nasce com ele, como na partida candidata.
                if (const auto other = step.find("pacote"); other != step.end())
                    player.cognitivePackage = other->is_null() ? nullptr : std::make_shared<const intelligence::Package>(
                        intelligence::Package::load(other->get<std::string>()));
                const auto error = game.load(player,view,incident,game);
                results.push_back(error);
                game.finishLoad(player,view,audio,{},error);
                if (!error.empty()) return;
                game.inhabit(acoustics); // Como Incident::restored.
                game.behave(player,view,0);
            } else throw std::runtime_error("passo desconhecido: " + verb);
        };
        const auto& steps = fixture.at("passos");
        std::size_t next = 0;
        const int total = int(fixture.at("segundos").get<double>()*60), every = fixture.at("amostra");
        for (int tick = 0; tick < total; ++tick) {
            for (; next < steps.size() && steps[next].at("tick") == tick; ++next) act(steps[next]);
            frame();
            if (tick % every == 0) sample();
            if (!player.failure().empty()) throw std::runtime_error(std::string(player.failure()));
        }
    } else if (mode == "banco") {
        Incident incident({}, gpu, acoustics, audio, spec);
        auto& venn = static_cast<VennCase&>(game);
        venn.consequences_.change(Mara, Physical::Dead, Cause::Creature);
        venn.consequences_.applyDamageSource(kP06ReserveSite, 4);
        venn.consequences_.creatureKilled();
        venn.consequences_.evaluateOutcome();
        game.story().finish("parcial", "");
        out["rota_banco"] = venn.consequences_.paymentRoute() == P06PaymentRoute::Bank;
        out["save"] = game.save(player, view, nullptr);
        const auto stepFrames = [&](int count) {
            constexpr float dt = 1.f / 60.f;
            for (int i = 0; i < count; ++i) {
                player.circuits(view, dt);
                game.advance(player, view, audio, incident, dt, [&] {
                    for (Domain* domain : systems.domains) domain->advance(dt);
                });
            }
        };
        session.refusePay = true;
        stepFrames(300);
        out["tentativas_5s"] = session.payAttempts;
        out["recebido_5s"] = game.received();
        stepFrames(120);
        out["tentativas_7s"] = session.payAttempts;
        out["recebido_7s"] = game.received();
        session.refusePay = false;
        stepFrames(360);
        out["tentativas_depois"] = session.payAttempts;
        out["recebido_depois"] = game.received();
        out["pago_pct"] = venn.consequences_.paidPercent();
        stepFrames(420);
        out["tentativas_final"] = session.payAttempts;
    } else if (mode == "desfecho") {
        out["aberto"] = game.fact("a_receber");
        game.story().finish(result, "");
        out["a_receber"] = game.fact("a_receber");
        out["contrato"] = game.payout();
        for (const auto& line : game.reportLines()) out["relatorio"].push_back(line.text);
    } else if (mode == "salvar") {
        out["feedback"] = game.save(player, view, nullptr);
    } else if (mode == "carregar") {
        // Sem GPU nem acústica: o Incident dublê só guarda as referências, e a carga não as usa.
        Incident incident({}, gpu, acoustics, audio, spec);
        out["inventario_antes"] = game.inventory();
        const glm::vec3 before = player.feet();
        out["feedback"] = game.load(player, view, incident,game);
        out["caso_jogador"] = game.who().id;
        out["jogador"] = player.who().id;
        out["inventario"] = game.inventory();
        out["posicao_antes"] = vec2(before);
        out["posicao_depois"] = vec2(player.feet());
        out["nota"] = note.text;
        Json left;
        for (const auto& domain : opened) if (domain->key() == "itens") domain->save(left);
        out["postos"] = left.value("colocados", Json::array());
    } else if (mode == "novo") {
        out["inventario"] = game.inventory();
    } else {
        throw std::runtime_error("modo desconhecido: " + mode);
    }
    std::printf("%s\n", out.dump().c_str());
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
