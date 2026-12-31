// Percursos isolados pelo quadro real da partida. As figuras são avaliadas na CPU, sem renderizador.
#include "actors/actors.hpp"
#include "gameplay/exploration.hpp"
#include "gameplay/player_actions.hpp"
#include "gameplay/scene_targets.hpp"
#include "gameplay/session.hpp"
#include "physics/ragdoll.hpp"
#include "render/view.hpp"
#include "world/navigation.hpp"
#include "world/studio.hpp"

#include <algorithm>
#include <array>
#include <barrier>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace venn;
using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr char Walker[] = "A/npc/anda", Control[] = "A/npc/controle", Goal[] = "A/alvo/beira";
constexpr char Clip[] = "passada", Marker[] = "meio";
constexpr float Dt = 1.f / 60.f, RootSpeed = 1.2f, WalkSpeed = .65f;
constexpr float Mm = .001f, BudgetTolerance = .002f, PhaseTolerance = .00001f;
constexpr float WallZ = 2.65f, WallHalf = .03f, Radius = .20f, LimitZ = WallZ - WallHalf - Radius;
constexpr float SlabStart = .65f, SlabHeight = .12f;
constexpr float ArmLift = .045f, Tau = 2.f * std::numbers::pi_v<float>;
constexpr unsigned PackageFrames = 61;

void check(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

void near(float actual, float expected, float tolerance, std::string_view message, int tick = 0) {
    if (std::abs(actual - expected) <= tolerance) return;
    throw std::runtime_error(std::string(message) + (tick ? " no quadro " + std::to_string(tick) : "") +
                             ": obtido " + std::to_string(actual) + ", esperado " + std::to_string(expected) +
                             " ± " + std::to_string(tolerance));
}

void near(glm::vec3 actual, glm::vec3 expected, float tolerance, std::string_view message, int tick = 0) {
    near(glm::distance(actual, expected), 0.f, tolerance, message, tick);
}

float horizontal(glm::vec3 p) { return glm::length(glm::vec2{p.x, p.z}); }
Json point(glm::vec3 p) { return Json::array({p.x, p.y, p.z}); }

void rootIntervals() {
    animation::ClipPoses clip;
    clip.duration = 1.f;
    clip.loop = true;
    clip.frames = 2;
    const glm::vec2 travel{.4f, 1.2f};
    clip.root = {{0.f, 0.f}, travel};
    const auto delta = [&](float start, float advance, float expected, std::string_view name) {
        near(glm::distance(clip.rootDelta(start, advance), travel * expected), 0.f, Mm, name);
    };
    delta(.95f, .1f, .1f, "intervalo de raiz na emenda");
    delta(.95f, 2.35f, 2.35f, "intervalo de raiz em mais de duas voltas");
    clip.root.back() = -travel;
    delta(.95f, .1f, -.1f, "intervalo de raiz com trajetória invertida");
    clip.loop = false;
    delta(.95f, .1f, -.05f, "intervalo de raiz preso ao fim sem repetição");
    delta(1.1f, 2.35f, 0.f, "raiz sem repetição já no fim");
    delta(-.2f, .25f, -.05f, "intervalo de raiz preso ao início sem repetição");

    clip.contacts = {{0.f, 1.f}, {1.f, 0.f}};
    animation::ModelPoses poses;
    poses.clips.emplace(Clip, std::move(clip));
    animation::Source source{Clip, .75f};
    source.poseSeconds = .25f;
    const auto contacts = animation::Playback{std::span{&source, 1}, &poses}.rootFeet();
    near(glm::distance(contacts.contact, glm::vec2{.25f, .75f}), 0.f, PhaseTolerance,
         "contato variável deve consultar a fase realizada, não o relógio lógico");
}

void packageProbe(const fs::path& temp) {
    const auto folder = temp / "pacote";
    fs::create_directory(folder);
    const std::array<float, 9> compact{1.f, 2.f, 3.f, 0.f, 0.f, 0.f, 1.f, 4.f, 5.f};
    const std::array<float, 21> legacy{1.f, 2.f, 3.f, 0.f, 0.f, 0.f, 1.f,
                                       1.f, 4.f, 3.f, 0.f, 0.f, 0.f, 1.f,
                                       1.f, 5.f, 3.f, 0.f, 0.f, 0.f, 1.f};
    const std::array<float, 6> root{0.f, 0.f, 0.f, 1.f, 0.f, 2.f};
    const std::array<float, 6> contacts{1.f, 0.f, .5f, .5f, 0.f, 1.f};
    {
        std::ofstream binary(folder / "animacao.bin", std::ios::binary);
        const auto write = [&](const auto& values) {
            binary.write(reinterpret_cast<const char*>(values.data()), std::streamsize(sizeof(values)));
        };
        write(compact); write(compact); write(legacy); write(root); write(contacts);
        binary.close();
        check(bool(binary), "não gravou banco da prova");
    }
    const Json timing{{"duration", 1}, {"loop", false}, {"markers", Json::array()}};
    Json manifest{{"format", 1}, {"clips", {{"compacto", timing}, {"outro", timing}, {"legado", timing}}},
                  {"controllers", Json::object()}, {"models", Json::object()}, {"instances", Json::object()},
                  {"poses", {{"figura", {{"parents", {-1}}, {"clips", {
                      {"compacto", {{"frames", 3}, {"offset", 0}, {"varying", {1}},
                                    {"root_offset", 156}, {"contact_offset", 180}}},
                      {"outro", {{"frames", 3}, {"offset", 36}, {"varying", {1}}}},
                      {"legado", {{"frames", 3}, {"offset", 72}}}}}}}}}};
    const auto save = [&](const fs::path& where, const Json& document) {
        std::ofstream text(where / "animacao.json");
        text << document;
        text.close();
        check(bool(text), "não gravou manifesto da prova");
    };
    save(folder, manifest);
    const auto bank = animation::loadBank(folder);
    check(bool(bank), "banco não carregado");
    const auto& clips = bank->models.at("figura").clips;
    const auto& first = clips.at("compacto");
    const auto& other = clips.at("outro");
    const auto& old = clips.at("legado");
    near(first.rootDelta(0.f, .5f).y, 1.f, PhaseTolerance, "raiz do pacote");
    near(first.contactAt(.5f).x, .5f, PhaseTolerance, "contato do pacote");
    check(!first.posesLoaded() && !other.posesLoaded() && !old.posesLoaded(), "raiz expandiu poses");

    constexpr size_t Readers = 8;
    std::barrier start(Readers);
    std::array<animation::ClipPoses::Span, Readers> spans{};
    std::array<std::exception_ptr, Readers> errors{};
    std::vector<std::jthread> threads;
    for (size_t i = 0; i < Readers; ++i) threads.emplace_back([&, i] {
        start.arrive_and_wait();
        try { spans[i] = first.at(0.f, 1); }
        catch (...) { errors[i] = std::current_exception(); }
    });
    threads.clear();
    for (size_t i = 0; i < Readers; ++i) {
        if (errors[i]) std::rethrow_exception(errors[i]);
        check(spans[i].a == spans[0].a && spans[i].b == spans[0].b, "poses não compartilhadas");
    }
    check(first.posesLoaded() && !other.posesLoaded() && !old.posesLoaded(), "expansão antecipada");
    const auto second = first.at(.5f, 1);
    const auto oldFirst = old.at(0.f, 1);
    const auto oldSecond = old.at(.5f, 1);
    for (size_t i = 0; i < 7; ++i) {
        check(spans[0].a[i] == legacy[i] && spans[0].b[i] == legacy[7 + i] &&
              second.b[i] == legacy[14 + i], "pose comprimida incorreta");
        check(oldFirst.a[i] == spans[0].a[i] && oldFirst.b[i] == spans[0].b[i] &&
              oldSecond.b[i] == second.b[i], "pose legada diferente");
    }
    check(!other.posesLoaded(), "outro clipe expandido");

    const auto invalid = temp / "invalido";
    fs::create_directory(invalid);
    fs::copy_file(folder / "animacao.bin", invalid / "animacao.bin");
    const auto refuse = [&](const Json& document) {
        save(invalid, document);
        bool rejected = false;
        try { (void)animation::loadBank(invalid); }
        catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "banco inválido foi aceito");
    };
    for (const Json& indices : {Json::array({7}), Json::array({2, 1}), Json::array({1, 1})}) {
        auto bad = manifest;
        bad["poses"]["figura"]["clips"]["compacto"]["varying"] = indices;
        refuse(bad);
    }
    auto bad = manifest;
    bad["poses"]["figura"]["clips"]["compacto"]["offset"] = -1;
    refuse(bad);
    bad = manifest;
    bad["poses"]["figura"]["clips"]["compacto"]["offset"] = 203;
    refuse(bad);
    save(invalid, manifest);
    const auto beforeTruncation = animation::loadBank(invalid);
    fs::resize_file(invalid / "animacao.bin", 12);
    refuse(manifest);
    bool readRejected = false;
    try { (void)beforeTruncation->models.at("figura").clips.at("outro").at(0.f, 1); }
    catch (const std::runtime_error&) { readRejected = true; }
    check(readRejected && !beforeTruncation->models.at("figura").clips.at("outro").posesLoaded(),
          "truncamento após abertura não foi recusado");
    std::cout << Json{{"bytes_antigos", sizeof(legacy)}, {"bytes_comprimidos", sizeof(compact)}} << '\n';
}

