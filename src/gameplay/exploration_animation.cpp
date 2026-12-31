// O estado de animação dos NPCs de uma partida. Fica fora de exploration.cpp porque só o jogo liga a máquina:
// quem usa a exploração sem ela não precisa dos módulos de animação.
#include "exploration.hpp"
#include "../actors/actors.hpp"
#include "../audio/audio.hpp"
#include "../intelligence/intelligence.hpp"
#include "playable.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace venn {
namespace {
enum class ActingInput { None, Fear, Speed, Attention };

ActingInput actingInput(const animation::Parameter& param) {
    using Type = animation::ParameterType;
    if (param.type == Type::Float && param.id == "ia-medo") return ActingInput::Fear;
    if (param.type == Type::Float && param.id == "ia-velocidade") return ActingInput::Speed;
    if (param.type == Type::Bool && param.id == "ia-atencao") return ActingInput::Attention;
    return ActingInput::None;
}
}

void Exploration::bindRoot(const PlacedActor& npc, const animation::Bank::Use& use) {
    bool hasRoot = false;
    if (use.definition && use.poses) {
        const auto rooted = [&](std::string_view id) {
            const auto clip = use.poses->clips.find(id);
            return clip != use.poses->clips.end() && !clip->second.root.empty();
        };
        hasRoot = std::ranges::any_of(use.definition->states, [&](const auto& state) {
            return rooted(state.clip) || std::ranges::any_of(state.samples, [&](const auto& sample) {
                return rooted(sample.clip);
            });
        });
    }
    if (hasRoot) rootRigs.insert_or_assign(npc.id, RootRig{use.poses, npc.scale});
    else rootRigs.erase(npc.id);
}

void Exploration::syncAnimations() {
    rootRigs.clear();
    if (!bank) return;
    const auto absent = [&](std::string_view id) { return std::ranges::find(room.npcs, id, &PlacedActor::id) == room.npcs.end(); };
    controllers.prune(absent);
    std::erase_if(animationChoices, [&](const auto& one) { return absent(one.first); });
    for (const auto& npc : room.npcs) {
        animation::Bank::Use use;
        try {
            const auto choice = animationChoices.find(npc.id);
            use = bank->use(npc.id, npc.modelId, choice == animationChoices.end() ? std::string_view{} : choice->second);
        } catch (const std::runtime_error& error) {
            std::cerr << error.what() << '\n';
        }
        bindRoot(npc, use);
        const auto* now = controllers.find(npc.id);
        if (!use.definition) controllers.unbind(npc.id);
        else if (!now || now->definition() != use.definition) controllers.bind(npc.id, std::move(use.definition));
    }
}

void Exploration::bindAnimations(const std::filesystem::path& folder) {
    bindAnimationState(folder, nullptr);
}

void Exploration::bindAnimations(const std::filesystem::path& folder,
                                 std::shared_ptr<const intelligence::Package> candidate) {
    bindAnimationState(folder, &candidate);
}

void Exploration::bindAnimationState(const std::filesystem::path& folder,
                                     const std::shared_ptr<const intelligence::Package>* candidate) {
    const bool fresh = !animated || animated->first != folder;
    if (!fresh && animated->second == room.revision) return;
    if (fresh) {
        if (candidate) bindCognition(*candidate);
        else bindCognition(folder);
    }
    animated.emplace(folder, room.revision);
    if (fresh) {
        controllers = {};
        animationChoices.clear();
        bank.reset();
        try {
            bank = animation::loadBank(folder);
        } catch (const std::runtime_error& error) {
            std::cerr << error.what() << '\n';
        }
        static const AnimationOps ops{
            [](const Exploration& player) { return player.controllers.save(); },
            [](Exploration& player, const nlohmann::json& saved) { player.restoreAnimations(saved); },
            [](Exploration& player, const AnimationOrder& order) { return player.commandAnimation(order); },
            [](Exploration& player, std::string_view npc, std::uint32_t id) { return player.animationOutcome(npc, id); },
            [](Exploration& player, std::string_view npc, float dt) { return player.npcRoot(npc, dt); },
            [](const Audio& audio, int actor) { audio.cutVoice(actor); },
        };
        animationOps = &ops;
    }
    syncAnimations();
    if (!machine && (cognitivePackage || !rootRigs.empty()) && room.blueprints) {
        const auto npcs = room.blueprints->find("npcs");
        if (npcs != room.blueprints->end() &&
            (std::ranges::any_of(rootRigs, [&](const auto& rig) { return npcs->contains(rig.first); }) ||
             (cognitivePackage && std::ranges::any_of(npcs->items(), [&](const auto& npc) {
                 return cognitivePackage->profile(npc.key()) != nullptr;
             })))) {
            machine = std::make_shared<Machine>(*room.blueprints, room.lightIds, cited);
            if (cognitivePackage) machine->bindIntelligence(cognitivePackage);
            paths();
        }
    }
}

