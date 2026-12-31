#pragma once

#include "intelligence.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace venn::intelligence {

struct Recollection {
    std::vector<std::string> path;
    double observed{}, learned{}, confidence{}, deadline{};
    bool believed{true};
};
struct IndividualMemory {
    std::map<std::string, Recollection, std::less<>> memories;
    std::map<std::string, double, std::less<>> trust;
};
struct MemoryState {
    double now{};
    std::map<std::string, IndividualMemory, std::less<>> individuals;
};

inline bool canWitness(const Package& package, const MemoryFact& fact, std::string_view who) {
    const auto* subject = package.subject(who);
    return subject && std::find(subject->facts.begin(), subject->facts.end(), fact.id) != subject->facts.end()
        && std::find(subject->voices.begin(), subject->voices.end(), fact.subject) != subject->voices.end();
}
inline bool canReport(const MemoryFact& fact, std::string_view from, std::string_view to) {
    return std::any_of(fact.reports.begin(), fact.reports.end(), [&](const auto& route) {
        return route.first == from && route.second == to;
    });
}
inline double deadline(const MemoryFact& fact, const Recollection& memory) {
    return memory.learned + fact.validity * (.5 + .5 * fact.importance) * (memory.path.size() == 1 ? 1. : .5);
}
inline bool active(const Recollection& memory, double now) { return now < memory.deadline; }

class Memory {
public:
    explicit Memory(const Package* package) : package_(package) {}
    const Package* package() const { return package_; }
    const MemoryState& state() const { return state_; }
    void adopt(MemoryState next) { state_ = std::move(next); }
    void advance(double seconds) {
        if (package_ && std::isfinite(seconds) && seconds > 0 && std::isfinite(state_.now + seconds))
            state_.now += seconds;
    }
    void observe(std::string_view who, const Observation& observation) {
        if (!package_ || observation.stimulus != Stimulus::Help || observation.sense != Sense::Hearing
            || observation.source.empty() || !std::isfinite(observation.confidence)
            || observation.confidence <= 0 || observation.confidence > 1) return;
        for (const auto& fact : package_->memoryFacts()) {
            if (fact.subject != observation.source || !canWitness(*package_, fact, who)) continue;
            Recollection memory{{std::string(who)}, state_.now, state_.now, observation.confidence, 0., true};
            memory.deadline = deadline(fact, memory);
            state_.individuals[std::string(who)].memories[fact.id] = std::move(memory);
        }
    }
    const Recollection* remember(std::string_view who, std::string_view fact) const {
        if (!package_) return nullptr;
        const auto individual = state_.individuals.find(who);
        if (individual == state_.individuals.end()) return nullptr;
        const auto memory = individual->second.memories.find(fact);
        if (memory == individual->second.memories.end()
            || !active(memory->second, state_.now)) return nullptr;
        return &memory->second;
    }
    double trust(std::string_view who, std::string_view peer) const {
        if (!package_) return 0;
        const auto individual = state_.individuals.find(who);
        if (individual == state_.individuals.end()) return 0;
        const auto relation = individual->second.trust.find(peer);
        return relation == individual->second.trust.end() ? 0 : relation->second;
    }
    bool inform(std::string_view from, std::string_view to, std::string_view fact) {
        if (!package_) return false;
        const auto* definition = package_->memoryFact(fact);
        if (!definition || !canReport(*definition, from, to) || remember(to, fact)) return false;
        const auto* source = remember(from, fact);
        if (!source || std::find(source->path.begin(), source->path.end(), to) != source->path.end()) return false;
        auto copy = *source;
        copy.path.emplace_back(to);
        copy.learned = state_.now;
        copy.deadline = deadline(*definition, copy);
        auto& recipient = state_.individuals[std::string(to)];
        recipient.trust[std::string(from)] = copy.confidence;
        recipient.memories[std::string(fact)] = std::move(copy);
        return true;
    }
    bool correct(std::string_view who, std::string_view fact, bool believed) {
        const auto* current = remember(who, fact);
        if (!current || current->path.size() <= 1) return false;
        state_.individuals.find(who)->second.memories.find(fact)->second.believed = believed;
        return true;
    }
    bool forget(std::string_view who, std::string_view fact) {
        if (!remember(who, fact)) return false;
        auto individual = state_.individuals.find(who);
        individual->second.memories.erase(individual->second.memories.find(fact));
        if (individual->second.memories.empty() && individual->second.trust.empty()) state_.individuals.erase(individual);
        return true;
    }
private:
    const Package* package_;
    MemoryState state_;
};

} // namespace venn::intelligence
