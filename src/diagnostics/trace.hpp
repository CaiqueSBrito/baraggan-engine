#pragma once
#include "../physics/vehicle.hpp"
#include "../render/renderer.hpp"
#include <SDL3/SDL_timer.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace venn {

bool shadowTraceEnabled();
// Etapas de CPU de um quadro; a ordem é a das colunas do CSV.
enum class Slice {
    Structure, Colliders, Physics, Navigation, Behavior, Skinning, Geometry, Streaming, Encode, Submit,
    Fence, Acquire, Idle, Present, Feed, Screenshot, Audio, Interface, Game, Blueprint, Harness, Other, Count
};

// Tempos por quadro, gravados em CSV ao final. A cada instante só o trecho mais
// interno recebe tempo, então a soma das etapas é a duração do quadro.
class FrameTrace {
public:
    explicit FrameTrace(std::filesystem::path path);
    ~FrameTrace();
    FrameTrace(const FrameTrace&) = delete;
    FrameTrace& operator=(const FrameTrace&) = delete;
    // Troca o trecho corrente e devolve o anterior.
    Slice enter(Slice next) {
        const auto now = SDL_GetTicksNS();
        spent[size_t(slice)] += now-mark;
        mark = now;
        return std::exchange(slice,next);
    }
    void finish(uint64_t now, double ms, bool captured, bool measured, const Metrics& metrics);

    VehicleFrameMeasure* vehicleMeasure() { return vehicleDetail ? &vehicle : nullptr; }

    double cutMs{}; // Parte da etapa Structure gasta no recorte, informada pelo servidor.
    static inline FrameTrace* active = nullptr; // Só a thread principal; nulo não mede.

private:
    using Spent = std::array<uint64_t,size_t(Slice::Count)>;
    struct Row {
        Spent spent;
        double ms, cutMs;
        std::array<float,5> gpu;
        uint32_t frame, uploads, triangles;
        bool captured, measured, timed;
    };
    std::filesystem::path path;
    std::vector<Row> rows;
    struct GpuDetail {
        std::array<float,EffectCount> passes;
        ShadowTrace shadows;
    };
    std::vector<GpuDetail> detail;
    struct VehicleDetail {
        size_t row;
        VehicleFrameMeasure measure;
        uint64_t allocated, localUsage, localBudget;
        bool driverBudget;
    };
    std::vector<VehicleDetail> vehicles;
    VehicleFrameMeasure vehicle;
    const bool vehicleDetail;
    const bool gpuDetail = shadowTraceEnabled();
    Spent spent{};
    uint64_t mark;
    uint32_t uploads{};
    Slice slice = Slice::Other;
};

class Span {
public:
    explicit Span(Slice slice) : trace(FrameTrace::active) { if (trace) outer = trace->enter(slice); }
    ~Span() { if (trace) trace->enter(outer); }
    Span(const Span&) = delete;
    Span& operator=(const Span&) = delete;
private:
    FrameTrace* trace;
    Slice outer{};
};
}
