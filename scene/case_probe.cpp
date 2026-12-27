// Banco de prova do save do personagem (`caso.jogador`): o Case de verdade grava e carrega uma sessão numa sala sintética.
// Som, GPU e Incident são dublês de ligação; a pasta de salvamento vem de VIGILIA_PASTA_SALVA, nunca a do jogador.
// Compilado e conferido por test_case_save.py. Uso: `probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]`; sai uma
// linha JSON. `salvar` grava de (5, 5); `carregar` começa de (12, 20), para o load mostrar a posição que restaura. A nota é
// o estado de um sistema da cena, que só existe com o argumento.
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_surface.h>

// Sem o `private` no caminho: o probe lê o inventário e o feedback do Case de verdade, como panel_probe.cpp.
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
extern "C" SDL_Surface* SDL_LoadPNG(const char*) { return nullptr; }

namespace venn {
struct Rubble::Impl {};
Rubble::~Rubble() = default;
Rubble::Snapshot Rubble::snapshot() const { throw std::logic_error("escombro sem física neste banco de prova"); }

struct Demolition::Impl {};
Demolition::Demolition(std::unique_ptr<Impl> data) : impl(std::move(data)) {}
Demolition::~Demolition() = default;
Demolition::Demolition(Demolition&&) noexcept = default;

namespace ragdoll {
struct Falls::Impl {};
Falls::Falls() : impl(std::make_unique<Impl>()) {}
Falls::~Falls() = default;
void Falls::clear() {}
bool Falls::has(std::string_view) const { return false; }
nlohmann::json Falls::save() const { throw std::logic_error("quedas sem física neste banco de prova"); }
void Falls::load(const nlohmann::json&, const std::function<const Rig*(std::string_view model)>&, const Room&, const View&) {
    throw std::logic_error("quedas sem física neste banco de prova");
}
} // namespace ragdoll
} // namespace venn

namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;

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
    : game(scenario(), spec, usualPlayable()), renderer(target), acoustics(paths), ruins(target, Demolition(std::unique_ptr<Demolition::Impl>{}), 0) {}
void Incident::rebuild(std::vector<Case::Impact>&, bool, const Rubble::Snapshot*) {}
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
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3) throw std::runtime_error("uso: probe salvar|carregar|novo <quem> [sem-ana] [nota=TEXTO]");
    Playable usual;
    usual.id = "bane";
    usual.name = "Bane";
    setUsualPlayable(usual); // O personagem de sempre do teste: o id, sem corpo próprio.
    const std::string mode = argv[1];
    bool comAna = true;
    Note note;
    Systems systems;
    for (int i = 3; i < argc; ++i) {
        const std::string_view extra = argv[i];
        if (extra == "sem-ana") comAna = false;
        else if (extra.starts_with("nota=")) {
            note.text = extra.substr(5);
            systems.domains = {&note};
        } else throw std::runtime_error("argumento desconhecido: " + std::string(extra));
    }
    const Room room = cena(comAna);
    const OccurrenceSpec spec = occurrence();
    Case game(room, spec, Case::playerIn(room, argv[2]));
    View view = mode == "carregar" ? viewAt(12, 20) : viewAt(5, 5);
    Exploration player(room, view, game.who());
    player.join(&systems);
    Json out{{"quem", game.who().id}};
    if (mode == "salvar") {
        game.save(player, view, nullptr);
        out["feedback"] = game.feedback_;
    } else if (mode == "carregar") {
        // Sem GPU nem acústica: o Incident dublê só guarda as referências, e a carga não as usa.
        alignas(Renderer) std::byte rendererSlot[sizeof(Renderer)];
        alignas(Acoustics) std::byte acousticsSlot[sizeof(Acoustics)];
        Renderer& gpu = *reinterpret_cast<Renderer*>(rendererSlot);
        Acoustics& acoustics = *reinterpret_cast<Acoustics*>(acousticsSlot);
        Audio audio;
        Incident incident({}, gpu, acoustics, audio, spec);
        out["inventario_antes"] = game.inventory_.toJson();
        const glm::vec3 before = player.feet();
        game.load(player, view, incident);
        out["caso_jogador"] = game.who().id;
        out["jogador"] = player.who().id;
        out["inventario"] = game.inventory_.toJson();
        out["posicao_antes"] = vec2(before);
        out["posicao_depois"] = vec2(player.feet());
        out["feedback"] = game.feedback_;
        out["nota"] = note.text;
    } else if (mode == "novo") {
        out["inventario"] = game.inventory_.toJson();
    } else {
        throw std::runtime_error("modo desconhecido: " + mode);
    }
    std::printf("%s\n", out.dump().c_str());
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
