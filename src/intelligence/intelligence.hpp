#pragma once

#include "../world/origin_frame.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn::intelligence {

enum class Action { Walk, Speak };
enum class Condition { Walking, OwnState, ClockBetween, Count };
enum class Effect { Mood, AnimationParameter };
enum class Curve { Linear, Quadratic };
enum class Truth { Unknown, No, Yes };
enum class Reason { Eligible, Physical, Reserved, Explicit, MissingBinding, TargetUnavailable, NavigationUnavailable, CapabilityUnavailable, ConditionUnknown, ConditionFalse, StateUnavailable, ObservationMissing, ObservationExpired, PathBlocked, DestinationUnreachable, StayFinished };
enum class Stimulus { Noise, Help, Presence };
enum class Sense { Hearing, Sight };
struct Observation { Stimulus stimulus{}; Sense sense{}; double at{}; float confidence{}; GlobalPoint point{}; std::string source; };
struct Slice { size_t start{}, count{}; };
struct Factor { size_t trait{}; double weight{}; Curve curve{}; };
struct Hours { int from{}, to{}; }; // Minutos do dia: `from` entra, `to` não; cruza a meia-noite.
struct Binding {
    std::string target; float pace{1}; std::string mood; double helpValidity{};
    std::optional<Hours> hours;
    double stay{}; // Minutos do relógio no destino antes de ceder a vez; zero: até outra regra vencer.
};
struct Rule {
    std::string id; Action action{}; size_t objective{}; int priority{};
    Slice conditions, effects, factors; std::optional<Binding> binding;
};
struct Profile {
    std::string id, revision; std::vector<double> traits; std::vector<int> objectives;
    std::vector<Rule> rules; std::vector<Condition> conditions; std::vector<Effect> effects; std::vector<Factor> factors;
};
struct Subject { std::string id; size_t profile{}; std::vector<std::string> facts; std::vector<std::string> voices; };
struct MemoryFact { std::string id, subject; double validity{}, importance{}; std::vector<std::pair<std::string,std::string>> reports; };
class Package {
public:
    static Package load(const std::filesystem::path&);
    const Subject* subject(std::string_view) const;
    const Profile* profile(std::string_view subjectId) const;
    std::span<const Profile> profiles() const;
    const MemoryFact* memoryFact(std::string_view) const;
    std::span<const MemoryFact> memoryFacts() const;
    std::string_view memorySubjectId(std::string_view) const;
    std::string_view memoryFactId(std::string_view) const;
    bool memoryProfileMigration(std::string_view owner, std::string_view profile, std::string_view revision) const;
private:
    std::vector<Profile> profiles_;
    std::vector<Subject> subjects_;
    std::vector<MemoryFact> memoryFacts_;
    std::vector<std::pair<std::string, std::string>> memorySubjectAliases_, memoryFactAliases_;
    std::vector<std::array<std::string, 3>> memoryProfileMigrations_;
};
struct Input {
    std::span<const double> traits; std::array<Truth, size_t(Condition::Count)> conditions{};
    std::optional<double> minute; // Minuto do dia; nulo: não há relógio.
    std::optional<size_t> current; Reason takeover{Reason::Eligible}; const void* context{};
    Reason (*available)(const void*, const Rule&){};
};
struct RuleTrace { size_t rule{}; Reason reason{}; int goalPriority{}, rulePriority{}; double score{}; std::optional<Condition> condition; };
struct Trace {
    void* context{}; void (*rule)(void*, const RuleTrace&){};
    void (*factor)(void*, size_t rule, size_t trait, double contribution){};
    void (*advantage)(void*, double){};
};
struct Decision { std::optional<size_t> rule; double score{}; bool held{}; };
inline constexpr double switchMargin = .10;
Decision decide(const Profile&, const Input&, Trace = {});
enum class Phase { Idle, Running, Completed, Failed, Interrupted };
struct Execution {
    std::optional<size_t> rule; uint64_t serial{}; Phase phase{Phase::Idle};
    uint64_t begin(size_t); bool finish(uint64_t, Phase);
};
struct ControlTrace {
    std::string_view rule;
    Reason owner{Reason::Eligible};  // ordem, reserva ou estado físico tomam a frente; Eligible = cognição
    std::uint64_t serial{};
    Phase phase{Phase::Idle};
    Reason reason{Reason::Eligible};
    std::optional<glm::vec3> destination; // ponto local já aceito pelo controlador, nunca alvo vivo
};
struct Monitor {
    void* context{};
    void (*observation)(void*, std::string_view, const Observation&){};
    void (*level)(void*, std::string_view, std::uint8_t from, std::uint8_t to){};
    void (*evaluate)(void*, bool entering, std::string_view, const Profile&, const Input&, bool selection){};
    void (*rule)(void*, std::string_view, const Profile&, bool selection, const RuleTrace&){};
    void (*factor)(void*, std::string_view, const Profile&, bool selection, std::size_t rule, std::size_t trait, double){};
    void (*decision)(void*, std::string_view, const Profile&, const Decision&, std::optional<double> advantage){};
    void (*controller)(void*, std::string_view, const ControlTrace&){};
    void (*result)(void*, std::string_view, const ControlTrace&){};
};

} // namespace venn::intelligence
