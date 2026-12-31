#include "blueprint_machine.hpp"
#include "nodes/caso.hpp"
#include "nodes/pessoas.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace venn {
namespace {
using namespace intelligence;

bool helpRule(const Rule& rule) {
    return rule.action == Action::Walk && rule.binding && rule.binding->helpValidity > 0;
}

struct DecisionContext {
    const NpcDef& def;
    const NpcState& view;
    const std::vector<LugarDef>& places;
    Host& host;
    Navigator* navigator;
    bool walks;
    const HelpRequest* help;
    const Rule* failed{};
    bool filterFailed{};
    bool puppet{};
    const Rule* rested{};
};

Reason available(const void* raw, const Rule& rule) {
    const auto& ctx = *static_cast<const DecisionContext*>(raw);
    if (ctx.filterFailed && ctx.failed == &rule) return Reason::NavigationUnavailable;
    if (ctx.rested == &rule) return Reason::StayFinished;
    if (ctx.puppet && rule.action == Action::Speak) return Reason::CapabilityUnavailable; // A voz é de quem o encena.
    const Binding& binding = *rule.binding;
    if (rule.action == Action::Walk) {
        if (!ctx.walks) return Reason::CapabilityUnavailable;
        if (!ctx.navigator) return Reason::NavigationUnavailable;
        glm::vec3 destination;
        if (helpRule(rule)) {
            if (!ctx.help || ctx.help->fulfilled) return Reason::ObservationMissing;
            if (ctx.help->age >= binding.helpValidity) return Reason::ObservationExpired;
            destination = ctx.host.npcCognitionLocal(ctx.help->observation.point);
        } else {
            const auto place = findDef(ctx.places, binding.target);
            if (place == static_cast<std::size_t>(-1)) return Reason::TargetUnavailable;
            destination = ctx.places[place].position;
        }
        if (!ctx.host.npcCognitionReady(ctx.view.feet) ||
            !ctx.host.npcCognitionReady(destination)) return Reason::NavigationUnavailable;
        return Reason::Eligible;
    }
    return findDef(ctx.def.lines, binding.target) == static_cast<std::size_t>(-1)
        ? Reason::TargetUnavailable : Reason::Eligible;
}

struct DecisionTrace {
    Reason first{Reason::Eligible};
    std::optional<std::size_t> watched;
    bool watchedEligible{};
    const Monitor* monitor{};
    std::string_view id;
    const Profile* profile{};
    bool selection{};
    std::optional<double> advantage;
};

void traceRule(void* raw, const RuleTrace& trace) {
    auto& result = *static_cast<DecisionTrace*>(raw);
    if (result.first == Reason::Eligible && trace.reason != Reason::Eligible) result.first = trace.reason;
    if (result.watched == trace.rule) result.watchedEligible = trace.reason == Reason::Eligible;
    if (result.monitor && result.monitor->rule)
        result.monitor->rule(result.monitor->context, result.id, *result.profile, result.selection, trace);
}

void traceFactor(void* raw, std::size_t rule, std::size_t trait, double contribution) {
    const auto& result = *static_cast<DecisionTrace*>(raw);
    result.monitor->factor(result.monitor->context, result.id, *result.profile, result.selection, rule, trait, contribution);
}

void traceAdvantage(void* raw, double advantage) {
    static_cast<DecisionTrace*>(raw)->advantage = advantage;
}
}

