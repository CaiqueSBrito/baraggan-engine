#include "intelligence_tool.hpp"
#include "intelligence_stage.hpp"
#include "../blueprint/blueprint.hpp"
#include "../intelligence/intelligence.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace venn::diagnostics {

std::optional<std::uint64_t> intelligenceThreadCpuNs() noexcept;
std::optional<std::pair<std::uint64_t, std::uint64_t>> intelligenceAllocationCounters() noexcept;
nlohmann::json summarizeIntelligenceNs(std::vector<std::uint64_t>, std::uint64_t);
nlohmann::json measureIntelligenceDecisions(
    std::span<const std::pair<const intelligence::Profile*, intelligence::Input>>,
    std::uint32_t, std::uint32_t, std::uint32_t);

namespace {
using Clock = std::chrono::steady_clock;
using Counters = std::pair<std::uint64_t, std::uint64_t>;

struct AllocationWindow {
    bool valid = true;
    std::uint64_t calls{}, bytes{}, maxTick{}, tickCalls{};
    void add(const std::optional<Counters>& begin, const std::optional<Counters>& end) {
        if (!begin || !end || end->first < begin->first || end->second < begin->second) {
            valid = false;
            return;
        }
        const auto count = end->first - begin->first;
        calls += count;
        bytes += end->second - begin->second;
        tickCalls += count;
    }
    void finishTick() { maxTick = std::max(maxTick, tickCalls); tickCalls = 0; }
    nlohmann::json json() const {
        if (!valid) return nullptr;
        return {{"calls_total", calls}, {"requested_bytes_total", bytes}, {"calls_max_tick", maxTick}};
    }
};

struct TickMonitor {
    std::map<std::string_view, int, std::less<>> levels;
    bool measured = false, cpuValid = true;
    std::optional<std::uint64_t> cpuStart;
    std::optional<Counters> allocationStart;
    std::uint64_t tickCpu{}, evaluations{}, retries{}, decisions{}, observations{}, results{};
    AllocationWindow allocations;

