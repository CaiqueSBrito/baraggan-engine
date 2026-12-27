#include "renderer.hpp"
#include "acoustics.hpp"
#include "audio.hpp"
#include "avatar.hpp"
#include "exploration.hpp"
#include "population.hpp"
#include "fallen.hpp"
#include "case_actions.hpp"
#include "gamepad.hpp"
#include "lens.hpp"
#include "blueprint.hpp"
#include "editor.hpp"
#include "replay.hpp"
#include "profile.hpp"
#include "trace.hpp"
#include "incident.hpp"
#include "navigation.hpp"
#include "occurrence_spec.hpp"
#include "pilot.hpp"
#include "weather.hpp"
#include "dust.hpp"
#include "theme.hpp"
#include "packages.hpp"
#include "settings.hpp"
#include "title.hpp"
#include "domains/all.hpp"
#include "scene_targets.hpp"
#include "session.hpp"
#include "player_actions.hpp"
#include "systems.hpp"
#include "nodes/casa.hpp"
#include "nodes/caso.hpp"
#include "nodes/energia.hpp"
#include "nodes/tela.hpp"
#include "nodes/pessoas.hpp"
#include <filesystem>
#ifdef VIGILIA_DEVELOPMENT
#include "live.hpp"
#include "case_control.hpp"
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
namespace {
constexpr float intensity[] = {0.f, .62f, 1.f};

// Comandos da exploração livre no controle; os da ocorrência estão em case_actions.hpp.
constexpr PadBinding freeButtons[]{
    {PadButton::A, SDL_SCANCODE_E, "Interagir"},
    {PadButton::Y, SDL_SCANCODE_F, "Lanterna"},
    {PadButton::RB, SDL_SCANCODE_G, "Arrastar (segure)"},
    {PadButton::Back, SDL_SCANCODE_F1, "Painel"},
    {PadButton::Start, SDL_SCANCODE_PAUSE, "Pausa"},
};
constexpr PadChoice freeChoices[]{
    {SDL_SCANCODE_T, "Período"}, {SDL_SCANCODE_C, "Clima"}, {SDL_SCANCODE_R, "Restaurar"}, {SDL_SCANCODE_UNKNOWN, "Fechar"},
};
constexpr PadPage freeWheel[]{{"Casa", freeChoices}};
constexpr PadMap freePad{freeButtons, freeWheel};

struct Options {
    bool benchmark{}, validation{}, panel = true, flashlight{}, blackout{}, bloom{}, headless{}, cast{};
    int period = 0, sky = 1;
    int editorFd = -1, liveFd = -1, debug = 0;
    const char* packages = nullptr;
    const char* package = nullptr;
    const char* rescue = nullptr;
    const char* occurrence = nullptr;
    const char* game = nullptr;
    std::string routeMode, routePath, room;
    const char* overlay = nullptr;
    const char* profile = nullptr;
    double time = -1;
    float focus = 0; // Metros; zero deixa o foco com a cena.
    const char* capture = nullptr;
    Upscale upscale = Upscale::Off;
    bool dlssSet{};
    bool rays{}; // Reflexos por raios nesta partida.
    int width = 0, height = 0;
    std::optional<Pose> pose;
};

void parseSize(std::string_view text, int& width, int& height) {
    const auto sep = text.find_first_of("xX");
    if (sep == text.npos || sep == 0 || sep + 1 >= text.size())
        throw std::runtime_error("--size requer LARGURAxALTURA (ex.: 1280x720)");
    const auto a = text.substr(0, sep), b = text.substr(sep + 1);
    auto [pa, ea] = std::from_chars(a.data(), a.data() + a.size(), width);
    auto [pb, eb] = std::from_chars(b.data(), b.data() + b.size(), height);
    if (ea != std::errc{} || pa != a.data() + a.size() || eb != std::errc{} || pb != b.data() + b.size() ||
        width < 320 || width > 7680 || height < 320 || height > 7680)
        throw std::runtime_error("--size requer dois inteiros entre 320 e 7680 separados por 'x'");
}

glm::vec3 parseCoords(int argc, char** argv, int& i, std::string_view flag) {
    if (i + 3 >= argc)
        throw std::runtime_error(std::string(flag) + " requer três coordenadas X Y Z em metros");
    glm::vec3 value{};
    for (int axis = 0; axis < 3; ++axis) {
        std::string_view text = argv[++i];
        if (text.size() > 1 && text[0] == '+' && text[1] != '+' && text[1] != '-') text.remove_prefix(1);
        float number = 0.f;
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
        if (ec != std::errc{} || ptr != text.data() + text.size() || !std::isfinite(number))
            throw std::runtime_error(std::string(flag) + " requer três coordenadas numéricas finitas (X Y Z)");
        value[axis] = number;
    }
    return value;
}

Options parse(int argc, char** argv) {
    Options opts;
    std::optional<glm::vec3> eye, look;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--benchmark") opts.benchmark = true;
        else if (arg == "--validation") opts.validation = true;
        else if (arg == "--no-hud") opts.panel = false;
        else if (arg == "--headless") opts.headless = true;
        else if (arg == "--cast") opts.cast = true;
        else if (arg == "--flashlight") opts.flashlight = true;
        else if (arg == "--blackout") opts.blackout = true;
        else if (arg == "--bloom") opts.bloom = true;
        else if (arg == "--focus" && i+1 < argc) {
            const std::string_view text = argv[++i];
            const auto [end,error] = std::from_chars(text.data(),text.data()+text.size(),opts.focus);
            if (error != std::errc{} || end != text.data()+text.size() || !(opts.focus > 0 && opts.focus < 1000))
                throw std::runtime_error("--focus requer a distância do foco, em metros");
        }
        else if (arg == "--dlss" && i+1 < argc) {
            const auto found = std::ranges::find(upscaleKeys,std::string_view(argv[++i]));
            if (found == upscaleKeys.end())
                throw std::runtime_error("--dlss requer off, native, quality, balanced ou performance");
            opts.upscale = Upscale(found-upscaleKeys.begin());
            opts.dlssSet = true;
        }
        else if (arg == "--raios") opts.rays = true;
        else if (arg == "--jogo" && i+1 < argc) opts.game = argv[++i];
        else if (arg == "--size" && i+1 < argc) parseSize(argv[++i], opts.width, opts.height);
        else if (arg == "--profile" && i+1 < argc) {
            opts.profile = argv[++i];
            opts.benchmark = true;
        } else if (arg == "--camera" && i+1 < argc) opts.room = argv[++i];
        else if (arg == "--eye") eye = parseCoords(argc, argv, i, arg);
        else if (arg == "--look") look = parseCoords(argc, argv, i, arg);
        else if (arg == "--packages") {
            if (i + 1 >= argc || !argv[i + 1][0])
                throw std::runtime_error("--packages requer a pasta dos pacotes");
            opts.packages = argv[++i];
        }
        else if (arg == "--package" && i+1 < argc) opts.package = argv[++i];
        else if (arg == "--resgate" && i+1 < argc) opts.rescue = argv[++i];
        else if (arg == "--ocorrencia" && i+1 < argc) opts.occurrence = argv[++i];
        else if (arg == "--overlay" && i+1 < argc) opts.overlay = argv[++i];
        else if ((arg == "--record" || arg == "--play" || arg == "--verify" || arg == "--scenario") && i+1 < argc) {
            if (!opts.routeMode.empty()) throw std::runtime_error("Use um percurso por execução");
            opts.routeMode = arg.substr(2);
            opts.routePath = argv[++i];
        } else if ((arg == "--editor-fd" || arg == "--debug"
#ifdef VIGILIA_DEVELOPMENT
                    || arg == "--live-fd"
#endif
                    ) && i+1 < argc) {
            auto& value = arg == "--editor-fd" ? opts.editorFd :
                          arg == "--debug" ? opts.debug : opts.liveFd;
            std::string_view text = argv[++i];
            auto end = text.data()+text.size();
            auto [ptr, ec] = std::from_chars(text.data(),end,value);
            if (ec != std::errc{} || ptr != end || value < 0 || (arg == "--debug" && value > 12))
                throw std::runtime_error("Valor inválido para " + std::string(arg));
        }
        else if (arg == "--period" && i + 1 < argc) {
            std::string_view period = argv[++i];
            if (period == "day") opts.period = 0;
            else if (period == "dusk") opts.period = 1;
            else if (period == "night") opts.period = 2;
            else throw std::runtime_error("--period requer day, dusk ou night");
        }
        else if (arg == "--weather" && i + 1 < argc) {
            std::string_view sky = argv[++i];
            if (sky == "dry") opts.sky = 0;
            else if (sky == "rain") opts.sky = 1;
            else if (sky == "storm") opts.sky = 2;
            else throw std::runtime_error("--weather requer dry, rain ou storm");
        }
        else if (arg == "--time" && i + 1 < argc) {
            std::string_view text = argv[++i];
            auto end = text.data() + text.size();
            auto [ptr, ec] = std::from_chars(text.data(), end, opts.time);
            if (ec != std::errc{} || ptr != end || !(opts.time >= 0 && opts.time <= 86400))
                throw std::runtime_error("--time requer segundos entre 0 e 86400");
        }
        else if (arg == "--capture" && i + 1 < argc && std::string_view(argv[i+1]).ends_with(".png"))
            opts.capture = argv[++i];
        else throw std::runtime_error("Uso: ./engine/run [--validation] [--benchmark | --capture arquivo.png] "
                                      "[--headless] [--no-hud] [--cast] [--flashlight] [--blackout] [--bloom] [--focus METROS] [--period day|dusk|night] "
                                      "[--camera CÔMODO | --eye X Y Z --look X Y Z] "
                                      "[--dlss off|native|quality|balanced|performance] [--raios] "
                                      "[--weather dry|rain|storm] [--time segundos]");
    }
    if (opts.game && (opts.benchmark || opts.capture || !opts.routeMode.empty() ||
        opts.editorFd >= 0 || opts.package || opts.occurrence || opts.rescue))
        throw std::runtime_error("--jogo é incompatível com --benchmark, --capture, percursos, editor, caso e --package");
    if (opts.game) opts.panel = false;
    if (int(opts.benchmark) + int(opts.capture != nullptr) + int(!opts.routeMode.empty()) +
        int(opts.editorFd >= 0) + int(opts.liveFd >= 0 || opts.occurrence != nullptr) > 1 || (opts.rescue && opts.liveFd >= 0))
        throw std::runtime_error("Modos de execução incompatíveis");
    if (eye.has_value() != look.has_value())
        throw std::runtime_error("--eye e --look devem ser informados juntos");
    if (eye && !opts.room.empty())
        throw std::runtime_error("Use --camera ou --eye/--look, não ambos");
    if (eye) opts.pose = lookPose(*eye, *look);
    if ((opts.debug || !opts.room.empty() || opts.pose || opts.overlay) && !opts.capture)
        throw std::runtime_error("Câmera e inspeção gráfica requerem --capture");
    if (opts.rescue && !opts.occurrence) throw std::runtime_error("--resgate requer --ocorrencia MANIFESTO");
    if (opts.headless && !opts.capture && !opts.benchmark && !opts.rescue && opts.liveFd < 0 &&
        (opts.routeMode.empty() || opts.routeMode == "record"))
        throw std::runtime_error("--headless requer execução automática: --capture, --benchmark, --resgate ou percurso gravado");
    if (opts.occurrence) {
        opts.period = 2;
        opts.panel = false;
    }
    const bool kitchen = opts.routeMode == "scenario" && opts.routePath == "cozinha_quintal";
    if (!opts.routeMode.empty() && !kitchen && (opts.period != 0 || opts.sky != 1 || opts.flashlight))
        throw std::runtime_error("Percursos partem do estado padrão");
    if (opts.benchmark && (opts.capture || opts.flashlight))
        throw std::runtime_error("--benchmark já percorre os dois estados da lanterna e não grava PNG");
    if (opts.time >= 0 && !opts.capture) throw std::runtime_error("--time requer --capture");
    if (opts.cast && !opts.capture && !opts.benchmark) throw std::runtime_error("--cast requer --capture ou --benchmark");
    return opts;
}

// O relâmpago e o trovão vêm do gerador de tempestade (weather.hpp), fiel ao
// VennStorm da Unity; discharge() foi removido junto com o parâmetro strike.

struct Camera {
    View view;
    bool looking = false;
    float mouseSensitivity = 1.f;
    bool invertY = false;
    int period, sky, destination;
    bool flashes = true;
    glm::vec3 origin{};
    float progress = 1;
    Weather weather;
    StormThunder thunder;

    Camera(const View& initial, const Options& opts)
        : view(initial), period(opts.period), sky(opts.sky), destination(period) {
        view.daylight = glm::vec3(0);
        view.daylight[period] = 1;
        view.rain = view.wetness = intensity[sky];
        view.time = std::max(0.,opts.time);
        view.flashlight = opts.flashlight;
        view.mains = !opts.blackout;
        view.bloom = opts.bloom;
        if (opts.focus > 0) view.focus = {opts.focus,Lens::talk};
        view.upscale = opts.upscale;
        view.rays = opts.rays;
        view.debug = opts.debug;
        view.overlay = opts.overlay;
    }

    void advance(double seconds) {
        const double previousTime = view.time;
        view.time += seconds;
        if (destination != period) {
            destination = period;
            origin = view.daylight; // Trocar de ideia no meio do crepúsculo não corta a luz.
            progress = 0;
        }
        float dt = float(seconds);
        if (progress < 1) {
            progress = std::min(1.f,progress + dt / 5.f);
            glm::vec3 target(0);
            target[period] = 1;
            view.daylight = glm::mix(origin,target,glm::smoothstep(0.f,1.f,progress));
        }
        view.rain += std::clamp(intensity[sky] - view.rain,-dt*.46f,dt*.46f);
        view.wetness += std::clamp(view.rain - view.wetness,-dt*.075f,dt*.18f);
        const auto storm = weather.evaluate(previousTime, view.time, view.rain);
        const bool storming = flashes && sky == 2;
        view.lightning = storming ? storm.lightning : 0;
        thunder = storming ? storm.thunder : StormThunder{};
    }