void Machine::bindIntelligence(std::shared_ptr<const intelligence::Package> package,
                               const std::function<std::optional<glm::vec3>(std::string_view)>& place) {
    auto& m = *impl_;
    if (m.intelligencePackage == package) return;
    if (m.host) throw std::logic_error("Máquina de blueprints chamada de dentro de um nó; use Systems::signals.");
    if (m.intelligencePackage || std::any_of(m.npcRuntime.begin(), m.npcRuntime.end(),
            [](const NpcRuntime& runtime) { return runtime.cognition.serial != 0; }))
        throw std::logic_error("Não é possível trocar o pacote de inteligência em execução.");
    m.intelligencePackage = std::move(package);
    if (!m.intelligencePackage) return;
    for (std::size_t i = 0; i < m.npcDefs.size(); ++i) {
        const auto* profile = m.intelligencePackage->profile(m.npcDefs[i].id);
        if (!profile) continue;
        if (m.intelligenceProfiles.empty()) {
            m.intelligenceProfiles.resize(m.npcDefs.size());
            m.intelligencePulses.resize(m.npcDefs.size());
            m.intelligenceArrivals.reserve(m.npcDefs.size());
        }
        m.intelligenceProfiles[i] = profile;
        std::uint64_t phase = 14695981039346656037ull;
        for (unsigned char byte : m.npcDefs[i].id) {
            phase ^= byte;
            phase *= 1099511628211ull;
        }
        m.intelligencePulses[i].phase = phase;
        if (!place) continue;
        for (const auto& rule : profile->rules) {
            if (rule.action != intelligence::Action::Walk || !rule.binding || helpRule(rule) ||
                findDef(m.lugarDefs, rule.binding->target) != static_cast<std::size_t>(-1)) continue;
            if (const auto at = place(rule.binding->target)) m.lugarDefs.push_back({rule.binding->target, *at});
        }
    }
}

bool Machine::hasIntelligence() const { return !impl_->intelligenceProfiles.empty(); }

std::size_t Machine::intelligenceResidentLowerBound() const {
    const auto& m = *impl_;
    std::size_t bytes = m.intelligenceProfiles.capacity() * sizeof(const intelligence::Profile*)
        + m.intelligencePulses.capacity() * sizeof(CognitionPulse)
        + m.intelligenceArrivals.capacity() * sizeof(decltype(m.intelligenceArrivals)::value_type);
    for (std::size_t i = 0; i < m.intelligenceProfiles.size(); ++i) {
        if (!m.intelligenceProfiles[i]) continue;
        const auto& runtime = m.npcRuntime[i];
        bytes += sizeof(runtime.cognition) + sizeof(runtime.cognitionReason) + sizeof(runtime.perception)
            + sizeof(runtime.explicitOrder) + sizeof(runtime.reconsiderCompleted) + sizeof(runtime.retryRoute);
        if (runtime.perception) bytes += sizeof(NpcPerception);
    }
    return bytes;
}

bool Machine::hasIntelligence(std::string_view npc) const {
    if (!hasIntelligence()) return false;
    const auto index = findDef(impl_->npcDefs, npc);
    return index != static_cast<std::size_t>(-1) && impl_->intelligenceProfiles[index] != nullptr;
}

void Machine::monitorIntelligence(const intelligence::Monitor& monitor) const {
    if (impl_->host) throw std::logic_error("Máquina de blueprints chamada de dentro de um nó; use Systems::signals.");
    impl_->intelligenceMonitor = monitor;
}

bool Machine::hasListeners(EventId event) const {
    return event < impl_->listeners.size() && !impl_->listeners[event].empty();
}

const intelligence::Observation* Machine::lastObservation(std::string_view npc) const {
    const auto index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1)) return nullptr;
    const auto& perception = impl_->npcRuntime[index].perception;
    return perception && perception->latest ? &*perception->latest : nullptr;
}

bool Machine::observeNpc(std::string_view npc, intelligence::Observation observed) {
    using namespace intelligence;
    auto& m = *impl_;
    if (m.host) throw std::logic_error("Máquina de blueprints chamada de dentro de um nó; use Systems::signals.");
    const auto index = findDef(m.npcDefs, npc);
    if (index == static_cast<std::size_t>(-1) || m.intelligenceProfiles.empty() ||
        !m.intelligenceProfiles[index]) return false;
    bool recognized = false;
    if (observed.stimulus == Stimulus::Help && observed.sense == Sense::Hearing) {
        const auto* subject = m.intelligencePackage->subject(npc);
        recognized = subject && !observed.source.empty() &&
            std::binary_search(subject->voices.begin(), subject->voices.end(), observed.source);
        if (!recognized) observed.stimulus = Stimulus::Noise;
    }
    if (!recognized) observed.source.clear();
    auto& runtime = m.npcRuntime[index];
    if (!runtime.perception) runtime.perception = std::make_unique<NpcPerception>();
    auto& perception = *runtime.perception;
    bool novel = recognized || !perception.latest;
    if (!novel) {
        const auto& previous = *perception.latest;
        const auto delta = observed.point.value - previous.point.value;
        novel = observed.stimulus != previous.stimulus || observed.sense != previous.sense ||
            glm::dot(delta, delta) > 1.0 || observed.at - previous.at >= 1.0;
    }
    if (recognized) {
        m.intelligencePulses[index].dirty = true;
        const auto& execution = runtime.cognition;
        const bool activeHelp = execution.phase == Phase::Running && execution.rule &&
            helpRule(m.intelligenceProfiles[index]->rules[*execution.rule]);
        if (!perception.help || perception.help->fulfilled || !activeHelp)
            perception.help = HelpRequest{observed};
    }
    perception.latest = std::move(observed);
    if (novel && m.intelligenceMonitor.observation)
        m.intelligenceMonitor.observation(m.intelligenceMonitor.context, npc, *perception.latest);
    return novel;
}

