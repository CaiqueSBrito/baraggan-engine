#include "blueprint_machine.hpp"
#include "nodes/caso.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <set>
#include <utility>

namespace venn {

std::uint32_t Machine::Impl::find(std::string_view object) const {
    auto found = byObject.find(std::string(object));
    return found == byObject.end() ? Machine::kNoInstance : found->second;
}

void Machine::Impl::build(const nlohmann::json& data, std::span<const std::string> lamps,
                          std::span<const std::string> cited) {
    if (!data.is_object()) fail("Blueprints: esperado um objeto");
    auto graphsIt = data.find("graphs");
    if (graphsIt == data.end()) fail("Blueprints: campo ausente: graphs");
    if (!graphsIt->is_object()) fail("Blueprints.graphs: esperado um objeto");
    auto bindingsIt = data.find("bindings");
    if (bindingsIt == data.end()) fail("Blueprints: campo ausente: bindings");
    if (!bindingsIt->is_object()) fail("Blueprints.bindings: esperado um objeto");
    const auto& graphs = *graphsIt;
    const auto& bindings = *bindingsIt;
    const nlohmann::json noRules = nlohmann::json::object();
    const auto rulesIt = data.find("rules");
    const auto& rules = rulesIt == data.end() ? noRules : *rulesIt;
    checkObject(rules, "Blueprints.rules");
    if (const auto it = data.find("properties"); it != data.end()) {
        checkObject(*it, "Blueprints.properties");
        for (const auto& [id, values] : it->items()) {
            checkObject(values, "Blueprints.properties." + id);
            for (const auto& [name, value] : values.items())
                authored[name][id] = numberLiteral(value, "Blueprints.properties." + id + "." + name);
        }
        properties = authored;
    }
    lights.assign(lamps.begin(), lamps.end());
    parseNpcs(data, npcDefs);
    parseLugares(data, lugarDefs);
    npcRuntime.resize(npcDefs.size());
    npcViews.reserve(npcDefs.size());
    for (const auto& def : npcDefs) npcViews.push_back(def.initial());

    programs.reserve(graphs.size());
    std::unordered_map<std::string, Program*> programByName;
    for (const auto& [name, graph] : graphs.items()) {
        programs.push_back(parseGraph(graph, name));
        programByName.emplace(name, &programs.back());
        for (auto& variable : programs.back().variables) {
            if (!variable.shared) continue;
            const auto known = std::ranges::find(commonNames, variable.name);
            variable.common = static_cast<std::uint32_t>(known - commonNames.begin());
            if (known == commonNames.end()) {
                commonNames.push_back(variable.name);
                commonTypes.push_back(variable.type);
                commonInitial.emplace_back().put(variable.initial);
                continue;
            }
            const Slot& first = commonInitial[variable.common];
            if (commonTypes[variable.common] != variable.type || first.text != variable.initial.text ||
                first.value.number != variable.initial.number || first.value.boolean != variable.initial.boolean)
                fail("Blueprint " + name + ": a variável de partida " + variable.name + " difere da de outro blueprint");
        }
    }
    common = commonInitial;

    instances.reserve(bindings.size());
    byObject.reserve(bindings.size());
    std::vector<const nlohmann::json*> bindingJson;
    for (const auto& [objectId, binding] : bindings.items()) {
        const std::string where = "bindings." + objectId;
        if (objectId.empty()) fail("bindings: esperado um ID não vazio");
        const auto rule = rules.find(objectId);
        if (rule != rules.end()) {
            checkFields(*rule, "Blueprints.rules." + objectId, {"auto"}, {"free"});
            if (!(*rule)["auto"].is_boolean()) fail("Blueprints.rules." + objectId + ".auto: esperado verdadeiro ou falso");
            if (rule->contains("free") && !(*rule)["free"].is_boolean())
                fail("Blueprints.rules." + objectId + ".free: esperado verdadeiro ou falso");
            if (!(*rule)["auto"].get<bool>() && std::ranges::find(cited, objectId) == cited.end()) continue;
        }
        checkFields(binding, where, {"graph", "refs"}, {"values"});
        if (!binding["graph"].is_string() || binding["graph"].get_ref<const std::string&>().empty())
            fail(where + ".graph: esperado um ID não vazio");
        const auto& graphName = binding["graph"].get_ref<const std::string&>();
        auto found = programByName.find(graphName);
        if (found == programByName.end()) fail(where + ": grafo desconhecido: " + graphName);
        Program* program = found->second;
        if (!program->hasEvent)
            fail("Blueprint " + graphName + ": grafo vinculado sem evento");
        std::set<std::string_view> targets;
        for (const auto& event : program->events)
            if (!event.target.empty()) targets.insert(event.target);
        if (targets.size() > 1)
            fail("Blueprint " + graphName + ": grafo vinculado tem eventos de entidades diferentes");
        if (rule != rules.end() && !targets.empty())
            fail(where + ": uma regra da cena só aceita eventos sem dono");
        if (targets.contains("npc") && findDef(npcDefs, objectId) == static_cast<std::size_t>(-1))
            fail(where + ": o vínculo com eventos de NPC precisa apontar para um NPC: " + objectId);
        checkObject(binding["refs"], where + ".refs");
        if (binding["refs"].size() != program->parameters.size())
            fail(where + ".refs: informe todos e apenas os parâmetros do grafo");
        for (const auto& parameter : program->parameters) {
            auto ref = binding["refs"].find(parameter.name);
            if (ref == binding["refs"].end())
                fail(where + ".refs: informe todos e apenas os parâmetros do grafo");
            requireId(*ref, where + ".refs." + parameter.name);
        }
        if (binding.contains("values"))
            checkObject(binding["values"], where + ".values");

        Instance instance;
        instance.object = objectId;
        instance.program = program;
        instance.rule = rule != rules.end();
        instance.refs.assign(program->parameters.size(), Machine::kNoInstance);
        for (const auto& parameter : program->parameters)
            instance.names.push_back(binding["refs"][parameter.name].get<std::string>());
        for (const auto& variable : program->variables) instance.initial.emplace_back().put(variable.initial);
        instance.playable = program->hasPlayer;
        const std::uint32_t index = static_cast<std::uint32_t>(instances.size());
        byObject.emplace(objectId, index);
        instances.push_back(std::move(instance));
        bindingJson.push_back(&binding);
    }

    for (std::uint32_t index = 0; index < instances.size(); ++index) {
        Instance& instance = instances[index];
        Program& program = *instance.program;
        const nlohmann::json& binding = *bindingJson[index];
        const std::string where = "bindings." + instance.object;

        // Num pino `alvo`, o parâmetro é procurado pelo ID durante a partida.
        std::vector<std::uint8_t> used(program.parameters.size(), 0);
        for (std::uint32_t i = 0; i < program.nodes.size(); ++i) {
            if (!program.reachable[i]) continue;
            const Node& node = program.nodes[i];
            for (std::uint8_t slot = 0; slot < node.valuePins; ++slot) {
                const Input& input = inputAt(program, node, slot);
                if (input.kind == Input::Kind::Parameter && input.type != PinType::Target) used[input.source] = 1;
            }
        }
        for (std::uint32_t p = 0; p < program.parameters.size(); ++p) {
            if (!used[p]) continue;
            const Parameter& parameter = program.parameters[p];
            const auto& ref = binding["refs"][parameter.name].get_ref<const std::string&>();
            if (parameter.type == PinType::Npc || parameter.type == PinType::Lugar) {
                const std::size_t found = parameter.type == PinType::Npc
                    ? findDef(npcDefs, ref) : findDef(lugarDefs, ref);
                if (found == static_cast<std::size_t>(-1))
                    fail(where + ".refs." + parameter.name + ": " +
                         (parameter.type == PinType::Npc ? "NPC" : "lugar") + " desconhecido: " + ref);
                if (!sameHouse(instance.object, ref))
                    fail(where + ".refs." + parameter.name + ": escolha uma referência da mesma residência");
                instance.refs[p] = static_cast<std::uint32_t>(found);
            } else if (parameter.type == PinType::Light) {
                bool found = false;
                for (std::uint32_t l = 0; l < lights.size(); ++l) {
                    if (lights[l] == ref) {
                        instance.refs[p] = l;
                        found = true;
                        break;
                    }
                }
                if (!found) fail("Luz de blueprint ausente: " + ref);
            } else {
                auto target = byObject.find(ref);
                if (target == byObject.end())
                    fail(where + ": " + ref + " precisa de um blueprint com o evento objeto.ligado");
                if (!instances[target->second].program->hasReceived)
                    fail(where + ": " + ref + " precisa de um blueprint com o evento objeto.ligado");
                instance.refs[p] = target->second;
            }
        }

        for (const Node& node : program.nodes) {
            if (node.op == Op::NpcAnimate && node.b.kind == Input::Kind::Literal) {
                const auto pose = node.b.literal.text;
                if (!validPose(pose)) fail(where + ": pose inexistente: " + std::string(pose));
            }
            if (node.op == Op::NpcSpeak && node.b.kind == Input::Kind::Literal &&
                node.a.kind == Input::Kind::Parameter && instance.refs[node.a.source] != Machine::kNoInstance) {
                const auto line = node.b.literal.text;
                const NpcDef& npc = npcDefs.at(instance.refs[node.a.source]);
                if (!findLine(npc, line))
                    fail(where + ": fala inexistente para " + npc.id + ": " + std::string(line));
            }
        }
        if (binding.contains("values")) {
            for (const auto& [name, raw] : binding["values"].items()) {
                const auto variableIndex = findVariable(program, name);
                const std::string valueWhere = where + ".values." + name;
                if (variableIndex == static_cast<std::size_t>(-1) || !program.variables[variableIndex].adjustable)
                    fail(valueWhere + ": variável inexistente ou não ajustável");
                const PinType type = program.variables[variableIndex].type;
                instance.initial[variableIndex].put(parseLiteral(raw, type, valueWhere, program.strings));
            }
        }
        instance.reset();
    }

    // Alvos estáticos de `objeto.ligar` por evento e classe (recebido ou não), para ciclo e luzes.
    auto collectTargets = [&](std::uint32_t instanceIndex, bool received) {
        const Instance& instance = instances[instanceIndex];
        const Program& program = *instance.program;
        std::vector<std::uint32_t> result;
        std::vector<std::uint8_t> visited(program.nodes.size(), 0);
        std::function<void(std::uint32_t)> walk = [&](std::uint32_t nodeIndex) {
            if (visited[nodeIndex]) return;
            visited[nodeIndex] = 1;
            const Node& node = program.nodes[nodeIndex];
            if (node.op == Op::Connect && node.a.kind == Input::Kind::Parameter) {
                const std::uint32_t target = instance.refs[node.a.source];
                if (target != Machine::kNoInstance &&
                    std::find(result.begin(), result.end(), target) == result.end())
                    result.push_back(target);
            }
            for (std::uint8_t o = 0; o < node.outCount; ++o) {
                const OutRef& out = node.outs[o];
                for (std::uint32_t i = 0; i < out.count; ++i)
                    walk(program.targets[out.begin + i]);
            }
        };
        for (const auto& event : program.events) {
            if ((event.op == Op::ObjectReceived) != received) continue;
            const Node& node = program.nodes[event.node];
            for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
                walk(program.targets[node.outs[0].begin + i]);
        }
        return result;
    };

    std::function<void(std::uint32_t, bool, std::vector<std::uint32_t>&)> follow =
        [&](std::uint32_t current, bool received, std::vector<std::uint32_t>& path) {
            for (std::uint32_t target : collectTargets(current, received)) {
                const Instance& targetInstance = instances[target];
                if (!targetInstance.program->hasReceived)
                    fail("bindings." + instances[path[0]].object + ": " + targetInstance.object +
                         " precisa de um blueprint com o evento objeto.ligado");
                if (std::find(path.begin(), path.end(), target) != path.end()) {
                    std::string message = "bindings." + instances[path[0]].object + ": ligação circular: ";
                    for (std::size_t i = 0; i < path.size(); ++i) {
                        if (i) message += " → ";
                        message += instances[path[i]].object;
                    }
                    message += " → " + targetInstance.object;
                    fail(message);
                }
                path.push_back(target);
                follow(target, true, path);
                path.pop_back();
            }
        };
    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        for (bool received : {false, true}) {
            std::vector<std::uint32_t> path{i};
            follow(i, received, path);
        }
    }

