#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct SDL_Window;

namespace venn {
class Actors;
class Rubble;
struct Room;
struct EditMesh;
struct Resources;
struct View {
    glm::vec3 eye, forward;
    float exposure = 1.0f;
    bool lamp = true, flashlight = false, shadows = true;
    bool mains = true;
    bool indirect = true, ao = true, reflections = true, temporal = true, atmosphere = true;
    float bulbOffset = 0;
    glm::vec3 daylight{1,0,0}; // Pesos lineares: dia, entardecer, noite.
    double time = 0;
    float rain = 0, wetness = 0, lightning = 0;
    bool autoExposure = true;
    float zoom = 1;
    int debug = 0;
    uint32_t circuits = 0;
    const char* overlay = nullptr; // Caminho emprestado, válido durante o uso da vista.
    // Cosseno, seno, translação XZ por objeto, na ordem do bake.
    std::array<glm::vec4,32> motion{};
};

enum Effect { Sun, Streaming, Lamp, Beam, Probe, Materials, Glass, Lighting, Dust, Meter, Resolve, EffectCount };

struct Metrics {
    std::string adapter;
    uint32_t width{}, height{}, triangles{};
    uint32_t visibleTriangles{}, occluded{}, uploads{}, evictions{};
    double fenceMs{}, acquireMs{}, presentMs{};
    double cpuMs{}, gpuMs{};
    double shadowsMs{}, surfacesMs{}, lightingMs{}, resolveMs{};
    std::array<double,EffectCount> effects{};
    uint64_t allocated{}, localUsage{}, localBudget{};
    bool driverBudget{};
};

class Renderer {
public:
    Renderer(SDL_Window* window, bool validation, bool capture, EditMesh* edit = nullptr,
             const char* package = nullptr, const Actors* actors = nullptr);
    ~Renderer();
    View initial;
    Metrics metrics;
    const Room& room() const;
    Room& world();
    void dynamics(const Rubble* rubble);
    void fracture(const struct Breach& breach);
    bool loadPackage(const char* path);
    bool vsync() const;
    void setVSync(bool enabled);
    const char* unlockedMode() const; // Nulo se a superfície exigir FIFO.
    // Não medir quadros descartados ao recriar a swapchain.
    bool draw(const View& view, bool panel, const char* capturePath);
    void refreshMemory();
    void enableProfile();
    void resetWork();
    Resources resources() const;
#ifdef VIGILIA_DEVELOPMENT
    void reloadShaders();
    bool reloadScene();
#endif
private:
    struct State;
    std::unique_ptr<State> state;
};

struct Pose { glm::vec3 eye, forward; };
Pose cameraIn(const Renderer&, std::string_view room);
}