struct BodyRig {
    std::string model;
    ragdoll::Figure neutral;
    uint32_t left, right, wrist;
    int wristParent;

    float wristY(const ragdoll::Figure& body) const {
        return body.world[wrist].origin.y - body.world[wristParent].origin.y;
    }
    float ankleY(const ragdoll::Figure& body) const {
        return body.world[left].origin.y - body.world[right].origin.y;
    }
};

BodyRig castBody(const Actors& actors) {
    for (const auto& character : actors.characters()) {
        auto body = actors.figure(character.id, glm::vec3{0.f}, glm::quat{1.f, 0.f, 0.f, 0.f});
        if (!body) continue;
        const auto& rig = *body->rig;
        const auto left = rig.roles[motion::LeftAnkle], right = rig.roles[motion::RightAnkle];
        const auto wrist = rig.roles[motion::LeftWrist];
        if (left == motion::None || right == motion::None || wrist == motion::None || rig.parents[wrist] < 0) continue;
        return {character.id, std::move(*body), left, right, wrist, rig.parents[wrist]};
    }
    throw std::runtime_error("elenco preparado sem corpo humanoide com tornozelos e punho na figura");
}

void writePackage(const fs::path& folder, const BodyRig& rig, bool root, bool free) {
    fs::create_directory(folder);
    const auto& parents = rig.neutral.rig->parents;
    const auto& joints = rig.neutral.world;
    std::ofstream binary(folder / "animacao.bin", std::ios::binary);
    const auto write = [&](const auto& data) {
        binary.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size() * sizeof(float)));
    };
    std::vector<float> frame(parents.size() * animation::ClipPoses::Stride);
    for (unsigned i = 0; i < PackageFrames; ++i) {
        const float phase = float(i) / float(PackageFrames - 1);
        const float stride = .15f + .035f * std::cos(Tau * phase);
        for (size_t j = 0; j < parents.size(); ++j) {
            glm::vec3 at = joints[j].origin;
            glm::quat turn = joints[j].rotation;
            if (const int parent = parents[j]; parent >= 0) {
                const auto& up = joints[parent];
                glm::vec3 offset{0.f};
                // O corpo se abaixa e os pés se separam no mundo, com folga para a extensão do joelho.
                if (j == rig.left) offset = {0.f, .065f, stride};
                if (j == rig.right) offset = {0.f, .065f, -stride};
                if (j == rig.wrist) offset.y = ArmLift * std::sin(Tau * phase);
                const auto inverse = glm::conjugate(up.rotation);
                at = inverse * (at - up.origin + offset);
                turn = inverse * turn;
            } else at.y -= .065f;
            const size_t start = j * animation::ClipPoses::Stride;
            const std::array sample{at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w};
            std::ranges::copy(sample, frame.begin() + start);
        }
        write(frame);
    }
    Json block{{"frames", PackageFrames}, {"offset", 0}};
    if (root) {
        block["root_offset"] = PackageFrames * frame.size() * sizeof(float);
        for (unsigned i = 0; i < PackageFrames; ++i)
            write(std::array{0.f, RootSpeed * float(i) / float(PackageFrames - 1)});
        block["contact_offset"] = block.at("root_offset").get<size_t>() + PackageFrames * 2 * sizeof(float);
        for (unsigned i = 0; i < PackageFrames; ++i) write(std::array{1.f, 1.f});
    }
    binary.close();
    check(bool(binary), "não gravou amostras do pacote temporário");
    const Json timing{{"duration", 1}, {"loop", true}, {"markers", {{{"id", Marker}, {"time", .5f}}}}};
    const Json graph{{"entry", free ? Clip : "auto"},
                     {"states", {{"auto", {{"type", "auto"}}}, {Clip, {{"type", "clip"}, {"clip", Clip}}}}}};
    std::ofstream manifest(folder / "animacao.json");
    manifest << Json{{"format", 1}, {"clips", {{Clip, timing}}}, {"controllers", {{"morador", graph}}},
                     {"models", {{rig.model, "morador"}}}, {"instances", {{Control, ""}}},
                     {"poses", {{rig.model, {{"parents", parents}, {"clips", {{Clip, block}}}}}}}};
    manifest.close();
    check(bool(manifest), "não gravou índice do pacote temporário");
}

void makeRoom(Room& room, Json scene, const std::string& model, bool routed, bool inclined = true) {
    const StairFlight stairs{{-1.5f, 1.5f, 1.f, 8.f}, .20f};
    auto& studio = scene.at("studio");
    for (auto& npc : studio.at("npcs")) {
        npc["model"] = model;
        npc["gesture"] = "Nenhum";
    }
    constexpr float goalZ = 3.6f;
    scene["entities"][Goal]["position"] = {0.f, routed && inclined ? ramp(stairs, {0.f, goalZ}) : 0.f, goalZ};
    if (!routed) for (const char* name : {"bindings", "graphs", "rules", "actions"}) studio[name] = Json::object();
    Studio authoring;
    authoring.update(room, {}, scene);

    auto grid = std::make_shared<HeightGrid>();
    grid->origin = {-2., -2.};
    grid->spacing = .25;
    grid->nx = 16;
    grid->nz = 40;
    for (uint32_t j = 0; j <= grid->nz; ++j) {
        const float z = float(grid->origin.y + j * grid->spacing);
        const float height = routed && inclined ? .20f * std::clamp(z, 0.f, 1.f) : 0.f;
        grid->heights.insert(grid->heights.end(), grid->nx + 1, height);
    }
    if (routed) {
        const double height = inclined ? .20 : 0.;
        grid->roads.push_back({"via", {{0., -2.}, {0., 0.}, {0., 1.}, {0., 8.}}, {0., 0., height, height},
                               1.5, false, {-1.5, -2.}, {1.5, 8.}});
        if (inclined) room.flights.push_back(stairs);
    } else {
        room.slabs.push_back({{-1.5f, SlabStart}, {1.5f, 4.f}, -.15f, SlabHeight});
    }
    room.heightGrid = std::move(grid);
    room.hasNavigation = true;
    room.bodies.push_back({{0.f, WallZ}, {3.f, WallHalf}, {1.f, 0.f}, -1.f, 4.f});
    room.removed.push_back(uint8_t(routed));
}

void wall(Room& room, bool present) {
    room.removed.back() = uint8_t(!present);
    ++room.shifted;
}

struct Session {
    fs::path package;
    View view{{0.f, 1.6f, -1.5f}, {0.f, 0.f, -1.f}};
    PlayerActions keys;
    SceneTargets targets;
    Systems systems;
    Exploration player;
    int ticks{};

    Session(Room& room, fs::path folder) : package(std::move(folder)), player(room, view) {
        view.motion.fill({1.f, 0.f, 0.f, 0.f});
        keys.adopt(room.blueprints.get());
        systems.actions = &keys;
        systems.targets = &targets;
        systems.domains = {&targets};
        player.join(&systems);
        targets.open(player, room, view, [](std::string_view, glm::vec3, float, float) {});
    }

    void bind() { player.bindAnimations(package); }
    void press(std::string_view key) {
        const auto action = keys.at(PlayerActions::keyNamed(key), false);
        check(action && player.request(*action, false), "ação não recebida pela partida: " + std::string(key));
        check(player.failure().empty(), player.failure());
    }
    void step() {
        ++ticks;
        player.circuits(view, Dt);
        player.animate(package, Dt);
        targets.frame(view);
        if (!player.failure().empty()) throw std::runtime_error("quadro " + std::to_string(ticks) + ": " + player.failure());
    }
    const Machine& machine() const {
        const auto* rules = player.blueprintMachine();
        check(rules, "a partida não tem máquina de NPCs");
        return *rules;
    }
    const NpcState& npc(std::string_view id) const {
        const auto states = machine().npcs();
        const auto at = std::ranges::find(states, id, &NpcState::id);
        check(at != states.end(), "NPC sem estado físico: " + std::string(id));
        return *at;
    }
    const animation::Source& source() {
        const auto* controller = player.controller(Walker);
        check(controller && controller->sources().size() == 1 && controller->sources().front().clip == Clip,
              "a passada não é a fonte ativa do NPC");
        return controller->sources().front();
    }
    bool visible() {
        const auto bodies = player.npcs();
        return std::ranges::find(bodies, Walker, &PlacedActor::id) != bodies.end();
    }
};

struct MotionStep {
    glm::vec3 from, to;
    RootAdvance root;
    float proposal() const { return glm::length(root.local); }
    bool blocked() const { return root.used <= 1.e-6f; }
};

MotionStep rootStep(Session& game) {
    const auto before = game.npc(Walker).feet;
    game.step();
    const auto& npc = game.npc(Walker);
    if (!npc.root) throw std::runtime_error("sem proposta de raiz no quadro " + std::to_string(game.ticks));
    MotionStep move{before, npc.feet, *npc.root};
    near(glm::length(move.root.local - glm::vec2{0.f, RootSpeed * Dt}), 0.f, Mm, "avanço local e emenda da raiz", game.ticks);
    const float proposal = move.proposal();
    near(horizontal(move.root.requested), proposal, Mm, "pedido no mundo", game.ticks);
    near(move.root.realized, move.to - move.from, Mm, "realizado versus posição observada", game.ticks);
    const float realized = horizontal(move.root.realized);
    near(move.root.used, std::clamp(move.root.used, 0.f, proposal), BudgetTolerance, "consumo fora do orçamento", game.ticks);
    near(realized, std::min(realized, proposal), BudgetTolerance, "deslocamento excedeu proposta", game.ticks);
    const auto& still = game.npc(Control);
    near(still.feet, {1.1f, 0.f, 0.f}, Mm, "instância de controle se deslocou", game.ticks);
    check(!still.root, "instância desligada recebeu raiz");
    return move;
}

