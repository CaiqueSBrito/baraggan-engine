#include "../platform/ipc_socket.hpp"
#ifdef _WIN32
#include <psapi.h>
#endif
#include "../render/renderer.hpp"
#include "../audio/acoustics.hpp"
#include "../audio/audio.hpp"
#include "../animation/avatar.hpp"
#include "../gameplay/exploration.hpp"
#include "../world/population.hpp"
#include "../actors/fallen.hpp"
#include "../gameplay/case_actions.hpp"
#include "../platform/gamepad.hpp"
#include "../render/lens.hpp"
#include "../blueprint/blueprint.hpp"
#include "../editor/editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../diagnostics/replay.hpp"
#include "../diagnostics/profile.hpp"
#include "../diagnostics/trace.hpp"
#include "../case/incident.hpp"
#include "../world/navigation.hpp"
#include "../case/journey.hpp"
#include "../case/occurrence_spec.hpp"
#include "contracts.hpp"
#include "../case/content.hpp"
#include "../case/pilot.hpp"
#include "boot.hpp"
#include "module.hpp"
#include "../world/weather.hpp"
#include "../render/dust.hpp"
#include "../ui/overlay.hpp"
#include "../ui/pass_graph.hpp"
#include "../ui/theme.hpp"
#include "../ui/game_art.hpp"
#include "packages.hpp"
#include "settings.hpp"
#include "../ui/title.hpp"
#include "../blueprint/domains/all.hpp"
#include "../gameplay/scene_targets.hpp"
#include "../gameplay/driving.hpp"
#include "../gameplay/session.hpp"
#include "../gameplay/snapshot.hpp"
#include "../gameplay/player_actions.hpp"
#include "../blueprint/systems.hpp"
#include "../blueprint/nodes/casa.hpp"
#include "../blueprint/nodes/caso.hpp"
#include "../blueprint/nodes/criaturas.hpp"
#include "../blueprint/nodes/energia.hpp"
#include "../blueprint/nodes/tela.hpp"
#include "../blueprint/nodes/pessoas.hpp"
#include <filesystem>
#ifdef VIGILIA_DEVELOPMENT
#include "../diagnostics/live.hpp"
#include "../diagnostics/driving_benchmark.hpp"
#include "../diagnostics/intelligence_tool.hpp"
#include <iostream>
#include "../editor/animation_panel.hpp"
#include "../case/case_control.hpp"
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
#include <cstdlib>
#include <functional>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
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
    {SDL_SCANCODE_B, "Desvirar veículo"},
    {SDL_SCANCODE_F4, "Contratos"}, {SDL_SCANCODE_T, "Período"}, {SDL_SCANCODE_C, "Clima"}, {SDL_SCANCODE_R, "Restaurar"},
    {SDL_SCANCODE_UNKNOWN, "Fechar"},
};
constexpr PadPage freeWheel[]{{"Casa", freeChoices}};
constexpr PadMap freePad{freeButtons, freeWheel};