    // Luz ou objeto escolhido durante a partida: qualquer um pode ser.
    bool byWire = false, anyObject = false;
    std::set<std::uint64_t> seenStates;
    std::function<void(std::uint32_t, bool)> collect = [&](std::uint32_t instanceIndex, bool received) {
        const std::uint64_t key = (static_cast<std::uint64_t>(instanceIndex) << 1) | (received ? 1u : 0u);
        if (!seenStates.insert(key).second) return;
        const Instance& instance = instances[instanceIndex];
        const Program& program = *instance.program;
        std::vector<std::uint8_t> visited(program.nodes.size(), 0);
        std::function<void(std::uint32_t)> walk = [&](std::uint32_t nodeIndex) {
            if (visited[nodeIndex]) return;
            visited[nodeIndex] = 1;
            const Node& node = program.nodes[nodeIndex];
            if (node.op == Op::LightOn || node.op == Op::LightOff || node.op == Op::LightToggle) {
                byWire |= node.a.kind == Input::Kind::Link;
                if (node.a.kind == Input::Kind::Parameter) {
                    const std::uint32_t light = instance.refs[node.a.source];
                    if (light < maxLights) controlledMask.set(light);
                }
            } else if (node.op == Op::Connect && node.a.kind == Input::Kind::Link) {
                anyObject = true;
            } else if (node.op == Op::Connect && node.a.kind == Input::Kind::Parameter) {
                const std::uint32_t target = instance.refs[node.a.source];
                if (target != Machine::kNoInstance) collect(target, true);
            }
            for (std::uint8_t o = 0; o < node.outCount; ++o) {
                const OutRef& out = node.outs[o];
                for (std::uint32_t i = 0; i < out.count; ++i)
                    walk(program.targets[out.begin + i]);
            }
        };
        for (const auto& event : program.events) {
            if ((event.op == Op::ObjectReceived) != received) continue;
            const Node& node = program.nodes[event.node];
            for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
                walk(program.targets[node.outs[0].begin + i]);
        }
    };
    for (std::uint32_t i = 0; i < instances.size(); ++i) collect(i, false);
    if (anyObject)
        for (std::uint32_t i = 0; i < instances.size(); ++i) collect(i, true);
    if (byWire)
        for (std::size_t light = 0; light < lights.size(); ++light)
            if (!controlledMask[light]) wiredMask.set(light);
    controlledMask |= wiredMask;

    listeners.resize(catalog().size());
    for (std::uint32_t i = 0; i < instances.size(); ++i) {
        const auto& events = instances[i].program->events;
        for (std::uint32_t w = 0; w < events.size(); ++w) {
            if (events[w].op == Op::Fact) listeners[events[w].event].push_back({i, w});
            else if (events[w].op == Op::ActionAsked) askers.push_back({i, w});
        }
    }
    asked.reserve(askers.size());
    found.reserve(256);
    present.reserve(64);
    deadlines.reserve(64);
}

void Instance::reset() {
    const auto prepare = [](std::vector<Slot>& slots, const std::vector<PinType>& types) {
        slots.assign(types.size(), {});
        for (std::size_t i = 0; i < types.size(); ++i)
            if (types[i] == PinType::Text) slots[i].text.reserve(kMaxText);
    };
    variables = initial;
    for (std::size_t i = 0; i < variables.size(); ++i)
        if (program->variables[i].type == PinType::Text) variables[i].text.reserve(kMaxText);
    wires.assign(program->events.size(), {});
    for (std::size_t w = 0; w < wires.size(); ++w) {
        Wire& wire = wires[w];
        wire.stack.reserve(program->stackCapacity);
        prepare(wire.data, program->dataTypes);
        wire.loops.resize(program->loops);
        const EventInfo& event = program->events[w];
        if (event.op == Op::Fact) wire.queue.resize(kQueue * program->nodes[event.node].dataCount);
    }
    prepare(cache, program->cacheTypes);
    stamps.assign(program->nodes.size(), 0);
    stamp = 0;
    once.assign(program->onceNodes.size(), 0);
    near.assign(program->events.size(), 0);
    steps = 0;
    node = Machine::kNoInstance;
    started = halted = running = false;
    error.clear();
}

void Machine::Impl::halt(Instance& instance, const std::string& reason, bool atNode) {
    if (instance.halted) return;
    instance.halted = true;
    std::string where = "Blueprint " + instance.program->name + ", objeto " + instance.object;
    if (atNode) where += ", nó " + instance.program->ids[instance.node];
    instance.error = where + ": " + reason;
    if (!failure) {
        failure = instance.error;
        const bool known = instance.node != Machine::kNoInstance;
        failureAt = {instance.program->name, known ? instance.program->ids[instance.node] : "", instance.object};
    }
}

void Machine::Impl::refuse(Instance& instance, std::uint32_t nodeIndex, const std::string& cause) {
    instance.node = nodeIndex;
    halt(instance, std::string(instance.program->nodes[nodeIndex].spec->name) + ": " + cause, true);
}