void rejected(const MotionStep& move, std::string_view context) {
    near(move.root.used, 0.f, 1.e-6f, context);
    near(move.to, move.from, Mm, context);
    near(move.to.z, std::min(move.to.z, LimitZ), Mm, "o NPC entrou na parede (incluindo o raio)");
}

struct Clock {
    float logical, visual;
    int cycle;
    bool consumed;
    double markers;

    float time() const { return float(cycle) + logical; }
};

Clock clockOf(Session& game) {
    const auto& source = game.source();
    const auto saved = game.player.controller(Walker)->save();
    const auto& run = saved.at("run");
    const auto& consumed = run.at("consumed");
    return {source.seconds, source.poseSeconds, run.at("cycle").get<int>(),
            std::find(consumed.begin(), consumed.end(), Json(Marker)) != consumed.end(), game.machine().shared("marcas")};
}

void logicalProgress(const Clock& before, const Clock& after, int frames) {
    near(after.time() - before.time(), frames * Dt, .0001f, "tempo lógico não acompanhou o quadro");
    const int markers = after.cycle - before.cycle + int(after.consumed) - int(before.consumed);
    near(float(after.markers - before.markers), float(markers), 0.f, "fatos entregues pela regra não acompanham o ciclo");
}

struct PoseSample {
    glm::vec3 left, right;
    float wrist{}, flatWrist{}, error{}, flatError{}, rise{}, riser{};
    std::array<bool, 2> held{};
    animation::RootFeet contacts;
};

class Poses {
public:
    Poses(Actors& grounded, Actors& flat, const BodyRig& body) : grounded(grounded), flat(flat), body(body) {
        nobody.visible = false;
    }

    PoseSample read(Session& game) {
        const auto npcs = game.player.npcs();
        const auto found = std::ranges::find(npcs, Walker, &PlacedActor::id);
        check(found != npcs.end(), "andarilho deve estar visível na amostra de pose");
        check(found->controller.rootGround, "o corpo não recebeu consulta de chão da partida");
        auto control = *found;
        control.controller.rootGround = nullptr;
        control.controller.rootGroundContext = nullptr;
        grounded.animate(game.view.eye, Dt, nobody, npcs);
        flat.animate(game.view.eye, Dt, nobody, std::span{&control, 1});
        const auto drawn = grounded.figure(Walker), plain = flat.figure(Walker);
        const auto debug = grounded.motionDebug(Walker), plainDebug = flat.motionDebug(Walker);
        check(drawn && plain && debug && plainDebug, "faltou figura ou telemetria em uma das duas poses CPU");
        check(!drawn->lost[body.left] && !drawn->lost[body.right] && !plain->lost[body.left] && !plain->lost[body.right],
              "a figura não contém os dois tornozelos íntegros");
        near(found->feet, game.npc(Walker).feet, Mm, "origem enviada ao desenho versus máquina física");
        near(debug->feet, found->feet, Mm, "origem da pose com chão versus máquina física");
        near(plainDebug->feet, found->feet, Mm, "origem da pose de controle versus máquina física");
        const glm::vec3 left = drawn->world[body.left].origin, right = drawn->world[body.right].origin;
        const auto supportAt = [&](glm::vec3 ankle) {
            return found->controller.rootGround(found->controller.rootGroundContext, {ankle.x, found->feet.y, ankle.z});
        };
        const float leftGround = supportAt(left), rightGround = supportAt(right);
        const float slope = leftGround - rightGround;
        const float neutral = body.ankleY(body.neutral);
        const auto riser = [](float z, float ground) {
            return z >= 1.f ? std::abs(ground - (.20f + 3.f * (z - 1.f) / 7.f)) : 0.f;
        };
        const auto contacts = found->controller.rootFeet();
        near(contacts.contactWeight, 1.f, PhaseTolerance, "peso de contato enviado ao IK");
        near(glm::distance(contacts.contact, glm::vec2{1.f}), 0.f, PhaseTolerance, "dois contatos preparados em apoio");
        return {left, right, body.wristY(*drawn), body.wristY(*plain), std::abs(body.ankleY(*drawn) - neutral - slope),
                std::abs(body.ankleY(*plain) - neutral - slope), std::abs(slope),
                std::max(riser(left.z, leftGround), riser(right.z, rightGround)), debug->footHeld, contacts};
    }

    void withoutBody(Session& game) {
        const auto npcs = game.player.npcs();
        check(std::ranges::find(npcs, Walker, &PlacedActor::id) == npcs.end(), "F4 não ocultou o corpo da cena");
        grounded.animate(game.view.eye, Dt, nobody, npcs);
        check(!grounded.figure(Walker), "NPC oculto ainda tinha uma figura desenhada");
    }

    void wrist(const PoseSample& sample, const animation::Source& source) const {
        const float phase = source.poseSeconds >= 0.f ? source.poseSeconds : source.seconds;
        const float expected = body.wristY(body.neutral) + ArmLift * std::sin(Tau * phase);
        near(sample.wrist, expected, .004f, "punho da figura não corresponde à fase realizada");
        near(sample.flatWrist, expected, .004f, "controle sem altura não recebeu a mesma fase");
    }

private:
    Actors& grounded;
    Actors& flat;
    const BodyRig& body;
    BanePose nobody{};
};

void writeMarchPackage(const fs::path& folder, const BodyRig& body) {
    fs::create_directory(folder);
    const auto& rig = *body.neutral.rig;
    const auto shoulder = rig.roles[motion::LeftShoulder];
    const auto elbow = rig.roles[motion::LeftElbow];
    check(shoulder != motion::None && elbow != motion::None && body.wrist != motion::None &&
          rig.parents[shoulder] >= 0, "corpo sem ombro, cotovelo ou punho esquerdo");
    const auto& joints = body.neutral.world;
    const float sign = joints[elbow].origin.x >= joints[shoulder].origin.x ? 1.f : -1.f;
    constexpr unsigned frames = 67;
    std::ofstream binary(folder / "animacao.bin", std::ios::binary);
    std::vector<float> frame(rig.parents.size() * animation::ClipPoses::Stride);
    for (unsigned i = 0; i < frames; ++i) {
        const float angle = sign * std::numbers::pi_v<float> * .25f *
                            std::sin(std::numbers::pi_v<float> * float(i) / float(frames - 1));
        for (size_t j = 0; j < rig.parents.size(); ++j) {
            auto at = joints[j].origin;
            auto turn = joints[j].rotation;
            if (j == shoulder) turn = glm::angleAxis(angle, glm::vec3{0.f, 0.f, 1.f}) * turn;
            if (rig.parents[j] >= 0) {
                const auto& up = joints[rig.parents[j]];
                const auto inverse = glm::conjugate(up.rotation);
                at = inverse * (at - up.origin);
                turn = inverse * turn;
            }
            const std::array sample{at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w};
            std::ranges::copy(sample, frame.begin() + j * animation::ClipPoses::Stride);
        }
        binary.write(reinterpret_cast<const char*>(frame.data()), std::streamsize(frame.size() * sizeof(float)));
    }
    binary.close();
    check(bool(binary), "não gravou clipe temporário da marcha");
    const Json timing{{"duration", 1.1}, {"loop", false}, {"markers", {{{"id", "alto"}, {"time", .55}}}}};
    const Json graph{{"entry", "auto"},
        {"states", {{"auto", {{"type", "auto"}}}, {"externo", {{"type", "clip"}, {"clip", "corpo"}}}}},
        {"transitions", {{{"from", "externo"}, {"to", "auto"}, {"wait_end", true}, {"duration", .65}}}},
        {"layers", {{{"id", "braco"}, {"clip", "aceno"}, {"mode", "override"}, {"weight", 0},
                      {"fade", .28}, {"mask", {{"braco_esquerdo", 1}}}}}}};
    std::ofstream manifest(folder / "animacao.json");
    manifest << Json{{"format", 1}, {"clips", {{"aceno", timing}, {"corpo", {{"duration", 1.1}, {"loop", false}}}}},
        {"controllers", {{"morador", graph}}},
        {"models", {{body.model, "morador"}}}, {"instances", {{Control, ""}}},
        {"poses", {{body.model, {{"parents", rig.parents},
            {"clips", {{"aceno", {{"frames", frames}, {"offset", 0}}},
                       {"corpo", {{"frames", frames}, {"offset", 0}}}}}}}}}};
    manifest.close();
    check(bool(manifest), "não gravou índice temporário da marcha");
}

float angleBetween(glm::quat a, glm::quat b) {
    return 2.f * std::acos(std::clamp(std::abs(glm::dot(a, b)), 0.f, 1.f));
}

