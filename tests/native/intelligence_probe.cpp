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

struct Quiet final : Host {
    void light(std::uint32_t, LightAction) override {}
    void connect(std::uint32_t) override {}
    Navigator* navigator() override { return nav; }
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
} // namespace

int main(int argc, char** argv) try {
    check(argc == 2, "esperado o caminho do pacote cognitivo");
    const auto package = std::make_shared<const mind::Package>(mind::Package::load(argv[1]));
    decision(*package);
    std::cout << "decision\n";
    walk(package);
    std::cout << "walk\n";
    speech(package);
    std::cout << "speech\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