void Exploration::restoreAnimations(const nlohmann::json& saved) try {
    controllers = {};
    animationChoices.clear();
    if (!saved.is_null()) {
        if (!bank) throw std::invalid_argument("falta o pacote de animação da partida salva");
        const auto& entities = saved.at("entities");
        if (!entities.is_object()) throw std::invalid_argument("animação salva: entidades inválidas");
        for (const auto& [id, record] : entities.items()) {
            const auto npc = std::ranges::find(room.npcs, id, &PlacedActor::id);
            if (npc == room.npcs.end()) throw std::invalid_argument("animação salva: NPC desconhecido '" + id + "'");
            const auto& choice = record.at("controller").get_ref<const std::string&>();
            (void)bank->use(id, npc->modelId, choice);
            const auto authored = bank->catalog.of(id, npc->modelId);
            if (!authored || authored->id != choice) animationChoices.emplace(id, choice);
        }
        controllers.restore(saved, bank->catalog);
    }
    syncAnimations();
    if (animated) animated->second = room.revision;
} catch (const std::runtime_error& error) {
    throw std::invalid_argument(error.what());
} catch (const nlohmann::json::exception& error) {
    throw std::invalid_argument(std::string{"animação salva inválida: "} + error.what());
}

bool Exploration::changeController(std::string_view id, std::string_view choice) {
    if (!bank || choice.empty()) return false;
    const auto npc = std::ranges::find(room.npcs, id, &PlacedActor::id);
    if (npc == room.npcs.end()) return false;
    animation::Bank::Use use;
    try {
        use = bank->use(id, npc->modelId, choice);
    } catch (const std::runtime_error&) {
        return false;
    }
    bindRoot(*npc, use);
    const auto* active = controllers.find(id);
    if (!active || active->definition() != use.definition) controllers.bind(npc->id, std::move(use.definition));
    const auto authored = bank->catalog.of(id, npc->modelId);
    if (authored && authored->id == choice) animationChoices.erase(npc->id);
    else animationChoices.insert_or_assign(npc->id, choice);
    return true;
}

AnimationReply Exploration::commandAnimation(const AnimationOrder& order) {
    using Kind = AnimationOrder::Kind;
    const auto& [kind, npc, name, value, execution] = order;
    auto* instance = controller(npc);
    if (!instance && kind != Kind::Controller) return {0, "o NPC não tem controlador vinculado"};
    const float amount = static_cast<float>(value);
    switch (kind) {
    case Kind::Play: {
        const auto played = instance->play(name, amount);
        return {played, played ? "" : "o estado não é um clipe deste controlador"};
    }
    case Kind::Stop:
        return {0, instance->stop(execution, name, amount) ? "" : "a execução não está em curso ou o destino não é um estado sem clipe"};
    case Kind::Number:
    case Kind::Flag: {
        using Type = animation::ParameterType;
        const auto& params = instance->definition()->parameters;
        const auto param = std::ranges::find(params, name, &animation::Parameter::id);
        if (param != params.end() && actingInput(*param) != ActingInput::None &&
            machine && machine->hasIntelligence(npc))
            return {0, "parâmetro de animação dirigido pela inteligência"};
        if (param == params.end() || (param->type == Type::Bool) != (kind == Kind::Flag) ||
            (param->type == Type::Int && double(amount) != value) || !instance->set(name, amount))
            return {0, "parâmetro inexistente ou valor incompatível com o seu tipo"};
        return {};
    }
    case Kind::Trigger:
        return {0, instance->fire(name) ? "" : "gatilho inexistente"};
    case Kind::State:
        return {0, instance->request(name, amount) ? "" : "estado inexistente"};
    case Kind::Weight:
    case Kind::AuthoredWeight:
        return {0, instance->setWeight(name, kind == Kind::Weight ? std::optional(amount) : std::nullopt) ? "" : "camada inexistente ou peso inválido"};
    case Kind::Controller:
        return {0, changeController(npc, name) ? "" : "controlador inexistente ou sem clipes preparados para o modelo"};
    }
    std::unreachable();
}

AnimationOutcome Exploration::animationOutcome(std::string_view npc, std::uint32_t id) {
    if (const auto* instance = controller(npc)) switch (instance->outcome(id)) {
    case animation::Outcome::Running: return AnimationOutcome::Running;
    case animation::Outcome::Ended: return AnimationOutcome::Ended;
    case animation::Outcome::Interrupted: return AnimationOutcome::Interrupted;
    case animation::Outcome::Forgotten: break;
    }
    return AnimationOutcome::Unknown;
}

