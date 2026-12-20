#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>

struct SDL_Window;

namespace venn {
struct View {
    glm::vec3 eye, forward;
    float exposure = 1.0f;
    bool lamp = true, flashlight = false, shadows = true;
    bool indirect = true, ao = true, reflections = true, temporal = true, atmosphere = true;
    float bulbOffset = 0;
    glm::vec3 daylight{1,0,0}; // Pesos lineares: dia, entardecer, noite.
    double time = 0;
    float rain = 0, wetness = 0, lightning = 0;
    bool autoExposure = true;
};

struct Metrics {
    std::string adapter;
    uint32_t width{}, height{}, triangles{};
    double cpuMs{}, gpuMs{};
    double shadowsMs{}, surfacesMs{}, lightingMs{}, resolveMs{};
    uint64_t allocated{}, localUsage{}, localBudget{};
    bool driverBudget{};
};

class Renderer {
public:
    Renderer(SDL_Window* window, bool validation, bool capture);
    ~Renderer();
    View initial;
    Metrics metrics;
    bool vsync() const;
    void setVSync(bool enabled);
    const char* unlockedMode() const; // Nulo se a superfície exigir FIFO.
    // Não medir quadros descartados ao recriar a swapchain.
    bool draw(const View& view, bool panel, const char* capturePath);
    void refreshMemory();
private:
    struct State;
    std::unique_ptr<State> state;
};
}