    // Na ocorrência, F, T e C são teclas do jogo.
    void key(SDL_Scancode key, bool& panel, bool inCase) {
        switch (key) {
        case SDL_SCANCODE_F1: panel = !panel; break;
        case SDL_SCANCODE_F: if (!inCase) view.flashlight = !view.flashlight; break;
        case SDL_SCANCODE_T: if (!inCase) period = (period + 1) % 3; break;
        case SDL_SCANCODE_C: if (!inCase) sky = (sky + 1) % 3; break;
        default: break;
        }
    }

    void event(const SDL_Event& event, bool& panel, bool still, bool inCase) {
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) key(event.key.scancode, panel, inCase);
        if (!still) follow(event);
    }

    // Edição: o cursor fica livre, e a vista gira só com o botão direito segurado.
    void drag(SDL_Window* window, const SDL_Event& event, bool over) {
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_RIGHT &&
            over && !ImGui::GetIO().WantCaptureMouse) look(window, true);
        if ((event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_RIGHT) ||
            event.type == SDL_EVENT_WINDOW_FOCUS_LOST) look(window, false);
        follow(event);
    }

    // Prende o cursor na janela e entrega o mouse ao olhar, ou o devolve aos painéis.
    void look(SDL_Window* window, bool on) {
        if (looking == on) return;
        const bool changed = SDL_SetWindowRelativeMouseMode(window, on);
        looking = on && changed;
        // Preso, o cursor não pode continuar sobre um botão.
        if (looking) ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }

    void follow(const SDL_Event& event) {
        if (looking && event.type == SDL_EVENT_MOUSE_MOTION)
            turn({.002f * mouseSensitivity * event.motion.xrel,
                  .002f * mouseSensitivity * (invertY ? -1.f : 1.f) * event.motion.yrel});
    }

    // Radianos para a direita e para baixo.
    void turn(glm::vec2 by) {
        const float yaw = std::atan2(view.forward.x, -view.forward.z) + by.x;
        const float pitch = std::clamp(std::asin(view.forward.y) - by.y, -1.55f, 1.55f);
        view.forward = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
    }
};

Movement movement() {
    const auto keys = SDL_GetKeyboardState(nullptr);
    return {{float(keys[SDL_SCANCODE_D] - keys[SDL_SCANCODE_A]),
             float(keys[SDL_SCANCODE_W] - keys[SDL_SCANCODE_S])},
            keys[SDL_SCANCODE_LSHIFT], keys[SDL_SCANCODE_LCTRL], keys[SDL_SCANCODE_G]};
}

double residentMiB() {
    // VmRSS do processo, não a capacidade de memória do sistema.
    auto file = std::fopen("/proc/self/status", "r");
    if (!file) return 0;
    char line[256];
    unsigned long kib = 0;
    while (std::fgets(line, sizeof(line), file))
        if (std::sscanf(line, "VmRSS: %lu", &kib) == 1) break;
    std::fclose(file);
    return kib / 1024.;
}

double onePercentLow(const std::vector<double>& sorted) {
    const size_t worst = (sorted.size() + 99) / 100;
    return 1000. * worst / std::accumulate(sorted.end() - worst, sorted.end(), 0.);
}

struct Monitor {
    std::vector<double> times;
    double elapsed = 0, fps = 0, low = 0, rss = 0;

    void sample(double ms, Renderer& renderer) {
        times.push_back(ms);
        elapsed += ms;
        if (elapsed < 1000.) return;
        std::ranges::sort(times);
        fps = times.size() * 1000. / elapsed;
        low = onePercentLow(times);
        rss = residentMiB();
        renderer.refreshMemory();
        times.clear();
        elapsed = 0;
    }
};

struct FrameLimit {
    static constexpr int rates[] = {0, 60, 90, 120, 144, 200};
    int preset = 0, custom = 165;
    uint64_t interval = 0;

    int currentFps() const { return preset < IM_ARRAYSIZE(rates) ? rates[preset] : custom; }

    void setFps(int fps) {
        const int valid = (fps == 0 || (fps >= 10 && fps <= 1000)) ? fps : 0;
        const auto found = std::ranges::find(rates, valid);
        if (found != std::end(rates)) preset = int(found - std::begin(rates));
        else {
            preset = IM_ARRAYSIZE(rates);
            custom = valid;
        }
        interval = frameIntervalNs(valid);
    }

    bool controls() {
        static constexpr const char* labels[] = {
            "Sem limite", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "200 FPS", "Personalizado"
        };
        static_assert(IM_ARRAYSIZE(labels) == IM_ARRAYSIZE(rates) + 1);
        ImGui::SetNextItemWidth(165);
        bool changed = ImGui::Combo("Limite de FPS", &preset, labels, IM_ARRAYSIZE(labels));
        const bool manual = preset == IM_ARRAYSIZE(rates);
        if (manual) {
            ImGui::SetNextItemWidth(165);
            if (ImGui::InputInt("FPS (10 a 1000)", &custom, 1, 10)) {
                custom = std::clamp(custom, 10, 1000);
                changed = true;
            }
        }
        if (changed) interval = frameIntervalNs(currentFps());
        return changed;
    }

    // `least` é o menor intervalo aceito neste quadro, qualquer que seja o limite escolhido.
    uint64_t finish(uint64_t previous, uint64_t least) const {
        const auto now = SDL_GetTicksNS();
        const auto elapsed = now - previous;
        const auto interval = std::max(this->interval,least);
        // A apresentação já pode ter consumido parte ou todo o intervalo.
        if (elapsed >= interval) return now;
        SDL_DelayPrecise(interval - elapsed);
        return SDL_GetTicksNS();
    }
};

