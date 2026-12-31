#include "intelligence_tool.hpp"
#include "intelligence_stage.hpp"
#include "../blueprint/blueprint.hpp"
#include "../intelligence/intelligence.hpp"

#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <initializer_list>
#include <istream>
#include <limits>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace venn::diagnostics {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr std::size_t maxDocument = 16u * 1024u * 1024u;
constexpr std::size_t maxTrace = 15u * 1024u * 1024u;
constexpr std::size_t maxReason = 400; // Bytes UTF-8.
struct Refusal { const char* code; std::string_view reason; };
[[noreturn]] void reject(const char* code = "intelligence_bad_request", std::string_view reason = {}) { throw Refusal{code, reason}; }

Json refusal(const char* code, std::string_view reason) {
    Json out = {{"format", 1}, {"ok", false}, {"code", code}};
    if (reason.size() > maxReason) {
        std::size_t end = maxReason;
        while (end && (static_cast<unsigned char>(reason[end]) & 0xc0) == 0x80) --end;
        reason = reason.substr(0, end);
    }
    if (!reason.empty()) out["reason"] = reason;
    return out;
}
// Só as frases da própria engine: as da biblioteca padrão e do JSON vêm em inglês, e as do sistema citam arquivos.
std::string_view spoken(const std::exception& error) {
    if (dynamic_cast<const std::system_error*>(&error) ||
        !(dynamic_cast<const std::runtime_error*>(&error) || dynamic_cast<const std::invalid_argument*>(&error))) return {};
    const std::string_view text = error.what();
    for (std::size_t i = 0; i < text.size(); ++i) {
        const bool starts = i == 0 || std::string_view(" \t\n\"'(`:=").contains(text[i - 1]);
        if ((starts && (text[i] == '/' || text[i] == '~')) || text[i] == '\\') return {}; // Caminho da máquina.
    }
    return text;
}

void shape(const Json& value, std::initializer_list<const char*> keys) {
    if (!value.is_object() || value.size() != keys.size()) reject();
    for (const char* key : keys) if (!value.contains(key)) reject();
}
std::string text(const Json& value, std::size_t limit) {
    if (!value.is_string()) reject();
    auto result = value.get<std::string>();
    if (result.empty() || result.size() > limit || result.find('\0') != std::string::npos) reject();
    return result;
}
std::uint64_t integer(const Json& value, std::uint64_t maximum) {
    if (!value.is_number_integer()) reject();
    if (value.is_number_unsigned()) {
        const auto n = value.get<std::uint64_t>();
        if (n > maximum) reject();
        return n;
    }
    const auto n = value.get<std::int64_t>();
    if (n < 0 || std::uint64_t(n) > maximum) reject();
    return std::uint64_t(n);
}
Json readRequest(std::istream& in) {
    std::string bytes;
    std::array<char, 8192> buffer{};
    while (in) {
        in.read(buffer.data(), buffer.size());
        const auto count = static_cast<std::size_t>(in.gcount());
        if (count > maxDocument - bytes.size()) reject();
        bytes.append(buffer.data(), count);
    }
    if (!in.eof()) reject();
    return Json::parse(bytes);
}

