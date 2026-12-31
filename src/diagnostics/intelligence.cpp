#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace venn::diagnostics {
namespace {
using Json = nlohmann::json;

[[noreturn]] void invalid(std::string_view path) {
    throw std::invalid_argument("Inteligência: " + std::string(path));
}

void object(const Json& value, std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional, std::string_view path) {
    if (!value.is_object()) invalid(path);
    for (auto key : required)
        if (!value.contains(std::string(key))) invalid(std::string(path) + "." + std::string(key));
    for (auto it = value.begin(); it != value.end(); ++it) {
        bool known = false;
        for (auto key : required) known |= it.key() == key;
        for (auto key : optional) known |= it.key() == key;
        if (!known) invalid(path);
    }
}

void text(std::string_view value, size_t limit, std::string_view path) {
    if (value.empty() || value.size() > limit || value.find('\0') != std::string_view::npos) invalid(path);
}
void text(const Json& value, size_t limit, std::string_view path) {
    if (!value.is_string()) invalid(path);
    text(std::string_view(value.get_ref<const std::string&>()), limit, path);
}
void nullableText(const Json& value, std::string_view path) {
    if (!value.is_null()) text(value, 128, path);
}

uint64_t unsignedInteger(const Json& value, uint64_t maximum, std::string_view path) {
    uint64_t result;
    if (value.is_number_unsigned()) result = value.get<uint64_t>();
    else if (value.is_number_integer()) {
        const auto signedValue = value.get<int64_t>();
        if (signedValue < 0) invalid(path);
        result = static_cast<uint64_t>(signedValue);
    } else invalid(path);
    if (result > maximum) invalid(path);
    return result;
}
void signed32(const Json& value, std::string_view path) {
    if (value.is_number_unsigned()) {
        if (value.get<uint64_t>() > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) invalid(path);
    } else if (value.is_number_integer()) {
        const auto number = value.get<int64_t>();
        if (number < std::numeric_limits<int32_t>::min() || number > std::numeric_limits<int32_t>::max()) invalid(path);
    } else invalid(path);
}
double number(const Json& value, double minimum, double maximum, std::string_view path) {
    if (!value.is_number()) invalid(path);
    const double result = value.get<double>();
    if (!std::isfinite(result) || result < minimum || result > maximum) invalid(path);
    return result;
}
void boolean(const Json& value, std::string_view path) {
    if (!value.is_boolean()) invalid(path);
}
void vector(const Json& value, size_t size, bool direction, double minimum, double maximum, std::string_view path) {
    if (!value.is_array() || value.size() != size) invalid(path);
    bool nonzero = false;
    for (const auto& component : value) nonzero |= number(component, minimum, maximum, path) != 0;
    if (direction && !nonzero) invalid(path);
}
void point(const Json& value, bool direction, std::string_view path) {
    vector(value, 3, direction, -std::numeric_limits<double>::max(), std::numeric_limits<double>::max(), path);
}
void choice(const Json& value, std::initializer_list<std::string_view> choices, std::string_view path) {
    text(value, 128, path);
    const auto& str = value.get_ref<const std::string&>();
    for (auto item : choices) if (str == item) return;
    invalid(path);
}

void validateData(const Json& data, const std::string& kind) {
    constexpr auto max = std::numeric_limits<double>::max();
    constexpr auto u32 = std::numeric_limits<uint32_t>::max();
    constexpr auto u64 = std::numeric_limits<uint64_t>::max();
    if (kind == "observation") {
        object(data, {"stimulus", "sense", "at", "confidence", "point", "source"}, {}, "entries[].data");
        choice(data["stimulus"], {"noise", "help", "presence"}, "entries[].data.stimulus");
        choice(data["sense"], {"hearing", "sight"}, "entries[].data.sense");
        number(data["at"], 0, max, "entries[].data.at");
        number(data["confidence"], 0, 1, "entries[].data.confidence");
        point(data["point"], false, "entries[].data.point");
        nullableText(data["source"], "entries[].data.source");
        if (data["stimulus"] == "noise" && !data["source"].is_null()) invalid("entries[].data.source");
    } else if (kind == "rule") {
        object(data, {"pass", "rule", "reason", "goal_priority", "rule_priority", "score", "condition"}, {}, "entries[].data");
        choice(data["pass"], {"eligibility", "selection"}, "entries[].data.pass");
        text(data["rule"], 128, "entries[].data.rule");
        text(data["reason"], 128, "entries[].data.reason");
        signed32(data["goal_priority"], "entries[].data.goal_priority");
        signed32(data["rule_priority"], "entries[].data.rule_priority");
        number(data["score"], -1, 1, "entries[].data.score");
        nullableText(data["condition"], "entries[].data.condition");
    } else if (kind == "factor") {
        object(data, {"pass", "rule", "trait", "contribution"}, {}, "entries[].data");
        choice(data["pass"], {"eligibility", "selection"}, "entries[].data.pass");
        text(data["rule"], 128, "entries[].data.rule");
        unsignedInteger(data["trait"], u32, "entries[].data.trait");
        number(data["contribution"], -max, max, "entries[].data.contribution");
    } else if (kind == "decision") {
        object(data, {"rule", "score", "held", "margin", "advantage"}, {}, "entries[].data");
        nullableText(data["rule"], "entries[].data.rule");
        number(data["score"], -1, 1, "entries[].data.score");
        boolean(data["held"], "entries[].data.held");
        number(data["margin"], 0, 1, "entries[].data.margin");
        if (!data["advantage"].is_null()) number(data["advantage"], -2, 2, "entries[].data.advantage");
    } else if (kind == "controller") {
        object(data, {"rule", "controller", "serial", "phase", "reason", "destination"}, {}, "entries[].data");
        nullableText(data["rule"], "entries[].data.rule");
        text(data["controller"], 128, "entries[].data.controller");
        unsignedInteger(data["serial"], u64, "entries[].data.serial");
        text(data["phase"], 128, "entries[].data.phase");
        text(data["reason"], 128, "entries[].data.reason");
        if (!data["destination"].is_null()) point(data["destination"], false, "entries[].data.destination");
    } else if (kind == "result") {
        object(data, {"rule", "serial", "phase", "reason"}, {}, "entries[].data");
        text(data["rule"], 128, "entries[].data.rule");
        unsignedInteger(data["serial"], u64, "entries[].data.serial");
        text(data["phase"], 128, "entries[].data.phase");
        text(data["reason"], 128, "entries[].data.reason");
    } else if (kind == "lod") {
        object(data, {"from", "to"}, {}, "entries[].data");
        unsignedInteger(data["from"], 4, "entries[].data.from");
        unsignedInteger(data["to"], 4, "entries[].data.to");
    } else invalid("entries[].kind");
}

void validateTrace(const Json& trace) {
    constexpr auto u32 = std::numeric_limits<uint32_t>::max();
    object(trace, {"format", "identity", "complete", "entries"}, {}, "trace");
    if (unsignedInteger(trace["format"], 1, "format") != 1) invalid("format");
    boolean(trace["complete"], "complete");
    const auto& identity = trace["identity"];
    object(identity, {"engine", "scene_revision", "scene_content", "package_content", "logic_revision", "tick_hz", "seed", "subjects"}, {}, "identity");
    for (const auto* key : {"engine", "scene_revision", "scene_content", "package_content", "logic_revision"})
        text(identity[key], 128, std::string("identity.") + key);
    if (unsignedInteger(identity["tick_hz"], 60, "identity.tick_hz") != 60) invalid("identity.tick_hz");
    unsignedInteger(identity["seed"], u32, "identity.seed");
    const auto& subjects = identity["subjects"];
    if (!subjects.is_object() || subjects.empty()) invalid("identity.subjects");
    for (auto it = subjects.begin(); it != subjects.end(); ++it) {
        text(std::string_view(it.key()), 128, "identity.subjects");
        object(*it, {"profile", "revision"}, {}, "identity.subjects[]");
        text((*it)["profile"], 128, "identity.subjects[].profile");
        text((*it)["revision"], 128, "identity.subjects[].revision");
    }
    const auto& entries = trace["entries"];
    if (!entries.is_array() || entries.size() > 65536) invalid("entries");
    uint64_t previousTick = 0, previousSeq = 0;
    bool first = true;
    for (const auto& entry : entries) {
        object(entry, {"tick", "seq", "individual", "kind", "data"}, {}, "entries[]");
        const auto tick = unsignedInteger(entry["tick"], u32, "entries[].tick");
        const auto seq = unsignedInteger(entry["seq"], u32, "entries[].seq");
        if (!first && tick < previousTick) invalid("entries[].tick");
        if ((first || tick != previousTick) ? seq != 0 : seq != previousSeq + 1) invalid("entries[].seq");
        text(entry["individual"], 128, "entries[].individual");
        if (!subjects.contains(entry["individual"].get_ref<const std::string&>())) invalid("entries[].individual");
        text(entry["kind"], 128, "entries[].kind");
        validateData(entry["data"], entry["kind"].get_ref<const std::string&>());
        first = false;
        previousTick = tick;
        previousSeq = seq;
    }
}

struct Difference {
    std::string field;
    const Json* expected;
    const Json* actual;
};

long double numericValue(const Json& value) {
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (value.is_number_integer()) return value.get<int64_t>();
    return value.get<double>();
}

std::optional<Difference> difference(const Json& expected, const Json& actual, const std::string& path) {
    if (expected.is_object() && actual.is_object()) {
        for (auto it = actual.begin(); it != actual.end(); ++it) {
            const auto field = path.empty() ? it.key() : path + "." + it.key();
            const auto saved = expected.find(it.key());
            if (saved == expected.end()) return Difference{field, nullptr, &*it};
            if (auto diff = difference(*saved, *it, field)) return diff;
        }
        for (auto it = expected.begin(); it != expected.end(); ++it)
            if (!actual.contains(it.key())) return Difference{path.empty() ? it.key() : path + "." + it.key(), &*it, nullptr};
        return std::nullopt;
    }
    if (expected.is_array() && actual.is_array()) {
        const auto common = expected.size() < actual.size() ? expected.size() : actual.size();
        for (size_t i = 0; i < common; ++i)
            if (auto diff = difference(expected[i], actual[i], path + "[" + std::to_string(i) + "]")) return diff;
        if (expected.size() != actual.size())
            return Difference{path + "[" + std::to_string(common) + "]", common < expected.size() ? &expected[common] : nullptr, common < actual.size() ? &actual[common] : nullptr};
        return std::nullopt;
    }
    if (expected.is_number() && actual.is_number()) {
        if (numericValue(expected) == numericValue(actual)) return std::nullopt;
    } else if (expected == actual) return std::nullopt;
    return Difference{path, &expected, &actual};
}

void addDifference(Json& error, const Difference& diff) {
    error["field"] = diff.field;
    if (diff.expected) error["expected"] = *diff.expected;
    if (diff.actual) error["actual"] = *diff.actual;
}
} // namespace