bool Machine::Impl::step(Instance& instance) {
    if (instance.steps >= Machine::kMaxSteps) {
        halt(instance, "limite de 4096 passos por quadro excedido");
        return false;
    }
    ++instance.steps;
    return true;
}

void Machine::Impl::beginConsumption(Instance& instance, std::uint32_t wireIndex) {
    instance.wire = wireIndex;
    ++instance.stamp;
}

bool Machine::Impl::given(const Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot) const {
    const Program& program = *instance.program;
    return inputAt(program, program.nodes[nodeIndex], slot).kind != Input::Kind::None;
}

Value Machine::Impl::read(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot) {
    const Program& program = *instance.program;
    const Input& input = inputAt(program, program.nodes[nodeIndex], slot);
    Value value;
    switch (input.kind) {
    case Input::Kind::None: return value;
    case Input::Kind::Literal: return input.literal;
    case Input::Kind::Parameter: {
        // Os nós de domínio leem o personagem como alvo; nos outros tipos, quem usa pede a posição em `reference` ou `place`.
        if (input.type != PinType::Target && input.type != PinType::Npc) return value;
        const Targets* all = targets(instance, nodeIndex);
        if (!all) return value;
        const auto named = all->named(instance.names[input.source]);
        if (named) value.target = *named;
        else refuse(instance, nodeIndex, "o alvo " + instance.names[input.source] + " não existe nesta cena.");
        return value;
    }
    case Input::Kind::Link: break;
    }
    const Node& source = program.nodes[input.source];
    if (isValue(source.op)) {
        evaluate(instance, input.source);
        if (instance.halted) return value;
        value = instance.cache[source.data + input.pin].read();
    } else {
        value = instance.wires[instance.wire].data[source.data + input.pin].read();
    }
    if (isReference(input.type)) {
        if (!targets(instance, nodeIndex)) return value;
        if (!value.target) refuse(instance, nodeIndex, "o alvo está vazio.");
        else if (!alive(value.target)) refuse(instance, nodeIndex, "o alvo não existe mais.");
    } else if (const auto problem = pinProblem(*input.spec, value); !problem.empty()) {
        refuse(instance, nodeIndex, problem + ".");
    }
    return value;
}

double Machine::Impl::number(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, double otherwise) {
    return given(instance, nodeIndex, slot) ? read(instance, nodeIndex, slot).number : otherwise;
}

bool Machine::Impl::flag(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot) {
    return read(instance, nodeIndex, slot).boolean;
}

bool Machine::Impl::reference(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, std::uint32_t& out) {
    const Program& program = *instance.program;
    const Input& input = inputAt(program, program.nodes[nodeIndex], slot);
    if (input.kind == Input::Kind::Parameter) {
        out = instance.refs[input.source];
        return true;
    }
    const Target target = read(instance, nodeIndex, slot).target;
    if (instance.halted) return false;
    const std::string id = target.kind == Target::Kind::Point ? std::string{} : scene->targets->saved(target);
    std::size_t at = static_cast<std::size_t>(-1);
    const char* expected = "";
    if (input.type == PinType::Npc) {
        at = findDef(npcDefs, id);
        expected = " não é um NPC.";
    } else if (input.type == PinType::Light) {
        const auto light = std::ranges::find(lights, id);
        if (light != lights.end()) at = static_cast<std::size_t>(light - lights.begin());
        expected = " não é uma luz.";
    } else {
        const std::uint32_t object = find(id);
        if (object != Machine::kNoInstance && instances[object].program->hasReceived) at = object;
        expected = " não tem blueprint com o evento objeto.ligado.";
    }
    if (at == static_cast<std::size_t>(-1)) {
        refuse(instance, nodeIndex, "o alvo " + label(target) + expected);
        return false;
    }
    out = static_cast<std::uint32_t>(at);
    return true;
}

bool Machine::Impl::place(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, glm::vec3& at, std::string& id) {
    const Program& program = *instance.program;
    const Input& input = inputAt(program, program.nodes[nodeIndex], slot);
    if (input.kind == Input::Kind::Parameter) {
        const LugarDef& lugar = lugarDefs[instance.refs[input.source]];
        at = lugar.position;
        id = lugar.id;
        return true;
    }
    const Target target = read(instance, nodeIndex, slot).target;
    if (instance.halted) return false;
    id = label(target);
    const auto position = scene->targets->at(target);
    if (!position) {
        refuse(instance, nodeIndex, "o alvo " + id + " não tem lugar na cena.");
        return false;
    }
    at = *position;
    return true;
}

bool Machine::Impl::store(Instance& instance, std::uint32_t nodeIndex, Slot& slot, const Value& value) {
    if (value.text.size() > kMaxText) {
        refuse(instance, nodeIndex, "texto maior que 1024 bytes.");
        return false;
    }
    slot.put(value);
    return true;
}

bool Machine::Impl::callNode(Instance& instance, std::uint32_t nodeIndex, NodeCall::Frame& frame) {
    const Node& node = instance.program->nodes[nodeIndex];
    for (std::uint8_t pin = 0; pin < node.valuePins; ++pin) {
        frame.given[pin] = given(instance, nodeIndex, pin);
        if (frame.given[pin]) frame.in[pin] = read(instance, nodeIndex, pin);
        if (instance.halted) return false;
    }
    for (Slot& slot : frame.outs) slot.clear();
    NodeCall call(*scene, *host, frame);
    node.spec->run(call);
    if (frame.reason.empty() && frame.exit >= int(node.outCount)) frame.reason = "o nó saiu por um pino que não tem.";
    if (frame.reason.empty()) return true;
    instance.node = nodeIndex;
    halt(instance, frame.reason, true);
    return false;
}

// Calcula as saídas do nó de valor, uma vez por consumo, em Instance::cache.
void Machine::Impl::evaluate(Instance& instance, std::uint32_t nodeIndex) {
    if (instance.stamps[nodeIndex] == instance.stamp) return;
    const Node& node = instance.program->nodes[nodeIndex];
    Slot& out = instance.cache[node.data];
    Value result;
    switch (node.op) {
    case Op::CallValue: {
        NodeCall::Frame frame{instance.object, std::span(instance.cache).subspan(node.data, node.dataCount), properties, {}};
        if (!callNode(instance, nodeIndex, frame)) return;
        instance.stamps[nodeIndex] = instance.stamp;
        return;
    }
    case Op::ReadVariable: {
        const Variable& variable = instance.program->variables[node.variable];
        result = (variable.shared ? common[variable.common] : instance.variables[node.variable]).read();
        break;
    }
    case Op::Compare: {
        const double a = read(instance, nodeIndex, 0).number;
        const double b = read(instance, nodeIndex, 1).number;
        switch (node.operation) {
        case 0: result.boolean = a == b; break;
        case 1: result.boolean = a != b; break;
        case 2: result.boolean = a < b; break;
        case 3: result.boolean = a <= b; break;
        case 4: result.boolean = a > b; break;
        default: result.boolean = a >= b; break;
        }
        break;
    }
    case Op::CompareText:
        result.boolean = read(instance, nodeIndex, 0).text == read(instance, nodeIndex, 1).text;
        break;
    case Op::And:
        result.boolean = flag(instance, nodeIndex, 0) && flag(instance, nodeIndex, 1);
        break;
    case Op::Or:
        result.boolean = flag(instance, nodeIndex, 0) || flag(instance, nodeIndex, 1);
        break;
    case Op::Not:
        result.boolean = !flag(instance, nodeIndex, 0);
        break;
    case Op::Add:
        result.number = read(instance, nodeIndex, 0).number + read(instance, nodeIndex, 1).number;
        break;
    case Op::Calculate: {
        const double a = read(instance, nodeIndex, 0).number;
        const double b = read(instance, nodeIndex, 1).number;
        if (instance.halted) return;
        switch (node.operation) { // Na ordem das opções em nodes/nucleo.inc.
        case 0: result.number = a - b; break;
        case 1: result.number = a * b; break;
        case 2:
            if (b == 0) return refuse(instance, nodeIndex, "divisão por zero.");
            result.number = a / b;
            break;
        case 3: result.number = std::min(a, b); break;
        default: result.number = std::max(a, b); break;
        }
        break;
    }
    case Op::TargetValue: {
        const Target target = read(instance, nodeIndex, 0).target;
        const std::string_view name = read(instance, nodeIndex, 1).text;
        if (instance.halted) return;
        const auto values = properties.find(name);
        if (values == properties.end()) break;
        const auto value = values->second.find(scene->targets->saved(target));
        if (value != values->second.end()) result.number = value->second;
        break;
    }
    case Op::TargetPick:
        pick(instance, nodeIndex);
        if (!instance.halted) instance.stamps[nodeIndex] = instance.stamp;
        return;
    case Op::NpcDistance: {
        const auto player = host->player();
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc)) return;
        if (!player) return halt(instance, "npc.distancia sem suporte do host para o jogador");
        result.number = glm::length(npcViews[npc].feet - *player);
        break;
    }
    case Op::NpcWalking: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc)) return;
        result.boolean = npcViews[npc].walking;
        break;
    }
    default:
        break;
    }
    if (instance.halted || !store(instance, nodeIndex, out, result)) return;
    instance.stamps[nodeIndex] = instance.stamp;
}