// O enquadramento impede colisões triviais entre nomes e segmentos concatenados.
struct Fingerprint {
    std::uint64_t hash = 14695981039346656037ull;
    void bytes(const char* data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) { hash ^= static_cast<unsigned char>(data[i]); hash *= 1099511628211ull; }
    }
    void number(std::uint64_t value) {
        for (unsigned i = 0; i < 8; ++i) { const char byte = char((value >> (8 * i)) & 0xff); bytes(&byte, 1); }
    }
    void name(std::string_view value) { number(value.size()); bytes(value.data(), value.size()); }
    void data(std::string_view logical, std::string_view value) {
        name(logical); number(1); number(value.size()); bytes(value.data(), value.size());
    }
    void file(std::string_view logical, const fs::path& path) {
        name(logical);
        if (!fs::exists(path)) { number(0); return; }
        if (!fs::is_regular_file(path)) throw std::runtime_error("arquivo inválido");
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error("arquivo indisponível");
        const auto end = file.tellg();
        if (end < 0) throw std::runtime_error("tamanho indisponível");
        number(1); number(static_cast<std::uint64_t>(end));
        file.seekg(0);
        std::array<char, 65536> block{};
        std::uint64_t remaining = static_cast<std::uint64_t>(end);
        while (remaining) {
            const auto count = static_cast<std::streamsize>(remaining < block.size() ? remaining : block.size());
            file.read(block.data(), count);
            if (file.gcount() != count) throw std::runtime_error("leitura incompleta");
            bytes(block.data(), static_cast<std::size_t>(count));
            remaining -= static_cast<std::uint64_t>(count);
        }
        if (file.peek() != std::char_traits<char>::eof()) throw std::runtime_error("arquivo alterado");
    }
    std::string finish() const {
        std::ostringstream out;
        out << std::hex << std::setfill('0') << std::setw(16) << hash;
        return out.str();
    }
};
std::string sceneFingerprint(const Json& scenario, const fs::path& scene) {
    const auto folder = scene.parent_path();
    Fingerprint fingerprint;
    fingerprint.file("casa.vig", scene);
    auto studio = scene; studio.replace_extension(".studio");
    auto sectors = scene; sectors.replace_extension(".sectors");
    fingerprint.file("casa.studio", studio);
    fingerprint.file("casa.sectors", sectors);
    fingerprint.file("audio.pack", folder / "audio.pack");
    const auto animation = folder / "animacao.json";
    fingerprint.file("animacao.json", animation);
    std::string binary = "animacao.bin";
    if (fs::exists(animation)) {
        std::ifstream stream(animation);
        if (!stream) throw std::runtime_error("animação indisponível");
        Json document = Json::parse(stream);
        binary = document.value("binary", binary);
        if (binary.empty() || binary.front() == '.' || binary.find_first_of("/\\:") != std::string::npos)
            throw std::runtime_error("binário inválido");
        for (unsigned char c : binary) if (c < 32 || c == 127) throw std::runtime_error("binário inválido");
    }
    fingerprint.file(binary, folder / binary);
    fingerprint.file("elenco.vig", folder / "elenco.vig");
    Json canonical = scenario;
    canonical["scene"].erase("package");
    fingerprint.data("scenario", canonical.dump());
    return fingerprint.finish();
}

