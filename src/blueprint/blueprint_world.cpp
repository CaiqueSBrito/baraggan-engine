#include "blueprint_machine.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace venn {

bool same(const Target& a, const Target& b) {
    if (a.kind != b.kind) return false;
    if (a.kind == Target::Kind::Point) return glm::length(a.point - b.point) <= .001f;
    return a.index == b.index && a.serial == b.serial;
}

SignalQueue::SignalQueue() {
    places_.reserve(kPlaces);
    text_.reserve(kText);
}

bool SignalQueue::fits(const Signal& signal) const {
    std::size_t text = signal.filter.size();
    for (const auto& value : signal.out) text += value.text.size();
    return places_.size() < kPlaces && text_.size() + text <= kText;
}

bool SignalQueue::push(const Signal& signal) {
    if (!fits(signal)) {
        if (!lost_) lost_ = signal.event;
        return false;
    }
    const auto keep = [&](std::string_view& text) {
        const std::size_t at = text_.size();
        text_.insert(text_.end(), text.begin(), text.end());
        text = {text_.data() + at, text.size()};
    };
    Signal& kept = places_.emplace_back(signal);
    keep(kept.filter);
    for (auto& value : kept.out) keep(value.text);
    return true;
}

const Signal* SignalQueue::next() { return read_ < places_.size() ? &places_[read_++] : nullptr; }

std::optional<EventId> SignalQueue::takeLost() { return std::exchange(lost_, std::nullopt); }

void SignalQueue::clear() {
    places_.clear();
    text_.clear();
    read_ = 0;
}

bool NodeCall::given(std::size_t pin) const { return frame_.given[pin]; }

double NodeCall::number(std::size_t pin, double otherwise) const {
    return frame_.given[pin] ? frame_.in[pin].number : otherwise;
}

bool NodeCall::flag(std::size_t pin, bool otherwise) const {
    return frame_.given[pin] ? frame_.in[pin].boolean : otherwise;
}

std::string_view NodeCall::text(std::size_t pin) const { return frame_.in[pin].text; }

Target NodeCall::target(std::size_t pin) const { return frame_.in[pin].target; }

Slot* NodeCall::slot(std::size_t pin) {
    if (pin < frame_.outs.size()) return &frame_.outs[pin];
    stop("o nó escreveu numa saída que não tem.");
    return nullptr;
}

void NodeCall::out(std::size_t pin, double value) {
    if (Slot* out = slot(pin)) out->value.number = value;
}

void NodeCall::out(std::size_t pin, bool value) {
    if (Slot* out = slot(pin)) out->value.boolean = value;
}

void NodeCall::out(std::size_t pin, std::string_view value) {
    if (value.size() > kMaxText) return stop("texto maior que 1024 bytes.");
    if (Slot* out = slot(pin)) out->text.assign(value);
}

void NodeCall::out(std::size_t pin, const Target& value) {
    if (Slot* out = slot(pin)) out->value.target = value;
}

void NodeCall::go(std::size_t exit) { frame_.exit = static_cast<int>(exit); }

Ticket NodeCall::park() {
    // Um só contador para todas as máquinas: o bilhete de uma partida nunca serve na seguinte.
    static std::uint32_t last = 0;
    if (++last == 0) ++last;
    frame_.parked = true;
    frame_.ticket.serial = last;
    return frame_.ticket;
}

void NodeCall::stop(std::string reason) {
    if (frame_.reason.empty()) frame_.reason = std::move(reason);
}

std::string_view NodeCall::owner() const { return frame_.owner; }

bool NodeCall::in(const Target& target, std::string_view group) const {
    return grouped(frame_.properties, *systems.targets, target, group);
}

void NodeCall::each(std::string_view group, const std::function<void(const Target&)>& visit) const {
    every(frame_.properties, *systems.targets, group, visit);
}