Json march(Room& room, const fs::path& package, const fs::path& empty, const fs::path& saved,
           const std::string& cast, const BodyRig& body) {
    Session animated(room, package), control(room, empty);
    animated.bind();
    control.bind();
    check(animated.player.controller(Walker) && !control.player.controller(Walker), "vínculos da marcha incorretos");
    Actors a(cast), b(cast);
    check(bool(room.profiles), "perfil de marcha ausente");
    a.setMotion(*room.profiles);
    b.setMotion(*room.profiles);
    BanePose nobody{};
    nobody.visible = false;
    const auto shoulder = body.neutral.rig->roles[motion::LeftShoulder];
    struct Sample {
        ragdoll::Figure figure;
        MotionDebug debug;
        std::array<glm::vec3, 2> palms;
        float external;
        float waveWeight;
    };
    const auto draw = [&](Session& game, Actors& actors) {
        const auto npcs = game.player.npcs();
        const auto it = std::ranges::find(npcs, Walker, &PlacedActor::id);
        check(it != npcs.end(), "marcha sem corpo visível");
        const float external = it->controller.external();
        check(it->controller.boneLayers.size() <= 1, "marcha com mais de uma camada de ossos");
        const float waveWeight = it->controller.boneLayers.empty() ? 0.f : it->controller.boneLayers.front().weight;
        actors.animate(game.view.eye, Dt, nobody, npcs);
        auto figure = actors.figure(Walker);
        auto debug = actors.motionDebug(Walker);
        auto palms = actors.palms(Walker);
        check(figure && debug && palms && !debug->style.empty() && debug->clip != ~0u,
              "marcha sem figura, mãos ou captura nativa no quadro " + std::to_string(game.ticks));
        return Sample{std::move(*figure), *debug, *palms, external, waveWeight};
    };
    struct Baseline {
        glm::vec3 feet;
        float yaw;
        bool walking;
        MotionDebug debug;
        std::array<ragdoll::Pose, 2> ankles;
        glm::quat shoulder;
    };
    std::vector<Baseline> baseline;
    const auto sameNative = [&](const MotionDebug& da, const MotionDebug& db, int tick) {
        check(da.style == db.style && da.clip == db.clip && da.frame == db.frame &&
              da.mirrored == db.mirrored && da.jumped == db.jumped && da.gait == db.gait &&
              da.gaits == db.gaits, "traço nativo divergiu no quadro " + std::to_string(tick));
        near(da.rate, db.rate, .00001f, "taxa nativa", tick);
        for (size_t i = 0; i < da.queryPath.size(); ++i)
            near(glm::length(da.queryPath[i] - db.queryPath[i]), 0.f, .00001f, "consulta nativa", tick);
    };
    float maxHand = 0.f, peakA = 0.f, peakB = 0.f, pathError = 0.f, waveAnkleError = 0.f;
    float slipA = 0.f, slipB = 0.f, supportDistance = 0.f;
    int supportFrames = 0, markerFrame = 0, endFrame = 0, waveFrames = 0;
    bool marker = false, finished = false, waveFrameChanged = false;
    std::optional<Sample> previousA, previousB;
    glm::vec3 previousFeet{};
    const auto step = [&](bool wave) {
        animated.step();
        control.step();
        const auto& x = animated.npc(Walker);
        const auto& y = control.npc(Walker);
        const int tick = animated.ticks;
        check(!x.root && !y.root && x.walking == y.walking, "autoridade física divergente no quadro " + std::to_string(tick));
        pathError = std::max(pathError, glm::distance(x.feet, y.feet));
        near(x.feet, y.feet, Mm, "pés físicos pareados", tick);
        near(std::remainder(x.yaw - y.yaw, Tau), 0.f, .001f, "rumo pareado", tick);
        auto sa = draw(animated, a);
        auto sb = draw(control, b);
        const auto& da = sa.debug;
        const auto& db = sb.debug;
        sameNative(da, db, tick);
        check(da.footHeld == db.footHeld && da.footStepping == db.footStepping,
              "apoios divergentes no quadro " + std::to_string(tick));
        for (auto joint : {body.left, body.right}) {
            waveAnkleError = std::max(waveAnkleError, glm::distance(sa.figure.world[joint].origin, sb.figure.world[joint].origin));
            near(sa.figure.world[joint].origin, sb.figure.world[joint].origin, Mm, "tornozelos pareados", tick);
            near(angleBetween(sa.figure.world[joint].rotation, sb.figure.world[joint].rotation), 0.f,
                 glm::radians(.15f), "rotação dos tornozelos", tick);
        }
        baseline.push_back({y.feet, y.yaw, y.walking, db,
                            {sb.figure.world[body.left], sb.figure.world[body.right]},
                            sb.figure.world[shoulder].rotation});
        const float hand = glm::distance(sa.palms[0], sb.palms[0]);
        if (wave && sa.waveWeight > .001f) maxHand = std::max(maxHand, hand);
        if (previousA && previousB) {
            const float pa = glm::degrees(angleBetween(sa.figure.world[shoulder].rotation,
                                                       previousA->figure.world[shoulder].rotation));
            const float pb = glm::degrees(angleBetween(sb.figure.world[shoulder].rotation,
                                                       previousB->figure.world[shoulder].rotation));
            peakA = std::max(peakA, pa);
            peakB = std::max(peakB, pb);
            if (wave && sa.waveWeight > .001f && x.walking && horizontal(x.feet - previousFeet) > 1.e-6f) {
                bool supported = false;
                for (size_t i = 0; i < 2; ++i) {
                    if (!da.footHeld[i] || !previousA->debug.footHeld[i]) continue;
                    const auto joint = i ? body.right : body.left;
                    slipA += horizontal(sa.figure.world[joint].origin - previousA->figure.world[joint].origin);
                    slipB += horizontal(sb.figure.world[joint].origin - previousB->figure.world[joint].origin);
                    supported = true;
                }
                if (supported) {
                    ++supportFrames;
                    supportDistance += horizontal(x.feet - previousFeet);
                }
            }
            if (wave && sa.waveWeight > .001f && x.walking) {
                ++waveFrames;
                waveFrameChanged |= da.frame != previousA->debug.frame || da.clip != previousA->debug.clip;
            }
        }
        if (animated.machine().shared("marcas") == 1 && !marker) {
            marker = true;
            markerFrame = tick;
        }
        if (animated.machine().shared("fins") == 1 && !finished) {
            check(marker, "término antes do marcador no quadro " + std::to_string(tick));
            finished = true;
            endFrame = tick;
        }
        previousFeet = x.feet;
        previousA = std::move(sa);
        previousB = std::move(sb);
        return hand;
    };

    for (int i = 0; i < 30; ++i) step(false);
    check(control.npc(Walker).movement.empty() && previousB->debug.style == "Neutral",
          "repouso inicial não está em Normal/Neutral");
    animated.press("F2");
    control.press("F2");
    for (int i = 0; i < 120 && animated.npc(Walker).feet.z < .35f; ++i) step(false);
    check(animated.npc(Walker).feet.z >= .35f, "a marcha não iniciou");
    const int waveTriggerTick = animated.ticks;
    animated.press("F3");
    control.press("F3");
    animated.press("F8");
    control.press("F8");
    bool old = false;
    for (int i = 0; i < 180 && (!finished || i < 90); ++i) {
        step(true);
        if (animated.npc(Walker).movement == "Cautela" && control.npc(Walker).movement == "Cautela" &&
            previousA->debug.style == "Old") old = true;
    }
    check(old && finished && marker && markerFrame < endFrame, "aceno não concluiu com marcador e Cautela/Old");
    near(float(control.machine().shared("recusas")), 1.f, 0.f, "recusa sem pacote");
    near(float(animated.machine().shared("recusas")), 0.f, 0.f, "recusa com pacote");
    near(float(animated.machine().shared("marcas")), 1.f, 0.f, "marcador do aceno");
    near(float(animated.machine().shared("fins")), 1.f, 0.f, "término do aceno");
    check(animated.npc(Walker).walking && control.npc(Walker).walking && maxHand > .10f &&
          waveFrames > 0 && waveFrameChanged && supportFrames > 0 && supportDistance > 0.f,
          "aceno sem movimento, apoio ou deslocamento perceptível da mão");
    near(100.f * (slipA - slipB) / supportDistance, 0.f, .1f, "desvio do deslize em cm/m");
    near(float(control.machine().shared("marcas")), 0.f, 0.f, "marcador sem pacote");
    near(float(control.machine().shared("fins")), 0.f, 0.f, "término sem pacote");
    near(glm::distance(previousA->palms[0], previousB->palms[0]), 0.f, .005f, "mão após fade-out");
    const int bodyTriggerTick = animated.ticks;
    check(peakA <= std::max(30.f, peakB + 12.f), "salto angular excessivo no braço");
    for (int i = 0; i < 480 && animated.npc(Walker).walking; ++i) step(false);
    const int arrivalFrame = animated.ticks;
    check(animated.npc(Walker).feet.z > 3.5f && !animated.npc(Walker).walking, "não chegou à saída");
    const auto stopped = animated.npc(Walker).feet;
    for (int i = 0; i < 50; ++i) {
        step(false);
        check(!animated.npc(Walker).walking, "marcha reiniciou em repouso");
        near(animated.npc(Walker).feet, stopped, Mm, "posição em repouso", animated.ticks);
    }
    const float outgoingYaw = animated.npc(Walker).yaw;
    animated.press("F6");
    control.press("F6");
    const bool initialHeading = std::abs(std::remainder(outgoingYaw, Tau)) <= glm::radians(25.f);
    bool validTurn = false;
    int turnFrames = 0;
    for (int i = 0; i < 240; ++i) {
        step(false);
        ++turnFrames;
        const auto& returning = animated.npc(Walker);
        validTurn = initialHeading &&
            std::abs(std::remainder(returning.yaw - Tau * .5f, Tau)) <= glm::radians(25.f) &&
            stopped.z - returning.feet.z >= 1.f && returning.walking && control.npc(Walker).walking;
        if (validTurn) break;
    }
    const auto& returning = animated.npc(Walker);
    const Json turnDetails{{"ponto_inicial", point(stopped)}, {"ponto_final", point(returning.feet)},
                           {"progresso_menos_z_m", stopped.z - returning.feet.z},
                           {"angulo_inicial_rad", outgoingYaw}, {"angulo_final_rad", returning.yaw},
                           {"rotacao_rad", std::remainder(returning.yaw - outgoingYaw, Tau)},
                           {"quadros", turnFrames}, {"rumo_inicial_valido", initialHeading},
                           {"andando", returning.walking}, {"controle_andando", control.npc(Walker).walking},
                           {"valida", validTurn}};
    const auto savedFeet = control.npc(Walker).feet;
    const auto legacyAndPreview = [&] {
    const auto saving = saveSession(saved, {control.player, control.view, nullptr});
    check(saving.empty(), saving);
    std::ifstream file(saved);
    const auto data = Json::parse(file);
    check(!data.contains("animacao"), "save sem pacote contém animação");
    Session reopened(room, empty);
    reopened.bind();
    const auto loading = loadSession(saved, {reopened.player, reopened.view, nullptr});
    check(loading.empty(), loading);
    reopened.player.returned(reopened.view);
    check(reopened.npc(Walker).movement == "Cautela" && reopened.npc(Walker).walking,
          "save não restaurou movimento e rota");
    near(reopened.npc(Walker).feet, control.npc(Walker).feet, Mm, "posição restaurada");
    near(std::remainder(reopened.npc(Walker).yaw - control.npc(Walker).yaw, Tau), 0.f, .001f, "rumo restaurado");
    Actors restored(cast);
    restored.setMotion(*room.profiles);
    bool restoredOld = false;
    for (int i = 0; i < 30; ++i) {
        control.step();
        reopened.step();
        check(reopened.npc(Walker).walking == control.npc(Walker).walking && !reopened.npc(Walker).root,
              "autoridade ou rota divergente após carregar no quadro " + std::to_string(i + 1));
        near(reopened.npc(Walker).feet, control.npc(Walker).feet, Mm, "rota após carregar", i + 1);
        near(std::remainder(reopened.npc(Walker).yaw - control.npc(Walker).yaw, Tau), 0.f, .001f,
             "rumo após carregar", i + 1);
        restoredOld |= draw(reopened, restored).debug.style == "Old";
    }
    check(restoredOld, "save não selecionou Old");
    reopened.press("F9");
    bool neutral = false;
    const auto beforeNormal = reopened.npc(Walker).feet;
    for (int i = 0; i < 60; ++i) {
        reopened.step();
        neutral |= draw(reopened, restored).debug.style == "Neutral";
    }
    check(reopened.npc(Walker).movement.empty() && neutral &&
          glm::distance(reopened.npc(Walker).feet, beforeNormal) > .1f, "Normal não retomou Neutral na rota");

    restored.animate(reopened.view.eye, Dt, nobody, {});
    bool idle = false, moving = false, turning = false, changed = false;
    uint32_t lastFrame = ~0u;
    for (int i = 0; i < 600; ++i) {
        auto pose = rehearse(Walker, body.model, glm::vec3{0.f}, Posture::Normal, i * Dt);
        idle |= i < 60 && glm::length(*pose.wishVelocity) < .001f;
        moving |= glm::length(*pose.wishVelocity) > .1f;
        turning |= std::abs(pose.yaw) > 2.8f;
        restored.animate(reopened.view.eye, Dt, nobody, std::span{&pose, 1});
        const auto debug = restored.motionDebug(Walker);
        check(debug && debug->style == "Neutral", "ensaio sem captura Neutral");
        if (lastFrame != ~0u && debug->frame != lastFrame) changed = true;
        lastFrame = debug->frame;
    }
    check(idle && moving && turning && changed, "ensaio não mostrou repouso, avanço, curva e captura");
    };

    a.animate(animated.view.eye, Dt, nobody, {});
    b.animate(control.view.eye, Dt, nobody, {});
    Session waveThenWhole(room, package), wholeOnly(room, package);
    waveThenWhole.bind();
    wholeOnly.bind();
    check(waveThenWhole.player.controller(Walker) && wholeOnly.player.controller(Walker),
          "vínculos externos ausentes");
    float peakReturn = 0.f, peakControlReturn = 0.f, peakAnkleReturn = 0.f, peakControlAnkleReturn = 0.f;
    float externalAnkleError = 0.f, returnAnkleError = 0.f;
    float arrivalError = 0.f, stoppedError = 0.f;
    float bestError = 1.e9f;
    int bestTick = 0, externalFrames = 0, returnedFrame = 0, firstPostFrame = 0, consecutive = 0, recoveredTick = 0;
    int lastTick = 0;
    std::array<int, 2> freeBody{}, freeReference{};
    std::array<int, 2> firstFreeBody{}, firstFreeReference{}, releaseBody{}, releaseReference{};
    std::array<int, 2> supportBody{}, supportReference{};
    std::array<float, 2> supportErrorBody{}, supportErrorReference{};
    std::array<bool, 2> returnReleaseBody{}, returnReleaseReference{};
    const int turnTriggerTick = arrivalFrame + 50;
    bool fullExternal = false, returnBlend = false, externalFrameChanged = false;
    Json lastExternal, halfBlend, zeroFrame, afterZero, bestDetails;
    Json arrivalDetails, stoppedDetails, returnFirstStep, returnLast;
    std::optional<Sample> previousWhole, previousOther;
    const auto diagnostics = [](const MotionDebug& d) {
        return Json{{"sink", d.sink}, {"footing", d.footing},
                    {"footHeld", d.footHeld}, {"footStepping", d.footStepping}};
    };
    for (int before = 0; before < static_cast<int>(baseline.size()); ++before) {
        if (before == 30) {
            waveThenWhole.press("F2");
            wholeOnly.press("F2");
        }
        if (before == waveTriggerTick) {
            waveThenWhole.press("F3");
            waveThenWhole.press("F8");
            wholeOnly.press("F8");
        }
        if (before == bodyTriggerTick) {
            waveThenWhole.press("F7");
            wholeOnly.press("F7");
        }
        if (before == turnTriggerTick) {
            waveThenWhole.press("F6");
            wholeOnly.press("F6");
        }
        waveThenWhole.step();
        wholeOnly.step();
        const int tick = waveThenWhole.ticks;
        lastTick = tick;
        const auto& base = baseline.at(size_t(tick - 1));
        const auto& x = waveThenWhole.npc(Walker);
        const auto& y = wholeOnly.npc(Walker);
        check(!x.root && !y.root && x.walking == base.walking && y.walking == base.walking,
              "autoridade externa divergente no quadro " + std::to_string(tick));
        for (const auto* npc : {&x, &y}) {
            near(npc->feet, base.feet, Mm, "trajeto externo", tick);
            near(std::remainder(npc->yaw - base.yaw, Tau), 0.f, .001f, "rumo externo", tick);
        }
        auto sa = draw(waveThenWhole, a);
        auto sb = draw(wholeOnly, b);
        sameNative(sa.debug, base.debug, tick);
        sameNative(sb.debug, base.debug, tick);
        const auto state = waveThenWhole.player.controller(Walker)->state();
        const auto otherState = wholeOnly.player.controller(Walker)->state();
        check(state == otherState, "estados externos divergentes no quadro " + std::to_string(tick));
        float errorA = 0.f, errorB = 0.f;
        for (size_t i = 0; i < 2; ++i) {
            const auto joint = i ? body.right : body.left;
            const auto& pa = sa.figure.world[joint];
            const auto& pb = sb.figure.world[joint];
            errorA = std::max(errorA, glm::distance(pa.origin, base.ankles[i].origin));
            errorB = std::max(errorB, glm::distance(pb.origin, base.ankles[i].origin));
            if (before >= bodyTriggerTick) {
                near(pa.origin, pb.origin, Mm, "tornozelos entre execuções externas", tick);
                near(angleBetween(pa.rotation, pb.rotation), 0.f, glm::radians(.15f),
                     "rotação entre execuções externas", tick);
            } else {
                near(pa.origin, base.ankles[i].origin, Mm, "aceno antes do corpo", tick);
                near(pb.origin, base.ankles[i].origin, Mm, "baseline antes do corpo", tick);
            }
        }
        if (before >= bodyTriggerTick) {
            near(sa.external, sb.external, 1.e-6f, "peso externo entre execuções", tick);
            near(sa.debug.sink, sb.debug.sink, 1.e-6f, "sink entre execuções", tick);
            near(sa.debug.footing, sb.debug.footing, 1.e-6f, "footing entre execuções", tick);
            check(sa.debug.footHeld == sb.debug.footHeld && sa.debug.footStepping == sb.debug.footStepping,
                  "apoios externos divergentes no quadro " + std::to_string(tick));
            check(sa.waveWeight == 0.f && sb.waveWeight == 0.f,
                  "aceno residual durante corpo no quadro " + std::to_string(tick));
            externalAnkleError = std::max({externalAnkleError, errorA, errorB});
            const Json row{{"quadro", tick}, {"estado", std::string(state)},
                {"com_aceno", {{"corpo", sa.external}, {"braco", sa.waveWeight},
                               {"erro_tornozelos_m", errorA}, {"apoio", diagnostics(sa.debug)}}},
                {"sem_aceno", {{"corpo", sb.external}, {"braco", sb.waveWeight},
                               {"erro_tornozelos_m", errorB}, {"apoio", diagnostics(sb.debug)}}},
                {"referencia", diagnostics(base.debug)}};
            if (state == "externo") lastExternal = row;
            if (sa.external >= .95f && x.walking) {
                fullExternal = true;
                ++externalFrames;
                if (previousWhole)
                    externalFrameChanged |= sa.debug.frame != previousWhole->debug.frame ||
                                            sa.debug.clip != previousWhole->debug.clip;
            }
            if (fullExternal && state == "auto" && sa.external > .001f) returnBlend = true;
            if (returnBlend && sa.external > 0.f && sa.external <= .5f && halfBlend.is_null()) halfBlend = row;
            if (returnBlend && state == "auto" && sa.external == 0.f && !returnedFrame) {
                check(x.walking, "peso externo zerou após parar");
                returnedFrame = tick;
                zeroFrame = row;
            } else if (returnedFrame && tick == returnedFrame + 1) {
                firstPostFrame = tick;
                afterZero = row;
            }
            const bool returnWindow = returnBlend && (!returnedFrame || tick <= returnedFrame + 12);
            if (returnWindow && previousWhole && tick > 1) {
                const auto& prior = baseline.at(size_t(tick - 2));
                peakReturn = std::max({peakReturn, glm::degrees(angleBetween(
                    sa.figure.world[shoulder].rotation, previousWhole->figure.world[shoulder].rotation)),
                    glm::degrees(angleBetween(sb.figure.world[shoulder].rotation,
                                               previousOther->figure.world[shoulder].rotation))});
                peakControlReturn = std::max(peakControlReturn, glm::degrees(angleBetween(base.shoulder, prior.shoulder)));
                for (size_t i = 0; i < 2; ++i) {
                    const auto joint = i ? body.right : body.left;
                    peakAnkleReturn = std::max({peakAnkleReturn, glm::degrees(angleBetween(
                        sa.figure.world[joint].rotation, previousWhole->figure.world[joint].rotation)),
                        glm::degrees(angleBetween(sb.figure.world[joint].rotation,
                                                   previousOther->figure.world[joint].rotation))});
                    peakControlAnkleReturn = std::max(peakControlAnkleReturn, glm::degrees(angleBetween(
                        base.ankles[i].rotation, prior.ankles[i].rotation)));
                }
                returnAnkleError = std::max({returnAnkleError, errorA, errorB});
            }
            if (tick == arrivalFrame) {
                arrivalDetails = row;
                arrivalError = std::max(errorA, errorB);
            }
            if (before == turnTriggerTick - 1) {
                stoppedDetails = row;
                stoppedError = std::max(errorA, errorB);
            }
            const bool advanced = tick > 1 &&
                horizontal(base.feet - baseline.at(size_t(tick - 2)).feet) > 1.e-6f;
            if (before >= turnTriggerTick) {
                if (advanced && returnFirstStep.is_null()) returnFirstStep = row;
                returnLast = row;
            }
            if (returnedFrame) {
                check(state == "auto" && sa.external == 0.f && sb.external == 0.f,
                      "corpo não permaneceu em auto no quadro " + std::to_string(tick));
                const float error = std::max(errorA, errorB);
                if (x.walking && y.walking) {
                    if (error < bestError) {
                        bestError = error;
                        bestTick = tick;
                        bestDetails = row;
                    }
                    for (size_t i = 0; i < 2; ++i) {
                        freeBody[i] += !sa.debug.footHeld[i];
                        freeReference[i] += !base.debug.footHeld[i];
                    }
                }
                if (tick > 1 && previousWhole) {
                    const auto& prior = baseline.at(size_t(tick - 2));
                    for (size_t i = 0; i < 2; ++i) {
                        const bool heldBody = sa.debug.footHeld[i];
                        const bool heldReference = base.debug.footHeld[i];
                        const bool wasBody = previousWhole->debug.footHeld[i];
                        const bool wasReference = prior.debug.footHeld[i];
                        if (!heldBody && !firstFreeBody[i]) firstFreeBody[i] = tick;
                        if (!heldReference && !firstFreeReference[i]) firstFreeReference[i] = tick;
                        if (tick > returnedFrame && wasBody && !heldBody && !releaseBody[i]) releaseBody[i] = tick;
                        if (tick > returnedFrame && wasReference && !heldReference && !releaseReference[i])
                            releaseReference[i] = tick;
                        if (tick > returnedFrame && !wasBody && heldBody && firstFreeBody[i] && !supportBody[i]) {
                            supportBody[i] = tick;
                            const auto joint = i ? body.right : body.left;
                            supportErrorBody[i] = glm::distance(sa.figure.world[joint].origin, base.ankles[i].origin);
                        }
                        if (tick > returnedFrame && !wasReference && heldReference &&
                            firstFreeReference[i] && !supportReference[i]) {
                            supportReference[i] = tick;
                            const auto joint = i ? body.right : body.left;
                            supportErrorReference[i] = glm::distance(sa.figure.world[joint].origin, base.ankles[i].origin);
                        }
                        if (before >= turnTriggerTick) {
                            returnReleaseBody[i] = returnReleaseBody[i] || (wasBody && !heldBody);
                            returnReleaseReference[i] = returnReleaseReference[i] || (wasReference && !heldReference);
                        }
                    }
                }
                if (before >= turnTriggerTick) {
                    consecutive = x.walking && y.walking && advanced && error <= Mm ? consecutive + 1 : 0;
                    if (consecutive >= 6 && !recoveredTick) recoveredTick = tick;
                }
            }
        }
        previousWhole = std::move(sa);
        previousOther = std::move(sb);
    }
    check(fullExternal && returnBlend && returnedFrame && firstPostFrame && lastTick >= returnedFrame + 12 &&
          externalFrames > 0 &&
          externalFrameChanged && !lastExternal.is_null() && !halfBlend.is_null() &&
          !zeroFrame.is_null() && !afterZero.is_null(), "prova externa sem transição ou amostras completas");
    Json feetDetails = Json::array();
    for (size_t i = 0; i < 2; ++i) {
        feetDetails.push_back({
            {"pe", i ? "direito" : "esquerdo"},
            {"corpo", {{"livre_primeiro_quadro", firstFreeBody[i]}, {"desprendimento_quadro", releaseBody[i]},
                       {"novo_apoio_quadro", supportBody[i]}, {"novo_apoio_erro_m", supportErrorBody[i]},
                       {"livre_quadros_andando", freeBody[i]}, {"desprendeu_na_volta", returnReleaseBody[i]}}},
            {"referencia", {{"livre_primeiro_quadro", firstFreeReference[i]},
                            {"desprendimento_quadro", releaseReference[i]},
                            {"novo_apoio_quadro", supportReference[i]},
                            {"novo_apoio_erro_m", supportErrorReference[i]},
                            {"livre_quadros_andando", freeReference[i]},
                            {"desprendeu_na_volta", returnReleaseReference[i]}}}});
    }
    const Json recoveryDetails{
        {"recuperacao_quadro", recoveredTick}, {"ultimo_quadro", lastTick}, {"retorno_zero_quadro", returnedFrame},
        {"recuperacao_apos_zero_quadros", recoveredTick ? recoveredTick - returnedFrame : 0},
        {"quadros_consecutivos_fim_volta", consecutive},
        {"livres_corpo", freeBody}, {"livres_referencia", freeReference}, {"pes", feetDetails},
        {"menor_erro_m", bestError}, {"menor_erro_quadro", bestTick}, {"melhor_amostra", bestDetails},
        {"apos_zero", afterZero}, {"meia_volta", turnDetails},
        {"chegada", arrivalDetails}, {"parada", stoppedDetails},
        {"primeira_passada_volta", returnFirstStep}, {"fim_volta", returnLast}};
    check(!arrivalDetails.is_null() && !stoppedDetails.is_null() && !returnFirstStep.is_null() &&
          !returnLast.is_null() && arrivalError <= Mm && stoppedError <= Mm && recoveredTick > 0 &&
          consecutive >= 6, "apoio não recuperado nos marcos do percurso: " + recoveryDetails.dump());
    check(peakReturn <= std::max(30.f, peakControlReturn + 12.f), "salto angular excessivo no braço externo");
    check(peakAnkleReturn <= std::max(30.f, peakControlAnkleReturn + 12.f),
          "salto angular excessivo nos tornozelos externos");
    check(validTurn, "retorno não fez meia-volta e avançou um metro: " + turnDetails.dump() +
          "; quadro após peso zero: " + afterZero.dump());
    legacyAndPreview();
    near(float(animated.machine().shared("marcas")), 1.f, 0.f, "marcadores finais");
    near(float(animated.machine().shared("fins")), 1.f, 0.f, "términos finais");
    return {{"aceno", {{"quadros", waveFrames}, {"apoios_quadros", supportFrames},
             {"deslize_cm_m", 100.f * slipA / supportDistance},
             {"controle_deslize_cm_m", 100.f * slipB / supportDistance},
             {"diferenca_deslize_cm_m", 100.f * (slipA - slipB) / supportDistance},
             {"mao_max_m", maxHand}, {"marcador_quadro", markerFrame}, {"termino_quadro", endFrame}}},
            {"externo", {{"quadros_peso_cheio", externalFrames}, {"pico_retorno_graus", peakReturn},
                         {"controle_pico_retorno_graus", peakControlReturn},
                         {"pico_tornozelos_retorno_graus", peakAnkleReturn},
                         {"controle_pico_tornozelos_retorno_graus", peakControlAnkleReturn},
                         {"contraste_tornozelos_m", externalAnkleError},
                         {"contraste_saida_cauda_m", returnAnkleError},
                         {"retorno_zero_quadro", returnedFrame}, {"primeiro_pos_quadro", firstPostFrame},
                         {"recuperacao_quadro", recoveredTick}, {"menor_erro_m", bestError},
                         {"menor_erro_quadro", bestTick}, {"diagnostico_recuperacao", recoveryDetails},
                         {"livres_corpo", freeBody}, {"livres_referencia", freeReference},
                         {"recuperacao_apos_zero_quadros", recoveredTick - returnedFrame},
                         {"amostras", {{"ultimo_externo", lastExternal}, {"mistura", halfBlend},
                                       {"zero", zeroFrame}, {"apos_zero", afterZero}}}}},
            {"meia_volta", turnDetails},
            {"pico_braco_graus", peakA}, {"controle_pico_braco_graus", peakB},
            {"erro_trajeto_m", pathError}, {"erro_tornozelos_aceno_m", waveAnkleError},
            {"chegada_quadro", arrivalFrame},
            {"chegada_m", point(stopped)}, {"retorno_salvo_m", point(savedFeet)},
            {"ensaio_quadros", 600}};
}