bool Machine::Impl::pushOut(Instance& instance, Wire& wire, const Node& node, std::uint8_t output) {
    if (output >= node.outCount) return true;
    const OutRef& out = node.outs[output];
    for (std::uint32_t i = out.count; i-- > 0;) {
        if (wire.stack.size() >= instance.program->stackCapacity) {
            halt(instance, "pilha de execução excedeu o limite do blueprint");
            return false;
        }
        wire.stack.push_back(instance.program->targets[out.begin + i]);
    }
    return true;
}

bool Machine::Impl::npcCommand(Instance& instance, std::uint32_t npc, Host& host, bool take) {
    const NpcDef& def = npcDefs.at(npc);
    if (host.npcBusy(def.id)) {
        halt(instance, "NPC do elenco controlado pelo caso: " + def.id);
        return false;
    }
    if (take) takeNpc(npc, host);
    return true;
}

void Machine::Impl::takeNpc(std::uint32_t npc, Host& host) {
    if (!intelligenceProfiles.empty() && intelligenceProfiles[npc]) {
        auto& runtime = npcRuntime[npc];
        finishIntelligence(npc, runtime.cognition.serial, intelligence::Phase::Interrupted, &host, intelligence::Reason::Explicit);
        runtime.explicitOrder = true;
    }
}

void Machine::Impl::endWalk(std::size_t npc) {
    NpcRuntime& runtime = npcRuntime[npc];
    runtime.route.clear();
    runtime.route.assigned = false;
    runtime.failTime = 0;
    runtime.owner = Machine::kNoInstance;
    runtime.retryRoute = false;
    npcViews[npc].walking = false;
}

void Machine::Impl::runWire(Instance& instance, std::uint32_t wireIndex, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    instance.running = true;
    while (!instance.halted && !wire.waiting && !wire.stack.empty()) {
        const std::uint32_t top = wire.stack.back();
        wire.stack.pop_back();
        const std::uint32_t nodeIndex = top & ~kContinues;
        instance.node = nodeIndex;
        if (!step(instance)) break;
        beginConsumption(instance, wireIndex);
        runNode(instance, wireIndex, nodeIndex, top != nodeIndex, host);
    }
    instance.running = false;
}

