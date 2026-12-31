#include "blueprint_machine.hpp"
#include "../intelligence/help_save.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <set>
#include <utility>

namespace venn {
namespace {

using Json = nlohmann::json;

constexpr std::pair<intelligence::Phase, std::string_view> phases[] = {
    {intelligence::Phase::Running, "em_curso"}, {intelligence::Phase::Completed, "concluida"},
    {intelligence::Phase::Failed, "falhou"}, {intelligence::Phase::Interrupted, "interrompida"}
};
constexpr std::pair<intelligence::Reason, std::string_view> reasons[] = {
    {intelligence::Reason::Eligible, "eligible"}, {intelligence::Reason::Physical, "physical"},
    {intelligence::Reason::Reserved, "reserved"}, {intelligence::Reason::Explicit, "explicit"},
    {intelligence::Reason::MissingBinding, "missing_binding"}, {intelligence::Reason::TargetUnavailable, "target_unavailable"},
    {intelligence::Reason::NavigationUnavailable, "navigation_unavailable"},
    {intelligence::Reason::CapabilityUnavailable, "capability_unavailable"},
    {intelligence::Reason::ConditionUnknown, "condition_unknown"}, {intelligence::Reason::ConditionFalse, "condition_false"},
    {intelligence::Reason::StateUnavailable, "state_unavailable"},
    {intelligence::Reason::ObservationMissing, "observation_missing"},
    {intelligence::Reason::ObservationExpired, "observation_expired"},
    {intelligence::Reason::StayFinished, "stay_finished"},
    {intelligence::Reason::PathBlocked, "path_blocked"},
    {intelligence::Reason::DestinationUnreachable, "destination_unreachable"}
};

template<class T, std::size_t N>
std::string_view savedName(T value, const std::pair<T, std::string_view> (&names)[N]) {
    for (const auto& [entry, name] : names) if (entry == value) return name;
    fail("Estado cognitivo inválido");
    return {};
}

template<class T, std::size_t N>
T savedValue(const Json& value, const std::string& where, const std::pair<T, std::string_view> (&names)[N]) {
    if (value.is_string())
        for (const auto& [entry, name] : names)
            if (value.get_ref<const std::string&>() == name) return entry;
    fail(where + ": valor inválido");
    return names[0].first;
}

glm::vec3 localPosition(const Json& value, const std::string& where, const OriginFrame& origin, std::size_t width = 3) {
    if (!value.is_array() || value.size() != width) fail(where + ": esperado [x, y, z]");
    return origin.toLocal(GlobalPoint{{numberLiteral(value[0],where),numberLiteral(value[1],where),numberLiteral(value[2],where)}}).value;
}

// O ID; ponto como [x, y, z, nx, ny, nz]; nulo sem alvo.
Json jsonOf(const Slot& slot, const Targets* targets, const OriginFrame& origin) {
    if (!slot.text.empty()) return slot.text; // Lido de um save e ainda não procurado na cena.
    const Target& target = slot.value.target;
    if (target.kind == Target::Kind::Point) {
        const auto p = origin.toGlobal(LocalPoint{target.point}).value;
        return {p.x,p.y,p.z,target.normal.x,target.normal.y,target.normal.z};
    }
    if (!target || !targets) return nullptr;
    return targets->saved(target);
}

Json jsonOf(const Slot& slot, PinType type, const Targets* targets, const OriginFrame& origin) {
    switch (type) {
    case PinType::Number: return slot.value.number;
    case PinType::Bool: return slot.value.boolean;
    case PinType::Text: return slot.text;
    default: return jsonOf(slot, targets, origin);
    }
}

// Põe o valor em `slot`; o ID de um alvo fica no texto até o primeiro avanço.
void load(const Json& value, PinType type, const std::string& where, Slot& slot, const OriginFrame& origin) {
    switch (type) {
    case PinType::Number: slot.value.number = numberLiteral(value, where); return;
    case PinType::Bool:
        if (!value.is_boolean()) fail(where + ": valor incompatível com o tipo bool");
        slot.value.boolean = value.get<bool>();
        return;
    case PinType::Text:
        if (!value.is_string()) fail(where + ": valor incompatível com o tipo text");
        slot.text = value.get_ref<const std::string&>();
        if (slot.text.size() > kMaxText) fail(where + ": texto maior que 1024 bytes");
        return;
    default: break;
    }
    if (value.is_null()) return;
    if (value.is_string()) {
        slot.text = value.get_ref<const std::string&>();
        return;
    }
    if (!value.is_array() || value.size() != 6) fail(where + ": alvo inválido: " + display(value));
    slot.value.target.kind = Target::Kind::Point;
    slot.value.target.point = localPosition(value,where,origin,6);
    for (int i = 0; i < 3; ++i)
        slot.value.target.normal[i] = static_cast<float>(numberLiteral(value[i + 3], where));
}

bool blank(const Json& value) { return value.is_null() || value == 0 || value == false || value == ""; }

// Tipo da variável, para gravar e ler.
Json variablesOf(const Instance& instance, const OriginFrame& origin) {
    Json out = Json::object();
    const auto& variables = instance.program->variables;
    for (std::size_t i = 0; i < variables.size(); ++i)
        if (!variables[i].shared) out[variables[i].name] = jsonOf(instance.variables[i], variables[i].type, nullptr, origin);
    return out;
}

// O que corre num fio que espera: pilha, dados e voltas.
void saveWire(const Instance& instance, std::size_t w, const Targets* targets, Json& saved, const OriginFrame& origin) {
    const Program& program = *instance.program;
    const Wire& wire = instance.wires[w];
    const std::uint32_t eventNode = program.events[w].node;
    const std::string& id = program.ids[eventNode];
    const bool interval = program.events[w].op == Op::Interval;
    if (interval || wire.waiting) {
        Json entry = Json::object();
        if (interval) entry["intervalo"] = wire.elapsed;
        if (wire.waiting) {
            // Quem espera um sistema ou segura uma ação roda de novo ao voltar: o nó está no topo da pilha.
            const bool again = wire.ticket || wire.holding || wire.animation;
            entry["espera"] = again ? 0. : wire.remaining;
            if (wire.animation) entry["animacao"] = {{"npc", wire.animation->npc}, {"execucao", wire.animation->execution}};
            if (wire.clocked) entry["relogio"] = true;
            Json stack = Json::array();
            for (auto it = wire.stack.rbegin(); it != wire.stack.rend(); ++it) {
                const std::string& node = program.ids[*it & ~kContinues];
                stack.push_back(*it & kContinues ? Json{{"no", node}, {"continua", true}} : Json(node));
            }
            entry["pilha"] = std::move(stack);
        }
        saved["fios"][id] = std::move(entry);
    }
    if (wire.waiting) {
        for (std::size_t n = 0; n < program.nodes.size(); ++n) {
            const Node& node = program.nodes[n];
            if (isValue(node.op)) continue;
            std::size_t slot = node.data;
            for (const auto& pin : node.spec->outputs) {
                if (pin.type == PinType::Exec) continue;
                if (Json value = jsonOf(wire.data[slot++], pin.type, targets, origin); !blank(value))
                    saved["dados"][id][program.ids[n] + "." + std::string(pin.name)] = std::move(value);
            }
            if (node.op != Op::ForEach || wire.loops[node.loop].items.empty()) continue;
            Json left = Json::array();
            const Loop& loop = wire.loops[node.loop];
            for (std::size_t i = loop.next; i < loop.items.size(); ++i)
                if (Json value = jsonOf(loop.items[i], targets, origin); !blank(value)) left.push_back(std::move(value));
            saved["voltas"][id][program.ids[n]] = std::move(left);
        }
        const Node& event = program.nodes[eventNode];
        for (std::size_t k = 0; k < wire.queued; ++k) {
            Json fact = Json::array();
            for (std::size_t i = 0; i < event.dataCount; ++i)
                fact.push_back(jsonOf(wire.queue[(wire.head + k) % kQueue * event.dataCount + i],
                                      program.dataTypes[event.data + i], targets, origin));
            saved["fila"][id].push_back(std::move(fact));
        }
    }
    for (const Slot& slot : wire.inside)
        if (Json value = jsonOf(slot, targets, origin); !blank(value)) saved["dentro"][id].push_back(std::move(value));
    if (Json value = jsonOf(wire.aimed, targets, origin); !blank(value)) saved["mira"][id] = std::move(value);
}

std::uint32_t nodeNamed(const Program& program, const Json& id, const std::string& where) {
    const auto found = id.is_string() ? std::ranges::find(program.ids, id.get_ref<const std::string&>()) : program.ids.end();
    if (found == program.ids.end()) fail(where + ": nó desconhecido: " + display(id));
    return static_cast<std::uint32_t>(found - program.ids.begin());
}

// Fio do evento `id`.
std::uint32_t wireNamed(const Program& program, const std::string& id, const std::string& where) {
    const auto node = std::ranges::find(program.ids, id);
    if (node == program.ids.end() || !isEvent(program.nodes[node - program.ids.begin()].op))
        fail(where + ": fio desconhecido: " + id);
    return program.nodes[node - program.ids.begin()].wire;
}

const Json& listOf(const Json& value, const std::string& where) {
    if (!value.is_array()) fail(where + ": esperado uma lista");
    return value;
}

void loadWires(const Json& saved, const std::string& where, Instance& instance, const OriginFrame& origin) {
    const Program& program = *instance.program;
    checkObject(saved["fios"], where + ".fios");
    for (const auto& [name, entry] : saved["fios"].items()) {
        const std::uint32_t w = wireNamed(program, name, where);
        const std::string here = where + ", fio " + name;
        checkFields(entry, here, {}, {"intervalo", "espera", "pilha", "relogio", "animacao"});
        if (entry.contains("animacao") && !entry.contains("espera")) fail(here + ": animação sem espera");
        Wire& wire = instance.wires[w];
        const auto seconds = [&](const char* field, const char* problem) {
            if (!entry[field].is_number() || !std::isfinite(entry[field].get<double>()) || entry[field].get<double>() < 0)
                fail(here + ": " + problem);
            return entry[field].get<double>();
        };
        if (entry.contains("intervalo")) {
            if (program.events[w].op != Op::Interval) fail(here + ": intervalo em fio que não é de intervalo");
            wire.elapsed = seconds("intervalo", "intervalo inválido");
        }
        if (entry.contains("espera") != entry.contains("pilha"))
            fail(here + (entry.contains("pilha") ? ": pilha sem espera" : ": espera sem pilha"));
        if (!entry.contains("espera")) continue;
        wire.waiting = true;
        wire.remaining = seconds("espera", "espera inválida");
        wire.clocked = entry.value("relogio", false);
        listOf(entry["pilha"], here + ".pilha");
        const Json& stack = entry["pilha"];
        if (stack.size() > program.stackCapacity) fail(here + ": pilha excede o limite do blueprint");
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            const bool continues = it->is_object();
            if (continues) checkFields(*it, here + ".pilha", {"no", "continua"});
            const std::uint32_t node = nodeNamed(program, continues ? (*it)["no"] : *it, here + ".pilha");
            const Op op = program.nodes[node].op;
            if (!isExecutable(op) || (continues && op != Op::ForEach))
                fail(here + ": nó da pilha não executa: " + program.ids[node]);
            wire.stack.push_back(continues ? node | kContinues : node);
        }
        if (const auto animation = entry.find("animacao"); animation != entry.end()) {
            checkFields(*animation, here + ".animacao", {"npc", "execucao"});
            const auto& execution = animation->at("execucao");
            if (wire.stack.empty() || program.nodes[wire.stack.back() & ~kContinues].op != Op::AnimationWait ||
                wire.clocked || wire.remaining != 0 || !execution.is_number_unsigned() || execution == 0 || execution > UINT32_MAX)
                fail(here + ": espera de animação inválida");
            wire.animation = AnimationWait{requireId(animation->at("npc"), here + ".animacao.npc"), execution.get<std::uint32_t>()};
        }
    }
    if (const auto all = saved.find("dados"); all != saved.end()) {
        checkObject(*all, where + ".dados");
        for (const auto& [name, values] : all->items()) {
            Wire& wire = instance.wires[wireNamed(program, name, where + ".dados")];
            checkObject(values, where + ".dados." + name);
            for (const auto& [output, value] : values.items()) {
                const std::string here = where + ".dados." + name + "." + output;
                const auto dot = output.rfind('.');
                const Node& node = program.nodes[nodeNamed(program, output.substr(0, dot), here)];
                std::size_t slot = node.data;
                const auto& pins = node.spec->outputs;
                const auto pin = std::ranges::find(pins, std::string_view(output).substr(dot + 1), &PinSpec::name);
                if (isValue(node.op) || pin == pins.end() || pin->type == PinType::Exec) fail(here + ": saída desconhecida");
                slot += std::ranges::count_if(pins.begin(), pin, [](const PinSpec& p) { return p.type != PinType::Exec; });
                load(value, pin->type, here, wire.data[slot], origin);
            }
        }
    }
    if (const auto all = saved.find("voltas"); all != saved.end()) {
        checkObject(*all, where + ".voltas");
        for (const auto& [name, loops] : all->items()) {
            Wire& wire = instance.wires[wireNamed(program, name, where + ".voltas")];
            checkObject(loops, where + ".voltas." + name);
            for (const auto& [id, left] : loops.items()) {
                const std::string here = where + ".voltas." + name + "." + id;
                const Node& node = program.nodes[nodeNamed(program, id, here)];
                if (node.op != Op::ForEach) fail(here + ": o nó não percorre grupo");
                for (const auto& item : listOf(left, here))
                    load(item, PinType::Target, here, wire.loops[node.loop].items.emplace_back(), origin);
            }
        }
    }
    if (const auto all = saved.find("fila"); all != saved.end()) {
        checkObject(*all, where + ".fila");
        for (const auto& [name, facts] : all->items()) {
            const std::string here = where + ".fila." + name;
            const std::uint32_t w = wireNamed(program, name, here);
            Wire& wire = instance.wires[w];
            const Node& event = program.nodes[program.events[w].node];
            if (event.op != Op::Fact || listOf(facts, here).size() > kQueue) fail(here + ": fila inválida");
            for (const auto& fact : facts) {
                if (listOf(fact, here).size() != event.dataCount) fail(here + ": fato inválido");
                for (std::size_t i = 0; i < event.dataCount; ++i)
                    load(fact[i], program.dataTypes[event.data + i], here, wire.queue[wire.queued * event.dataCount + i], origin);
                ++wire.queued;
            }
        }
    }
    if (const auto all = saved.find("dentro"); all != saved.end()) {
        checkObject(*all, where + ".dentro");
        for (const auto& [name, who] : all->items()) {
            const std::string here = where + ".dentro." + name;
            const std::uint32_t w = wireNamed(program, name, here);
            if (program.events[w].op != Op::Entered) fail(here + ": o nó não vigia área");
            for (const auto& item : listOf(who, here))
                load(item, PinType::Target, here, instance.wires[w].inside.emplace_back(), origin);
        }
    }
    if (const auto all = saved.find("mira"); all != saved.end()) {
        checkObject(*all, where + ".mira");
        for (const auto& [name, target] : all->items()) {
            const std::string here = where + ".mira." + name;
            const std::uint32_t w = wireNamed(program, name, here);
            if (program.events[w].op != Op::AimChanged) fail(here + ": o nó não vigia a mira");
            load(target, PinType::Target, here, instance.wires[w].aimed, origin);
        }
    }
}

void loadObject(const Json& saved, const std::string& where, Instance& instance, const OriginFrame& origin) {
    const Program& program = *instance.program;
    checkFields(saved, where, {"grafo", "impressao", "iniciado", "parado", "variaveis", "fios", "uma_vez"},
                {"perto", "regra", "dados", "voltas", "dentro", "fila", "mira"});
    if (!saved["grafo"].is_string() || saved["grafo"].get_ref<const std::string&>() != program.name)
        fail(where + ": o grafo salvo não corresponde: " + display(saved["grafo"]));
    if (!saved["impressao"].is_string() || saved["impressao"].get_ref<const std::string&>() != hex64(program.fingerprint))
        fail(where + ": o grafo mudou desde o salvamento");
    for (const char* field : {"iniciado", "parado"})
        if (!saved[field].is_boolean()) fail(where + "." + field + ": esperado verdadeiro ou falso");
    instance.started = saved["iniciado"].get<bool>();
    instance.halted = saved["parado"].get<bool>();

    if (const auto near = saved.find("perto"); near != saved.end())
        for (const auto& id : listOf(*near, where + ".perto")) {
            const Node& node = program.nodes[nodeNamed(program, id, where + ".perto")];
            if (node.op != Op::NpcNear) fail(where + ".perto: nó desconhecido: " + display(id));
            instance.near[node.wire] = 1;
        }

    const Json& variables = saved["variaveis"];
    checkObject(variables, where + ".variaveis");
    std::size_t own = 0;
    for (std::size_t v = 0; v < program.variables.size(); ++v) {
        const Variable& variable = program.variables[v];
        if (variable.shared) continue;
        ++own;
        const auto it = variables.find(variable.name);
        if (it == variables.end()) fail(where + ": variável ausente: " + variable.name);
        load(*it, variable.type, where + ".variaveis." + variable.name, instance.variables[v], origin);
    }
    if (variables.size() != own) fail(where + ".variaveis: variáveis diferentes do grafo");

    loadWires(saved, where, instance, origin);

    for (const auto& id : listOf(saved["uma_vez"], where + ".uma_vez")) {
        const Node& node = program.nodes[nodeNamed(program, id, where + ".uma_vez")];
        if (node.once == Machine::kNoInstance) fail(where + ": uma_vez desconhecido: " + display(id));
        instance.once[node.once] = 1;
    }
}

} // namespace