struct SurfaceSamples {
    int held{}, contrasting{};
    float rise{}, error{}, flatError{}, improvement{}, riser{};

    void add(const PoseSample& sample) {
        riser = std::max(riser, sample.riser);
        if (!sample.held[0] && !sample.held[1]) return;
        ++held;
        if (sample.rise < .03f) return;
        const float gain = sample.flatError - sample.error;
        if (!contrasting || gain > improvement) {
            rise = sample.rise;
            error = sample.error;
            flatError = sample.flatError;
            improvement = gain;
        }
        ++contrasting;
    }

    Json metrics() const {
        return {{"quadros_apoio", held}, {"quadros_desnivel_3cm", contrasting}, {"desnivel_m", rise},
                {"erro_ik_m", error}, {"erro_plano_m", flatError}, {"ganho_m", improvement}, {"espelho_m", riser}};
    }
};

Json commonRoute(Room& room, const fs::path& noRoot, const fs::path& empty) {
    Session optedOut(room, noRoot), unbound(room, empty);
    optedOut.bind();
    unbound.bind();
    check(optedOut.player.controller(Walker) && !unbound.player.controller(Walker), "controles sem raiz não são distintos");
    optedOut.press("F2");
    optedOut.press("F3");
    unbound.press("F2");
    int useful = 0;
    float travel = 0.f, maxDifference = 0.f;
    for (int i = 0; i < 480; ++i) {
        const auto from = optedOut.npc(Walker).feet;
        optedOut.step();
        unbound.step();
        const auto& a = optedOut.npc(Walker);
        const auto& b = unbound.npc(Walker);
        const float difference = glm::distance(a.feet, b.feet);
        near(difference, 0.f, Mm, "rotas sem raiz divergiram", i + 1);
        maxDifference = std::max(maxDifference, difference);
        check(!a.root && !b.root, "a locomoção comum recebeu uma proposta de raiz");
        const float step = glm::distance(from, a.feet);
        if (from.z >= .25f && from.z < .65f) {
            travel += step;
            ++useful;
        }
        if (!a.walking && !b.walking) break;
    }
    check(useful >= 15, "locomoção comum sem trecho útil para medir velocidade");
    near(travel / (useful * Dt), WalkSpeed, .035f, "velocidade tradicional com a passada sem raiz");
    const auto& arrived = optedOut.npc(Walker);
    check(arrived.feet.z > 3.5f && !arrived.walking,
          "locomoção comum não concluiu a rota: pés=" + point(arrived.feet).dump() +
          ", quadros=" + std::to_string(optedOut.ticks));
    check(optedOut.source().clip == Clip, "locomoção comum não tocou o mesmo clipe com a raiz desligada");
    return {{"quadros_uteis", useful}, {"velocidade_m_s", travel / (useful * Dt)}, {"erro_max_m", maxDifference},
            {"quadros_ate_chegada", optedOut.ticks}};
}