namespace blueprint_detail {

void every(const Properties& properties, const Targets& targets, std::string_view group,
           const std::function<void(const Target&)>& visit) {
    targets.each(group, visit);
    if (const auto owners = properties.find(group); owners != properties.end())
        for (const auto& [id, value] : owners->second)
            if (const auto target = targets.named(id); target && !targets.in(*target, group)) visit(*target);
}

bool grouped(const Properties& properties, const Targets& targets, const Target& target, std::string_view group) {
    if (!target) return false;
    if (targets.in(target, group)) return true;
    const auto owners = properties.find(group);
    if (owners == properties.end()) return false;
    // Pelo ID de cada dono, e não por `saved` do alvo: quem confere por quadro não pode alocar.
    return std::ranges::any_of(owners->second, [&](const auto& owner) {
        const auto named = targets.named(owner.first);
        return named && same(*named, target);
    });
}

} // namespace blueprint_detail

Targets* Machine::Impl::targets(Instance& instance, std::uint32_t nodeIndex) {
    if (!scene->targets) refuse(instance, nodeIndex, "esta cena não tem alvos. Remova o nó ou abra uma cena com alvos.");
    return scene->targets;
}

Clock* Machine::Impl::clock(Instance& instance, std::uint32_t nodeIndex) {
    if (!scene->clock)
        refuse(instance, nodeIndex, "esta cena não tem relógio. Desligue pelo_relogio ou abra uma cena com relógio.");
    return scene->clock;
}

bool Machine::Impl::action(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, ActionId& out) {
    const std::string_view name = read(instance, nodeIndex, slot).text;
    if (instance.halted) return false;
    if (!scene->actions) {
        refuse(instance, nodeIndex, "esta cena não tem ações do jogador. Remova o nó ou abra uma cena com jogador.");
        return false;
    }
    const auto found = scene->actions->find(name);
    if (!found) {
        refuse(instance, nodeIndex, "ação desconhecida: " + std::string(name) + ".");
        return false;
    }
    out = *found;
    return true;
}

bool Machine::Impl::alive(const Target& target) const {
    if (target.kind == Target::Kind::Point) return true;
    // Regra não tem lugar na cena; existe se a cena sabe o ID dela.
    if (target.kind == Target::Kind::Rule) return !scene->targets->saved(target).empty();
    return scene->targets->at(target).has_value();
}

std::string Machine::Impl::label(const Target& target) const {
    return target.kind == Target::Kind::Point ? "ponto" : scene->targets->saved(target);
}

void Machine::Impl::resolveSaved() {
    unresolved = false;
    const auto resolve = [&](Slot& slot) {
        if (slot.text.empty()) return;
        slot.value.target = scene->targets->named(slot.text).value_or(Target{});
        slot.text.clear();
    };
    for (auto& instance : instances) {
        const Program& program = *instance.program;
        for (std::size_t w = 0; w < instance.wires.size(); ++w) {
            Wire& wire = instance.wires[w];
            for (std::size_t i = 0; i < wire.data.size(); ++i)
                if (program.dataTypes[i] == PinType::Target) resolve(wire.data[i]);
            const Node& event = program.nodes[program.events[w].node];
            for (std::size_t i = 0; i < wire.queue.size(); ++i)
                if (program.dataTypes[event.data + i % event.dataCount] == PinType::Target) resolve(wire.queue[i]);
            for (auto& loop : wire.loops) std::ranges::for_each(loop.items, resolve);
            std::ranges::for_each(wire.inside, resolve);
            resolve(wire.aimed);
        }
    }
    // O save pode trazer números de quem já não está na cena.
    for (auto& [name, owners] : properties) {
        const auto first = authored.find(name);
        std::erase_if(owners, [&](const auto& owner) {
            return (first == authored.end() || !first->second.contains(owner.first)) && !scene->targets->named(owner.first);
        });
    }
    std::erase_if(properties, [](const auto& group) { return group.second.empty(); });
}

void Machine::Impl::gather(const Targets& targets, std::string_view group, glm::vec3 from, double radius) {
    found.clear();
    struct Search {
        const Targets& targets;
        std::vector<std::pair<double, Target>>& found;
        glm::vec3 from;
        double radius;
        void add(const Target& target) const {
            const auto at = targets.at(target);
            if (!at) return;
            const double metres = glm::length(*at - from);
            if (metres <= radius) found.emplace_back(metres, target);
        }
    } const search{targets, found, from, radius};
    every(properties, targets, group, [&search](const Target& target) { search.add(target); });
    std::ranges::sort(found, {}, &std::pair<double, Target>::first);
}