bool Machine::Impl::timed() const {
    if (std::ranges::any_of(deadlines, &Deadline::clocked)) return true;
    for (const Instance& instance : instances) {
        if (std::ranges::any_of(instance.wires, [](const Wire& wire) { return wire.waiting && wire.clocked; })) return true;
        const Program& program = *instance.program;
        for (const EventInfo& event : program.events) {
            if (event.op == Op::ClockReached) return true;
            if (event.op != Op::Interval) continue;
            const Input& clocked = inputAt(program, program.nodes[event.node], 1);
            if (clocked.kind == Input::Kind::Literal ? clocked.literal.boolean : clocked.kind != Input::Kind::None) return true;
        }
    }
    return false;
}

void Machine::save(nlohmann::json& out, const Targets* targets, const OriginFrame& origin) const {
    out = Json::object();
    out["versao"] = 3;
    Json objects = Json::object();
    for (const auto& instance : impl_->instances) {
        const Program& program = *instance.program;
        Json saved = {{"grafo", program.name}, {"impressao", hex64(program.fingerprint)}, {"iniciado", instance.started},
                      {"parado", instance.halted}, {"variaveis", variablesOf(instance, origin)}, {"fios", Json::object()},
                      {"uma_vez", Json::array()}};
        if (instance.rule) saved["regra"] = true;
        for (std::size_t w = 0; w < program.events.size(); ++w) saveWire(instance, w, targets, saved, origin);
        for (std::size_t k = 0; k < program.onceNodes.size(); ++k)
            if (instance.once[k]) saved["uma_vez"].push_back(program.ids[program.onceNodes[k]]);
        for (std::size_t w = 0; w < program.events.size(); ++w)
            if (program.events[w].op == Op::NpcNear && instance.near[w])
                saved["perto"].push_back(program.ids[program.events[w].node]);
        objects[instance.object] = std::move(saved);
    }
    out["objetos"] = std::move(objects);
    if (impl_->clockAt && impl_->timed()) out["relogio"] = *impl_->clockAt;
    for (std::size_t i = 0; i < impl_->common.size(); ++i)
        out["partida"][impl_->commonNames[i]] = jsonOf(impl_->common[i], impl_->commonTypes[i], nullptr, origin);
    // Só o que mudou da autoria; zero é o que a partida apagou.
    for (const auto& [name, owners] : impl_->properties)
        for (const auto& [id, value] : owners) {
            const auto first = impl_->authored.find(name);
            if (first == impl_->authored.end() || !first->second.contains(id) || first->second.at(id) != value)
                out["alvos"][id][name] = value;
        }
    for (const auto& [name, owners] : impl_->authored)
        for (const auto& [id, value] : owners)
            if (property(id, name) == 0) out["alvos"][id][name] = 0.;
    for (const auto& deadline : impl_->deadlines) {
        Json entry = {{"alvo", deadline.id}, {"nome", deadline.name}, {"resta", std::max(0., deadline.remaining)}};
        if (deadline.clocked) entry["relogio"] = true;
        out["prazos"].push_back(std::move(entry));
    }
    auto npcs = Json::object();
    for (std::size_t index = 0; index < impl_->npcDefs.size(); ++index) {
        const NpcRuntime& runtime = impl_->npcRuntime[index];
        Json help;
        if (runtime.perception && runtime.perception->help) {
            const auto& request = *runtime.perception->help;
            const auto& observation = request.observation;
            const auto& point = observation.point.value;
            help = {{"formato", 1}, {"instante", observation.at}, {"idade", request.age}, {"confianca", observation.confidence},
                    {"ponto", {point.x, point.y, point.z}}, {"fonte", observation.source}, {"cumprido", request.fulfilled}};
        }
        if (!runtime.controlled && !runtime.cognition.serial) {
            // Sem decisão guardada não há revisão a comparar: o pedido passageiro do corpo emprestado não vai ao arquivo.
            if (!help.is_null() && !runtime.borrowed) {
                out["versao"] = intelligence::transientHelpVersion;
                out[intelligence::transientHelpKey][impl_->npcDefs[index].id] = std::move(help);
            }
            continue;
        }
        const NpcState& view = impl_->npcViews[index];
        auto saved = Json::object();
        const auto pes = origin.toGlobal(LocalPoint{view.feet}).value;
        saved["pes"] = {pes.x,pes.y,pes.z};
        saved["giro"] = view.yaw;
        saved["andando"] = runtime.route.assigned;
        saved["pose"] = view.pose;
        saved["pose_segundos"] = view.poseSeconds;
        if (!help.is_null()) saved["percepcao_ajuda"] = std::move(help);
        if (runtime.cognition.serial) {
            const auto& profile = *impl_->intelligenceProfiles[index];
            saved["cognicao"] = {{"formato", 1}, {"perfil", profile.id}, {"revisao", profile.revision},
                {"regra", profile.rules[*runtime.cognition.rule].id}, {"serial", runtime.cognition.serial},
                {"fase", savedName(runtime.cognition.phase, phases)}, {"rearmar", runtime.reconsiderCompleted},
                {"motivo", savedName(runtime.cognitionReason, reasons)}};
            if (runtime.stayed > 0) saved["cognicao"]["permanencia"] = runtime.stayed;
            if (runtime.rested) saved["cognicao"]["cedeu"] = profile.rules[*runtime.rested].id;
            if (runtime.borrowed) saved["cognicao"]["emprestado"] = true;
        }
        if (view.push != glm::vec3{}) saved["empurrao"] = {view.push.x, view.push.y, view.push.z};
        if (!view.mood.empty()) saved["humor"] = view.mood;
        if (!view.gesture.empty()) saved["gesto"] = view.gesture;
        if (!view.movement.empty()) saved["movimento"] = view.movement;
        if (!(view.marks == impl_->npcDefs[index].marks)) saved["marcas"] = jsonOf(view.marks);
        if (view.speech && !runtime.interview) {
            saved["fala"] = *view.speech;
            saved["fala_restante"] = view.speechRemaining;
        }
        if (runtime.route.assigned) {
            saved["lugar"] = runtime.destinationId;
            const auto destino = origin.toGlobal(LocalPoint{runtime.destination}).value;
            saved["destino"] = {destino.x,destino.y,destino.z};
            if (runtime.owner < impl_->instances.size())
                saved["dono"] = impl_->instances[runtime.owner].object;
            if (runtime.pace != 1) saved["ritmo"] = runtime.pace;
            auto route = Json::object();
            auto points = Json::array();
            for (const auto& point : runtime.route.points) {
                const auto p = origin.toGlobal(LocalPoint{point.p}).value;
                points.push_back({p.x,p.y,p.z,point.climb});
            }
            route["pontos"] = std::move(points);
            route["proximo"] = runtime.route.next;
            route["espera"] = runtime.route.retry;
            saved["rota"] = std::move(route);
        }
        npcs[impl_->npcDefs[index].id] = std::move(saved);
    }
    if (!npcs.empty()) out["npcs"] = std::move(npcs);
}