void Machine::Impl::runNode(Instance& instance, std::uint32_t wireIndex, std::uint32_t nodeIndex, bool continues, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    const Program& program = *instance.program;
    const Node& node = program.nodes[nodeIndex];
    // O nó volta ao topo da pilha, de onde saiu: enquanto espera, ele é o próximo a decidir.
    const auto stay = [&] {
        wire.stack.push_back(nodeIndex);
        wire.waiting = true;
        wire.offered = false;
    };
    const std::uint32_t self = static_cast<std::uint32_t>(&instance - instances.data());
    switch (node.op) {
    case Op::Call: {
        NodeCall::Frame frame{instance.object, std::span(wire.data).subspan(node.data, node.dataCount), properties, {self, wireIndex, 0}};
        if (!callNode(instance, nodeIndex, frame)) return;
        if (frame.parked) {
            stay();
            wire.ticket = frame.ticket.serial;
        } else if (frame.exit >= 0) {
            pushOut(instance, wire, node, static_cast<std::uint8_t>(frame.exit));
        }
        break;
    }
    case Op::Condition: {
        const bool test = flag(instance, nodeIndex, 0);
        if (!instance.halted) pushOut(instance, wire, node, test ? 0 : 1);
        break;
    }
    case Op::Sequence:
        if (pushOut(instance, wire, node, 1)) pushOut(instance, wire, node, 0);
        break;
    case Op::Wait: {
        const double seconds = read(instance, nodeIndex, 0).number;
        const bool clocked = flag(instance, nodeIndex, 1);
        if (instance.halted) return;
        if (!std::isfinite(seconds)) return halt(instance, "espera inválida");
        if (seconds < 0) return halt(instance, "espera negativa");
        if (clocked && !clock(instance, nodeIndex)) return;
        if (!pushOut(instance, wire, node, 0)) return;
        wire.waiting = true;
        wire.offered = false;
        wire.remaining = seconds;
        wire.clocked = clocked;
        wire.fresh = true;
        wire.waitDue = false;
        break;
    }
    case Op::While: {
        const bool test = flag(instance, nodeIndex, 0);
        if (instance.halted) return;
        if (test) wire.stack.push_back(nodeIndex);
        pushOut(instance, wire, node, test ? 0 : 1);
        break;
    }
    case Op::ForEach:
        if (!continues && !startLoop(instance, wire, nodeIndex)) return;
        if (stepLoop(instance, wire, nodeIndex)) {
            wire.stack.push_back(nodeIndex | kContinues);
            pushOut(instance, wire, node, 0);
        } else if (!instance.halted) {
            pushOut(instance, wire, node, 1);
        }
        break;
    case Op::Once:
        if (instance.once[node.once]) break;
        instance.once[node.once] = 1;
        pushOut(instance, wire, node, 0);
        break;
    case Op::ActionPass:
        if (!wire.offered)
            return refuse(instance, nodeIndex, "a ação já foi aceita. Use este nó só depois de acao.pedida e antes de qualquer espera.");
        wire.passed = true;
        break;
    case Op::ActionHold: {
        if (wire.passed) return refuse(instance, nodeIndex, "esta regra passou a ação adiante e não pode segurá-la.");
        if (!action(instance, nodeIndex, 0, wire.action)) return;
        const double seconds = read(instance, nodeIndex, 1).number;
        const Target target = read(instance, nodeIndex, 2).target;
        const double reach = number(instance, nodeIndex, 3, 2.2);
        if (instance.halted) return;
        stay();
        wire.holding = true;
        wire.remaining = seconds;
        wire.held = target;
        wire.reach = reach;
        wire.fresh = true;
        break;
    }
    case Op::LightOn:
    case Op::LightOff:
    case Op::LightToggle: {
        std::uint32_t light = 0;
        if (!reference(instance, nodeIndex, 0, light)) return;
        const LightAction action = node.op == Op::LightOn ? LightAction::On
                                   : node.op == Op::LightOff ? LightAction::Off
                                                             : LightAction::Toggle;
        host.light(light, action);
        pushOut(instance, wire, node, 0);
        break;
    }
    case Op::Connect: {
        std::uint32_t target = 0;
        if (!reference(instance, nodeIndex, 0, target)) return;
        Instance& reached = instances[target];
        // Pelos parâmetros, o ciclo é recusado ao abrir; por fio, só aparece aqui.
        if (reached.running) return refuse(instance, nodeIndex, "ligação circular com " + reached.object + ".");
        host.connect(target);
        for (std::uint32_t w = 0; w < reached.wires.size() && !reached.halted; ++w)
            if (reached.program->events[w].op == Op::ObjectReceived) fireEvent(reached, w, host);
        pushOut(instance, wire, node, 0);
        break;
    }
    case Op::NpcWalk: {
        std::uint32_t npc = 0;
        glm::vec3 destination;
        std::string name;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host) ||
            !place(instance, nodeIndex, 1, destination, name)) return;
        const double pace = number(instance, nodeIndex, 2, 1);
        if (instance.halted) return;
        Navigator* nav = host.navigator();
        if (!nav) {
            halt(instance, "npc.andar sem suporte do host para navegação");
            return;
        }
        if (!beginWalk(npc, destination, name, static_cast<float>(pace),
                       static_cast<std::uint32_t>(&instance - instances.data()), nodeIndex, *nav)) {
            halt(instance, "destino inalcançável para " + npcDefs[npc].id + ": " + name);
            return;
        }
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcStop: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        endWalk(npc);
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcFace:
    case Op::NpcFacePlayer: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc)) return;
        if (node.op == Op::NpcFacePlayer && host.npcBusy(npcDefs[npc].id)) {
            if (!pushOut(instance, wire, node, 0)) return;
            break;
        }
        if (!npcCommand(instance, npc, host)) return;
        glm::vec3 target{};
        if (node.op == Op::NpcFace) {
            std::string name;
            if (!place(instance, nodeIndex, 1, target, name)) return;
        } else {
            auto player = host.player();
            if (!player) {
                halt(instance, "npc.olhar_jogador sem suporte do host para o jogador");
                return;
            }
            target = *player;
        }
        NpcState& view = npcViews[npc];
        const glm::vec3 d = target - view.feet;
        const glm::vec2 flat{d.x, d.z};
        if (glm::dot(flat, flat) > 1e-6f) view.yaw = std::atan2(d.x, d.z);
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcAnimate: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        const std::string pose(read(instance, nodeIndex, 1).text);
        if (!validPose(pose)) {
            halt(instance, "pose inexistente: " + pose);
            return;
        }
        NpcState& view = npcViews[npc];
        view.pose = pose;
        view.poseSeconds = 0;
        view.push = {};
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcFall: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        const double direction = read(instance, nodeIndex, 1).number;
        const double force = read(instance, nodeIndex, 2).number;
        if (instance.halted) return;
        if (!validForce(force)) {
            halt(instance, "força de queda fora de 0 a 300 N·s: " + std::to_string(force));
            return;
        }
        NpcState& view = npcViews[npc];
        npcRuntime[npc].controlled = true;
        // Já caído e parado: nada muda. Andando, para de andar e cai de onde está.
        if (view.walking || view.pose != kFallPose) {
            endWalk(npc);
            view.pose = std::string(kFallPose);
            view.poseSeconds = 0;
            view.push = kick(view.yaw, static_cast<float>(glm::radians(direction)), static_cast<float>(force));
        }
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcMood: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        const std::string mood(read(instance, nodeIndex, 1).text);
        if (!validMood(mood)) {
            halt(instance, "expressão inexistente: " + mood);
            return;
        }
        npcViews[npc].mood = mood;
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcGesture: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        const std::string gesture(read(instance, nodeIndex, 1).text);
        if (!validGesture(gesture)) {
            halt(instance, "gesto inexistente: " + gesture);
            return;
        }
        npcViews[npc].gesture = gesture;
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::AnimationPlay:
    case Op::AnimationStop:
    case Op::AnimationWait:
    case Op::AnimationParameter:
    case Op::AnimationTrigger:
    case Op::AnimationState:
    case Op::AnimationWeight:
    case Op::AnimationController: {
        std::uint32_t npc = 0;
        const bool parameter = node.op == Op::AnimationParameter;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host, !parameter)) return;
        using Kind = AnimationOrder::Kind;
        AnimationOrder order{.npc = npcDefs[npc].id, .name = {}};
        if (node.op == Op::AnimationStop || node.op == Op::AnimationWait) {
            const double id = read(instance, nodeIndex, 1).number;
            if (instance.halted) return;
            if (id >= 1 && id <= UINT32_MAX && id == std::trunc(id)) order.execution = std::uint32_t(id);
        }
        switch (node.op) {
        case Op::AnimationWait:
            switch (host.animationOutcome(order.npc, order.execution)) {
            case AnimationOutcome::Running:
                wire.animation = AnimationWait{std::string(order.npc), order.execution};
                stay();
                return;
            case AnimationOutcome::Ended: pushOut(instance, wire, node, 0); return;
            case AnimationOutcome::Interrupted: pushOut(instance, wire, node, 1); return;
            case AnimationOutcome::Unknown: return refuse(instance, nodeIndex, "execução desconhecida para este NPC");
            }
            return;
        case Op::AnimationPlay:
        case Op::AnimationState:
            order.kind = node.op == Op::AnimationPlay ? Kind::Play : Kind::State;
            order.name = read(instance, nodeIndex, 1).text;
            order.value = number(instance, nodeIndex, 2, 0);
            break;
        case Op::AnimationStop:
            order.kind = Kind::Stop;
            order.name = read(instance, nodeIndex, 2).text;
            order.value = number(instance, nodeIndex, 3, 0);
            break;
        case Op::AnimationParameter:
            order.kind = given(instance, nodeIndex, 2) ? Kind::Number : Kind::Flag;
            order.name = read(instance, nodeIndex, 1).text;
            order.value = order.kind == Kind::Number ? read(instance, nodeIndex, 2).number : flag(instance, nodeIndex, 3);
            break;
        case Op::AnimationWeight:
            order.kind = given(instance, nodeIndex, 2) ? Kind::Weight : Kind::AuthoredWeight;
            order.name = read(instance, nodeIndex, 1).text;
            order.value = number(instance, nodeIndex, 2, 0);
            break;
        default: // Gatilho ou troca.
            order.kind = node.op == Op::AnimationTrigger ? Kind::Trigger : Kind::Controller;
            order.name = read(instance, nodeIndex, 1).text;
            break;
        }
        if (instance.halted) return;
        const auto reply = host.animation(order);
        if (parameter && reply.reason.empty()) takeNpc(npc, host);
        std::uint32_t out = node.data;
        if (node.op == Op::AnimationPlay) wire.data[out++].value.number = reply.execution;
        wire.data[out].put(Value{.text = reply.reason, .target = {}});
        pushOut(instance, wire, node, reply.reason.empty() ? 0 : 1);
        return;
    }
    case Op::NpcMovement: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        const std::string state(read(instance, nodeIndex, 1).text);
        if (instance.halted) return;
        if (state == "Normal") {
            npcViews[npc].movement.clear();
        } else if (!npcDefs[npc].hasMovement(state)) {
            halt(instance, npcDefs[npc].displayName() + " não tem o movimento " + state + ".", true);
            return;
        } else {
            npcViews[npc].movement = state;
        }
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcMark: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        Mark mark;
        for (std::uint32_t slot = 1; slot <= std::size(MarkPins); ++slot) {
            if (!given(instance, nodeIndex, slot)) continue;
            const Value value = read(instance, nodeIndex, slot);
            const std::string problem = markPinProblem(MarkPins[slot - 1], value);
            if (!problem.empty()) {
                halt(instance, problem);
                return;
            }
            setMarkPin(mark, slot, value);
        }
        placeMark(npcViews[npc].marks, mark);
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcUnmark: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc) || !npcCommand(instance, npc, host)) return;
        MarkList& marks = npcViews[npc].marks;
        if (!given(instance, nodeIndex, 1)) {
            marks.clear();
        } else {
            const Value value = read(instance, nodeIndex, 1);
            const std::string problem = markPinProblem(MarkPins[0], value);
            if (!problem.empty()) {
                halt(instance, problem);
                return;
            }
            const MarkKind kind = *markKindNamed(value.text);
            for (std::size_t i = marks.size(); i-- > 0;)
                if (marks[i].kind == kind) marks.erase(i);
        }
        npcRuntime[npc].controlled = true;
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::NpcSpeak: {
        std::uint32_t npc = 0;
        if (!reference(instance, nodeIndex, 0, npc)) return;
        const std::string query(read(instance, nodeIndex, 1).text);
        const auto interview = scene->story ? scene->story->interviewSpeech(npcDefs[npc].id, query) : std::nullopt;
        const std::string_view lineId = interview ? interview->line : std::string_view{query};
        const NpcLine* line = nullptr;
        float seconds = 0.f;
        try {
            line = findLine(npcDefs[npc], lineId);
            if (!line) {
                halt(instance, "fala inexistente para " + npcDefs[npc].id + ": " + std::string(lineId));
                return;
            }
            const auto voice = npcDefs[npc].voice;
            seconds = voice ? host.speechSeconds(*voice, line->text, line->seconds) : line->seconds;
        } catch (const std::exception& error) {
            halt(instance, error.what());
            return;
        }
        if (host.npcBusy(npcDefs[npc].id)) {
            if (!intelligenceProfiles.empty() && intelligenceProfiles[npc])
                finishIntelligence(npc, npcRuntime[npc].cognition.serial, intelligence::Phase::Interrupted, &host, intelligence::Reason::Reserved);
            if (!scene->story || !(interview
                ? scene->story->speakInterview(npcDefs[npc].id, line->id, line->text, seconds, interview->serial)
                : scene->story->speak(npcDefs[npc].id, line->id, line->title.value_or(""), line->text, seconds))) {
                halt(instance, "NPC do elenco controlado pelo caso: " + npcDefs[npc].id);
                return;
            }
            if (interview) scene->story->interviewStarted(interview->serial, line->text);
            if (!pushOut(instance, wire, node, 0)) return;
            break;
        }
        if (!npcCommand(instance, npc, host)) return;
        beginSpeech(npc, *line, seconds, host, interview ? interview->serial : 0);
        if (interview) scene->story->interviewStarted(interview->serial, line->text);
        if (!pushOut(instance, wire, node, 0)) return;
        break;
    }
    case Op::WriteVariable: {
        const Value value = read(instance, nodeIndex, 0);
        if (instance.halted) return;
        const Variable& variable = program.variables[node.variable];
        Slot& slot = variable.shared ? common[variable.common] : instance.variables[node.variable];
        if (store(instance, nodeIndex, slot, value)) pushOut(instance, wire, node, 0);
        break;
    }
    case Op::TargetStore: {
        const Target target = read(instance, nodeIndex, 0).target;
        const std::string_view name = read(instance, nodeIndex, 1).text;
        const double value = read(instance, nodeIndex, 2).number;
        if (instance.halted) return;
        if (target.kind == Target::Kind::Point) return refuse(instance, nodeIndex, "um ponto não guarda valores.");
        if (name.empty() || !std::isfinite(value)) return refuse(instance, nodeIndex, "informe um nome e um número finito.");
        storeProperty(scene->targets->saved(target), name, value);
        pushOut(instance, wire, node, 0);
        break;
    }
    case Op::TargetDeadline: {
        const Target target = read(instance, nodeIndex, 0).target;
        const std::string_view name = read(instance, nodeIndex, 1).text;
        const double seconds = read(instance, nodeIndex, 2).number;
        const bool clocked = flag(instance, nodeIndex, 3);
        if (instance.halted || (clocked && !clock(instance, nodeIndex))) return;
        if (target.kind == Target::Kind::Point) return refuse(instance, nodeIndex, "um ponto não guarda prazos.");
        setDeadline(scene->targets->saved(target), name, seconds, clocked);
        pushOut(instance, wire, node, 0);
        break;
    }
    default:
        break;
    }
}