std::optional<Machine::NpcActing> Machine::npcActing(std::size_t index) const {
    const auto& m = *impl_;
    if (m.intelligenceProfiles.empty() || !m.intelligenceProfiles[index]) return std::nullopt;

    const auto& runtime = m.npcRuntime[index];
    const auto& view = m.npcViews[index];
    const auto& def = m.npcDefs[index];
    NpcActing out;
    out.routed = runtime.route.assigned;
    if (runtime.route.assigned && view.walking && view.rising <= 0.f) {
        const float speed = def.speed * runtime.pace;
        out.wishVelocity = glm::vec2{std::sin(view.yaw) * speed, std::cos(view.yaw) * speed};
    }

    const auto& cognition = runtime.cognition;
    if (cognition.phase == intelligence::Phase::Running && cognition.rule && runtime.perception &&
        runtime.perception->help) {
        const auto& rule = m.intelligenceProfiles[index]->rules[*cognition.rule];
        const auto& help = *runtime.perception->help;
        if (helpRule(rule) && !help.fulfilled && help.age < rule.binding->helpValidity)
            out.attention = help.observation.point;
    }
    return out;
}

std::optional<NpcDirective> Machine::npcDirective(std::string_view npc) const {
    using namespace intelligence;
    const auto& m = *impl_;
    if (m.intelligenceProfiles.empty()) return std::nullopt;
    const auto index = findDef(m.npcDefs, npc);
    if (index == static_cast<std::size_t>(-1) || !m.intelligenceProfiles[index]) return std::nullopt;
    const auto& runtime = m.npcRuntime[index];
    const auto& execution = runtime.cognition;
    if (!execution.rule) return std::nullopt;
    const auto& rule = m.intelligenceProfiles[index]->rules[*execution.rule];
    const bool running = execution.phase == Phase::Running;
    if (rule.action != Action::Walk ||
        !(running || (execution.phase == Phase::Completed && runtime.cognitionReason == Reason::Eligible))) return std::nullopt;
    if (helpRule(rule))
        return running ? std::optional(NpcDirective{{}, runtime.destination, rule.binding->pace, execution.serial}) : std::nullopt;
    const auto place = findDef(m.lugarDefs, rule.binding->target);
    if (place == static_cast<std::size_t>(-1)) return std::nullopt;
    return NpcDirective{rule.binding->target, m.lugarDefs[place].position, rule.binding->pace, execution.serial};
}

std::optional<Machine::IntelligenceStatus> Machine::intelligenceStatus(std::string_view npc) const {
    const auto index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1) || impl_->intelligenceProfiles.empty() ||
        !impl_->intelligenceProfiles[index]) return std::nullopt;
    const auto& profile = *impl_->intelligenceProfiles[index];
    const auto& runtime = impl_->npcRuntime[index];
    const auto& execution = runtime.cognition;
    return IntelligenceStatus{profile.id, profile.revision,
        execution.rule ? std::string_view(profile.rules[*execution.rule].id) : std::string_view{},
        execution.serial, execution.phase, runtime.cognitionReason};
}

