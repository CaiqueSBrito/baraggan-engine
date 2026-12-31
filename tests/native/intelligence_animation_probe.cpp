// A sala recebe ações normais; o elenco só é lido e as duas poses são avaliadas na CPU.
#define main perceptionProbeMain
#include "intelligence_perception_probe.cpp"
#undef main
#define main animationRootProbeMain
#include "test_animation_root_probe.cpp"
#undef main

namespace venn {
void Audio::cutVoice(int) const { throw std::logic_error("a sonda de atuação não toca voz"); }
}

namespace {
constexpr char Rest[] = "repouso";

void writeActingBank(const fs::path& bank, const BodyRig& body) {
    writePackage(bank, body, true, false);
    const auto manifest = bank / "animacao.json";
    Json index;
    {
        std::ifstream input(manifest);
        input >> index;
    }
    auto& clips = index.at("poses").at(body.model).at("clips");
    const auto binary = bank / "animacao.bin";
    const auto restOffset = fs::file_size(binary);
    {
        // O repouso não reaproveita nenhum quadro ou metadado de raiz da passada.
        std::ofstream out(binary, std::ios::binary | std::ios::app);
        const auto& joints = body.neutral.world;
        const auto& parents = body.neutral.rig->parents;
        for (std::size_t joint = 0; joint < joints.size(); ++joint) {
            auto [at, turn] = joints[joint];
            if (const int parent = parents[joint]; parent >= 0) {
                const auto& up = joints[parent];
                const auto inverse = glm::conjugate(up.rotation);
                at = inverse * (at - up.origin);
                turn = inverse * turn;
            }
            const std::array sample{at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w};
            out.write(reinterpret_cast<const char*>(sample.data()), sizeof(sample));
        }
        out.close();
        check(bool(out), "não gravou a pose de repouso");
    }
    // A leitura interpola dois quadros lógicos; sem canais variáveis, o disco guarda só o primeiro.
    clips[Rest] = {{"frames", 2}, {"offset", restOffset}, {"varying", Json::array()}};
    index["clips"][Rest] = {{"duration", 1}, {"loop", true}};
    const Json moving{{"param", "ia-velocidade"}, {"op", ">"}, {"value", .01f}};
    const Json stopped{{"param", "ia-velocidade"}, {"op", "<="}, {"value", .01f}};
    const Json afraid{{"param", "ia-medo"}, {"op", ">"}, {"value", .5f}};
    index["controllers"]["morador"] = {
        {"entry", "auto"},
        {"parameters", {
            {"ia-medo", {{"type", "float"}, {"default", .37f}}},
            {"ia-velocidade", {{"type", "float"}, {"default", .42f}}},
            {"ia-atencao", {{"type", "bool"}, {"default", true}}},
            {"velocidade", {{"type", "float"}, {"default", .16f}}},
        }},
        {"states", {
            {"auto", {{"type", "auto"}}},
            {"calma", {{"type", "auto"}}},
            {"cautela", {{"type", "blend1d"}, {"speed", "ia-velocidade"}, {"samples", {
                {{"speed", 0}, {"clip", Rest}}, {{"speed", RootSpeed}, {"clip", Clip}},
            }}}},
            {"passo-livre", {{"type", "clip"}, {"clip", Clip}}},
        }},
        {"transitions", {
            {{"from", "auto"}, {"to", "calma"}},
            {{"from", "calma"}, {"to", "cautela"}, {"when", {moving, afraid}}},
            {{"from", "cautela"}, {"to", "calma"}, {"when", {stopped}}, {"duration", .20f}},
        }},
    };
    std::ofstream out(manifest);
    out << index;
    out.close();
    check(bool(out), "não gravou o grafo temporário de atuação");
}

Json vector2(glm::vec2 value) { return Json::array({value.x, value.y}); }
Json headRotation(glm::quat value) { return Json::array({value.x, value.y, value.z, value.w}); }

std::string_view gazeName(Gaze gaze) {
    switch (gaze) {
    case Gaze::Free: return "Free";
    case Gaze::Perceived: return "Perceived";
    case Gaze::Player: return "Player";
    case Gaze::Ahead: return "Ahead";
    }
    throw std::logic_error("modo de olhar desconhecido");
}

struct ActingBench : PerceptionBench {
    ActingBench(const Json& plan, const fs::path& bank, const fs::path& cast, Actors& actors, const BodyRig& rig)
        // O bind da animação abre também a inteligência. A abertura da bancada não recebe esse pacote.
        : PerceptionBench(bank / "sem-pacote" / "inteligencia.vig", plan),
          bank(bank), actors(actors), unfocused(cast), rig(rig), actorId(plan.at("ator").get<std::string>()) {
        player->bindAnimations(bank);
        actors.setResidentPosePolicy(false, false);
        unfocused.setResidentPosePolicy(false, false);
    }

    std::size_t npcIndex() const {
        const auto* machine = player->blueprintMachine();
        check(machine, "partida sem regras");
        const auto states = machine->npcs();
        const auto npc = std::ranges::find(states, actorId, &NpcState::id);
        check(npc != states.end(), "ator ausente da máquina de regras");
        return std::size_t(npc - states.begin());
    }