// alvo.escolher
void Machine::Impl::pick(Instance& instance, std::uint32_t nodeIndex) {
    const std::string_view group = read(instance, nodeIndex, 0).text;
    const Target close = read(instance, nodeIndex, 1).target;
    const Target away = read(instance, nodeIndex, 2).target;
    const double reach = number(instance, nodeIndex, 3, HUGE_VAL);
    if (instance.halted) return;
    const Targets& all = *scene->targets;
    const auto from = all.at(close);
    if (!from) return refuse(instance, nodeIndex, "o alvo " + label(close) + " não tem lugar na cena.");
    gather(all, group, *from, reach);
    if (const auto threat = away ? all.at(away) : std::nullopt) {
        for (auto& [score, target] : found) score -= glm::length(*all.at(target) - *threat);
        std::ranges::sort(found, {}, &std::pair<double, Target>::first);
    }
    const auto best = std::ranges::find_if(found, [&](const auto& entry) {
        return !same(entry.second, close) && all.reaches(close, entry.second);
    });
    const std::uint32_t out = instance.program->nodes[nodeIndex].data;
    instance.cache[out].value.boolean = best != found.end();
    instance.cache[out + 1].value.target = best != found.end() ? best->second : Target{};
}

bool Machine::Impl::startLoop(Instance& instance, Wire& wire, std::uint32_t nodeIndex) {
    const Targets* all = targets(instance, nodeIndex);
    if (!all) return false;
    const std::string_view group = read(instance, nodeIndex, 0).text;
    const Target center = given(instance, nodeIndex, 1) ? read(instance, nodeIndex, 1).target : all->player();
    const double radius = number(instance, nodeIndex, 2, HUGE_VAL);
    if (instance.halted) return false;
    const auto from = all->at(center);
    if (!from) {
        refuse(instance, nodeIndex, "o alvo " + label(center) + " não tem lugar na cena.");
        return false;
    }
    gather(*all, group, *from, radius);
    if (found.size() > 256) {
        refuse(instance, nodeIndex, "mais de 256 alvos no grupo " + std::string(group) + ". Diminua o raio.");
        return false;
    }
    Loop& loop = wire.loops[instance.program->nodes[nodeIndex].loop];
    loop.next = 0;
    loop.items.resize(found.size());
    for (std::size_t i = 0; i < found.size(); ++i) loop.items[i].value.target = found[i].second;
    return true;
}

// Põe o próximo que ainda existe na saída `alvo`; falso no fim da lista.
bool Machine::Impl::stepLoop(Instance& instance, Wire& wire, std::uint32_t nodeIndex) {
    if (!targets(instance, nodeIndex)) return false;
    const Node& node = instance.program->nodes[nodeIndex];
    Loop& loop = wire.loops[node.loop];
    while (loop.next < loop.items.size()) {
        const Target& target = loop.items[loop.next++].value.target;
        if (!target || !alive(target)) continue;
        wire.data[node.data].value.target = target;
        return true;
    }
    loop.items.clear();
    loop.next = 0;
    return false;
}

void Machine::Impl::storeProperty(const std::string& id, std::string_view name, double value) {
    const auto owners = properties.find(name);
    if (value != 0) {
        (owners != properties.end() ? owners->second : properties[std::string(name)])[id] = value;
    } else if (owners != properties.end()) {
        owners->second.erase(id);
        if (owners->second.empty()) properties.erase(owners);
    }
}

void Machine::Impl::setDeadline(const std::string& id, std::string_view name, double seconds, bool clocked) {
    std::erase_if(deadlines, [&](const Deadline& old) { return old.id == id && old.name == name; });
    if (seconds > 0) deadlines.push_back({id, std::string(name), seconds, clocked});
}