bool Machine::interruptIntelligence(std::string_view npc, Host& host) {
    if (impl_->host) throw std::logic_error("Máquina de blueprints chamada de dentro de um nó; use Systems::signals.");
    const auto index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1) || impl_->intelligenceProfiles.empty() ||
        !impl_->intelligenceProfiles[index]) return false;
    Impl::Turn turn(*impl_, host);
    return impl_->finishIntelligence(index, impl_->npcRuntime[index].cognition.serial,
                                     intelligence::Phase::Interrupted, &host, intelligence::Reason::Explicit);
}

std::optional<glm::vec3> Machine::Impl::profileStop(std::size_t npc, std::size_t place, const Navigator& nav,
                                                     std::optional<glm::vec3> kept) const {
    const auto& def = npcDefs[npc];
    const glm::vec3 at = lugarDefs[place].position;
    Traveler traveler{def.radius, def.height, def.radius * 2.f, true};
    traveler.opens = true;
    if (kept && glm::length(xz(*kept - at)) <= Navigator::besideReach && !nav.walk(at, at, traveler) &&
        nav.walk(*kept, *kept, traveler)) return kept;
    return nav.beside(at, traveler);
}

bool Machine::Impl::beginWalk(std::size_t npc, glm::vec3 destination, std::string_view id, float pace,
                              std::uint32_t owner, std::uint32_t node, Navigator& nav, bool waitForPath) {
    const auto& def = npcDefs[npc];
    auto& runtime = npcRuntime[npc];
    auto& view = npcViews[npc];
    Traveler traveler{def.radius, def.height, def.radius * 2.f, true};
    traveler.opens = true;
    runtime.destination = destination;
    runtime.destinationId = id;
    runtime.pace = pace;
    runtime.failTime = 0;
    runtime.owner = owner;
    runtime.node = node;
    runtime.route.clear();
    nav.plan(runtime.route, view.feet, destination, traveler);
    if (runtime.route.points.empty()) {
        if (!waitForPath) {
            endWalk(npc);
            return false;
        }
        runtime.route.retry = .85f;
    }
    runtime.route.assigned = true;
    runtime.controlled = true;
    view.walking = !runtime.route.points.empty();
    if (view.pose == kSitPose) view.rising = 1.35f;
    view.pose.clear();
    view.poseSeconds = 0;
    view.push = {};
    return true;
}

void Machine::Impl::beginSpeech(std::size_t npc, const NpcLine& line, float seconds, Host& host, std::uint64_t interview) {
    auto& runtime = npcRuntime[npc];
    auto& view = npcViews[npc];
    if (runtime.interview && scene->story) scene->story->interviewEnded(runtime.interview, false);
    if (view.speech && (runtime.interview || interview)) host.cutNpcSpeech(npcDefs[npc].id);
    runtime.interview = interview;
    view.speech = line.text;
    view.voice = npcDefs[npc].voice;
    view.speechRemaining = seconds;
    runtime.controlled = true;
}

bool Machine::Impl::cognitiveWalk(std::size_t npc) const {
    if (intelligenceProfiles.empty() || !intelligenceProfiles[npc]) return false;
    const auto& execution = npcRuntime[npc].cognition;
    return execution.phase == intelligence::Phase::Running && execution.rule &&
        intelligenceProfiles[npc]->rules[*execution.rule].action == intelligence::Action::Walk;
}

bool Machine::Impl::cognitiveSpeech(std::size_t npc) const {
    if (intelligenceProfiles.empty() || !intelligenceProfiles[npc]) return false;
    const auto& execution = npcRuntime[npc].cognition;
    return execution.phase == intelligence::Phase::Running && execution.rule &&
        intelligenceProfiles[npc]->rules[*execution.rule].action == intelligence::Action::Speak;
}

void Machine::Impl::reportIntelligenceController(std::size_t npc, intelligence::Reason owner,
                                                  std::optional<glm::vec3> destination) const {
    const auto& monitor = intelligenceMonitor;
    if (!monitor.controller) return;
    const auto& runtime = npcRuntime[npc];
    const auto& execution = runtime.cognition;
    const bool cognitive = owner == intelligence::Reason::Eligible;
    const intelligence::ControlTrace trace{
        cognitive && execution.rule ? std::string_view{intelligenceProfiles[npc]->rules[*execution.rule].id} : std::string_view{},
        owner, execution.serial, execution.phase, cognitive ? runtime.cognitionReason : owner,
        cognitive ? destination : std::nullopt};
    monitor.controller(monitor.context, npcDefs[npc].id, trace);
}