void validateIntelligenceScenario(const nlohmann::json& scenario) {
    object(scenario, {"format", "scene", "start", "ticks", "seed", "inputs"}, {}, "scenario");
    if (unsignedInteger(scenario["format"], 1, "format") != 1) invalid("format");
    const auto& scene = scenario["scene"];
    object(scene, {"package", "revision"}, {}, "scene");
    text(scene["package"], 4096, "scene.package");
    text(scene["revision"], 128, "scene.revision");
    const auto& start = scenario["start"];
    object(start, {"eye", "forward"}, {"hour"}, "start");
    point(start["eye"], false, "start.eye");
    point(start["forward"], true, "start.forward");
    if (start.contains("hour")) {
        const auto& hour = start["hour"];
        if (!hour.is_number() || !(hour.get<double>() >= 0 && hour.get<double>() < 24)) invalid("start.hour");
    }
    const auto ticks = unsignedInteger(scenario["ticks"], 3600, "ticks");
    if (!ticks) invalid("ticks");
    unsignedInteger(scenario["seed"], std::numeric_limits<uint32_t>::max(), "seed");
    const auto& inputs = scenario["inputs"];
    if (!inputs.is_array() || inputs.size() > ticks) invalid("inputs");
    uint64_t previous = 0;
    bool first = true;
    for (const auto& input : inputs) {
        object(input, {"tick"}, {"move", "look", "key", "interact"}, "inputs[]");
        const auto tick = unsignedInteger(input["tick"], ticks - 1, "inputs[].tick");
        if (!first && tick <= previous) invalid("inputs[].tick");
        if (input.size() == 1 || (input.contains("key") && input.contains("interact"))) invalid("inputs[]");
        if (input.contains("move")) vector(input["move"], 2, false, -1, 1, "inputs[].move");
        if (input.contains("look")) point(input["look"], true, "inputs[].look");
        if (input.contains("key")) text(input["key"], 128, "inputs[].key");
        if (input.contains("interact") && (!input["interact"].is_boolean() || !input["interact"].get<bool>())) invalid("inputs[].interact");
        first = false;
        previous = tick;
    }
}