// `top` é a altura ocupada pela barra do teste do editor; zero no jogo.
void panel(Renderer& renderer, FrameLimit& limit, Camera& camera, const Monitor& stats, float top = 0,
           Settings* active = nullptr, Settings* persisted = nullptr, bool* dirty = nullptr) {
    const auto& m = renderer.metrics;
    auto& view = camera.view;
    ImGui::SetNextWindowSizeConstraints({0,0}, {FLT_MAX, ImGui::GetIO().DisplaySize.y - top - 36.f});
    ImGui::SetNextWindowPos({18, top + 18}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(.91f);
    ImGui::Begin("VIGÍLIA  /  ENGINE " VIGILIA_VERSION, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);
    if (const auto at = ImGui::GetWindowPos(); at.y < top) ImGui::SetWindowPos({at.x, top});
    const auto* zone = renderer.room().zone(view.eye);
    ImGui::TextColored({.94f,.75f,.48f,1}, "%s", zone ? zone->name : "Exterior");
    ImGui::Text("%s", m.adapter.c_str());
    ImGui::Text("%u x %u    %u / %u triângulos", m.width, m.height, m.visibleTriangles, m.triangles);
    if (m.innerWidth != m.width) ImGui::Text("Cena em %u x %u", m.innerWidth, m.innerHeight);
    ImGui::TextDisabled("%u lotes ocultos   Páginas: %u entradas, %u saídas", m.occluded, m.uploads, m.evictions);
    ImGui::Separator();
    if (stats.fps > 0.)
        ImGui::Text("%.1f FPS   %.2f ms   1%% low %.1f FPS", stats.fps, 1000./stats.fps, stats.low);
    else ImGui::TextUnformatted("Aquecendo...");
    ImGui::Text("Envio CPU  %.2f ms     GPU  %.2f ms", m.cpuMs, m.gpuMs);
    ImGui::TextDisabled("Sombras %.2f ms    Materiais %.2f ms", m.shadowsMs, m.surfacesMs);
    ImGui::TextDisabled("Luz     %.2f ms    Saída     %.2f ms", m.lightingMs, m.resolveMs);
    ImGui::TextDisabled("Espera GPU %.2f   Imagem %.2f   Apresentar %.2f ms", m.fenceMs, m.acquireMs, m.presentMs);
    if (stats.rss > 0.) ImGui::Text("RAM do processo  %.1f MiB", stats.rss);
    else ImGui::TextDisabled("RAM do processo  indisponível");
    ImGui::Text("Alocações VMA locais  %.1f MiB", m.allocated / 1048576.);
    if (m.driverBudget) ImGui::Text("Heap local  %.0f / %.0f MiB", m.localUsage / 1048576., m.localBudget / 1048576.);
    ImGui::Separator();
    bool vsync = renderer.vsync();
    const char* unlocked = renderer.unlockedMode();
    ImGui::BeginDisabled(!unlocked);
    if (ImGui::Checkbox("VSync", &vsync)) {
        renderer.setVSync(vsync);
        if (active && persisted && dirty) { active->vsync = persisted->vsync = vsync; *dirty = true; }
    }
    ImGui::EndDisabled();
    ImGui::SameLine(185);
    ImGui::TextDisabled("%s", !unlocked ? "FIFO obrigatório" : vsync ? "FIFO" : unlocked);
    if (limit.controls() && active && persisted && dirty) {
        active->fpsLimit = persisted->fpsLimit = limit.currentFps();
        *dirty = true;
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(165);
    ImGui::Combo(padHint("Período  [T]","Período"), &camera.period, periods, IM_ARRAYSIZE(periods));
    ImGui::SetNextItemWidth(165);
    ImGui::Combo(padHint("Clima  [C]","Clima"), &camera.sky, skies, IM_ARRAYSIZE(skies));
    if (camera.sky == 2) ImGui::Checkbox("Relâmpagos", &camera.flashes);
    ImGui::Checkbox("Abajur", &view.lamp);
    ImGui::SameLine(195);
    ImGui::Checkbox(padHint("Lanterna  [F]"), &view.flashlight);
    ImGui::BeginDisabled(!view.lamp);
    ImGui::SetNextItemWidth(165);
    ImGui::SliderFloat("Altura da lâmpada", &view.bulbOffset, -.10f, .14f, "%+.2f m", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
    ImGui::Checkbox("Adaptação ocular", &view.autoExposure);
    ImGui::SetNextItemWidth(165);
    if (ImGui::SliderFloat(view.autoExposure ? "Compensação" : "Exposição", &view.exposure, .15f, 3.f, "%.2fx",
                           ImGuiSliderFlags_AlwaysClamp) && active && persisted && dirty) {
        active->brightness = persisted->brightness = view.exposure;
        *dirty = true;
    }
    ImGui::Separator();
    ImGui::Checkbox("Sombras", &view.shadows);
    ImGui::SameLine(195);
    ImGui::Checkbox("Luz indireta", &view.indirect);
    ImGui::Checkbox("Reflexos", &view.reflections);
    ImGui::SameLine(195);
    ImGui::Checkbox("Oclusão", &view.ao);
    const auto& flat = renderer.raysUnavailable();
    bool rays = view.rays && flat.empty();
    ImGui::BeginDisabled(!flat.empty() || !view.reflections);
    if (ImGui::Checkbox("Reflexos por raios",&rays)) {
        view.rays = rays;
        if (active && persisted && dirty) { active->rays = persisted->rays = rays; *dirty = true; }
    }
    ImGui::EndDisabled();
    if (!flat.empty()) ImGui::TextWrapped("%s",flat.c_str());
    ImGui::Checkbox("Atmosfera", &view.atmosphere);
    ImGui::SameLine(195);
    ImGui::BeginDisabled(view.upscale != Upscale::Off);
    ImGui::Checkbox("TAA", &view.temporal);
    ImGui::EndDisabled();
    ImGui::Checkbox("Bloom", &view.bloom);
    ImGui::SameLine(195);
    ImGui::Checkbox("Profundidade de campo", &view.depthOfField);
    const auto& unavailable = renderer.upscaleUnavailable();
    int upscale = unavailable.empty() ? int(view.upscale) : 0;
    ImGui::SetNextItemWidth(165);
    ImGui::BeginDisabled(!unavailable.empty());
    if (ImGui::Combo("DLSS",&upscale,upscaleNames.data(),int(upscaleNames.size()))) {
        view.upscale = Upscale(upscale);
        if (active && persisted && dirty) { active->dlss = persisted->dlss = view.upscale; *dirty = true; }
    }
    ImGui::EndDisabled();
    if (unavailable.empty()) ImGui::TextDisabled("%s",upscaleCredit);
    else ImGui::TextWrapped("%s",unavailable.c_str());
    ImGui::Separator();
    ImGui::TextDisabled("%s",padHint("WASD andar   Shift correr   Ctrl agachar","LS andar   {L3} correr   {B} agachar"));
    ImGui::TextDisabled("%s",padHint(top > 0 ? "Mouse olhar   E usar   G mover" : "Mouse olhar, sem o painel   E usar   G mover",
                                     "RS olhar   {A} usar   {RB} mover"));
    ImGui::TextDisabled("%s",top > 0 ? "R recomeçar   F6 pausar   Esc parar"
                                     : padHint("F5 salvar   F9 carregar   R restaurar   F1 painel   Esc sair","{LB} ações   {Start} painel"));
    ImGui::End();
}

// Pacotes de modelo das espécies que a ocorrência usa.
std::vector<std::filesystem::path> speciesPackages(const OccurrenceSpec& spec) {
    std::vector<std::filesystem::path> packages;
    for (const auto& member : spec.creatures) {
        const auto path = packagesDir() / "especies" / (member.species->id+".vig");
        if (std::ranges::contains(packages,path)) continue;
        if (!std::filesystem::exists(path))
            throw std::runtime_error("O modelo da espécie \""+member.species->id+"\" não está em "+path.string()+
                                     ". Publique a espécie de novo na aba Criaturas da Biblioteca.");
        packages.push_back(path);
    }
    return packages;
}

// Onde cada tiro acerta: as caixas das partes, na ordem da ficha.
void shapeCreatures(Habitat& creatures, const Actors& actors) {
    std::vector<Habitat::PartBox> boxes;
    for (size_t i = 0; i < creatures.size(); ++i) {
        const auto& species = creatures.creature(i).species();
        boxes.clear();
        for (const auto& bounds : actors.partBounds(species.id)) {
            const auto part = std::ranges::find(species.parts,bounds.id,&Species::Part::id);
            if (part != species.parts.end()) boxes.push_back({int(part-species.parts.begin()),bounds.low,bounds.high});
        }
        creatures.shape(species.id,boxes);
    }
}

// As criaturas de `creatures` como `Actors` as desenha.
struct CreaturePoses {
    std::vector<CreaturePose> poses;
    std::vector<std::vector<std::string_view>> lost;
    std::vector<MarkList> marks;

    std::span<const CreaturePose> operator()(const Habitat& creatures) {
        poses.clear();
        lost.resize(creatures.size());
        marks.resize(creatures.size());
        for (size_t i = 0; i < creatures.size(); ++i) {
            const auto& c = creatures.creature(i);
            const auto& species = c.species();
            lost[i].clear();
            for (size_t p = 0; p < species.parts.size(); ++p)
                if (!c.wounds().attached(int(p))) lost[i].push_back(species.parts[p].id);
            marks[i] = c.wounds().marks();
            const auto clip = c.pose();
            const bool free = clip == Species::Clip::Idle || clip == Species::Clip::Walk;
            poses.push_back({.id = creatures.id(i),.species = species.id,.feet = c.feet(),
                .orientation = c.orientation(),.action = free ? "" : idOf(clip),
                .speed = c.speed(),.hurt = float(clip == Species::Clip::Pain),.alive = c.alive(),
                .visible = c.manifested(),.lost = lost[i],.marks = marks[i]});
        }
        return poses;
    }
};

// Sem ocorrência aberta, só o que esta partida atende.
std::string buildControlsText(bool padActive, const PlayerActions* free) {
    if (padActive) if (const char* pad = padGuide()) return pad;
    if (free) return free->guide();
    static const std::string keyboard = [] {
        std::string text;
        int line = caseActions[0].line;
        for (const auto& action : caseActions) {
            if (!action.label) continue;
            if (!text.empty()) text += action.line == line ? " · " : "\n";
            text += action.label;
            line = action.line;
        }
        Devices sample;
        text += "\n";
        text += sample.controlsHelp();
        return text;
    }();
    return keyboard;
}

// Avisos e relógio do lugar para os blueprints: a ocorrência manda quando há uma; sem ela, a própria vista. A energia é sempre da vista.
// No save, em `lugar`: a energia e a dica sempre; a hora, o período e o céu, só quando não são da ocorrência.
struct Place final : Power, Screen, Clock, Domain, Session {
    Place(Case*& occurrence, Camera& scene, const std::optional<Exploration>& playing)
        : game(occurrence), camera(scene), player(playing) {}
    Place(const Place&) = delete;
    Place& operator=(const Place&) = delete;
    bool on() const override { return camera.view.mains; }
    void set(bool v) override { camera.view.mains = v; }
    void notice(std::string_view t, float seconds) override {
        if (game) game->notice(t,seconds);
        else { text = t; left = seconds; }
    }
    void hint(std::string_view t, std::string_view owner) override { tips.put(t,owner); }
    double now() const override { return game ? game->seconds() : seconds; }
    double start() const override { return game ? game->startSecond() : first; }
    double step() const override { return game ? game->step() : stepped; }
    std::string_view shown() const override { return game ? game->shown() : left > 0 ? std::string_view(text) : std::string_view{}; }
    double played() const override { return game ? double(game->state.elapsed) : seconds; }
    double pace() const override { return times; }
    // Hora do dia, de 0 a 24.
    float hour() const { return game ? game->hours() : float(std::fmod((first+seconds)/3600,24)); }
    // Começa a partida nesta hora do dia, em segundos.
    void begin(double daySecond) {
        first = daySecond;
        seconds = stepped = skipped = 0;
        hurry(1,never);
        asked.clear();
        clockPeriod = camera.period;
    }
    // Acerta a hora do dia sem mexer no tempo que já correu: nenhum prazo vence por isso.
    void adjust(double daySecond) {
        first = daySecond-seconds;
        clockPeriod = camera.period;
    }
    // Trocar o período fora da ocorrência acerta o relógio.
    void follow() { if (camera.period != clockPeriod) adjust(opening[camera.period]); }
    void advance(float dt) override {
        if (game) return; // `Case` conta o tempo dela.
        left = std::max(0.f,left-dt);
        const double before = seconds-std::exchange(skipped,0);
        seconds += double(dt)*rate*times;
        if (seconds >= until) {
            seconds = until;
            hurry(1,never);
        }
        stepped = seconds-before;
    }
    void hurry(double speed, double target) override {
        times = speed;
        until = target;
    }
    void skip(double passed) override {
        if (game) return game->skip(passed);
        seconds += passed;
        skipped += passed;
        if (seconds >= until) hurry(1,never); // Senão `advance` voltaria o relógio para `until`.
    }
    void sky(int index) override { camera.sky = index; }
    void store(const Ticket& ticket, bool saving) override {
        if (game) game->store(ticket,saving);
        else asked.push_back({ticket,saving});
    }
    std::filesystem::path file() const override { return saved ? saved() : std::filesystem::path(); }
    bool pay(std::string_view id, std::string_view receipt, double value) override {
        return game ? game->recordPayment(int(value)) : payReceipt(file(),id,receipt,value);
    }
    double fact(std::string_view name) const override { return game ? game->fact(name) : 0; }
    std::string_view tip() const override { return tips.top(); }
    void clear() {
        left = 0;
        tips.all.clear();
    }
    std::string_view key() const override { return "lugar"; }
    void save(nlohmann::json& out) const override {
        if (!tips.all.empty()) out["dicas"] = tips.all;
        out["energia"] = on();
        out["ceu"] = camera.sky;
        if (game) return;
        out["inicio"] = first;
        out["segundos"] = seconds;
        out["periodo"] = camera.period;
    }
    void check(const nlohmann::json& in) const override {
        const auto need = [](bool right) {
            if (!right) throw std::invalid_argument("a parte \"lugar\" do arquivo está errada");
        };
        need(in.is_object());
        if (const auto shown = in.find("dicas"); shown != in.end()) {
            need(shown->is_array());
            for (const auto& one : *shown) need(one.is_array() && one.size() == 2 && one[0].is_string() && one[1].is_string());
        }
        need(in.contains("energia") && in["energia"].is_boolean());
        // A partida de ocorrência anterior ao campo segue com o céu de agora.
        need(in.contains("ceu") ? in["ceu"].is_number_unsigned() && in["ceu"] < std::size(skies) : game != nullptr);
        if (game) return;
        for (const char* name : {"inicio","segundos","periodo"}) need(in.contains(name));
        need(in["inicio"].is_number() && in["segundos"].is_number() && in["segundos"] >= 0);
        need(in["periodo"].is_number_unsigned() && in["periodo"] < std::size(periods));
    }
    void load(const nlohmann::json& in) override {
        left = 0;
        tips.all.clear();
        // Sem o blueprint que a mostrou, ninguém a tiraria: a ocorrência pode ter deixado de citar a regra.
        const Machine* machine = player ? player->blueprintMachine() : nullptr;
        if (machine && in.contains("dicas")) for (const auto& one : in["dicas"]) {
            const auto& owner = one[0].get_ref<const std::string&>();
            if (machine->find(owner) != Machine::kNoInstance) hint(one[1].get_ref<const std::string&>(),owner);
        }
        camera.view.mains = in.is_null() || in["energia"].get<bool>();
        if (in.contains("ceu")) camera.sky = in["ceu"];
        if (game) return;
        if (in.is_null()) return begin(opening[camera.period]);
        first = in["inicio"];
        seconds = in["segundos"];
        camera.period = camera.destination = clockPeriod = in["periodo"];
        // Um crepúsculo salvo no meio termina a partir da luz que a vista guarda.
        camera.origin = camera.view.daylight;
        camera.progress = 0;
    }
    static constexpr double rate = 12; // Segundos do relógio por segundo de jogo, como nas ocorrências.
    static constexpr double opening[] = {37800,64800,79200}; // Relógio livre: 10h30, 18h e 22h pelo período.
    Case*& game;
    Camera& camera;
    const std::optional<Exploration>& player;
    std::string text; // Aviso, por `left` segundos.
    Tips tips;
    float left = 0;
    double stepped = 0, skipped = 0; // Do último quadro, e o que uma regra pulou depois dele.
    double first = 0, seconds = 0; // Relógio sem ocorrência: a hora em que a partida começou e o que correu nela.
    int clockPeriod = 0;           // O período que acertou o relógio.
    double times = 1, until = never; // Marcha do relógio e quando ela volta a uma vez.
    struct Asked { Ticket ticket; bool saving; };
    std::vector<Asked> asked; // Pedidos dos blueprints para o fim do quadro.
    std::function<std::filesystem::path()> saved; // O arquivo desta partida.
    Systems systems{.power = this, .screen = this, .clock = this};
};

// Os sistemas de domains/ nesta partida. Numa ocorrência só abrem os de `occurrenceOpeners`: `Case` ainda cuida do resto.
class Domains {
public:
    explicit Domains(Systems& scene) : systems(scene) {}
    Domains(const Domains&) = delete;
    Domains& operator=(const Domains&) = delete;
    ~Domains() { close(); }
    void open(const SceneStage& stage, std::initializer_list<OpenDomain> makers) {
        for (const OpenDomain make : makers) {
            opened.push_back(make(stage));
            systems.domains.push_back(opened.back().get());
        }
    }
    void advance(float dt) { for (const auto& one : opened) one->advance(dt); }
    Cover cover() const {
        Cover top = Cover::None;
        for (const auto& one : opened) top = std::max(top,one->cover());
        return top;
    }
    bool key(int code) {
        for (const auto& one : opened) if (one->cover() >= Cover::Finder && one->key(code)) return true;
        return false;
    }
    void render(View& view) { for (const auto& one : opened) one->render(view); }
    void draw(const View& seen) { for (const auto& one : opened) if (one->cover() != Cover::None) one->draw(seen); }
    void stance(Stance& pose) const { for (const auto& one : opened) one->stance(pose); }
    // Antes de trocar o jogador, o som ou a casa. O último a abrir sai primeiro, e nenhum alcança outro ao sair.
    void close() {
        systems.house = nullptr;
        systems.items = nullptr;
        systems.sounds = nullptr;
        systems.people = nullptr;
        systems.health = nullptr;
        systems.beasts = nullptr;
        systems.story = nullptr;
        systems.domains.resize(systems.domains.size()-opened.size());
        while (!opened.empty()) opened.pop_back();
    }

private:
    Systems& systems;
    std::vector<std::unique_ptr<Domain>> opened;
};

bool interface(Renderer& renderer, FrameLimit& limit, Camera& camera, const Monitor& stats,
               bool show, const Exploration* player, std::string_view notice, std::string_view tip, Editor* editor, Case* game, glm::vec2 reticle, Gamepad& gamepad,
               TitleMenu& menu, Settings& active, Settings& persisted, bool usePrefs, bool& panelDirty,
               const TitleMenu::MenuCaps& menuCaps, Domains& domains, const View& seen) {
    if (menu.open()) {
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        gamepad.point();
        ImGui::NewFrame();
        menu.draw(active, menuCaps);
        gamepad.draw();
        ImGui::Render();
        return true;
    }
    const bool covered = domains.cover() >= Cover::Panel; // Com um painel aberto, a mira não convida a nada.
    const char* action = player && !covered && (!game || (!game->paused() && game->allowsInteraction(*player))) ?
                         player->action() : nullptr;
    const bool failed = player && !player->failure().empty();
    const NpcState* speaking = nullptr;
    if (player) if (const Machine* blueprint = player->blueprintMachine())
        for (const auto& npc : blueprint->npcs())
            if (npc.speechRemaining > 0.f && npc.speech) { speaking = &npc; break; }
    if (!show && !action && !editor && !game && !failed && !speaking && !gamepad.visible() && notice.empty() && tip.empty() &&
        domains.cover() == Cover::None) return false;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    gamepad.point();
    ImGui::NewFrame();
    if (editor) {
        editor->draw(camera.view);
        if (editor->statistics && editor->mode != Editor::Editing)
            panel(renderer,limit,camera,stats,editor->workspace.bar.size.y);
    }
    else if (show) panel(renderer,limit,camera,stats,0.f,usePrefs ? &active : nullptr,usePrefs ? &persisted : nullptr,usePrefs ? &panelDirty : nullptr);
    domains.draw(seen);
    // As janelas de ação e de fala empilham sobre as legendas do caso.
    const float subtitleScale = float(active.subtitleScale) / 100.f;
    // No visor, ficam acima das instruções da câmera.
    float bottom = ImGui::GetIO().DisplaySize.y*(domains.cover() == Cover::Finder ? .8f : .92f);
    if (game) bottom = std::min(bottom,game->draw(reticle, subtitleScale)-4.f);
    if (failed) {
        // Acima das legendas da ocorrência, que ocupam a largura toda.
        const auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({16.f,bottom},ImGuiCond_Always,{0.f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##blueprint parado",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::PushTextWrapPos(std::min(480.f,size.x*.4f));
        ImGui::TextUnformatted(player->failure().c_str());
        ImGui::PopTextWrapPos();
        ImGui::End();
    }
    if (action && (!editor || editor->mode == Editor::Playing)) {
        auto size = ImGui::GetIO().DisplaySize;
        if (!player->inspecting()) {
            auto* draw = ImGui::GetBackgroundDrawList();
            ImVec2 center(size.x*reticle.x,size.y*reticle.y);
            draw->AddCircleFilled(center,3.5f,IM_COL32(8,16,23,200));
            draw->AddCircleFilled(center,2.f,IM_COL32(243,189,121,255));
        }
        ImGui::SetNextWindowPos({size.x*.5f,bottom}, ImGuiCond_Always, {.5f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##ação",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        if (auto note = player->observation()) {
            ImGui::PushTextWrapPos(std::min(480.f,size.x*.7f));
            ImGui::TextUnformatted(note);
            ImGui::PopTextWrapPos();
        }
        ImGui::TextColored({.95f,.74f,.47f,1},"%s",padHint(action));
        bottom = ImGui::GetWindowPos().y-8.f;
        ImGui::End();
    }
    if (!tip.empty() && !covered && !game && !(player && player->focused())) { // Examinando, a dica da mira não vale.
        const auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({size.x*.5f,bottom}, ImGuiCond_Always, {.5f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##dica",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::PushTextWrapPos(std::min(480.f,size.x*.7f));
        ImGui::TextColored({.95f,.74f,.47f,1},"%s",padHint(std::string(tip).c_str()));
        ImGui::PopTextWrapPos();
        bottom = ImGui::GetWindowPos().y-8.f;
        ImGui::End();
    }
    if (!notice.empty()) {
        const auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({size.x*.5f,bottom}, ImGuiCond_Always, {.5f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##aviso",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::SetWindowFontScale(subtitleScale);
        ImGui::PushTextWrapPos(std::min(560.f,size.x*.8f));
        ImGui::TextUnformatted(notice.data(),notice.data()+notice.size());
        ImGui::PopTextWrapPos();
        bottom = ImGui::GetWindowPos().y-8.f;
        ImGui::End();
    }
    if (speaking && (!game || !game->paused())) {
        const auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({size.x*.5f,std::min(bottom,size.y*.82f)}, ImGuiCond_Always, {.5f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##fala",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::SetWindowFontScale(subtitleScale);
        ImGui::PushTextWrapPos(std::min(560.f,size.x*.8f));
        ImGui::TextWrapped("%s",speaking->speech->c_str());
        ImGui::PopTextWrapPos();
        ImGui::End();
    }
    gamepad.draw();
    ImGui::Render();
    return true;
}

// Distância, ao longo do olhar, aos olhos de quem conversa com o jogador. Longe ou fora da vista, ninguém: tudo fica nítido.
std::optional<float> speakerAhead(const Actors& actors, const Exploration& player, const Stance& stance, const View& view) {
    const auto* blueprint = player.blueprintMachine();
    std::string_view speaker = stance.speaker;
    if (speaker.empty() && blueprint && !stance.aiming)
        for (const auto& npc : blueprint->npcs())
            if (npc.speechRemaining > 0.f && npc.speech) { speaker = npc.id; break; }
    const auto eyes = speaker.empty() ? std::nullopt : actors.eyes(speaker);
    if (!eyes) return std::nullopt;
    const auto to = *eyes-view.eye;
    const float away = glm::length(to), ahead = glm::dot(to,glm::normalize(view.forward));
    if (ahead < .3f || ahead > 5.f || ahead < .75f*away) return std::nullopt;
    // Uma voz atrás da parede não desfoca a parede. A entrevista já exige estar diante da pessoa.
    if (stance.speaker.empty() && player.sweep(view.eye,to/away,away).distance < away-.35f) return std::nullopt;
    return ahead;
}

// O que o corpo do jogador sente no quadro: golpes na estrutura, ferimentos e ataques, cada um pela distância.
void feel(Gamepad& gamepad, const Case& game, glm::vec3 eye) {
    const auto near = [&](glm::vec3 point, float reach) { return felt(glm::distance(point,eye),reach); };
    for (const auto& impact : game.wallImpacts) {
        const float share = near(impact.point,impact.collapse ? 14.f : 9.f);
        gamepad.rumble(share*(impact.collapse ? 1.f : .7f),share*.5f,impact.collapse ? .7f : .2f);
    }
    for (int i = 0; i < game.state.hitCount; ++i) {
        const auto& hit = game.state.hits[size_t(i)];
        if (hit.victim < 0) gamepad.rumble(.9f,1.f,.35f);
        else if (hit.cause == Cause::Creature) gamepad.rumble(.6f*near(hit.at,8.f),.5f*near(hit.at,8.f),.2f);
    }
    for (const auto& [creature,event] : game.creatures.events()) {
        const bool blow = event.kind == CreatureEvent::Kind::Contact;
        if (!blow && event.kind != CreatureEvent::Kind::Warning) continue;
        const float share = near(event.point,8.f);
        gamepad.rumble(share*(blow ? .6f : .1f),share*(blow ? .5f : .3f),blow ? .2f : .12f);
    }
}

// Tempos do roteiro automático. Quadros com captura e o seguinte ficam fora: ler e gravar a imagem não ocorre no jogo.
struct RouteTimes {
    const char* stage = ""; // Etapa do roteiro no quadro atual.
    uint32_t frame = 0;
    struct Slow { uint32_t frame; const char* stage; double ms; };
    std::vector<Slow> slow;
    std::vector<double> times;
    std::size_t captures = 0;
    uint64_t allocated = 0;
    uint32_t late = 0;
    int skip = 120; // Aquecimento.
    bool sample(double ms, bool captured, const Metrics& m) { // Verdadeiro se o quadro entra na medição.
        allocated = std::max(allocated, uint64_t(m.allocated));
        const uint32_t current = frame++;
        if (captured) {
            ++captures;
            skip = std::max(skip, 2);
        }
        if (skip) { --skip; return false; }
        times.push_back(ms);
        if (ms > 1000./60.) slow.push_back({current,stage,ms});
        late += ms > 1000./60.;
        return true;
    }
    void print() {
        if (times.empty()) return;
        double total = 0;
        for (const double ms : times) total += ms;
        std::ranges::sort(times);
        const std::size_t n = times.size();
        std::printf("Percurso: %zu quadros | %.1f FPS | 1%% low %.1f FPS | p50 %.2f ms | p95 %.2f ms | p99 %.2f ms | "
                    "máximo %.2f ms | acima de 16,67 ms: %u | capturas excluídas: %zu | VMA pico %.1f MiB | RAM RSS %.1f MiB\n",
                    n, n*1000./total, onePercentLow(times), times[(n-1)/2], times[(95*n-1)/100], times[(99*n-1)/100],
                    times.back(), late, captures, allocated/1048576., residentMiB());
        for (const auto& s : slow) std::printf("Quadro lento: %u | etapa %s | %.2f ms\n",s.frame,s.stage,s.ms);
    }
};

struct Benchmark {
    std::vector<double> times;
    uint32_t warmup = 120;
    double elapsed = 0, cpu = 0, gpu = 0;
    double shadows = 0, surfaces = 0, lighting = 0, resolve = 0;
    double worstFrame = 0, fence = 0, acquire = 0, present = 0;
    uint32_t late = 0;
    bool sample(double ms, const Metrics& m, bool& flashlight, Profile* profile, Renderer& renderer) {
        if (m.width != 1920 || m.height != 1080) throw std::runtime_error("Benchmark requer 1920x1080 reais");
        if (warmup) { --warmup; return false; }
        times.push_back(ms);
        if (profile) profile->sample(ms, m);
        if (ms > 1000./60.) ++late;
        if (ms > worstFrame) {
            worstFrame = ms;
            fence = m.fenceMs;
            acquire = m.acquireMs;
            present = m.presentMs;
        }
        cpu += m.cpuMs;
        gpu += m.gpuMs;
        shadows += m.shadowsMs;
        surfaces += m.surfacesMs;
        lighting += m.lightingMs;
        resolve += m.resolveMs;
        elapsed += ms;
        if (elapsed < 10000.) return false;
        std::ranges::sort(times);
        const size_t n = times.size();
        const double low = onePercentLow(times), rss = residentMiB();
        std::printf("Casa 1920x1080 | lanterna %s | %zu quadros em %.3f s | %.1f FPS | 1%% low %.1f FPS | "
                    "p50 %.2f ms | p95 %.2f ms | p99 %.2f ms | máximo %.2f ms | CPU envio médio %.2f ms | "
                    "GPU média %.2f ms (sombras %.3f, materiais %.3f, luz %.3f, saída %.3f) | VMA local %.1f MiB",
                    flashlight ? "on" : "off", n, elapsed / 1000., n * 1000. / elapsed, low,
                    times[(n-1)/2], times[(95*n-1)/100], times[(99*n-1)/100], times.back(),
                    cpu/n, gpu/n, shadows/n, surfaces/n, lighting/n, resolve/n, m.allocated / 1048576.);
        std::printf(" | acima de 16,67 ms: %u | no pior quadro: cerca %.2f, aquisição %.2f, apresentação %.2f ms",
                    late, fence, acquire, present);
        if (rss > 0) std::printf(" | RAM RSS %.1f MiB", rss);
        std::putchar('\n');
        if (profile) profile->complete(renderer, flashlight, times, elapsed, low, rss);
        if (flashlight) return true;
        flashlight = true;
        warmup = 120;
        elapsed = cpu = gpu = 0;
        shadows = surfaces = lighting = resolve = 0;
        worstFrame = 0;
        late = 0;
        times.clear();
        return false;
    }
};

ImFont* textFont(float size) {
    // Latim com acentos e a pontuação usada na interface.
    static constexpr ImWchar ranges[] = {0x20,0xff,0x2013,0x2014,0x2018,0x201d,0x2022,0x2022,0x2026,0x2026,0};
    const auto file = (std::filesystem::path(SDL_GetBasePath()) / "../assets/Fonts/NotoSans-Regular.ttf").string();
    if (!std::filesystem::exists(file)) throw std::runtime_error("Fonte da interface ausente: "+file);
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(file.c_str(),size,nullptr,ranges);
}

// Texto do editor a 100, 125 e 150%.
std::array<ImFont*,3> editorFonts() { return {textFont(15.f),textFont(18.75f),textFont(22.5f)}; }

// A primeira fonte continua sendo a padrão, usada pelo resto da interface do jogo.
TitleMenu::Fonts menuFonts() {
    ImGui::GetIO().Fonts->AddFontDefault();
    return {{textFont(19.f),textFont(28.5f),textFont(38.f)},textFont(64.f)};
}

void run(SDL_Window* window, const Options& opts, const std::optional<GameSpec>& gameSpec, bool& reopenProjects) {
    // Som e espécies de um jogo ficam ao lado do pacote do fundo.
    if (opts.packages) setPackagesDir(opts.packages);
    else if (gameSpec) setPackagesDir(gameSpec->bgPackage.parent_path());
    auto load = SDL_GetTicksNS();
    namespace fs = std::filesystem;
    if (gameSpec) setGameName(gameSpec->name);
    const fs::path prefDir = dataDir();
    const bool usePrefs = !opts.capture && !opts.benchmark && !opts.rescue && opts.routeMode.empty() && opts.editorFd < 0;
    SettingsOverrides overrides{};
    if (opts.dlssSet) { overrides.dlss = true; overrides.dlssValue = opts.upscale; }
    if (opts.rays) { overrides.rays = true; overrides.raysValue = true; }
    Settings persisted = usePrefs ? loadSettings(prefDir) : Settings{};
    Settings active = usePrefs ? applyOverrides(persisted, overrides) : Settings{};
    if (!usePrefs) {
        active.dlss = opts.upscale;
        active.rays = opts.rays;
    }
    auto syncChanged = [&](const Settings& before, const Settings& after) {
        if (before.fullscreen != after.fullscreen) persisted.fullscreen = after.fullscreen;
        if (before.vsync != after.vsync) persisted.vsync = after.vsync;
        if (before.fpsLimit != after.fpsLimit) persisted.fpsLimit = after.fpsLimit;
        if (before.dlss != after.dlss) persisted.dlss = after.dlss;
        if (before.rays != after.rays) persisted.rays = after.rays;
        if (before.brightness != after.brightness) persisted.brightness = after.brightness;
        if (before.masterVolume != after.masterVolume) persisted.masterVolume = after.masterVolume;
        if (before.voiceVolume != after.voiceVolume) persisted.voiceVolume = after.voiceVolume;
        if (before.effectsVolume != after.effectsVolume) persisted.effectsVolume = after.effectsVolume;
        if (before.ambientVolume != after.ambientVolume) persisted.ambientVolume = after.ambientVolume;
        if (before.mouseSensitivity != after.mouseSensitivity) persisted.mouseSensitivity = after.mouseSensitivity;
        if (before.padSensitivity != after.padSensitivity) persisted.padSensitivity = after.padSensitivity;
        if (before.invertY != after.invertY) persisted.invertY = after.invertY;
        if (before.vibration != after.vibration) persisted.vibration = after.vibration;
        if (before.subtitleScale != after.subtitleScale) persisted.subtitleScale = after.subtitleScale;
    };

    // O elenco fica antes do editor: o Fallen do editor solta Actors::setFalls ao sair e precisa dele vivo.
    std::optional<Actors> actors;
    std::optional<Editor> session;
    if (opts.editorFd >= 0) session.emplace(opts.editorFd);
    Editor* editor = session ? &*session : nullptr;
    TitleMenu menu;
    if (editor) editor->fonts = editorFonts();
    else menu.setFonts(menuFonts());
    std::optional<OccurrenceSpec> occurrenceSpec;
    if (opts.occurrence) occurrenceSpec = OccurrenceSpec::load(opts.occurrence);
    std::vector<fs::path> allSpecies;
    if (gameSpec) {
        for (const auto& occ : gameSpec->occurrences) {
            const auto loadedSpec = OccurrenceSpec::load(occ.manifest);
            for (auto& pkg : speciesPackages(loadedSpec))
                if (!std::ranges::contains(allSpecies, pkg)) allSpecies.push_back(std::move(pkg));
        }
    } else if (occurrenceSpec) {
        allSpecies = speciesPackages(*occurrenceSpec);
    } else if (std::error_code ec; fs::is_directory(packagesDir() / "especies", ec)) {
        for (const auto& entry : fs::directory_iterator(packagesDir() / "especies", ec))
            if (entry.is_regular_file(ec) && entry.path().extension() == ".vig")
                allSpecies.push_back(entry.path());
        std::ranges::sort(allSpecies);
    }
    // Medição, captura fixa e roteiros gravados comparam a casa pela vista do olho, sem elenco; --cast o põe em cena.
    if (editor || occurrenceSpec || gameSpec || opts.cast ||
        (!opts.benchmark && !opts.capture && (opts.routeMode.empty() || opts.routeMode == "record")))
        actors.emplace(packagesDir() / "elenco.vig", allSpecies);
    if (actors) setUsualPlayable(actors->usual()); // Antes de qualquer cena: o de sempre vem do elenco.
    const bool readback = opts.capture || !opts.routeMode.empty() || opts.liveFd >= 0 || opts.rescue;
    const std::string initialPkg = gameSpec ? gameSpec->bgPackage.string()
                                            : opts.package ? std::string(opts.package) : std::string{};
    Renderer renderer(window, opts.validation, readback, editor ? &editor->mesh : nullptr,
                      initialPkg.empty() ? nullptr : initialPkg.c_str(), actors ? &*actors : nullptr);
    fs::path loadedPackage = initialPkg.empty()
        ? fs::weakly_canonical(packagesDir() / "casa.vig")
        : fs::weakly_canonical(initialPkg);
    std::optional<Profile> profile;
    if (opts.profile) profile.emplace(renderer, opts.profile, (SDL_GetTicksNS()-load)*1e-6);
#ifdef VIGILIA_DEVELOPMENT
    std::optional<Live> live;
    if (opts.liveFd >= 0)
        live.emplace(opts.liveFd, gameSpec ? fs::path(gameSpec->bgPackage).replace_extension(".edit.json")
                                 : opts.package ? fs::path(opts.package).replace_extension(".edit.json")
                                                : packagesDir() / "casa.edit.json");
#endif
    if (editor) {
        editor->open(renderer);
        editor->preview = {opts.period,opts.sky};
        if (actors) editor->setActors(&*actors);
    }
    if (actors) actors->setGround([&](glm::vec3 p) { return tread(renderer.room(),p); });
    // Quem cai no elenco; some junto com `actors` e sai antes dele.
    std::optional<Fallen> fallen;
    if (actors) fallen.emplace(*actors);
    Replay replay(opts.routeMode,opts.routePath,renderer.room(),renderer.initial);
    // De onde a partida livre parte: o começo que o autor marcou ou a câmera do pacote.
    auto opened = [&] {
        View view = renderer.initial;
        if (const auto& chosen = renderer.room().start) {
            view.eye = chosen->eye;
            view.forward = chosen->forward;
        }
        return view;
    };
    auto start = [&] { return replay.active() ? replay.startingView() : opened(); };
    Camera camera(start(), opts);
    if (gameSpec) {
        camera.view.eye = gameSpec->bgEye;
        camera.view.forward = gameSpec->bgForward;
        camera.period = camera.destination = gameSpec->bgPeriod;
        camera.progress = 1;
        camera.view.daylight = glm::vec3(0);
        camera.view.daylight[gameSpec->bgPeriod] = 1;
        camera.sky = gameSpec->bgWeather;
        camera.view.rain = camera.view.wetness = intensity[gameSpec->bgWeather];
    } else if (occurrenceSpec) {
        camera.view.eye = occurrenceSpec->eye;
        camera.view.forward = occurrenceSpec->forward;
    }
    if (!opts.room.empty()) {
        auto pose = cameraIn(renderer,opts.room);
        camera.view.eye = pose.eye;
        camera.view.forward = pose.forward;
    }
    if (opts.pose) {
        camera.view.eye = opts.pose->eye;
        camera.view.forward = opts.pose->forward;
    }
    std::optional<Camera> workbench; // A do editor, guardada durante o teste.
    std::optional<Camera> opening;   // A do começo do teste, para onde R volta.
    std::string failure;             // Blueprint parado que o editor já conhece.
    const auto& m = renderer.metrics;
    std::printf("%s | %u triângulos | %s | %s | início Vulkan + cena %.0f ms\n", m.adapter.c_str(), m.triangles,
                periods[camera.period], skies[camera.sky], (SDL_GetTicksNS() - load)*1e-6);
    std::fflush(stdout); // Num arquivo ou pipe, quem espera a cena pronta lê esta linha na hora.
    bool show = opts.panel && !opts.benchmark && !replay.active();
    bool wasShow = show, panelDirty = false;
    std::optional<Exploration> player;
    std::optional<Acoustics> acoustics;
    std::optional<Audio> audio;
    std::optional<Population> population; // Gente e carros da rua; só há com cidade e elenco.
    Case* game = nullptr;
    Place place{game, camera, player};
    auto streetScene = [&](std::span<const PlacedActor> others) {
        Population::Scene scene;
        scene.hour = place.hour();
        scene.rain = camera.view.rain;
        scene.eye = camera.view.eye;
        scene.forward = camera.view.forward;
        scene.player = player->feet();
        scene.others = others;
        return scene;
    };
    SceneTargets targets;
    PlayerActions actions;
    place.systems.targets = &targets;
    place.systems.actions = &actions;
    place.systems.domains = {&place, &targets};
    DustEffects dust;
    Domains domains{place.systems};
    // Povoa a rua outra vez, na hora do lugar e em volta do jogador.
    auto populate = [&] {
        if (!renderer.room().city || !actors) return;
        population.emplace(renderer.room(),actors->characters());
        population->settle(streetScene(player->npcs()),60.f);
    };
    Gamepad gamepad;
    // O que serve a partida sai antes do jogador, do som e da casa.
    auto leave = [&] {
        domains.close();
        targets.close();
    };
    // Depois de `listen`: os domínios recebem o som pronto.
    auto enter = [&] {
        leave();
        actions.clear();
        actions.adopt(occurrenceSpec ? nullptr : renderer.room().blueprints.get());
        place.systems.session = &place;
        place.begin(occurrenceSpec ? double(occurrenceSpec->clock) : Place::opening[camera.period]);
        const auto& profiles = renderer.room().profiles;
        if (actors) actors->setMotion(profiles ? *profiles : nlohmann::json{});
        if (fallen) fallen->clear();
        player.emplace(renderer.room(),camera.view,Case::playerIn(renderer.room(),occurrenceSpec ? std::string_view(occurrenceSpec->player) : std::string_view{}),
                       occurrenceSpec ? occurrenceSpec->rules : std::vector<std::string>{});
        if (editor && editor->playHere) player->stand(camera.view);
        else if (!occurrenceSpec) player->clearStart(camera.view);
        // As luzes que uma regra citada comanda só se conhecem com a máquina desta partida.
        const Machine* machine = player->blueprintMachine();
        renderer.world().controlled = machine ? machine->controlled() : LightMask{};
        place.systems.signals.clear();
        player->join(&place.systems);
        targets.open(*player,renderer.world(),camera.view,[&](std::string_view id, glm::vec3 at, float yaw, float scale) {
            renderer.placeModel(id,at,yaw,scale);
        });
        populate();
        domains.open({place.systems,*player,renderer,*acoustics,*audio,camera.view,dust,loadedPackage,
                      targets,actors ? &*actors : nullptr},occurrenceSpec ? occurrenceOpeners : domainOpeners);
        if (occurrenceSpec) return;
        if (const People* people = place.systems.people) targets.add([people](std::vector<Being>& out) { people->beings(out); });
        gamepad.setMap(actions.pad(freePad));
        if (Beasts* beasts = place.systems.beasts) {
            targets.add([beasts](std::vector<Being>& out) { beastsBeings(*beasts, out); });
            if (actors) shapeCreatures(*beastsHabitat(*beasts), *actors);
        }
    };
    auto listen = [&] {
        acoustics.emplace(renderer.room());
        for (size_t i = 0; i < renderer.ambients().size(); ++i) acoustics->setReverb(i,renderer.ambients()[i].reverb);
        if (!audio) audio.emplace();
        audio->setRoom(renderer.room(),*acoustics);
    };
    auto begin = [&] {
        camera = *opening;
        enter();
    };
    if (gameSpec) {
        listen();
    } else if (!editor && (!opts.benchmark || profile) && !opts.capture) {
        listen();
        enter();
    }
    std::optional<Incident> incident;
    auto openIncident = [&](const fs::path& packagePath, const OccurrenceSpec& spec) {
        incident.emplace(packagePath, renderer, *acoustics, *audio, spec);
    };
    if (occurrenceSpec) openIncident(opts.package ? fs::path(opts.package) : packagesDir() / "casa.vig", *occurrenceSpec);
    auto enterCase = [&] {
        game = &incident->game;
        if (fallen) game->attachFallen(*fallen);
        player->reserve([game](std::string_view id) { return game->claims(id); });
        targets.add([game](std::vector<Being>& out) { game->beings(out); },
                    [game](glm::vec3 from, glm::vec3 way, float reach) { return game->touch(from,way,reach); });
        shapeCreatures(game->creatures,*actors);
        place.systems.house->share(*incident);
        game->arrive(*player);
        player->circuits(camera.view,0); // As regras de início enchem o depósito antes de alguém olhar.
    };
    if (incident) enterCase();
    CreaturePoses creaturePoses;
    // As ações desta partida só mudam em `enter`.
    const auto padMap = [&] { return game ? casePad : player ? actions.pad(freePad) : freePad; };
    // Medição e percurso reproduzido não dependem do que está ligado na máquina.
    if (!opts.headless && !opts.benchmark && !opts.capture && !opts.rescue && (!replay.active() || replay.live()))
        gamepad.start(window,padMap());
    std::optional<Avatar> avatar;
    Lens lens;
    // Quanto o cômodo da câmera abre ou fecha a lente.
    const auto blur = [&] {
        const auto& room = renderer.room();
        const auto ambients = renderer.ambients();
        const auto* zone = room.zone(camera.view.eye);
        const size_t i = zone ? size_t(zone-room.zones.data()) : ambients.size();
        return i < ambients.size() ? ambients[i].blur : 1.f;
    };
    Stance stance; // A do último quadro simulado.
    std::optional<Pilot> pilot;
    if (opts.rescue) pilot.emplace();
    Benchmark benchmark;
    RouteTimes route;
    if (pilot) route.times.reserve(65536);
    Monitor monitor;
    FrameLimit limit;
    if (replay.live()) limit.interval = SDL_NS_PER_SECOND / 60;
    if (opts.benchmark) benchmark.times.reserve(16384);
    else monitor.times.reserve(512);
    std::optional<FrameTrace> trace;
    if (pilot) trace.emplace(std::filesystem::path(opts.rescue) / (opts.validation ? "quadros-validacao.csv" : "quadros.csv"));
    uint64_t previous = SDL_GetTicksNS();
    double dtMs = 0;
    bool npcVoice = false;
    bool asked = opts.upscale != Upscale::Off;
    bool askedRays = opts.rays;
    bool unsaved = false, hadSession = false, loadingShown = false, quitRequested = false;
    double initialElapsed = place.now(); // Relógio da partida no último começo ou carregamento.
    uint64_t lastSaveRev = game ? game->saveRevision() : 0;
    uint64_t lastLoadRev = game ? game->loadRevision : 0;

    if (gameSpec) menu.attachSpec(&*gameSpec);
    if (audio) menu.setAudio(&*audio);
    TitleMenu::MenuCaps menuCaps;
    auto applySettings = [&] {
        if (!usePrefs) return;
        if (!opts.headless) SDL_SetWindowFullscreen(window, active.fullscreen);
        if (renderer.unlockedMode()) renderer.setVSync(active.vsync);
        limit.setFps(active.fpsLimit);
        camera.view.upscale = renderer.upscaleUnavailable().empty() ? active.dlss : Upscale::Off;
        camera.view.rays = active.rays && renderer.raysUnavailable().empty();
        camera.view.exposure = active.brightness;
        if (audio) audio->setVolumes({active.masterVolume / 100.f, active.voiceVolume / 100.f,
                                      active.effectsVolume / 100.f, active.ambientVolume / 100.f});
        camera.mouseSensitivity = active.mouseSensitivity;
        camera.invertY = active.invertY;
        gamepad.setConfig({active.padSensitivity, active.invertY, active.vibration});
    };
    if (usePrefs) applySettings();
    if (gameSpec) menu.openTitle(prefDir);

    // O corpo, o som, a lente e a poeira recomeçam com a partida que entrou.
    auto renew = [&] {
        avatar.reset();
        if (audio) audio->reset();
        lens = {};
        dust.reset();
    };
    // Sem ocorrência, a partida é um arquivo por lugar. O teste do editor e os percursos não gravam.
    const auto savesFree = [&] { return player && !game && !editor && !replay.active(); };
    const auto sessionFile = [&] { return sessionPath(loadedPackage,gameSpec.has_value()); };
    place.saved = [&] { return game ? game->file() : savesFree() ? sessionFile() : fs::path(); };
    const auto sessionScene = [&] { return SessionScene{*player,camera.view,fallen ? &*fallen : nullptr}; };
    // Vazio: salvou.
    auto saveFree = [&] {
        auto problem = saveSession(sessionFile(),sessionScene());
        if (problem.empty()) unsaved = false;
        return problem;
    };
    // Vazio: carregou.
    auto loadFree = [&] {
        auto problem = loadSession(sessionFile(),sessionScene());
        if (!problem.empty()) return problem;
        actions.clear();
        populate();
        renew();
        applySettings();
        initialElapsed = place.now();
        unsaved = false;
        player->returned(camera.view);
        return problem;
    };

    // O menu, um painel, um exame ou a pausa recebem as teclas, e não as regras.
    const auto blocked = [&](SDL_Scancode key = SDL_SCANCODE_UNKNOWN) {
        if (game && Case::instant(key)) return game->blocks(key);
        return !player || player->focused() || menu.open() || domains.cover() >= Cover::Finder ||
               (game && (game->pointerOpen() || game->paused() || game->photoMode()));
    };
    // Oferece a tecla às regras. Verdadeiro: uma ficou com ela, e o uso de sempre não acontece.
    auto offer = [&](SDL_Scancode key, bool shift) {
        actions.press(key);
        const auto action = actions.at(key,shift);
        if (!action || blocked(key)) return false;
        if (player->request(*action,true)) return true; // Regra acima de 100.
        const bool house = key == SDL_SCANCODE_E && !shift && player->usable() &&
                           (!game || game->allowsInteraction(*player));
        // O que `Case` põe na fila chega às regras em `Case::act`, depois de o jogador andar.
        return !house && !(game && Case::queues(key)) && player->request(*action,false);
    };
    // Uma tecla apertada, venha do teclado, do controle ou do canal local. Verdadeiro: acabou numa regra.
    auto press = [&](SDL_Scancode key, bool shift, ReplayInput& controls) {
        if (domains.cover() >= Cover::Finder && !menu.open()) {
            if (domains.key(key)) return true;
            // O painel pode ter se fechado para o da tecla abrir.
            if (domains.cover() >= Cover::Panel && !(game && (game->operating() || Case::always(key)))) return true;
        }
        if (offer(key,shift)) {
            actions.take(key);
            return true;
        }
        if (game) game->key(key);
        else if (key == SDL_SCANCODE_R) controls.reset = true;
        else if ((key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F9) && savesFree()) {
            const bool saving = key == SDL_SCANCODE_F5;
            const auto problem = saving ? saveFree() : loadFree();
            place.notice(!problem.empty() ? problem : saving ? "Sessão salva." : "Sessão carregada.",5.f);
        }
        if (key == SDL_SCANCODE_E && !(game && game->pointerOpen())) controls.interact = true;
        return false;
    };
    if (pilot) pilot->press = [&](SDL_Scancode key) {
        ReplayInput none;
        press(key,false,none);
    };
    if (pilot) pilot->release = [&](SDL_Scancode key) {
        actions.release(key);
        game->release(key);
    };

#ifdef VIGILIA_DEVELOPMENT
    std::optional<CaseControl> control;
    // Gente da rua pelo canal live: relógio livre, tiro no chão e assentamento.
    bool streetAsked = false;
    bool menuAsked = false;
    auto populationCommand = [&](const nlohmann::json& args) {
        if (!population) throw std::runtime_error("Sem população: a cena não tem cidade");
        if (args.contains("hour")) {
            if (game) throw std::runtime_error("O relógio da ocorrência é o do caso");
            place.adjust(args.at("hour").get<double>()*3600);
        }
        if (args.contains("shot")) population->shoot({args.at("shot")[0].get<float>(),args.at("shot")[1].get<float>()});
        if (args.contains("settle")) population->settle(streetScene(player->npcs()),args.at("settle").get<float>());
        return streetAsked = true;
    };
    auto populationReply = [&](nlohmann::json& result) {
        if (!std::exchange(streetAsked,false)) return false;
        const auto [people,cars,idle] = population->count();
        result["street"] = {{"people",people},{"cars",cars},{"idle",idle},{"hour",place.hour()}};
        return true;
    };
    auto bindControl = [&] {
        if (!live) return;
        control.reset();
        if (player) {
            control.emplace(game,*player,renderer.room(),camera.view,
                            [&](std::string_view id) {
                                // Móvel, luz ou som posto pelo editor não está no índice do pacote.
                                if (!live->packaged(id))
                                    if (const auto one = targets.named(id))
                                        if (const auto at = targets.middle(*one)) return *at;
                                return live->locate(camera.view,renderer.room(),id);
                            },
                            [&] { gamepad.start(window,padMap(),true); },
                            PlayPort{
                                .action = [&](std::string_view id) { return actions.named(id); },
                                .press = [&](const CaseAction& action, ReplayInput& controls) {
                                    if (game && action.key == SDL_SCANCODE_ESCAPE) {
                                        if (domains.cover() >= Cover::Finder && domains.key(action.key)) return;
                                        if (game->pointerOpen()) game->key(action.key); else game->escape();
                                        return;
                                    }
                                    if (menu.open() || press(action.key,action.shift,controls)) return;
                                    // Como no controle, F1 abre o guia da ocorrência sem o painel do motor.
                                    if (!game || action.key != SDL_SCANCODE_F1) camera.key(action.key,show,game != nullptr);
                                },
                                .release = [&](SDL_Scancode key) {
                                    actions.release(key);
                                    if (game) game->release(key);
                                },
                                .power = [&] { return place.on(); },
                                .daySecond = [&] { return std::fmod(place.start()+place.now(),86400); },
                                .message = [&] { return game ? game->feedback() : place.left > 0 ? place.text : std::string(); },
                                .hint = [&] { return game ? std::string() : std::string(place.tip()); }, // A da ocorrência é o convite da tela.
                                .covered = [&] { return domains.cover() >= Cover::Panel; },
                                .creatures = [&]() -> const Habitat* {
                                    if (game) return &game->creatures;
                                    return place.systems.beasts ? beastsHabitat(*place.systems.beasts) : nullptr;
                                }});
        }
        live->incident = game ? occurrenceSpec->id : std::string();
    };
    if (live) bindControl();
#endif

    auto clearSession = [&] {
        camera.look(window, false);
        if (game) game->setExternalPause(false);
        leave();
        place.clear();
#ifdef VIGILIA_DEVELOPMENT
        control.reset();
        if (live) live->incident.clear();
#endif
        renderer.dynamics(nullptr);
        incident.reset();
        game = nullptr;
        occurrenceSpec.reset();
        population.reset();
        player.reset();
        if (fallen) fallen->clear();
        renew();
        stance = {};
        npcVoice = false;
        unsaved = false;
        initialElapsed = 0;
        lastSaveRev = 0;
        lastLoadRev = 0;
    };
    auto ensurePackage = [&](const fs::path& pkg, bool forceReload) {
        const fs::path canon = fs::weakly_canonical(pkg);
        if (forceReload || canon != loadedPackage) {
            renderer.loadPackage(pkg.c_str());
            loadedPackage = canon;
            listen();
            applySettings();
#ifdef VIGILIA_DEVELOPMENT
            if (live) live->setIndex(fs::path(pkg).replace_extension(".edit.json"));
#endif
        }
    };
    auto enterTitle = [&] {
        if (!gameSpec) return;
        clearSession();
        ensurePackage(gameSpec->bgPackage, hadSession);
        hadSession = false;
        camera.view = renderer.initial;
        camera.view.eye = gameSpec->bgEye;
        camera.view.forward = gameSpec->bgForward;
        camera.period = camera.destination = gameSpec->bgPeriod;
        camera.progress = 1;
        camera.view.daylight = glm::vec3(0);
        camera.view.daylight[gameSpec->bgPeriod] = 1;
        camera.sky = gameSpec->bgWeather;
        camera.view.rain = camera.view.wetness = intensity[gameSpec->bgWeather];
        camera.view.flashlight = false;
        applySettings();
        if (audio) audio->setPaused(false);
        gamepad.setMap(freePad);
        menu.openTitle(prefDir);
    };
    auto enterFree = [&] {
        clearSession();
        if (gameSpec) ensurePackage(gameSpec->bgPackage, true);
        hadSession = true;
        camera.view = opened();
        camera.period = camera.destination = gameSpec ? gameSpec->bgPeriod : opts.period;
        camera.progress = 1;
        camera.view.daylight = glm::vec3(0);
        camera.view.daylight[camera.period] = 1;
        camera.sky = gameSpec ? gameSpec->bgWeather : opts.sky;
        camera.view.rain = camera.view.wetness = intensity[camera.sky];
        applySettings();
        enter();
#ifdef VIGILIA_DEVELOPMENT
        bindControl();
#endif
        menu.close();
        unsaved = false;
    };
    // Atende já o pedido de salvar ou carregar que o menu fez.
    const auto settleCase = [&] {
        incident->advance(*player,camera.view,*audio,0.f,[&] { domains.advance(0.f); });
    };
    auto enterOccurrence = [&](int index, bool loadSave) {
        if (!gameSpec || index < 0 || std::size_t(index) >= gameSpec->occurrences.size()) return;
        const auto& occ = gameSpec->occurrences[std::size_t(index)];
        clearSession();
        occurrenceSpec = OccurrenceSpec::load(occ.manifest);
        ensurePackage(occ.package, true);
        hadSession = true;
        camera.view = renderer.initial;
        camera.period = camera.destination = 2;
        camera.progress = 1;
        camera.view.daylight = glm::vec3(0, 0, 1);
        camera.sky = 1;
        camera.view.rain = camera.view.wetness = intensity[1];
        camera.view.eye = occurrenceSpec->eye;
        camera.view.forward = occurrenceSpec->forward;
        applySettings();
        enter();
        openIncident(occ.package, *occurrenceSpec);
        enterCase();
        gamepad.setMap(casePad);
#ifdef VIGILIA_DEVELOPMENT
        bindControl();
#endif
        if (loadSave) {
            game->setExternalPause(true);
            game->requestLoad();
            settleCase();
            game->setExternalPause(false);
            if (game->loadRevision == 0) {
                const std::string err = game->feedback();
                enterTitle();
                menu.setNotice(err);
                return;
            }
            applySettings();
        }
        menu.close();
        unsaved = false;
        initialElapsed = place.now();
        lastSaveRev = game->saveRevision();
        lastLoadRev = game->loadRevision;
    };
    auto handleMenuAction = [&](const TitleMenu::MenuAction& act) {
        switch (act.kind) {
        case TitleMenu::MenuAction::Kind::None: break;
        case TitleMenu::MenuAction::Kind::Resume:
            if (game) game->setExternalPause(false);
            break;
        case TitleMenu::MenuAction::Kind::Save:
            if (game && incident && player && audio) {
                const uint64_t before = game->saveRevision();
                game->setExternalPause(true);
                game->requestSave();
                settleCase();
                menu.setNotice(game->feedback());
                if (game->saveRevision() != before) {
                    lastSaveRev = game->saveRevision();
                    unsaved = false;
                }
            } else if (savesFree()) {
                const auto problem = saveFree();
                menu.setNotice(problem.empty() ? "Sessão salva." : problem);
            }
            break;
        case TitleMenu::MenuAction::Kind::Load:
            if (game && incident && player && audio) {
                const uint64_t before = game->loadRevision;
                game->setExternalPause(true);
                game->requestLoad();
                settleCase();
                if (game->loadRevision != before) {
                    lastLoadRev = game->loadRevision;
                    initialElapsed = place.now();
                    unsaved = false;
                    game->setExternalPause(false);
                    applySettings();
                    menu.close();
                } else {
                    menu.setNotice(game->feedback());
                }
            } else if (savesFree()) {
                const auto problem = loadFree();
                if (problem.empty()) menu.close();
                else menu.setNotice(problem);
            }
            break;
        case TitleMenu::MenuAction::Kind::Quit:
            quitRequested = true;
            break;
        case TitleMenu::MenuAction::Kind::SettingsChanged:
            applySettings();
            break;
        case TitleMenu::MenuAction::Kind::SettingsClosed:
            applySettings();
            if (usePrefs) saveSettings(prefDir, persisted);
            break;
        case TitleMenu::MenuAction::Kind::StartFree:
        case TitleMenu::MenuAction::Kind::ContinueFree:
        case TitleMenu::MenuAction::Kind::StartOccurrence:
        case TitleMenu::MenuAction::Kind::ContinueOccurrence:
        case TitleMenu::MenuAction::Kind::ReturnTitle:
            break;
        }
    };
    auto updateMenuCaps = [&](bool pauseAllowed) {
        menuCaps.unlockedMode = renderer.unlockedMode();
        menuCaps.dlssAvailable = renderer.upscaleUnavailable().empty();
        menuCaps.raysReason = renderer.raysUnavailable();
        menuCaps.hasGameSpec = gameSpec.has_value();
        menuCaps.canSave = game || savesFree();
        menuCaps.unsaved = unsaved;
        menuCaps.pauseAllowed = pauseAllowed;
        if (menu.screen() == TitleMenu::Screen::Options && menu.tab() == TitleMenu::OptionsTab::Controls)
            menuCaps.controlsText = buildControlsText(gamepad.active(),player && !game ? &actions : nullptr);
    };
    auto executePendingLoad = [&](const TitleMenu::MenuAction& loadAct) {
        switch (loadAct.kind) {
        case TitleMenu::MenuAction::Kind::StartFree: enterFree(); break;
        case TitleMenu::MenuAction::Kind::ContinueFree:
            enterFree();
            if (const auto problem = loadFree(); !problem.empty()) {
                enterTitle();
                menu.setNotice(problem);
            }
            break;
        case TitleMenu::MenuAction::Kind::StartOccurrence: enterOccurrence(loadAct.occurrenceIndex, false); break;
        case TitleMenu::MenuAction::Kind::ContinueOccurrence: enterOccurrence(loadAct.occurrenceIndex, true); break;
        case TitleMenu::MenuAction::Kind::ReturnTitle: enterTitle(); break;
        default: break;
        }
    };

#ifdef VIGILIA_DEVELOPMENT
    if (live) {
        live->extension = [&](const std::string& name, const nlohmann::json& args) {
            if (name == "menu") {
                const bool pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                          !replay.active() && !(control && control->busy());
                updateMenuCaps(pauseAllowed);
                if (args.contains("choose")) {
                    const Settings before = active;
                    menu.choose(args.at("choose").get<std::string>(), active, menuCaps);
                    syncChanged(before, active);
                    handleMenuAction(menu.takeAction());
                } else if (args.value("set", false)) {
                    const Settings before = active;
                    menu.set(args.at("id").get<std::string>(), args.at("value").get<std::string>(), active, menuCaps);
                    syncChanged(before, active);
                    handleMenuAction(menu.takeAction());
                }
                menuAsked = true;
                return true;
            }
            if (name == "population") return populationCommand(args);
            return control && control->command(name, args);
        };
        live->settle = [&](nlohmann::json& result) {
            if (menuAsked) {
                if (menu.screen() == TitleMenu::Screen::Loading) return false;
                menuAsked = false;
                const bool pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                          !replay.active() && !(control && control->busy());
                updateMenuCaps(pauseAllowed);
                result["menu"] = menu.describe(active, menuCaps);
                return true;
            }
            if (populationReply(result)) return true;
            return control && control->settle(result);
        };
    }
#endif

    for (;;) {
        if (loadingShown && menu.screen() == TitleMenu::Screen::Loading) {
            loadingShown = false;
            executePendingLoad(menu.takePendingLoad());
        }
        const auto frameStart = pilot ? SDL_GetTicksNS() : 0;
        const auto previousImpacts = pilot ? game->impacts.size() : 0;
        ReplayInput controls{};
        bool paused = false, single = false;
        bool driven = pilot.has_value(); // Roteiro ou ação pedida pelo canal local: o teclado não entra.
        SDL_Scancode kept = SDL_SCANCODE_UNKNOWN; // A que o canal local segura.
        if (profile && !benchmark.warmup && benchmark.times.empty()) profile->begin(renderer,*player,*audio);
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            live->poll(renderer,camera.view,camera.period,camera.sky);
            // A ação pedida corre em passo fixo mesmo com a janela pausada.
            if (control && control->busy()) {
                live->step = true;
                driven = control->drives();
                kept = control->holding();
            }
            paused = live->paused;
            single = live->step;
            controls.reset = live->reset;
            if (live->clockSet) {
                camera.destination = camera.period;
                camera.progress = 1;
                place.adjust(camera.view.time);
                live->clockSet = false;
            }
        }
#endif
        targets.frame(camera.view); // Depois do canal local, que pode recarregar a casa.
        bool liveBusy = false;
#ifdef VIGILIA_DEVELOPMENT
        liveBusy = control && control->busy();
#endif
        const bool pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                  !replay.active() && !liveBusy;
        updateMenuCaps(pauseAllowed);
        const auto scene = [&] {
            PadScene now{.idle = !menu.open() && (!player || driven || (paused && !single) || (editor && editor->mode != Editor::Playing))};
            now.panel = menu.open() || domains.cover() >= Cover::Panel ||
                        (game ? game->pointerOpen() || game->monitorOpen() || game->paused() : show && !editor);
            now.cursor = !menu.open() && domains.cover() < Cover::Finder && (!game || game->paused());
            now.viewfinder = !menu.open() && (domains.cover() == Cover::Finder || (game && game->photoMode()));
            now.aiming = stance.aiming;
            now.laden = stance.carrying;
            if (menu.open() || !game)
                now.close = menu.open() || domains.cover() >= Cover::Finder ? SDL_SCANCODE_ESCAPE : SDL_SCANCODE_F1;
            return now;
        };
        gamepad.begin(scene());
        SDL_Event event;
        while (gamepad.poll(event,scene())) {
            // A soltura chega sempre, com menu ou painel aberto ou o canal local conduzindo: senão a ação segurada ficaria
            // presa. O roteiro e a tecla que o canal segura não dependem da janela.
            if (!pilot) {
                if (event.type == SDL_EVENT_KEY_UP && event.key.scancode != kept) {
                    actions.release(event.key.scancode);
                    if (game) game->release(event.key.scancode);
                } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    actions.clear(kept);
                    if (game && kept != SDL_SCANCODE_E) game->release(SDL_SCANCODE_E);
                }
            }
            if (menu.open()) {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    quitRequested = true;
                    continue;
                }
                if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                    const Settings before = active;
                    menu.handleKey(event.key.scancode, active, menuCaps);
                    syncChanged(before, active);
                    handleMenuAction(menu.takeAction());
                }
                continue;
            }
            const auto cover = domains.cover();
            const bool gui = editor || show || cover >= Cover::Finder ||
                (game && (game->pointerOpen() || game->monitorOpen() || game->photoMode() || game->paused()));
            if (gui && !(camera.looking && event.type == SDL_EVENT_MOUSE_MOTION)) ImGui_ImplSDL3_ProcessEvent(&event);
            if ((editor || show) && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode != SDL_SCANCODE_F1 &&
                event.key.scancode != SDL_SCANCODE_ESCAPE &&
                ImGui::GetIO().WantCaptureKeyboard && cover < Cover::Finder &&
                !(game && (game->monitorOpen() || game->photoMode()) &&
                    (event.key.scancode == SDL_SCANCODE_M || event.key.scancode == SDL_SCANCODE_C ||
                    event.key.scancode == SDL_SCANCODE_SPACE || event.key.scancode == SDL_SCANCODE_LEFT ||
                    event.key.scancode == SDL_SCANCODE_RIGHT || event.key.scancode == SDL_SCANCODE_UP ||
                    event.key.scancode == SDL_SCANCODE_DOWN))) continue;
            if (!editor && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                event.key.scancode == SDL_SCANCODE_PAUSE && pauseAllowed) {
                menu.openPause();
                continue;
            }
            if (!editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE) {
                if (cover >= Cover::Finder && domains.key(SDL_SCANCODE_ESCAPE)) continue;
                if (game && game->pointerOpen()) {
                    game->key(SDL_SCANCODE_ESCAPE);
                    continue;
                }
                if (game && !pilot && game->escape()) continue;
                if (player && player->inspecting()) {
                    player->interact();
                    continue;
                }
                if (show) {
                    show = false;
                    continue;
                }
                if (pauseAllowed) {
                    menu.openPause();
                    continue;
                }
            }
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (!editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE)) {
                if (opts.capture || opts.benchmark || pilot) throw std::runtime_error("Execução interrompida");
                if (replay.active()) replay.finish();
                if (editor) {
                    editor->closing = true;
                    continue;
                }
                return;
            }
            if (editor && editor->mode != Editor::Playing) {
                if (editor->mode == Editor::Editing && event.type != SDL_EVENT_KEY_DOWN)
                    camera.drag(window,event,editor->over(ImGui::GetIO().MousePos));
                continue;
            }
            if (!player || (paused && !single) || profile || driven || (replay.active() && !replay.live())) continue;
            if (editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F1) continue;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (press(event.key.scancode,event.key.mod & SDL_KMOD_SHIFT,controls)) {
                    // No teclado, o guia da ocorrência vem com o painel do motor.
                    if (game && event.key.scancode == SDL_SCANCODE_F1 && !gamepad.active()) show = !show;
                    continue;
                }
                if (replay.active()) {
                    switch (event.key.scancode) {
                    case SDL_SCANCODE_F: controls.toggleFlashlight = true; break;
                    case SDL_SCANCODE_T: controls.nextPeriod = true; break;
                    case SDL_SCANCODE_C: controls.nextWeather = true; break;
                    default: break;
                    }
                    continue;
                }
            }
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST && audio) audio->reset();
            // No controle, o guia abre sozinho: o painel do motor é do teclado e o B não o fecharia.
            if (game && gamepad.active() && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F1) continue;
            camera.event(event,show,player->focused() || cover >= Cover::Panel || (game && (game->paused() || game->pointerOpen())),game != nullptr);
        }
        // O que abriu por cima do jogo fica com as teclas; o que estava segurado acaba.
        // Uma folha para a ocorrência, e o que o jogador segurava continua ao fechá-la.
        if ((blocked() && !(game && game->paused())) || (show && !wasShow) || (editor && editor->mode != Editor::Playing)) actions.clear();
        if (wasShow && !show && usePrefs && panelDirty) {
            saveSettings(prefDir, persisted);
            panelDirty = false;
        }
        wasShow = show;
        if (quitRequested) {
#ifdef VIGILIA_DEVELOPMENT
            if (live) live->presented(renderer, camera.view, player ? &*player : nullptr);
#endif
            return;
        }
        if (game) {
            if (game->saveRevision() != lastSaveRev) {
                lastSaveRev = game->saveRevision();
                unsaved = false;
            }
            if (game->loadRevision != lastLoadRev) {
                lastLoadRev = game->loadRevision;
                initialElapsed = place.now();
                unsaved = false;
            }
            game->setExternalPause(menu.inPause());
        }
        auto flags = SDL_GetWindowFlags(window);
        // Jogando, o mouse é a câmera; um painel com cursor, a pausa e a perda de foco o devolvem.
        if (!editor || editor->mode != Editor::Editing)
            camera.look(window,!menu.open() && player && (flags & SDL_WINDOW_INPUT_FOCUS) && !driven && !profile && (!paused || single) &&
                               (!replay.active() || replay.live()) && (editor ? editor->mode == Editor::Playing : !show) &&
                               domains.cover() < Cover::Panel && !(game && (game->pointerOpen() || game->paused())));
        if (flags & SDL_WINDOW_MINIMIZED && opts.liveFd < 0) {
            if (audio) audio->update(camera.view.eye,camera.view.forward,0,true);
            SDL_WaitEventTimeout(nullptr, 100);
            previous = SDL_GetTicksNS();
            dtMs = 0;
            continue;
        }
        const double dt = single || replay.active() || pilot ? Replay::step : opts.capture ? 0. : std::min(.1,dtMs * .001);
        bool muted = !(flags & SDL_WINDOW_INPUT_FOCUS) || profile.has_value();
        if (!menu.open() && player && !muted && (!show || !ImGui::GetIO().WantCaptureKeyboard))
            controls.movement = movement();
        if (!menu.open() && player && !muted && !driven) {
            const auto look = gamepad.turn(float(dt),camera.view.zoom);
            if (look != glm::vec2(0) && !player->focused() && domains.cover() < Cover::Panel) camera.turn(look);
            gamepad.steer(controls.movement);
        }
        if (menu.open() || muted || (paused && !single) || (game && game->paused())) gamepad.calm();
        if (pilot) {
            Span span(Slice::Harness);
            controls.movement = pilot->input(*game,*player,renderer.room(),camera.view);
        }
#ifdef VIGILIA_DEVELOPMENT
        if (control && control->busy()) control->input(controls);
#endif
        if (actions.taken(SDL_SCANCODE_G)) controls.movement.grab = false;
        if (replay.active()) {
            controls.forward = camera.view.forward;
            controls = replay.input(controls,camera.view,*player);
        }
        if (pilot) route.stage = pilot->stage();
        if (pilot && pilot->flashlight()) press(SDL_SCANCODE_F,false,controls);
        if ((game && game->pointerOpen()) || domains.cover() >= Cover::Panel) controls.movement = {};
        if (controls.reset && !menu.open()) {
            place.clear();
            camera.look(window,false);
            if (editor) begin();
            else {
                camera = Camera(start(),opts);
                applySettings();
                enter();
            }
            renew();
            initialElapsed = place.now();
            unsaved = false;
        }
        if (replay.active()) {
            camera.view.forward = controls.forward;
            if (controls.toggleFlashlight) camera.view.flashlight = !camera.view.flashlight;
            if (controls.toggleLamp) camera.view.lamp = !camera.view.lamp;
            if (controls.nextPeriod) camera.period = (camera.period+1)%3;
            if (controls.nextWeather) camera.sky = (camera.sky+1)%3;
        }
        if (player && !player->who().can(Gear::Flashlight)) camera.view.flashlight = false;
        if (player) player->attach(audio ? &*audio : nullptr);
        const People* bodies = place.systems.people;
        if (bodies) bodies->restrain(controls.movement);
        if (!menu.open() && controls.interact && !(bodies && bodies->pinned()) && (!game || (!game->paused() && game->allowsInteraction(*player)))) player->interact();
        const bool held = !game && domains.cover() == Cover::Pause; // Um painel parou o jogo; a ocorrência para sozinha.
        const bool running = !menu.inPause() && !held && (!paused || single) && (!editor || editor->mode == Editor::Playing);
        const auto cameraStart = profile ? SDL_GetTicksNS() : 0;
        if (menu.inTitle()) {
            camera.advance(dt);
            if (audio) {
                audio->setPaused(false);
                audio->update(camera.view.eye, camera.view.forward, camera.view.rain, muted);
            }
        } else if (menu.inPause()) {
            if (audio) {
                audio->setPaused(true);
                audio->update(camera.view.eye, camera.view.forward, 0, muted);
            }
        } else {
            if (running && (!game || !game->paused())) camera.advance(dt);
            if (running) place.follow();
            if (population && running && (!game || !game->paused())) {
                Population::Scene scene = streetScene(game ? game->people(*player) : player->npcs());
                if (game) scene.shots = place.systems.items->strikes(); // Cada aumento é um tiro para a rua.
                population->advance(float(dt),scene);
            }
            if (player && running) {
                const auto physicsStart = profile ? SDL_GetTicksNS() : 0;
                if (!game || !game->paused()) {
                    place.advance(float(dt));
                    player->circuits(camera.view,float(dt));
                    if (!game) domains.advance(float(dt));
                    if (!game || !game->seated()) {
                        if (population) player->crowd(population->solids());
                        player->advance(camera.view,controls.movement,float(dt),*audio);
                        if (const float jolt = player->balance().jolt; jolt > 0) gamepad.rumble(.7f*jolt,.5f*jolt,.18f);
                    }
                }
                if (incident) incident->advance(*player,camera.view,*audio,float(dt),[&] { domains.advance(float(dt)); });
                else acoustics->update(camera.view);
                if (game && !game->paused()) feel(gamepad,*game,camera.view.eye);
                if (dt > 0. && (!game || !game->paused()) && place.now() > initialElapsed) unsaved = true;
                dust.advance(player->feet(), float(dt));
                if (game) while (!game->wallImpacts.empty()) {
                    const auto& impact = game->wallImpacts.front();
                    dust.breach(impact.point, impact.normal, impact.mineral, impact.collapse, camera.view.time);
                    game->wallImpacts.erase(game->wallImpacts.begin());
                }
                const auto soundStart = profile ? SDL_GetTicksNS() : 0;
                Span span(Slice::Audio);
                const auto& v = camera.view;
                const bool silent = muted || (game && game->paused());
                // muted é só o foco da janela; a pausa do jogo entra por setPaused
                // para manter a UI audível (caderno/menu).
                if (!game || !game->paused()) {
                    const bool dialog = game && game->speech();
                    const Machine* blueprint = player->blueprintMachine();
                    bool voiced = false;
                    if (blueprint && !dialog) for (const auto& npc : blueprint->npcs()) {
                        if (npc.speechRemaining <= 0.f || !npc.speech || !npc.voice || *npc.voice < 0) continue;
                        if (game && game->claims(npc.id)) continue;
                        player->speak(npc.id,audio->voice(*npc.voice,npc.feet,npc.speech->c_str(),npc.speechRemaining));
                        voiced = true;
                        break;
                    }
                    if (!dialog && !voiced && npcVoice) audio->voice(-1,{},nullptr,0.f);
                    if (!voiced) player->speak("",{});
                    npcVoice = voiced;
                }
                audio->update(v.eye,v.forward,v.rain,muted);
                audio->setPaused(game && game->paused());
                if (camera.thunder.due && !silent)
                    audio->thunder(std::max(0.f, float(camera.thunder.at - v.time)), camera.thunder.volume);
                if (profile && !benchmark.warmup) profile->simulation(cameraStart,physicsStart,soundStart,SDL_GetTicksNS());
                if (replay.active()) replay.frame(v,*player);
            } else if ((paused || held) && audio) {
                audio->update(camera.view.eye,camera.view.forward,0,muted);
                audio->setPaused(held || (game && game->paused()));
            }
        }
        auto previousMode = editor ? editor->mode : Editor::Playing;
        glm::vec2 reticle(.5f);
        if (player && actors) {
            Span span(Slice::Skinning);
            const float step = running && !(game && game->paused()) ? float(dt) : 0.f;
            if (!avatar) avatar.emplace();
            const auto shots = stance.shots;
            if (game) stance = game->stance(camera.view);
            else domains.stance(stance = {.figure = stance.figure});
            if (stance.shots != shots) gamepad.rumble(.7f,1.f,.16f);
            avatar->advance(*player,camera.view,stance,controls.movement,
                            *actors,renderer.baseFov(),step);
            int width = 0, height = 0;
            SDL_GetWindowSizeInPixels(window,&width,&height);
            if (width > 0 && height > 0) reticle = avatar->reticle(camera.view,float(width)/float(height));
            auto people = game ? game->people(*player) : player->npcs();
            if (place.systems.people) people = place.systems.people->dress(people,*actors);
            if (game) fallen->advance(game->downed(*player), renderer.room(), camera.view, step,
                                      [&](std::string_view id, glm::vec3 feet) { game->lay(*player, id, feet); });
            else {
                const auto downed = place.systems.people->downed();
                std::vector<Downed> falling(downed.begin(), downed.end());
                if (place.systems.beasts) beastsDowned(*place.systems.beasts, falling);
                fallen->advance(falling, renderer.room(), camera.view, step, [&](std::string_view id, glm::vec3 feet) {
                    if (!place.systems.beasts || !beastsLay(*place.systems.beasts, id, feet)) player->lay(id, feet);
                });
            }
            if (game) game->dress();
            const Habitat* wild = game ? &game->creatures :
                place.systems.beasts ? beastsHabitat(*place.systems.beasts) : nullptr;
            actors->animate(avatar->camera(),step,avatar->pose(),population ? population->with(people) : people,
                            game ? &game->state : place.systems.people->shoulder(),
                            wild ? creaturePoses(*wild) : std::span<const CreaturePose>{});
            if (opts.focus <= 0) {
                auto& v = camera.view;
                const bool framing = domains.cover() == Cover::Finder || (game && game->photoMode());
                v.gauge = framing && v.depthOfField;
                // A foto foca o que está no centro do visor.
                const auto focus = !framing ? speakerAhead(*actors,*player,stance,v) :
                                   m.centre > 0 ? std::optional(m.centre) : std::nullopt;
                lens.follow(v,focus,(framing ? Lens::photo : Lens::talk)*blur(),step);
            }
        }
        if (!menu.open()) {
            domains.render(camera.view);
            if (player) player->hear(); // A foto deste quadro.
        }
        if (opts.cast && !player) {
            fallen->advance(downedIn(renderer.room().npcs), renderer.room(), camera.view, float(dt));
            actors->animate(camera.view.eye,float(dt),{},renderer.room().npcs);
        }
        const Machine* blueprintState = player ? player->blueprintMachine() : nullptr;
        bool speaking = false;
        if (blueprintState) for (const auto& npc : blueprintState->npcs())
            speaking |= npc.speechRemaining > 0.f && npc.speech.has_value();
        updateMenuCaps(pauseAllowed);
        const Settings beforeMenu = active;
        bool overlay = [&] {
            Span span(Slice::Interface);
            return interface(renderer,limit,camera,monitor,show,
                             player && !opts.benchmark && (opts.panel || show || game || speaking || place.left > 0 || !place.tip().empty() || domains.cover() != Cover::None) ? &*player : nullptr,
                             place.left > 0 ? std::string_view(place.text) : std::string_view{},place.tip(),editor,game,
                             reticle,gamepad,menu,active,persisted,usePrefs,panelDirty,menuCaps,
                             domains,avatar && !replay.active() ? avatar->frame(camera.view) : camera.view);
        }();
        if (menu.open()) {
            syncChanged(beforeMenu, active);
            handleMenuAction(menu.takeAction());
        }
        // O que os blueprints pediram neste quadro. Gravar vem antes: carregar troca a partida, e ninguém mais espera.
        if (!place.asked.empty()) {
            const auto asked = std::exchange(place.asked,{});
            for (const bool saving : {true,false}) {
                if (!std::ranges::contains(asked,saving,&Place::Asked::saving)) continue;
                const auto problem = !savesFree() ? std::string("O teste do editor não grava nem carrega partidas.") :
                                     saving ? saveFree() : loadFree();
                if (!saving && problem.empty()) break;
                std::array<Value,2> out;
                out[saving].text = problem;
                for (const auto& one : asked) if (one.saving == saving)
                    player->resume(one.ticket,saving && !problem.empty(),std::span(out).first(saving ? 2 : 1));
            }
        }
        if (editor) {
            if (editor->quit) {
                reopenProjects = editor->reopenProjects;
                return;
            }
            if (player && player->failure() != failure) {
                failure = player->failure();
                const auto& at = player->haltedAt();
                if (!failure.empty()) editor->halted(at.graph,at.node,at.object,failure);
            }
            // A imagem da cena já foi desenhada com esta área neste quadro; a troca de câmera não a perde.
            const auto shown = camera.view.area;
            if (previousMode != editor->mode) camera.look(window,false);
            if (editor->mode == Editor::Editing && player) {
                leave();
                player.reset();
                place.clear();
                population.reset();
                avatar.reset();
                audio.reset();
                lens = {};
                acoustics.reset();
                dust.reset();
                camera = *workbench;
                camera.view.area = shown;
                workbench.reset();
            } else if (editor->mode == Editor::Playing && !player) {
                workbench = camera;
                auto options = opts;
                options.period = editor->preview.period;
                options.sky = editor->preview.sky;
                options.upscale = Upscale(editor->preview.upscale);
                options.rays = camera.view.rays;
                // Só o lugar vem da câmera do editor: os ajustes da vista dela não entram no teste.
                View from = opened();
                if (editor->playHere) {
                    from.eye = camera.view.eye;
                    from.forward = camera.view.forward;
                }
                opening.emplace(from,options);
                failure.clear();
                listen();
                begin();
                camera.view.area = shown;
                dust.reset();
            } else if (editor->mode == Editor::Paused) {
                audio->update(camera.view.eye,camera.view.forward,0,muted);
                audio->setPaused(game && game->paused());
            }
            if (editor->mode == Editor::Editing) {
                const auto& preview = editor->preview;
                auto& view = camera.view;
                camera.period = camera.destination = preview.period;
                camera.progress = 1;
                camera.sky = preview.sky;
                view.upscale = editor->workspace.space == Space::Scene ? Upscale(preview.upscale) : Upscale::Off;
                view.gauge = preview.aperture > 0;
                lens.follow(view,m.centre > 0 ? std::optional(m.centre) : std::nullopt,preview.aperture*blur(),float(dt));
                view.daylight = glm::vec3(0);
                view.daylight[preview.period] = 1;
                view.rain = view.wetness = intensity[preview.sky];
                preview.lights ? view.circuits.set() : view.circuits.reset();
                view.lamp = preview.lights || renderer.initial.lamp;
                view.motion = renderer.initial.motion;
                view.farther = 2*std::max(0.f,view.eye.y-renderer.initial.eye.y);
                const auto& room = renderer.room();
                if (preview.doors) for (int i = 0; i < room.doors; ++i)
                    view.motion[i] = room.swung(i,std::numbers::pi_v<float>*.5f);
            }
        }
        const char* capture = monitor.fps > 0 ? opts.capture : nullptr;
        const View* display = &camera.view;
        View evidence;
        std::filesystem::path screenshot;
        if (replay.active()) {
            capture = replay.capture();
            if (capture) {
                evidence = camera.view;
                replay.captureView(evidence);
                display = &evidence;
            }
        } else if (pilot && pilot->capture()) {
            screenshot = std::filesystem::path(opts.rescue) / pilot->capture();
            screenshot += ".png";
            capture = screenshot.c_str();
        }
        dust.fill(camera.view,camera.view.time);
        if (avatar && display == &camera.view) display = &avatar->frame(camera.view);
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            display = &live->display(*display);
            capture = live->capture();
        }
#endif
        if (editor && editor->mode == Editor::Editing) {
            evidence = editor->sceneView(camera.view);
            display = &evidence;
        }
        if (editor && !avatar) editor->poseActors(*display,float(dt));
        if (population) population->present(renderer);
        if (!renderer.draw(*display, overlay, capture)) {
            if (!replay.active() && !single && !pilot) {
                dtMs = 0;
                continue;
            }
            // Perder a superfície, recriá-la e apresentar são chamadas distintas.
            // Não consumir outra entrada nem repetir a simulação durante a troca.
            const auto deadline = SDL_GetTicks() + 5000;
            while (!renderer.draw(*display,overlay,capture)) {
                SDL_PumpEvents();
                if (SDL_GetTicks() >= deadline || SDL_HasEvent(SDL_EVENT_QUIT) ||
                    SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED))
                    throw std::runtime_error("Apresentação interrompida durante passo fixo");
                SDL_Delay(1);
            }
        }
        if (asked && !renderer.upscaleUnavailable().empty()) {
            std::fprintf(stderr,"DLSS indisponível; seguindo com TAA. %s\n",renderer.upscaleUnavailable().c_str());
            asked = false;
        }
        if (askedRays && !renderer.raysUnavailable().empty()) {
            std::fprintf(stderr,"Reflexos por raios indisponíveis; seguindo com os da tela. %s\n",renderer.raysUnavailable().c_str());
            askedRays = false;
        }
        if (pilot && game->impacts.size() > previousImpacts)
            std::printf("Quadro da ruptura até a apresentação: %.2f ms\n",(SDL_GetTicksNS()-frameStart)*1e-6);
        if (pilot && pilot->done()) {
            route.print();
            renderer.reportMemory();
            std::puts("Roteiro concluído: ocorrência resolvida e pagamento integral confirmado.");
            return;
        }
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            live->presented(renderer,camera.view,player ? &*player : nullptr);
            if (live->stop) return;
        }
#endif
        if (menu.screen() == TitleMenu::Screen::Loading) loadingShown = true;
        if (quitRequested) return;
        if (replay.active()) {
            replay.presented();
            if (replay.done()) { replay.finish(); return; }
        }
        if (capture && opts.capture) {
            std::printf("Captura: %s | CPU envio %.2f ms | GPU %.2f ms\n", capture, m.cpuMs, m.gpuMs);
            return;
        }
        const bool throttled = (editor && editor->yielding()) || menu.inTitle();
        const auto now = limit.finish(previous, throttled ? SDL_NS_PER_SECOND / 30 : 0);
        dtMs = (now - previous) * 1e-6;
        previous = now;
        if (pilot) trace->finish(now, dtMs, capture, route.sample(dtMs, capture, m), m);
        if (opts.benchmark) {
            if (benchmark.sample(dtMs, m, camera.view.flashlight, profile ? &*profile : nullptr, renderer)) return;
        } else if ((!editor && show) || (editor && editor->statistics && editor->mode != Editor::Editing) ||
                   opts.capture || pilot) monitor.sample(dtMs, renderer);
    }
}
}
}

