// Banco de prova do save do personagem (`caso.jogador`): o Case de verdade grava e carrega uma sessão numa sala sintética.
// Som, GPU e Incident são dublês de ligação; a pasta de salvamento vem de VIGILIA_PASTA_SALVA, nunca a do jogador.
// Compilado e conferido por test_case_save.py. Uso: `probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]`; sai uma
// linha JSON. `salvar` grava de (5, 5); `carregar` começa de (12, 20), para o load mostrar a posição que restaura. A nota é
// o estado de um sistema da cena, que só existe com o argumento.
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_surface.h>

// Sem o `private` no caminho: o probe lê o inventário do Case de verdade, como panel_probe.cpp.
#define private public
#include "../venn/acoustics.hpp"
#include "../venn/audio.hpp"
#include "../venn/case.hpp"
#include "../venn/domain.hpp"
#include "../venn/exploration.hpp"
#include "../venn/playable.hpp"
#include "../venn/incident.hpp"
#include "../venn/ragdoll.hpp"
#include "../venn/renderer.hpp"
#include "../venn/rubble.hpp"
#undef private
#include "../venn/domains/all.hpp"
#include "../venn/dust.hpp"
#include "../venn/scene_targets.hpp"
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

// Dublês de SDL e de física: o Jolt e as imagens não entram no banco de prova (compile_probe não liga bibliotecas).
// Nenhum escombro ou queda existe aqui; o que pedir a física ou a imagem falha alto ou recusa.
extern "C" const char* SDL_GetError() { return "SDL indisponível neste banco de prova"; }
extern "C" SDL_Surface* SDL_CreateSurfaceFrom(int, int, SDL_PixelFormat, void*, int) { return nullptr; }
extern "C" void SDL_DestroySurface(SDL_Surface*) {}
extern "C" SDL_Surface* SDL_ConvertSurface(SDL_Surface*, SDL_PixelFormat) { return nullptr; }
extern "C" bool SDL_SavePNG(SDL_Surface*, const char*) { return false; }
extern "C" std::uint64_t SDL_GetTicksNS() { return 0; }
extern "C" SDL_Surface* SDL_LoadPNG(const char*) { return nullptr; }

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
bool Rubble::clear(glm::vec3, glm::vec3, float) { intact(); }

struct Demolition::Impl {};
Demolition::Demolition(std::unique_ptr<Impl> data) : impl(std::move(data)) {}
Demolition::~Demolition() = default;
Demolition::Demolition(Demolition&&) noexcept = default;
Demolition Demolition::load(const std::filesystem::path&, const std::filesystem::path&) { intact(); }
Demolition::Result Demolition::rebuild(std::span<const Impact>, size_t, uint32_t) { intact(); }
bool Demolition::embed(glm::vec3&, float) const { intact(); }

namespace ragdoll {
struct Falls::Impl {};
Falls::Falls() : impl(std::make_unique<Impl>()) {}
Falls::~Falls() = default;
void Falls::clear() {}
bool Falls::has(std::string_view) const { return false; }
std::optional<glm::vec3> Falls::hips(std::string_view) const { return std::nullopt; }
nlohmann::json Falls::save() const { throw std::logic_error("quedas sem física neste banco de prova"); }
void Falls::load(const nlohmann::json&, const std::function<const Rig*(std::string_view model)>&, const Room&, const View&) {
    throw std::logic_error("quedas sem física neste banco de prova");
}
} // namespace ragdoll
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
const char* padHint(const char* text) { return text; }
const char* padHint(const char* keyboard, const char*) { return keyboard; }
const char* padKeys(const char* text) { return text; }
const char* padGuide() { return nullptr; }

