#include "renderer.hpp"
#include "audio.hpp"
#include "exploration.hpp"
#include "editor.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_vulkan.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace venn {
namespace {
constexpr const char* periods[] = {"Dia", "Entardecer", "Noite"};
constexpr const char* skies[] = {"Seco", "Chuva", "Tempestade"};
constexpr float intensity[] = {0.f, .62f, 1.f};

struct Options {
    bool benchmark{}, validation{}, panel = true, flashlight{};
    int period = 0, sky = 1;
    int editorFd = -1;
    double time = -1;
    const char* capture = nullptr;
};

Options parse(int argc, char** argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--benchmark") opts.benchmark = true;
        else if (arg == "--validation") opts.validation = true;
        else if (arg == "--no-hud") opts.panel = false;
        else if (arg == "--flashlight") opts.flashlight = true;
        else if (arg == "--editor-fd" && i+1 < argc) {
            std::string_view fd = argv[++i];
            auto end = fd.data()+fd.size();
            auto [ptr, ec] = std::from_chars(fd.data(),end,opts.editorFd);
            if (ec != std::errc{} || ptr != end || opts.editorFd < 0)
                throw std::runtime_error("Canal de edição inválido");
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
                                      "[--no-hud] [--flashlight] [--period day|dusk|night] "
                                      "[--weather dry|rain|storm] [--time segundos]");
    }
    if (opts.benchmark && (opts.capture || opts.flashlight))
        throw std::runtime_error("--benchmark já percorre os dois estados da lanterna e não grava PNG");
    if (opts.time >= 0 && !opts.capture) throw std::runtime_error("--time requer --capture");
    return opts;
}

// Um clarão isolado por célula de tempestade. A cauda azul dura mais que o ataque.
float discharge(double seconds) {
    constexpr double strikes[] = {3., 11.7, 24.1, 31.5};
    double cycle = std::fmod(seconds, 43.);
    for (double strike : strikes) {
        float age = float(cycle - strike);
        if (age >= 0 && age < 1.3f)
            return glm::smoothstep(0.f,.085f,age) * std::exp(-5.8f * std::max(0.f,age - .085f));
    }
    return 0;
}

struct Camera {
    View view;
    bool looking = false;
    int period, sky, destination;
    bool flashes = true;
    glm::vec3 origin{};
    float progress = 1;

    Camera(const View& initial, const Options& opts)
        : view(initial), period(opts.period), sky(opts.sky), destination(period) {
        view.daylight = glm::vec3(0);
        view.daylight[period] = 1;
        view.rain = view.wetness = intensity[sky];
        view.time = std::max(0.,opts.time);
        view.flashlight = opts.flashlight;
    }

    void advance(double seconds) {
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
        view.lightning = flashes && sky == 2 ? glm::smoothstep(.64f,1.f,view.rain) * discharge(view.time) : 0;
    }

    void event(SDL_Window* window, const SDL_Event& event, bool& panel, bool focused) {
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
            switch (event.key.scancode) {
            case SDL_SCANCODE_F1: panel = !panel; break;
            case SDL_SCANCODE_F: view.flashlight = !view.flashlight; break;
            case SDL_SCANCODE_L: view.lamp = !view.lamp; break;
            case SDL_SCANCODE_T: period = (period + 1) % 3; break;
            case SDL_SCANCODE_C: sky = (sky + 1) % 3; break;
            default: break;
            }
        }
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_RIGHT &&
            (!panel || !ImGui::GetIO().WantCaptureMouse)) looking = SDL_SetWindowRelativeMouseMode(window, true);
        if ((event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_RIGHT) ||
            event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            SDL_SetWindowRelativeMouseMode(window, false);
            looking = false;
        }
        if (looking && !focused && event.type == SDL_EVENT_MOUSE_MOTION) {
            const float yaw = std::atan2(view.forward.x, -view.forward.z) + .002f * event.motion.xrel;
            const float pitch = std::clamp(std::asin(view.forward.y) - .002f * event.motion.yrel, -1.55f, 1.55f);
            view.forward = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
        }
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
    int preset = 0, custom = 165;
    uint64_t interval = 0;

    void controls() {
        static constexpr const char* labels[] = {
            "Sem limite", "60 FPS", "90 FPS", "120 FPS", "144 FPS", "200 FPS", "Personalizado"
        };
        static constexpr int rates[] = {0, 60, 90, 120, 144, 200};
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
        if (changed) {
            const int fps = manual ? custom : rates[preset];
            interval = fps ? (SDL_NS_PER_SECOND + fps - 1) / fps : 0;
        }
    }

    uint64_t finish(uint64_t previous) const {
        const auto now = SDL_GetTicksNS();
        const auto elapsed = now - previous;
        // A apresentação já pode ter consumido parte ou todo o intervalo.
        if (elapsed >= interval) return now;
        SDL_DelayPrecise(interval - elapsed);
        return SDL_GetTicksNS();
    }
};

