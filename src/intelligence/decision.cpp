#include "intelligence.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace venn::intelligence {

namespace {
Truth holds(Condition condition, const Rule& rule, const Input& input) {
    if (condition != Condition::ClockBetween || !input.minute || !rule.binding || !rule.binding->hours)
        return input.conditions[size_t(condition)];
    const auto [from, to] = *rule.binding->hours;
    const double now = *input.minute;
    const bool inside = from <= to ? now >= from && now < to : now >= from || now < to;
    return inside ? Truth::Yes : Truth::No;
}
}

Decision decide(const Profile& profile, const Input& input, Trace trace) {
    Decision best, current;
    int bestGoal = 0, bestPriority = 0, currentGoal = 0, currentPriority = 0;
    const auto traits = input.traits.empty() ? std::span<const double>(profile.traits) : input.traits;
    for (size_t i = 0; i < profile.rules.size(); ++i) {
        const Rule& rule = profile.rules[i];
        RuleTrace detail{i, Reason::Eligible, profile.objectives[rule.objective], rule.priority, 0, {}};
        if (input.takeover != Reason::Eligible) detail.reason = input.takeover;
        else if (!rule.binding) detail.reason = Reason::MissingBinding;
        else if (!input.available) detail.reason = Reason::CapabilityUnavailable;
        else detail.reason = input.available(input.context, rule);
        if (detail.reason == Reason::Eligible) {
            for (size_t j = 0; j < rule.conditions.count; ++j) {
                const Condition condition = profile.conditions[rule.conditions.start + j];
                const Truth value = holds(condition, rule, input);
                if (value != Truth::Yes) {
                    detail.reason = value == Truth::Unknown ? Reason::ConditionUnknown : Reason::ConditionFalse;
                    detail.condition = condition;
                    break;
                }
            }
        }
        if (detail.reason == Reason::Eligible) {
            if (!input.traits.empty() && input.traits.size() != profile.traits.size()) detail.reason = Reason::StateUnavailable;
            else for (size_t j = 0; j < rule.factors.count; ++j) {
                const double value = traits[profile.factors[rule.factors.start + j].trait];
                if (!std::isfinite(value) || value < -1 || value > 1) {
                    detail.reason = Reason::StateUnavailable;
                    break;
                }
            }
        }
        if (detail.reason == Reason::Eligible) {
            double sum = 0, weights = 0;
            for (size_t j = 0; j < rule.factors.count; ++j) {
                const Factor& factor = profile.factors[rule.factors.start + j];
                const double x = traits[factor.trait];
                const double contribution = factor.weight * (factor.curve == Curve::Quadratic ? x * std::abs(x) : x);
                sum += contribution;
                weights += std::abs(factor.weight);
                if (trace.factor) trace.factor(trace.context, i, factor.trait, contribution);
            }
            detail.score = std::clamp(sum / std::max(1.0, weights), -1.0, 1.0);
            if (input.current == i) {
                current = {i, detail.score, false}; currentGoal = detail.goalPriority; currentPriority = rule.priority;
            }
            if (!best.rule || detail.goalPriority > bestGoal ||
                (detail.goalPriority == bestGoal && (rule.priority > bestPriority ||
                 (rule.priority == bestPriority && (detail.score > best.score ||
                  (detail.score == best.score && rule.id < profile.rules[*best.rule].id)))))) {
                best = {i, detail.score, false}; bestGoal = detail.goalPriority; bestPriority = rule.priority;
            }
        }
        if (trace.rule) trace.rule(trace.context, detail);
    }
    if (current.rule && best.rule && current.rule != best.rule && currentGoal == bestGoal &&
        currentPriority == bestPriority) {
        const double edge = best.score - current.score;
        if (trace.advantage) trace.advantage(trace.context, edge);
        if (edge < switchMargin) {
            current.held = true;
            return current;
        }
    }
    return best;
}

uint64_t Execution::begin(size_t next) {
    if (phase == Phase::Running || serial == std::numeric_limits<uint64_t>::max()) return 0;
    ++serial; rule = next; phase = Phase::Running; return serial;
}
bool Execution::finish(uint64_t token, Phase result) {
    if (phase != Phase::Running || token == 0 || token != serial ||
        (result != Phase::Completed && result != Phase::Failed && result != Phase::Interrupted)) return false;
    phase = result; return true;
}

} // namespace venn::intelligence