namespace {
// Sala de 40 x 60 m. `ana` é a escolhida da cena quando `comAna`; ela não carrega a câmera de vigilância.
Room cena(bool comAna) {
    Room room;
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

// Sala do dublê de Incident: o Case interno só precisa de uma sala válida.
const Room& scenario() {
    static const Room room = cena(true);
    return room;
}
} // namespace

// Dublê de ligação do Incident: o real precisa de GPU e de som. A carga só pede o rebuild, que aqui não muda nada.
Incident::Incident(const std::filesystem::path&, Renderer& target, Acoustics& paths, Audio&, const OccurrenceSpec& spec)
    : game(scenario(), spec, usualPlayable()), renderer(target), acoustics(paths), ruins_(target, Demolition(std::unique_ptr<Demolition::Impl>{}), 0) {}
void Incident::rebuild(std::vector<Case::Impact>&, bool, const Rubble::Snapshot*) {}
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
    double step() const override { return 0; }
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
    bool pay(std::string_view, std::string_view, double value) override { return game.recordPayment(int(value)); }
    double fact(std::string_view name) const override { return game.fact(name); }
    const Case& game;
    double marcha = 1;
    double ate = never;
};
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3) throw std::runtime_error("uso: probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]");
    Playable usual;
    usual.id = "bane";
    usual.name = "Bane";
    setUsualPlayable(usual); // O personagem de sempre do teste: o id, sem corpo próprio.
    const std::string mode = argv[1];
    bool comAna = true;
    bool comNota = false;
    Note note;
    for (int i = 3; i < argc; ++i) {
        const std::string_view extra = argv[i];
        if (extra == "sem-ana") comAna = false;
        else if (extra.starts_with("nota=")) {
            note.text = extra.substr(5);
            comNota = true;
        } else throw std::runtime_error("argumento desconhecido: " + std::string(extra));
    }
    Room room = cena(comAna);
    canvas.room = &room;
    const OccurrenceSpec spec = occurrence();
    Case game(room, spec, Case::playerIn(room, argv[2]));
    ProbeSession session(game);
    ProbeClock clock(game);
    View view = mode == "carregar" ? viewAt(12, 20) : viewAt(5, 5);
    Exploration player(room, view, game.who());
    // Acústica e poeira o domínio só guarda por referência: ficam em espaço sem construtor.
    alignas(Acoustics) std::byte acousticsSlot[sizeof(Acoustics)];
    alignas(DustEffects) std::byte dustSlot[sizeof(DustEffects)];
    Renderer gpu(nullptr, false, false);
    Acoustics& acoustics = *reinterpret_cast<Acoustics*>(acousticsSlot);
    DustEffects& dust = *reinterpret_cast<DustEffects*>(dustSlot);
    SceneTargets targets;
    targets.open(player, room, view, [](std::string_view, glm::vec3, float, float) {});
    Audio audio;
    Systems systems;
    systems.session = &session;
    systems.clock = &clock;
    systems.targets = &targets;
    if (comNota) systems.domains.push_back(&note);
    const std::filesystem::path package;
    const SceneStage stage{systems, player, gpu, acoustics, audio, view, dust, package, targets, nullptr};
    std::vector<std::unique_ptr<Domain>> opened;
    for (const OpenDomain make : {openItems, openHouse, openPeople, openStory}) {
        opened.push_back(make(stage));
        systems.domains.push_back(opened.back().get());
    }
    player.join(&systems);
    // Como no jogo: `arrive` liga o Case ao sistema da cena antes do save e do load.
    game.arrive(player);
    systems.items->change("camera", Items::hand, 1); // Ana não a carrega.
    Json out{{"quem", game.who().id}};
    if (mode == "salvar") {
        out["feedback"] = game.save(player, view, nullptr);
    } else if (mode == "carregar") {
        // Sem GPU nem acústica: o Incident dublê só guarda as referências, e a carga não as usa.
        Incident incident({}, gpu, acoustics, audio, spec);
        out["inventario_antes"] = game.inventory();
        const glm::vec3 before = player.feet();
        out["feedback"] = game.load(player, view, incident);
        out["caso_jogador"] = game.who().id;
        out["jogador"] = player.who().id;
        out["inventario"] = game.inventory();
        out["posicao_antes"] = vec2(before);
        out["posicao_depois"] = vec2(player.feet());
        out["nota"] = note.text;
        Json left;
        opened.front()->save(left);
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