const char* reason(intelligence::Reason value) {
    using R = intelligence::Reason;
    switch (value) {
    case R::Eligible: return "eligible"; case R::Physical: return "physical";
    case R::Reserved: return "reserved"; case R::Explicit: return "explicit";
    case R::MissingBinding: return "missing_binding"; case R::TargetUnavailable: return "target_unavailable";
    case R::NavigationUnavailable: return "navigation_unavailable"; case R::CapabilityUnavailable: return "capability_unavailable";
    case R::ConditionUnknown: return "condition_unknown"; case R::ConditionFalse: return "condition_false";
    case R::StateUnavailable: return "state_unavailable"; case R::ObservationMissing: return "observation_missing";
    case R::ObservationExpired: return "observation_expired"; case R::PathBlocked: return "path_blocked";
    case R::DestinationUnreachable: return "destination_unreachable"; case R::StayFinished: return "stay_finished";
    }
    throw std::runtime_error("razão inválida");
}
const char* phase(intelligence::Phase value) {
    using P = intelligence::Phase;
    switch (value) { case P::Idle: return "idle"; case P::Running: return "running";
    case P::Completed: return "completed"; case P::Failed: return "failed"; case P::Interrupted: return "interrupted"; }
    throw std::runtime_error("fase inválida");
}
Json optionalText(std::string_view value) { return value.empty() ? Json(nullptr) : Json(value); }
Json point(glm::dvec3 value) { return Json::array({value.x, value.y, value.z}); }
Json condition(std::optional<intelligence::Condition> value) {
    if (!value) return nullptr;
    switch (*value) {
    case intelligence::Condition::Walking: return "npc.andando";
    case intelligence::Condition::OwnState: return "pessoa.estado";
    case intelligence::Condition::ClockBetween: return "relogio.entre";
    case intelligence::Condition::Count: break;
    }
    throw std::runtime_error("condição inválida");
}
const char* controller(intelligence::Reason owner) {
    using R = intelligence::Reason;
    switch (owner) { case R::Eligible: return "cognitive"; case R::Physical: return "physical";
    case R::Reserved: return "reserved"; case R::Explicit: return "explicit"; default: break; }
    throw std::runtime_error("controle inválido");
}
struct TraceCapture {
    IntelligenceStage& stage;
    std::string_view individual;
    std::uint32_t tick = 0, sequence = 0;
    std::size_t bytes = 0;
    bool overflow = false;
    Json entries = Json::array();
    void add(std::string_view id, const char* kind, Json data) {
        if (id != individual || overflow) return;
        Json entry = {{"tick", tick}, {"seq", sequence}, {"individual", individual}, {"kind", kind}, {"data", std::move(data)}};
        const auto size = entry.dump().size() + 1;
        if (entries.size() >= 65536 || size > maxTrace - bytes) { overflow = true; return; }
        bytes += size; ++sequence; entries.push_back(std::move(entry));
    }
    intelligence::Monitor monitor() {
        intelligence::Monitor m{}; m.context = this;
        m.observation = [](void* p, std::string_view id, const intelligence::Observation& o) {
            const char* stimulus;
            switch (o.stimulus) { case intelligence::Stimulus::Noise: stimulus = "noise"; break; case intelligence::Stimulus::Help: stimulus = "help"; break; case intelligence::Stimulus::Presence: stimulus = "presence"; break; default: throw std::runtime_error("estímulo inválido"); }
            const char* sense;
            switch (o.sense) { case intelligence::Sense::Hearing: sense = "hearing"; break; case intelligence::Sense::Sight: sense = "sight"; break; default: throw std::runtime_error("sentido inválido"); }
            static_cast<TraceCapture*>(p)->add(id, "observation", {{"stimulus", stimulus}, {"sense", sense}, {"at", o.at}, {"confidence", o.confidence}, {"point", point(o.point.value)}, {"source", optionalText(o.source)}});
        };
        m.level = [](void* p, std::string_view id, std::uint8_t from, std::uint8_t to) {
            static_cast<TraceCapture*>(p)->add(id, "lod", {{"from", unsigned(from)}, {"to", unsigned(to)}});
        };
        m.rule = [](void* p, std::string_view id, const intelligence::Profile& profile, bool selection, const intelligence::RuleTrace& r) {
            static_cast<TraceCapture*>(p)->add(id, "rule", {{"pass", selection ? "selection" : "eligibility"}, {"rule", profile.rules.at(r.rule).id}, {"reason", reason(r.reason)}, {"goal_priority", r.goalPriority}, {"rule_priority", r.rulePriority}, {"score", r.score}, {"condition", condition(r.condition)}});
        };
        m.factor = [](void* p, std::string_view id, const intelligence::Profile& profile, bool selection, std::size_t rule, std::size_t trait, double contribution) {
            static_cast<TraceCapture*>(p)->add(id, "factor", {{"pass", selection ? "selection" : "eligibility"}, {"rule", profile.rules.at(rule).id}, {"trait", trait}, {"contribution", contribution}});
        };
        m.decision = [](void* p, std::string_view id, const intelligence::Profile& profile, const intelligence::Decision& d, std::optional<double> advantage) {
            static_cast<TraceCapture*>(p)->add(id, "decision", {{"rule", d.rule ? Json(profile.rules.at(*d.rule).id) : Json(nullptr)}, {"score", d.score}, {"held", d.held}, {"margin", intelligence::switchMargin}, {"advantage", advantage ? Json(*advantage) : Json(nullptr)}});
        };
        m.controller = [](void* p, std::string_view id, const intelligence::ControlTrace& c) {
            auto& capture = *static_cast<TraceCapture*>(p);
            capture.add(id, "controller", {{"rule", optionalText(c.rule)}, {"controller", controller(c.owner)}, {"serial", c.serial}, {"phase", phase(c.phase)}, {"reason", reason(c.reason)}, {"destination", c.destination ? point(capture.stage.global(*c.destination).value) : Json(nullptr)}});
        };
        m.result = [](void* p, std::string_view id, const intelligence::ControlTrace& c) {
            static_cast<TraceCapture*>(p)->add(id, "result", {{"rule", optionalText(c.rule)}, {"serial", c.serial}, {"phase", phase(c.phase)}, {"reason", reason(c.reason)}});
        };
        return m;
    }
};

Json replayResult(Json result) {
    if (!result.at("ok").get<bool>()) result["code"] = result.at("error").at("code");
    return result;
}
} // namespace