void Machine::Impl::expire(double seconds, double clockSeconds, Host& host) {
    for (auto& deadline : deadlines)
        if (!std::exchange(deadline.fresh, false)) deadline.remaining -= deadline.clocked ? clockSeconds : seconds;
    static const EventId due = eventNamed("alvo.venceu");
    if (!scene->clock) {
        for (const Deadline& lost : deadlines) {
            if (!lost.clocked) continue;
            const Signal signal{due, {}, lost.name, {}};
            for (const Listener& listener : listeners[due]) {
                Instance& instance = instances[listener.instance];
                if (instance.halted || !hears(instance, listener.wire, signal)) continue;
                refuse(instance, instance.program->events[listener.wire].node, kClockLost);
                break;
            }
        }
        std::erase_if(deadlines, [](const Deadline& deadline) { return deadline.clocked; });
    }
    // Um a um: quem ouve pode começar e cancelar outros. O que nasce agora vem com `fresh`.
    for (;;) {
        const auto first = std::ranges::find_if(deadlines, [](const Deadline& d) { return !d.fresh && d.remaining <= 0; });
        if (first == deadlines.end()) return;
        const Deadline over = std::move(*first);
        deadlines.erase(first);
        const auto target = scene->targets ? scene->targets->named(over.id) : std::nullopt;
        if (!target) continue;
        Signal signal{due, {}, over.name, *target};
        signal.out[0].target = *target;
        deliver(signal, host);
        drain(host);
    }
}

bool Machine::Impl::hears(Instance& instance, std::uint32_t wireIndex, const Signal& signal) {
    const EventInfo& event = instance.program->events[wireIndex];
    beginConsumption(instance, wireIndex);
    if (event.animatedNpc >= 0 && given(instance, event.node, event.animatedNpc)) {
        std::uint32_t npc = 0;
        if (!reference(instance, event.node, event.animatedNpc, npc) || npcDefs[npc].id != signal.out[0].text) return false;
    }
    if (event.filter >= 0 && given(instance, event.node, event.filter)) {
        const auto wanted = read(instance, event.node, event.filter).text;
        if (wanted != signal.filter && !(event.animatedNpc >= 0 && wanted.empty())) return false;
    }
    if (event.group >= 0 && given(instance, event.node, event.group)) {
        const Targets* all = targets(instance, event.node);
        const std::string_view group = read(instance, event.node, event.group).text;
        if (instance.halted || !grouped(properties, *all, signal.about, group)) return false;
    }
    return !instance.halted;
}

bool Machine::Impl::deliver(const Signal& signal, Host& host) {
    static const EventId ended = eventNamed("animacao.terminou"), interrupted = eventNamed("animacao.interrompida");
    if (signal.event == ended || signal.event == interrupted)
        finishAnimation(signal.out[0].text, static_cast<std::uint32_t>(signal.out[3].number), signal.event == ended, host);
    bool heard = false;
    for (const Listener& listener : listeners[signal.event]) {
        Instance& instance = instances[listener.instance];
        if (instance.halted || !hears(instance, listener.wire, signal)) continue;
        heard = true;
        Wire& wire = instance.wires[listener.wire];
        const std::uint32_t nodeIndex = instance.program->events[listener.wire].node;
        const std::size_t count = instance.program->nodes[nodeIndex].dataCount;
        if (!wire.waiting) {
            fireEvent(instance, listener.wire, host, std::span(signal.out).first(count));
        } else if (wire.queued == kQueue) {
            refuse(instance, nodeIndex, "mais de 8 eventos esperando. Diminua a espera deste blueprint.");
        } else {
            const std::size_t at = (wire.head + wire.queued) % kQueue * count;
            for (std::size_t i = 0; i < count; ++i)
                if (!store(instance, nodeIndex, wire.queue[at + i], signal.out[i])) break;
            ++wire.queued;
        }
    }
    return heard;
}

void Machine::Impl::drain(Host& host) {
    while (const Signal* signal = scene->signals.next()) deliver(*signal, host);
    if (const auto lost = scene->signals.takeLost())
        for (const Listener& listener : listeners[*lost]) {
            Instance& instance = instances[listener.instance];
            if (instance.halted) continue;
            refuse(instance, instance.program->events[listener.wire].node, "mais de 256 eventos, ou de 64 KiB de texto, num quadro.");
            break;
        }
}

bool Machine::Impl::awaits(ActionId action, const Actions* actions) const {
    return std::ranges::any_of(askers, [&](const Listener& asker) {
        const Instance& instance = instances[asker.instance];
        if (instance.halted) return false;
        const Program& program = *instance.program;
        const Input& wanted = inputAt(program, program.nodes[program.events[asker.wire].node], 0);
        // Ligada a outro nó ou desconhecida, só `request` resolve: ela lê o valor ou para a regra com a causa.
        if (wanted.kind != Input::Kind::Literal || !actions) return true;
        const auto found = actions->find(wanted.literal.text);
        return !found || *found == action;
    });
}