nlohmann::json explainIntelligence(std::string_view individual, const nlohmann::json& trace) {
    text(individual, 128, "individual");
    validateTrace(trace);
    const std::string id(individual);
    const auto& subjects = trace["identity"]["subjects"];
    if (!subjects.contains(id)) invalid("individual");
    Json identity = trace["identity"];
    identity["subjects"] = Json::object();
    identity["subjects"][id] = subjects[id];
    Json entries = Json::array();
    for (const auto& entry : trace["entries"])
        if (entry["individual"] == id) entries.push_back(entry);
    return {{"format", 1}, {"ok", true}, {"individual", id}, {"complete", trace["complete"]}, {"identity", std::move(identity)}, {"entries", std::move(entries)}};
}

nlohmann::json compareIntelligenceReplay(const nlohmann::json& expected, const nlohmann::json& actual) {
    validateTrace(expected);
    validateTrace(actual);
    if (!expected["complete"].get<bool>() || !actual["complete"].get<bool>())
        return {{"format", 1}, {"ok", false}, {"error", {{"code", "trace_incomplete"}}}};
    if (auto diff = difference(expected["identity"], actual["identity"], "identity")) {
        Json error = {{"code", "identity_mismatch"}};
        addDifference(error, *diff);
        return {{"format", 1}, {"ok", false}, {"error", std::move(error)}};
    }
    const auto& before = expected["entries"];
    const auto& after = actual["entries"];
    const auto common = before.size() < after.size() ? before.size() : after.size();
    for (size_t index = 0; index < common; ++index) {
        if (auto diff = difference(before[index], after[index], "entries[" + std::to_string(index) + "]")) {
            const auto& entry = before[index];
            Json error = {{"code", "replay_divergence"}, {"tick", entry["tick"]}, {"seq", entry["seq"]}, {"individual", entry["individual"]}};
            addDifference(error, *diff);
            return {{"format", 1}, {"ok", false}, {"error", std::move(error)}};
        }
    }
    if (before.size() != after.size()) {
        const auto& entry = common < before.size() ? before[common] : after[common];
        Difference diff{"entries[" + std::to_string(common) + "]",
                        common < before.size() ? &before[common] : nullptr,
                        common < after.size() ? &after[common] : nullptr};
        Json error = {{"code", "replay_divergence"}, {"tick", entry["tick"]}, {"seq", entry["seq"]}, {"individual", entry["individual"]}};
        addDifference(error, diff);
        return {{"format", 1}, {"ok", false}, {"error", std::move(error)}};
    }
    return {{"format", 1}, {"ok", true}, {"entries", before.size()}};
}
} // namespace venn::diagnostics