void Machine::Impl::finishAnimation(std::string_view npc, std::uint32_t execution, bool ended, Host& host) {
    for (Instance& instance : instances) {
        if (instance.halted) continue;
        for (std::uint32_t w = 0; w < instance.wires.size() && !instance.halted; ++w) {
            Wire& wire = instance.wires[w];
            if (!wire.animation || wire.animation->execution != execution || wire.animation->npc != npc) continue;
            const auto nodeIndex = wire.stack.back();
            wire.stack.pop_back();
            wire.animation.reset();
            wire.waiting = false;
            instance.node = nodeIndex;
            if (step(instance) && pushOut(instance, wire, instance.program->nodes[nodeIndex], ended ? 0 : 1))
                run(instance, w, host);
        }
    }
}

void Machine::Impl::run(Instance& instance, std::uint32_t wireIndex, Host& host) {
    Wire& wire = instance.wires[wireIndex];
    for (;;) {
        runWire(instance, wireIndex, host);
        if (instance.halted || wire.waiting || !wire.queued) return;
        const std::size_t count = instance.program->nodes[instance.program->events[wireIndex].node].dataCount;
        std::array<Value, std::tuple_size_v<decltype(Signal::out)>> data;
        for (std::size_t i = 0; i < count; ++i) data[i] = wire.queue[wire.head * count + i].read();
        wire.head = (wire.head + 1) % kQueue;
        --wire.queued;
        if (!begin(instance, wireIndex, std::span(data).first(count))) return;
    }
}

// Põe na pilha o que sai do evento, com os dados dele no fio.
bool Machine::Impl::begin(Instance& instance, std::uint32_t wireIndex, std::span<const Value> data) {
    Wire& wire = instance.wires[wireIndex];
    const std::uint32_t nodeIndex = instance.program->events[wireIndex].node;
    const Node& node = instance.program->nodes[nodeIndex];
    instance.node = nodeIndex;
    if (!step(instance)) return false;
    for (Slot& slot : wire.data) slot.clear();
    for (std::size_t i = 0; i < data.size(); ++i)
        if (!store(instance, nodeIndex, wire.data[node.data + i], data[i])) return false;
    return pushOut(instance, wire, node, 0);
}

void Machine::Impl::fireEvent(Instance& instance, std::uint32_t wireIndex, Host& host, std::span<const Value> data) {
    if (instance.halted || instance.wires[wireIndex].waiting) return;
    if (begin(instance, wireIndex, data)) run(instance, wireIndex, host);
}

void Machine::Impl::fireNpcArrived(std::string_view npc, Host& host) {
    for (Instance& instance : instances) {
        if (instance.halted || instance.object != npc) continue;
        const Program& program = *instance.program;
        for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w)
            if (program.events[w].op == Op::NpcArrived && !instance.wires[w].waiting)
                fireEvent(instance, w, host);
    }
}

