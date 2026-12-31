#include "../../src/blueprint/blueprint.hpp"
#include "../../src/intelligence/intelligence.hpp"
#include "../../src/world/navigation.hpp"
#include "../../src/world/room_geometry.hpp"

#include <array>
#include <cmath>
#include <glm/geometric.hpp>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(std::size_t size);
extern "C" void* __wrap__Znwm(std::size_t size) { return __real__Znwm(size); }

namespace {
using namespace venn;
namespace mind = venn::intelligence;
using mind::Phase;
using mind::Reason;
using Json = nlohmann::json;

constexpr char walkNpc[] = "prova/npc/trajeto";
constexpr char speechNpc[] = "prova/npc/fala";
constexpr char shiftNpc[] = "prova/npc/turno"; // Também é o ID do lugar da casa dele.
constexpr char bed[] = "prova/alvo/cama";
constexpr char shelter[] = "prova/alvo/abrigo";
constexpr char line[] = "Aviso autoral.";
constexpr double frame = 1. / 60;
constexpr float duration = .35f;

void check(bool condition, const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

void decision(const mind::Package& package) {
    const auto* profile = package.profile("prova/npc/calculo");
    check(profile && profile->id == "calculo", "decisão: perfil calculo não vinculado ao indivíduo");
    std::array traits{0.};
    mind::Input input;
    input.traits = traits;
    input.available = [](const void*, const mind::Rule&) { return Reason::Eligible; };
    auto& ownState = input.conditions[std::size_t(mind::Condition::OwnState)];
    ownState = mind::Truth::Unknown;
    const auto selects = [&](const mind::Decision& picked, std::string_view id) {
        return picked.rule && profile->rules.at(*picked.rule).id == id;
    };
    const auto tied = mind::decide(*profile, input);
    check(selects(tied, "a") && !tied.held, "decisão: empate em pulso zero deve escolher a pelo ID");
    for (int i = 1; i < 32; ++i) {
        const auto picked = mind::decide(*profile, input);
        check(picked.rule == tied.rule && !picked.held, "decisão: repetição do empate deve manter a pelo ID");
    }

    struct Observations {
        const mind::Profile& profile;
        std::optional<double> bContribution;
        bool urgentUnknown{};
        int reserved{};
    } observed{*profile, {}};
    const mind::Trace trace{
        &observed,
        [](void* raw, const mind::RuleTrace& detail) {
            auto& out = *static_cast<Observations*>(raw);
            if (detail.reason == Reason::Reserved) ++out.reserved;
            if (out.profile.rules.at(detail.rule).id == "urgente" && detail.reason == Reason::ConditionUnknown &&
                detail.condition == mind::Condition::OwnState) out.urgentUnknown = true;
        },
        [](void* raw, std::size_t index, std::size_t, double contribution) {
            auto& out = *static_cast<Observations*>(raw);
            if (out.profile.rules.at(index).id == "b") out.bContribution = contribution;
        },
    };
    input.current = tied.rule;
    traits[0] = .05;
    const auto kept = mind::decide(*profile, input, trace);
    check(selects(kept, "a") && kept.held, "decisão: vantagem de 0,05 deve manter a por histerese");
    check(observed.bContribution && std::abs(*observed.bContribution - .05) < 1e-9 && observed.urgentUnknown,
          "decisão: rastro deve registrar +0,05 para b e estado próprio desconhecido para urgente");
    traits[0] = .20;
    const auto changed = mind::decide(*profile, input);
    check(selects(changed, "b") && !changed.held, "decisão: vantagem de 0,20 deve trocar a por b");
    traits[0] = 0.;
    ownState = mind::Truth::Yes;
    const auto urgent = mind::decide(*profile, input);
    check(selects(urgent, "urgente") && !urgent.held, "decisão: socorro elegível deve furar a histerese");
    input.takeover = Reason::Reserved;
    check(!mind::decide(*profile, input, trace).rule && observed.reserved == 3,
          "decisão: reserva deve recusar as três regras e deixar nenhuma opção");

    mind::Execution execution;
    const auto first = execution.begin(*tied.rule);
    check(first != 0 && execution.finish(first, Phase::Interrupted), "serial: primeira execução não interrompida");
    const auto second = execution.begin(*tied.rule);
    check(second > first && !execution.finish(first, Phase::Completed) && execution.phase == Phase::Running,
          "serial: resultado atrasado da execução interrompida não pode concluir a seguinte");
    check(execution.finish(second, Phase::Completed) && execution.phase == Phase::Completed &&
          !execution.finish(second, Phase::Completed), "serial: execução nova só pode concluir uma vez");
}

struct ProofClock final : Clock {
    double now() const override { return elapsed; }
    double start() const override { return first; }
    double step() const override { return perFrame; }
    void set(int hour, int minute) { first = hour * 3600. + minute * 60. - elapsed; }
    double first{}, elapsed{}, perFrame{}; // Segundos.
};

struct Quiet final : Host {
    void light(std::uint32_t, LightAction) override {}
    void connect(std::uint32_t) override {}
    Navigator* navigator() override { return nav; }
    Systems* systems() override { return scene ? &*scene : nullptr; }
    std::optional<NpcPuppet> npcPuppet(std::string_view) override { return puppet; }
    void keepTime(int hour, int minute) {
        if (!scene) scene.emplace();
        scene->clock = &time;
        time.set(hour, minute);
    }
    bool npcCognitionReady(glm::vec3) override { return ready; }
    bool npcBusy(std::string_view) override { return reserved; }
    void cutNpcSpeech(std::string_view npc) override {
        check(npc == speechNpc, "fala: corte solicitado para o NPC errado");
        ++cuts;
    }
    float speechSeconds(int voice, std::string_view text, float) override {
        check(voice == 1 && text == line, "fala: duração consultada para voz ou texto errado");
        ++starts;
        return duration;
    }
    Navigator* nav{};
    ProofClock time;
    std::optional<Systems> scene;
    std::optional<NpcPuppet> puppet;
    bool ready{}, reserved{};
    int cuts{}, starts{};
};

Json world(const char* id) {
    return {{"graphs", Json::object()}, {"bindings", Json::object()},
            {"npcs", {{id, {{"position", {0, 0, 0}}, {"speed", 1.45}}}}}};
}

Machine::IntelligenceStatus status(const Machine& machine, std::string_view id) {
    const auto value = machine.intelligenceStatus(id);
    check(value.has_value(), "máquina: NPC da sonda sem estado cognitivo");
    return *value;
}

const NpcState& npc(const Machine& machine, std::string_view id) {
    const auto people = machine.npcs();
    check(people.size() == 1 && people.front().id == id, "máquina: NPC da sonda ausente");
    return people.front();
}

bool state(const Machine& machine, std::string_view id, std::string_view rule, Phase phase, std::uint64_t serial) {
    const auto got = status(machine, id);
    return got.rule == rule && got.phase == phase && got.serial == serial;
}

void advance(Machine& machine, Quiet& host, double seconds, const char* step) {
    if (seconds > 0) host.time.elapsed += host.time.perFrame;
    if (const auto error = machine.advance(seconds, host)) throw std::runtime_error(std::string(step) + ": " + *error);
}

void frames(Machine& machine, Quiet& host, int count, const char* step) {
    for (int i = 0; i < count; ++i) advance(machine, host, frame, step);
}

void finishWithin(Machine& machine, Quiet& host, std::string_view id, int limit, const char* step) {
    for (int i = 0; i < limit && status(machine, id).phase == Phase::Running; ++i)
        advance(machine, host, frame, step);
}

Json save(const Machine& machine) {
    Json out = Json::object();
    machine.save(out, nullptr, OriginFrame{});
    // Passa pelo texto do save antes de abrir outra máquina.
    return Json::parse(out.dump());
}

void walk(const std::shared_ptr<const mind::Package>& package) {
    RoomGeometry room;
    room.zones.push_back({{-4.f, -4.f}, {4.f, 4.f}, 0.f, "Sonda"});
    room.reindex();
    const Terrain terrain = surroundings(room, {});
    Navigator navigation(terrain, terrain.low, terrain.high);
    navigation.rebuild(room);
    Quiet host;
    host.nav = &navigation;
    host.ready = true;

    Json data = world(walkNpc);
    data["npcs"][walkNpc]["yaw"] = 90.; // Começa voltado para o abrigo em +X.
    data["lugares"][shelter] = {2, 0, 0};
    const glm::vec3 destination{2, 0, 0};
    Machine machine(data, {});
    machine.bindIntelligence(package);
    const auto start = npc(machine, walkNpc).feet;
    advance(machine, host, 0, "marcha sem tempo");
    check(state(machine, walkNpc, "", Phase::Idle, 0), "marcha: quadro sem tempo iniciou execução");
    host.ready = false;
    frames(machine, host, 1, "marcha sem navegação pronta");
    check(state(machine, walkNpc, "", Phase::Idle, 0) &&
          status(machine, walkNpc).reason == Reason::NavigationUnavailable &&
          !npc(machine, walkNpc).walking && npc(machine, walkNpc).feet == start && npc(machine, walkNpc).mood.empty(),
          "marcha: navegação indisponível não deve escolher regra, mover pés ou aplicar expressão");

    host.ready = true;
    frames(machine, host, 15, "marcha com navegação pronta");
    const auto first = status(machine, walkNpc).serial;
    const auto beforeReserve = npc(machine, walkNpc).feet;
    check(first != 0 && state(machine, walkNpc, "ir", Phase::Running, first) && npc(machine, walkNpc).walking &&
          beforeReserve.x > start.x && beforeReserve.x < destination.x && npc(machine, walkNpc).mood.empty(),
          "marcha: após 15 quadros, deve estar entre origem e abrigo sem expressão");
    host.reserved = true;
    frames(machine, host, 1, "reserva durante a marcha");
    check(state(machine, walkNpc, "ir", Phase::Interrupted, first) &&
          status(machine, walkNpc).reason == Reason::Reserved && !npc(machine, walkNpc).walking &&
          npc(machine, walkNpc).feet == beforeReserve && npc(machine, walkNpc).mood.empty(),
          "marcha: reserva deve parar imediatamente sem mover os pés ou aplicar expressão");

    host.reserved = false;
    frames(machine, host, 1, "marcha após soltar a reserva");
    const auto second = status(machine, walkNpc).serial;
    const auto savedFeet = npc(machine, walkNpc).feet;
    check(second > first && state(machine, walkNpc, "ir", Phase::Running, second) && npc(machine, walkNpc).walking &&
          npc(machine, walkNpc).mood.empty(), "marcha: soltar a reserva deve retomar com serial novo sem efeito");
    Json walking = save(machine);
    Machine resumed(data, {});
    resumed.bindIntelligence(package);
    resumed.restore(walking, OriginFrame{});
    advance(resumed, host, 0, "reabertura da marcha sem tempo");
    check(state(resumed, walkNpc, "ir", Phase::Running, second) && npc(resumed, walkNpc).walking &&
          npc(resumed, walkNpc).feet == savedFeet && npc(resumed, walkNpc).mood.empty(),
          "marcha: reabertura sem tempo deve preservar serial, pés e expressão pendente");
    finishWithin(resumed, host, walkNpc, 220, "marcha restaurada até o abrigo");
    const auto arrived = npc(resumed, walkNpc).feet;
    check(state(resumed, walkNpc, "ir", Phase::Completed, second) && !npc(resumed, walkNpc).walking &&
          glm::length(arrived - destination) <= .08f && npc(resumed, walkNpc).mood == "Alegria",
          "marcha: em até 220 quadros deve chegar a 8 cm do abrigo e só então concluir com Alegria");

    Machine completed(data, {});
    completed.bindIntelligence(package);
    completed.restore(save(resumed), OriginFrame{});
    frames(completed, host, 120, "reabertura da marcha concluída");
    const auto remainsCompleted = [&] {
        return state(completed, walkNpc, "ir", Phase::Completed, second) && !npc(completed, walkNpc).walking &&
               npc(completed, walkNpc).feet == arrived && npc(completed, walkNpc).mood == "Alegria";
    };
    check(remainsCompleted(), "marcha: reabrir após a chegada não deve reiniciar marcha ou mudar expressão");
    // O save inválido traz pés e fase diferentes para detectar uma restauração parcial.
    walking.at("npcs").at(walkNpc).at("cognicao").at("formato") = 2;
    bool rejected = false;
    try {
        completed.restore(walking, OriginFrame{});
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    check(rejected && remainsCompleted(), "marcha: versão de cognição inválida deve preservar a chegada carregada");
}

void speech(const std::shared_ptr<const mind::Package>& package) {
    Json data = world(speechNpc);
    data["npcs"][speechNpc]["voice_actor"] = 1;
    data["npcs"][speechNpc]["falas"] = Json::array({{{"id", "aviso"}, {"text", line}}});
    Quiet host;
    Machine machine(data, {});
    machine.bindIntelligence(package);
    const auto speaking = [](const Machine& machine) {
        const auto& view = npc(machine, speechNpc);
        return view.speech == line && view.voice == 1 && view.speechRemaining > 0.f && view.mood.empty();
    };
    const auto silent = [](const Machine& machine) {
        const auto& view = npc(machine, speechNpc);
        return !view.speech && view.speechRemaining == 0.f;
    };
    frames(machine, host, 1, "início da fala");
    const auto first = status(machine, speechNpc).serial;
    check(first != 0 && state(machine, speechNpc, "avisar", Phase::Running, first) && speaking(machine) &&
          host.starts == 1 && host.cuts == 0, "fala: primeiro quadro deve iniciar o aviso autoral sem expressão");
    host.reserved = true;
    frames(machine, host, 1, "reserva durante a fala");
    check(state(machine, speechNpc, "avisar", Phase::Interrupted, first) &&
          status(machine, speechNpc).reason == Reason::Reserved && host.cuts == 1 &&
          silent(machine) && npc(machine, speechNpc).mood.empty(),
          "fala: reserva deve remover texto e tempo, cortar uma vez e não aplicar expressão");
    frames(machine, host, 30, "reserva mantida durante a fala");
    check(state(machine, speechNpc, "avisar", Phase::Interrupted, first) && host.starts == 1 && host.cuts == 1 &&
          silent(machine) && npc(machine, speechNpc).mood.empty(),
          "fala: manter a reserva além da duração não pode duplicar corte, reiniciar ou aplicar efeito");

    host.reserved = false;
    frames(machine, host, 7, "fala após soltar a reserva");
    const auto second = status(machine, speechNpc).serial;
    const auto remaining = npc(machine, speechNpc).speechRemaining;
    check(second > first && state(machine, speechNpc, "avisar", Phase::Running, second) && speaking(machine) &&
          std::abs(remaining - (duration - 7 * frame)) < 1e-5 && host.starts == 2 && host.cuts == 1,
          "fala: ao soltar a reserva, o mesmo aviso deve consumir sete quadros com serial novo");
    Machine resumed(data, {});
    resumed.bindIntelligence(package);
    resumed.restore(save(machine), OriginFrame{});
    advance(resumed, host, 0, "reabertura da fala sem tempo");
    check(state(resumed, speechNpc, "avisar", Phase::Running, second) && speaking(resumed) &&
          npc(resumed, speechNpc).speechRemaining == remaining && host.starts == 2 && host.cuts == 1,
          "fala: reabertura sem tempo deve preservar texto e tempo restante sem reinício nem corte");
    frames(resumed, host, int(remaining / frame) - 1, "fala restaurada antes do fim");
    check(state(resumed, speechNpc, "avisar", Phase::Running, second) && speaking(resumed),
          "fala: expressão ainda não deve aparecer antes do fim do tempo restaurado");
    finishWithin(resumed, host, speechNpc, 3, "fim da fala restaurada");
    const auto remainsCompleted = [&] {
        return state(resumed, speechNpc, "avisar", Phase::Completed, second) && silent(resumed) &&
               npc(resumed, speechNpc).mood == "Medo" && host.starts == 2 && host.cuts == 1;
    };
    check(remainsCompleted(), "fala: fim deve aplicar Medo com o mesmo serial, sem corte nem reinício");
    frames(resumed, host, 120, "fala depois de concluir");
    check(remainsCompleted(), "fala: conclusão não deve ser repetida em quadros posteriores");
}

// O destino de uma regra pode ser o centro de um móvel: a marcha do perfil para no lado livre dele.
void stops(const std::shared_ptr<const mind::Package>& package) {
    struct Case { const char* name; glm::vec3 target; std::vector<Body> bodies; };
    const auto box = [](glm::vec2 center, glm::vec2 half, float top) { return Body{center, half, {1, 0}, 0.f, top}; };
    constexpr float reach = Navigator::besideReach;
    const auto run = [&](const Case& one, auto&& visit) {
        RoomGeometry room;
        room.zones.push_back({{-4.f, -4.f}, {4.f, 4.f}, 0.f, "Sonda"});
        room.bodies = one.bodies;
        room.removed.assign(room.bodies.size(), 0);
        room.reindex();
        const Terrain terrain = surroundings(room, {});
        Navigator navigation(terrain, terrain.low, terrain.high);
        navigation.rebuild(room);
        Quiet host;
        host.nav = &navigation;
        host.ready = true;
        Json data = world(walkNpc);
        data["lugares"][shelter] = {one.target.x, one.target.y, one.target.z};
        const auto open = [&] {
            Machine machine(data, {});
            machine.bindIntelligence(package);
            return machine;
        };
        auto machine = open();
        std::optional<Reason> failure;
        mind::Monitor monitor{};
        monitor.context = &failure;
        monitor.result = [](void* out, std::string_view, const mind::ControlTrace& result) {
            if (result.phase == Phase::Failed) *static_cast<std::optional<Reason>*>(out) = result.reason;
        };
        machine.monitorIntelligence(monitor);
        frames(machine, host, 20, one.name);
        machine.monitorIntelligence({});
        visit(machine, host, open, failure);
    };
    const auto aim = [](const Machine& machine) {
        const Json saved = save(machine);
        const Json& at = saved.at("npcs").at(walkNpc).at("destino");
        return glm::vec3{at[0].get<float>(), at[1].get<float>(), at[2].get<float>()};
    };
    const auto stopsAt = [&](const Case& one, auto&& fits) {
        run(one, [&](Machine& machine, Quiet& host, const auto& open, std::optional<Reason>) {
            const auto order = status(machine, walkNpc).serial;
            check(state(machine, walkNpc, "ir", Phase::Running, order), one.name);
            const glm::vec3 destination = aim(machine);
            check(fits(destination), one.name);
            auto resumed = open();
            resumed.restore(save(machine), OriginFrame{});
            for (Machine* walker : {&machine, &resumed}) {
                frames(*walker, host, 1, one.name);
                check(aim(*walker) == destination, "parada: a marcha, também reaberta, deve manter o ponto escolhido");
                finishWithin(*walker, host, walkNpc, 600, one.name);
                check(state(*walker, walkNpc, "ir", Phase::Completed, order) &&
                      glm::length(npc(*walker, walkNpc).feet - destination) <= .08f, one.name);
            }
        });
    };
    const auto near = [&](glm::vec3 at, glm::vec3 target) {
        return at.y == 0.f && glm::length(glm::vec2{at.x - target.x, at.z - target.z}) <= reach;
    };
    const glm::vec3 stove{2, 1.04f, 1}, bench{2, 0, 0}, bed{2.1f, 0, 0}, rug{2, .002f, 0};
    stopsAt({"parada: peça sobre a bancada deve levar ao piso ao lado", stove, {box({2, 1}, {.4f, 1}, 1)}},
            [&](glm::vec3 at) { return near(at, stove) && std::abs(at.x - stove.x) > .4f; });
    stopsAt({"parada: peça com o centro ocupado deve levar ao lado dela", bench, {box({2, 0}, {.5f, .5f}, .9f)}},
            [&](glm::vec3 at) { return near(at, bench) && glm::length(at - bench) > .5f; });
    // O vão fechado do lado direito fica mais perto do centro que o lado aberto.
    stopsAt({"parada: o vão sem saída não serve, ainda que mais perto", bed,
             {box({2, 0}, {.6f, 1}, .6f), box({3.35f, 0}, {.05f, 1.6f}, 2), box({2.9f, 1.2f}, {.5f, .05f}, 2),
              box({2.9f, -1.2f}, {.5f, .05f}, 2)}},
            [&](glm::vec3 at) { return near(at, bed) && at.x < 1.4f; });
    stopsAt({"parada: o tapete livre deve continuar no próprio centro", rug, {}}, [&](glm::vec3 at) { return at == rug; });
    run({"parada: peça sem lado livre", {2.3f, 0, 0}, {box({2.3f, 0}, {1.6f, 2}, .9f)}},
        [&](Machine& machine, Quiet&, const auto&, std::optional<Reason> failure) {
            const auto got = status(machine, walkNpc);
            check(got.rule == "ir" && got.phase == Phase::Failed && failure == Reason::DestinationUnreachable && !npc(machine, walkNpc).walking &&
                  npc(machine, walkNpc).feet == glm::vec3{0} && npc(machine, walkNpc).mood.empty(),
                  "parada: peça sem lado livre deve falhar com o motivo, sem andar");
        });
}

void clock(const std::shared_ptr<const mind::Package>& package) {
    RoomGeometry room;
    room.zones.push_back({{-4.f, -4.f}, {4.f, 4.f}, 0.f, "Sonda"});
    room.reindex();
    const Terrain terrain = surroundings(room, {});
    Navigator navigation(terrain, terrain.low, terrain.high);
    navigation.rebuild(room);
    Json data = world(shiftNpc);
    data["lugares"] = {{shiftNpc, {-2, 0, 0}}, {shelter, {2, 0, 0}}, {bed, {0, 0, 2}}};
    const auto open = [&](Quiet& host) {
        host.nav = &navigation;
        host.ready = true;
        Machine machine(data, {});
        machine.bindIntelligence(package);
        return machine;
    };
    const auto reopen = [&](const Json& saved) {
        Machine machine(data, {});
        machine.bindIntelligence(package);
        machine.restore(saved, OriginFrame{});
        return machine;
    };
    const auto rule = [](const Machine& machine) { return std::string(status(machine, shiftNpc).rule); };
    const auto serial = [](const Machine& machine) { return status(machine, shiftNpc).serial; };
    constexpr int review = 6; // Quadros entre duas decisões perto do jogador.
    constexpr int trip = 400; // Quadros que bastam para cruzar a sala.

    { // Horário, com o relógio parado entre os acertos.
        Quiet host;
        auto machine = open(host);
        host.keepTime(21, 59);
        frames(machine, host, 2 * review, "turno às 21:59");
        check(serial(machine) != 0 && !rule(machine).empty() && rule(machine) != "dormir",
              "horário: às 21:59 deve haver uma regra em curso, e não dormir");
        host.keepTime(22, 0);
        frames(machine, host, review, "turno às 22:00");
        const auto night = serial(machine);
        check(state(machine, shiftNpc, "dormir", Phase::Running, night), "horário: às 22:00 deve começar dormir");
        finishWithin(machine, host, shiftNpc, trip, "marcha até a cama");
        const auto asleep = [&] { return state(machine, shiftNpc, "dormir", Phase::Completed, night); };
        check(asleep() && glm::length(npc(machine, shiftNpc).feet - glm::vec3{0, 0, 2}) <= .08f,
              "horário: dormir deve concluir na cama");
        host.keepTime(23, 59);
        host.time.perFrame = 1;
        for (int i = 0; i < 120; ++i) {
            frames(machine, host, 1, "virada do dia");
            check(asleep(), "horário: de 23:59 a 00:01 deve continuar na mesma execução de dormir");
        }
        host.time.perFrame = 0;
        host.keepTime(5, 59);
        frames(machine, host, 2 * review, "turno às 05:59");
        check(asleep(), "horário: às 05:59 deve manter dormir");
        host.keepTime(6, 0);
        frames(machine, host, review, "turno às 06:00");
        check(serial(machine) > night && rule(machine) != "dormir" && status(machine, shiftNpc).phase == Phase::Running,
              "horário: às 06:00 deve largar dormir por outra regra");
    }

    { // Sem relógio o horário é desconhecido; a permanência conta os segundos do quadro.
        struct Seen { int unknown{}, other{}, chosen{}; } seen;
        Quiet host;
        auto machine = open(host);
        mind::Monitor monitor;
        monitor.context = &seen;
        monitor.rule = [](void* raw, std::string_view, const mind::Profile& profile, bool, const mind::RuleTrace& detail) {
            if (profile.rules.at(detail.rule).id != "dormir") return;
            auto& out = *static_cast<Seen*>(raw);
            ++(detail.reason == Reason::ConditionUnknown && detail.condition == mind::Condition::ClockBetween
               ? out.unknown : out.other);
        };
        monitor.decision = [](void* raw, std::string_view, const mind::Profile& profile, const mind::Decision& picked,
                              std::optional<double>) {
            if (picked.rule && profile.rules.at(*picked.rule).id == "dormir") ++static_cast<Seen*>(raw)->chosen;
        };
        machine.monitorIntelligence(monitor);
        frames(machine, host, 60 * 60 + trip, "turno sem relógio");
        check(seen.unknown > 0 && seen.other == 0 && seen.chosen == 0 && serial(machine) == 2,
              "horário: sem relógio dormir deve ficar com condição desconhecida e nunca ser escolhida");
    }

    { // Permanência de um minuto do relógio, a um segundo por quadro.
        Quiet host;
        auto machine = open(host);
        host.keepTime(12, 0);
        frames(machine, host, 1, "turno ao meio-dia");
        const auto first = rule(machine);
        check(first == "oficio" || first == "casa", "permanência: de dia deve escolher oficio ou casa");
        const std::string second = first == "casa" ? "oficio" : "casa";
        finishWithin(machine, host, shiftNpc, trip, "marcha até o primeiro lugar");
        const auto arrived = serial(machine);
        frames(machine, host, 120, "primeiro lugar com o relógio parado");
        check(state(machine, shiftNpc, first, Phase::Completed, arrived),
              "permanência: com o relógio parado não deve ceder a vez");
        host.time.perFrame = 1;
        frames(machine, host, 59, "primeira permanência");
        check(state(machine, shiftNpc, first, Phase::Completed, arrived), "permanência: não deve ceder antes de 1 minuto");
        frames(machine, host, 1, "fim da primeira permanência");
        host.time.perFrame = 0;
        const auto next = serial(machine);
        check(next > arrived && state(machine, shiftNpc, second, Phase::Running, next),
              "permanência: depois de 1 minuto deve passar para a outra regra");

        frames(machine, host, 30, "marcha até o segundo lugar");
        const auto feet = npc(machine, shiftNpc).feet;
        auto marching = reopen(save(machine));
        advance(marching, host, 0, "reabertura da marcha do turno sem tempo");
        check(state(marching, shiftNpc, second, Phase::Running, next) && npc(marching, shiftNpc).feet == feet,
              "permanência: reabrir no meio da marcha deve preservar regra, serial e pés");
        finishWithin(marching, host, shiftNpc, trip, "marcha restaurada até o segundo lugar");
        check(state(marching, shiftNpc, second, Phase::Completed, next),
              "permanência: a marcha restaurada deve concluir com o mesmo serial");

        host.time.perFrame = 1;
        frames(marching, host, 30, "metade da segunda permanência");
        auto staying = reopen(save(marching));
        advance(staying, host, 0, "reabertura da permanência sem tempo");
        frames(staying, host, 29, "permanência restaurada");
        check(state(staying, shiftNpc, second, Phase::Completed, next),
              "permanência: reabrir no meio dela deve preservar regra, serial e quem já cedeu a vez");
        frames(staying, host, 1, "fim da permanência restaurada");
        check(serial(staying) > next && rule(staying) == first && status(staying, shiftNpc).phase == Phase::Running,
              "permanência: o tempo salvo deve contar, e a vez volta à primeira regra");
    }

    { // Corpo movido por outro sistema.
        Quiet host;
        auto machine = open(host);
        host.keepTime(12, 0);
        host.reserved = true;
        auto& body = host.puppet.emplace();
        body.feet = {1, 0, 1};
        body.free = true;
        const auto follows = [&](const Machine& who) {
            return npc(who, shiftNpc).feet == body.feet && npc(who, shiftNpc).yaw == body.yaw;
        };
        frames(machine, host, review, "corpo emprestado ainda sem quadro");
        check(state(machine, shiftNpc, "", Phase::Idle, 0) && follows(machine) && !machine.npcDirective(shiftNpc),
              "corpo: antes de assentar deve seguir os pés sem decidir");
        body.settled = true;
        frames(machine, host, 1, "corpo emprestado livre");
        const auto first = serial(machine);
        const auto chosen = rule(machine);
        check(first != 0 && (chosen == "oficio" || chosen == "casa") &&
              state(machine, shiftNpc, chosen, Phase::Running, first), "corpo: livre e assentado deve iniciar uma marcha");
        const std::string_view target = chosen == "casa" ? shiftNpc : shelter;
        const glm::vec3 point{chosen == "casa" ? -2 : 2, 0, 0};
        const auto directs = [&](const Machine& who, std::uint64_t order) {
            const auto got = who.npcDirective(shiftNpc);
            return got && got->target == target && got->point == point && got->pace == 1.f && got->serial == order;
        };
        check(directs(machine, first), "corpo: a ordem deve trazer destino, ritmo e serial da regra");
        body.walking = true;
        for (int i = 0; i < 20; ++i) {
            body.feet.x += .01f;
            body.yaw += .02f;
            frames(machine, host, 1, "corpo emprestado em marcha");
            check(follows(machine) && npc(machine, shiftNpc).walking && directs(machine, first),
                  "corpo: a máquina deve seguir o corpo sem movê-lo nem trocar a ordem");
        }

        body.free = false;
        frames(machine, host, 1, "corpo emprestado ocupado");
        check(state(machine, shiftNpc, chosen, Phase::Interrupted, first) &&
              status(machine, shiftNpc).reason == Reason::Reserved && !machine.npcDirective(shiftNpc),
              "corpo: ocupado deve interromper por reserva e retirar a ordem");
        body.free = true;
        frames(machine, host, 1, "corpo emprestado livre de novo");
        const auto second = serial(machine);
        check(second > first && state(machine, shiftNpc, chosen, Phase::Running, second) && directs(machine, second),
              "corpo: livre de novo deve retomar a regra com serial novo");
        body.arrived = first;
        frames(machine, host, review, "chegada atrasada do corpo emprestado");
        check(state(machine, shiftNpc, chosen, Phase::Running, second),
              "corpo: a chegada da ordem anterior não deve concluir a atual");

        const auto borrowed = save(machine);
        body.arrived = 0; // O serial recomeça na máquina que descarta a decisão, e quem encena também.
        const auto attempt = [&](const Json& saved, bool profiled) { // Sem valor: a máquina recusou o save.
            std::optional<Machine> opened(std::in_place, data, std::span<const std::string>{});
            if (profiled) opened->bindIntelligence(package);
            try {
                opened->restore(saved, OriginFrame{});
            } catch (const std::invalid_argument&) {
                opened.reset();
            }
            return opened;
        };
        const auto edited = [&](Json saved, const char* part, const char* key, const Json& value) {
            saved.at("npcs").at(shiftNpc)[part][key] = value;
            return saved;
        };
        check(borrowed.at("npcs").at(shiftNpc).at("cognicao").at("emprestado") == true, "save: o corpo emprestado deve ir marcado");
        check(attempt(borrowed, false).has_value(), "save: corpo emprestado sem perfil deve abrir");
        const auto unknownVoice = [&](Json saved) {
            saved.at("npcs").at(shiftNpc)["percepcao_ajuda"] = {{"formato", 1}, {"instante", 0.}, {"idade", 30.}, {"confianca", 1.},
                {"ponto", {0., 0., 0.}}, {"fonte", "prova/npc/estranho"}, {"cumprido", false}};
            return saved;
        };
        for (const auto& stale : {edited(borrowed, "cognicao", "revisao", "outra"), edited(borrowed, "cognicao", "perfil", "outro"),
                                  unknownVoice(borrowed)}) {
            auto opened = attempt(stale, true);
            check(opened && state(*opened, shiftNpc, "", Phase::Idle, 0), "save: corpo emprestado de outra publicação deve abrir sem decisão");
            frames(*opened, host, 1, "corpo emprestado depois de republicar");
            check(status(*opened, shiftNpc).phase == Phase::Running && opened->npcDirective(shiftNpc) && follows(*opened),
                  "save: o perfil de agora deve decidir de novo no quadro seguinte");
        }
        check(!attempt(edited(borrowed, "cognicao", "emprestado", 1), true), "save: marca de corpo emprestado inválida deve recusar");
        const auto future = edited(borrowed, "cognicao", "formato", 2);
        check(!attempt(future, true) && !attempt(future, false) && !attempt(edited(future, "cognicao", "revisao", "outra"), true),
              "save: corpo emprestado gravado por versão futura deve recusar, com ou sem o perfil");
        // Um NPC comum, com o mesmo estado, continua a recusar.
        const auto common = edited(borrowed, "cognicao", "emprestado", false);
        check(attempt(common, true) && !attempt(common, false) && !attempt(edited(common, "cognicao", "revisao", "outra"), true) &&
              !attempt(edited(common, "cognicao", "perfil", "outro"), true) && !attempt(unknownVoice(common), true),
              "save: NPC comum sem o mesmo perfil, revisão ou voz deve recusar");

        body.arrived = first;
        auto resumed = reopen(borrowed);
        body.settled = false;
        frames(resumed, host, review, "corpo emprestado restaurado sem quadro");
        body.settled = true;
        frames(resumed, host, review, "corpo emprestado restaurado");
        check(state(resumed, shiftNpc, chosen, Phase::Running, second) && directs(resumed, second),
              "corpo: reabrir deve preservar a ordem enquanto o corpo assenta");
        body.feet = point;
        body.walking = false;
        body.arrived = second;
        frames(resumed, host, 1, "chegada do corpo emprestado");
        check(state(resumed, shiftNpc, chosen, Phase::Completed, second) && follows(resumed) && directs(resumed, second),
              "corpo: a chegada com o serial da ordem deve concluir a regra e manter a ordem");
        body.free = false;
        frames(resumed, host, 1, "corpo emprestado ocupado no destino");
        check(!resumed.npcDirective(shiftNpc), "corpo: ocupado no destino não deve ter ordem");
        body.free = true;
        frames(resumed, host, 1, "corpo emprestado livre no destino");
        check(state(resumed, shiftNpc, chosen, Phase::Completed, second) && directs(resumed, second),
              "corpo: livre no destino deve voltar à mesma ordem sem repetir a marcha");
    }
}
} // namespace

int main(int argc, char** argv) try {
    check(argc == 2, "esperado o caminho do pacote cognitivo");
    const auto package = std::make_shared<const mind::Package>(mind::Package::load(argv[1]));
    decision(*package);
    std::cout << "decision\n";
    walk(package);
    std::cout << "walk\n";
    stops(package);
    std::cout << "stops\n";
    speech(package);
    std::cout << "speech\n";
    clock(package);
    std::cout << "clock\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