    Json frame() {
        const auto index = npcIndex();
        const auto& machine = *player->blueprintMachine();
        const auto before = machine.npcs()[index].feet;
        ++tick;
        view.time += Dt;
        for (auto* domain : scene.domains) domain->advance(Dt);
        player->circuits(view, Dt);
        player->animate(bank, Dt);
        player->advance(view, {}, Dt, audio);
        targets.frame(view);
        acoustics.update(view);
        check(player->failure().empty(), player->failure());

        const auto visible = player->npcs();
        const auto person = std::ranges::find(visible, actorId, &PlacedActor::id);
        check(person != visible.end(), "o corpo não está disponível para a pose CPU");
        const auto& pose = *person;
        auto control = pose;
        control.attention.reset();
        // Projetos sem perfil mantêm o observador como alvo em Free; o controle remove apenas esse alvo.
        if (control.face.gaze == Gaze::Free) control.face.gaze = Gaze::Perceived;
        const BanePose noPlayer{};
        actors.animate(view.eye, Dt, noPlayer, std::span{&pose, 1});
        unfocused.animate(view.eye, Dt, noPlayer, std::span{&control, 1});
        const auto body = actors.figure(actorId), comparison = unfocused.figure(actorId);
        const auto debug = actors.motionDebug(actorId, true);
        check(body && comparison && debug && !actors.bodies().empty(), "faltou a figura, a expressão ou o IK CPU");
        const auto head = body->rig->roles[motion::Head];
        const auto hips = body->rig->roles[motion::Hips];
        check(head != motion::None && hips != motion::None && !body->lost[head] && !body->lost[hips] &&
              !body->lost[rig.left] && !body->lost[rig.right] && !comparison->lost[head], "faltaram juntas na pose CPU");
        const auto aimed = body->world[head].rotation, straight = comparison->world[head].rotation;
        const auto contacts = pose.controller.rootFeet();
        const auto* instance = player->controller(actorId);
        check(instance, "ator sem controlador de animação");
        Json params = Json::object();
        for (const char* name : {"ia-medo", "ia-velocidade", "ia-atencao", "velocidade"}) {
            const auto value = instance->value(name);
            check(value.has_value(), name);
            params[name] = *value;
        }
        Json sources = Json::array();
        for (const auto& source : instance->sources()) {
            const float seconds = source.poseSeconds >= 0.f ? source.poseSeconds : source.seconds;
            sources.push_back({{"clip", source.clip}, {"weight", source.alpha}, {"tree", source.speedParameter.has_value()},
                               {"pose_seconds", seconds}});
        }

        const auto& npc = machine.npcs()[index];
        const auto acting = machine.npcActing(index);
        Json result = acting ? state(actorId) : Json::object();
        result.update(Json{
            {"frame", tick}, {"pes", point(npc.feet)}, {"andando", npc.walking},
            {"routed", acting && acting->routed}, {"delta_xz", horizontal(npc.feet - before)},
            {"attention", pose.attention ? point(*pose.attention) : Json{}}, {"gaze", gazeName(pose.face.gaze)},
            {"wish_speed", pose.wishVelocity ? Json(glm::length(*pose.wishVelocity)) : Json{}},
            {"animation", instance->state()}, {"params", std::move(params)}, {"sources", std::move(sources)},
            {"head", headRotation(aimed)}, {"head_control", headRotation(straight)},
            {"head_degrees", glm::degrees(angleBetween(aimed, straight))},
            {"hip_height", body->world[hips].origin.y - pose.feet.y},
            {"wrist_lift", rig.wristY(*body) - rig.wristY(rig.neutral)},
            {"fear", actors.bodies().front().deformation.expression[size_t(Shape::Fear)]},
            {"ik", debug->footIk}, {"held", debug->footHeld}, {"foot_contact", debug->footContact},
            {"root_weight", contacts.weight}, {"contact_weight", contacts.contactWeight},
            {"contacts", vector2(contacts.contact)},
            {"ankles", {point(body->world[rig.left].origin), point(body->world[rig.right].origin)}},
        });
        if (const auto& root = npc.root)
            result["root"] = {{"local", vector2(root->local)}, {"requested", point(root->requested)},
                              {"realized", point(root->realized)}, {"used", root->used}, {"routed", root->routed}};
        else result["root"] = nullptr;
        return result;
    }

    Json play(const std::string& verb, const Json& argument) {
        if (verb != "amostrar") return PerceptionBench::play(verb, argument);
        auto frames = Json::array();
        for (int i = 0, count = argument.get<int>(); i < count; ++i) frames.push_back(frame());
        return frames;
    }

    const fs::path& bank;
    Actors& actors;
    Actors unfocused;
    const BodyRig& rig;
    std::string actorId;
    int tick{};
};
} // namespace

int main(int argc, char** argv) {
    std::string context = "abrindo sonda CPU";
    try {
        if (argc != 3) throw std::invalid_argument("informe elenco.vig e o banco temporário");
        const fs::path cast(argv[1]), bank(argv[2]);
        auto plan = Json::parse(std::cin);
        auto& scene = plan.at("cena");
        const auto& id = plan.at("ator").get_ref<const std::string&>();
        Actors actors(cast);
        const auto rig = castBody(actors);
        const auto& roles = rig.neutral.rig->roles;
        check(roles[motion::Head] != motion::None && roles[motion::Hips] != motion::None,
              "o rig da passada precisa também de cabeça e quadril");
        scene.at("studio").at("npcs").at(id)["model"] = rig.model;
        scene.at("entities").at(id)["model"] = rig.model;
        writeActingBank(bank, rig);
        ActingBench bench(plan, bank, cast, actors, rig);
        auto result = Json::array();
        for (const auto& step : plan.at("passos")) {
            context = "passo " + std::to_string(result.size() + 1) + ": " + step.dump();
            result.push_back(bench.play(step.begin().key(), step.begin().value()));
        }
        std::cout << result << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << context << ": " << error.what() << '\n';
        return 1;
    }
}