bool Machine::Impl::finishIntelligence(std::size_t npc, std::uint64_t serial, intelligence::Phase phase, Host* host,
                                       intelligence::Reason reason) {
    auto& runtime = npcRuntime[npc];
    auto& execution = runtime.cognition;
    if (!execution.finish(serial, phase)) return false;
    intelligencePulses[npc].dirty = true;
    const auto& rule = intelligenceProfiles[npc]->rules[*execution.rule];
    auto& view = npcViews[npc];
    if (rule.action == intelligence::Action::Walk) {
        endWalk(npc);
        runtime.node = Machine::kNoInstance;
        view.door = -1;
        view.rising = 0;
    } else {
        view.speech.reset();
        view.speechRemaining = 0;
        if (phase != intelligence::Phase::Completed && host) host->cutNpcSpeech(npcDefs[npc].id);
    }
    if (phase == intelligence::Phase::Completed && helpRule(rule) &&
        runtime.perception && runtime.perception->help)
        runtime.perception->help->fulfilled = true;
    if (phase == intelligence::Phase::Completed && rule.binding &&
        !rule.binding->mood.empty() && validMood(rule.binding->mood)) {
        view.mood = rule.binding->mood;
        runtime.controlled = true;
    }
    if (phase == intelligence::Phase::Failed) {
        if (reason == intelligence::Reason::Eligible) reason = intelligence::Reason::NavigationUnavailable;
        runtime.cognitionReason = reason;
    } else if (phase == intelligence::Phase::Interrupted && reason != intelligence::Reason::Eligible) {
        runtime.cognitionReason = reason;
    }
    if (intelligenceMonitor.result) {
        const intelligence::ControlTrace trace{rule.id, intelligence::Reason::Eligible, serial, phase,
            phase == intelligence::Phase::Completed ? intelligence::Reason::Eligible : reason, std::nullopt};
        intelligenceMonitor.result(intelligenceMonitor.context, npcDefs[npc].id, trace);
    }
    return true;
}