int main(int argc, char** argv) {
    SDL_Window* window = nullptr;
    int result = 0;
    bool reopenProjects = false;
    try {
        const auto opts = venn::parse(argc, argv);
        std::optional<venn::GameSpec> gameSpec;
        if (opts.game) gameSpec = venn::GameSpec::load(opts.game);
        // Sem tela, a janela só dá tamanho e eventos: não exige servidor gráfico nem superfície Vulkan.
        if (opts.headless) SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE);
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        const bool fixed = opts.capture || opts.benchmark || opts.routeMode == "scenario" || opts.rescue;
        const int winW = opts.width ? opts.width : fixed ? 1920 : 1280;
        const int winH = opts.height ? opts.height : fixed ? 1080 : 720;
        window = SDL_CreateWindow("UmbraCore Engine " VIGILIA_VERSION, winW, winH,
                                  (opts.headless ? 0 : SDL_WINDOW_VULKAN) |
                                  (fixed ? SDL_WINDOW_BORDERLESS : SDL_WINDOW_RESIZABLE));
        if (!window) throw std::runtime_error(SDL_GetError());
        if (gameSpec) SDL_SetWindowTitle(window, gameSpec->name.c_str());
        if (opts.editorFd >= 0) {
            SDL_SetWindowTitle(window,"UmbraCore Engine " VIGILIA_VERSION " | Editor 3D");
            SDL_SetWindowMinimumSize(window,960,580);
        }
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImFontConfig font;
        font.SizePixels = 16.f;
        ImGui::GetIO().Fonts->AddFontDefault(&font);
        venn::theme::apply(ImGui::GetStyle());
        if (!ImGui_ImplSDL3_InitForVulkan(window)) throw std::runtime_error(SDL_GetError());
        venn::run(window, opts, gameSpec, reopenProjects);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "VIGÍLIA: %s\n", error.what());
        result = 1;
    }
    if (ImGui::GetCurrentContext()) {
        if (ImGui::GetIO().BackendPlatformUserData) ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    if (result == 0 && reopenProjects) result = 75;
    return result;
}