    static void level(void* p, std::string_view id, std::uint8_t, std::uint8_t to) {
        auto& self = *static_cast<TickMonitor*>(p);
        const auto it = self.levels.find(id);
        if (it != self.levels.end()) it->second = to < 4 ? static_cast<int>(to) : -1;
    }
    static void observation(void* p, std::string_view, const intelligence::Observation&) {
        auto& self = *static_cast<TickMonitor*>(p);
        if (self.measured) ++self.observations;
    }
    static void decision(void* p, std::string_view, const intelligence::Profile&,
                         const intelligence::Decision&, std::optional<double>) {
        auto& self = *static_cast<TickMonitor*>(p);
        if (self.measured) ++self.decisions;
    }
    static void result(void* p, std::string_view, const intelligence::ControlTrace&) {
        auto& self = *static_cast<TickMonitor*>(p);
        if (self.measured) ++self.results;
    }
    static void evaluate(void* p, bool entering, std::string_view, const intelligence::Profile&,
                         const intelligence::Input&, bool selection) {
        auto& self = *static_cast<TickMonitor*>(p);
        if (!self.measured) return;
        if (entering) {
            self.allocationStart = intelligenceAllocationCounters();
            self.cpuStart = intelligenceThreadCpuNs();
        } else {
            const auto cpuEnd = intelligenceThreadCpuNs();
            const auto allocationEnd = intelligenceAllocationCounters();
            if (!self.cpuStart || !cpuEnd || *cpuEnd < *self.cpuStart) self.cpuValid = false;
            else self.tickCpu += *cpuEnd - *self.cpuStart;
            self.allocations.add(self.allocationStart, allocationEnd);
            ++self.evaluations;
            if (!selection) ++self.retries;
        }
    }
    intelligence::Monitor monitor() {
        intelligence::Monitor m{};
        m.context = this; m.level = level; m.observation = observation;
        m.result = result; m.evaluate = evaluate; m.decision = decision;
        return m;
    }
};

std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>> processMemory() {
#if defined(__linux__)
    std::ifstream in("/proc/self/status");
    std::optional<std::uint64_t> rss, peak;
    std::string line;
    while (std::getline(in, line)) {
        const bool isRss = line.starts_with("VmRSS:");
        const bool isPeak = line.starts_with("VmHWM:");
        if (!isRss && !isPeak) continue;
        const auto start = line.find_first_of("0123456789");
        if (start == std::string::npos) continue;
        try {
            const auto kib = std::stoull(line.substr(start));
            if (kib <= UINT64_MAX / 1024) (isRss ? rss : peak) = kib * 1024;
        } catch (const std::exception&) { }
    }
    return {rss, peak};
#else
    return {};
#endif
}

nlohmann::json optionalNumber(const std::optional<std::uint64_t>& value) {
    return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

nlohmann::json runArm(const nlohmann::json& scenario, std::shared_ptr<const intelligence::Package> package,
                      std::uint32_t population, std::uint32_t warmup, nlohmann::json& notes) {
    const bool active = static_cast<bool>(package);
    IntelligenceStage stage(scenario, std::move(package));
    const auto* machine = stage.machine();
    TickMonitor sink;
    std::size_t residents = 0, profiled = 0;
    if (machine) {
        residents = machine->npcs().size();
        for (const auto& npc : machine->npcs()) {
            sink.levels.emplace(npc.id, -1);
            if (machine->hasIntelligence(npc.id)) ++profiled;
        }
    }
    if ((active && profiled != population) || (!active && profiled != 0))
        throw std::invalid_argument("A população pedida difere da quantidade de NPCs com perfil na cena.");
    auto monitor = sink.monitor();
    if (machine) machine->monitorIntelligence(monitor);
    const auto ticks = scenario.at("ticks").get<std::uint32_t>();
    const auto measured = ticks - warmup;
    std::vector<std::uint64_t> wall, cpu, evaluator;
    wall.reserve(measured); cpu.reserve(measured); evaluator.reserve(measured);
    for (std::uint32_t i = 0; i < warmup; ++i) stage.step(i);
    sink.measured = true;
    bool cpuValid = true;
    sink.cpuValid = intelligenceThreadCpuNs().has_value();
    sink.allocations.valid = intelligenceAllocationCounters().has_value();
    AllocationWindow stageAllocations;
    for (std::uint32_t i = warmup; i < ticks; ++i) {
        sink.tickCpu = 0;
        const auto allocBegin = intelligenceAllocationCounters();
        const auto cpuBegin = intelligenceThreadCpuNs();
        const auto wallBegin = Clock::now();
        stage.step(i);
        const auto wallEnd = Clock::now();
        const auto cpuEnd = intelligenceThreadCpuNs();
        const auto allocEnd = intelligenceAllocationCounters();
        wall.push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(wallEnd - wallBegin).count()));
        if (!cpuBegin || !cpuEnd || *cpuEnd < *cpuBegin) cpuValid = false;
        else cpu.push_back(*cpuEnd - *cpuBegin);
        evaluator.push_back(sink.tickCpu);
        sink.allocations.finishTick();
        stageAllocations.add(allocBegin, allocEnd);
        stageAllocations.finishTick();
    }
    sink.measured = false;
    if (machine) machine->monitorIntelligence({});
    notes = stage.notes();
    std::array<std::uint64_t, 4> levels{};
    std::uint64_t unclassified = 0;
    for (const auto& [id, level] : sink.levels) {
        if (level < 0) ++unclassified;
        else ++levels[static_cast<std::size_t>(level)];
    }
    const auto memory = processMemory();
    const auto known = machine ? std::optional<std::uint64_t>(machine->intelligenceResidentLowerBound()) : std::nullopt;
    nlohmann::json perProfile = nullptr;
    if (known && profiled) perProfile = static_cast<double>(*known) / static_cast<double>(profiled);
    return {{"scope", "native_stage_tick_offline"}, {"resident_npcs", residents}, {"profiled_npcs", profiled},
            {"warmup_ticks", warmup}, {"measured_ticks", measured},
            {"wall_ns_per_tick", summarizeIntelligenceNs(std::move(wall), 1)},
            {"thread_cpu_ns_per_tick", cpuValid ? summarizeIntelligenceNs(std::move(cpu), 1) : nlohmann::json(nullptr)},
            {"evaluator_thread_cpu_ns_per_tick", sink.cpuValid ? summarizeIntelligenceNs(std::move(evaluator), 1) : nlohmann::json(nullptr)},
            {"evaluator_scope", "simulation_thread_around_decide"},
            {"evaluator_instrumentation", "up to two thread CPU timestamp reads per native decision"},
            {"evaluations", sink.evaluations}, {"retry_evaluations", sink.retries},
            {"decisions", sink.decisions}, {"observations", sink.observations}, {"results", sink.results},
            {"lod_end_counts", nlohmann::json::array({levels[0], levels[1], levels[2], levels[3], nullptr})},
            {"unclassified_residents", unclassified},
            {"allocator_coverage", stageAllocations.valid && sink.allocations.valid ? "linux_executable_operator_new_and_new_array_current_thread" : "not_measured"},
            {"allocator_excludes", "malloc, aligned and nothrow allocation, third-party allocators; requested bytes are not live memory"},
            {"allocations_per_evaluation_window", sink.allocations.json()},
            {"allocations_per_stage_tick_window", stageAllocations.json()},
            {"known_resident_bytes", optionalNumber(known)}, {"known_resident_bytes_per_profiled", perProfile},
            {"resident_coverage", "lower_bound_excluding_immutable_package_and_map_memory"},
            {"process_rss_bytes", optionalNumber(memory.first)}, {"process_peak_rss_bytes", optionalNumber(memory.second)},
            {"process_memory_scope", "whole_process"}};
}

struct Snapshot {
    const intelligence::Profile* profile{};
    intelligence::Input input{};
    std::vector<double> traits;
    std::vector<intelligence::Reason> reasons;
    static intelligence::Reason available(const void* context, const intelligence::Rule& rule) {
        const auto& self = *static_cast<const Snapshot*>(context);
        return self.reasons[static_cast<std::size_t>(&rule - self.profile->rules.data())];
    }
};