void Machine::Impl::stepIntelligence(std::size_t npc, Host& host, double seconds, std::optional<glm::vec3> observer,
                                     const std::optional<NpcPuppet>& puppet) {
    using namespace intelligence;
    if (intelligenceProfiles.empty() || !intelligenceProfiles[npc]) return;
    const auto& profile = *intelligenceProfiles[npc];
    const auto& def = npcDefs[npc];
    auto& runtime = npcRuntime[npc];
    auto& view = npcViews[npc];
    auto& execution = runtime.cognition;
    HelpRequest* help = runtime.perception && runtime.perception->help ? &*runtime.perception->help : nullptr;
    if (help) help->age = std::min(30.0, help->age + seconds);
    if (execution.phase == Phase::Running && execution.rule &&
        helpRule(profile.rules[*execution.rule]) && help &&
        help->age >= profile.rules[*execution.rule].binding->helpValidity) {
        finishIntelligence(npc, execution.serial, Phase::Failed, &host, Reason::ObservationExpired);
        return;
    }
    std::optional<People::State> body;
    if (scene && scene->people && scene->targets) {
        if (auto target = scene->targets->named(def.id)) body = scene->people->state(*target);
    }
    const bool walks = puppet || !body || (body->walks && body->condition != venn::Condition::Dead && !body->buried);
    const bool physical = !puppet && (view.pose == kFallPose || view.pose == "Carregado" || view.pose == "Morrendo" ||
        view.pose == "Deitado" || view.pose == "Dormindo" ||
        (body && (body->condition == venn::Condition::Dead || body->buried)));
    const bool explicitOrder = std::exchange(runtime.explicitOrder, false);
    Reason takeover = Reason::Eligible;
    if (physical) takeover = Reason::Physical;
    else if (puppet ? !puppet->free : host.npcBusy(def.id)) takeover = Reason::Reserved;
    else if (explicitOrder || (runtime.route.assigned && !cognitiveWalk(npc)) ||
             (view.speech && !cognitiveSpeech(npc))) takeover = Reason::Explicit;

    auto& pulse = intelligencePulses[npc];
    if (takeover == Reason::Eligible && execution.phase == Phase::Completed && execution.rule &&
        (!puppet || puppet->arrived == execution.serial)) {
        const auto& done = profile.rules[*execution.rule];
        if (done.binding && done.binding->stay > 0 && runtime.rested != execution.rule) {
            runtime.stayed += clockStep;
            if (runtime.stayed >= done.binding->stay * 60) {
                runtime.rested = execution.rule;
                pulse.dirty = true;
            }
        }
    }
    std::uint8_t level = 0;
    if (observer) {
        const double dx = double(view.feet.x) - observer->x;
        const double dz = double(view.feet.z) - observer->z;
        const double distanceSquared = dx * dx + dz * dz;
        level = distanceSquared <= 3.2 * 3.2 ? 0 :
                distanceSquared <= 48.0 * 48.0 ? 1 :
                distanceSquared <= 320.0 * 320.0 ? 2 : 3;
    }
    const double slot = std::floor(intelligenceTime * 60.0 + 1e-7);
    constexpr std::array<unsigned, 3> periods{6, 15, 60};
    const auto scheduleNext = [&] {
        const unsigned period = periods[level];
        const double offset = std::fmod(slot, double(period));
        const double delta = std::fmod(double(pulse.phase % period + period) - offset, double(period));
        pulse.next = slot + (delta > 0 ? delta : period);
    };
    bool due = false;
    if (pulse.level != level) {
        const auto previousLevel = pulse.level;
        due = level == 0;
        pulse.level = level;
        if (intelligenceMonitor.level)
            intelligenceMonitor.level(intelligenceMonitor.context, def.id, previousLevel == 255 ? level : previousLevel, level);
        if (level < 3) scheduleNext();
    } else if (level < 3 && slot >= pulse.next) {
        due = true;
        scheduleNext();
    }
    const bool changedOwner = std::exchange(pulse.owner, takeover) != takeover;
    if (!due && !changedOwner && !pulse.dirty &&
        !(takeover != Reason::Eligible && execution.phase == Phase::Running)) return;
    pulse.dirty = false;

    DecisionContext context{def, view, lugarDefs, host, host.navigator(), walks, help};
    context.puppet = puppet.has_value();
    if (runtime.rested) context.rested = &profile.rules[*runtime.rested];
    intelligence::Input input;
    input.conditions[std::size_t(intelligence::Condition::Walking)] = view.walking ? Truth::Yes : Truth::No;
    input.conditions[std::size_t(intelligence::Condition::OwnState)] = !body ? Truth::Unknown : walks ? Truth::Yes : Truth::No;
    input.conditions[std::size_t(intelligence::Condition::ClockBetween)] = Truth::Unknown;
    input.minute = clockMinute;
    input.takeover = takeover;
    input.context = &context;
    input.available = available;
    if (execution.phase == Phase::Running) input.current = execution.rule;

    const auto evaluate = [&](DecisionTrace& trace, bool selection) {
        trace.monitor = &intelligenceMonitor;
        trace.id = def.id;
        trace.profile = &profile;
        trace.selection = selection;
        if (intelligenceMonitor.evaluate)
            intelligenceMonitor.evaluate(intelligenceMonitor.context, true, def.id, profile, input, selection);
        const auto decision = decide(profile, input, Trace{&trace, traceRule,
            intelligenceMonitor.factor ? traceFactor : nullptr,
            selection && intelligenceMonitor.decision ? traceAdvantage : nullptr});
        if (intelligenceMonitor.evaluate)
            intelligenceMonitor.evaluate(intelligenceMonitor.context, false, def.id, profile, input, selection);
        return decision;
    };
    if (takeover == Reason::Eligible && execution.phase == Phase::Failed && execution.rule && !runtime.retryRoute) {
        DecisionTrace eligibility;
        eligibility.watched = execution.rule;
        evaluate(eligibility, false);
        if (!eligibility.watchedEligible) runtime.retryRoute = true;
        else {
            context.failed = &profile.rules[*execution.rule];
            context.filterFailed = true;
        }
    }
    DecisionTrace trace;
    const Decision decision = evaluate(trace, true);
    if (intelligenceMonitor.decision)
        intelligenceMonitor.decision(intelligenceMonitor.context, def.id, profile, decision, trace.advantage);
    if (takeover != Reason::Eligible) {
        if (execution.phase == Phase::Running) finishIntelligence(npc, execution.serial, Phase::Interrupted, &host, takeover);
        runtime.cognitionReason = takeover;
        if (changedOwner) reportIntelligenceController(npc, takeover, std::nullopt);
        return;
    }
    if (execution.phase == Phase::Completed && execution.rule && decision.rule != execution.rule)
        runtime.reconsiderCompleted = true;
    if (execution.phase == Phase::Running && decision.rule == execution.rule) {
        if (runtime.cognitionReason != Reason::PathBlocked) runtime.cognitionReason = Reason::Eligible;
        return;
    }
    if (execution.phase == Phase::Running) finishIntelligence(npc, execution.serial, Phase::Interrupted, &host);
    if (!decision.rule) {
        runtime.cognitionReason = trace.first;
        if (runtime.rested) { // Ninguém tomou a vez: ela volta a quem a cedeu.
            runtime.rested.reset();
            runtime.stayed = 0;
            pulse.dirty = true;
        }
        return;
    }
    if (execution.phase == Phase::Completed && execution.rule == decision.rule && !runtime.reconsiderCompleted) {
        runtime.cognitionReason = Reason::Eligible;
        return;
    }
    const auto& rule = profile.rules[*decision.rule];
    if (!execution.begin(*decision.rule)) return;
    runtime.stayed = 0;
    static const EventId decided = eventNamed("ia.decidiu");
    if (decided < listeners.size() && !listeners[decided].empty())
        scene->signals.push({.event = decided, .out = {Value{.text = def.id}, Value{.text = rule.id}}, .filter = rule.id});
    runtime.reconsiderCompleted = false;
    runtime.retryRoute = false;
    runtime.cognitionReason = Reason::Eligible;
    if (rule.action == Action::Walk) {
        const bool isHelp = helpRule(rule);
        const auto place = isHelp ? 0 : findDef(lugarDefs, rule.binding->target);
        glm::vec3 destination = isHelp ? host.npcCognitionLocal(help->observation.point) : lugarDefs[place].position;
        if (!isHelp && !puppet) {
            const auto stop = profileStop(npc, place, *context.navigator);
            if (!stop) {
                finishIntelligence(npc, execution.serial, Phase::Failed, &host, Reason::DestinationUnreachable);
                return;
            }
            destination = *stop;
        }
        const std::string_view id = isHelp ? std::string_view{} : std::string_view{rule.binding->target};
        if (puppet) {
            runtime.route.clear();
            runtime.route.assigned = true;
            runtime.destination = destination;
            runtime.destinationId = id;
            runtime.pace = rule.binding->pace;
            runtime.failTime = 0;
            runtime.owner = runtime.node = Machine::kNoInstance;
            runtime.controlled = true;
            if (intelligenceMonitor.controller) reportIntelligenceController(npc, Reason::Eligible, runtime.destination);
        } else if (!beginWalk(npc, destination, id, rule.binding->pace,
                       Machine::kNoInstance, Machine::kNoInstance, *context.navigator, isHelp))
            finishIntelligence(npc, execution.serial, Phase::Failed, &host);
        else if (intelligenceMonitor.controller)
            reportIntelligenceController(npc, Reason::Eligible, runtime.destination);
    } else {
        const auto& line = def.lines[findDef(def.lines, rule.binding->target)];
        const float seconds = def.voice ? host.speechSeconds(*def.voice, line.text, line.seconds) : line.seconds;
        beginSpeech(npc, line, seconds, host);
        if (intelligenceMonitor.controller)
            reportIntelligenceController(npc, Reason::Eligible, std::nullopt);
    }
}

} // namespace venn