void Machine::Impl::updateNpcs(double seconds, Host& host) {
    intelligenceArrivals.clear();
    const bool initializing = std::any_of(instances.begin(), instances.end(),
        [](const Instance& instance) { return !instance.halted && !instance.started; });
    const bool assess = seconds > 0 && !initializing && !intelligenceProfiles.empty();
    std::optional<glm::vec3> observer;
    if (assess) {
        intelligenceTime += seconds;
        observer = host.player();
    }
    for (std::size_t index = 0; index < npcDefs.size(); ++index) {
        NpcState& view = npcViews[index];
        NpcRuntime& runtime = npcRuntime[index];
        view.root.reset();
        view.voice = npcDefs[index].voice;
        view.door = -1;
        if (runtime.interview && (!scene->story || !scene->story->interviewActive(runtime.interview) ||
                                  host.npcBusy(npcDefs[index].id))) {
            const auto serial = std::exchange(runtime.interview, 0);
            if (scene->story) scene->story->interviewEnded(serial, false);
            view.speech.reset();
            view.speechRemaining = 0;
            host.cutNpcSpeech(npcDefs[index].id);
        }
        const auto previousPhase = runtime.cognition.phase;
        const auto previousSerial = runtime.cognition.serial;
        std::optional<NpcPuppet> puppet;
        if (assess && intelligenceProfiles[index]) {
            puppet = host.npcPuppet(npcDefs[index].id);
            runtime.borrowed = puppet.has_value();
            if (puppet) {
                view.feet = puppet->feet;
                view.yaw = puppet->yaw;
                if (!puppet->settled) continue;
                view.walking = puppet->walking;
            }
            stepIntelligence(index, host, seconds, observer, puppet);
        }
        if ((previousPhase == intelligence::Phase::Running &&
             (runtime.cognition.serial != previousSerial || runtime.cognition.phase == intelligence::Phase::Interrupted ||
              runtime.cognition.phase == intelligence::Phase::Failed)) ||
            (runtime.cognition.serial != previousSerial && runtime.cognition.phase == intelligence::Phase::Failed)) continue;
        if (seconds == 0 && runtime.cognition.phase == intelligence::Phase::Running) continue;
        if (puppet && cognitiveWalk(index)) { // Quem move o corpo diz quando ele chegou.
            const auto serial = runtime.cognition.serial;
            if (puppet->arrived == serial) {
                if (finishIntelligence(index, serial, intelligence::Phase::Completed, &host, intelligence::Reason::Eligible))
                    intelligenceArrivals.push_back(index);
            } else if (puppet->failed == serial)
                finishIntelligence(index, serial, intelligence::Phase::Failed, &host, intelligence::Reason::DestinationUnreachable);
            continue;
        }
        const bool speaking = cognitiveSpeech(index);
        const bool helpWalk = cognitiveWalk(index) &&
            intelligenceProfiles[index]->rules[*runtime.cognition.rule].binding->helpValidity > 0;
        if (!view.pose.empty() && view.poseSeconds >= 0) view.poseSeconds += static_cast<float>(seconds);
        if (view.speechRemaining > 0) {
            view.speechRemaining -= static_cast<float>(seconds);
            if (view.speechRemaining <= 0) {
                if (cognitiveSpeech(index))
                    finishIntelligence(index, runtime.cognition.serial, intelligence::Phase::Completed, &host);
                else {
                    view.speechRemaining = 0;
                    view.speech.reset();
                    const auto serial = std::exchange(runtime.interview, 0);
                    if (serial && scene->story) scene->story->interviewEnded(serial, true);
                }
            }
        }
        if (view.rising > 0) {
            view.rising -= static_cast<float>(seconds);
            continue;
        }
        if (runtime.route.assigned && runtime.owner < instances.size() && instances[runtime.owner].halted) {
            endWalk(index);
            continue;
        }
        const NpcDef& def = npcDefs[index];
        glm::vec3 before = view.feet;
        float budget = 0.f;
        if (seconds > 0 && !speaking && view.pose != kFallPose && view.pose != kSitPose &&
            view.pose != "Carregado" && view.pose != "Morrendo" &&
            view.pose != "Deitado" && view.pose != "Dormindo") {
            if (const auto local = host.npcRoot(def.id, static_cast<float>(seconds));
                local && !host.npcBusy(def.id)) {
                const float c = std::cos(view.yaw), s = std::sin(view.yaw);
                view.root = RootAdvance{*local, {c * local->x + s * local->y, 0.f,
                                                c * local->y - s * local->x},
                                        {}, 0.f, runtime.route.assigned};
                budget = glm::length(*local);
            }
        }
        if (!runtime.route.assigned && !view.root) {
            view.walking = false;
            continue;
        }
        Traveler traveler{def.radius, def.height, def.radius * 2.f, true};
        if (!runtime.route.assigned) {
            view.walking = false;
            if (Navigator* nav = host.navigator(); nav && budget > 0.f) {
                view.root->used = nav->displaceRoot(view.feet, xz(view.root->requested), traveler);
                view.root->realized = view.feet - before;
                if (view.feet != before) runtime.controlled = true;
            }
            continue;
        }
        Navigator* nav = host.navigator();
        if (!nav) {
            if (cognitiveWalk(index)) {
                finishIntelligence(index, runtime.cognition.serial, intelligence::Phase::Failed, &host);
                continue;
            }
            const std::uint32_t owner = runtime.owner;
            endWalk(index);
            if (owner < instances.size()) {
                instances[owner].node = runtime.node;
                halt(instances[owner], "npc.andar sem suporte do host para navegação");
            }
            continue;
        }
        traveler.opens = true;
        if (runtime.retryRoute && cognitiveWalk(index)) {
            if (helpWalk) runtime.destination = host.npcCognitionLocal(runtime.perception->help->observation.point);
            else {
                const auto place = findDef(lugarDefs, runtime.destinationId);
                const auto stop = profileStop(index, place, *nav, runtime.destination);
                if (!stop) {
                    finishIntelligence(index, runtime.cognition.serial, intelligence::Phase::Failed, &host,
                                       intelligence::Reason::DestinationUnreachable);
                    continue;
                }
                runtime.destination = *stop;
            }
            runtime.route.clear();
            runtime.route.assigned = true;
            runtime.retryRoute = false;
            view.door = -1;
        }
        runtime.route.goal = runtime.destination;
        runtime.route.assigned = true;
        const int trials = runtime.route.trials;
        const auto progress = nav->follow(runtime.route, view.feet, view.yaw, runtime.destination,
                                          static_cast<float>(seconds), def.speed * runtime.pace, traveler, .05f,
                                          view.root ? budget : -1.f);
        if (view.root) {
            view.root->used = progress.rootUsed;
            view.root->realized = view.feet - before;
        }
        if (progress.traveled > 0) runtime.failTime = 0;
        if (progress.door >= 0) {
            view.door = progress.door;
            host.door(progress.door);
        }
        if (progress.arrived) {
            if (cognitiveWalk(index)) {
                const auto delta = view.feet - runtime.destination;
                const auto phase = glm::length(delta) <= .08f ? intelligence::Phase::Completed : intelligence::Phase::Failed;
                if (finishIntelligence(index, runtime.cognition.serial, phase, &host,
                        phase == intelligence::Phase::Completed ? intelligence::Reason::Eligible : intelligence::Reason::DestinationUnreachable) &&
                    phase == intelligence::Phase::Completed)
                    intelligenceArrivals.push_back(index);
            } else {
                endWalk(index);
                fireNpcArrived(def.id, host);
            }
        } else if (runtime.route.points.empty()) {
            view.walking = false;
            if (helpWalk) {
                if (runtime.cognitionReason != intelligence::Reason::PathBlocked) {
                    runtime.cognitionReason = intelligence::Reason::PathBlocked;
                    if (intelligenceMonitor.controller)
                        reportIntelligenceController(index, intelligence::Reason::Eligible, runtime.destination);
                }
                continue;
            }
            // Num terreno grande a procura acaba antes do destino; a seguinte tem mais fôlego, como em Navigator::seek.
            if (cognitiveWalk(index) && runtime.route.trials > trials && trials < Navigator::farTrials) {
                runtime.route.retry = 0;
                continue;
            }
            runtime.failTime += static_cast<float>(seconds);
            if (runtime.failTime >= 1.5f) {
                if (cognitiveWalk(index)) {
                    finishIntelligence(index, runtime.cognition.serial, intelligence::Phase::Failed, &host,
                                       intelligence::Reason::NavigationUnavailable);
                    continue;
                }
                const std::uint32_t owner = runtime.owner;
                endWalk(index);
                if (owner < instances.size()) {
                    instances[owner].node = runtime.node;
                    halt(instances[owner], "destino inalcançável para " + def.id + ": " + runtime.destinationId);
                }
            }
        } else {
            runtime.failTime = 0;
            view.walking = true;
            if (helpWalk && runtime.cognitionReason == intelligence::Reason::PathBlocked) {
                runtime.cognitionReason = intelligence::Reason::Eligible;
                if (intelligenceMonitor.controller)
                    reportIntelligenceController(index, intelligence::Reason::Eligible, runtime.destination);
            }
        }
    }
    for (const auto index : intelligenceArrivals) fireNpcArrived(npcDefs[index].id, host);
}

void Machine::Impl::updateNear(Host& host) {
    for (Instance& instance : instances) {
        if (instance.halted) continue;
        const Program& program = *instance.program;
        for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w) {
            if (program.events[w].op != Op::NpcNear) continue;
            instance.node = program.events[w].node;
            const auto player = host.player();
            if (!player) {
                halt(instance, "npc.perto sem suporte do host para o jogador");
                break;
            }
            const std::size_t npc = findDef(npcDefs, instance.object);
            if (npc == static_cast<std::size_t>(-1)) {
                halt(instance, "npc.perto vinculado a entidade que não é NPC: " + instance.object);
                break;
            }
            beginConsumption(instance, w);
            const float radius = static_cast<float>(read(instance, program.events[w].node, 0).number);
            if (!std::isfinite(radius) || radius < 0) {
                halt(instance, "raio de npc.perto inválido");
                break;
            }
            const bool insideNow = glm::length(npcViews[npc].feet - *player) <= radius;
            if (insideNow && !instance.near[w]) {
                instance.near[w] = 1;
                if (!instance.wires[w].waiting) fireEvent(instance, w, host);
            } else if (!insideNow && instance.near[w]) {
                instance.near[w] = 0;
            }
        }
    }
}

void Machine::Impl::adopt(std::vector<Instance>&& loaded) {
    instances = std::move(loaded);
    clockAt.reset();
    unresolved = true;
    failure.reset();
    failureAt = haltAt = {};
}

void Machine::Impl::enter(Host& next) {
    host = &next;
    scene = next.systems();
    if (!scene) scene = &none;
    if (unresolved && scene->targets) resolveSaved();
}

std::optional<std::string> Machine::Impl::leave() {
    for (auto& instance : instances) instance.node = Machine::kNoInstance;
    haltAt = std::exchange(failureAt, {});
    return std::exchange(failure, std::nullopt);
}