Json routedRoot(Room& room, const fs::path& package, Poses& poses) {
    Session game(room, package);
    game.bind();
    game.press("F2");
    game.press("F3");
    SurfaceSamples slope, stairs;
    float slopeHeight = 0.f, stairHeight = 0.f, maxRate = 0.f;
    float minWrist = 100.f, maxWrist = -100.f;
    bool movingSeam = false;
    const auto ascend = [&] {
        const float before = game.source().seconds;
        const auto move = rootStep(game);
        check(move.root.routed, "raiz perdeu a rota durante a subida");
        if (game.source().seconds < before && !move.blocked()) movingSeam = true;
        check(move.to.z <= WallZ + Mm, "a subida passou do limite da janela de captura");
        if (move.to.z >= .20f) {
            const auto sample = poses.read(game);
            poses.wrist(sample, game.source());
            minWrist = std::min(minWrist, sample.wrist);
            maxWrist = std::max(maxWrist, sample.wrist);
            if (move.to.z <= .85f) {
                slope.add(sample);
                slopeHeight = std::max(slopeHeight, move.to.y);
                maxRate = std::max(maxRate, horizontal(move.root.realized) / Dt);
            } else if (move.to.z >= 1.f) {
                stairs.add(sample);
                stairHeight = std::max(stairHeight, move.to.y);
            }
        }
        return move;
    };
    for (int i = 0; i < 180; ++i) {
        const auto move = ascend();
        if (move.to.z >= 1.70f && stairs.held && stairs.riser >= .04f) break;
    }
    check(game.npc(Walker).feet.z >= 1.70f && slopeHeight > .12f && stairHeight > .36f && stairs.held && stairs.riser >= .04f,
          "a subida não mostrou encosta e espelho com apoio: " + point(game.npc(Walker).feet).dump() +
          ", encosta=" + std::to_string(slopeHeight) + ", escada=" + stairs.metrics().dump());
    near(maxRate, RootSpeed, .04f, "avanço horizontal da raiz roteada sem soma da marcha");
    check(movingSeam, "a subida não cruzou uma volta da passada em movimento");
    check(maxWrist - minWrist > .05f, "a articulação do punho não variou com a passada durante o avanço");

    wall(room, true);
    MotionStep stop{};
    Clock beforeStop{};
    for (int i = 0; i < 55; ++i) {
        beforeStop = clockOf(game);
        stop = ascend();
        near(stop.to.z, std::min(stop.to.z, LimitZ), Mm, "a rota avançou para dentro da parede", game.ticks);
        if (stop.blocked()) break;
    }
    rejected(stop, "a parede não bloqueou a rota");
    check(stop.to.z >= LimitZ - .08f, "a raiz foi rejeitada antes de alcançar a parede: " + point(stop.to).dump());
    check(slope.held && std::max(slope.improvement, stairs.improvement) >= .01f,
          "IK não reduziu o erro dos tornozelos em 1 cm com desnível de 3 cm: encosta=" + slope.metrics().dump() +
          ", escada=" + stairs.metrics().dump());

    const float phase = game.source().poseSeconds;
    check(phase >= 0.f, "não expôs fase visual realizada após a rejeição");
    near(phase, beforeStop.visual >= 0.f ? beforeStop.visual : beforeStop.logical, PhaseTolerance,
         "a primeira rejeição adiantou a fase realizada");
    PoseSample resting{}, observed{};
    Clock beforeUnseen{}, afterUnseen{};
    for (int i = 1; i < 60; ++i) {
        const auto move = rootStep(game);
        check(move.root.routed, "perdeu a rota no bloqueio");
        rejected(move, "houve deslocamento enquanto a parede bloqueava a rota");
        near(game.source().poseSeconds, phase, PhaseTolerance, "fase visual avançou com uso zero");
        // Oito quadros lógicos sem pedir desenho: o Playback deve voltar com os mesmos contatos.
        if (i >= 45 && i <= 52) continue;
        const auto sample = poses.read(game);
        poses.wrist(sample, game.source());
        if (i == 44) {
            beforeUnseen = clockOf(game);
            resting = sample;
        }
        if (i == 53) {
            afterUnseen = clockOf(game);
            observed = sample;
        }
    }
    logicalProgress(beforeUnseen, afterUnseen, 9);
    near(observed.contacts.weight, resting.contacts.weight, PhaseTolerance, "peso de raiz após quadros sem desenho");
    near(glm::distance(observed.contacts.contact, resting.contacts.contact), 0.f, PhaseTolerance,
         "contatos após quadros sem desenho");
    check(resting.held[0] && resting.held[1] && observed.held == resting.held, "os apoios não estabilizaram no bloqueio");
    near(observed.left, resting.left, .015f, "tornozelo esquerdo saiu do apoio durante a pausa física");
    near(observed.right, resting.right, .015f, "tornozelo direito saiu do apoio durante a pausa física");
    const Clock blocked = clockOf(game);
    logicalProgress(beforeStop, blocked, 60);
    check(blocked.cycle > beforeStop.cycle || blocked.markers > beforeStop.markers,
          "nem ciclo nem marcador avançaram com o corpo bloqueado");

    wall(room, false);
    MotionStep resumed{};
    int recovery = 0;
    for (; recovery < 60; ++recovery) {
        resumed = rootStep(game);
        check(resumed.root.routed, "a retirada da parede perdeu a rota em curso");
        if (!resumed.blocked()) break;
        rejected(resumed, "a retomada moveu o NPC sem usar a proposta");
    }
    check(!resumed.blocked() && horizontal(resumed.root.realized) > 0.f,
          "a rota não retomou sem repetir a tecla de andar");
    const float resumedPhase = game.source().poseSeconds;
    float phaseStep = resumedPhase - phase;
    if (phaseStep < 0.f) phaseStep += 1.f;
    near(phaseStep, Dt * std::min(1.f, resumed.root.used / resumed.proposal()), PhaseTolerance,
         "fase da retomada não equivale apenas ao avanço aceito no quadro");

    const auto execution = game.player.controller(Walker)->execution();
    ++room.revision;
    game.bind();
    near(game.npc(Walker).feet, resumed.to, Mm, "religar moveu os pés da máquina");
    check(game.player.controller(Walker)->execution() == execution, "religar perdeu a execução de animação");
    const auto rebound = rootStep(game);
    check(rebound.root.routed, "a partida não preservou a rota ao religar");

    game.press("F4");
    poses.withoutBody(game);
    const Clock beforeHidden = clockOf(game);
    for (int i = 0; i < 62; ++i) {
        rootStep(game);
        check(!game.visible(), "o NPC voltou a aparecer sem ação de mostrar");
    }
    const Clock hidden = clockOf(game);
    logicalProgress(beforeHidden, hidden, 62);
    check(hidden.markers > beforeHidden.markers && game.npc(Walker).feet.z > rebound.to.z + .50f,
          "o NPC oculto deixou de avançar fisicamente ou de entregar o marcador");
    return {{"velocidade_horizontal_m_s", maxRate}, {"cota_encosta_m", slopeHeight}, {"cota_escada_m", stairHeight},
            {"encosta", slope.metrics()}, {"escada", stairs.metrics()}, {"amplitude_punho_m", maxWrist - minWrist},
            {"rejeicao", {{"posicao_m", point(stop.to)}, {"proposta_m", stop.proposal()}, {"realizado_m", point(stop.root.realized)},
                          {"limite_z_m", LimitZ}, {"fase_antes_s", phase}, {"fase_depois_s", blocked.visual},
                          {"logico_antes_s", beforeStop.time()}, {"logico_depois_s", blocked.time()},
                          {"ciclos", blocked.cycle - beforeStop.cycle}, {"marcadores", blocked.markers - beforeStop.markers}}},
            {"retomada", {{"quadros", recovery + 1}, {"proposta_m", resumed.proposal()}, {"realizado_m", point(resumed.root.realized)},
                          {"fase_s", resumedPhase}, {"consumo_m", resumed.root.used}}},
            {"oculto", {{"avanco_z_m", game.npc(Walker).feet.z - rebound.to.z}, {"marcadores", hidden.markers - beforeHidden.markers}}}};
}