std::optional<glm::vec2> Exploration::npcRoot(std::string_view npc, float dt) {
    const auto rig = rootRigs.find(npc);
    auto* instance = controllers.find(npc);
    if (rig == rootRigs.end() || !instance) return std::nullopt;
    const auto sources = instance->motionSources(dt);
    if (sources.empty()) return std::nullopt;
    const auto& params = instance->definition()->parameters;
    const auto actingSpeed = [&](const animation::Source& source) {
        return source.speedParameter && actingInput(params[*source.speedParameter]) == ActingInput::Speed;
    };
    bool routeRequired = false;
    if (machine && std::ranges::any_of(sources, actingSpeed)) {
        const auto npcs = machine->npcs();
        const auto found = std::ranges::find(npcs, npc, &NpcState::id);
        if (found != npcs.end()) {
            const auto acting = machine->npcActing(static_cast<std::size_t>(found - npcs.begin()));
            routeRequired = acting && !acting->routed;
        }
    }
    bool suppressed = false;
    struct Contribution { glm::vec2 displacement{}; float weight{}; };
    const auto result = animation::fold(sources, [&](const animation::Source& source) {
        const auto clip = rig->second.poses->clips.find(source.clip);
        if (clip == rig->second.poses->clips.end() || clip->second.root.empty()) return Contribution{};
        if (routeRequired && actingSpeed(source)) {
            suppressed = true;
            return Contribution{};
        }
        return Contribution{clip->second.rootDelta(source.seconds, source.advance), 1.f};
    }, [](const Contribution& a, const Contribution& b, float alpha) {
        return Contribution{a.displacement + (b.displacement - a.displacement) * alpha,
                            a.weight + (b.weight - a.weight) * alpha};
    });
    if (result.weight <= 0.f) {
        if (suppressed) instance->realizeRoot(0.f);
        return std::nullopt;
    }
    return result.displacement * rig->second.scale;
}

void Exploration::animatePlayer(BanePose& pose, float dt) {
    pose.controller = {};
    if (!bank || !pose.model.empty()) {
        playerController.reset();
        return;
    }
    const auto& id = usualPlayable().id;
    const auto graph = bank->catalog.models.find(id);
    const auto poses = bank->models.find(id);
    if (graph == bank->catalog.models.end() || poses == bank->models.end()) {
        playerController.reset();
        return;
    }
    if (!playerController || playerController->definition() != graph->second)
        playerController.emplace(graph->second);
    auto& state = *playerController;
    const auto v = pose.wishVelocity.value_or(glm::vec2{});
    const float s = std::sin(pose.yaw), c = std::cos(pose.yaw);
    state.set("frente", v.x * s + v.y * c);
    state.set("lado", v.y * s - v.x * c);
    state.set("velocidade", glm::length(v));
    state.set("agachado", pose.crouched);
    state.set("mirando", pose.aiming);
    state.set("livre", !pose.ride && !pose.carrying && pose.action == BaneMotion::Auto && pose.hurt < .3f);
    state.step(dt);
    (void)state.take();
    pose.controller = {state.sources(), &poses->second, state.boneLayers()};
}

void Exploration::animate(const std::filesystem::path& folder, float dt) {
    bindAnimations(folder);
    if (!rootRigs.empty() && machine)
        for (const auto& npc : machine->npcs()) {
            if (!npc.root) continue;
            auto* instance = controllers.find(npc.id);
            if (!instance) continue;
            const float distance = glm::length(npc.root->local);
            const float fraction = distance > .000001f && distance - npc.root->used > .000001f
                                       ? std::clamp(npc.root->used / distance, 0.f, 1.f) : 1.f;
            instance->realizeRoot(fraction);
        }
    if (machine && machine->hasIntelligence()) {
        const auto npcs = machine->npcs();
        for (std::size_t index = 0; index < npcs.size(); ++index) {
            const auto& npc = npcs[index];
            auto* instance = controllers.find(npc.id);
            if (!instance) continue;
            const auto& params = instance->definition()->parameters;
            if (std::ranges::none_of(params, [](const auto& param) {
                    return actingInput(param) != ActingInput::None;
                })) continue;
            const auto acting = machine->npcActing(index);
            if (!acting) continue;
            const auto placed = std::ranges::find(room.npcs, npc.id, &PlacedActor::id);
            const bool present = placed != room.npcs.end() && !hidden(npc.id) && !claimed(npc.id);
            for (const auto& param : params) {
                float value = 0.f;
                switch (actingInput(param)) {
                case ActingInput::None: continue;
                case ActingInput::Fear:
                    if (present && moodNamed(npc.mood).value_or(placed->face.mood) == Mood::Fear &&
                        std::isfinite(placed->face.amount))
                        value = std::clamp(placed->face.amount, 0.f, 1.f);
                    break;
                case ActingInput::Speed:
                    if (present && acting->wishVelocity) value = glm::length(*acting->wishVelocity);
                    break;
                case ActingInput::Attention:
                    if (present && placed->face.gaze == Gaze::Free && acting->attention) value = 1.f;
                    break;
                }
                instance->set(param.id, value);
            }
        }
    }
    controllers.step(dt);
    animationFacts(controllers.take());
}

} // namespace venn
