#pragma once

#include "../render/renderer.hpp"
#include <vector>

namespace venn {
class Exploration;
class Audio;

struct DrawCost {
    uint32_t layer, triangles, visible, shadows, probes;
    float projectedPixels;
};

struct Resources {
    std::vector<DrawCost> batches;
    std::vector<uint32_t> pages;
    uint32_t resident{}, capacity{}, vertexBytes{};
    uint64_t geometry{}, textures{}, thumbnails{}, panorama{}, indirect{}, shadows{}, probes{}, frames{};
    size_t rendererBytes{}, worldBytes{}, stagingBytes{};
    double packageMs{}, pipelinesMs{};
};

class Profile {
public:
    Profile(Renderer& renderer, const char* output, double startup);
    void begin(Renderer& renderer, const Exploration& player, const Audio& sound);
    void simulation(uint64_t camera, uint64_t physics, uint64_t audio, uint64_t end);
    void sample(double ms, const Metrics& metrics);
    void complete(Renderer& renderer, bool flashlight, const std::vector<double>& times, double elapsed, double low, double rss);
private:
    struct Sums {
        std::array<double,EffectCount> effects{};
        double camera{}, physics{}, audio{}, cpu{}, gpu{}, fence{}, acquire{}, present{}, worst{}, physicsMax{};
        uint64_t allocations{}, bytes{}, peakBytes{};
        uint32_t late{}, peakFrame{}, frames{}, uploads{}, evictions{};
        double peakFence{}, peakAcquire{}, peakPresent{};
    } sums;
    const char* output;
    double startup;
    size_t explorationBytes{}, audioBytes{};
};
}