Json freeRoot(Room& room, const fs::path& package, const fs::path& empty, const fs::path& saved) {
    check(room.blueprints && room.blueprints->at("bindings").empty() && room.blueprints->at("graphs").empty() &&
          !room.blueprints->contains("rules"), "Studio publicou regras na cena livre");
    glm::vec3 stopped{};
    float flatRate = 0.f, stepHeight = 0.f, phase = 0.f, proposal = 0.f, logical = 0.f;
    {
        Session game(room, package);
        check(!game.player.blueprintMachine(), "cena livre criou máquina antes de ligar a raiz");
        game.bind();
        check(game.player.blueprintMachine() && game.player.controller(Walker) && !game.player.controller(Control),
              "raiz livre não criou uma máquina apenas para o controlador válido");
        for (int i = 0; i < 150; ++i) {
            const auto move = rootStep(game);
            check(!move.root.routed, "o NPC livre recebeu roteamento");
            check(move.to.z <= LimitZ + Mm, "o NPC livre atravessou a parede");
            if (i < 20) {
                near(move.to.y, 0.f, Mm, "trecho inicial do NPC livre não é plano");
                near(move.root.realized.z / Dt, RootSpeed, .02f, "velocidade da raiz livre em plano");
                flatRate += move.root.realized.z / (20.f * Dt);
            }
            if (move.to.z >= SlabStart + .05f) {
                near(move.to.y, SlabHeight, Mm, "altura realizada do NPC em cima da laje");
                stepHeight = move.to.y;
            }
            if (!move.blocked()) continue;
            rejected(move, "o NPC livre não parou na parede");
            stopped = move.to;
            proposal = move.proposal();
            break;
        }
        check(stopped.z >= LimitZ - .04f && stepHeight >= SlabHeight - Mm,
              "NPC livre não subiu a laje e chegou até a parede: " + point(stopped).dump());
        phase = game.source().poseSeconds;
        logical = game.source().seconds;
        const auto saving = saveSession(saved, {game.player, game.view, nullptr});
        check(saving.empty(), saving);
        rejected(rootStep(game), "o NPC livre andou na parede depois do save");
        check(game.source().seconds != logical, "o quadro após o save não alterou o relógio em memória");
    }
    Session reopened(room, package);
    reopened.bind();
    near(reopened.npc(Walker).feet, {0.f, 0.f, 0.f}, Mm, "sessão reaberta não começou na posição autorada");
    const auto loading = loadSession(saved, {reopened.player, reopened.view, nullptr});
    check(loading.empty(), loading);
    reopened.player.returned(reopened.view);
    near(reopened.npc(Walker).feet, stopped, Mm, "posição do NPC não voltou do arquivo de save");
    near(reopened.source().seconds, logical, PhaseTolerance, "tempo lógico não voltou do arquivo de save");
    near(reopened.source().poseSeconds, phase, PhaseTolerance, "fase realizada não voltou do arquivo de save");
    const auto restored = rootStep(reopened);
    rejected(restored, "houve avanço fantasma no primeiro quadro carregado");
    near(reopened.source().poseSeconds, phase, PhaseTolerance, "fase fantasma no primeiro quadro carregado");

    Session noController(room, empty);
    noController.bind();
    for (int i = 0; i < 3; ++i) noController.step();
    check(!noController.player.blueprintMachine(), "sessão livre sem controlador reteve máquina de NPCs");
    const auto visible = noController.player.npcs();
    for (const auto& npc : room.npcs) {
        const auto found = std::ranges::find(visible, npc.id, &PlacedActor::id);
        check(found != visible.end() && !found->controller.poses, "cena livre sem controlador perdeu o NPC autorado");
        near(found->feet, npc.feet, Mm, "NPC livre sem controlador se deslocou");
    }
    wall(room, false);
    const auto resumed = rootStep(reopened);
    check(!resumed.root.routed && resumed.to.z > resumed.from.z, "o NPC livre não retomou do ponto recuperado");
    return {{"velocidade_plano_m_s", flatRate}, {"cota_laje_m", stepHeight}, {"posicao_salva_m", point(stopped)},
            {"proposta_rejeitada_m", proposal}, {"realizado_apos_carga_m", point(restored.root.realized)},
            {"realizado_apos_retirar_parede_m", point(resumed.root.realized)}, {"fase_salva_s", phase}};
}
} // namespace

