#include "../intelligence/intelligence.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <time.h>
#endif

namespace venn::diagnostics {

std::optional<std::uint64_t> intelligenceThreadCpuNs() noexcept {
#if defined(__linux__) && defined(CLOCK_THREAD_CPUTIME_ID)
    timespec value{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) == 0) {
        return static_cast<std::uint64_t>(value.tv_sec) * 1000000000ULL +
               static_cast<std::uint64_t>(value.tv_nsec);
    }
#endif
    return std::nullopt;
}

nlohmann::json summarizeIntelligenceNs(std::vector<std::uint64_t> samples, std::uint64_t divisor) {
    if (divisor == 0) throw std::invalid_argument("divisor must be positive");
    if (samples.empty()) return nullptr;

    std::sort(samples.begin(), samples.end());
    long double sum = 0;
    for (const auto sample : samples) sum += static_cast<long double>(sample);
    const auto count = samples.size();
    const long double median = count % 2 != 0
        ? static_cast<long double>(samples[count / 2])
        : (static_cast<long double>(samples[count / 2 - 1]) +
           static_cast<long double>(samples[count / 2])) / 2;
    const auto p95 = count - count / 20 - 1;
    const auto scale = static_cast<long double>(divisor);
    return {{"samples", count},
            {"mean", static_cast<double>(sum / count / scale)},
            {"median", static_cast<double>(median / scale)},
            {"p95", static_cast<double>(static_cast<long double>(samples[p95]) / scale)},
            {"max", static_cast<double>(static_cast<long double>(samples.back()) / scale)}};
}

nlohmann::json measureIntelligenceDecisions(
    std::span<const std::pair<const intelligence::Profile*, intelligence::Input>> inputs,
    std::uint32_t warmupRounds, std::uint32_t roundsPerSample, std::uint32_t samples) {
    if (inputs.empty() || inputs.size() > 1000 || warmupRounds > 120 ||
        roundsPerSample == 0 || roundsPerSample > 120 || samples == 0 || samples > 100) {
        throw std::invalid_argument("invalid measurement parameters");
    }
    for (const auto& [profile, input] : inputs) {
        if (!profile || !input.available) throw std::invalid_argument("invalid measurement input");
    }

    std::vector<std::uint64_t> wallSamples, cpuSamples;
    wallSamples.reserve(samples);
    cpuSamples.reserve(samples);
    std::uint64_t checksum = 0;
    const auto runRounds = [&](std::uint32_t rounds) {
        for (std::uint32_t round = 0; round < rounds; ++round) {
            for (const auto& [profile, input] : inputs) {
                const auto decision = intelligence::decide(*profile, input);
                const auto selected = decision.rule ? static_cast<std::uint64_t>(*decision.rule) + 1 : 0;
                checksum = (checksum * 1099511628211ULL) ^ selected;
                checksum = (checksum * 1099511628211ULL) ^ static_cast<std::uint64_t>(decision.held);
            }
        }
    };

    runRounds(warmupRounds);
    bool cpuAvailable = true;
    for (std::uint32_t sample = 0; sample < samples; ++sample) {
        const auto cpuStart = intelligenceThreadCpuNs();
        const auto wallStart = std::chrono::steady_clock::now();
        runRounds(roundsPerSample);
        const auto wallEnd = std::chrono::steady_clock::now();
        const auto cpuEnd = intelligenceThreadCpuNs();
        wallSamples.push_back(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(wallEnd - wallStart).count()));
        if (!cpuStart || !cpuEnd || *cpuEnd < *cpuStart) cpuAvailable = false;
        else cpuSamples.push_back(*cpuEnd - *cpuStart);
    }

    const auto callsPerSample = static_cast<std::uint64_t>(inputs.size()) * roundsPerSample;
    auto wall = summarizeIntelligenceNs(std::move(wallSamples), callsPerSample);
    nlohmann::json cpu = nullptr;
    if (cpuAvailable) cpu = summarizeIntelligenceNs(std::move(cpuSamples), callsPerSample);
    return {{"format", 1},
            {"profile_inputs", inputs.size()},
            {"warmup_rounds", warmupRounds},
            {"rounds_per_sample", roundsPerSample},
            {"samples", samples},
            {"calls_per_sample", callsPerSample},
            {"measured_calls", callsPerSample * samples},
            {"decision_checksum", checksum},
            {"wall_ns_per_decision", std::move(wall)},
            {"thread_cpu_ns_per_decision", std::move(cpu)},
            {"thread_cpu_coverage", cpuAvailable ? "current_thread" : "not_measured"}};
}

} // namespace venn::diagnostics