std::optional<std::string> Machine::Impl::advance(double seconds, Host& host) {
    const Turn turn(*this, host);
    if (!std::isfinite(seconds) || seconds < 0) seconds = 0;
    double clockSeconds = 0;
    const std::optional<double> clockBefore = clockAt;
    if (scene->clock) {
        const double now = scene->clock->now();
        if (clockAt) clockSeconds = std::max(0., now - *clockAt);
        clockAt = now;
    }
    drain(host);
    clockStep = scene->clock ? clockSeconds : seconds;
    clockMinute.reset();
    if (scene->clock) clockMinute = std::fmod(std::round((scene->clock->start() + scene->clock->now()) * 1000), 86'400'000.) / 60'000;
    updateNpcs(seconds, host);
    updateNear(host);
    drain(host);
    expire(seconds, clockSeconds, host);

    for (auto& instance : instances) {
        if (instance.halted) continue;
        for (std::uint32_t w = 0; w < instance.wires.size(); ++w) {
            Wire& wire = instance.wires[w];
            wire.waitDue = false;
            if (!wire.waiting || wire.ticket || wire.holding || wire.animation) continue;
            if (wire.clocked && !scene->clock) {
                refuse(instance, instance.program->events[w].node, kClockLost);
                break;
            }
            if (wire.fresh) {
                wire.fresh = false;
            } else {
                wire.remaining -= wire.clocked ? clockSeconds : seconds;
                if (wire.remaining <= 0) wire.waitDue = true;
            }
        }
    }

    for (auto& instance : instances) {
        if (instance.halted) continue;
        const Program& program = *instance.program;
        if (!instance.started) {
            instance.started = true;
            for (std::uint32_t w = 0; w < instance.wires.size() && !instance.halted; ++w)
                if (program.events[w].op == Op::Start) {
                    fireEvent(instance, w, host);
                    drain(host);
                }
        }
        for (std::uint32_t w = 0; w < instance.wires.size() && !instance.halted; ++w) {
            Wire& wire = instance.wires[w];
            if (wire.waitDue) {
                wire.waitDue = false;
                if (wire.waiting) {
                    wire.waiting = false;
                    wire.remaining = 0;
                    wire.clocked = false;
                    wire.fresh = false;
                    run(instance, w, host);
                    drain(host);
                }
            } else if (wire.holding) {
                hold(instance, w, seconds, host);
            }
            if (instance.halted) break;
            const EventInfo& event = program.events[w];
            if (event.op == Op::Entered) {
                watchArea(instance, w, host);
            } else if (event.op == Op::AimChanged) {
                watchAim(instance, w, host);
            } else if (event.op == Op::ClockReached) {
                watchClock(instance, w, clockBefore, host);
            } else if (event.op == Op::Interval) {
                instance.node = event.node;
                beginConsumption(instance, w);
                const double period = read(instance, event.node, 0).number;
                const bool clocked = flag(instance, event.node, 1);
                if (instance.halted || (clocked && !clock(instance, event.node))) break;
                if (!std::isfinite(period) || period <= 0) {
                    halt(instance, !std::isfinite(period) ? "intervalo inválido" : "intervalo ≤ 0");
                    break;
                }
                wire.elapsed += clocked ? clockSeconds : seconds;
                if (wire.elapsed >= period) {
                    fireEvent(instance, w, host);
                    wire.elapsed = std::fmod(wire.elapsed, period);
                    drain(host);
                }
            }
        }
    }

    for (auto& instance : instances) {
        instance.steps = 0;
        for (auto& wire : instance.wires) {
            wire.waitDue = false;
            wire.fresh = false;
        }
    }
    for (auto& deadline : deadlines) deadline.fresh = false;
    scene->signals.clear();
    return leave();
}

std::optional<std::string> Machine::Impl::trigger(std::uint32_t index, Host& host) {
    if (index >= instances.size() || instances[index].halted) return std::nullopt;
    const Turn turn(*this, host);
    Instance& instance = instances[index];
    const Program& program = *instance.program;
    const bool isNpc = findDef(npcDefs, instance.object) != static_cast<std::size_t>(-1);
    for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w) {
        const Op op = program.events[w].op;
        if (isNpc ? op == Op::NpcActivated : (op == Op::Switch || op == Op::ObjectActivated)) fireEvent(instance, w, host);
    }
    drain(host);
    return leave();
}

Machine::Machine() : impl_(std::make_unique<Impl>()) { impl_->listeners.resize(catalog().size()); }

Machine::Machine(const nlohmann::json& data, std::span<const std::string> lights, std::span<const std::string> cited)
    : impl_(std::make_unique<Impl>()) {
    impl_->build(data, lights, cited);
}

Machine::~Machine() = default;
Machine::Machine(Machine&&) noexcept = default;

const Machine::Halt& Machine::lastHalt() const { return impl_->haltAt; }
Machine& Machine::operator=(Machine&&) noexcept = default;

bool Machine::empty() const { return impl_->instances.empty(); }
std::size_t Machine::size() const { return impl_->instances.size(); }

std::uint32_t Machine::find(std::string_view object) const {
    auto found = impl_->byObject.find(std::string(object));
    if (found == impl_->byObject.end()) return kNoInstance;
    return found->second;
}

std::string_view Machine::object(std::uint32_t instance) const {
    if (instance >= impl_->instances.size()) return {};
    return impl_->instances[instance].object;
}

bool Machine::playable(std::uint32_t instance) const {
    if (instance >= impl_->instances.size()) return false;
    return impl_->instances[instance].playable;
}

bool Machine::playable(std::string_view object) const { return playable(find(object)); }

LightMask Machine::controlled() const { return impl_->controlledMask; }

LightMask Machine::wired() const { return impl_->wiredMask; }

// Soma `d` a tudo que guarda posição no mundo; tempos e IDs ficam como estão.
void Machine::translate(glm::vec3 d) {
    const auto shift = [&](Target& target) {
        if (target.kind == Target::Kind::Point) target.point += d;
    };
    const auto shiftSlot = [&](Slot& slot) { shift(slot.value.target); };
    const auto shiftSlots = [&](std::vector<Slot>& slots) {
        for (Slot& slot : slots) shiftSlot(slot);
    };
    Impl& m = *impl_;
    for (NpcDef& def : m.npcDefs) def.feet += d;
    for (NpcState& view : m.npcViews) view.feet += d;
    for (LugarDef& lugar : m.lugarDefs) lugar.position += d;
    for (NpcRuntime& runtime : m.npcRuntime) {
        runtime.destination += d;
        runtime.route.goal += d;
        for (Waypoint& point : runtime.route.points) point.p += d;
    }
    for (Slot& slot : m.commonInitial) shiftSlot(slot);
    for (Slot& slot : m.common) shiftSlot(slot);
    for (Instance& instance : m.instances) {
        shiftSlots(instance.initial);
        shiftSlots(instance.variables);
        shiftSlots(instance.cache);
        for (Wire& wire : instance.wires) {
            shiftSlots(wire.data);
            shiftSlots(wire.queue);
            shiftSlots(wire.inside);
            shiftSlot(wire.aimed);
            shift(wire.held);
            for (Loop& loop : wire.loops) shiftSlots(loop.items);
        }
    }
}

std::span<const NpcState> Machine::npcs() const { return impl_->npcViews; }

void Machine::lay(std::string_view npc, glm::vec3 feet) {
    const std::size_t index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1)) fail("NPC desconhecido no blueprint: " + std::string(npc));
    NpcState& view = impl_->npcViews[index];
    if (view.feet == feet) return;
    view.feet = feet;
    impl_->npcRuntime[index].controlled = true;
}

bool Machine::put(std::string_view npc, glm::vec3 feet) {
    const std::size_t index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1)) return false;
    if (!impl_->intelligenceProfiles.empty() && impl_->intelligenceProfiles[index])
        impl_->finishIntelligence(index, impl_->npcRuntime[index].cognition.serial,
                                  intelligence::Phase::Interrupted, impl_->host, intelligence::Reason::Explicit);
    lay(npc, feet);
    impl_->endWalk(index);
    return true;
}

std::optional<std::string> Machine::advance(double gameSeconds, Host& host) {
    return impl_->advance(gameSeconds, host);
}

std::optional<std::string> Machine::trigger(std::uint32_t instance, Host& host) {
    return impl_->trigger(instance, host);
}

std::optional<std::string> Machine::trigger(std::string_view object, Host& host) {
    return impl_->trigger(find(object), host);
}

void Machine::checkAnimationWaits(Host& host) const {
    for (const Instance& instance : impl_->instances)
        for (const Wire& wire : instance.wires)
            if (wire.animation && host.animationOutcome(wire.animation->npc, wire.animation->execution) == AnimationOutcome::Unknown)
                throw std::invalid_argument("execução de animação salva desconhecida para '" + wire.animation->npc + "'");
}

bool Machine::emit(const Signal& signal, Host& host) {
    const Impl::Turn turn(*impl_, host);
    const bool heard = impl_->deliver(signal, host);
    impl_->drain(host);
    return heard;
}

void Machine::hear(Host& host) {
    const Impl::Turn turn(*impl_, host);
    impl_->drain(host);
}

bool Machine::request(ActionId action, const Aim& aim, Host& host, bool early) {
    return impl_->request(action, aim, host, early);
}
bool Machine::awaits(ActionId action, const Actions* actions) const { return impl_->awaits(action, actions); }

bool Machine::resume(const Ticket& ticket, std::size_t exit, Host& host, std::span<const Value> out) {
    return impl_->resume(ticket, exit, host, out);
}

double Machine::property(std::string_view id, std::string_view name) const {
    const auto values = impl_->properties.find(name);
    if (values == impl_->properties.end()) return 0;
    const auto value = values->second.find(id);
    return value == values->second.end() ? 0 : value->second;
}

double Machine::shared(std::string_view name) const {
    const auto found = std::ranges::find(impl_->commonNames, name);
    if (found == impl_->commonNames.end()) return 0;
    const Value& value = impl_->common[std::size_t(found - impl_->commonNames.begin())].value;
    return impl_->commonTypes[std::size_t(found - impl_->commonNames.begin())] == PinType::Bool ? double(value.boolean) : value.number;
}

bool Machine::in(const Target& target, std::string_view group, const Targets& targets) const {
    return grouped(impl_->properties, targets, target, group);
}

} // namespace venn