void Machine::restore(const nlohmann::json& in, const OriginFrame& origin) {
    const std::string root = "Estado dos blueprints";
    std::vector<Instance> staged = impl_->instances;
    for (auto& instance : staged) instance.reset();
    if (in.is_null()) {
        for (auto& instance : staged) instance.started = instance.rule;
        impl_->common = impl_->commonInitial;
        impl_->properties = impl_->authored;
        impl_->deadlines.clear();
        for (std::size_t i = 0; i < impl_->npcDefs.size(); ++i) {
            impl_->npcViews[i] = impl_->npcDefs[i].initial();
            impl_->npcRuntime[i] = {};
        }
        impl_->adopt(std::move(staged));
        return;
    }
    checkFields(in, root, {"versao", "objetos"}, {"npcs", "partida", "alvos", "prazos", "relogio", intelligence::transientHelpKey});
    const auto& format = in["versao"];
    if (!format.is_number_integer() || format < 1 || format > intelligence::transientHelpVersion ||
        (in.contains(intelligence::transientHelpKey) && format != intelligence::transientHelpVersion))
        fail(root + ": versão desconhecida: " + display(in["versao"]));
    checkObject(in["objetos"], root + ".objetos");

    std::set<std::string> dropped; // Regras do arquivo que a cena não tem mais.
    for (const auto& [id, saved] : in["objetos"].items()) {
        if (impl_->byObject.contains(id)) continue;
        checkObject(saved, root + ".objetos." + id);
        if (!saved.value("regra", false)) fail(root + ": objeto desconhecido no salvamento: " + id);
        dropped.insert(id);
    }
    for (auto& instance : staged) {
        const std::string where = "Blueprint " + instance.program->name + ", objeto " + instance.object;
        const auto saved = in["objetos"].find(instance.object);
        if (saved != in["objetos"].end()) loadObject(*saved, where, instance, origin);
        else if (instance.rule) instance.started = true;
        else fail(where + ": estado ausente no salvamento");
    }

    std::vector<Slot> common = impl_->commonInitial;
    if (const auto all = in.find("partida"); all != in.end()) {
        checkObject(*all, root + ".partida");
        for (std::size_t i = 0; i < common.size(); ++i)
            if (const auto it = all->find(impl_->commonNames[i]); it != all->end())
                load(*it, impl_->commonTypes[i], root + ".partida." + impl_->commonNames[i], common[i], origin);
    }
    Properties properties = impl_->authored;
    if (const auto all = in.find("alvos"); all != in.end()) {
        checkObject(*all, root + ".alvos");
        for (const auto& [id, values] : all->items()) {
            checkObject(values, root + ".alvos." + id);
            for (const auto& [name, raw] : values.items()) {
                const double value = numberLiteral(raw, root + ".alvos." + id + "." + name);
                if (value != 0) properties[name][id] = value;
                else if (const auto owners = properties.find(name); owners != properties.end()) {
                    owners->second.erase(id);
                    if (owners->second.empty()) properties.erase(owners);
                }
            }
        }
    }
    std::vector<Deadline> deadlines;
    if (const auto all = in.find("prazos"); all != in.end())
        for (const auto& entry : listOf(*all, root + ".prazos")) {
            const std::string where = root + ".prazos";
            checkFields(entry, where, {"alvo", "nome", "resta"}, {"relogio"});
            if (!entry["nome"].is_string()) fail(where + ".nome: esperado texto");
            Deadline deadline{requireId(entry["alvo"], where), entry["nome"].get<std::string>(),
                              numberLiteral(entry["resta"], where + ".resta"), entry.value("relogio", false), false};
            deadlines.push_back(std::move(deadline));
        }

    std::optional<double> clockAt; // Sem ele, o primeiro avanço não conta tempo de relógio.
    if (const auto at = in.find("relogio"); at != in.end()) clockAt = numberLiteral(*at, root + ".relogio");

    std::vector<NpcState> stagedViews;
    std::vector<NpcRuntime> stagedRuntime(impl_->npcDefs.size());
    stagedViews.reserve(impl_->npcDefs.size());
    for (const auto& def : impl_->npcDefs) stagedViews.push_back(def.initial());
    const auto loadHelp = [&](std::size_t index, const Json& raw, const std::string& at, bool transient = false) {
        if (!impl_->intelligencePackage || impl_->intelligenceProfiles.empty() || !impl_->intelligenceProfiles[index])
            fail(at + ": NPC sem perfil de inteligência");
        const auto* subject = impl_->intelligencePackage->subject(impl_->npcDefs[index].id);
        const auto help = intelligence::readHelpSnapshot(raw, at, [&](std::string_view source) {
            return subject && std::binary_search(subject->voices.begin(), subject->voices.end(), source);
        }, transient);
        auto& runtime = stagedRuntime[index];
        runtime.perception = std::make_unique<NpcPerception>();
        runtime.perception->help = HelpRequest{
            {intelligence::Stimulus::Help, intelligence::Sense::Hearing, help.instant,
             help.confidence, GlobalPoint{help.global}, std::string(help.source)}, help.age, help.fulfilled};
    };
    // O que o save guarda de um corpo emprestado ainda é do perfil e das vozes de agora.
    const auto current = [&](std::size_t index, const Json& saved, const Json& mind) {
        if (!impl_->intelligencePackage || impl_->intelligenceProfiles.empty()) return false;
        const auto* profile = impl_->intelligenceProfiles[index];
        const auto is = [&](const char* key, const std::string& value) {
            const auto found = mind.find(key);
            return found != mind.end() && *found == value;
        };
        if (!profile || !is("perfil", profile->id) || !is("revisao", profile->revision)) return false;
        const auto help = saved.find("percepcao_ajuda");
        if (help == saved.end() || !help->is_object() || !help->contains("fonte") || !help->at("fonte").is_string()) return true;
        const auto* subject = impl_->intelligencePackage->subject(impl_->npcDefs[index].id);
        return subject && std::ranges::binary_search(subject->voices, help->at("fonte").get_ref<const std::string&>());
    };
    if (in.contains("npcs")) {
        checkObject(in["npcs"], root + ".npcs");
        for (const auto& [id, saved] : in["npcs"].items()) {
            const std::size_t index = findDef(impl_->npcDefs, id);
            const std::string where = root + ".npcs." + id;
            if (index == static_cast<std::size_t>(-1)) fail(where + ": NPC desconhecido: " + id);
            checkFields(saved, where, {"pes", "giro", "andando", "pose", "pose_segundos"},
                        {"humor", "gesto", "movimento", "fala", "fala_restante", "lugar", "destino", "dono", "rota", "empurrao", "marcas", "ritmo", "cognicao", "percepcao_ajuda"});
            NpcState& view = stagedViews[index];
            NpcRuntime& runtime = stagedRuntime[index];
            if (const auto mind = saved.find("cognicao"); mind != saved.end() && mind->is_object()) {
                // Antes de tudo: não se descarta nem se lê o que uma versão mais nova gravou.
                if (const auto version = mind->find("formato"); version == mind->end() || !version->is_number_integer() || *version != 1)
                    fail(where + ".cognicao.formato: versão desconhecida");
                if (const auto borrowed = mind->find("emprestado"); borrowed != mind->end()) {
                    if (!borrowed->is_boolean()) fail(where + ".cognicao.emprestado: esperado verdadeiro ou falso");
                    runtime.borrowed = borrowed->get<bool>();
                    // O corpo está no save de quem o encena; o perfil de agora, se houver, decide de novo.
                    if (runtime.borrowed && !current(index, saved, *mind)) continue;
                }
            }
            runtime.controlled = true;
            view.feet = localPosition(saved["pes"], where + ".pes", origin);
            view.yaw = static_cast<float>(numberLiteral(saved["giro"], where + ".giro"));
            if (!saved["andando"].is_boolean()) fail(where + ".andando: esperado verdadeiro ou falso");
            runtime.route.assigned = saved["andando"].get<bool>();
            if (!saved["pose"].is_string()) fail(where + ".pose: esperado texto");
            view.pose = saved["pose"].get<std::string>();
            if (!view.pose.empty() && !validPose(view.pose)) fail(where + ".pose: pose inexistente: " + view.pose);
            view.poseSeconds = static_cast<float>(numberLiteral(saved["pose_segundos"], where + ".pose_segundos"));
            if (view.poseSeconds < 0 && (view.pose.empty() || view.pose != impl_->npcDefs[index].pose))
                fail(where + ".pose_segundos: valor negativo");
            if (saved.contains("empurrao")) view.push = readPoint(saved["empurrao"], where + ".empurrao");
            if (saved.contains("marcas")) view.marks = marksAt(saved["marcas"], where + ".marcas");
            if (saved.contains("humor")) {
                if (!saved["humor"].is_string() || !validMood(saved["humor"].get_ref<const std::string&>()))
                    fail(where + ".humor: expressão inexistente");
                view.mood = saved["humor"].get<std::string>();
            }
            if (saved.contains("gesto")) {
                if (!saved["gesto"].is_string() || !validGesture(saved["gesto"].get_ref<const std::string&>()))
                    fail(where + ".gesto: gesto inexistente");
                view.gesture = saved["gesto"].get<std::string>();
            }
            if (saved.contains("movimento")) {
                if (!saved["movimento"].is_string()) fail(where + ".movimento: esperado texto");
                const auto& state = saved["movimento"].get_ref<const std::string&>();
                if (!state.empty() && !impl_->npcDefs[index].hasMovement(state))
                    fail(where + ".movimento: " + impl_->npcDefs[index].displayName() + " não tem o movimento " + state + ".");
                view.movement = state;
            }
            if (saved.contains("fala") != saved.contains("fala_restante"))
                fail(where + ": fala e fala_restante devem vir juntas");
            if (saved.contains("fala")) {
                if (!saved["fala"].is_string()) fail(where + ".fala: esperado texto");
                view.speech = saved["fala"].get<std::string>();
                view.speechRemaining = static_cast<float>(numberLiteral(saved["fala_restante"], where + ".fala_restante"));
                if (view.speechRemaining < 0) fail(where + ".fala_restante: valor negativo");
            }
            if (runtime.route.assigned) {
                if (!saved.contains("lugar") || !saved["lugar"].is_string() || !saved.contains("destino") ||
                    !saved.contains("rota"))
                    fail(where + ": rota incompleta");
                runtime.destinationId = saved["lugar"].get<std::string>();
                runtime.destination = localPosition(saved["destino"], where + ".destino", origin);
                if (saved.contains("dono")) {
                    if (!saved["dono"].is_string()) fail(where + ".dono: esperado texto");
                    const std::uint32_t owner = impl_->find(saved["dono"].get<std::string>());
                    // Uma regra pode ter saído da cena; o NPC termina a caminhada que ela pediu.
                    if (owner == Machine::kNoInstance && !dropped.contains(saved["dono"].get<std::string>()))
                        fail(where + ".dono: vínculo desconhecido");
                    runtime.owner = owner;
                }
                if (saved.contains("ritmo")) {
                    runtime.pace = static_cast<float>(numberLiteral(saved["ritmo"], where + ".ritmo"));
                    if (!(runtime.pace >= .25f && runtime.pace <= 3)) fail(where + ".ritmo: fora de 0,25 a 3");
                }
                const auto& route = saved["rota"];
                checkFields(route, where + ".rota", {"pontos", "proximo", "espera"});
                if (!route["pontos"].is_array()) fail(where + ".rota.pontos: esperado uma lista");
                runtime.route.goal = runtime.destination;
                runtime.route.assigned = true;
                for (const auto& raw : route["pontos"]) {
                    if (!raw.is_array() || raw.size() != 4 || !raw[3].is_boolean())
                        fail(where + ".rota.pontos: ponto inválido");
                    Waypoint point{localPosition(raw,where + ".rota.pontos",origin,4),
                                   raw[3].get<bool>()};
                    runtime.route.points.push_back(point);
                }
                const auto& next = route["proximo"];
                if (!next.is_number_unsigned() || next.get<std::size_t>() > runtime.route.points.size())
                    fail(where + ".rota.proximo: índice inválido");
                runtime.route.next = next.get<std::size_t>();
                runtime.route.retry = static_cast<float>(numberLiteral(route["espera"], where + ".rota.espera"));
                if (runtime.route.retry < 0) fail(where + ".rota.espera: valor negativo");
            } else if (saved.contains("lugar") || saved.contains("destino") || saved.contains("rota") || saved.contains("dono") ||
                       saved.contains("ritmo")) {
                fail(where + ": rota presente com andando falso");
            }
            view.walking = runtime.route.assigned;
            if (const auto help = saved.find("percepcao_ajuda"); help != saved.end())
                loadHelp(index, *help, where + ".percepcao_ajuda");
            if (saved.contains("cognicao")) {
                const auto& cognitive = saved["cognicao"];
                const std::string at = where + ".cognicao";
                checkFields(cognitive, at, {"formato", "perfil", "revisao", "regra", "serial", "fase", "rearmar", "motivo"},
                            {"permanencia", "cedeu", "emprestado"});
                if (!cognitive["perfil"].is_string() || !cognitive["revisao"].is_string() ||
                    !cognitive["regra"].is_string() || !cognitive["rearmar"].is_boolean())
                    fail(at + ": campos inválidos");
                const auto& serial = cognitive["serial"];
                if (!serial.is_number_integer() ||
                    (serial.is_number_unsigned() ? serial.get<std::uint64_t>() == 0 : serial.get<std::int64_t>() <= 0))
                    fail(at + ".serial: esperado inteiro positivo");
                if (impl_->intelligenceProfiles.empty() || !impl_->intelligenceProfiles[index])
                    fail(at + ": NPC sem perfil de inteligência");
                const auto& profile = *impl_->intelligenceProfiles[index];
                if (cognitive["perfil"] != profile.id || cognitive["revisao"] != profile.revision)
                    fail(at + ": perfil ou revisão divergente");
                const auto& ruleId = cognitive["regra"].get_ref<const std::string&>();
                const auto rule = std::find_if(profile.rules.begin(), profile.rules.end(),
                    [&](const intelligence::Rule& entry) { return entry.id == ruleId && entry.binding.has_value(); });
                if (rule == profile.rules.end()) fail(at + ".regra: regra executável desconhecida");
                const auto phase = savedValue(cognitive["fase"], at + ".fase", phases);
                const auto reason = savedValue(cognitive["motivo"], at + ".motivo", reasons);
                if (phase == intelligence::Phase::Running) {
                    if (rule->action == intelligence::Action::Walk) {
                        if (!runtime.route.assigned || saved.contains("dono") || runtime.pace != rule->binding->pace)
                            fail(at + ": marcha incompatível com o vínculo");
                        if (rule->binding->helpValidity > 0) {
                            if (!runtime.destinationId.empty() || !runtime.perception || !runtime.perception->help ||
                                runtime.perception->help->fulfilled ||
                                runtime.perception->help->age >= rule->binding->helpValidity)
                                fail(at + ": pedido de ajuda incompatível com a marcha");
                            const auto destination = origin.toLocal(runtime.perception->help->observation.point).value;
                            if (glm::length(runtime.destination - destination) > .08f)
                                fail(at + ": destino incompatível com o pedido de ajuda");
                            runtime.destination = destination;
                            runtime.route.goal = destination;
                        } else {
                            const auto place = findDef(impl_->lugarDefs, rule->binding->target);
                            if (runtime.destinationId != rule->binding->target || place == static_cast<std::size_t>(-1))
                                fail(at + ": marcha incompatível com o vínculo");
                        }
                        runtime.retryRoute = true;
                    } else {
                        const auto line = findDef(impl_->npcDefs[index].lines, rule->binding->target);
                        if (runtime.route.assigned || line == static_cast<std::size_t>(-1) || !view.speech ||
                            *view.speech != impl_->npcDefs[index].lines[line].text || !(view.speechRemaining > 0))
                            fail(at + ": fala incompatível com o vínculo");
                    }
                }
                runtime.cognition.rule = static_cast<std::size_t>(rule - profile.rules.begin());
                runtime.cognition.serial = serial.get<std::uint64_t>();
                runtime.cognition.phase = phase;
                runtime.cognitionReason = reason;
                runtime.reconsiderCompleted = cognitive["rearmar"].get<bool>();
                if (cognitive.contains("permanencia")) {
                    runtime.stayed = numberLiteral(cognitive["permanencia"], at + ".permanencia");
                    if (!(runtime.stayed >= 0)) fail(at + ".permanencia: valor negativo");
                }
                if (cognitive.contains("cedeu")) {
                    const auto rested = std::ranges::find_if(profile.rules,
                        [&](const intelligence::Rule& entry) { return cognitive["cedeu"] == entry.id; });
                    if (rested == profile.rules.end()) fail(at + ".cedeu: regra desconhecida");
                    runtime.rested = static_cast<std::size_t>(rested - profile.rules.begin());
                }
            }
        }
    }

    if (const auto pending = in.find(intelligence::transientHelpKey); pending != in.end()) {
        const std::string where = root + "." + intelligence::transientHelpKey;
        checkObject(*pending, where);
        for (const auto& [id, help] : pending->items()) {
            const auto index = findDef(impl_->npcDefs, id);
            if (index == static_cast<std::size_t>(-1)) fail(where + ": NPC desconhecido: " + id);
            if (stagedRuntime[index].controlled) fail(where + ": percepção transitória conflita com NPC controlado: " + id);
            loadHelp(index, help, where + "." + id, true);
        }
    }

    impl_->common = std::move(common);
    impl_->properties = std::move(properties);
    impl_->deadlines = std::move(deadlines);
    impl_->npcViews = std::move(stagedViews);
    impl_->npcRuntime = std::move(stagedRuntime);
    impl_->adopt(std::move(staged));
    impl_->clockAt = clockAt;
}

} // namespace venn