struct KernelCapture {
    std::map<std::string_view, bool, std::less<>> selected;
    std::vector<Snapshot> snapshots;
    Snapshot* current{};
    std::size_t limit{};
    static void evaluate(void* p, bool entering, std::string_view id, const intelligence::Profile& profile,
                         const intelligence::Input& input, bool selection) {
        auto& self = *static_cast<KernelCapture*>(p);
        if (!entering) { self.current = nullptr; return; }
        self.current = nullptr;
        if (!selection || self.snapshots.size() >= self.limit) return;
        const auto it = self.selected.find(id);
        if (it == self.selected.end() || it->second) return;
        it->second = true;
        self.snapshots.emplace_back();
        auto& snapshot = self.snapshots.back();
        snapshot.profile = &profile;
        snapshot.input = input;
        if (!input.traits.empty()) snapshot.traits.assign(input.traits.begin(), input.traits.end());
        snapshot.reasons.assign(profile.rules.size(), intelligence::Reason::Eligible);
        self.current = &snapshot;
    }
    static void rule(void* p, std::string_view, const intelligence::Profile&, bool selection,
                     const intelligence::RuleTrace& trace) {
        auto& self = *static_cast<KernelCapture*>(p);
        if (!selection || !self.current || self.current->input.takeover != intelligence::Reason::Eligible) return;
        auto reason = trace.reason;
        if (reason == intelligence::Reason::ConditionUnknown || reason == intelligence::Reason::ConditionFalse ||
            reason == intelligence::Reason::StateUnavailable) reason = intelligence::Reason::Eligible;
        self.current->reasons[trace.rule] = reason;
    }
};

std::pair<nlohmann::json, std::string_view> runKernel(const nlohmann::json& scenario,
                                                      std::shared_ptr<const intelligence::Package> package,
                                                      std::uint32_t population) {
    IntelligenceStage stage(scenario, std::move(package));
    const auto* machine = stage.machine();
    if (!machine) throw std::invalid_argument("A cena não tem NPC nem blueprint a medir.");
    KernelCapture capture;
    capture.limit = std::min<std::size_t>(population, 64);
    capture.snapshots.reserve(capture.limit);
    for (const auto& npc : machine->npcs())
        if (machine->hasIntelligence(npc.id)) capture.selected.emplace(npc.id, false);
    if (capture.selected.size() != population)
        throw std::invalid_argument("A população pedida difere da quantidade de NPCs com perfil na cena.");
    intelligence::Monitor monitor{};
    monitor.context = &capture; monitor.evaluate = KernelCapture::evaluate; monitor.rule = KernelCapture::rule;
    machine->monitorIntelligence(monitor);
    const auto ticks = scenario.at("ticks").get<std::uint32_t>();
    for (std::uint32_t i = 0; i < ticks && capture.snapshots.size() < capture.limit; ++i) stage.step(i);
    machine->monitorIntelligence({});
    if (capture.snapshots.empty()) return {nullptr, "no_native_selection_observed"};
    std::vector<std::pair<const intelligence::Profile*, intelligence::Input>> inputs;
    inputs.reserve(capture.snapshots.size());
    for (auto& snapshot : capture.snapshots) {
        snapshot.input.traits = snapshot.traits;
        snapshot.input.context = &snapshot;
        snapshot.input.available = Snapshot::available;
        inputs.emplace_back(snapshot.profile, snapshot.input);
    }
    return {measureIntelligenceDecisions(inputs, 4, 16, 9), "native_decide_with_pregated_availability"};
}
} // namespace

nlohmann::json measureIntelligenceScenario(const nlohmann::json& scenario,
                                          std::shared_ptr<const intelligence::Package> package,
                                          std::uint32_t population, std::uint32_t warmupTicks) {
    const auto ticks = scenario.at("ticks").get<std::uint32_t>();
    if (!package || population < 1 || population > 1000 || warmupTicks > 120 || warmupTicks >= ticks)
        throw std::invalid_argument("Medição pedida com população ou aquecimento fora da faixa.");
    nlohmann::json notes;
    auto baseline = runArm(scenario, nullptr, population, warmupTicks, notes);
    auto profiled = runArm(scenario, package, population, warmupTicks, notes);
    auto [kernel, coverage] = runKernel(scenario, std::move(package), population);
    return {{"format", 1}, {"ok", true}, {"scope", "native_intelligence"}, {"tick_hz", 60},
            {"population_requested", population}, {"baseline", std::move(baseline)},
            {"profiled", std::move(profiled)}, {"kernel", std::move(kernel)}, {"kernel_coverage", coverage},
            {"notes", std::move(notes)},
            {"worker_threads", 1}, {"hardware_threads", std::thread::hardware_concurrency()},
            {"renderer_initialized", false}, {"lod4_coverage", "not_measured"}, {"shared_heap_bytes", nullptr}};
}
} // namespace venn::diagnostics