bool Machine::Impl::request(ActionId action, const Aim& aim, Host& host, bool early) {
    const Turn turn(*this, host);
    asked.clear();
    for (std::uint32_t i = 0; i < askers.size(); ++i) {
        Instance& instance = instances[askers[i].instance];
        if (instance.halted) continue;
        const EventInfo& event = instance.program->events[askers[i].wire];
        beginConsumption(instance, askers[i].wire);
        ActionId wanted{};
        if (!this->action(instance, event.node, 0, wanted) || wanted != action) continue;
        const double priority = number(instance, event.node, 3, 0);
        if (instance.halted || (priority > 100) != early) continue;
        if (given(instance, event.node, 1)) {
            const std::string_view group = read(instance, event.node, 1).text;
            const double reach = number(instance, event.node, 2, 2.2);
            const Targets* all = targets(instance, event.node);
            if (instance.halted) continue;
            if (!group.empty() && (aim.metres > reach || !grouped(properties, *all, aim.target, group))) continue;
        }
        asked.emplace_back(priority, i);
    }
    // `askers` já está na ordem de desempate.
    std::ranges::sort(asked, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    Value target;
    target.target = aim.target;
    bool taken = false;
    for (const auto& [priority, i] : asked) {
        Instance& instance = instances[askers[i].instance];
        Wire& wire = instance.wires[askers[i].wire];
        if (instance.halted) continue;
        taken = true;
        if (wire.waiting) break;
        wire.offered = true;
        wire.passed = false;
        const bool begun = begin(instance, askers[i].wire, std::span(&target, 1));
        if (begun) run(instance, askers[i].wire, host);
        wire.offered = false;
        if (begun && !wire.passed) break;
        taken = false;
    }
    drain(host);
    return taken;
}

bool Machine::complete(const Ticket& ticket, Host& host, const std::function<std::string_view()>& apply) {
    return impl_->resume(ticket, 0, host, {}, &apply);
}

bool Machine::Impl::resume(const Ticket& ticket, std::size_t exit, Host& host, std::span<const Value> out,
                           const std::function<std::string_view()>* apply) {
    if (!ticket.serial || ticket.instance >= instances.size()) return false;
    Instance& instance = instances[ticket.instance];
    if (instance.halted || ticket.wire >= instance.wires.size() || instance.wires[ticket.wire].ticket != ticket.serial)
        return false;
    const Turn turn(*this, host);
    Wire& wire = instance.wires[ticket.wire];
    const std::uint32_t nodeIndex = wire.stack.back();
    const Node& node = instance.program->nodes[nodeIndex];
    if (apply) {
        if (const auto cause = (*apply)(); !cause.empty()) {
            refuse(instance, nodeIndex, std::string(cause));
            return true;
        }
    }
    if (out.size() > node.dataCount || exit >= node.outCount) {
        refuse(instance, nodeIndex, "o sistema respondeu por uma saída que o nó não tem.");
        return true;
    }
    wire.stack.pop_back();
    wire.ticket = 0;
    wire.waiting = false;
    instance.node = nodeIndex;
    for (std::size_t i = 0; i < out.size(); ++i)
        if (!store(instance, nodeIndex, wire.data[node.data + i], out[i])) return true;
    if (pushOut(instance, wire, node, static_cast<std::uint8_t>(exit))) run(instance, ticket.wire, host);
    drain(host);
    return true;
}

// evento.entrou
void Machine::Impl::watchArea(Instance& instance, std::uint32_t wireIndex, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    const std::uint32_t nodeIndex = instance.program->events[wireIndex].node;
    beginConsumption(instance, wireIndex);
    const Target center = read(instance, nodeIndex, 0).target;
    const double radius = read(instance, nodeIndex, 1).number;
    const std::string_view group = read(instance, nodeIndex, 2).text;
    if (instance.halted) return;
    const Targets& all = *scene->targets;
    const auto from = all.at(center);
    if (!from) return refuse(instance, nodeIndex, "o alvo " + label(center) + " não tem lugar na cena.");
    gather(all, group, *from, radius);
    present.clear();
    for (const auto& [metres, target] : found)
        if (!same(target, center)) present.push_back(target);
    const auto contains = [](const auto& list, const Target& target) {
        return std::ranges::any_of(list, [&](const Slot& slot) { return same(slot.value.target, target); });
    };
    std::erase_if(wire.inside, [&](const Slot& slot) {
        return std::ranges::none_of(present, [&](const Target& target) { return same(slot.value.target, target); });
    });
    for (std::size_t i = 0; i < present.size() && !instance.halted && !wire.waiting; ++i) {
        if (contains(wire.inside, present[i])) continue;
        Value who;
        who.target = present[i];
        wire.inside.emplace_back().put(who);
        fireEvent(instance, wireIndex, host, std::span(&who, 1));
        drain(host);
    }
}

// mira.mudou
void Machine::Impl::watchAim(Instance& instance, std::uint32_t wireIndex, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    const std::uint32_t nodeIndex = instance.program->events[wireIndex].node;
    if (wire.waiting) return; // A mudança continua por avisar.
    const Targets* all = targets(instance, nodeIndex);
    if (!all) return;
    beginConsumption(instance, wireIndex);
    const Aim& aim = all->aim();
    const double reach = read(instance, nodeIndex, 0).number;
    const bool any = !given(instance, nodeIndex, 1);
    const std::string_view group = read(instance, nodeIndex, 1).text;
    const bool wide = !any && given(instance, nodeIndex, 2);
    const double angle = wide ? read(instance, nodeIndex, 2).number : 0;
    if (instance.halted) return;
    Target now{};
    if (wide) {
        const Target who = all->player();
        const auto near = [&](const auto& one) { return all->sees(who, one.second, float(reach), float(angle)); };
        gather(*all, group, *all->at(who), HUGE_VAL);
        if (const auto seen = std::ranges::find_if(found, near); seen != found.end()) now = seen->second;
    } else if (aim.target && aim.metres <= reach && (any || grouped(properties, *all, aim.target, group))) now = aim.target;
    const bool hit = bool(now);
    if (same(now, wire.aimed.value.target)) return;
    std::array<Value, 2> data;
    data[0].boolean = hit;
    data[1].target = hit ? now : wire.aimed.value.target; // Ao sair, diz de quem saiu.
    wire.aimed.value.target = now;
    fireEvent(instance, wireIndex, host, data);
    drain(host);
}

// relogio.chegou: conta quantas vezes a hora já passou, com o começo de agora nos dois lados, para que acertar a hora do
// dia não dispare nada.
void Machine::Impl::watchClock(Instance& instance, std::uint32_t wireIndex, std::optional<double> before, Host& host) {
    const std::uint32_t nodeIndex = instance.program->events[wireIndex].node;
    if (!scene->clock)
        return refuse(instance, nodeIndex, "esta cena não tem relógio. Tire este nó ou abra uma cena com relógio.");
    beginConsumption(instance, wireIndex);
    const double hour = read(instance, nodeIndex, 0).number;
    if (instance.halted || !before) return;
    const double first = scene->clock->start() - hour;
    if (std::floor((first + *clockAt) / 86400) <= std::floor((first + *before) / 86400)) return;
    fireEvent(instance, wireIndex, host);
    drain(host);
}

// acao.segurar
void Machine::Impl::hold(Instance& instance, std::uint32_t wireIndex, double seconds, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    if (std::exchange(wire.fresh, false)) return;
    const std::uint32_t nodeIndex = wire.stack.back();
    instance.node = nodeIndex;
    bool kept = scene->actions && scene->actions->held(wire.action);
    if (kept && wire.held) {
        const Aim& aim = scene->targets->aim();
        const auto hand = scene->targets->at(scene->targets->player()), at = scene->targets->at(wire.held);
        // Na mira, vale a superfície: o centro de uma coisa grande fica mais longe.
        const double metres = !hand || !at ? HUGE_VAL
            : same(aim.target, wire.held) ? aim.metres : glm::length(*at - *hand);
        kept = metres <= wire.reach;
    }
    wire.remaining -= seconds;
    if (kept && wire.remaining > 0) return;
    wire.stack.pop_back();
    wire.waiting = wire.holding = false;
    if (pushOut(instance, wire, instance.program->nodes[nodeIndex], kept ? 0 : 1)) run(instance, wireIndex, host);
    drain(host);
}

} // namespace venn