void panel(Renderer& renderer, FrameLimit& limit, Camera& camera, const Monitor& stats) {
    const auto& m = renderer.metrics;
    auto& view = camera.view;
    ImGui::SetNextWindowSizeConstraints({0,0}, {FLT_MAX, ImGui::GetIO().DisplaySize.y - 36.f});
    ImGui::SetNextWindowPos({18, 18}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(.91f);
    ImGui::Begin("VIGÍLIA  /  ENGINE " VIGILIA_VERSION, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);
    const auto* zone = renderer.room().zone(view.eye);
    ImGui::TextColored({.94f,.75f,.48f,1}, "CASA DOS VENN    /    %s", zone ? zone->name : "Exterior");
    ImGui::Text("%s", m.adapter.c_str());
    ImGui::Text("%u x %u    %u / %u triângulos", m.width, m.height, m.visibleTriangles, m.triangles);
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
    if (ImGui::Checkbox("VSync", &vsync)) renderer.setVSync(vsync);
    ImGui::EndDisabled();
    ImGui::SameLine(185);
    ImGui::TextDisabled("%s", !unlocked ? "FIFO obrigatório" : vsync ? "FIFO" : unlocked);
    limit.controls();
    ImGui::Separator();
    ImGui::SetNextItemWidth(165);
    ImGui::Combo("Período  [T]", &camera.period, periods, IM_ARRAYSIZE(periods));
    ImGui::SetNextItemWidth(165);
    ImGui::Combo("Clima  [C]", &camera.sky, skies, IM_ARRAYSIZE(skies));
    if (camera.sky == 2) ImGui::Checkbox("Relâmpagos", &camera.flashes);
    ImGui::Checkbox("Abajur  [L]", &view.lamp);
    ImGui::SameLine(195);
    ImGui::Checkbox("Lanterna  [F]", &view.flashlight);
    ImGui::BeginDisabled(!view.lamp);
    ImGui::SetNextItemWidth(165);
    ImGui::SliderFloat("Altura da lâmpada", &view.bulbOffset, -.10f, .14f, "%+.2f m", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
    ImGui::Checkbox("Adaptação ocular", &view.autoExposure);
    ImGui::SetNextItemWidth(165);
    ImGui::SliderFloat(view.autoExposure ? "Compensação" : "Exposição", &view.exposure, .15f, 3.f, "%.2fx",
                       ImGuiSliderFlags_AlwaysClamp);
    ImGui::Separator();
    ImGui::Checkbox("Sombras", &view.shadows);
    ImGui::SameLine(195);
    ImGui::Checkbox("Luz indireta", &view.indirect);
    ImGui::Checkbox("Reflexos", &view.reflections);
    ImGui::SameLine(195);
    ImGui::Checkbox("Oclusão", &view.ao);
    ImGui::Checkbox("Atmosfera", &view.atmosphere);
    ImGui::SameLine(195);
    ImGui::Checkbox("TAA", &view.temporal);
    ImGui::Separator();
    ImGui::TextDisabled("WASD andar   Shift correr   Ctrl agachar");
    ImGui::TextDisabled("Mouse direito olhar   E usar   G mover");
    ImGui::TextDisabled("R restaurar   F1 painel   Esc sair");
    ImGui::End();
}

bool interface(Renderer& renderer, FrameLimit& limit, Camera& camera, const Monitor& stats,
               bool show, const Exploration* player, Editor* editor) {
    const char* action = player ? player->action() : nullptr;
    if (!show && !action && !editor) return false;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    if (editor) editor->draw(camera.view);
    else if (show) panel(renderer,limit,camera,stats);
    if (action && (!editor || editor->mode == Editor::Playing)) {
        auto size = ImGui::GetIO().DisplaySize;
        if (!player->inspecting()) {
            auto* draw = ImGui::GetBackgroundDrawList();
            ImVec2 center(size.x*.5f,size.y*.5f);
            draw->AddCircleFilled(center,3.5f,IM_COL32(8,16,23,200));
            draw->AddCircleFilled(center,2.f,IM_COL32(243,189,121,255));
        }
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.92f}, ImGuiCond_Always, {.5f,1.f});
        ImGui::SetNextWindowBgAlpha(.93f);
        ImGui::Begin("##ação",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
        if (auto note = player->observation()) {
            ImGui::PushTextWrapPos(std::min(480.f,size.x*.7f));
            ImGui::TextUnformatted(note);
            ImGui::PopTextWrapPos();
        }
        ImGui::TextColored({.95f,.74f,.47f,1},"%s",action);
        ImGui::End();
    }
    ImGui::Render();
    return true;
}

struct Benchmark {
    std::vector<double> times;
    uint32_t warmup = 120;
    double elapsed = 0, cpu = 0, gpu = 0;
    double shadows = 0, surfaces = 0, lighting = 0, resolve = 0;
    double worstFrame = 0, fence = 0, acquire = 0, present = 0;
    uint32_t late = 0;
    bool sample(double ms, const Metrics& m, bool& flashlight) {
        if (m.width != 1920 || m.height != 1080) throw std::runtime_error("Benchmark requer 1920x1080 reais");
        if (warmup) { --warmup; return false; }
        times.push_back(ms);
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
        std::printf("Casa 1920x1080 | lanterna %s | %zu quadros em %.3f s | %.1f FPS | 1%% low %.1f FPS | "
                    "p50 %.2f ms | p95 %.2f ms | p99 %.2f ms | máximo %.2f ms | CPU envio médio %.2f ms | "
                    "GPU média %.2f ms (sombras %.3f, materiais %.3f, luz %.3f, saída %.3f) | VMA local %.1f MiB",
                    flashlight ? "on" : "off", n, elapsed / 1000., n * 1000. / elapsed, onePercentLow(times),
                    times[(n-1)/2], times[(95*n-1)/100], times[(99*n-1)/100], times.back(),
                    cpu/n, gpu/n, shadows/n, surfaces/n, lighting/n, resolve/n, m.allocated / 1048576.);
        std::printf(" | acima de 16,67 ms: %u | no pior quadro: cerca %.2f, aquisição %.2f, apresentação %.2f ms",
                    late, fence, acquire, present);
        if (auto rss = residentMiB(); rss > 0) std::printf(" | RAM RSS %.1f MiB", rss);
        std::putchar('\n');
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

void run(SDL_Window* window, const Options& opts) {
    auto load = SDL_GetTicksNS();
    std::optional<Editor> session;
    if (opts.editorFd >= 0) session.emplace(opts.editorFd);
    Editor* editor = session ? &*session : nullptr;
    Renderer renderer(window, opts.validation, opts.capture != nullptr, editor ? &editor->mesh : nullptr);
    if (editor) editor->open();
    Camera camera(renderer.initial, opts);
    std::optional<Camera> workbench;
    const auto& m = renderer.metrics;
    std::printf("%s | %u triângulos | %s | %s | início Vulkan + cena %.0f ms\n", m.adapter.c_str(), m.triangles,
                periods[opts.period], skies[opts.sky], (SDL_GetTicksNS() - load)*1e-6);
    bool show = opts.panel && !opts.benchmark;
    std::optional<Exploration> player;
    std::optional<Audio> audio;
    if (!editor && !opts.benchmark && !opts.capture) {
        player.emplace(renderer.room(),camera.view);
        audio.emplace();
    }
    Benchmark benchmark;
    Monitor monitor;
    FrameLimit limit;
    if (opts.benchmark) benchmark.times.reserve(16384);
    else monitor.times.reserve(512);
    uint64_t previous = SDL_GetTicksNS();
    double dtMs = 0;
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (editor || show) ImGui_ImplSDL3_ProcessEvent(&event);
            if ((editor || show) && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode != SDL_SCANCODE_F1 &&
                ImGui::GetIO().WantCaptureKeyboard) continue;
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (!editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE)) {
                if (opts.capture || opts.benchmark) throw std::runtime_error("Execução interrompida");
                if (editor) {
                    editor->closing = true;
                    continue;
                }
                return;
            }
            if (editor && editor->mode != Editor::Playing) {
                if (editor->mode == Editor::Editing && event.type != SDL_EVENT_KEY_DOWN)
                    camera.event(window,event,show,false);
                continue;
            }
            if (!player) continue;
            if (editor && event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F1) continue;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                if (event.key.scancode == SDL_SCANCODE_R) {
                    SDL_SetWindowRelativeMouseMode(window,false);
                    camera = Camera(renderer.initial,opts);
                    player.emplace(renderer.room(),camera.view);
                    audio->reset();
                }
                if (event.key.scancode == SDL_SCANCODE_E) player->interact();
            }
            if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) audio->reset();
            camera.event(window,event,show,player->focused());
        }
        auto flags = SDL_GetWindowFlags(window);
        if (flags & SDL_WINDOW_MINIMIZED) {
            if (audio) audio->update(camera.view.eye,camera.view.forward,0,false,true);
            SDL_WaitEventTimeout(nullptr, 100);
            previous = SDL_GetTicksNS();
            dtMs = 0;
            continue;
        }
        const double dt = opts.capture ? 0. : std::min(.1,dtMs * .001);
        const bool lit = camera.view.lightning > 0;
        const bool running = !editor || editor->mode == Editor::Playing;
        if (running) camera.advance(dt);
        if (player && running) {
            bool muted = !(flags & SDL_WINDOW_INPUT_FOCUS);
            bool control = !muted && (!show || !ImGui::GetIO().WantCaptureKeyboard);
            player->advance(camera.view,control ? movement() : Movement{},float(dt),*audio);
            const auto& v = camera.view;
            audio->update(v.eye,v.forward,v.rain,!lit && v.lightning > 0,muted);
        }
        auto previousMode = editor ? editor->mode : Editor::Playing;
        bool overlay = interface(renderer,limit,camera,monitor,show,
                                 player && (opts.panel || show) ? &*player : nullptr,editor);
        if (editor) {
            if (editor->quit) return;
            if (previousMode != editor->mode && camera.looking) {
                SDL_SetWindowRelativeMouseMode(window,false);
                camera.looking = false;
            }
            if (editor->mode == Editor::Editing && player) {
                player.reset();
                audio.reset();
                camera = *workbench;
                workbench.reset();
            } else if (editor->mode == Editor::Playing && !player) {
                workbench = camera;
                camera = Camera(renderer.initial,opts);
                player.emplace(renderer.room(),camera.view);
                audio.emplace();
            } else if (editor->mode == Editor::Paused) {
                audio->update(camera.view.eye,camera.view.forward,0,false,true);
            }
        }
        const char* capture = monitor.fps > 0 ? opts.capture : nullptr;
        if (!renderer.draw(camera.view, overlay, capture)) {
            dtMs = 0;
            continue;
        }
        if (capture) {
            std::printf("Captura: %s | CPU envio %.2f ms | GPU %.2f ms\n", capture, m.cpuMs, m.gpuMs);
            return;
        }
        const auto now = limit.finish(previous);
        dtMs = (now - previous) * 1e-6;
        previous = now;
        if (opts.benchmark) {
            if (benchmark.sample(dtMs, m, camera.view.flashlight)) return;
        } else if ((!editor && show) || opts.capture) monitor.sample(dtMs, renderer);
    }
}
}
}