struct Options {
    bool benchmark{}, validation{}, panel = true, hud = true, flashlight{}, blackout{}, bloom{}, headless{}, cast{};
    int period = 0, sky = 1;
    bool periodSet{}, skySet{}; // Escolhidos por quem rodou; valem mais que os da cena.
    int editorFd = -1, liveFd = -1, progressiveFd = -1, debug = 0;
    const char* packages = nullptr;
    const char* package = nullptr;
    const char* rescue = nullptr;
    unsigned simFps{};
    const char* occurrence = nullptr;
    const char* game = nullptr;
    const char* data = nullptr;  // Pasta das partidas e preferências desta execução.
    bool resume{};               // Começa da partida salva, se houver.
    std::optional<glm::vec3> spot; // --inicio: x, z e rumo em graus.
    const char* module = nullptr; // Módulo nativo do projeto; vale com qualquer modo.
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

glm::dvec3 parseCoords(int argc, char** argv, int& i, std::string_view flag) {
    if (i + 3 >= argc)
        throw std::runtime_error(std::string(flag) + " requer três coordenadas X Y Z em metros");
    glm::dvec3 value{};
    for (int axis = 0; axis < 3; ++axis) {
        std::string_view text = argv[++i];
        if (text.size() > 1 && text[0] == '+' && text[1] != '+' && text[1] != '-') text.remove_prefix(1);
        double number = 0.0;
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
        if (ec != std::errc{} || ptr != text.data() + text.size() || !std::isfinite(number))
            throw std::runtime_error(std::string(flag) + " requer três coordenadas numéricas finitas (X Y Z)");
        value[axis] = number;
    }
    return value;
}

Options parse(int argc, char** argv) {
    Options opts;
    std::optional<glm::dvec3> eye, look;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--benchmark") opts.benchmark = true;
        else if (arg == "--validation") opts.validation = true;
        else if (arg == "--no-hud") opts.panel = opts.hud = false;
        else if (arg == "--sem-painel") opts.panel = false;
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
        else if (arg == "--continuar") opts.resume = true;
        else if (arg == "--dados") {
            if (i + 1 >= argc || !argv[i + 1][0]) throw std::runtime_error("--dados requer a pasta das partidas");
            opts.data = argv[++i];
        }
        else if (arg == "--inicio") opts.spot = glm::vec3(parseCoords(argc, argv, i, arg));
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
        else if (arg == "--sim-fps" && i+1 < argc) {
            const std::string_view rate = argv[++i];
            if (rate == "30") opts.simFps = 30;
            else if (rate == "60") opts.simFps = 60;
            else if (rate == "144") opts.simFps = 144;
            else throw std::runtime_error("--sim-fps requer 30, 60 ou 144");
        }
        else if (arg == "--resgate" && i+1 < argc) opts.rescue = argv[++i];
        else if (arg == "--modulo") {
            if (i + 1 >= argc || !argv[i + 1][0]) throw std::runtime_error("--modulo requer o arquivo do módulo nativo do projeto");
            opts.module = argv[++i];
        }
        else if (arg == "--ocorrencia" && i+1 < argc) opts.occurrence = argv[++i];
        else if (arg == "--overlay" && i+1 < argc) opts.overlay = argv[++i];
        else if ((arg == "--record" || arg == "--play" || arg == "--verify" || arg == "--scenario") && i+1 < argc) {
            if (!opts.routeMode.empty()) throw std::runtime_error("Use um percurso por execução");
            opts.routeMode = arg.substr(2);
            opts.routePath = argv[++i];
        } else if (arg == "--editor-fd" && i+1 < argc) {
            opts.editorFd = ipc::channelArgument(argv[++i], arg);
        } else if (arg == "--progressive-fd" && i+1 < argc) {
            opts.progressiveFd = ipc::channelArgument(argv[++i], arg);
#ifdef VIGILIA_DEVELOPMENT
        } else if (arg == "--live-fd" && i+1 < argc) {
#ifdef _WIN32
            if (std::string_view(argv[++i]) != "0") throw std::runtime_error("Valor inválido para --live-fd");
            opts.liveFd = 0; // Ativa o canal nomeado do ambiente, sem adotar stdin.
#else
            opts.liveFd = ipc::channelArgument(argv[++i], arg);
#endif
#endif
        } else if (arg == "--debug" && i+1 < argc) {
            std::string_view text = argv[++i];
            auto end = text.data()+text.size();
            auto [ptr, ec] = std::from_chars(text.data(),end,opts.debug);
            if (ec != std::errc{} || ptr != end || opts.debug < 0 || opts.debug > 12)
                throw std::runtime_error("Valor inválido para --debug");
        }
        else if (arg == "--period" && i + 1 < argc) {
            std::string_view period = argv[++i];
            if (period == "day") opts.period = 0;
            else if (period == "dusk") opts.period = 1;
            else if (period == "night") opts.period = 2;
            else throw std::runtime_error("--period requer day, dusk ou night");
            opts.periodSet = true;
        }
        else if (arg == "--weather" && i + 1 < argc) {
            std::string_view sky = argv[++i];
            if (sky == "dry") opts.sky = 0;
            else if (sky == "rain") opts.sky = 1;
            else if (sky == "storm") opts.sky = 2;
            else throw std::runtime_error("--weather requer dry, rain ou storm");
            opts.skySet = true;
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
                                      "[--headless] [--no-hud] [--sem-painel] [--cast] [--flashlight] [--blackout] [--bloom] [--focus METROS] [--period day|dusk|night] "
                                      "[--camera CÔMODO | --eye X Y Z --look X Y Z] "
                                      "[--dlss off|native|quality|balanced|performance] [--raios] "
                                      "[--weather dry|rain|storm] [--time segundos] [--modulo ARQUIVO] "
                                      "[--dados PASTA] [--continuar | --inicio X Z GRAUS]");
    }
    if (opts.progressiveFd >= 0 && (!opts.package || !opts.packages || opts.editorFd >= 0 || opts.resume ||
        opts.game || opts.occurrence || opts.benchmark || opts.capture || !opts.routeMode.empty() || opts.rescue))
        throw std::runtime_error("--progressive-fd requer partida nova com --package e --packages");
#ifdef _WIN32
    if (opts.progressiveFd >= 0 && (opts.editorFd >= 0 || opts.liveFd >= 0))
        throw std::runtime_error("Só um canal pode usar o bootstrap pela entrada padrão");
#endif
    if (opts.game && (opts.benchmark || opts.capture || !opts.routeMode.empty() ||
        opts.editorFd >= 0 || opts.package || opts.occurrence || opts.rescue))
        throw std::runtime_error("--jogo é incompatível com --benchmark, --capture, percursos, editor, caso e --package");
    if (opts.game) opts.panel = false;
    if ((opts.resume || opts.spot) && (opts.benchmark || opts.capture || !opts.routeMode.empty() || opts.editorFd >= 0 ||
        opts.game || opts.rescue))
        throw std::runtime_error("--continuar e --inicio são de uma partida jogada, sem --jogo, editor, captura ou percurso");
    if (int(opts.resume) + int(opts.spot.has_value()) + int(opts.occurrence != nullptr) > 1)
        throw std::runtime_error("Use só um de --continuar, --inicio e --ocorrencia");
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
    if (opts.simFps && !opts.rescue) throw std::runtime_error("--sim-fps requer --resgate");
    if (opts.rescue && !opts.occurrence) throw std::runtime_error("--resgate requer --ocorrencia MANIFESTO");
    if (opts.headless && !opts.capture && !opts.benchmark && !opts.rescue && opts.liveFd < 0 &&
        (opts.routeMode.empty() || opts.routeMode == "record"))
        throw std::runtime_error("--headless requer execução automática: --capture, --benchmark, --resgate ou percurso gravado");
    if (opts.occurrence) {
        opts.period = 2;
        opts.periodSet = true;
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

// A hora e o clima autorados na cena valem onde a linha de comando não escolheu; percursos partem do padrão.
Options ambient(Options chosen, const Room& room) {
    if (!chosen.routeMode.empty()) return chosen;
    if (!chosen.periodSet && room.hour) chosen.period = periodAt(*room.hour);
    if (!chosen.skySet && room.precipitation) chosen.sky = *room.precipitation;
    return chosen;
}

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
    bool simulatedWeather = false;
    std::optional<WeatherPreset> forcedWeather;
    StormThunder thunder;

    Camera(const View& initial, const Options& opts)
        : view(initial), period(opts.period), sky(opts.sky), destination(period) {
        forcedWeather = opts.skySet ? std::optional{WeatherPreset(opts.sky)} : std::nullopt;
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

    void applyWeather() {
        if (!simulatedWeather) {
            view.climate.reset();
            return;
        }
        const auto conditions = weather.conditions();
        const auto calendar = weather.calendar();
        view.rain = conditions.precipitation;
        view.wetness = weather.groundMoisture();
        view.climate = ViewWeather{.wind = {conditions.windX,conditions.windZ},
            .gust = conditions.gust, .cloud = conditions.cloud, .visibility = conditions.visibility,
            .temperature = conditions.temperature, .electrical = conditions.electrical,
            .surfaceWater = weather.surfaceWater(), .moonLight = calendar.moonLight,
            .hour = calendar.hour, .month = calendar.month, .day = calendar.day, .period = calendar.period};
        const float hour = calendar.hour;
        const glm::vec3 day{1,0,0}, dusk{0,1,0}, night{0,0,1};
        const auto blend = [hour](glm::vec3 a, glm::vec3 b, float start, float end) {
            return glm::mix(a,b,glm::smoothstep(start,end,hour));
        };
        if (hour < 4) view.daylight = night;
        else if (hour < 6) view.daylight = blend(night,dusk,4,6);
        else if (hour < 8) view.daylight = blend(dusk,day,6,8);
        else if (hour < 17) view.daylight = day;
        else if (hour < 18) view.daylight = blend(day,dusk,17,18);
        else if (hour < 20) view.daylight = blend(dusk,night,18,20);
        else view.daylight = night;
    }

    void advance(double seconds) {
        const double previousTime = view.time;
        view.time += seconds;
        if (simulatedWeather) {
            applyWeather();
            const float electrical = weather.conditions().electrical;
            if (flashes && electrical > .15f) {
                const auto storm = weather.evaluate(previousTime,view.time,1.f);
                view.lightning = storm.lightning * electrical;
                thunder = storm.thunder;
                thunder.volume *= electrical;
            } else {
                view.lightning = 0;
                thunder = {};
            }
            return;
        }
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
        case SDL_SCANCODE_C:
            if (!inCase) {
                sky = (sky + 1) % 3;
                if (simulatedWeather) weather.setOverride(WeatherOverride::Explicit,WeatherPreset(sky));
            }
            break;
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
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS info{};
    return GetProcessMemoryInfo(GetCurrentProcess(),&info,sizeof(info)) ? info.WorkingSetSize / 1048576. : 0.;
#else
    // VmRSS do processo, não a capacidade de memória do sistema.
    auto file = std::fopen("/proc/self/status", "r");
    if (!file) return 0;
    char line[256];
    unsigned long kib = 0;
    while (std::fgets(line, sizeof(line), file))
        if (std::sscanf(line, "VmRSS: %lu", &kib) == 1) break;
    std::fclose(file);
    return kib / 1024.;
#endif
}

double onePercentLow(const std::vector<double>& sorted) {
    const size_t worst = (sorted.size() + 99) / 100;
    return 1000. * worst / std::accumulate(sorted.end() - worst, sorted.end(), 0.);
}

struct Monitor {
    std::vector<double> times;
    PassGraph passes;
    double elapsed = 0, fps = 0, low = 0, rss = 0;

    void sample(double ms, Renderer& renderer) {
        passes.push(ms,renderer.metrics);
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

const char* performanceField(bool inEditor, const char* label, const char* id) {
    if (!inEditor) {
        ImGui::SetNextItemWidth(165);
        return label;
    }
    ImGui::TextUnformatted(label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    return id;
}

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

    bool controls(bool inEditor) {
        static constexpr const char* labels[] = {
            "Sem limite", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "200 FPS", "Personalizado"
        };
        static_assert(IM_ARRAYSIZE(labels) == IM_ARRAYSIZE(rates) + 1);
        bool changed = ImGui::Combo(performanceField(inEditor,"Limite de FPS","##limite_fps"), &preset, labels, IM_ARRAYSIZE(labels));
        const bool manual = preset == IM_ARRAYSIZE(rates);
        if (manual) {
            if (ImGui::InputInt(performanceField(inEditor,"FPS (10 a 1000)","##fps_manual"), &custom, 1, 10)) {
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

void panel(Renderer& renderer, FrameLimit& limit, Camera& camera, const Monitor& stats, Editor* editor = nullptr,
           Settings* active = nullptr, Settings* persisted = nullptr, bool* dirty = nullptr) {
    const auto& m = renderer.metrics;
    auto& view = camera.view;
    const auto screen = ImGui::GetIO().DisplaySize;
    constexpr auto flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse;
    const auto* fonts = editor ? &editor->fonts[size_t(editor->workspace.textSize)] : nullptr;
    std::optional<ImGuiStyle> gameStyle;
    bool visible;
    if (editor) {
        ImGui::PushFont(fonts->text);
        const float margin = ui::px(24), inset = std::min(margin,screen.x*.1f);
        const auto& workspace = editor->workspace;
        const float top = workspace.bar.at.y+workspace.bar.size.y+margin;
        const float height = workspace.status.at.y-top-margin;
        const float width = std::min(ui::px(345),screen.x-2*inset);
        if (width <= 0.f || height <= 0.f) {
            ImGui::PopFont();
            return;
        }
        auto& style = ImGui::GetStyle();
        gameStyle.emplace(style);
        skin::apply(style,ui::px(1));
        style.WindowRounding = ui::px(6);
        style.WindowBorderSize = 1.f;
        style.WindowMinSize = {1,1};
        ImGui::SetNextWindowSizeConstraints({width,0}, {width,height});
        ImGui::SetNextWindowPos({screen.x-inset,top},ImGuiCond_Always,{1,0});
        ImGui::SetNextWindowBgAlpha(.96f);
        visible = ImGui::Begin("Desempenho",&editor->statistics,flags | ImGuiWindowFlags_NoSavedSettings |
                               ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::PushTextWrapPos();
    } else {
        ImGui::SetNextWindowSizeConstraints({0,0}, {FLT_MAX, screen.y - 36.f});
        ImGui::SetNextWindowPos({18,18}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(.91f);
        visible = ImGui::Begin("Baraggan Engine " VIGILIA_VERSION, nullptr, flags);
        if (const auto at = ImGui::GetWindowPos(); at.y < 0.f) ImGui::SetWindowPos({at.x,0});
    }
    const auto end = [&] {
        if (editor) ImGui::PopTextWrapPos();
        ImGui::End();
        if (editor) {
            ImGui::GetStyle() = *gameStyle;
            ImGui::PopFont();
        }
    };
    if (!visible) { end(); return; }

    const auto geometry = [&] {
        const auto* zone = renderer.room().zone(view.eye);
        ImGui::TextColored(editor ? skin::notice : ImVec4{.94f,.75f,.48f,1}, "%s", zone ? zone->name : "Exterior");
        ImGui::Text("%s", m.adapter.c_str());
        ImGui::Text("%u x %u    %u / %u triângulos", m.width, m.height, m.visibleTriangles, m.triangles);
        if (m.innerWidth != m.width) ImGui::Text("Cena em %u x %u", m.innerWidth, m.innerHeight);
        ImGui::TextDisabled("%u lotes ocultos   Páginas: %u entradas, %u saídas", m.occluded, m.uploads, m.evictions);
        ImGui::Text("%u materiais    %u shaders", m.materials, m.shaders);
    };
    const auto details = [&] {
        ImGui::TextDisabled("Espera GPU %.2f   Imagem %.2f   Apresentar %.2f ms", m.fenceMs, m.acquireMs, m.presentMs);
        if (stats.rss > 0.) ImGui::Text("RAM %.0f MiB    Alocações VMA locais %.0f MiB", stats.rss, m.allocated / 1048576.);
        else ImGui::Text("RAM indisponível    Alocações VMA locais %.0f MiB", m.allocated / 1048576.);
    };
    const auto heap = [&](const char* label) {
        ImGui::Text("%s  %.0f / %.0f MiB", label, m.localUsage / 1048576., m.localBudget / 1048576.);
    };
    if (editor) {
        if (stats.fps > 0.) {
            ImGui::PushFont(fonts->bold);
            ImGui::TextColored(skin::accent,"%.1f FPS    %.2f ms",stats.fps,1000./stats.fps);
            ImGui::PopFont();
        } else ImGui::TextDisabled("Aquecendo...");
        ImGui::Text("CPU (envio)  %.2f ms",m.cpuMs);
        ImGui::Text("GPU  %.2f ms",m.gpuMs);
        stats.passes.draw(ImGui::GetContentRegionAvail().x,ui::px(72));
        ImGui::Separator();
        if (m.driverBudget) {
            heap("Memória de vídeo");
            if (m.localBudget) {
                const float used = float(std::min(1.,double(m.localUsage)/double(m.localBudget)));
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram,skin::jade);
                ImGui::ProgressBar(used,{-FLT_MIN,ui::px(6)},"");
                ImGui::PopStyleColor();
            }
        } else ImGui::TextDisabled("Memória de vídeo  indisponível");
        if (ui::choice(ICON_LAYERS "  Vistas de diagnóstico",view.debug != 0,{-FLT_MIN,0}))
            ImGui::OpenPopup("##diagnóstico");
        if (ImGui::BeginPopup("##diagnóstico")) {
            for (int i = 0; i < IM_ARRAYSIZE(ui::debugViews); ++i)
                if (ImGui::MenuItem(ui::debugViews[i],nullptr,view.debug == i)) view.debug = i;
            ImGui::EndPopup();
        }
        if (!ImGui::CollapsingHeader("Detalhes")) { end(); return; }
        geometry();
        if (stats.fps > 0.) ImGui::TextDisabled("1%% low %.1f FPS",stats.low);
        details();
    } else {
        geometry();
        ImGui::Separator();
        if (stats.fps > 0.)
            ImGui::Text("%.1f FPS   %.2f ms   1%% low %.1f FPS", stats.fps, 1000./stats.fps, stats.low);
        else ImGui::TextUnformatted("Aquecendo...");
        ImGui::Text("Envio CPU  %.2f ms     GPU  %.2f ms", m.cpuMs, m.gpuMs);
        stats.passes.draw(370,104);
        details();
        if (m.driverBudget) heap("Heap local");
    }
    ImGui::Separator();
    bool vsync = renderer.vsync();
    const char* unlocked = renderer.unlockedMode();
    ImGui::BeginDisabled(!unlocked);
    if (ImGui::Checkbox("VSync", &vsync)) {
        renderer.setVSync(vsync);
        if (active && persisted && dirty) { active->vsync = persisted->vsync = vsync; *dirty = true; }
    }
    ImGui::EndDisabled();
    if (!editor) ImGui::SameLine(185);
    ImGui::TextDisabled("%s", !unlocked ? "FIFO obrigatório" : vsync ? "FIFO" : unlocked);
    if (limit.controls(editor != nullptr) && active && persisted && dirty) {
        active->fpsLimit = persisted->fpsLimit = limit.currentFps();
        *dirty = true;
    }
    ImGui::Separator();
    ImGui::Combo(performanceField(editor != nullptr,padHint("Período  [T]","Período"),"##periodo"), &camera.period, periods, IM_ARRAYSIZE(periods));
    ImGui::Combo(performanceField(editor != nullptr,padHint("Clima  [C]","Clima"),"##clima"), &camera.sky, skies, IM_ARRAYSIZE(skies));
    if (camera.sky == 2) ImGui::Checkbox("Relâmpagos", &camera.flashes);
    ImGui::Checkbox("Abajur", &view.lamp);
    if (!editor) ImGui::SameLine(195);
    ImGui::Checkbox(padHint("Lanterna  [F]"), &view.flashlight);
    ImGui::BeginDisabled(!view.lamp);
    ImGui::SliderFloat(performanceField(editor != nullptr,"Altura da lâmpada","##altura_lampada"), &view.bulbOffset,
                       -.10f, .14f, "%+.2f m", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
    ImGui::Checkbox("Adaptação ocular", &view.autoExposure);
    if (ImGui::SliderFloat(performanceField(editor != nullptr,view.autoExposure ? "Compensação" : "Exposição","##exposição"),
                           &view.exposure, .15f, 3.f, "%.2fx", ImGuiSliderFlags_AlwaysClamp) && active && persisted && dirty) {
        active->brightness = persisted->brightness = view.exposure;
        *dirty = true;
    }
    ImGui::Separator();
    ImGui::Checkbox("Sombras", &view.shadows);
    if (!editor) ImGui::SameLine(195);
    ImGui::Checkbox("Luz indireta", &view.indirect);
    ImGui::Checkbox("Reflexos", &view.reflections);
    if (!editor) ImGui::SameLine(195);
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
    if (!editor) ImGui::SameLine(195);
    ImGui::BeginDisabled(view.upscale != Upscale::Off);
    ImGui::Checkbox("TAA", &view.temporal);
    ImGui::EndDisabled();
    ImGui::Checkbox("Bloom", &view.bloom);
    if (!editor) ImGui::SameLine(195);
    ImGui::Checkbox("Profundidade de campo", &view.depthOfField);
    const auto& unavailable = renderer.upscaleUnavailable();
    int upscale = unavailable.empty() ? int(view.upscale) : 0;
    ImGui::BeginDisabled(!unavailable.empty());
    if (ImGui::Combo(performanceField(editor != nullptr,"DLSS","##dlss"),&upscale,upscaleNames.data(),int(upscaleNames.size()))) {
        view.upscale = Upscale(upscale);
        if (active && persisted && dirty) { active->dlss = persisted->dlss = view.upscale; *dirty = true; }
    }
    ImGui::EndDisabled();
    if (unavailable.empty()) ImGui::TextDisabled("%s",upscaleCredit);
    else ImGui::TextWrapped("%s",unavailable.c_str());
    ImGui::Separator();
    ImGui::TextDisabled("%s",padHint("WASD andar   Shift correr   Ctrl agachar","LS andar   {L3} correr   {B} agachar"));
    ImGui::TextDisabled("%s",padHint(editor ? "Mouse olhar   E usar   G mover" : "Mouse olhar, sem o painel   E usar   G mover",
                                     "RS olhar   {A} usar   {RB} mover"));
    ImGui::TextDisabled("%s",editor ? "R recomeçar   F6 pausar   Esc parar"
                                   : padHint("F5 salvar   F9 carregar   R restaurar   F1 painel   Esc sair","{LB} ações   {Start} painel"));
    end();
}

// Pacotes de modelo das espécies que a ocorrência usa.
void includeSpecies(Actors& actors, const OccurrenceSpec& spec) {
    for (const auto& member : spec.creatures) {
        const auto path = packagesDir() / "especies" / (member.species->id+".vig");
        if (!std::filesystem::exists(path))
            throw std::runtime_error("O modelo da espécie \""+member.species->id+"\" não está em "+path.string()+
                                     ". Publique a espécie de novo na aba Criaturas da Biblioteca.");
        actors.includeSpecies(path);
    }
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
    double played() const override { return game ? game->played() : seconds; }
    // Segundos desde a meia-noite do primeiro dia do mundo; a ocorrência conta por cima do ponto em que começou.
    double worldTime() const { return game ? anchor+game->seconds() : first+seconds; }
    bool migrateWeather = false;
    void syncWeather(bool alignCase = false) {
        if (!camera.simulatedWeather) return;
        const double at = worldTime();
        if (migrateWeather) {
            camera.weather.begin(std::max(0.,at));
            if (camera.forcedWeather) camera.weather.setOverride(WeatherOverride::Explicit,camera.forcedWeather);
            migrateWeather = false;
        } else camera.weather.advanceTo(at);
        camera.applyWeather();
        if (game) game->sampleRain(camera.weather.precipitationMinutes(),alignCase);
    }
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
        systems.weather = camera.simulatedWeather ? &camera.weather : nullptr;
        if (camera.simulatedWeather) {
            camera.weather.begin(daySecond);
            if (camera.forcedWeather) camera.weather.setOverride(WeatherOverride::Explicit,camera.forcedWeather);
            migrateWeather = false;
            camera.applyWeather();
        }
    }
    // Acerta a hora do dia sem mexer no tempo que já correu: nenhum prazo vence por isso.
    void adjust(double daySecond) {
        first = daySecond-seconds;
        clockPeriod = camera.period;
    }
    // Trocar o período fora da ocorrência acerta o relógio.
    void follow() {
        if (!game && camera.period != clockPeriod) {
            double at = opening[camera.period];
            if (camera.simulatedWeather) {
                at += 86400*std::floor(worldTime()/86400);
                if (at < worldTime()) at += 86400;
            }
            adjust(at);
        }
    }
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
        if (game) {
            game->skip(passed);
            if (game->tracksRain()) syncWeather();
            return;
        }
        seconds += passed;
        skipped += passed;
        if (seconds >= until) hurry(1,never); // Senão `advance` voltaria o relógio para `until`.
    }
    void sky(int index) override {
        camera.sky = index;
        if (camera.simulatedWeather) {
            syncWeather();
            camera.weather.setOverride(WeatherOverride::Rule,index == 3 ? std::nullopt : std::optional{WeatherPreset(index)});
            camera.applyWeather();
        }
    }
    bool dailySky(int startSecond, int endSecond, int inside, int outside) override {
        if (!camera.simulatedWeather) return false;
        syncWeather();
        const auto preset = [](int index) -> std::optional<WeatherPreset> {
            return index == 3 ? std::nullopt : std::optional{WeatherPreset(index)};
        };
        WeatherDailyRule rule{startSecond,endSecond,preset(inside),preset(outside)};
        camera.weather.setDailyRule(rule.inside || rule.outside ? std::optional{rule} : std::nullopt);
        camera.applyWeather();
        return true;
    }
    void store(const Ticket& ticket, bool saving) override {
        if (game) game->store(ticket,saving);
        else asked.push_back({ticket,saving});
    }
    std::filesystem::path file() const override { return saved ? saved() : std::filesystem::path(); }
    bool pay(std::string_view id, std::string_view receipt, double value) override {
        if (provisional && *provisional) return false;
        if (game) return game->recordPayment(int(value));
        return journey ? journey->receipt(id,receipt,value) : payReceipt(file(),id,receipt,value);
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
        // A troca de contrato lê este JSON em memória, sem o parser converter os índices para unsigned.
        out["ceu"] = unsigned(camera.sky);
        if (camera.simulatedWeather) {
            if (worldTime() > camera.weather.worldTime()) {
                Weather current = camera.weather;
                current.advanceTo(worldTime());
                out["clima"] = current.save();
            } else out["clima"] = camera.weather.save();
        }
        if (game && !journey) return; // Na campanha o relógio é do mundo, também durante a ocorrência.
        out["inicio"] = first;
        out["segundos"] = worldTime()-first;
        out["periodo"] = unsigned(camera.period);
    }
    void check(const nlohmann::json& in) const override {
        const auto need = [](bool right) {
            if (!right) throw std::invalid_argument("a parte \"lugar\" do arquivo está errada");
        };
        need(in.is_object());
        if (camera.simulatedWeather && in.contains("clima")) {
            Weather checked = camera.weather;
            checked.load(in["clima"]);
        }
        if (const auto shown = in.find("dicas"); shown != in.end()) {
            need(shown->is_array());
            for (const auto& one : *shown) need(one.is_array() && one.size() == 2 && one[0].is_string() && one[1].is_string());
        }
        need(in.contains("energia") && in["energia"].is_boolean());
        // A partida de ocorrência anterior ao campo segue com o céu de agora.
        need(in.contains("ceu") ? in["ceu"].is_number_unsigned() &&
             (in["ceu"] < std::size(skies) || (camera.simulatedWeather && in["ceu"] == 3)) : game != nullptr);
        if (game) {
            if (in.contains("inicio"))
                need(in["inicio"].is_number() && in.contains("segundos") && in["segundos"].is_number() && in["segundos"] >= 0);
            return;
        }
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
        if (camera.simulatedWeather) {
            if (in.contains("clima")) {
                camera.weather.load(in["clima"]);
                if (camera.forcedWeather) camera.weather.setOverride(WeatherOverride::Explicit,camera.forcedWeather);
                migrateWeather = false;
                camera.applyWeather();
            } else migrateWeather = true;
        }
        if (game) {
            if (journey && in.contains("inicio")) first = in["inicio"], seconds = in["segundos"], clockPeriod = camera.period;
            return;
        }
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
    // Na partida do período da hora autorada, o relógio começa nela.
    static double begins(const Room& room, int period) {
        return room.hour && periodAt(*room.hour) == period ? double(*room.hour)*3600 : opening[period];
    }
    Case*& game;
    Camera& camera;
    const std::optional<Exploration>& player;
    std::string text; // Aviso, por `left` segundos.
    Tips tips;
    float left = 0;
    double stepped = 0, skipped = 0; // Do último quadro, e o que uma regra pulou depois dele.
    double first = 0, seconds = 0; // Relógio sem ocorrência: a hora em que a partida começou e o que correu nela.
    int clockPeriod = 0;           // O período que acertou o relógio.
    double anchor = 0;             // Hora do mundo em que a ocorrência começaria, se nunca tivesse parado.
    Journey* journey = nullptr;    // A campanha desta partida; nula sem ela.
    const bool* provisional = nullptr;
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
        // Se uma reserva falhar, close ainda verá os dois vetores com a mesma contagem de domínios próprios.
        opened.reserve(opened.size()+makers.size());
        systems.domains.reserve(systems.domains.size()+makers.size());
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
    bool says(std::string_view npc, std::string_view speech) const {
        return std::ranges::any_of(opened,[&](const auto& one) { return one->says(npc,speech); });
    }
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
               bool show, const Exploration* player, std::string_view notice, std::string_view tip, Editor* editor, Case* game,
               glm::vec2 reticle, bool aiming, Gamepad& gamepad,
               TitleMenu& menu, Settings& active, Settings& persisted, bool usePrefs, bool& panelDirty,
               const TitleMenu::MenuCaps& menuCaps, Domains& domains, const View& seen,
               const std::function<void()>& campaign
#ifdef VIGILIA_DEVELOPMENT
               , const Exploration* animationPlayer, const Actors* animationActors
#endif
               ) {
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
            if (npc.speechRemaining > 0.f && npc.speech && !domains.says(npc.id,*npc.speech)) { speaking = &npc; break; }
    if (!show && !action && !editor && !game && !failed && !speaking && !gamepad.visible() && notice.empty() && tip.empty() &&
        domains.cover() == Cover::None && !campaign) return false;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    gamepad.point();
    ImGui::NewFrame();
    theme::captionScale = float(active.subtitleScale) / 100.f;
    if (editor) {
        editor->draw(camera.view);
        if (editor->statistics && editor->mode != Editor::Editing)
            panel(renderer,limit,camera,stats,editor);
    }
    else if (show) panel(renderer,limit,camera,stats,nullptr,usePrefs ? &active : nullptr,usePrefs ? &persisted : nullptr,usePrefs ? &panelDirty : nullptr);
    domains.draw(seen);
#ifdef VIGILIA_DEVELOPMENT
    if (animationPlayer && ((editor && editor->mode != Editor::Editing && editor->statistics) || (!editor && show))) {
        const float top = editor ? editor->workspace.bar.at.y + editor->workspace.bar.size.y + ui::px(24) : 18.f;
        const float bottom = editor ? editor->workspace.status.at.y - ui::px(24) : ImGui::GetIO().DisplaySize.y - 18.f;
        drawAnimationInspection(*animationPlayer, animationActors, renderer.room().npcs, editor != nullptr, top, bottom);
    }
#endif
    if (campaign) campaign();
    // As janelas de ação e de fala empilham sobre as legendas do caso.
    // No visor, ficam acima das instruções da câmera.
    float bottom = ImGui::GetIO().DisplaySize.y*(domains.cover() == Cover::Finder ? .8f : .92f);
    if (game) bottom = std::min(bottom,game->draw(reticle, active)-4.f);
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
    const auto size = ImGui::GetIO().DisplaySize;
    const float k = theme::gameScale(size), center = size.x*.5f;
    const float width = std::min(610.f*k,size.x*.78f);
    auto& playHud = *ImGui::GetForegroundDrawList();
    if (action && (active.showPrompts || player->inspecting()) && (!editor || editor->mode == Editor::Playing)) {
        ImVec2 handle;
        bool atHandle = false;
        if (!aiming && !player->inspecting() && !player->aimedDetail() && player->dragging() < 0 &&
            !player->locked(player->aimedBody()) && !editor) {
            if (const auto grip = player->knob(player->aimedBody(),seen.eye)) {
                const float fov = glm::degrees(2.f*std::atan(std::tan(glm::radians(renderer.baseFov())*.5f)/seen.zoom));
                Overlay project(seen.eye,seen.forward,fov,{{},size});
                atHandle = project.project(grip->point,handle) && project.over(handle);
            }
        }
        if (!atHandle && !player->inspecting() && !aiming) {
            // O losango é a mira de interação; a mira da arma continua sendo desenhada pelo caso.
            const ImVec2 at{size.x*reticle.x,size.y*reticle.y};
            const float r = 5.f*k;
            playHud.AddQuad({at.x,at.y-r},{at.x+r,at.y},{at.x,at.y+r},{at.x-r,at.y},theme::graphite,3.f*k);
            playHud.AddQuad({at.x,at.y-r},{at.x+r,at.y},{at.x,at.y+r},{at.x-r,at.y},theme::amberInk,k);
        }
        if (atHandle) theme::atTarget(playHud,handle,size,padHint(action),k);
        else if (const auto note = player->observation(); note && *note) {
            ImGui::GetBackgroundDrawList()->AddRectFilled({0,0},size,IM_COL32(8,16,23,105));
            theme::fieldLine(playHud,center,size.y*.62f,width,note,k,false,theme::ivoryInk,theme::captionScale);
            bottom = theme::fieldLine(playHud,center,std::min(bottom,size.y*.77f),width,padHint(action),k,true);
        } else {
            bottom = theme::fieldLine(playHud,center,bottom,width,padHint(action),k,true);
        }
    }
    if (!tip.empty() && !covered && !game && !(player && player->focused()))
        bottom = theme::fieldLine(playHud,center,bottom,width,padHint(std::string(tip).c_str()),k,true);
    if (active.showNotices && !notice.empty())
        bottom = theme::fieldLine(playHud,center,bottom,width,notice,k,false,theme::amberInk,theme::captionScale);
    if (speaking && (!game || !game->paused()))
        theme::fieldLine(playHud,center,std::min(bottom,size.y*.82f),width,*speaking->speech,k,false,theme::ivoryInk,theme::captionScale);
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
    const auto* wild = game.habitat();
    if (!wild) return;
    for (const auto& [creature,event] : wild->events()) {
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
    int skip{}; // Dois segundos simulados de aquecimento.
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
std::array<skin::Type,3> editorFonts() { return {skin::type(1),skin::type(1.25f),skin::type(1.5f)}; }

TitleMenu::Fonts menuFonts() {
    return {{textFont(19.f),textFont(28.5f),textFont(38.f)},textFont(64.f)};
}

namespace fs = std::filesystem;

// Recursos emprestados de run: sobrevivem à partida e a todos os seus callbacks.
struct Runtime {
    SDL_Window* window;
    const Options& opts;
    const std::optional<GameSpec>& gameSpec;
    bool& reopenProjects;
    const fs::path& prefDir;
    bool usePrefs;
    Settings& persisted;
    Settings& active;
    std::optional<Actors>& actors;
    Editor* editor;
    TitleMenu& menu;
    std::optional<OccurrenceSpec>& occurrenceSpec;
    const std::shared_ptr<const CampaignSpec>& campaign; // Nula: este lugar não tem campanha.
    Renderer& renderer;
    fs::path& loadedPackage;
    ipc::Socket& progressive;
    std::optional<Profile>& profile;
#ifdef VIGILIA_DEVELOPMENT
    std::optional<Live>& live;
#endif
    Replay& replay;

    void syncChanged(const Settings& before, const Settings& after) {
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
        if (before.vehicleSway != after.vehicleSway) persisted.vehicleSway = after.vehicleSway;
        if (before.vehicleAxes != after.vehicleAxes) persisted.vehicleAxes = after.vehicleAxes;
        if (before.invertY != after.invertY) persisted.invertY = after.invertY;
        if (before.vibration != after.vibration) persisted.vibration = after.vibration;
        if (before.subtitleScale != after.subtitleScale) persisted.subtitleScale = after.subtitleScale;
        persisted.showPrompts = after.showPrompts;
        persisted.showNotices = after.showNotices;
        persisted.showTutorial = after.showTutorial;
    }

    View opened() {
        View view = renderer.initial;
        if (const auto& chosen = renderer.room().start) {
            view.eye = chosen->eye;
            view.forward = chosen->forward;
        }
        return view;
    }

    View start() { return replay.active() ? replay.startingView() : opened(); }

};

// Só dura uma iteração. Não guarda referências à cena, que pode mudar no menu ou no editor.
struct Frame {
    uint64_t frameStart;
    size_t previousImpacts;
    ReplayInput controls{};
    bool paused{}, single{}, driven{}, pauseAllowed{}, muted{}, running{}, overlay{}, presented{};
    bool driveSuppressed{};
    double dt{};
};

enum class InputResult { Ready, Skip, Stop };

// A partida não muda de endereço: Place, os domínios e o controle guardam referências internas.
// A ordem inversa fecha controle e incidente antes dos domínios e dos alvos.
struct PlayWorld {
    // Nasce antes de todos os empréstimos à sala e sai por último.
    std::unique_ptr<Renderer> stage;
    // O recorte e a oferta têm estruturas próprias. Os domínios conservam a referência
    // mesmo depois de descartar a mensagem de oferta; o save usa a identidade canônica.
    fs::path privatePackage;
    Camera camera;
    std::optional<Fallen> fallen;
    std::optional<Exploration> player;
    std::optional<Acoustics> acoustics;
    std::optional<Audio> audio;
    std::optional<Population> population; // Gente e carros da rua; só há com cidade e elenco.
    std::optional<Driving> car;  // O veículo dirigível; os domínios e o caso o usam e saem antes dele.
    std::vector<Body> street;    // Gente, carros e o veículo, para o corpo de quem anda.
    Case* game = nullptr;
    std::string caseId; // A ocorrência aberta; vazio no mundo livre.
    Place place{game, camera, player};
    SceneTargets targets;
    PlayerActions actions;
    DustEffects dust;
    Domains domains{place.systems};
    std::optional<Incident> incident;
    CreaturePoses creaturePoses;
    std::vector<Downed> falling;
    std::optional<Avatar> avatar;
    Lens lens;
    Stance stance; // A do último quadro simulado.
#ifdef VIGILIA_DEVELOPMENT
    std::unique_ptr<CaseControl> control;
#endif

    PlayWorld(const View& initial, const Options& opts, Actors* actors) : camera(initial,opts) {
        if (actors) fallen.emplace(*actors);
        place.systems.targets = &targets;
        place.systems.actions = &actions;
        place.systems.domains = {&place,&targets};
    }
};

class PlaySession : private Runtime {
    std::optional<Journey> journey_; // Antes da partida: a ocorrência aberta a usa até sair.
    std::string refused_;            // Por que o arquivo da campanha não foi aceito; vazio: foi.
    bool wheelPad_ = false;          // O controle está com os botões de quem dirige.
    std::unique_ptr<PlayWorld> match_ = std::make_unique<PlayWorld>(start(),ambient(opts,renderer.room()),actors ? &*actors : nullptr);
    std::unique_ptr<Room> authored;
    std::pair<std::optional<float>,std::optional<int>> seenSky{renderer.room().hour,renderer.room().precipitation};
    std::optional<Camera> workbench; // A do editor, guardada durante o teste.
    std::optional<Camera> opening;   // A do começo do teste, para onde R volta.
    std::string failure;             // Blueprint parado que o editor já conhece.
    const decltype(renderer.metrics)& m = renderer.metrics;
    bool show = opts.panel && !opts.benchmark && !replay.active();
    bool wasShow = show, panelDirty = false;
    Gamepad gamepad;
    bool mouseAim = false, lowerAim = false;
    std::unique_ptr<Pilot> pilot;
    Benchmark benchmark;
    RouteTimes route;
    Monitor monitor;
    FrameLimit limit;
    std::optional<FrameTrace> trace;
    uint64_t previous{};
    double dtMs = 0;
    bool away = false; // O editor está sem foco e sem trabalho em curso.
    bool npcVoice = false;
    bool castShown = false; // O elenco desta partida já passou por um quadro.
    bool editorShown = false;
    int stirred = 120; // Quadros que o editor sem foco ainda desenha; os primeiros trazem as texturas da cena.
    bool asked = opts.upscale != Upscale::Off;
    bool askedRays = opts.rays;
    bool unsaved = false, hadSession = false, loadingShown = false, quitRequested = false;
    double initialElapsed{}; // Relógio da partida no último começo ou carregamento.
    bool localMap = bool(progressive), progressiveStarted = false, progressiveFailed = false;
    std::string progressiveInput;
    struct ProgressiveOffer {
        uint64_t id;
        fs::path path;
        std::unique_ptr<Renderer> stage;
        bool asked = false;
        double gpuMs = 0;
    };
    std::optional<ProgressiveOffer> offer_;
    uint64_t lastSaveRev{};
    uint64_t lastLoadRev{};
    TitleMenu::MenuCaps menuCaps;
    bool contractsOpen_ = false;
    std::string selected_, marked_, contractNotice_; // Contrato aberto no painel, destino no mapa e a última recusa.
    std::vector<ContractEntry> entries_;
    std::optional<ContractChoice> chosen_; // Escolhido no painel; vale no começo do quadro seguinte.
    float attention_ = 0, quiet_ = 0;      // Segundos até olhar os contratos de novo, e sem nenhum pendente.
#ifdef VIGILIA_DEVELOPMENT
    std::optional<nlohmann::json> journeyAsked_; // Pedido do canal local, atendido fora da leitura dele.
    std::optional<std::string> journeyReply_;    // Vazio: feito; senão a recusa.
    // Gente da rua pelo canal live: relógio livre, tiro no chão e assentamento.
    bool streetAsked = false;
    std::optional<std::string> animationAsked;
    bool menuAsked = false;
#endif

    static Population::Scene streetScene(const PlayWorld& world, std::span<const PlacedActor> others) {
        Population::Scene scene;
        scene.hour = world.place.hour();
        scene.rain = world.camera.view.rain;
        scene.eye = world.camera.view.eye;
        scene.forward = world.camera.view.forward;
        if (world.car) scene.vehicle = world.car->streetVehicle();
        scene.view = &world.camera.view;
        if (world.acoustics) scene.acoustics = &*world.acoustics;
        if (!world.car || !world.car->riding()) scene.player = world.player->feet();
        scene.others = others;
        return scene;
    }

    // Quem esta partida pode pôr em cena entra antes do primeiro quadro; o resto do elenco fica no disco.
    void stageCast() {
        if (!actors) return;
        const auto& room = renderer.room();
        std::vector<std::string_view> models{"lanterna",match_->player->who().model,usualPlayable().id};
        for (const auto& npc : room.npcs) models.push_back(npc.modelId);
        for (const auto& who : room.players) models.push_back(who.model);
        for (const auto& item : room.items) models.push_back(item.model);
        if (occurrenceSpec) {
            for (const auto& member : occurrenceSpec->creatures) models.push_back(member.species->id);
            if (occurrenceSpec->castSpecies) models.push_back(occurrenceSpec->castSpecies->id);
            if (occurrenceSpec->hasCast())
                for (const auto& one : actors->characters().first(std::min(caseContent->members.size(),actors->characters().size())))
                    models.push_back(one.id);
        } else if (room.creatures) for (const auto& [id,species] : room.creatures->at("species").items())
            models.push_back(id);
        if (match_->place.systems.beasts) {
            const auto& habitat = *beastsHabitat(*match_->place.systems.beasts);
            for (size_t i = 0; i < habitat.size(); ++i) {
                const auto& id = habitat.creature(i).species().id;
                if (!std::ranges::contains(models,id)) models.push_back(id);
            }
        }
        actors->stage(models);
        castShown = false;
    }

    // Depois de animate. Um pacote que não serve impede a partida de começar; depois disso, ela segue sem o corpo.
    void checkCast() {
        const bool opening = !std::exchange(castShown,true);
        const auto why = actors->takeTrouble();
        if (why.empty()) return;
        if (opening && !editor) throw std::runtime_error(why);
        std::fprintf(stderr,"Elenco: %s\n",why.c_str());
    }

    void populate() {
        if (!renderer.room().city || !actors) return;
        match_->population.emplace(renderer.room(),actors->crowd());
        match_->population->settle(streetScene(*match_,match_->player->npcs()),60.f);
    }

    // Põe `next` como base do mundo: desloca o que guarda coordenadas locais e troca a origem da sala e da vista juntas.
    static constexpr double rebaseDistance = 256.0;
    void rebase(const OriginFrame& next) {
        rebase(*match_,renderer.world(),next);
    }

    void rebase(PlayWorld& world, Room& room, const OriginFrame& next) {
        View& view = world.camera.view;
        if (room.frame.revision() == next.revision() && room.frame.global() == next.global()) return;
        const glm::vec3 d(room.frame.global() - next.global());
        room.translate(d);
        view.shiftPoints(d, room.doors);
        if (world.player) world.player->translate(d);
        world.targets.translate(d);
        world.place.systems.signals.translate(d);
        if (world.acoustics) world.acoustics->translate(d);
        if (world.audio) world.audio->translate(d);
        world.dust.translate(d, next.revision());
        if (world.game) world.game->translate(d);
        if (world.population) world.population->translate(d);
        if (world.avatar) world.avatar->translate(d);
        if (world.car) world.car->translate(d);
        if (world.place.systems.published && actors) actors->translate(d);
#ifdef VIGILIA_DEVELOPMENT
        if (world.control) world.control->translate(d);
#endif
        if (world.stance.work) world.stance.work->point += d;
        room.frame = next;
        view.origin = next;
        for (Domain* domain : world.place.systems.domains)
            if (domain != &world.place && domain != &world.targets) domain->translate(d);
        if (world.incident) world.incident->ruins().rebase(next);
        if (world.fallen) world.fallen->rebase(next);
    }

    void leave() {
        if (match_->player && renderer.world().frame.global() != glm::dvec3(0)) rebase(OriginFrame{});
        match_->domains.close();
        match_->targets.close();
        match_->car.reset();
    }

    static void bindTargets(const SceneStage& stage) {
        const Machine* machine = stage.player.blueprintMachine();
        stage.renderer.world().controlled = machine ? machine->controlled() : LightMask{};
        stage.systems.signals.clear();
        stage.player.join(&stage.systems);
        stage.systems.teleport = [targets = &stage.targets](NodeCall& call, const Target& to, std::string_view node) {
            targets->requestTeleport(call, to, node);
        };
        stage.targets.open(stage.player,stage.renderer.world(),stage.view,
            [target = &stage.renderer](std::string_view id, glm::vec3 at, float yaw, float scale) {
                target->placeModel(id,at,yaw,scale);
            });
        stage.targets.glide([target = &stage.renderer](std::string_view id, glm::vec3 at, float yaw, float scale) {
            target->slideModel(id,at,yaw,scale);
        });
    }

    static void bindDomains(const SceneStage& stage, Domains& owned, bool occurrence) {
        if (!occurrence && stage.actors && stage.renderer.room().creatures) {
            for (const auto& [id, species] : stage.renderer.room().creatures->at("species").items()) {
                const auto path = packagesDir() / "especies" / (id+".vig");
                if (std::filesystem::is_regular_file(path)) stage.actors->includeSpecies(path);
            }
        }
        owned.open(stage,occurrence ? occurrenceOpeners : domainOpeners);
        if (Beasts* beasts = stage.systems.beasts) {
            stage.targets.add([beasts](std::vector<Being>& out) { beastsBeings(*beasts,out); });
            if (stage.actors) shapeCreatures(*beastsHabitat(*beasts),*stage.actors);
        }
        if (!occurrence) {
            if (const People* people = stage.systems.people)
                stage.targets.add([people](std::vector<Being>& out) { people->beings(out); });
        }
    }

    // O veículo nasce com o jogador e antes dos domínios; os pontos da planta junto dele passam a segui-lo.
    static void buildCar(PlayWorld& world, const Room& room) {
        world.car.reset();
        world.targets.carry({});
        world.street.clear();
        if (!room.drive) return;
        world.car.emplace(*room.drive,room,*world.player,world.camera.view,world.place.systems);
        world.targets.carry([car = &*world.car](glm::vec3 at) { return car->carried(at); });
    }

    static void bindFreeDepot(PlayWorld& world) {
        if (!world.car) return;
        world.targets.add([car = &*world.car](std::vector<Being>& out) {
            if (car->riding() || car->transitioning()) return;
            const glm::vec3 position = car->cargoPosition();
            out.push_back({.id = "deposito",.name = "Depósito",.kind = Target::Kind::Placed,.index = 0x40000000u,
                           .feet = position,.group = Items::depot,.grip = position});
        });
    }

    std::span<const WorldRegion> regions() const {
        return campaign ? std::span<const WorldRegion>(campaign->regions) : std::span<const WorldRegion>{};
    }

    const fs::path& stagePackage(const PlayWorld& world) const {
        return world.privatePackage.empty() ? loadedPackage : world.privatePackage;
    }

    SceneStage stageForPlay() {
        return {match_->place.systems,*match_->player,renderer,*match_->acoustics,*match_->audio,match_->camera.view,match_->dust,stagePackage(*match_),
                match_->targets,actors ? &*actors : nullptr,occurrenceSpec ? &occurrenceSpec->creatures : nullptr,
                match_->car ? &*match_->car : nullptr,regions(),
                occurrenceSpec ? std::string_view(occurrenceSpec->id) : std::string_view{}};
    }

    void enter() {
        if (actors && occurrenceSpec) includeSpecies(*actors,*occurrenceSpec);
        leave();
        if (!editor && !authored) authored = std::make_unique<Room>(renderer.room());
        match_->actions.clear();
        match_->actions.adopt(occurrenceSpec ? nullptr : renderer.room().blueprints.get());
        match_->place.systems.session = &match_->place;
        match_->camera.simulatedWeather = !editor && !opts.capture && !opts.benchmark && opts.routeMode.empty();
        match_->place.begin(occurrenceSpec ? double(occurrenceSpec->clock) : Place::begins(renderer.room(),match_->camera.period));
        const auto& profiles = renderer.room().profiles;
        if (actors) actors->setMotion(profiles ? *profiles : nlohmann::json{});
        if (match_->fallen) match_->fallen->clear();
        match_->player.emplace(renderer.room(),match_->camera.view,Case::playerIn(renderer.room(),occurrenceSpec ? std::string_view(occurrenceSpec->player) : std::string_view{}),
                       occurrenceSpec ? occurrenceSpec->rules : std::vector<std::string>{},!occurrenceSpec);
        match_->player->bindAnimations(packagesDir());
        if (editor && editor->playHere) match_->player->stand(match_->camera.view);
        else if (!occurrenceSpec) match_->player->clearStart(match_->camera.view);
        buildCar(*match_,renderer.room());
        const auto stage = stageForPlay();
        bindTargets(stage);
        if (!occurrenceSpec) bindFreeDepot(*match_);
        stageCast();
        populate();
        bindDomains(stage,match_->domains,occurrenceSpec.has_value());
        if (occurrenceSpec) return;
        gamepad.setMap(match_->actions.pad(freePad));
    }

    void listen() {
        match_->acoustics.emplace(renderer.room());
        for (size_t i = 0; i < renderer.ambients().size(); ++i) match_->acoustics->setReverb(int(i),renderer.ambients()[i].reverb);
        match_->acoustics->setReverb(Acoustics::outside,renderer.outdoorEcho());
        if (!match_->audio) match_->audio.emplace();
        match_->audio->setRoom(renderer.room(),*match_->acoustics);
    }

    void begin() {
        if (match_->player) rebase(OriginFrame{});
        match_->camera = *opening;
        enter();
    }

    void openIncident(const fs::path& packagePath, const OccurrenceSpec& spec) {
        match_->incident.emplace(packagePath, renderer, *match_->acoustics, *match_->audio, spec);
    }

    static void bindIncident(const SceneStage& stage, Incident& current, Fallen* bodies, Driving* car) {
        auto* owner = &current.game;
        if (bodies) owner->attachFallen(*bodies);
        stage.player.reserve([owner](std::string_view id) { return owner->claims(id); },
                             [owner](std::string_view id) { return owner->puppet(id); });
        stage.targets.add([owner](std::vector<Being>& out) { owner->beings(out); },
                          [owner](glm::vec3 from, glm::vec3 way, float reach) { return owner->touch(from,way,reach); });
        stage.targets.add([people = stage.systems.people](std::vector<Being>& out) { people->beings(out); });
        stage.systems.house->share(current);
        owner->drives(car);
        owner->arrive(stage.player);
    }

    void enterCase() {
        match_->game = &match_->incident->game;
        match_->caseId = occurrenceSpec->id;
        match_->place.anchor = occurrenceSpec->clock;
        bindIncident(stageForPlay(),*match_->incident,match_->fallen ? &*match_->fallen : nullptr,
                     match_->car ? &*match_->car : nullptr);
        if (match_->car && occurrenceSpec->parking)
            if (const auto why = match_->car->park(glm::dvec3(occurrenceSpec->parking->position),
                                                  glm::radians(occurrenceSpec->parking->degrees)); !why.empty())
                match_->place.notice(why,6.f);
        match_->player->circuits(match_->camera.view,0); // Apenas no começo; uma restauração já traz as regras em andamento.
        match_->place.syncWeather(true);
    }

    auto padMap() {
        return match_->car && match_->car->seat() == VehicleSeat::Driver ? drivePad
             : match_->game ? casePad : match_->player ? match_->actions.pad(freePad) : freePad;
    }

    float blur() {
        const auto& room = renderer.room();
        const auto ambients = renderer.ambients();
        const auto* zone = room.zone(match_->camera.view.eye);
        const size_t i = zone ? size_t(zone-room.zones.data()) : ambients.size();
        return i < ambients.size() ? ambients[i].blur : 1.f;
    }

    void applySettings() {
        if (!usePrefs) return;
        if (!opts.headless) SDL_SetWindowFullscreen(window, active.fullscreen);
        if (renderer.unlockedMode()) renderer.setVSync(active.vsync);
        limit.setFps(active.fpsLimit);
        match_->camera.view.upscale = renderer.upscaleUnavailable().empty() ? active.dlss : Upscale::Off;
        match_->camera.view.rays = active.rays && renderer.raysUnavailable().empty();
        match_->camera.view.exposure = active.brightness;
        if (match_->audio) match_->audio->setVolumes({active.masterVolume / 100.f, active.voiceVolume / 100.f,
                                      active.effectsVolume / 100.f, active.ambientVolume / 100.f});
        match_->camera.mouseSensitivity = active.mouseSensitivity;
        match_->camera.invertY = active.invertY;
        gamepad.setConfig({active.padSensitivity, active.invertY, active.vibration});
    }

    void renew() {
        match_->avatar.reset();
        if (match_->audio) match_->audio->reset();
        match_->lens = {};
        match_->dust.reset();
    }

    bool savesFree() { return match_->player && !match_->game && !editor && !replay.active(); }

    fs::path sessionFile() { return sessionPath(loadedPackage,gameSpec.has_value()); }

    SessionScene sessionScene() {
        return SessionScene{*match_->player,match_->camera.view,match_->fallen ? &*match_->fallen : nullptr,
                            match_->car ? &*match_->car : nullptr};
    }

    std::string saveFree() {
        if (journey_) return saveJourney();
        auto problem = saveSession(sessionFile(),sessionScene());
        if (problem.empty()) unsaved = false;
        return problem;
    }

    void publish(std::unique_ptr<PlayWorld> next, const PadMap& bindings) noexcept {
        match_->place.systems.published = false;
        next->place.systems.published = true;
#ifdef VIGILIA_DEVELOPMENT
        next->control = std::move(match_->control);
#endif
        if (actors && match_->camera.view.origin.global() != next->camera.view.origin.global())
            actors->translate(glm::vec3(match_->camera.view.origin.global() - next->camera.view.origin.global()));
        match_.swap(next);
        match_->stage->publishWorld();
        if (auto* items = match_->place.systems.items) items->publishProps();
        if (match_->fallen) match_->fallen->publish();
        gamepad.setMap(bindings);
        wheelPad_ = false;
        menu.setAudio(&*match_->audio);
#ifdef VIGILIA_DEVELOPMENT
        if (match_->control) match_->control->rebind(match_->game,*match_->player,renderer.room(),match_->camera.view);
#endif
        match_->audio->publishFrom(*next->audio);
#ifdef VIGILIA_DEVELOPMENT
        if (live) live->incident = match_->caseId;
#endif
    }

    std::optional<Habitat::Member> transportMember(std::string_view origin, std::string_view id) {
        std::optional<Habitat::Member> member;
        if (origin.empty()) {
            if (!authored || !authored->creatures) return std::nullopt;
            const auto& bundle = *authored->creatures;
            const auto& authoredMembers = bundle.at("creatures");
            auto found = authoredMembers.find(id);
            if (found == authoredMembers.end()) return std::nullopt;
            auto descriptor = *found;
            if (!descriptor.contains("id")) descriptor["id"] = id;
            const auto& species = bundle.at("species");
            const auto record = species.find(descriptor.at("especie").get_ref<const std::string&>());
            if (record == species.end()) return std::nullopt;
            member.emplace(Habitat::Member{std::make_shared<Species>(Species::parse(*record)),Individual::parse(descriptor)});
        } else {
            const OccurrenceSpec* from = campaign ? campaign->find(origin) : nullptr;
            if (!from) return std::nullopt;
            const auto found = std::ranges::find_if(from->creatures,[&](const Habitat::Member& one) { return one.who.id == id; });
            if (found == from->creatures.end()) return std::nullopt;
            member = *found;
        }
        if (member->species->published.empty() || !actors) return std::nullopt;
        const auto& model = member->species->id;
        const auto path = packagesDir() / "especies" / (model+".vig");
        if (!fs::is_regular_file(path)) return std::nullopt;
        actors->includeSpecies(path);
        if (actors->partBounds(model).empty()) return std::nullopt;
        return member;
    }

    void shapeCargoCandidates(PlayWorld& world) {
        if (actors && world.place.systems.beasts)
            shapeCreatures(*beastsHabitat(*world.place.systems.beasts),*actors);
    }

    // Uma partida nova sobre a casa autorada, no mesmo pacote e na mesma GPU, ainda não publicada e com a base na origem
    // do mundo. `spec`: a ocorrência dela; nula, o mundo livre. Deve durar mais que a partida.
    std::unique_ptr<PlayWorld> candidate(const OccurrenceSpec* spec, std::unique_ptr<Renderer> prepared = {},
                                         const fs::path* package = nullptr) {
        if (actors && spec && (!occurrenceSpec || spec->id != occurrenceSpec->id)) includeSpecies(*actors,*spec);
        auto next = std::make_unique<PlayWorld>(match_->camera.view,opts,actors ? &*actors : nullptr);
        next->place.systems.published = false;
        next->camera = match_->camera;
        next->stage = prepared ? std::move(prepared) : std::make_unique<Renderer>(renderer,*authored);
        auto& stage = *next->stage;
        next->camera.view.shiftPoints(glm::vec3(next->camera.view.origin.global()), stage.room().doors);
        next->camera.view.origin = {};
        next->place.saved = match_->place.saved;
        next->place.journey = match_->place.journey;
        next->place.provisional = &localMap;
        const Room& room = stage.room();
        auto& view = next->camera.view;
        auto& sound = next->acoustics.emplace(room);
        for (size_t i = 0; i < stage.ambients().size(); ++i)
            sound.setReverb(int(i),stage.ambients()[i].reverb);
        sound.setReverb(Acoustics::outside,stage.outdoorEcho());
        auto& audio = next->audio.emplace(Audio::Prepare{},*match_->audio);
        audio.setRoom(room,sound);
        next->actions.adopt(spec ? nullptr : room.blueprints.get());
        next->place.systems.session = &next->place;
        next->camera.simulatedWeather = match_->camera.simulatedWeather;
        next->camera.forcedWeather = match_->camera.forcedWeather;
        next->place.begin(spec ? double(spec->clock) : Place::begins(room,next->camera.period));
        auto& player = next->player.emplace(room,view,Case::playerIn(room,spec ? std::string_view(spec->player) : std::string_view{}),
                                           spec ? spec->rules : std::vector<std::string>{},spec == nullptr);
        player.bindAnimations(packagesDir());
        buildCar(*next,room);
        next->privatePackage = package ? *package : match_->privatePackage;
        const SceneStage scene{next->place.systems,player,stage,sound,audio,view,next->dust,stagePackage(*next),
                               next->targets,actors ? &*actors : nullptr,spec ? &spec->creatures : nullptr,
                               next->car ? &*next->car : nullptr,regions()};
        bindTargets(scene);
        if (!spec) bindFreeDepot(*next);
        bindDomains(scene,next->domains,spec != nullptr);
        if (auto* beasts = next->place.systems.beasts)
            beasts->transportCatalog([this](std::string_view origin, std::string_view id) {
                return transportMember(origin,id);
            });
        if (spec) {
            auto& incident = next->incident.emplace(scene.package,stage,sound,audio,*spec);
            next->game = &incident.game;
            next->caseId = spec->id;
            next->place.anchor = spec->clock;
            bindIncident(scene,incident,next->fallen ? &*next->fallen : nullptr,next->car ? &*next->car : nullptr);
            if (journey_) incident.game.campaign(*journey_);
        }
        return next;
    }

    // Depois de restaurar: põe a candidata na base do jogador, sem perder a precisão do arquivo, e a rua em volta dele.
    void seat(PlayWorld& next, RestorePose pose) {
        auto& player = *next.player;
        auto& view = next.camera.view;
        const Room& room = next.stage->room();
        // Um evento de partida.carregou pode ter movido o jogador ou virado a câmera.
        // Só recuperar a precisão do arquivo nos pontos que ele não substituiu.
        const auto feet = player.feet();
        const glm::vec2 xz{feet.x,feet.z};
        if (xz != glm::vec2(pose.feet.value)) pose.feet = view.origin.toGlobal(LocalXZ{xz});
        if (view.eye != glm::vec3(pose.eye.value)) pose.eye = view.origin.toGlobal(LocalPoint{view.eye});
        const GlobalPoint at{{pose.feet.value.x,feet.y,pose.feet.value.y}};
        if (!snapshot::worldPoint(at.value,room.heightGrid.get()) || !snapshot::worldPoint(pose.eye.value,room.heightGrid.get()))
            throw std::invalid_argument("Posição salva fora do mundo");
        const auto frame = view.origin.candidate(at,rebaseDistance);
        rebase(next,next.stage->world(),frame);
        Snapshot::place(player,view,pose);
        if (room.city && actors) {
            auto& population = next.population.emplace(room,actors->crowd());
            population.settle(streetScene(next,player.npcs()),60.f);
        }
    }

    std::string restoreWorld(const Ticket* ticket) {
        try {
            auto next = candidate(ticket ? &*occurrenceSpec : nullptr);
            auto& player = *next->player;
            auto& view = next->camera.view;
            auto& audio = *next->audio;
            RestorePose pose{};
            Fallen* bodies = next->fallen ? &*next->fallen : nullptr;
            if (ticket) {
                auto& incident = *next->incident;
                auto& game = incident.game;
                if (auto error = game.load(player,view,incident,*match_->game,&pose); !error.empty()) return error;
#ifdef VIGILIA_DEVELOPMENT
                if (const auto* fault = std::getenv("VIGILIA_TEST_RESTORE");
                    fault && std::string_view(fault) == "falls" && bodies) {
                    const Room& room = next->stage->room();
                    const auto sample = bodies->fallingSample(room, view, player.feet());
                    bodies->check(sample, room, view);
                    bodies->load(sample, room, view);
                    if (!bodies->hips("qa-1") || !bodies->hips("qa-2"))
                        throw std::runtime_error("Amostra de queda incompleta");
                    return "Falha injetada após a última queda. A partida atual foi mantida.";
                }
#endif
                game.finishLoad(player,view,audio,*ticket,{});
                incident.restored(player,view,audio);
            } else {
                if (auto error = loadSession(sessionFile(),SessionScene{player,view,bodies,next->car ? &*next->car : nullptr},&pose); !error.empty()) return error;
                player.returned(view);
                audio.reset();
            }
            next->place.syncWeather(true);
            shapeCargoCandidates(*next);
            seat(*next,pose);
            const auto bindings = ticket ? casePad : next->actions.pad(freePad);
            publish(std::move(next),bindings);
            return {};
        } catch (const std::exception& error) {
            return std::string("Não foi possível restaurar a partida: ")+error.what();
        }
    }

    static JourneyScene journeyScene(PlayWorld& world) {
        return {*world.player,world.camera.view,world.fallen ? &*world.fallen : nullptr,
                world.incident ? &*world.incident : nullptr,world.caseId,world.car ? &*world.car : nullptr};
    }

    // A partida publicada passou a ser outra: o que o laço guarda dela recomeça.
    void adopted(const OccurrenceSpec* spec) {
        if (spec) occurrenceSpec = *spec;
        else occurrenceSpec.reset();
        stageCast();
        applySettings();
        match_->stance = {};
        npcVoice = false;
        initialElapsed = match_->place.now();
        lastSaveRev = match_->game ? match_->game->saveRevision() : 0;
        lastLoadRev = match_->game ? match_->game->loadRevision : 0;
    }

    static bool capturePending(const PlayWorld& world) noexcept {
        return (world.game && world.game->capturePending()) ||
               (world.player && world.player->blueprintMachine() && world.place.systems.signals.pending());
    }

    void closeProgressive() {
        progressive.reset();
        progressiveInput.clear();
        offer_.reset();
    }

    bool sendProgressive(const nlohmann::json& message) {
        if (!progressive) return false;
        try {
            progressive.writeAll(message.dump() + "\n");
            return true;
        } catch (const std::exception&) {
            closeProgressive();
            return false;
        }
    }

    void progressiveNotice(const std::string& text) {
        match_->place.notice(text,10.f);
        menu.setNotice(text);
    }

    void progressiveResult(uint64_t id, const char* state, const std::string& cause = {}) {
        nlohmann::json result{{"op","resultado"},{"id",id},{"estado",state}};
        if (!cause.empty()) result["causa"] = cause;
        sendProgressive(result);
    }

    bool retryProgressive() {
        if (!localMap || !progressive || !progressiveFailed) return false;
        progressiveFailed = false;
        sendProgressive({{"op","jogando"}});
        return true;
    }

    bool progressiveReady() const {
        if (!match_->player || capturePending(*match_) || !match_->place.asked.empty() ||
            match_->stance.carrying || (match_->car && match_->car->transitioning())) return false;
        return match_->car && match_->car->riding() ? match_->car->transportSupported() : match_->player->onGround();
    }

    // Retorna vazio enquanto as páginas ainda estão chegando; uma causa indica recusa.
    std::optional<std::string> progressiveTerrain() {
        const auto& grid = offer_->stage->room().heightGrid;
        if (!grid) return std::string{};
        const auto& origin = match_->camera.view.origin;
        const auto check = [&](glm::vec3 local) -> std::optional<std::string> {
            const auto point = origin.toGlobal(LocalXZ{{local.x,local.z}}).value;
            grid->prefetch(point);
            const auto state = grid->availability(point);
            if (state == HeightGrid::Availability::Pending) return std::nullopt;
            if (state != HeightGrid::Availability::Ready || !grid->sample(point))
                return "O terreno da partida não está disponível no mapa completo.";
            return std::string{};
        };
        auto feet = check(match_->player->feet());
        if (!feet || !feet->empty()) return feet;
        if (match_->car) return check(match_->car->position());
        return std::string{};
    }

    void promoteProgressive() {
        if (!offer_) return;
        const uint64_t id = offer_->id;
        if (!progressiveReady()) {
            offer_->asked = false;
            progressiveResult(id,"adiado");
            return;
        }
        const auto terrain = progressiveTerrain();
        if (!terrain) {
            offer_->asked = false;
            progressiveResult(id,"adiado");
            return;
        }
        if (!terrain->empty()) {
            const auto cause = *terrain;
            offer_.reset();
            progressiveResult(id,"falha",cause);
            return;
        }
        const uint64_t start = SDL_GetTicksNS();
        const double gpuMs = offer_->gpuMs;
        try {
            Journey draft = *journey_;
            if (auto why = draft.capture(journeyScene(*match_)); !why.empty()) throw std::runtime_error(why);
            const double worldTime = match_->place.worldTime();
            const Driving* sourceCar = match_->car ? &*match_->car : nullptr;
            const auto sourceSeat = sourceCar ? sourceCar->seat() : VehicleSeat::None;
            const std::string sourceCargo = sourceCar ? sourceCar->cargo() : std::string{};
            auto nextAuthored = std::make_unique<Room>(offer_->stage->room());
            auto next = candidate(occurrenceSpec ? &*occurrenceSpec : nullptr,std::move(offer_->stage),&offer_->path);
            next->place.journey = &draft;
            if (next->game) next->game->campaign(draft);
            if (sourceCar && (!next->car || next->car->profile().id != sourceCar->profile().id))
                throw std::runtime_error("O veículo não está disponível no mapa completo.");
            RestorePose pose{};
            if (auto why = draft.restore(journeyScene(*next),&pose); !why.empty()) throw std::runtime_error(why);
            shapeCargoCandidates(*next);
            seat(*next,pose);
            if (sourceCar && (next->car->seat() != sourceSeat || next->car->cargo() != sourceCargo ||
                              !next->car->transportSupported()))
                throw std::runtime_error("O veículo ou sua carga não têm apoio no mapa completo.");
            if (sourceSeat == VehicleSeat::None) {
                const auto feet = next->player->feet();
                const auto ground = next->player->ground(feet);
                if (!ground || !next->player->canStand(feet) || std::abs(*ground-feet.y) > .07f)
                    throw std::runtime_error("O jogador não tem apoio no mapa completo.");
            }
            next->place.times = match_->place.times;
            next->place.until = match_->place.until;
            next->place.stepped = match_->place.stepped;
            next->place.skipped = match_->place.skipped;
            if (next->game) next->place.anchor = worldTime-next->game->seconds();
            else next->place.adjust(worldTime);
            const View restored = next->camera.view;
            next->camera = match_->camera;
            next->camera.view = restored;
            next->place.syncWeather(true);
            if (next->incident) next->incident->restored(*next->player,next->camera.view,*next->audio);
            const auto bindings = next->game ? casePad : next->actions.pad(freePad);
            next->stage->preparePublication();
            next->place.journey = &*journey_;
            if (next->game) next->game->campaign(*journey_);
            static_assert(std::is_nothrow_move_assignable_v<Journey>);
            *journey_ = std::move(draft);
            authored.swap(nextAuthored);
            publish(std::move(next),bindings);
        } catch (const std::exception& error) {
            const std::string cause = error.what();
            offer_.reset();
            progressiveResult(id,"falha",cause);
            progressiveNotice(cause + " F10 para tentar novamente.");
            return;
        }
        localMap = false;
        offer_.reset();
        progressiveResult(id,"feito");
        std::fprintf(stderr,"[carga] promovido GPU %.2f ms, confirmação %.2f ms\n",
                     gpuMs,double(SDL_GetTicksNS()-start)*1e-6);
        progressiveNotice("Mapa concluído. Agora você pode salvar.");
    }

    void progressiveMessage(const nlohmann::json& message) {
        const std::string op = message.at("op").get<std::string>();
        if (op == "falha") {
            progressiveFailed = true;
            progressiveNotice(message.value("causa",std::string("Falha ao preparar o mapa.")) + " F10 para tentar novamente.");
        } else if (op == "oferta") {
            if (offer_) return;
            const auto id = message.at("id").get<uint64_t>();
            const fs::path path = message.at("pacote").get<std::string>();
            try {
                const uint64_t start = SDL_GetTicksNS();
                auto stage = std::make_unique<Renderer>(renderer,path.string().c_str());
                const double gpuMs = double(SDL_GetTicksNS()-start)*1e-6;
                offer_.emplace(ProgressiveOffer{id,path,std::move(stage),false,gpuMs});
            } catch (const std::exception& error) {
                progressiveResult(id,"falha",error.what());
            }
        } else if (op == "descartar" || op == "promover") {
            const auto id = message.at("id").get<uint64_t>();
            if (!offer_ || offer_->id != id) return;
            if (op == "descartar") {
                offer_.reset();
                progressiveResult(id,"descartado");
            } else promoteProgressive();
        }
    }

    void progressiveTick() {
        if (!localMap || !progressive) return;
        const bool supported = match_->player &&
            (match_->car && match_->car->riding() ? match_->car->transportSupported() : match_->player->onGround());
        if (!progressiveStarted && supported) {
            progressiveStarted = true;
            std::fprintf(stderr,"[carga] jogável %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
            if (!sendProgressive({{"op","jogando"}})) return;
        }
        char buffer[4096];
        while (progressive) {
            const auto received = progressive.receive(buffer,sizeof(buffer));
            if (received.state == ipc::State::Interrupted) continue;
            if (received.state == ipc::State::WouldBlock) break;
            if (received.state != ipc::State::Data) { closeProgressive(); return; }
            progressiveInput.append(buffer,received.bytes);
            for (;;) {
                const auto end = progressiveInput.find('\n');
                if (end == std::string::npos) break;
                if (end > 65536) { closeProgressive(); return; }
                const std::string line = progressiveInput.substr(0,end);
                progressiveInput.erase(0,end+1);
                try {
                    progressiveMessage(nlohmann::json::parse(line));
                } catch (const std::exception&) {
                    closeProgressive();
                    return;
                }
                if (!progressive || !localMap) return;
            }
            if (progressiveInput.size() > 65536) { closeProgressive(); return; }
        }
        if (!offer_ || offer_->asked || !progressiveReady()) return;
        const auto terrain = progressiveTerrain();
        if (!terrain) return;
        const uint64_t id = offer_->id;
        if (!terrain->empty()) {
            const auto cause = *terrain;
            offer_.reset();
            progressiveResult(id,"falha",cause);
            return;
        }
        offer_->asked = true;
        sendProgressive({{"op","pronto"},{"id",id}});
    }

    // Por que o jogador não pode sair de onde está; vazio se pode.
    std::string immobile(bool switching = false) const {
        if (!match_->player) return "Não há partida aberta.";
        if (match_->stance.carrying) return "Você está carregando alguém. Acomode a pessoa antes.";
        if (!switching && match_->car && !match_->car->cargo().empty()) return "Descarregue a criatura do veículo antes.";
        if (const People* bodies = match_->place.systems.people; bodies && bodies->pinned())
            return "Você está preso e não consegue sair daqui.";
        return {};
    }

    // Troca a partida no mesmo mundo: guarda a de agora, monta a da ocorrência `spec` (nula: o mundo livre), aplica o que o
    // mundo guardou, com o jogador onde está, e só então muda o contrato e publica. Falha: nada muda.
    std::string switchWorld(const OccurrenceSpec* spec, std::string_view contract, ContractState to) {
        if (auto why = immobile(true); !why.empty()) return why;
        const Driving* sourceCar = match_->car ? &*match_->car : nullptr;
        const bool carrying = sourceCar && !sourceCar->cargo().empty();
        if (carrying && (capturePending(*match_) || sourceCar->transitioning()))
            return "Aguarde a ação em curso terminar e tente de novo.";
        if (carrying && !sourceCar->transportSupported())
            return "Aguarde o terreno do veículo ficar disponível e tente de novo.";
        const auto& seen = match_->camera.view;
        const double now = match_->place.worldTime();
        const auto feet = seen.origin.toGlobal(LocalPoint{match_->player->feet()});
        const glm::vec3 forward = seen.forward;
        const bool torch = seen.flashlight;
        const ContractState before = spec ? journey_->state(spec->id) : ContractState::Unknown;
        try {
            std::optional<Journey> draft;
            if (carrying) {
                draft.emplace(*journey_);
                if (auto why = draft->capture(journeyScene(*match_)); !why.empty()) return why;
            } else if (auto why = captureJourney(); !why.empty()) return why;
            Journey& transfer = draft ? *draft : *journey_;
            auto next = candidate(spec);
            next->place.journey = &transfer;
            if (next->game) next->game->campaign(transfer);
            if (carrying && (!next->car || next->car->profile().id != sourceCar->profile().id))
                return "O veículo da carga não está disponível no destino.";
            auto& player = *next->player;
            auto& view = next->camera.view;
            if (!carrying && next->game && before == ContractState::Accepted) player.circuits(view,0);
            RestorePose pose{};
            if (auto why = transfer.transfer(journeyScene(*next),&pose,feet); !why.empty()) return why;
            if (carrying && next->car->cargo().empty())
                return "A carga não corresponde ao veículo no destino.";
            if (carrying && !next->car->transportSupported())
                return "Aguarde o terreno do veículo ficar disponível e tente de novo.";
            double time = now;
            if (Case* game = next->game) {
                const double hour = std::fmod(now,86400);
                if (before == ContractState::Suspended) {
                    // O caso parado alcança a hora do mundo.
                    const double passed = std::fmod(hour-std::fmod(game->startSecond()+game->seconds(),86400)+2*86400,86400);
                    if (passed < 86400-60) game->skip(passed);
                } else time = now+std::fmod(spec->clock-hour+86400,86400); // Espera até a hora combinada.
                next->camera.period = periodAt(float(std::fmod(time,86400)/3600));
            }
            next->place.adjust(time);
            if (next->game) next->place.anchor = time-next->game->seconds();
            if (next->camera.simulatedWeather)
                next->camera.weather.setOverride(WeatherOverride::Rule,std::nullopt);
            next->place.syncWeather(true);
            view.forward = forward;
            view.flashlight = torch;
            if (next->incident) next->incident->restored(player,view,*next->audio);
            if (!carrying) player.returned(view);
            shapeCargoCandidates(*next);
            seat(*next,pose);
            const auto bindings = next->game ? casePad : next->actions.pad(freePad);
            if (auto why = transfer.move(contract,to); !why.empty()) return why;
            if (draft) {
                static_assert(std::is_nothrow_move_assignable_v<Journey>);
                *journey_ = std::move(*draft);
                next->place.journey = &*journey_;
                if (next->game) next->game->campaign(*journey_);
            }
            publish(std::move(next),bindings);
        } catch (const std::exception& error) {
            return std::string("Não foi possível trocar a partida: ")+error.what();
        }
        if (carrying) match_->player->returned(match_->camera.view);
        adopted(spec);
        unsaved = true;
        return {};
    }

    // O mundo de agora na campanha em memória.
    std::string captureJourney() {
        // O que o caso só aplica ao gravar, como uma queda pendente.
        if (match_->game) match_->game->settle(*match_->player,*match_->audio,*match_->incident);
        return journey_->capture(journeyScene(*match_));
    }

    std::string saveJourney() {
        if (localMap) return "Aguarde a conclusão do mapa para salvar.";
        if (journey_->file().empty()) return refused_.empty() ? "Não há onde salvar neste sistema." : refused_;
        if (auto why = captureJourney(); !why.empty()) return why;
        auto problem = journey_->save();
        if (problem.empty()) unsaved = false;
        return problem;
    }

    // O arquivo vale inteiro ou nada: a campanha em memória só muda quando a partida dele está pronta.
    std::string loadJourney(const Ticket& ticket) {
        if (localMap) return "Aguarde a conclusão do mapa para carregar.";
        if (!refused_.empty()) return refused_;
        Journey read = *journey_;
        if (auto why = read.reload(); !why.empty()) return why;
        const auto running = read.running();
        const OccurrenceSpec* spec = running.empty() ? nullptr : campaign->find(running);
        if (!running.empty() && !spec) return "A ocorrência salva não está nesta campanha. A partida atual foi mantida.";
        try {
            auto next = candidate(spec);
            auto& player = *next->player;
            auto& view = next->camera.view;
            auto& audio = *next->audio;
            RestorePose pose{};
            if (auto why = read.restore(journeyScene(*next),&pose); !why.empty()) return why;
            if (Case* game = next->game) {
                next->place.anchor = next->place.first+next->place.seconds-game->seconds();
                game->finishLoad(player,view,audio,ticket,{});
                next->incident->restored(player,view,audio);
            } else {
                player.returned(view);
                audio.reset();
            }
            next->place.syncWeather(true);
            shapeCargoCandidates(*next);
            seat(*next,pose);
            const auto bindings = next->game ? casePad : next->actions.pad(freePad);
            *journey_ = std::move(read);
            publish(std::move(next),bindings);
            adopted(spec);
            selected_ = spec ? spec->id : std::string{};
            marked_.clear();
            unsaved = false;
            return {};
        } catch (const std::exception& error) {
            return std::string("Não foi possível restaurar a partida: ")+error.what();
        }
    }

    // O arquivo da campanha. A execução direta de uma ocorrência é um ensaio, com arquivo próprio.
    fs::path journeyFile() {
        if (gameSpec) {
            const auto dir = dataDir();
            return dir.empty() ? dir : dir / publishedJourney;
        }
        auto path = sessionFile(); // livre-<resumo do pacote>.json
        if (!path.empty())
            path.replace_filename((opts.occurrence ? "ensaio" : "jornada")+path.filename().string().substr(5));
        return path;
    }

    // Um arquivo recusado fica como está: a campanha segue só em memória e diz por que não grava.
    void openJourney() {
        if (!campaign) return;
        refused_.clear();
        try {
            journey_.emplace(journeyFile(),campaign);
        } catch (const std::runtime_error& cause) {
            refused_ = cause.what();
            journey_.emplace(fs::path(),campaign);
            std::fprintf(stderr,"%s\n",refused_.c_str());
        }
        match_->place.journey = &*journey_;
        match_->place.provisional = &localMap;
        if (match_->game) match_->game->campaign(*journey_);
        if (!refused_.empty()) match_->place.notice(refused_,10.f);
    }

    static glm::dvec3 arrival(const OccurrenceSpec& spec) { return spec.cab ? spec.step : spec.eye; }

    // Leva o jogador a um ponto do mesmo mundo, com o chão dele já lido e um lugar livre para ficar. Falha: nada muda.
    std::string travelTo(glm::dvec3 to, glm::vec3 forward) {
        if (auto why = immobile(); !why.empty()) return why;
        if (match_->car && match_->car->riding()) return "Desça do veículo antes de viajar.";
        const Room& room = renderer.room();
        auto& view = match_->camera.view;
        if (!snapshot::worldPoint(to,room.heightGrid.get())) return "O destino fica fora do mundo.";
        if (const auto& grid = room.heightGrid) {
            const glm::dvec2 xz{to.x,to.z};
            grid->prefetch(xz);
            const auto deadline = SDL_GetTicks()+3000;
            while (grid->availability(xz) == HeightGrid::Availability::Pending && SDL_GetTicks() < deadline) SDL_Delay(1);
            if (grid->availability(xz) != HeightGrid::Availability::Ready) return "O terreno do destino não pôde ser lido.";
        }
        const glm::vec3 at = view.origin.toLocal(GlobalPoint{to}).value;
        constexpr int turns = 16;
        for (int ring = 0; ring <= 20; ++ring)
            for (int k = 0; k < (ring ? turns : 1); ++k) {
                const float turn = 2*std::numbers::pi_v<float>*float(k)/turns;
                const glm::vec3 point = at+.25f*float(ring)*glm::vec3(std::cos(turn),0,std::sin(turn));
                const auto floor = match_->player->ground(point);
                if (!floor || !match_->player->canStand({point.x,*floor,point.z})) continue;
                match_->player->put(view,{point.x,*floor,point.z});
                view.forward = glm::normalize(forward);
                const OriginFrame& base = view.origin;
                rebase(base.candidate(base.toGlobal(LocalPoint{match_->player->feet()}),rebaseDistance));
                if (match_->population) match_->population->settle(streetScene(*match_,match_->player->npcs()),60.f);
                renew();
                return {};
            }
        return "Não há um lugar seguro para chegar. Vá pelo mapa.";
    }

    // Os contratos como o painel e o canal local os veem agora.
    std::span<const ContractEntry> contracts() {
        entries_.clear();
        if (!journey_ || !match_->player) return entries_;
        const auto& view = match_->camera.view;
        const auto feet = glm::vec3(view.origin.toGlobal(LocalPoint{match_->player->feet()}).value);
        const auto running = journey_->running();
        for (const auto& spec : campaign->occurrences) {
            const glm::vec3 site{arrival(spec)};
            entries_.push_back({.id = spec.id,.title = spec.title,.contractor = spec.contractor,.address = spec.address,
                .request = spec.request,.payment = spec.money(spec.payment),
                .status = ContractEntry::Status(journey_->state(spec.id)),.site = site,.area = spec.area,
                .distance = glm::distance(glm::vec2(feet.x,feet.z),glm::vec2(site.x,site.z)),
                .here = spec.covers(feet,25.f),
                .finished = running == spec.id && match_->game && match_->game->finished(),.marked = marked_ == spec.id});
        }
        return entries_;
    }

    // Vazio: feito; senão a recusa, e nada mudou.
    std::string contractDo(ContractAction action, const std::string& id) {
        const auto list = contracts();
        const auto entry = std::ranges::find(list,std::string_view(id),&ContractEntry::id);
        if (entry == list.end()) return journey_ ? "Contrato desconhecido." : "Este lugar não tem campanha.";
        if (!std::ranges::contains(contractActions(*entry),action,[](const auto& one) { return one.first; }))
            return "Essa ação não vale agora para este contrato.";
        const auto& spec = *campaign->find(id);
        const auto transition = [&](ContractState to) {
            auto why = journey_->move(id,to);
            if (why.empty()) unsaved = true;
            return why;
        };
        std::string why;
        switch (action) {
        case ContractAction::Accept: why = transition(ContractState::Accepted); break;
        case ContractAction::Travel:
            why = travelTo(arrival(spec),spec.forward);
            if (why.empty()) marked_.clear(), contractsOpen_ = false;
            break;
        case ContractAction::Mark: marked_ = id; contractsOpen_ = false; break;
        case ContractAction::Start: why = switchWorld(&spec,id,ContractState::Running); break;
        case ContractAction::Suspend: why = switchWorld(nullptr,id,ContractState::Suspended); break;
        case ContractAction::Conclude: why = switchWorld(nullptr,id,ContractState::Concluded); break;
        case ContractAction::Abandon:
            why = journey_->running() == id ? switchWorld(nullptr,id,ContractState::Abandoned) : transition(ContractState::Abandoned);
            break;
        }
        if (why.empty()) {
            selected_ = id;
            if (marked_ == id && (action == ContractAction::Abandon || action == ContractAction::Conclude ||
                                  action == ContractAction::Start)) marked_.clear();
        }
        if (why.empty() && (action == ContractAction::Start || action == ContractAction::Suspend ||
                            action == ContractAction::Conclude)) contractsOpen_ = false;
        return why;
    }

    void showContracts(bool open) {
        contractsOpen_ = open && journey_.has_value();
        contractNotice_.clear();
        if (contractsOpen_) match_->actions.clear();
    }

    // Uma vez por segundo de jogo: ligações, descobertas no caminho e a chegada ao destino marcado.
    void attend(float dt) {
        if ((attention_ += dt) < 1.f) return;
        const float passed = std::exchange(attention_,0.f);
        const auto feet = glm::vec3(match_->camera.view.origin.toGlobal(LocalPoint{match_->player->feet()}).value);
        bool pending = false;
        const OccurrenceSpec* waiting = nullptr;
        for (const auto& spec : campaign->occurrences) {
            auto state = journey_->state(spec.id);
            if (state == ContractState::Unknown && spec.area && spec.covers(feet,0) &&
                journey_->move(spec.id,ContractState::Offered).empty()) {
                state = ContractState::Offered;
                match_->place.notice("Há algo estranho aqui: "+spec.title+". F4 abre os contratos.",8.f);
            }
            if (state == ContractState::Unknown && !waiting) waiting = &spec;
            pending |= state == ContractState::Offered || state == ContractState::Accepted || state == ContractState::Running;
            if (marked_ == spec.id && spec.covers(feet,25.f)) {
                marked_.clear();
                match_->place.notice("Você chegou: "+spec.address+". F4 abre os contratos.",6.f);
            }
        }
        quiet_ = pending || !waiting ? 0.f : quiet_+passed;
        if (quiet_ < 8.f) return;
        quiet_ = 0.f;
        if (journey_->move(waiting->id,ContractState::Offered).empty())
            match_->place.notice("O telefone tocou: "+waiting->contractor+". F4 abre os contratos.",8.f);
    }

    // O painel aberto ou a indicação do destino marcado, dentro do quadro da interface.
    std::function<void()> campaignLayer() {
        if (!journey_ || !match_->player || (!contractsOpen_ && (marked_.empty() || !(opts.hud || show)))) return {};
        return [this] {
            const auto list = contracts();
            const auto& view = match_->camera.view;
            const auto at = glm::vec3(view.origin.toGlobal(LocalPoint{match_->player->feet()}).value);
            if (contractsOpen_) {
                bool open = true;
                chosen_ = drawContracts({list,campaign->regions,at,view.forward,contractNotice_,match_->place.systems.weather},selected_,open);
                if (!open) showContracts(false);
                return;
            }
            const auto entry = std::ranges::find(list,std::string_view(marked_),&ContractEntry::id);
            if (entry == list.end()) return;
            char text[160];
            std::snprintf(text,sizeof(text),"Destino: %.*s · %.0f m",int(entry->address.size()),entry->address.data(),
                          double(entry->distance));
            const auto size = ImGui::GetIO().DisplaySize;
            const float k = theme::gameScale(size);
            theme::fieldLine(*ImGui::GetForegroundDrawList(),size.x*.5f,64.f*k,std::min(610.f*k,size.x*.78f),text,k,false,theme::amberInk);
        };
    }

#ifdef VIGILIA_DEVELOPMENT
    // `journey`: {"action": contractActionNames | "open" | "close" | ausente, "id"}; responde o estado da campanha.
    void runJourneyRequest() {
        if (!journeyAsked_) return;
        const auto args = std::exchange(journeyAsked_,std::nullopt).value();
        std::string why;
        const auto action = args.value("action","");
        if (!journey_) why = "Este lugar não tem campanha.";
        else if (action == "open" || action == "close") showContracts(action == "open");
        else if (!action.empty()) {
            const auto found = std::ranges::find(contractActionNames,std::string_view(action),[](const char* name) {
                return std::string_view(name);
            });
            why = found == std::end(contractActionNames) ? "Ação de contrato desconhecida." :
                  contractDo(ContractAction(found-std::begin(contractActionNames)),args.value("id",""));
        }
        journeyReply_ = std::move(why);
    }

    void journeyResult(nlohmann::json& result) {
        const auto why = std::exchange(journeyReply_,std::nullopt).value();
        if (!why.empty()) result["ok"] = false, result["error"] = why;
        auto& out = result["journey"] = nlohmann::json::object();
        if (!journey_ || !match_->player) return;
        auto& list = out["contracts"] = nlohmann::json::array();
        for (const auto& entry : contracts()) {
            auto actions = nlohmann::json::array();
            for (const auto& [action,label] : contractActions(entry)) actions.push_back(contractActionNames[size_t(action)]);
            list.push_back({{"id",entry.id},{"status",statusName(entry.status)},{"here",entry.here},{"distance",entry.distance},
                            {"finished",entry.finished},{"site",{entry.site.x,entry.site.y,entry.site.z}},{"actions",actions}});
        }
        const auto feet = match_->camera.view.origin.toGlobal(LocalPoint{match_->player->feet()}).value;
        out["running"] = journey_->running();
        out["marked"] = marked_;
        out["open"] = contractsOpen_;
        out["player"] = {feet.x,feet.y,feet.z};
        out["time"] = match_->place.worldTime();
        out["file"] = journey_->file().string();
        if (match_->camera.simulatedWeather) {
            const auto& weather = match_->camera.weather;
            const auto conditions = weather.conditions();
            auto forecast = nlohmann::json::array();
            for (const auto& entry : weather.forecast())
                forecast.push_back({{"tendency",int(entry.tendency)},{"hours",entry.hoursAhead},{"confidence",entry.confidence}});
            out["weather"] = {{"time",weather.worldTime()},{"groundMoisture",weather.groundMoisture()},
                              {"surfaceWater",weather.surfaceWater()},{"rain",conditions.precipitation},
                              {"wind",{conditions.windX,conditions.windZ}},{"visibility",conditions.visibility},
                              {"forecast",std::move(forecast)}};
        }
    }
#endif

    std::string loadFree() {
        if (journey_) return loadJourney({});
        if (auto problem = restoreWorld(nullptr); !problem.empty()) return problem;
        applySettings();
        initialElapsed = match_->place.now();
        unsaved = false;
        return {};
    }

    bool blocked(SDL_Scancode key = SDL_SCANCODE_UNKNOWN) {
        if (match_->game && Case::instant(key)) return match_->game->blocks(key);
        return !match_->player || match_->player->focused() || menu.open() || contractsOpen_ ||
               match_->domains.cover() >= Cover::Finder ||
               (match_->game && (match_->game->pointerOpen() || match_->game->paused() || match_->game->photoMode()));
    }

    bool offer(SDL_Scancode key, bool shift) {
        match_->actions.press(key);
        const auto action = match_->actions.at(key,shift);
        if (!action || blocked(key)) return false;
        if (!occurrenceSpec && match_->car && (match_->car->riding() || match_->car->transitioning()) &&
            action != match_->actions.find("notebook"))
            return match_->player->awaits(*action);
        if (match_->player->request(*action,true)) return true; // Regra acima de 100.
        const bool house = key == SDL_SCANCODE_E && !shift && match_->player->usable() &&
                           (!match_->game || match_->game->allowsInteraction(*match_->player));
        // O que `Case` põe na fila chega às regras em `Case::act`, depois de o jogador andar.
        return !house && !(match_->game && Case::queues(key)) && match_->player->request(*action,false);
    }

    // A tecla no veículo: dentro dele as de direção são só dele; as demais, quando ele tem o que fazer.
    bool driveKey(SDL_Scancode key) {
        Driving& car = *match_->car;
        const auto bound = [&](std::string_view id) {
            const CaseAction* action = match_->actions.named(id);
            return action && action->key == key;
        };
        const auto keep = [&] {
            match_->actions.press(key);
            match_->actions.take(key);
            return true;
        };
        if (car.riding() && std::ranges::any_of(Driving::held,bound)) return keep();
        for (const auto id : Driving::actions) {
            if (!bound(id)) continue;
            // A porta ou o objeto na mira fica com o E.
            if (id == "cab" && !car.riding() && match_->player->usable()) return false;
            const auto answer = car.press(id);
            if (!answer) return false;
            if (id == "cab" && answer->empty() && match_->audio) // A porta.
                match_->audio->effect(0,car.position()+glm::vec3(0,1.f,0),.3f);
            if (!answer->empty()) match_->place.notice(*answer,4.f);
            unsaved = true;
            return keep();
        }
        return false;
    }

    bool driveAllowed(const Driving& car) const {
        return car.seat() == VehicleSeat::Driver && !menu.open() && !contractsOpen_ && match_->domains.cover() < Cover::Panel &&
               !(match_->game && match_->game->pointerOpen());
    }

    // Volante e pedais pelas mesmas ações: teclado, analógico, gatilhos, canal local e roteiro.
    void drive(const Frame& f, Driving& car) {
        DriveControls controls;
#ifdef VIGILIA_DEVELOPMENT
        if (match_->control && match_->control->driving()) controls = match_->control->driveInput();
        else
#endif
        if (!f.driveSuppressed && (f.driven || !f.muted) && driveAllowed(car)) {
            const auto held = [&](std::string_view id) {
                const CaseAction* action = match_->actions.named(id);
                return action && match_->actions.held(PlayerActions::idOf(action->key,action->shift));
            };
            const auto analog = f.driven ? Gamepad::VehicleAnalog{} : gamepad.vehicle(active.vehicleAxes);
            controls.throttle = held("accelerate") ? 1.f : analog.throttle;
            controls.brake = held("brake") ? 1.f : analog.brake;
            const int steer = int(held("steer-right"))-int(held("steer-left"));
            controls.steer = steer ? float(steer) : analog.steer;
            controls.handbrake = held("handbrake");
            controls.horn = held("horn");
        }
        car.setSway(active.vehicleSway);
        const unsigned hits = car.impacts();
        auto* trace = FrameTrace::active;
        car.advance(float(f.dt),controls,match_->camera.simulatedWeather ? match_->camera.weather.groundMoisture() : match_->camera.view.wetness,
                    match_->population ? match_->population->solids() : std::span<const Body>{},trace ? trace->vehicleMeasure() : nullptr);
#ifdef VIGILIA_DEVELOPMENT
        if (match_->control && match_->control->driving() && f.dt > 0) match_->control->driveFrame(car);
#endif
        if (car.impacts() != hits) {
            const float force = std::min(1.f,car.lastImpact()/8.f);
            gamepad.rumble(force,force,.25f);
            if (match_->audio) match_->audio->effect(0,car.position()+glm::vec3(0,.8f,0),force);
        }
    }

    bool press(SDL_Scancode key, bool shift, ReplayInput& controls) {
        if (match_->domains.cover() >= Cover::Finder && !menu.open()) {
            if (match_->domains.key(key)) return true;
            // O painel pode ter se fechado para o da tecla abrir.
            if (match_->domains.cover() >= Cover::Panel && !(match_->game && (match_->game->operating() || Case::always(key)))) return true;
        }
        if (match_->car && !menu.open() && !blocked(key) && driveKey(key)) return true;
        if (offer(key,shift)) {
            match_->actions.take(key);
            return true;
        }
        if (match_->game) match_->game->key(key);
        else if (key == SDL_SCANCODE_R) controls.reset = !journey_; // Na campanha o mundo não recomeça.
        else if ((key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F9) && savesFree()) {
            const bool saving = key == SDL_SCANCODE_F5;
            const auto problem = saving ? saveFree() : loadFree();
            match_->place.notice(!problem.empty() ? problem : saving ? "Sessão salva." : "Sessão carregada.",5.f);
        }
        if (key == SDL_SCANCODE_E && !(match_->game && match_->game->pointerOpen())) controls.interact = true;
        return false;
    }

#ifdef VIGILIA_DEVELOPMENT
    bool populationCommand(const nlohmann::json& args) {
        if (!match_->population) throw std::runtime_error("Sem população: a cena não tem cidade");
        if (args.contains("hour")) {
            if (match_->game) throw std::runtime_error("O relógio da ocorrência é o do caso");
            match_->place.adjust(args.at("hour").get<double>()*3600);
        }
        if (args.contains("shot")) match_->population->shoot({args.at("shot")[0].get<float>(),args.at("shot")[1].get<float>()});
        if (args.contains("settle")) match_->population->settle(streetScene(*match_,match_->player->npcs()),args.at("settle").get<float>());
        return streetAsked = true;
    }

    bool populationReply(nlohmann::json& result) {
        if (!std::exchange(streetAsked,false)) return false;
        const auto [people,cars,idle] = match_->population->count();
        result["street"] = {{"people",people},{"cars",cars},{"idle",idle},{"hour",match_->place.hour()},
                            {"inspection",match_->population->inspect()}};
        if (match_->car) {
            const auto& v = match_->camera.view.vehicle;
            result["street"]["inspection"]["pickup"] = {{"id",match_->car->profile().id},
                {"beam_on",v.headlights},{"hazard_flash",v.hazardFlash}};
        }
        return true;
    }

    void bindControl() {
        if (!live) return;
        match_->control.reset();
        if (match_->player) {
            match_->control = std::make_unique<CaseControl>(match_->game,*match_->player,renderer.room(),match_->camera.view,
                            [&](std::string_view id) {
                                // Móvel, luz ou som posto pelo editor não está no índice do pacote.
                                if (!live->packaged(id))
                                    if (const auto one = match_->targets.named(id))
                                        if (const auto at = match_->targets.middle(*one)) return *at;
                                return live->locate(match_->camera.view,renderer.room(),id);
                            },
                            [&] { gamepad.start(window,padMap(),true); },
                            PlayPort{
                                .action = [&](std::string_view id) { return match_->actions.named(id); },
                                .press = [&](const CaseAction& action, ReplayInput& controls) {
                                    if (match_->game && action.key == SDL_SCANCODE_ESCAPE) {
                                        if (match_->domains.cover() >= Cover::Finder && match_->domains.key(action.key)) return;
                                        if (match_->game->pointerOpen()) match_->game->key(action.key); else match_->game->escape();
                                        return;
                                    }
                                    if (menu.open() || press(action.key,action.shift,controls)) return;
                                    // Como no controle, F1 abre o guia da ocorrência sem o painel do motor.
                                    if (!match_->game || action.key != SDL_SCANCODE_F1) match_->camera.key(action.key,show,match_->game != nullptr);
                                },
                                .release = [&](SDL_Scancode key) {
                                    match_->actions.release(key);
                                },
                                .power = [&] { return match_->place.on(); },
                                .daySecond = [&] { return std::fmod(match_->place.start()+match_->place.now(),86400); },
                                .message = [&] { return match_->game ? match_->game->feedback() : match_->place.left > 0 ? match_->place.text : std::string(); },
                                .hint = [&] { return std::string(match_->place.tip()); },
                                .covered = [&] { return match_->domains.cover() >= Cover::Panel; },
                                .creatures = [&]() -> const Habitat* {
                                    return match_->place.systems.beasts ? beastsHabitat(*match_->place.systems.beasts) : nullptr;
                                },
                                .vehicle = [&]() -> const Driving* { return match_->car ? &*match_->car : nullptr; },
                                .canDrive = [&] {
                                    return match_->car && driveAllowed(*match_->car) && !match_->car->autopilot() &&
                                           match_->player && !match_->player->focused() &&
                                           !(match_->game && (match_->game->paused() || match_->game->photoMode())) &&
                                           (!editor || editor->mode == Editor::Playing);
                                }});
        }
        live->incident = match_->caseId;
    }

#endif
    void clearSession() {
        match_->camera.look(window, false);
        if (match_->game) match_->game->setExternalPause(false);
        leave();
        match_->place.clear();
#ifdef VIGILIA_DEVELOPMENT
        match_->control.reset();
        if (live) live->incident.clear();
#endif
        renderer.dynamics(nullptr);
        match_->incident.reset();
        match_->game = nullptr;
        match_->caseId.clear();
        match_->place.journey = nullptr;
        journey_.reset();
        contractsOpen_ = false;
        selected_.clear();
        marked_.clear();
        chosen_.reset();
        attention_ = quiet_ = 0.f;
        occurrenceSpec.reset();
        match_->population.reset();
        match_->player.reset();
        if (match_->fallen) match_->fallen->clear();
        renew();
        match_->stance = {};
        npcVoice = false;
        unsaved = false;
        initialElapsed = 0;
        lastSaveRev = 0;
        lastLoadRev = 0;
    }

    void ensurePackage(const fs::path& pkg, bool forceReload) {
        const fs::path canon = fs::weakly_canonical(pkg);
        if (forceReload || canon != loadedPackage) {
            renderer.loadPackage(pkg.string().c_str());
            authored.reset();
            loadedPackage = canon;
            listen();
            applySettings();
#ifdef VIGILIA_DEVELOPMENT
            if (live) live->setIndex(fs::path(pkg).replace_extension(".edit.json"));
#endif
        }
    }

    void enterTitle() {
        if (!gameSpec) return;
        clearSession();
        match_->camera.simulatedWeather = false;
        match_->place.systems.weather = nullptr;
        match_->camera.view.climate.reset();
        ensurePackage(gameSpec->bgPackage, hadSession);
        hadSession = false;
        match_->camera.view = renderer.initial;
        match_->camera.view.eye = gameSpec->bgEye;
        match_->camera.view.forward = gameSpec->bgForward;
        match_->camera.period = match_->camera.destination = gameSpec->bgPeriod;
        match_->camera.progress = 1;
        match_->camera.view.daylight = glm::vec3(0);
        match_->camera.view.daylight[gameSpec->bgPeriod] = 1;
        match_->camera.sky = gameSpec->bgWeather;
        match_->camera.view.rain = match_->camera.view.wetness = intensity[gameSpec->bgWeather];
        match_->camera.view.flashlight = false;
        applySettings();
        if (match_->audio) match_->audio->setPaused(false);
        gamepad.setMap(freePad);
        menu.openTitle(prefDir);
    }

    void enterFree() {
        clearSession();
        if (gameSpec) ensurePackage(gameSpec->bgPackage, true);
        hadSession = true;
        match_->camera.view = opened();
        const Options chosen = ambient(opts,renderer.room());
        match_->camera.period = match_->camera.destination = gameSpec ? gameSpec->bgPeriod : chosen.period;
        match_->camera.progress = 1;
        match_->camera.view.daylight = glm::vec3(0);
        match_->camera.view.daylight[match_->camera.period] = 1;
        match_->camera.sky = gameSpec ? gameSpec->bgWeather : chosen.sky;
        match_->camera.view.rain = match_->camera.view.wetness = intensity[match_->camera.sky];
        applySettings();
        enter();
        openJourney();
#ifdef VIGILIA_DEVELOPMENT
        bindControl();
#endif
        menu.close();
        unsaved = false;
    }

    void advanceCase(float dt) {
        if (const auto ticket = journey_ ? match_->game->takeSave() : std::nullopt)
            match_->game->finishSave(*match_->player,*ticket,saveJourney());
        if (const auto ticket = match_->game->takeLoad()) {
            if (auto problem = journey_ ? loadJourney(*ticket) : restoreWorld(&*ticket); !problem.empty())
                match_->game->finishLoad(*match_->player,match_->camera.view,*match_->audio,*ticket,problem);
            return;
        }
        match_->incident->advance(*match_->player,match_->camera.view,*match_->audio,dt,[&] {
            match_->place.syncWeather();
            match_->domains.advance(dt);
        });
        match_->place.syncWeather();
    }

    void settleCase() { advanceCase(0.f); }

    void enterOccurrence(int index, bool loadSave) {
        if (!gameSpec || index < 0 || std::size_t(index) >= gameSpec->occurrences.size()) return;
        const auto& occ = gameSpec->occurrences[std::size_t(index)];
        clearSession();
        occurrenceSpec = OccurrenceSpec::load(occ.manifest);
        ensurePackage(occ.package, true);
        hadSession = true;
        match_->camera.view = renderer.initial;
        match_->camera.period = match_->camera.destination = 2;
        match_->camera.progress = 1;
        match_->camera.view.daylight = glm::vec3(0, 0, 1);
        match_->camera.sky = renderer.room().precipitation.value_or(1);
        match_->camera.view.rain = match_->camera.view.wetness = intensity[match_->camera.sky];
        match_->camera.view.eye = occurrenceSpec->eye;
        match_->camera.view.forward = occurrenceSpec->forward;
        applySettings();
        enter();
        openIncident(occ.package, *occurrenceSpec);
        enterCase();
        gamepad.setMap(casePad);
#ifdef VIGILIA_DEVELOPMENT
        bindControl();
#endif
        if (loadSave) {
            match_->game->setExternalPause(true);
            match_->game->requestLoad();
            settleCase();
            match_->game->setExternalPause(false);
            if (match_->game->loadRevision == 0) {
                const std::string err = match_->game->feedback();
                enterTitle();
                menu.setNotice(err);
                return;
            }
            applySettings();
        }
        menu.close();
        unsaved = false;
        initialElapsed = match_->place.now();
        lastSaveRev = match_->game->saveRevision();
        lastLoadRev = match_->game->loadRevision;
    }

    void handleMenuAction(const TitleMenu::MenuAction& act) {
        switch (act.kind) {
        case TitleMenu::MenuAction::Kind::None: break;
        case TitleMenu::MenuAction::Kind::OpenNotebook:
        case TitleMenu::MenuAction::Kind::OpenSurveillance:
        case TitleMenu::MenuAction::Kind::OpenGuide:
            if (match_->game) {
                match_->game->setExternalPause(false);
                const auto key = act.kind == TitleMenu::MenuAction::Kind::OpenNotebook ? SDL_SCANCODE_N :
                                 act.kind == TitleMenu::MenuAction::Kind::OpenGuide ? SDL_SCANCODE_F1 : SDL_SCANCODE_M;
                ReplayInput input{};
                press(key,false,input);
                match_->actions.release(key);
            }
            break;
        case TitleMenu::MenuAction::Kind::Resume:
            if (match_->game) match_->game->setExternalPause(false);
            break;
        case TitleMenu::MenuAction::Kind::OpenContracts:
            if (match_->game) match_->game->setExternalPause(false);
            showContracts(true);
            break;
        case TitleMenu::MenuAction::Kind::Save:
            if (journey_) {
                const auto problem = saveJourney();
                menu.setNotice(problem.empty() ? "Sessão salva." : problem);
            } else if (match_->game && match_->incident && match_->player && match_->audio) {
                const uint64_t before = match_->game->saveRevision();
                match_->game->setExternalPause(true);
                match_->game->requestSave();
                settleCase();
                menu.setNotice(match_->game->feedback());
                if (match_->game->saveRevision() != before) {
                    lastSaveRev = match_->game->saveRevision();
                    unsaved = false;
                }
            } else if (savesFree()) {
                const auto problem = saveFree();
                menu.setNotice(problem.empty() ? "Sessão salva." : problem);
            }
            break;
        case TitleMenu::MenuAction::Kind::Load:
            if (journey_) {
                if (const auto problem = loadJourney({}); !problem.empty()) menu.setNotice(problem);
                else menu.close();
            } else if (match_->game && match_->incident && match_->player && match_->audio) {
                const uint64_t before = match_->game->loadRevision;
                match_->game->setExternalPause(true);
                match_->game->requestLoad();
                settleCase();
                if (match_->game->loadRevision != before) {
                    lastLoadRev = match_->game->loadRevision;
                    initialElapsed = match_->place.now();
                    unsaved = false;
                    match_->game->setExternalPause(false);
                    applySettings();
                    menu.close();
                } else {
                    menu.setNotice(match_->game->feedback());
                }
            } else if (savesFree()) {
                const auto problem = loadFree();
                if (problem.empty()) menu.close();
                else menu.setNotice(problem);
            }
            break;
        case TitleMenu::MenuAction::Kind::RetryWorld:
            retryProgressive();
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
    }

    void updateMenuCaps(bool pauseAllowed) {
        menuCaps.unlockedMode = renderer.unlockedMode();
        menuCaps.dlssAvailable = renderer.upscaleUnavailable().empty();
        menuCaps.raysReason = renderer.raysUnavailable();
        menuCaps.hasGameSpec = gameSpec.has_value();
        menuCaps.hasOccurrence = bool(match_->game);
        menuCaps.hasCampaign = journey_.has_value();
        menuCaps.canSave = !localMap && (match_->game || savesFree());
        menuCaps.unsaved = unsaved || localMap;
        menuCaps.preparingWorld = localMap;
        menuCaps.retryWorld = localMap && progressive && progressiveFailed;
        menuCaps.pauseAllowed = pauseAllowed;
        if (menu.screen() == TitleMenu::Screen::Options && menu.tab() == TitleMenu::OptionsTab::Controls)
            menuCaps.controlsText = buildControlsText(gamepad.active(),match_->player && !match_->game ? &match_->actions : nullptr);
    }

    void executePendingLoad(const TitleMenu::MenuAction& loadAct) {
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
    }

    InputResult input(Frame& f) {
        if (loadingShown && menu.screen() == TitleMenu::Screen::Loading) {
            loadingShown = false;
            executePendingLoad(menu.takePendingLoad());
        }
        f.frameStart = pilot ? SDL_GetTicksNS() : 0;
        f.previousImpacts = pilot ? match_->game->impacts.size() : 0;
        f.driven = pilot != nullptr; // Roteiro ou ação pedida pelo canal local: o teclado não entra.
        SDL_Scancode kept = SDL_SCANCODE_UNKNOWN; // A que o canal local segura.
        if (profile && !benchmark.warmup && benchmark.times.empty()) profile->begin(renderer,*match_->player,*match_->audio);
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            const int beforeWeather = match_->camera.sky;
            live->poll(renderer,match_->camera.view,match_->camera.period,match_->camera.sky);
            if (match_->camera.simulatedWeather && beforeWeather != match_->camera.sky) {
                match_->camera.weather.setOverride(WeatherOverride::Explicit,WeatherPreset(match_->camera.sky));
                match_->camera.applyWeather();
            }
            if (match_->control && match_->control->driving()) {
                f.driven = true;
                if (live->driveAbandoned()) match_->control->cancelDrive();
                else match_->control->validateDrive();
                f.driveSuppressed = !match_->control->driving();
            }
            // A ação pedida corre em passo fixo mesmo com a janela pausada.
            if (match_->control && match_->control->busy()) {
                live->step = true;
                f.driven = match_->control->drives();
                kept = match_->control->holding();
            }
            f.paused = live->paused;
            f.single = live->step;
            f.controls.reset = live->reset;
            runJourneyRequest();
            if (live->clockSet) {
                match_->camera.thunder = {};
                if (match_->audio) match_->audio->cancelThunder();
                match_->camera.destination = match_->camera.period;
                match_->camera.progress = 1;
                double at = match_->camera.view.time;
                if (!match_->game && match_->camera.simulatedWeather) {
                    at = std::fmod(at,86400.) + 86400*std::floor(match_->place.worldTime()/86400);
                    if (at < match_->place.worldTime()) at += 86400;
                }
                match_->place.adjust(at);
                live->clockSet = false;
            }
        }
#endif
        if (chosen_) { // Do painel no quadro anterior.
            const auto choice = std::exchange(chosen_,std::nullopt).value();
            contractNotice_ = contractDo(choice.action,choice.id);
        }
        match_->targets.frame(match_->camera.view); // Depois do canal local, que pode recarregar a casa.
        bool liveBusy = false;
#ifdef VIGILIA_DEVELOPMENT
        liveBusy = match_->control && match_->control->busy();
#endif
        f.pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                  !replay.active() && !liveBusy;
        updateMenuCaps(f.pauseAllowed);
        const auto scene = [&] {
            PadScene now{.idle = !menu.open() && (!match_->player || f.driven || (f.paused && !f.single) || (editor && editor->mode != Editor::Playing))};
            now.panel = menu.open() || contractsOpen_ || match_->domains.cover() >= Cover::Panel ||
                        (match_->game ? match_->game->pointerOpen() || match_->game->monitorOpen() || match_->game->paused() : show && !editor);
            now.cursor = !menu.open() && !contractsOpen_ && match_->domains.cover() < Cover::Finder && (!match_->game || match_->game->paused());
            now.viewfinder = !menu.open() && (match_->domains.cover() == Cover::Finder || (match_->game && match_->game->photoMode()));
            now.aiming = match_->stance.aiming;
            now.laden = match_->stance.carrying;
            if (menu.open() || contractsOpen_ || !match_->game)
                now.close = menu.open() || contractsOpen_ || match_->domains.cover() >= Cover::Finder ? SDL_SCANCODE_ESCAPE : SDL_SCANCODE_F1;
            return now;
        };
        gamepad.begin(scene());
        // O mouse pede as mesmas ações das teclas, sem tomar uma tecla que já está pressionada.
        const auto tap = [&](std::string_view id) {
            const auto& action = *match_->actions.named(id);
            if (match_->actions.held(PlayerActions::idOf(action.key,action.shift))) return;
            if (match_->game) press(action.key,action.shift,f.controls);
            else offer(action.key,action.shift);
            match_->actions.release(action.key);
        };
        // Firmar alterna a mira. Mesmo num clique curto, aguarde a simulação do aperto antes de baixar.
        if (lowerAim && !blocked() && match_->camera.looking && !f.driven && !f.paused) {
            lowerAim = false;
            if (match_->place.systems.items && match_->place.systems.items->braced()) tap("brace");
        }
        SDL_Event event;
        while (gamepad.poll(event,scene())) {
            if (!editor && !opts.headless && event.type == SDL_EVENT_KEY_DOWN &&
                (event.key.mod & SDL_KMOD_ALT) &&
                (event.key.scancode == SDL_SCANCODE_TAB || event.key.scancode == SDL_SCANCODE_RETURN)) {
                const bool fullscreen = event.key.scancode == SDL_SCANCODE_TAB || !active.fullscreen;
                if (!event.key.repeat && fullscreen != active.fullscreen && SDL_SetWindowFullscreen(window, fullscreen))
                    active.fullscreen = fullscreen;
                continue;
            }
            // A soltura chega sempre, com menu ou painel aberto ou o canal local conduzindo: senão a ação segurada ficaria
            // presa. O roteiro e a tecla que o canal segura não dependem da janela.
            if (!pilot) {
                if (mouseAim && ((event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_RIGHT) ||
                                 event.type == SDL_EVENT_WINDOW_FOCUS_LOST)) {
                    mouseAim = false;
                    lowerAim = true;
                }
                if (event.type == SDL_EVENT_KEY_UP && event.key.scancode != kept) {
                    match_->actions.release(event.key.scancode);
                } else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    match_->actions.clear(kept);
                }
            }
            if (localMap && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F10) {
                if (!event.key.repeat) retryProgressive();
                continue;
            }
            if (menu.open()) {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    if (localMap && match_->player) menu.confirmQuit();
                    else quitRequested = true;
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
            const bool quitting = event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED;
            if (journey_ && !pilot && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                event.key.scancode == SDL_SCANCODE_F4 && !(event.key.mod & SDL_KMOD_ALT)) {
                showContracts(!contractsOpen_);
                continue;
            }
            if (contractsOpen_ && !quitting) {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE) showContracts(false);
                continue;
            }
            // Mouse sobre a janela, redimensionar, expor ou soltar um arquivo: o ImGui leva alguns quadros para assentar.
            if ((event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) ||
                (event.type >= SDL_EVENT_MOUSE_MOTION && event.type <= SDL_EVENT_MOUSE_WHEEL) ||
                (event.type >= SDL_EVENT_DROP_FILE && event.type <= SDL_EVENT_DROP_POSITION)) stirred = std::max(stirred,4);
            const auto cover = match_->domains.cover();
            const bool gui = editor || show || cover >= Cover::Finder ||
                (match_->game && (match_->game->pointerOpen() || match_->game->monitorOpen() || match_->game->photoMode() || match_->game->paused()));
            if (gui && !(match_->camera.looking && event.type == SDL_EVENT_MOUSE_MOTION)) ImGui_ImplSDL3_ProcessEvent(&event);
            if ((editor || show) && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode != SDL_SCANCODE_F1 &&
                event.key.scancode != SDL_SCANCODE_ESCAPE &&
                ImGui::GetIO().WantCaptureKeyboard && cover < Cover::Finder &&
                !(match_->game && (match_->game->monitorOpen() || match_->game->photoMode()) &&
                    (event.key.scancode == SDL_SCANCODE_M || event.key.scancode == SDL_SCANCODE_C ||
                    event.key.scancode == SDL_SCANCODE_SPACE || event.key.scancode == SDL_SCANCODE_LEFT ||
                    event.key.scancode == SDL_SCANCODE_RIGHT || event.key.scancode == SDL_SCANCODE_UP ||
                    event.key.scancode == SDL_SCANCODE_DOWN))) continue;
            if (!editor && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
                event.key.scancode == SDL_SCANCODE_PAUSE && f.pauseAllowed) {
                menu.openPause();
                continue;
            }
            if (!editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE) {
                if (cover >= Cover::Finder && match_->domains.key(SDL_SCANCODE_ESCAPE)) continue;
                if (match_->game && match_->game->pointerOpen()) {
                    match_->game->key(SDL_SCANCODE_ESCAPE);
                    continue;
                }
                if (match_->game && !pilot && match_->game->escape()) continue;
                if (match_->player && match_->player->inspecting()) {
                    match_->player->interact();
                    continue;
                }
                if (show) {
                    show = false;
                    continue;
                }
                if (f.pauseAllowed || localMap) {
                    menu.openPause();
                    continue;
                }
            }
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (!editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE)) {
                if (localMap && match_->player &&
                    (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)) {
                    menu.confirmQuit();
                    continue;
                }
                if (opts.capture || opts.benchmark || pilot) throw std::runtime_error("Execução interrompida");
                if (replay.active()) replay.finish();
                if (editor) {
                    editor->closing = true;
                    continue;
                }
                return InputResult::Stop;
            }
            if (editor && editor->mode != Editor::Playing) {
                if (editor->mode == Editor::Editing && event.type != SDL_EVENT_KEY_DOWN)
                    match_->camera.drag(window,event,editor->over(ImGui::GetIO().MousePos));
                continue;
            }
            if (!match_->player || (f.paused && !f.single) || profile || f.driven || (replay.active() && !replay.live())) continue;
            if (editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F1) continue;
            if (event.type == SDL_EVENT_MOUSE_WHEEL && match_->camera.looking && !pilot && !blocked() && match_->place.systems.items)
                match_->place.systems.items->turnCamera(event.wheel.y);
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && match_->camera.looking && !pilot && !blocked()) {
                if (event.button.button == SDL_BUTTON_RIGHT && match_->place.systems.items && !match_->place.systems.items->braced()) {
                    mouseAim = true;
                    tap("brace");
                } else if (event.button.button == SDL_BUTTON_LEFT) tap("fire");
            }
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (press(event.key.scancode,event.key.mod & SDL_KMOD_SHIFT,f.controls)) {
                    continue;
                }
                if (replay.active()) {
                    switch (event.key.scancode) {
                    case SDL_SCANCODE_F: f.controls.toggleFlashlight = true; break;
                    case SDL_SCANCODE_T: f.controls.nextPeriod = true; break;
                    case SDL_SCANCODE_C: f.controls.nextWeather = true; break;
                    default: break;
                    }
                    continue;
                }
            }
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST && match_->audio) match_->audio->reset();
            if (match_->game && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F1) continue;
            match_->camera.event(event,show,match_->player->focused() || cover >= Cover::Panel || (match_->game && (match_->game->paused() || match_->game->pointerOpen())),match_->game != nullptr);
        }
        // O que abriu por cima do jogo fica com as teclas; o que estava segurado acaba.
        // Uma folha para a ocorrência, e o que o jogador segurava continua ao fechá-la.
        if ((blocked() && !(match_->game && match_->game->paused())) || (show && !wasShow) || (editor && editor->mode != Editor::Playing)) match_->actions.clear();
        if (!match_->player || (editor && editor->mode != Editor::Playing)) mouseAim = lowerAim = false;
        if (wasShow && !show && usePrefs && panelDirty) {
            saveSettings(prefDir, persisted);
            panelDirty = false;
        }
        wasShow = show;
        if (quitRequested) {
#ifdef VIGILIA_DEVELOPMENT
            if (live) live->presented(renderer, match_->camera.view, match_->player ? &*match_->player : nullptr, match_->audio ? &*match_->audio : nullptr);
#endif
            return InputResult::Stop;
        }
        if (match_->game) {
            if (match_->game->saveRevision() != lastSaveRev) {
                lastSaveRev = match_->game->saveRevision();
                unsaved = false;
            }
            if (match_->game->loadRevision != lastLoadRev) {
                lastLoadRev = match_->game->loadRevision;
                initialElapsed = match_->place.now();
                unsaved = false;
            }
            match_->game->setExternalPause(menu.inPause());
        }
        auto flags = SDL_GetWindowFlags(window);
        // Jogando, o mouse é a câmera; um painel com cursor, a pausa e a perda de foco o devolvem.
        if (!editor || editor->mode != Editor::Editing)
            match_->camera.look(window,!menu.open() && match_->player && (flags & SDL_WINDOW_INPUT_FOCUS) && !f.driven && !profile && (!f.paused || f.single) &&
                               (!replay.active() || replay.live()) && (editor ? editor->mode == Editor::Playing : !show) &&
                               !contractsOpen_ &&
                               match_->domains.cover() < Cover::Panel && !(match_->game && (match_->game->pointerOpen() || match_->game->paused())));
        away = editor && editor->resting() && !(flags & SDL_WINDOW_INPUT_FOCUS);
        if ((flags & SDL_WINDOW_MINIMIZED && opts.liveFd < 0) || (away && --stirred < 0)) {
            stirred = std::max(stirred,0);
            if (match_->audio) match_->audio->update(match_->camera.view.eye,match_->camera.view.forward,0,true);
            SDL_WaitEventTimeout(nullptr, 100);
            previous = SDL_GetTicksNS();
            dtMs = 0;
            return InputResult::Skip;
        }
        f.dt = pilot ? pilot->step : f.single || replay.active() ? Replay::step :
               opts.capture ? 0. : std::min(.1,dtMs * .001);
        f.muted = !(flags & SDL_WINDOW_INPUT_FOCUS) || profile.has_value();
        return InputResult::Ready;
    }

    void simulate(Frame& f) {
        if (!menu.open() && match_->player && !f.muted && (!show || !ImGui::GetIO().WantCaptureKeyboard))
            f.controls.movement = movement();
        if (!menu.open() && match_->player && !f.muted && !f.driven) {
            const bool swapVehicleHorizontal = active.vehicleAxes.steer == VehicleSteer::Right &&
                match_->car && match_->car->seat() == VehicleSeat::Driver;
            const auto look = gamepad.turn(float(f.dt),match_->camera.view.zoom,swapVehicleHorizontal);
            if (look != glm::vec2(0) && !contractsOpen_ && !match_->player->focused() && match_->domains.cover() < Cover::Panel)
                match_->camera.turn(look);
            gamepad.steer(f.controls.movement);
        }
        if (menu.open() || f.muted || (f.paused && !f.single) || (match_->game && match_->game->paused())) gamepad.calm();
        if (pilot) {
            Span span(Slice::Harness);
            f.controls.movement = pilot->input(*match_->game,*match_->player,renderer.room(),match_->camera.view);
        }
#ifdef VIGILIA_DEVELOPMENT
        if (match_->control && match_->control->driving() && !match_->control->validateDrive()) {
            f.driven = true;
            f.driveSuppressed = true;
            f.controls.movement = {};
        }
        if (match_->control && match_->control->busy()) match_->control->input(f.controls);
#endif
        if (match_->actions.taken(SDL_SCANCODE_G)) f.controls.movement.grab = false;
        if (replay.active()) {
            f.controls.forward = match_->camera.view.forward;
            f.controls = replay.input(f.controls,match_->camera.view,*match_->player);
        }
        if (pilot) route.stage = pilot->stage();
        if (pilot && pilot->flashlight()) press(SDL_SCANCODE_F,false,f.controls);
        if (contractsOpen_ || (match_->game && match_->game->pointerOpen()) || match_->domains.cover() >= Cover::Panel)
            f.controls.movement = {};
        if (f.controls.reset && !menu.open() && !journey_) {
            if (match_->player) rebase(OriginFrame{});
            match_->place.clear();
            match_->camera.look(window,false);
            if (editor) begin();
            else {
                match_->camera = Camera(start(),ambient(opts,renderer.room()));
                applySettings();
                enter();
            }
            renew();
            initialElapsed = match_->place.now();
            unsaved = false;
        }
        if (replay.active()) {
            match_->camera.view.forward = f.controls.forward;
            if (f.controls.toggleFlashlight) match_->camera.view.flashlight = !match_->camera.view.flashlight;
            if (f.controls.toggleLamp) match_->camera.view.lamp = !match_->camera.view.lamp;
            if (f.controls.nextPeriod) match_->camera.period = (match_->camera.period+1)%3;
            if (f.controls.nextWeather) match_->camera.sky = (match_->camera.sky+1)%3;
        }
        if (match_->player && !match_->player->who().can(Gear::Flashlight)) match_->camera.view.flashlight = false;
        if (match_->player) match_->player->attach(match_->audio ? &*match_->audio : nullptr);
        const People* bodies = match_->place.systems.people;
        if (auto* items = match_->place.systems.items) items->breathe(f.controls.movement.sprint);
        if (bodies) bodies->restrain(f.controls.movement);
        if (!menu.open() && f.controls.interact && !(bodies && bodies->pinned()) && (!match_->game || (!match_->game->paused() && match_->game->allowsInteraction(*match_->player)))) match_->player->interact();
        if (!occurrenceSpec && match_->car && !menu.open() && !contractsOpen_ && (!f.paused || f.single)) {
            if (auto* items = match_->place.systems.items; items && items->bagOpen() && items->atDepot())
                match_->car->advanceTailgate(float(f.dt),true);
        }
        const bool held = !match_->game && match_->domains.cover() == Cover::Pause; // Um painel parou o jogo; a ocorrência para sozinha.
        f.running = !menu.inPause() && !held && (!f.paused || f.single) && (!editor || editor->mode == Editor::Playing);
        const auto worldPaused = [&] { return !f.running || f.paused || (match_->game && match_->game->paused()); };
#ifdef VIGILIA_DEVELOPMENT
        if (match_->audio && Audio::thunderTraceEnabled()) {
            const auto start = match_->audio->takeThunderStart();
            if (start.serial)
                SDL_Log("storm pcm serial=%llu blockNS=%llu offset=%d frames=%d freq=%d frameTimeNS=%llu",
                        static_cast<unsigned long long>(start.serial), static_cast<unsigned long long>(start.blockNS),
                        start.offset, start.frames, start.rate, static_cast<unsigned long long>(SDL_GetTicksNS()));
        }
#endif
        const auto cameraStart = profile ? SDL_GetTicksNS() : 0;
        if (menu.inTitle()) {
            match_->camera.advance(f.dt);
            if (match_->audio) {
                match_->audio->setPaused(false);
                match_->audio->update(match_->camera.view.eye, match_->camera.view.forward, match_->camera.view.rain, f.muted);
            }
        } else if (menu.inPause()) {
            if (match_->audio) {
                match_->audio->setPaused(true);
                match_->audio->update(match_->camera.view.eye, match_->camera.view.forward, 0, f.muted);
            }
        } else {
            if (match_->audio) match_->audio->setPaused(worldPaused());
            if (f.running && (!match_->game || !match_->game->paused())) {
                if (match_->player && !match_->targets.finishTeleport()) {
                    f.running = false;
                    if (match_->audio) match_->audio->setPaused(worldPaused());
                    return;
                }
                if (match_->player) {
                    const OriginFrame& base = match_->camera.view.origin;
                    rebase(base.candidate(base.toGlobal(LocalPoint{match_->player->feet()}),rebaseDistance));
                }
                match_->camera.advance(f.dt);
            }
            if (f.running) match_->place.follow();
            if (match_->population && f.running && (!match_->game || !match_->game->paused())) {
                Population::Scene scene = streetScene(*match_,match_->player->npcs());
                if (match_->game) scene.shots = match_->place.systems.items->strikes(); // Cada aumento é um tiro para a rua.
                match_->population->advance(float(f.dt),scene);
            }
            if (match_->player && f.running) {
                if (const auto& grid = renderer.room().heightGrid) {
                    const auto& view = match_->camera.view;
                    grid->prefetch(view.origin.toGlobal(LocalXZ{{view.eye.x,view.eye.z}}).value);
                }
                const auto physicsStart = profile ? SDL_GetTicksNS() : 0;
                if (!match_->game || !match_->game->paused()) {
                    match_->place.advance(float(f.dt));
                    match_->player->circuits(match_->camera.view,float(f.dt));
                    match_->place.syncWeather();
                    match_->player->animate(packagesDir(), float(f.dt));
                    if (!match_->game) match_->domains.advance(float(f.dt));
                    Driving* car = match_->car ? &*match_->car : nullptr;
                    if (car) {
                        drive(f,*car);
                        if (const bool wheel = car->seat() == VehicleSeat::Driver; wheel != std::exchange(wheelPad_,wheel))
                            gamepad.setMap(padMap());
                    }
                    if (car && car->riding()) {
                        if (match_->population) match_->player->crowd(match_->population->solids());
                        car->follow(float(f.dt));
                    } else if (!match_->game || !match_->game->seated()) {
                        if (car) {
                            const auto people = match_->population ? match_->population->solids() : std::span<const Body>{};
                            match_->street.assign(people.begin(),people.end());
                            match_->street.push_back(car->footprint());
                            match_->player->crowd(match_->street);
                        } else if (match_->population) match_->player->crowd(match_->population->solids());
                        match_->player->advance(match_->camera.view,f.controls.movement,float(f.dt),*match_->audio);
                        if (const float jolt = match_->player->balance().jolt; jolt > 0) gamepad.rumble(.7f*jolt,.5f*jolt,.18f);
                    } else match_->game->steer(f.controls.movement.direction.x,float(f.dt));
                }
                if (match_->incident) advanceCase(float(f.dt));
                else match_->acoustics->update(match_->camera.view);
                if (match_->audio) match_->audio->setPaused(worldPaused());
                if (journey_ && f.dt > 0) attend(float(f.dt));
                if (match_->audio) match_->audio->setPaused(worldPaused());
                if (match_->game && !match_->game->paused()) feel(gamepad,*match_->game,match_->camera.view.eye);
                if (f.dt > 0. && (!match_->game || !match_->game->paused()) && match_->place.now() > initialElapsed) unsaved = true;
                match_->dust.advance(match_->player->feet(), float(f.dt), match_->camera.view);
                if (match_->game) while (!match_->game->wallImpacts.empty()) {
                    const auto& impact = match_->game->wallImpacts.front();
                    match_->dust.breach(impact.point, impact.normal, impact.mineral, impact.collapse, match_->camera.view.time);
                    match_->game->wallImpacts.erase(match_->game->wallImpacts.begin());
                }
                const auto soundStart = profile ? SDL_GetTicksNS() : 0;
                Span span(Slice::Audio);
                const auto& v = match_->camera.view;
                match_->audio->setPaused(worldPaused());
                // f.muted é só o foco da janela; a pausa do jogo entra por setPaused
                // para manter a UI audível (caderno/menu).
                if (!match_->game || !match_->game->paused()) {
                    const bool dialog = match_->game && match_->game->speech();
                    const Machine* blueprint = match_->player->blueprintMachine();
                    bool voiced = false;
                    if (blueprint && !dialog) for (const auto& npc : blueprint->npcs()) {
                        if (npc.speechRemaining <= 0.f || !npc.speech || !npc.voice || *npc.voice < 0) continue;
                        if (match_->game && match_->game->claims(npc.id)) continue;
                        match_->player->speak(npc.id,match_->audio->voice(*npc.voice,npc.feet,npc.speech->c_str(),npc.speechRemaining));
                        voiced = true;
                        break;
                    }
                    if (!dialog && !voiced && npcVoice) match_->audio->voice(-1,{},nullptr,0.f);
                    if (!voiced) match_->player->speak("",{});
                    npcVoice = voiced;
                }
                match_->audio->update(v.eye,v.forward,v.rain,f.muted,match_->car ? match_->car->sound() : VehicleSound{});
                const auto thunder = std::exchange(match_->camera.thunder, StormThunder{});
                if (thunder.due && !f.muted && !worldPaused()) {
                    const float delay = std::max(0.f, float(thunder.at - v.time));
                    const auto serial = match_->audio->thunder(delay, thunder.volume);
#ifdef VIGILIA_DEVELOPMENT
                    if (serial && Audio::thunderTraceEnabled())
                        SDL_Log("storm submit serial=%llu start=%.6f due=%.6f viewTime=%.6f frameDelay=%.6f submitNS=%llu",
                                static_cast<unsigned long long>(serial), thunder.at - thunder.delay, thunder.at,
                                v.time, double(delay), static_cast<unsigned long long>(SDL_GetTicksNS()));
#else
                    (void)serial;
#endif
                }
                if (profile && !benchmark.warmup) profile->simulation(cameraStart,physicsStart,soundStart,SDL_GetTicksNS());
                if (replay.active()) replay.frame(v,*match_->player);
            } else if ((f.paused || held) && match_->audio) {
                match_->audio->update(match_->camera.view.eye,match_->camera.view.forward,0,f.muted);
                match_->audio->setPaused(worldPaused());
            }
        }
    }

    bool compose(Frame& f) {
        if (match_->car) match_->car->present(match_->camera.view);
        auto previousMode = editor ? editor->mode : Editor::Playing;
        glm::vec2 reticle(.5f);
        if (match_->player && actors) {
            Span span(Slice::Skinning);
            const float step = f.running && !(match_->game && match_->game->paused()) ? float(f.dt) : 0.f;
            if (!match_->avatar) match_->avatar.emplace();
            const auto shots = match_->stance.shots;
            if (match_->game) match_->stance = match_->game->stance(match_->camera.view);
            else match_->domains.stance(match_->stance = {.figure = match_->stance.figure});
            if (match_->car) match_->car->stance(match_->stance);
            if (match_->stance.aiming && match_->place.systems.items) match_->stance.aimDrift = match_->place.systems.items->aimDrift();
            if (match_->stance.shots != shots) gamepad.rumble(.7f,1.f,.16f);
            match_->avatar->advance(*match_->player,match_->camera.view,match_->stance,f.controls.movement,
                            *actors,renderer.baseFov(),step);
            int width = 0, height = 0;
            SDL_GetWindowSizeInPixels(window,&width,&height);
            if (width > 0 && height > 0) reticle = match_->avatar->reticle(match_->camera.view,float(width)/float(height));
            auto people = match_->player->npcs();
            std::span<const Downed> downed;
            if (match_->place.systems.people) {
                people = match_->place.systems.people->dress(people,*actors);
                downed = match_->place.systems.people->downed();
            }
            match_->falling.assign(downed.begin(),downed.end());
            Beasts* const beasts = match_->place.systems.beasts;
            if (beasts) beastsDowned(*beasts,match_->falling);
            if (match_->game) match_->game->downed(match_->falling);
            match_->fallen->advance(match_->falling,renderer.room(),match_->camera.view,step,[&](std::string_view id, glm::vec3 feet) {
                if (match_->game && match_->game->lay(id,feet)) return;
                if (!beasts || !beastsLay(*beasts,id,feet)) match_->player->lay(id,feet);
            });
            if (match_->game) match_->game->dress();
            const Habitat* wild = beasts ? beastsHabitat(*beasts) : nullptr;
            if (wild) {
                match_->creaturePoses(*wild);
                beastsPieces(*beasts,match_->creaturePoses.poses);
            }
            auto& pools = match_->camera.view.pools;
            pools.clear();
            match_->fallen->pools(renderer.room(),pools);
            std::ranges::sort(pools,{},[eye = match_->camera.view.eye](const BloodPool& p) { return glm::distance(p.at,eye); });
            auto pose = match_->avatar->pose();
            match_->player->animatePlayer(pose, step);
            actors->animate(match_->avatar->camera(),step,pose,match_->population ? match_->population->with(people) : people,
                            match_->game ? &match_->game->state : match_->place.systems.people->shoulder(),
                            wild ? std::span<const CreaturePose>(match_->creaturePoses.poses) : std::span<const CreaturePose>{});
            checkCast();
            if (opts.focus <= 0) {
                auto& v = match_->camera.view;
                const bool framing = match_->domains.cover() == Cover::Finder || (match_->game && match_->game->photoMode());
                v.gauge = framing && v.depthOfField;
                // A foto foca o que está no centro do visor.
                const auto focus = !framing ? speakerAhead(*actors,*match_->player,match_->stance,v) :
                                   m.centre > 0 ? std::optional(m.centre) : std::nullopt;
                match_->lens.follow(v,focus,(framing ? Lens::photo : Lens::talk)*blur(),step);
            }
        }
        if (!menu.open()) {
            match_->domains.render(match_->camera.view);
            if (match_->player) match_->player->hear(); // A foto deste quadro.
        }
        if (opts.cast && !match_->player) {
            match_->fallen->advance(downedIn(renderer.room().npcs), renderer.room(), match_->camera.view, float(f.dt));
            actors->animate(match_->camera.view.eye,float(f.dt),{},renderer.room().npcs);
            checkCast();
        }
        const Machine* blueprintState = match_->player ? match_->player->blueprintMachine() : nullptr;
        bool speaking = false;
        if (blueprintState) for (const auto& npc : blueprintState->npcs())
            speaking |= npc.speechRemaining > 0.f && npc.speech.has_value();
        updateMenuCaps(f.pauseAllowed);
        const Settings beforeMenu = active;
        f.overlay = [&] {
            Span span(Slice::Interface);
            return interface(renderer,limit,match_->camera,monitor,show,
                             match_->player && !opts.benchmark && (opts.hud || show || match_->game || speaking || match_->domains.cover() != Cover::None) && !contractsOpen_ ? &*match_->player : nullptr,
                             (opts.hud || show) && match_->place.left > 0 ? std::string_view(match_->place.text) : std::string_view{},opts.hud || show ? std::string_view(match_->place.tip()) : std::string_view{},editor,match_->game,
                             reticle,match_->game && match_->stance.aiming,gamepad,menu,active,persisted,usePrefs,panelDirty,menuCaps,
                             match_->domains,match_->avatar && !replay.active() ? match_->avatar->frame(match_->camera.view) : match_->camera.view,
                             campaignLayer()
#ifdef VIGILIA_DEVELOPMENT
                             , match_->player && !opts.benchmark && !contractsOpen_ ? &*match_->player : nullptr,
                             actors ? &*actors : nullptr
#endif
                             );
        }();
        if (menu.open()) {
            syncChanged(beforeMenu, active);
            handleMenuAction(menu.takeAction());
        }
        // O que os blueprints pediram neste quadro. Gravar vem antes: carregar troca a partida, e ninguém mais espera.
        if (!match_->place.asked.empty()) {
            const auto asked = std::exchange(match_->place.asked,{});
            for (const bool saving : {true,false}) {
                if (!std::ranges::contains(asked,saving,&Place::Asked::saving)) continue;
                const auto problem = !savesFree() ? std::string("O teste do editor não grava nem carrega partidas.") :
                                     saving ? saveFree() : loadFree();
                if (!saving && problem.empty()) break;
                std::array<Value,2> out;
                out[saving].text = problem;
                for (const auto& one : asked) if (one.saving == saving)
                    match_->player->resume(one.ticket,saving && !problem.empty(),std::span(out).first(saving ? 2 : 1));
            }
        }
        if (editor) {
            if (editor->quit) {
                reopenProjects = editor->reopenProjects;
                return false;
            }
            if (match_->player && match_->player->failure() != failure) {
                failure = match_->player->failure();
                const auto& at = match_->player->haltedAt();
                if (!failure.empty()) editor->halted(at.graph,at.node,at.object,failure);
            }
            // A imagem da cena já foi desenhada com esta área neste quadro; a troca de câmera não a perde.
            const auto shown = match_->camera.view.area;
            if (previousMode != editor->mode) match_->camera.look(window,false);
            if (editor->mode == Editor::Editing && match_->player) {
                leave();
                match_->player.reset();
                match_->place.clear();
                match_->population.reset();
                match_->avatar.reset();
                match_->audio.reset();
                match_->lens = {};
                match_->acoustics.reset();
                match_->dust.reset();
                match_->camera = *workbench;
                match_->camera.view.area = shown;
                workbench.reset();
            } else if (editor->mode == Editor::Playing && !match_->player) {
                workbench = match_->camera;
                auto options = opts;
                options.period = editor->preview.period;
                options.sky = editor->preview.sky;
                options.upscale = Upscale(editor->preview.upscale);
                options.rays = match_->camera.view.rays;
                // Só o lugar vem da câmera do editor: os ajustes da vista dela não entram no teste.
                View from = opened();
                if (editor->playHere) {
                    from.eye = match_->camera.view.eye;
                    from.forward = match_->camera.view.forward;
                }
                opening.emplace(from,options);
                failure.clear();
                listen();
                begin();
                match_->camera.view.area = shown;
                match_->dust.reset();
            } else if (editor->mode == Editor::Paused) {
                match_->audio->update(match_->camera.view.eye,match_->camera.view.forward,0,f.muted);
                match_->audio->setPaused(true);
            }
            if (editor->mode == Editor::Editing) {
                auto& preview = editor->preview;
                // Hora ou clima da cena mudaram: a prévia passa a mostrá-los, sem prender os seletores.
                if (const auto& scene = renderer.room(); std::pair(scene.hour,scene.precipitation) != seenSky) {
                    seenSky = {scene.hour,scene.precipitation};
                    if (scene.hour) preview.period = periodAt(*scene.hour);
                    if (scene.precipitation) preview.sky = *scene.precipitation;
                }
                auto& view = match_->camera.view;
                match_->camera.period = match_->camera.destination = preview.period;
                match_->camera.progress = 1;
                match_->camera.sky = preview.sky;
                view.upscale = editor->workspace.scenic() ? Upscale(preview.upscale) : Upscale::Off;
                view.gauge = preview.aperture > 0;
                match_->lens.follow(view,m.centre > 0 ? std::optional(m.centre) : std::nullopt,preview.aperture*blur(),float(f.dt));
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
        return true;
    }

    bool present(Frame& f) {
        const char* capture = monitor.fps > 0 ? opts.capture : nullptr;
        const View* display = &match_->camera.view;
        View evidence;
        std::string screenshot;
        if (replay.active()) {
            capture = replay.capture();
            if (capture) {
                evidence = match_->camera.view;
                replay.captureView(evidence);
                display = &evidence;
            }
        } else if (pilot && pilot->capture()) {
            screenshot = (std::filesystem::path(opts.rescue) / pilot->capture()).string();
            screenshot += ".png";
            capture = screenshot.c_str();
        }
        match_->dust.fill(match_->camera.view,match_->camera.view.time);
        if (match_->avatar && display == &match_->camera.view) display = &match_->avatar->frame(match_->camera.view);
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            display = &live->display(*display);
            capture = live->capture();
        }
#endif
        if (editor && editor->mode == Editor::Editing) {
            evidence = editor->sceneView(match_->camera.view);
            display = &evidence;
        }
        if (editor && !match_->avatar) editor->poseActors(*display,float(f.dt));
        if (match_->population) match_->population->present(renderer);
        if (!renderer.draw(*display, f.overlay, capture)) {
            if (!replay.active() && !f.single && !pilot) {
                dtMs = 0;
                return true;
            }
            // Perder a superfície, recriá-la e apresentar são chamadas distintas.
            // Não consumir outra entrada nem repetir a simulação durante a troca.
            const auto deadline = SDL_GetTicks() + 5000;
            while (!renderer.draw(*display,f.overlay,capture)) {
                SDL_PumpEvents();
                if (SDL_GetTicks() >= deadline || SDL_HasEvent(SDL_EVENT_QUIT) ||
                    SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED))
                    throw std::runtime_error("Apresentação interrompida durante passo fixo");
                SDL_Delay(1);
            }
        }
        f.presented = true;
        if (editor && !std::exchange(editorShown,true))
            std::fprintf(stderr,"[abertura] edição em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
        if (asked && !renderer.upscaleUnavailable().empty()) {
            std::fprintf(stderr,"DLSS indisponível; seguindo com TAA. %s\n",renderer.upscaleUnavailable().c_str());
            asked = false;
        }
        if (askedRays && !renderer.raysUnavailable().empty()) {
            std::fprintf(stderr,"Reflexos por raios indisponíveis; seguindo com os da tela. %s\n",renderer.raysUnavailable().c_str());
            askedRays = false;
        }
        if (pilot && match_->game->impacts.size() > f.previousImpacts)
            std::printf("Quadro da ruptura até a apresentação: %.2f ms\n",(SDL_GetTicksNS()-f.frameStart)*1e-6);
        if (pilot && pilot->done()) {
            route.print();
            renderer.reportMemory();
            std::puts("Roteiro concluído: ocorrência resolvida e pagamento integral confirmado.");
            return false;
        }
#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            live->presented(renderer,match_->camera.view,match_->player ? &*match_->player : nullptr, match_->audio ? &*match_->audio : nullptr);
            if (live->stop) return false;
        }
#endif
        if (menu.screen() == TitleMenu::Screen::Loading) loadingShown = true;
        if (quitRequested) return false;
        if (replay.active()) {
            replay.presented();
            if (replay.done()) { replay.finish(); return false; }
        }
        if (capture && opts.capture) {
            std::printf("Captura: %s | CPU envio %.2f ms | GPU %.2f ms\n", capture, m.cpuMs, m.gpuMs);
            return false;
        }
        const bool throttled = away || (editor && editor->yielding()) || menu.inTitle();
        const auto now = limit.finish(previous, throttled ? SDL_NS_PER_SECOND / 30 : 0);
        dtMs = (now - previous) * 1e-6;
        previous = now;
        if (trace) trace->finish(now, dtMs, capture, !pilot || route.sample(dtMs, capture, m), m);
        const bool watched = (!editor && show) || (editor && editor->statistics && editor->mode != Editor::Editing);
#ifdef VIGILIA_DEVELOPMENT
        renderer.detailPasses(watched || live);
#else
        renderer.detailPasses(watched);
#endif
        if (!watched) monitor.passes.clear();
        if (opts.benchmark) {
            if (benchmark.sample(dtMs, m, match_->camera.view.flashlight, profile ? &*profile : nullptr, renderer)) return false;
        } else if (watched || opts.capture || pilot) monitor.sample(dtMs, renderer);
        return true;
    }

public:
    explicit PlaySession(const Runtime& runtime, uint64_t load) : Runtime(runtime) {
        if (localMap) match_->privatePackage = opts.package;
        if (gameSpec) {
            match_->camera.view.eye = gameSpec->bgEye;
            match_->camera.view.forward = gameSpec->bgForward;
            match_->camera.period = match_->camera.destination = gameSpec->bgPeriod;
            match_->camera.progress = 1;
            match_->camera.view.daylight = glm::vec3(0);
            match_->camera.view.daylight[gameSpec->bgPeriod] = 1;
            match_->camera.sky = gameSpec->bgWeather;
            match_->camera.view.rain = match_->camera.view.wetness = intensity[gameSpec->bgWeather];
        } else if (occurrenceSpec) {
            match_->camera.view.eye = occurrenceSpec->eye;
            match_->camera.view.forward = occurrenceSpec->forward;
        }
        if (!opts.room.empty()) {
            auto pose = cameraIn(renderer,opts.room);
            match_->camera.view.eye = match_->camera.view.origin.toLocal(pose.eye).value;
            match_->camera.view.forward = pose.forward;
        }
        if (opts.pose) {
            match_->camera.view.eye = match_->camera.view.origin.toLocal(opts.pose->eye).value;
            match_->camera.view.forward = opts.pose->forward;
        }
        std::printf("%s | %u triângulos | %s | %s | início Vulkan + cena %.0f ms\n", m.adapter.c_str(), m.triangles,
                    periods[match_->camera.period], skies[match_->camera.sky], (SDL_GetTicksNS() - load)*1e-6);
        std::fflush(stdout); // Num arquivo ou pipe, quem espera a cena pronta lê esta linha na hora.
        if (gameSpec) {
            listen();
        } else if (!editor && (!opts.benchmark || profile) && !opts.capture) {
            listen();
            enter();
        }
        if (occurrenceSpec) openIncident(opts.package ? fs::path(opts.package) : packagesDir() / "casa.vig", *occurrenceSpec);
        if (match_->incident) enterCase();
        if (!gameSpec && match_->player) openJourney();
        if (journey_ && match_->game) // Ocorrência direta: o contrato dela já começa em curso.
            for (const auto state : {ContractState::Offered,ContractState::Accepted,ContractState::Running})
                if (auto why = journey_->move(occurrenceSpec->id,state); !why.empty()) throw std::runtime_error(why);
        // Medição e percurso reproduzido não dependem do que está ligado na máquina.
        if (!opts.headless && !opts.benchmark && !opts.capture && !opts.rescue && (!replay.active() || replay.live()))
            gamepad.start(window,padMap());
        if (opts.rescue) pilot = match_->game->pilot(opts.simFps ? opts.simFps : 60);
        if (pilot) {
            route.skip = int(std::lround(2. / pilot->step));
            route.times.reserve(65536);
        }
        if (replay.live()) limit.interval = SDL_NS_PER_SECOND / 60;
        if (opts.benchmark) benchmark.times.reserve(16384);
        else monitor.times.reserve(512);
        if (pilot) trace.emplace(std::filesystem::path(opts.rescue) / (opts.validation ? "quadros-validacao.csv" : "quadros.csv"));
        else if (const char* file = std::getenv("VIGILIA_QUADROS"); file && *file) trace.emplace(file);
        previous = SDL_GetTicksNS();
        initialElapsed = match_->place.now(); // Relógio da partida no último começo ou carregamento.
        lastSaveRev = match_->game ? match_->game->saveRevision() : 0;
        lastLoadRev = match_->game ? match_->game->loadRevision : 0;
        if (gameSpec) menu.attachSpec(&*gameSpec);
        if (match_->audio) menu.setAudio(&*match_->audio);
        if (usePrefs) applySettings();
        if (gameSpec) menu.openTitle(prefDir);
        match_->place.saved = [&] {
            return journey_ ? journeyFile() : match_->game ? match_->game->file() : savesFree() ? sessionFile() : fs::path();
        };
        if (pilot) pilot->press = [&](SDL_Scancode key) {
            ReplayInput none;
            press(key,false,none);
        };
        if (pilot) pilot->release = [&](SDL_Scancode key) {
            match_->actions.release(key);
        };

#ifdef VIGILIA_DEVELOPMENT
        if (live) {
            bindControl();
            live->extension = [&](const std::string& name, const nlohmann::json& args) {
                if (name == "journey") {
                    journeyAsked_ = args;
                    return true;
                }
                if (name == "menu") {
                    const bool pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                              !replay.active() && !(match_->control && match_->control->busy());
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
                if (name == "animation") {
                    animationAsked = args.at("npc").get<std::string>();
                    return true;
                }
                return match_->control && match_->control->command(name, args);
            };
            live->settle = [&](nlohmann::json& result) {
                if (menuAsked) {
                    if (menu.screen() == TitleMenu::Screen::Loading) return false;
                    menuAsked = false;
                    const bool pauseAllowed = !editor && !opts.capture && !opts.benchmark && !pilot &&
                                              !replay.active() && !(match_->control && match_->control->busy());
                    updateMenuCaps(pauseAllowed);
                    result["menu"] = menu.describe(active, menuCaps);
                    return true;
                }
                if (journeyAsked_) return false;
                if (journeyReply_) {
                    journeyResult(result);
                    return true;
                }
                if (populationReply(result)) return true;
                // Case pode estacionar o fio depois da barreira deste quadro, antes mesmo da primeira consulta ao worker.
                if (match_->control && match_->control->busy() && match_->targets.teleportPending()) return false;
                if (animationAsked && result.value("command", "") == "animation") {
                    const auto npc = std::exchange(animationAsked, std::nullopt);
                    result.update(inspectNpcAnimation(match_ && match_->player && !menu.inTitle() &&
                                                      (!editor || editor->mode != Editor::Editing) ? &*match_->player : nullptr,
                                                      actors ? &*actors : nullptr, renderer.room().npcs, *npc));
                    return true;
                }
                return match_->control && match_->control->settle(result);
            };
        }
#endif
        if (opts.spot) {
            const Room& room = renderer.room();
            glm::dvec3 to{opts.spot->x,.5,opts.spot->y};
            if (const auto& grid = room.heightGrid) {
                const glm::dvec2 xz{to.x,to.z};
                grid->prefetch(xz);
                const auto deadline = SDL_GetTicks()+3000;
                while (grid->availability(xz) == HeightGrid::Availability::Pending && SDL_GetTicks() < deadline) SDL_Delay(1);
                if (const auto ground = grid->sample(xz)) to.y += ground->height;
            }
            const float yaw = glm::radians(opts.spot->z);
            if (const auto why = travelTo(to,{std::sin(yaw),0.f,std::cos(yaw)}); !why.empty())
                throw std::runtime_error("--inicio: "+why);
        }
        if (opts.resume) resumeSaved();
    }

    // --continuar: sem partida salva começa uma nova; uma recusada é avisada, e o arquivo fica como está.
    void resumeSaved() {
        std::error_code error;
        std::string problem;
        if (journey_) {
            if (journey_->stored() || !refused_.empty()) problem = loadJourney({});
        } else if (match_->game) {
            if (fs::exists(match_->game->file(),error)) match_->game->requestLoad(), settleCase();
        } else if (fs::exists(sessionFile(),error)) problem = loadFree();
        if (problem.empty()) return;
        std::fprintf(stderr,"%s\n",problem.c_str());
        match_->place.notice(problem,10.f);
    }

    void play() {
#ifdef VIGILIA_DEVELOPMENT
        const bool traceOrigin = std::getenv("VIGILIA_TRACE_REBASE") != nullptr;
#endif
        for (;;) {
            Frame frame{};
            switch (input(frame)) {
            case InputResult::Stop: return;
            case InputResult::Skip: continue;
            case InputResult::Ready: break;
            }
#ifdef VIGILIA_DEVELOPMENT
            const uint64_t startRevision = match_->camera.view.origin.revision();
            const uint64_t startTicks = traceOrigin ? SDL_GetTicksNS() : 0;
#endif
            simulate(frame);
            if (!compose(frame) || !present(frame)) return;
            if (frame.presented) progressiveTick();
#ifdef VIGILIA_DEVELOPMENT
            if (traceOrigin && match_->camera.view.origin.revision() != startRevision) {
                const glm::dvec3 g = match_->camera.view.origin.global();
                std::fprintf(stderr,"REBASE_FRAME revision=%llu x=%.9f z=%.9f ms=%.4f\n",
                    (unsigned long long)match_->camera.view.origin.revision(), g.x, g.z,
                    double(SDL_GetTicksNS() - startTicks) / 1e6);
            }
#endif
        }
    }
};


// Desistência durante a abertura do editor; não é falha.
struct OpeningStopped { bool reopenProjects; };

// Enquanto a cena carrega, só fechar e Esc respondem. Teclas e cliques dados na espera não chegam ao editor.
void watchOpening() {
    for (SDL_Event event; SDL_PollEvent(&event);) {
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) throw OpeningStopped{false};
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_ESCAPE)
            throw OpeningStopped{true};
        if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST) ImGui_ImplSDL3_ProcessEvent(&event);
    }
}

void run(SDL_Window* window, const Options& opts, const std::optional<GameSpec>& gameSpec, ipc::Socket channel,
         bool& reopenProjects, std::shared_ptr<GPU> gpu) {
    // Som e espécies de um jogo ficam ao lado do pacote do fundo.
    if (opts.packages) setPackagesDir(opts.packages);
    else if (gameSpec) setPackagesDir(gameSpec->bgPackage.parent_path());
    auto load = SDL_GetTicksNS();
    if (gameSpec) setGameName(gameSpec->name);
    if (opts.data) {
        const auto dir = fs::absolute(opts.data);
        fs::create_directories(dir);
        setDataDir(dir);
    }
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

    const auto artDir = packagesDir().parent_path() / "interface";
    const auto face = [&](const char* name, const char* fallback, float size) {
        const auto file = artDir / name;
        if (fs::is_regular_file(file)) {
            static constexpr ImWchar ranges[]{32,255,0x2010,0x2026,0x203a,0x203a,0x2190,0x2193,0x2212,0x2212,0};
            if (auto* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(file.string().c_str(),size,nullptr,ranges))
                return font;
        }
        return fs::exists(SDL_GetBasePath() / fs::path("../assets/Fonts") / fallback)
            ? skin::load(fallback,size) : ImGui::GetIO().FontDefault;
    };
    theme::serif = face("serif.ttf","DejaVuSerif.ttf",26.f);
    theme::display = face("serif.ttf","DejaVuSerif.ttf",66.f);
    theme::mono = face("mono.ttf","IBMPlexMono-Regular.ttf",18.f);

    // O elenco fica antes do editor: o Fallen do editor solta Actors::setFalls ao sair e precisa dele vivo.
    std::optional<Actors> actors;
    std::optional<Editor> session;
    if (channel) session.emplace(std::move(channel));
    Editor* editor = session ? &*session : nullptr;
    TitleMenu menu;
    if (editor) editor->fonts = editorFonts();
    else menu.setFonts(menuFonts());
    std::optional<OccurrenceSpec> occurrenceSpec;
    if (opts.occurrence) occurrenceSpec = OccurrenceSpec::load(opts.occurrence);
    const std::string initialPkg = gameSpec ? gameSpec->bgPackage.string()
                                            : opts.package ? std::string(opts.package) : std::string{};
    ipc::Socket progressive;
    if (opts.progressiveFd >= 0) {
        progressive = ipc::Socket::fromParent(opts.progressiveFd);
        progressive.nonblocking();
    }
    // Medição, captura, percursos e o teste do editor não têm campanha.
    std::shared_ptr<const CampaignSpec> campaign;
    if (!editor && !opts.capture && !opts.benchmark && !opts.rescue && opts.routeMode.empty())
        campaign = CampaignSpec::beside(progressive || initialPkg.empty() ? packagesDir() / "casa.vig" : fs::path(initialPkg));
    if (progressive && !campaign) throw std::runtime_error("A partida progressiva requer um manifesto de campanha.");
    if (campaign && occurrenceSpec && !campaign->find(occurrenceSpec->id)) campaign.reset();
    std::vector<fs::path> allSpecies;
    if (std::error_code ec; editor && fs::is_directory(packagesDir() / "especies", ec)) {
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
    if (!gpu) gpu = openGPU(window,opts.validation);
    Renderer renderer(window, std::move(gpu), readback, editor ? &editor->mesh : nullptr,
                      initialPkg.empty() ? nullptr : initialPkg.c_str(), actors ? &*actors : nullptr,
                      editor ? std::function<void()>(watchOpening) : nullptr);
    const auto illustration = [&](uint32_t slot, const char* name) -> ImTextureID {
        const auto file = artDir / name;
        if (!fs::is_regular_file(file)) return 0;
        using Surface = std::unique_ptr<SDL_Surface,decltype(&SDL_DestroySurface)>;
        Surface source(SDL_LoadPNG(file.string().c_str()),SDL_DestroySurface);
        if (!source) throw std::runtime_error(file.string()+": "+SDL_GetError());
        if (source->format != SDL_PIXELFORMAT_RGBA32)
            source.reset(SDL_ConvertSurface(source.get(),SDL_PIXELFORMAT_RGBA32));
        if (!source || source->pitch != source->w*4) throw std::runtime_error("Imagem inválida: "+file.string());
        return renderer.uploadFeedTexture(slot,source->w,source->h,static_cast<const uint8_t*>(source->pixels));
    };
    art::cover = gameSpec ? illustration(4,"cover.png") : 0;
    art::logo = gameSpec ? illustration(5,"logo.png") : 0;
    art::portrait = illustration(6,"portrait.png");
    art::devices = illustration(7,"devices.png");
    fs::path loadedPackage = progressive || initialPkg.empty()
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
        const Options chosen = ambient(opts,renderer.room());
        editor->preview = {chosen.period,chosen.sky};
        if (actors) editor->setActors(&*actors);
    }
    if (actors) actors->setGround([&](glm::vec3 p) { return tread(renderer.room(),p); });
    Replay replay(opts.routeMode,opts.routePath,renderer.room(),renderer.initial);
    Runtime runtime{window, opts, gameSpec, reopenProjects, prefDir, usePrefs, persisted, active,
                    actors, editor, menu, occurrenceSpec, campaign, renderer, loadedPackage, progressive, profile,
#ifdef VIGILIA_DEVELOPMENT
                    live,
#endif
                    replay};
    PlaySession sessionLoop(runtime, load);
    sessionLoop.play();
}
}
}

int main(int argc, char** argv) {
    SDL_Window* window = nullptr;
    int result = 0;
    bool reopenProjects = false;
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--benchmark-sectors") return venn::Sectors::benchmark(argv[2]);
#ifdef VIGILIA_DEVELOPMENT
        if (argc == 3 && std::string_view(argv[1]) == "--benchmark-driving") return venn::drivingBenchmark(argv[2]);
        if (argc == 2 && std::string_view(argv[1]) == "--intelligence-tool") return venn::diagnostics::intelligenceTool(std::cin, std::cout, VIGILIA_VERSION, BARAGGAN_BUILD);
#endif
        auto opts = venn::parse(argc, argv);
        if (opts.module) venn::openModule(opts.module);
        std::optional<venn::GameSpec> gameSpec;
        if (opts.game) gameSpec = venn::GameSpec::load(opts.game);
        // Sem tela, a janela só dá tamanho e eventos: não exige servidor gráfico nem superfície Vulkan.
        if (opts.headless) SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "offscreen", SDL_HINT_OVERRIDE);
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        const bool fixed = opts.capture || opts.benchmark || opts.routeMode == "scenario" || opts.rescue;
        const int winW = opts.width ? opts.width : fixed ? 1920 : 1280;
        const int winH = opts.height ? opts.height : fixed ? 1080 : 720;
        window = SDL_CreateWindow("Baraggan Engine " VIGILIA_VERSION, winW, winH,
                                  (opts.headless ? 0 : SDL_WINDOW_VULKAN) |
                                  (fixed ? SDL_WINDOW_BORDERLESS : SDL_WINDOW_RESIZABLE));
        if (!window) throw std::runtime_error(SDL_GetError());
        if (gameSpec) SDL_SetWindowTitle(window, gameSpec->name.c_str());
        venn::ipc::Socket channel;
        std::string editorPackage;
        std::shared_ptr<venn::GPU> gpu;
        if (opts.editorFd >= 0) {
            SDL_SetWindowTitle(window,"Baraggan Engine " VIGILIA_VERSION);
            SDL_SetWindowMinimumSize(window,960,580);
            channel = venn::ipc::Socket::fromParent(opts.editorFd);
            channel.nonblocking();
            std::fprintf(stderr,"[abertura] janela em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
            gpu = venn::openGPU(window,opts.validation);
            std::fprintf(stderr,"[abertura] dispositivo em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
            editorPackage = venn::awaitScene(window,channel,*gpu);
            if (editorPackage.empty()) throw venn::OpeningStopped{false};
            opts.package = editorPackage.c_str();
        }
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().FontDefault = venn::skin::load("NotoSans-Regular.ttf",16.f);
        venn::theme::apply(ImGui::GetStyle());
        if (!ImGui_ImplSDL3_InitForVulkan(window)) throw std::runtime_error(SDL_GetError());
        venn::run(window, opts, gameSpec, std::move(channel), reopenProjects, std::move(gpu));
    } catch (const venn::OpeningStopped& stop) {
        reopenProjects = stop.reopenProjects;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Baraggan Engine: %s\n", error.what());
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