int main(int argc, char** argv) try {
    check(argc == 3 || (argc == 4 && (std::string_view(argv[3]) == "marcha" ||
                                      std::string_view(argv[3]) == "pacote")),
          "uso: test_animation_root_probe elenco.vig pasta-temporaria [marcha|pacote]");
    const fs::path temp = argv[2];
    if (argc == 4 && std::string_view(argv[3]) == "pacote") {
        packageProbe(temp);
        return 0;
    }
    const auto scene = Json::parse(std::cin);
    if (argc == 4) {
        Actors actors(argv[1]);
        const auto body = castBody(actors);
        const auto package = temp / "marcha", empty = temp / "sem-pacote";
        writeMarchPackage(package, body);
        fs::create_directory(empty);
        Room room;
        makeRoom(room, scene, body.model, true, false);
        std::cout << march(room, package, empty, temp / "marcha-save.json", argv[1], body) << '\n';
        return 0;
    }
    const auto routed = temp / "rota", free = temp / "livre", noRoot = temp / "sem-raiz", empty = temp / "sem-controlador";
    rootIntervals();
    Actors grounded(argv[1]), flat(argv[1]);
    const auto body = castBody(grounded);
    writePackage(routed, body, true, false);
    writePackage(noRoot, body, false, false);
    writePackage(free, body, true, true);
    fs::create_directory(empty);
    Room routeRoom, freeRoom;
    makeRoom(routeRoom, scene, body.model, true);
    makeRoom(freeRoom, scene, body.model, false);
    Poses poses(grounded, flat, body);
    const auto common = commonRoute(routeRoom, noRoot, empty);
    const auto route = routedRoot(routeRoom, routed, poses);
    const auto loose = freeRoot(freeRoom, free, empty, temp / "partida.json");
    std::cout << Json{{"modelo", body.model}, {"rota", route}, {"livre", loose}, {"locomocao_comum", common},
                      {"limites", {{"delta_m", Mm}, {"orcamento_m", BudgetTolerance}, {"fase_s", PhaseTolerance},
                                   {"ganho_ik_m", .01f}, {"desnivel_ik_m", .03f}}}} << '\n';
} catch (const std::exception& error) {
    std::cerr << "Raiz/IK: " << error.what() << '\n';
    return 1;
}