int main(int argc, char** argv) {
    SDL_Window* window = nullptr;
    int result = 0;
    try {
        const auto opts = venn::parse(argc, argv);
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        bool fixed = opts.capture || opts.benchmark;
        window = SDL_CreateWindow("VIGÍLIA Engine " VIGILIA_VERSION " | Casa dos Venn", fixed ? 1920 : 1280, fixed ? 1080 : 720,
                                  SDL_WINDOW_VULKAN | (fixed ? SDL_WINDOW_BORDERLESS : SDL_WINDOW_RESIZABLE));
        if (!window) throw std::runtime_error(SDL_GetError());
        if (opts.editorFd >= 0) {
            SDL_SetWindowTitle(window,"VIGÍLIA Engine " VIGILIA_VERSION " | Editor 3D");
            SDL_SetWindowMinimumSize(window,960,580);
        }
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImFontConfig font;
        font.SizePixels = 16.f;
        ImGui::GetIO().Fonts->AddFontDefault(&font);
        auto& style = ImGui::GetStyle();
        style.WindowPadding = {16,12};
        style.ItemSpacing = {8,5};
        auto& colors = style.Colors;
        colors[ImGuiCol_WindowBg] = {.03f,.06f,.09f,1};
        colors[ImGuiCol_TitleBg] = colors[ImGuiCol_TitleBgActive] = {.13f,.18f,.2f,1};
        colors[ImGuiCol_Text] = {.91f,.88f,.79f,1};
        colors[ImGuiCol_TextDisabled] = {.73f,.74f,.68f,1};
        colors[ImGuiCol_FrameBg] = {.18f,.25f,.27f,1};
        colors[ImGuiCol_FrameBgHovered] = {.27f,.36f,.38f,1};
        colors[ImGuiCol_FrameBgActive] = {.4f,.27f,.19f,1};
        colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SliderGrab] = {.95f,.74f,.47f,1};
        colors[ImGuiCol_SliderGrabActive] = colors[ImGuiCol_Text];
        if (!ImGui_ImplSDL3_InitForVulkan(window)) throw std::runtime_error(SDL_GetError());
        venn::run(window, opts);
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
    return result;
}