int intelligenceTool(std::istream& in, std::ostream& out, std::string_view engine, std::string_view logicRevision) {
    Json response;
    int status = 1;
    const char* failure = "intelligence_bad_request";
    try {
        Json request = readRequest(in);
        if (!request.is_object() || !request.contains("format") || integer(request["format"], 1) != 1 || !request.contains("op")) reject();
        const auto op = text(request["op"], 32);
        if (op == "explain") {
            shape(request, {"format", "op", "individual", "trace"});
            const auto individual = text(request["individual"], 128);
            response = explainIntelligence(individual, request["trace"]);
            status = 0;
        } else {
            if (op == "simulate") shape(request, {"format", "op", "package", "individual", "scenario", "revision"});
            else if (op == "replay") shape(request, {"format", "op", "package", "individual", "scenario", "revision", "trace"});
            else if (op == "bench") shape(request, {"format", "op", "package", "scenario", "population", "warmup_ticks"});
            else reject();
            const Json& scenario = request["scenario"];
            validateIntelligenceScenario(scenario);
            const auto pathText = text(request["package"], 4096);
            const fs::path path(pathText);
            if (!path.is_absolute() || !fs::is_regular_file(path)) reject();
            std::string individual, revision;
            std::uint32_t population = 0, warmup = 0;
            if (op == "bench") {
                population = static_cast<std::uint32_t>(integer(request["population"], 1000));
                warmup = static_cast<std::uint32_t>(integer(request["warmup_ticks"], 120));
                if (!population || warmup >= scenario["ticks"].get<std::uint32_t>()) reject();
            } else {
                individual = text(request["individual"], 128);
                revision = text(request["revision"], 128);
            }
            failure = "intelligence_trial_failed";
            const auto packageBytes = fs::file_size(path);
            auto package = std::make_shared<const intelligence::Package>(intelligence::Package::load(path));
            if (op == "bench") {
                response = measureIntelligenceScenario(scenario, package, population, warmup);
                response["package_file_bytes"] = packageBytes;
                response["engine"] = engine;
                response["logic_revision"] = logicRevision;
                status = 0;
            } else {
                const auto* profile = package->profile(individual);
                if (!profile || profile->revision != revision)
                    reject("intelligence_revision_mismatch", "O pacote preparado não tem o perfil deste NPC na revisão pedida.");
                IntelligenceStage stage(scenario, package);
                const Machine* machine = stage.machine();
                if (!machine) reject("intelligence_revision_mismatch", "A cena não tem NPC nem blueprint em jogo.");
                const auto active = machine->intelligenceStatus(individual);
                if (!active || active->profile != profile->id || active->revision != revision)
                    reject("intelligence_revision_mismatch", "O NPC ensaiado não está na cena com este perfil ativo.");
                Fingerprint packageHash; packageHash.file("package", path);
                Json identity = {{"engine", engine}, {"scene_revision", scenario["scene"]["revision"]},
                    {"scene_content", sceneFingerprint(scenario, stage.scenePackage())}, {"package_content", packageHash.finish()},
                    {"logic_revision", logicRevision}, {"tick_hz", 60}, {"seed", scenario["seed"]},
                    {"subjects", {{individual, {{"profile", profile->id}, {"revision", revision}}}}}};
                Json trace = {{"format", 1}, {"identity", std::move(identity)}, {"complete", true}, {"entries", Json::array()}};
                bool run = true;
                if (op == "replay") {
                    failure = "intelligence_bad_request";
                    Json preview = compareIntelligenceReplay(request["trace"], trace);
                    failure = "intelligence_trial_failed";
                    if (!preview["ok"].get<bool>()) {
                        const auto& error = preview["error"];
                        if (error["code"] != "replay_divergence" || error["field"] != "entries[0]" || error.contains("actual")) {
                            response = replayResult(std::move(preview)); run = false;
                        }
                    }
                }
                if (run) {
                    TraceCapture capture{stage, individual};
                    machine->monitorIntelligence(capture.monitor());
                    for (std::uint32_t tick = 0, count = scenario["ticks"].get<std::uint32_t>(); tick < count; ++tick) {
                        capture.tick = tick; capture.sequence = 0;
                        stage.step(tick);
                        if (capture.overflow) reject("intelligence_trace_limit");
                    }
                    machine->monitorIntelligence({});
                    trace["entries"] = std::move(capture.entries);
                    if (op == "simulate") { response = {{"format", 1}, {"ok", true}, {"notes", stage.notes()}, {"trace", std::move(trace)}}; status = 0; }
                    else { response = replayResult(compareIntelligenceReplay(request["trace"], trace)); status = response["ok"].get<bool>() ? 0 : 1; }
                }
            }
        }
    } catch (const Refusal& error) {
        response = refusal(error.code, error.reason); status = 1;
    } catch (const IntelligenceStartError& error) {
        response = refusal("intelligence_trial_start", spoken(error)); status = 1;
    } catch (const std::exception& error) {
        response = refusal(failure, spoken(error)); status = 1;
    }
    std::string encoded = response.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (encoded.size() + 1 > maxDocument) {
        encoded = R"({"format":1,"ok":false,"code":"intelligence_trace_limit"})";
        status = 1;
    }
    out << encoded << '\n';
    return status;
}
} // namespace venn::diagnostics
