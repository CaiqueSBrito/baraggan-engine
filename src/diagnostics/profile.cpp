#include "profile.hpp"
#include "../audio/audio.hpp"
#include "../gameplay/exploration.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <optional>
#include <utility>

#if defined(VIGILIA_DEVELOPMENT) && !defined(_WIN32)
namespace {
struct Allocations {
    uint64_t calls{}, bytes{};
    void count(size_t size) { ++calls; bytes += size; }
};
thread_local Allocations allocations;
}
extern "C" void* __real__Znwm(size_t);
extern "C" void* __real__Znam(size_t);
extern "C" void* __wrap__Znwm(size_t size) {
    auto p = __real__Znwm(size);
    allocations.count(size);
    return p;
}
extern "C" void* __wrap__Znam(size_t size) {
    auto p = __real__Znam(size);
    allocations.count(size);
    return p;
}
#endif

namespace venn::diagnostics {
std::optional<std::pair<std::uint64_t, std::uint64_t>> intelligenceAllocationCounters() noexcept {
#if defined(VIGILIA_DEVELOPMENT) && !defined(_WIN32)
    return std::pair{allocations.calls, allocations.bytes};
#else
    return std::nullopt;
#endif
}
}

namespace venn {
Profile::Profile(Renderer& renderer, const char* output, double startup) : output(output), startup(startup) {
    renderer.enableProfile();
}

void Profile::begin(Renderer& renderer, const Exploration& player, const Audio& sound) {
    renderer.resetWork();
    explorationBytes = player.storageBytes();
    audioBytes = sound.ownedBytes();
    sums = {};
    sums.uploads = renderer.metrics.uploads;
    sums.evictions = renderer.metrics.evictions;
#if defined(VIGILIA_DEVELOPMENT) && !defined(_WIN32)
    allocations = {};
#endif
}

void Profile::simulation(uint64_t camera, uint64_t physics, uint64_t audio, uint64_t end) {
    sums.camera += (physics-camera)*1e-6;
    double ms = (audio-physics)*1e-6;
    sums.physics += ms;
    sums.physicsMax = std::max(sums.physicsMax,ms);
    sums.audio += (end-audio)*1e-6;
}

void Profile::sample(double ms, const Metrics& m) {
    ++sums.frames;
    for (int i = 0; i < EffectCount; ++i) sums.effects[i] += m.effects[i];
    sums.cpu += m.cpuMs;
    sums.gpu += m.gpuMs;
    sums.fence += m.fenceMs;
    sums.acquire += m.acquireMs;
    sums.present += m.presentMs;
    if (ms > 1000./60.) ++sums.late;
    if (ms > sums.worst) {
        sums.worst = ms;
        sums.peakFrame = sums.frames;
        sums.peakFence = m.fenceMs;
        sums.peakAcquire = m.acquireMs;
        sums.peakPresent = m.presentMs;
    }
#if defined(VIGILIA_DEVELOPMENT) && !defined(_WIN32)
    sums.allocations += allocations.calls;
    sums.bytes += allocations.bytes;
    sums.peakBytes = std::max(sums.peakBytes,allocations.bytes);
    allocations = {};
#endif
}

void Profile::complete(Renderer& renderer, bool flashlight, const std::vector<double>& times,
                       double elapsed, double low, double rss) {
    using json = nlohmann::json;
    renderer.refreshMemory();
    const auto& m = renderer.metrics;
    const auto& room = renderer.room();
    auto r = renderer.resources();
    const size_t n = times.size();
    constexpr const char* names[] = {"characters", "sectors", "sun", "streaming", "main_lamp", "lamp", "beam", "probe", "materials", "glass",
                                     "fog", "reflections", "lighting", "dust", "meter", "defocus", "bloom", "resolve"};
    static_assert(std::size(names) == EffectCount);
    json effects;
    for (int i = 0; i < EffectCount; ++i) effects[names[i]] = sums.effects[i]/n;
    json counters;
#if defined(VIGILIA_DEVELOPMENT) && !defined(_WIN32)
    counters = {{"calls",sums.allocations},{"bytes",sums.bytes},{"max_bytes_frame",sums.peakBytes}};
#endif
    json run = {
        {"version",VIGILIA_VERSION},{"adapter",m.adapter},{"width",m.width},{"height",m.height},
        {"inner_width",m.innerWidth},{"inner_height",m.innerHeight},
        {"present_mode",renderer.vsync() ? "FIFO" : renderer.unlockedMode()},
        {"flashlight",flashlight},{"frames",n},{"fps",1000.*n/elapsed},{"low",low},{"gpu_ms",sums.gpu/n},
        {"vram_mib",m.allocated/1048576.},{"rss_mib",rss},{"effects_ms",std::move(effects)},
        {"loading_ms",{{"startup",startup},{"package_and_upload",r.packageMs},{"pipelines",r.pipelinesMs}}},
        {"cpu_ms",{{"camera",sums.camera/n},{"exploration",sums.physics/n},{"audio_update",sums.audio/n},
                   {"encode_submit",sums.cpu/n},{"fence",sums.fence/n},{"acquire",sums.acquire/n},{"present",sums.present/n}}},
        {"physics",{{"bodies",room.bodies.size()},{"doors",room.doors},{"exploration_ms",sums.physics/n},
                    {"max_exploration_ms",sums.physicsMax}}},
        {"pointers_new_main",std::move(counters)},
        {"timing",{{"p50_ms",times[(n-1)/2]},{"p95_ms",times[(95*n-1)/100]},{"p99_ms",times[(99*n-1)/100]},
                   {"max_ms",sums.worst},{"frame",sums.peakFrame},{"over_60hz",sums.late},
                   {"peak_wait_ms",{{"fence",sums.peakFence},{"acquire",sums.peakAcquire},{"present",sums.peakPresent}}}}},
        {"ram_owned_bytes",{{"renderer",r.rendererBytes},{"room",r.worldBytes},{"exploration",explorationBytes},
                            {"audio",audioBytes},{"stream_staging_mapped",r.stagingBytes}}},
        {"vma_bytes",{{"geometry",r.geometry},{"textures",r.textures},{"thumbnails",r.thumbnails},
                      {"panorama",r.panorama},{"indirect",r.indirect},{"shadows",r.shadows},
                      {"probes",r.probes},{"frames",r.frames}}},
        {"stream",{{"uploads",m.uploads-sums.uploads},{"evictions",m.evictions-sums.evictions},
                   {"pages",r.pages},{"resident",r.resident},{"capacity",r.capacity}}},
        {"vertex_bytes",r.vertexBytes}
    };
    std::ofstream out(output, flashlight ? std::ios::app : std::ios::trunc);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << run << '\n';
    // Registros contíguos: não construir uma árvore JSON por lote no processo medido.
    for (const auto& b : r.batches)
        out << b.layer << ' ' << b.triangles << ' ' << b.visible << ' ' << b.shadows << ' ' << b.probes << ' ' << b.projectedPixels << '\n';
    out.close();
}
}
