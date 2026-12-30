#include "replay.hpp"
#include "../world/vg10.hpp"
#include "../render/renderer.hpp"
#include "../app/packages.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr unsigned audioSeed = 0x589d34e1u; // Semente inicial do sintetizador de audio.cpp.
constexpr unsigned routeVersion = 1;
constexpr float fullSwing = std::numbers::pi_v<float> / 2;
constexpr int expectedClue = vg10::replayClue;
constexpr float minimumDrag = .30f;
constexpr std::string_view kitchenLight = "B/wall/cozinha/south/light";
constexpr unsigned kitchenWalkFrame = 50;
constexpr float streetZ = -10.f, gateZ = -7.f, waypointTolerance = .05f;
constexpr glm::vec3 fractureEye{-1.73f, 1.58f, -2.85f};
constexpr glm::vec3 overviewEye{36.f, 55.f, -40.f}, overviewTarget{36.f, 0.f, -7.f};

enum class NeighborhoodLeg { Start, UseA, OpenA, LeaveA, GateA, StreetA, BetweenLots,
                             StreetB, GateB, AimB, OpenB, EnterB };

// Os nomes e as durações se referem a quadros de simulação, não de apresentação.
enum class Scenario { None, Entry, Stairs, Clue, Object, Door, Kitchen, Neighborhood };
struct Script {
    Scenario kind;
    std::string_view name;
    unsigned frames;
};
constexpr Script scripts[] = {
    {Scenario::Entry, "entrar_casa", 147},
    {Scenario::Stairs, "subir_escada", 231},
    {Scenario::Clue, "examinar_pista", 28},
    {Scenario::Object, vg10::dragScript, 66},
    {Scenario::Door, "abrir_porta", 56},
    {Scenario::Kitchen, "cozinha_quintal", 150},
    {Scenario::Neighborhood, "bairro", 60 * 22},
};

enum class Mode { Scenario, Record, Play, Verify };

Json vec(glm::dvec2 v) { return {v.x, v.y}; }
Json vec(glm::dvec3 v) { return {v.x, v.y, v.z}; }
Json vec(glm::vec2 v) { return {v.x, v.y}; }
Json vec(glm::vec3 v) { return {v.x, v.y, v.z}; }
Json vec(glm::vec4 v) { return {v.x, v.y, v.z, v.w}; }

glm::vec3 direction(const Json& values) {
    if (!values.is_array() || values.size() != 3) throw std::runtime_error("Direção da câmera inválida");
    glm::vec3 v{values[0].get<float>(), values[1].get<float>(), values[2].get<float>()};
    if (!(std::abs(glm::dot(v, v) - 1.f) <= .001f && v.x*v.x + v.z*v.z > 1e-6f))
        throw std::runtime_error("Direção da câmera inválida");
    return v;
}

Json pack(const ReplayInput& input) {
    const auto& m = input.movement;
    return {{"movimento", vec(m.direction)}, {"correr", m.sprint}, {"agachar", m.crouch},
            {"agarrar", m.grab}, {"olhar", vec(input.forward)}, {"interagir", input.interact},
            {"restaurar", input.reset}, {"lanterna", input.toggleFlashlight},
            {"abajur", input.toggleLamp}, {"periodo", input.nextPeriod}, {"clima", input.nextWeather}};
}

ReplayInput unpack(const Json& row) {
    const auto& movement = row.at("movimento");
    if (!movement.is_array() || movement.size() != 2) throw std::runtime_error("Movimento inválido");
    glm::vec2 axes{movement[0].get<float>(), movement[1].get<float>()};
    if (!(std::abs(axes.x) <= 1 && std::abs(axes.y) <= 1)) throw std::runtime_error("Movimento inválido");
    auto pressed = [&](const char* key) { return row.at(key).get<bool>(); };
    return {{axes, pressed("correr"), pressed("agachar"), pressed("agarrar")}, direction(row.at("olhar")),
            pressed("interagir"), pressed("restaurar"), pressed("lanterna"), pressed("abajur"),
            pressed("periodo"), pressed("clima")};
}

struct Difference {
    std::string field;
    Json expected, actual;
};

// A comparação é exata: os floats da simulação têm representação decimal reversível na rota.
std::optional<Difference> difference(const Json& expected, const Json& actual) {
    if (expected.is_object() && actual.is_object()) {
        for (auto it = actual.begin(); it != actual.end(); ++it) {
            auto saved = expected.find(it.key());
            if (saved == expected.end()) return Difference{it.key(), "<ausente>", *it};
            if (auto changed = difference(*saved, *it)) {
                if (!changed->field.empty() && changed->field.front() != '[') changed->field.insert(0, 1, '.');
                changed->field.insert(0, it.key());
                return changed;
            }
        }
        for (auto it = expected.begin(); it != expected.end(); ++it)
            if (!actual.contains(it.key())) return Difference{it.key(), *it, "<ausente>"};
    } else if (expected.is_array() && actual.is_array() && expected.size() == actual.size()) {
        for (size_t i = 0; i < actual.size(); ++i) {
            if (auto changed = difference(expected[i], actual[i])) {
                changed->field.insert(0, '[' + std::to_string(i) + ']');
                return changed;
            }
        }
    } else if (expected != actual) return Difference{"", expected, actual};
    return std::nullopt;
}

const char* zoneName(const Zone* zone) { return zone ? zone->name : "Exterior"; }
int level(float floor) { return floor >= 2.999f ? 2 : floor > .001f ? 1 : 0; }
const char* levelName(int level) {
    constexpr const char* names[] = {"Térreo", "Escada", "Piso superior"};
    return names[level];
}

std::string stamp() { return std::to_string(std::chrono::system_clock::now().time_since_epoch().count()); }

[[noreturn]] void fileError(std::string_view message, const fs::path& path) {
    throw std::runtime_error(std::string(message) + ": " + path.string());
}

void makeDirectory(const fs::path& path) {
    std::error_code error;
    fs::create_directories(path, error);
    if (error) fileError("Não foi possível criar o diretório", path);
}
} // namespace

struct Replay::State {
    const Room& room;
    View initial;
    Mode mode;
    const Script* script = nullptr;
    int frontDoor = -1;
    const Zone* entrance = nullptr;
    int yardDoor = -1;
    const Zone* kitchen = nullptr;
    glm::vec3 evidenceEye{}, evidenceForward{};
    int yardLight = -1;
    LightMask initialCircuits, expectedCircuits; // Antes e depois de acender a arandela.
    bool crossedYardDoor = false;
    int neighborDoor = -1;
    const Zone* neighborEntrance = nullptr;
    NeighborhoodLeg leg = NeighborhoodLeg::Start;
    fs::path output, route, partial;
    std::ifstream recordingIn;
    std::ofstream recordingOut;
    std::string line;
    Json saved;
    ReplayInput chosen;
    unsigned number = 0, eventsCount = 0;
    bool terminal = false, finished = false;
    std::string pendingPath, failure;
    Json pending, report;

    struct Observed {
        const Zone* zone = nullptr;
        int level = 0, held = -1, inspection = -1, gait = 0;
        unsigned examined = 0, opening = 0, open = 0, closed = 0, blocked = 0;
    } previous, initialState;
    bool doorUsed = false, entered = false, climbedRamp = false, upstairs = false;
    bool examinedClue = false, heldObject = false, draggedObject = false, releasedObject = false;

    State(std::string_view action, std::string_view value, const Room& scene, const View& start)
        : room(scene), initial(start), mode(parseMode(action)) {
        if (mode == Mode::Scenario) {
            for (const auto& item : scripts) if (item.name == value) script = &item;
            if (!script) throw std::runtime_error("Cenário desconhecido: " + std::string(value));
            if ((script->kind == Scenario::Clue && room.clues.size() <= expectedClue) ||
                (script->kind == Scenario::Object && room.byRole(vg10::dragRole) < 0))
                throw std::runtime_error("Cenário incompatível com este pacote: " + std::string(value));
            stageScenario();
        } else {
            if (value.empty()) throw std::runtime_error("Informe o caminho da rota");
            std::error_code error;
            route = fs::absolute(fs::path(value), error).lexically_normal();
            if (error || route.filename().empty()) fileError("Caminho de rota inválido", fs::path(value));
        }
        if (const auto* location = std::getenv("VIGILIA_REPLAY_OUTPUT"); location && *location) {
            std::error_code error;
            output = fs::absolute(location, error).lexically_normal();
            if (error) fileError("Diretório de reprodução inválido", location);
        } else {
            output = packagesDir() / "dev" / "replay" / "execucoes" / (std::string(action) + '-' + stamp());
        }
        makeDirectory(output);
        report = {{"modo", modeName()}, {"semente_audio", audioSeed}, {"frequencia_hz", 60},
                  {"marcos", Json::array()}};
        if (script) report["cenario"] = script->name;
        else report["rota"] = route.string();
        if (script && script->kind == Scenario::Kitchen) {
            report["camera_jogador_inicial"] = {{"olho", vec(initial.origin.toGlobal(LocalPoint{initial.eye}).value)}, {"olhar", vec(initial.forward)}};
            report["camera_evidencia"] = {{"olho", vec(initial.origin.toGlobal(LocalPoint{evidenceEye}).value)}, {"olhar", vec(evidenceForward)}, {"tempo_s", 0}};
        }
        if (script && script->kind == Scenario::Neighborhood) {
            report["portas_entrada"] = {{"A", frontDoor}, {"B", neighborDoor}};
            report["camera_jogador_inicial"] = {{"olho", vec(initial.origin.toGlobal(LocalPoint{initial.eye}).value)}, {"olhar", vec(initial.forward)}};
            report["camera_ruptura"] = {{"olho", vec(fractureEye)}, {"olhar", vec(glm::vec3(0,0,1))},
                                       {"tempo_s", 0}, {"exposicao", 1}, {"exposicao_automatica", false},
                                       {"periodo", "day"}, {"clima", "dry"}};
            report["camera_bairro"] = {{"olho", vec(overviewEye)},
                                      {"olhar", vec(glm::normalize(overviewTarget - overviewEye))}};
        }

        if (mode == Mode::Record) {
            makeDirectory(route.parent_path());
            partial = route;
            partial += ".parcial-" + stamp();
            recordingOut.open(partial, std::ios::binary);
            if (!recordingOut) fileError("Não foi possível iniciar a gravação da rota", partial);
            // O primeiro quadro abre o arquivo útil. Uma sessão sem quadros não substitui a rota anterior.
        } else if (mode == Mode::Play || mode == Mode::Verify) {
            recordingIn.open(route, std::ios::binary);
            if (!recordingIn) fileError("Não foi possível abrir a rota", route);
            readHeader();
            readNext();
            if (terminal) fileError("A rota não tem quadros", route);
        }
        initialState.zone = room.zone(initial.eye);
        initialState.closed = (1u << room.doors) - 1;
        previous = initialState;
        report["zona_inicial"] = zoneName(initialState.zone);
    }

    ~State() {
        if (!partial.empty()) {
            recordingOut.close();
            std::error_code ignored;
            fs::remove(partial, ignored);
        }
    }

    static Mode parseMode(std::string_view action) {
        if (action == "scenario") return Mode::Scenario;
        if (action == "record") return Mode::Record;
        if (action == "play") return Mode::Play;
        if (action == "verify") return Mode::Verify;
        throw std::runtime_error("Modo de reprodução desconhecido: " + std::string(action));
    }

    const char* modeName() const {
        switch (mode) {
        case Mode::Scenario: return "cenário";
        case Mode::Record: return "gravação";
        case Mode::Play: return "reprodução";
        case Mode::Verify: return "verificação";
        }
        std::unreachable();
    }

    void stageKitchen(float eyeHeight) {
        const auto light = std::ranges::find_if(room.lightIds, [](std::string_view id) { return id == kitchenLight; });
        if (light == room.lightIds.end()) throw std::runtime_error("Use o pacote da casa B com a arandela do quintal");
        const auto lightIndex = light - room.lightIds.begin();
        yardLight = int(lightIndex);
        if (!room.controlled[lightIndex]) throw std::runtime_error("A arandela da casa B não está vinculada");
        const auto lamp = glm::vec3(room.lights[lightIndex]);
        for (int i = 0; i < room.doors; ++i) {
            const auto& door = room.bodies[i];
            if (std::abs(door.axis.x) < .99f || std::abs(door.center.x - lamp.x) > .03f ||
                !(door.center.y < lamp.z && lamp.z - door.center.y < .5f)) continue;
            const auto* inside = room.zone({door.center.x, eyeHeight, door.center.y - .35f});
            if (!inside || inside->floor != 0 || std::string_view(inside->name) != "Cozinha" ||
                room.zone({door.center.x, eyeHeight, door.center.y + .35f})) continue;
            kitchen = inside;
            yardDoor = i;
            break;
        }
        if (yardDoor < 0) throw std::runtime_error("Porta sul da cozinha não encontrada no pacote da casa B");

        const auto& door = room.bodies[yardDoor];
        initial.eye = {door.center.x, eyeHeight, door.center.y - 1.46f};
        const Room::Trigger* wallSwitch = nullptr;
        float distance = std::numeric_limits<float>::infinity();
        for (const auto& candidate : room.triggers) {
            const auto& box = candidate.volume;
            const float latchOffset = (box.center.x - door.center.x) * door.axis.x - door.half.x;
            if (candidate.body >= 0 || latchOffset < 0 || std::abs(box.center.y - door.center.y) > .15f ||
                std::abs((box.bottom + box.top) * .5f - 1.335f) > .025f || latchOffset >= distance) continue;
            wallSwitch = &candidate;
            distance = latchOffset;
        }
        if (!wallSwitch) throw std::runtime_error("Interruptor ao lado da porta sul não encontrado");
        const auto& plate = wallSwitch->volume;
        const glm::vec3 target{plate.center.x, (plate.bottom + plate.top) * .5f, plate.center.y};
        initial.forward = glm::normalize(target - initial.eye);
        evidenceEye = {lamp.x + .95f, 1.83f, lamp.z + 3.0f};
        evidenceForward = glm::normalize(glm::vec3(lamp.x, 1.38f, lamp.z) - evidenceEye);
    }

    int findNeighborhoodDoor(std::string_view zone, float eyeHeight, const Zone*& entranceZone) const {
        int found = -1;
        for (int i = 0; i < room.doors; ++i) {
            const auto& door = room.bodies[i];
            if (std::abs(door.axis.x) < .99f || room.zone({door.center.x, eyeHeight, door.center.y - .35f}))
                continue;
            const auto* inside = room.zone({door.center.x, eyeHeight, door.center.y + .35f});
            if (!inside || inside->floor != 0 || zone != inside->name) continue;
            if (found >= 0) throw std::runtime_error("Vários acessos frontais para " + std::string(zone));
            entranceZone = inside;
            found = i;
        }
        if (found < 0) throw std::runtime_error("Acesso frontal ausente para " + std::string(zone));
        return found;
    }

    void stageNeighborhood(float eyeHeight) {
        frontDoor = findNeighborhoodDoor("A/entrada", eyeHeight, entrance);
        neighborDoor = findNeighborhoodDoor("B/entrada", eyeHeight, neighborEntrance);
        const auto a = room.bodies[frontDoor].center, b = room.bodies[neighborDoor].center;
        if (frontDoor == neighborDoor || std::abs(a.x - 4.03f) > .05f ||
            std::abs(b.x - a.x - 24.f) > .05f || std::abs(a.y + .73f) > .15f ||
            std::abs(b.y - a.y) > .05f)
            throw std::runtime_error("O percurso de bairro requer as entradas alinhadas dos lotes oficiais A e B");
        initial.eye = {a.x, eyeHeight, a.y + 1.60f};
        initial.forward = {0, 0, -1};
    }

    void stageScenario() {
        auto look = [&](glm::vec3 eye, glm::vec3 at) {
            initial.eye = eye;
            initial.forward = glm::normalize(at - eye);
        };
        const float eyeHeight = initial.eye.y;
        switch (script->kind) {
        case Scenario::Entry:
        case Scenario::Door: {
            // A face norte de Entrada e jantar (planta) tem folha horizontal e acesso pelo exterior.
            for (int i = 0; i < room.doors; ++i) {
                const auto& door = room.bodies[i];
                const auto* inside = room.zone({door.center.x, eyeHeight, door.center.y + .35f});
                if (std::abs(door.axis.x) < .99f || !inside || inside->floor != 0 ||
                    room.zone({door.center.x, eyeHeight, door.center.y - 1.20f})) continue;
                if (frontDoor >= 0 && door.center.y >= room.bodies[frontDoor].center.y) continue;
                frontDoor = i;
                entrance = inside;
            }
            if (frontDoor < 0) throw std::runtime_error("A casa preparada não tem a porta de entrada norte");
            const auto p = room.bodies[frontDoor].center;
            look({p.x, eyeHeight, p.y - 1.20f}, {p.x, eyeHeight, p.y});
            break;
        }
        case Scenario::Stairs: {
            const auto& s = room.stairs;
            const float x = (s.x + s.y) * .5f;
            look({x, eyeHeight, s.z - .40f}, {x, eyeHeight + .65f, s.w});
            break;
        }
        case Scenario::Clue: {
            const glm::vec3 at = room.clues[expectedClue].at;
            look({at.x, eyeHeight, at.z - 1.12f}, at);
            break;
        }
        case Scenario::Object: {
            const auto& object = room.bodies[room.byRole(vg10::dragRole)];
            const auto p = object.center;
            look({p.x, eyeHeight, p.y + 1.18f}, {p.x, (object.bottom + object.top) * .5f, p.y});
            break;
        }
        case Scenario::Kitchen: stageKitchen(eyeHeight); break;
        case Scenario::Neighborhood: stageNeighborhood(eyeHeight); break;
        case Scenario::None: break;
        }
    }

    glm::vec2 neighborhoodTarget() const {
        const auto a = room.bodies[frontDoor].center, b = room.bodies[neighborDoor].center;
        switch (leg) {
        case NeighborhoodLeg::LeaveA: return {a.x, a.y - .72f};
        case NeighborhoodLeg::GateA: return {a.x, gateZ - .45f};
        case NeighborhoodLeg::StreetA: return {a.x, streetZ};
        case NeighborhoodLeg::BetweenLots: return {a.x + 10.47f, streetZ}; // X=14,5: entre as divisas X=12 e X=17.
        case NeighborhoodLeg::StreetB: return {b.x, streetZ};
        case NeighborhoodLeg::GateB: return {b.x, gateZ + .45f};
        case NeighborhoodLeg::AimB: return {b.x, b.y - 1.50f};
        case NeighborhoodLeg::EnterB: return {b.x, b.y + .82f};
        default: std::unreachable();
        }
    }

    ReplayInput neighborhoodInput(const Exploration& player) const {
        ReplayInput input{.forward = initial.forward};
        switch (leg) {
        case NeighborhoodLeg::Start:
        case NeighborhoodLeg::OpenA: break;
        case NeighborhoodLeg::UseA:
            input.interact = player.target == frontDoor && player.trigger < 0;
            break;
        case NeighborhoodLeg::OpenB:
            input.forward = {0, 0, 1};
            break;
        default: {
            const auto delta = neighborhoodTarget() - player.position;
            if (glm::length(delta) <= waypointTolerance) {
                if (leg == NeighborhoodLeg::AimB) {
                    input.forward = {0, 0, 1};
                    input.interact = player.target == neighborDoor && player.trigger < 0;
                }
            } else {
                input.forward = glm::normalize(glm::vec3(delta.x, 0, delta.y));
                input.movement.direction.y = 1;
                input.movement.sprint = leg != NeighborhoodLeg::LeaveA && leg != NeighborhoodLeg::EnterB;
            }
            break;
        }
        }
        return input;
    }

    ReplayInput scriptInput(const Exploration& player) const {
        ReplayInput input{.forward = initial.forward};
        switch (script->kind) {
        case Scenario::Entry:
            input.movement.direction.y = number >= 56 ? 1.f : 0.f;
            [[fallthrough]];
        case Scenario::Door:
        case Scenario::Clue:
            // E consome a mira calculada pela exploração no quadro anterior.
            input.interact = number == 1;
            break;
        case Scenario::Stairs:
            input.movement.direction.y = number > 0 ? 1.f : 0.f;
            break;
        case Scenario::Object:
            input.movement.grab = number > 0 && number < 65;
            input.movement.direction.y = input.movement.grab ? -1.f : 0.f;
            break;
        case Scenario::Kitchen:
            // A mira estabiliza por um quadro antes de cada ação E.
            if (number >= 2) input.forward = {0.f, 0.f, 1.f};
            input.interact = number == 1 || number == 3;
            input.movement.direction.y = number >= kitchenWalkFrame ? 1.f : 0.f;
            break;
        case Scenario::Neighborhood: return neighborhoodInput(player);
        case Scenario::None: break;
        }
        return input;
    }

    Json readLine(unsigned lineNumber) {
        if (!std::getline(recordingIn, line)) fileError("Rota incompleta ou ilegível", route);
        auto row = Json::parse(line, nullptr, false);
        if (!row.is_object())
            throw std::runtime_error("JSON inválido na rota, linha " + std::to_string(lineNumber));
        return row;
    }

    void readHeader() {
        auto header = readLine(1);
        try {
            if (header.at("versao") != routeVersion || header.at("frequencia_hz") != 60 ||
                header.at("semente_audio") != audioSeed)
                throw std::runtime_error("Versão, frequência ou semente de áudio incompatível com esta engine");
            const auto& camera = header.at("camera_inicial");
            const auto& eye = camera.at("olho");
            if (!eye.is_array() || eye.size() != 3) throw std::runtime_error("Posição inicial da câmera inválida");
            const glm::dvec3 origin{eye[0].get<double>(), eye[1].get<double>(), eye[2].get<double>()};
            if (origin != initial.origin.toGlobal(LocalPoint{initial.eye}).value) throw std::runtime_error("A posição inicial da rota não corresponde à câmera preparada");
            initial.forward = direction(camera.at("olhar"));
        } catch (const Json::exception&) {
            fileError("Cabeçalho inválido na rota", route);
        }
    }

    void readNext() {
        saved = readLine(number + 2);
        try {
            if (saved.contains("fim")) {
                if (saved.at("fim") != number || recordingIn.peek() != std::char_traits<char>::eof())
                    fileError("Encerramento inválido na rota", route);
                terminal = true;
            } else if (saved.at("quadro") != number + 1 || !saved.at("entrada").is_object() ||
                       !saved.at("estado").is_object() ||
                       (saved.contains("marco") && !saved.at("marco").is_string()) ||
                       (saved.contains("eventos") && !saved.at("eventos").is_array())) {
                throw std::runtime_error("Quadro " + std::to_string(number + 1) + " inválido na rota: " + route.string());
            }
        } catch (const Json::exception&) {
            throw std::runtime_error("Quadro " + std::to_string(number + 1) + " inválido na rota: " + route.string());
        }
    }

    ReplayInput input(const ReplayInput& live, const Exploration& player) {
        switch (mode) {
        case Mode::Scenario: chosen = scriptInput(player); break;
        case Mode::Record:
            chosen = live;
            if (chosen.reset) chosen.forward = initial.forward;
            break;
        case Mode::Play:
        case Mode::Verify:
            try { chosen = unpack(saved.at("entrada")); }
            catch (const Json::exception&) {
                throw std::runtime_error("Entrada inválida na rota, quadro " + std::to_string(number + 1));
            }
            break;
        }
        return chosen;
    }

    Observed observe(const View& view, const Exploration& player) const {
        Observed observed{room.zone(view.eye), level(player.floor), player.held, player.inspection,
                          int(player.gait), player.examined};
        for (int i = 0; i < room.doors; ++i) {
            const auto& door = player.doors[i];
            const unsigned bit = 1u << i;
            if (door.open) observed.opening |= bit;
            if (door.angle >= fullSwing) observed.open |= bit;
            if (door.angle == 0) observed.closed |= bit;
            if (door.blocked) observed.blocked |= bit;
        }
        return observed;
    }

    Json snapshot(const View& view, const Exploration& player, const Observed& observed) const {
        auto doors = Json::array();
        for (int i = 0; i < room.doors; ++i) {
            const auto& door = player.doors[i];
            const auto& leaf = player.moving[i];
            doors.push_back({{"angulo_rad", door.angle}, {"abrindo", door.open}, {"bloqueada", door.blocked},
                             {"centro_xz", vec(view.origin.toGlobal(LocalXZ{leaf.center}).value)}, {"eixo_xz", vec(leaf.axis)}, {"transformacao", vec(view.motion[i])}});
        }
        Json result = {
            {"camera", {{"olho", vec(view.origin.toGlobal(LocalPoint{view.eye}).value)}, {"olhar", vec(view.forward)}, {"zoom", view.zoom}, {"tempo_s", view.time},
                        {"periodos", vec(view.daylight)}, {"chuva", view.rain}, {"umidade", view.wetness}, {"relampago", view.lightning},
                        {"lanterna", view.flashlight}, {"abajur", view.lamp}}},
            {"jogador", {{"posicao_xz", vec(view.origin.toGlobal(LocalXZ{player.position}).value)}, {"zona", zoneName(observed.zone)}, {"altura_piso_m", player.floor},
                         {"agachamento", player.lowered}, {"passada", player.gait}, {"esforco", player.effort}, {"foco", player.focus},
                         {"olhar_mira", vec(player.oldDirection)}, {"alvo", player.target}, {"pista_na_mira", player.evidence},
                         {"inspecao", player.inspection}, {"pistas_examinadas", player.examined}, {"movel_seguro", player.held}}},
            {"portas", std::move(doors)},
        };
        for (size_t i = 0; i < std::size(vg10::drags); ++i) {
            const int body = room.byRole(vg10::drags[i].role);
            if (body >= 0) result[vg10::replayKeys[i]] = {
                {"centro_xz", vec(view.origin.toGlobal(LocalXZ{player.moving[body].center}).value)}, {"transformacao", vec(view.motion[body])}};
        }
        return result;
    }

    Json changes(const Observed& observed, const Observed& before) const {
        Json events;
        if (observed.zone != previous.zone) events.push_back({{"tipo", "mudança de zona"}, {"de", zoneName(previous.zone)}, {"para", zoneName(observed.zone)}});
        if (observed.level != previous.level) events.push_back({{"tipo", "mudança de piso"}, {"para", levelName(observed.level)}});
        if ((!script || script->kind != Scenario::Neighborhood) && observed.gait != before.gait)
            events.push_back({{"tipo", "passo"}});
        if (observed.held != previous.held) {
            if (previous.held >= 0) events.push_back({{"tipo", "móvel solto"}, {"objeto", previous.held}});
            if (observed.held >= 0) events.push_back({{"tipo", "móvel agarrado"}, {"objeto", observed.held}});
        }
        if (observed.inspection != previous.inspection) {
            if (previous.inspection >= 0) events.push_back({{"tipo", "exame encerrado"}, {"pista", previous.inspection}});
            if (observed.inspection >= 0) events.push_back({{"tipo", "pista examinada"}, {"pista", observed.inspection}});
        }
        for (int i = 0; i < room.doors; ++i) {
            const unsigned bit = 1u << i;
            auto doorEvent = [&](const char* type) { events.push_back({{"tipo", type}, {"porta", i}}); };
            if ((observed.opening ^ before.opening) & bit) doorEvent(observed.opening & bit ? "abertura acionada" : "fechamento acionado");
            if (observed.open & ~before.open & bit) doorEvent("porta aberta");
            if (observed.closed & ~before.closed & bit) doorEvent("porta fechada");
            if (observed.blocked & ~before.blocked & bit) doorEvent("porta bloqueada");
        }
        if (chosen.reset) events.push_back({{"tipo", "restauração"}});
        return events;
    }

    std::string_view proveKitchen(const View& view, const Exploration& player, const Observed& observed) {
        auto prove = [&](const char* proof, bool ok, Json details) -> std::string_view {
            details["ok"] = ok;
            details["quadro"] = number;
            report["provas"][proof] = details;
            if (ok) return {};
            terminal = true;
            failure = "Quadro " + std::to_string(number) + ": prova não satisfeita: " + proof;
            report["divergencia"] = {{"quadro", number}, {"passo", proof}, {"observado", std::move(details)}};
            return "primeira divergência";
        };
        const auto& door = room.bodies[yardDoor];
        const unsigned doorBit = 1u << yardDoor;
        if (number == 1) {
            initialCircuits = expectedCircuits = view.circuits;
            expectedCircuits.set(size_t(yardLight));
            const bool ok = observed.zone == kitchen && !view.circuits[size_t(yardLight)] && (observed.closed & doorBit) &&
                            view.daylight.z == 1.f && view.rain == 0.f && view.wetness == 0.f &&
                            std::abs(view.time - Replay::step) < 1e-8;
            auto failed = prove("início na cozinha, à noite e sem chuva", ok,
                                {{"zona", zoneName(observed.zone)}, {"luz_ligada", bool(view.circuits[size_t(yardLight)])},
                                 {"porta_fechada", bool(observed.closed & doorBit)}, {"periodos", vec(view.daylight)},
                                 {"chuva", view.rain}, {"tempo_s", view.time}});
            return failed.empty() ? "antes" : failed;
        }
        if (number == 2) {
            auto failed = prove("interruptor acionado por E",
                                chosen.interact && (observed.closed & doorBit) && view.circuits == expectedCircuits,
                                {{"luz", std::string(kitchenLight)}, {"circuitos_iniciais", initialCircuits.count()},
                                 {"circuitos_esperados", expectedCircuits.count()}, {"circuitos_acesos", view.circuits.count()},
                                 {"porta_fechada", bool(observed.closed & doorBit)}});
            return failed.empty() ? "arandela ligada, porta fechada" : failed;
        }
        if (number == 4)
            return prove("porta acionada por E", chosen.interact && observed.opening == doorBit,
                         {{"porta", yardDoor}, {"máscara_em_abertura", observed.opening}});
        if (observed.blocked & doorBit || number == kitchenWalkFrame) {
            const auto& leaf = player.doors[yardDoor];
            if (auto failed = prove("folha abriu sem bloqueio", bool(observed.open & doorBit) && !leaf.blocked,
                                    {{"porta", yardDoor}, {"ângulo_rad", leaf.angle}, {"bloqueada", leaf.blocked}});
                !failed.empty()) return failed;
        }
        crossedYardDoor |= previous.zone == kitchen && !observed.zone &&
                           std::abs(player.position.x - door.center.x) < door.half.x &&
                           player.position.y > door.center.y;
        if (!terminal) return {};
        const bool outside = crossedYardDoor && !observed.zone && player.position.y > door.center.y + .3f;
        auto failed = prove("atravessou da cozinha ao quintal",
                            outside && (observed.open & doorBit) && view.circuits == expectedCircuits,
                            {{"cruzou_vão", crossedYardDoor}, {"posição_xz", vec(view.origin.toGlobal(LocalXZ{player.position}).value)},
                             {"zona", zoneName(observed.zone)}, {"soleira_z", view.origin.global().z + door.center.y},
                             {"luz_ligada", bool(view.circuits[size_t(yardLight)])}, {"porta_aberta", bool(observed.open & doorBit)}});
        return failed.empty() ? "depois" : failed;
    }

    std::string_view proveNeighborhood(const View& view, const Exploration& player, const Observed& observed) {
        const auto p = player.position;
        const auto* zone = room.zone({p.x, view.eye.y, p.y});
        const auto a = room.bodies[frontDoor].center, b = room.bodies[neighborDoor].center;
        const unsigned bitA = 1u << frontDoor, bitB = 1u << neighborDoor;
        const unsigned all = initialState.closed;
        const auto nearTarget = [&] { return glm::distance(p, neighborhoodTarget()) <= waypointTolerance; };
        const auto inStreet = [&] { return !zone && p.y >= -12.6f && p.y <= -8.2f; };
        const auto result = [&](std::string_view proof, bool ok, NeighborhoodLeg next,
                                std::string_view marker = {}) -> std::string_view {
            Json details = {{"ok", ok}, {"quadro", number}, {"posicao_xz", vec(view.origin.toGlobal(LocalXZ{p}).value)}, {"zona", zoneName(zone)},
                            {"piso_m", player.floor}, {"entrada_E", chosen.interact}, {"alvo", player.target},
                            {"mascara_solicitada", observed.opening}, {"mascara_anterior", previous.opening},
                            {"mascara_aberta", observed.open}, {"mascara_fechada", observed.closed},
                            {"mascara_bloqueada", observed.blocked}, {"etapa", unsigned(leg)}};
            report["provas"][std::string(proof)] = details;
            if (!ok) {
                terminal = true;
                failure = "Quadro " + std::to_string(number) + ": prova não satisfeita: " + std::string(proof);
                report["divergencia"] = {{"quadro", number}, {"passo", proof}, {"observado", std::move(details)}};
                return "primeira divergência";
            }
            leg = next;
            return marker.empty() ? proof : marker;
        };
        if (number == script->frames) return result("prazo da travessia", false, leg);
        if (observed.blocked) return result("folha sem obstrução", false, leg);
        if (!chosen.interact && observed.opening != previous.opening)
            return result("nenhuma folha muda sem E", false, leg);
        switch (leg) {
        case NeighborhoodLeg::Start:
            return result("início em A", zone == entrance && !observed.opening && observed.closed == all,
                          NeighborhoodLeg::UseA, "ruptura");
        case NeighborhoodLeg::UseA:
            if (chosen.interact)
                return result("porta A acionada", zone == entrance && previous.opening == 0 &&
                              observed.opening == bitA && (observed.closed & ~bitA) == (all & ~bitA),
                              NeighborhoodLeg::OpenA);
            break;
        case NeighborhoodLeg::OpenA:
            if (observed.open & bitA)
                return result("porta A aberta", observed.open == bitA && observed.closed == (all & ~bitA),
                              NeighborhoodLeg::LeaveA);
            break;
        case NeighborhoodLeg::LeaveA:
            if (nearTarget())
                return result("saída de A", !zone && p.y < a.y && std::abs(p.x - a.x) < .2f &&
                              observed.closed == (all & ~bitA), NeighborhoodLeg::GateA);
            break;
        case NeighborhoodLeg::GateA:
            if (nearTarget())
                return result("portão A cruzado", !zone && p.y < gateZ && std::abs(p.x - a.x) < .2f,
                              NeighborhoodLeg::StreetA);
            break;
        case NeighborhoodLeg::StreetA:
            if (nearTarget()) return result("entrada na rua", inStreet(), NeighborhoodLeg::BetweenLots);
            break;
        case NeighborhoodLeg::BetweenLots:
        case NeighborhoodLeg::StreetB:
            if (!inStreet()) return result("permaneceu na faixa viária", false, leg);
            if (nearTarget()) {
                if (leg == NeighborhoodLeg::BetweenLots)
                    return result("rua entre os lotes", p.x > 12.f && p.x < 17.f, NeighborhoodLeg::StreetB);
                return result("rua atravessada", p.x > 17.f && observed.closed == (all & ~bitA),
                              NeighborhoodLeg::GateB);
            }
            break;
        case NeighborhoodLeg::GateB:
            if (nearTarget())
                return result("portão B cruzado", !zone && p.y > gateZ && std::abs(p.x - b.x) < .2f,
                              NeighborhoodLeg::AimB);
            break;
        case NeighborhoodLeg::AimB:
            if (chosen.interact)
                return result("porta B acionada", !zone && nearTarget() && previous.opening == bitA &&
                              (previous.closed & bitB) && observed.opening == (bitA | bitB) &&
                              observed.open == bitA && (observed.closed & ~(bitA | bitB)) == (all & ~(bitA | bitB)),
                              NeighborhoodLeg::OpenB);
            break;
        case NeighborhoodLeg::OpenB:
            if (observed.open & bitB)
                return result("porta B aberta", observed.open == (bitA | bitB) &&
                              observed.closed == (all & ~(bitA | bitB)), NeighborhoodLeg::EnterB);
            break;
        case NeighborhoodLeg::EnterB:
            if (nearTarget()) {
                terminal = true;
                return result("destino em B", zone == neighborEntrance && p.y > b.y &&
                              observed.open == (bitA | bitB) && observed.closed == (all & ~(bitA | bitB)), leg);
            }
            break;
        }
        return {};
    }

    std::string_view prove(const View& view, const Exploration& player, const Observed& observed) {
        terminal = number == script->frames;
        switch (script->kind) {
        case Scenario::Entry:
        case Scenario::Door: {
            const unsigned bit = 1u << frontDoor;
            doorUsed |= chosen.interact && (observed.opening & ~previous.opening & bit);
            if (script->kind == Scenario::Entry && !initialState.zone && !previous.zone && observed.zone == entrance) {
                entered = true;
                return "entrada cruzada";
            }
            if (observed.open & ~previous.open & bit) return "porta totalmente aberta";
            break;
        }
        case Scenario::Stairs:
            if (!climbedRamp && player.floor >= 1.5f && player.floor < 3.f) {
                climbedRamp = true;
                return "meio da escada";
            }
            if (!upstairs && climbedRamp && player.floor >= 2.999f && player.position.y > room.stairs.w &&
                observed.zone && observed.zone->floor >= 3.f) {
                upstairs = true;
                return "patamar superior alcançado";
            }
            break;
        case Scenario::Clue:
            examinedClue |= chosen.interact && observed.inspection == expectedClue &&
                            (observed.examined & ~previous.examined & (1u << expectedClue));
            break;
        case Scenario::Object: {
            const int object = room.byRole(vg10::dragRole);
            heldObject |= observed.held == object;
            const float moved = glm::distance(player.moving[object].center, room.bodies[object].center);
            if (!draggedObject && observed.held == object && moved >= minimumDrag) {
                draggedObject = true;
                return vg10::dragged;
            }
            if (draggedObject && previous.held == object && observed.held < 0 && !chosen.movement.grab && moved >= minimumDrag) {
                releasedObject = true;
                return vg10::released;
            }
            break;
        }
        case Scenario::Kitchen: return proveKitchen(view, player, observed);
        case Scenario::Neighborhood: return proveNeighborhood(view, player, observed);
        case Scenario::None: break;
        }
        if (number == 1) return "antes";
        if (terminal && script->kind == Scenario::Clue && examinedClue && view.zoom >= 2.84f) return "pista em exame";
        return terminal ? "depois" : "";
    }

    void scenarioResult(const View& view, const Exploration& player, const Observed& observed) {
        auto& proofs = report["provas"];
        auto require = [&](const char* proof, bool ok, Json details) {
            details["ok"] = ok;
            proofs[proof] = std::move(details);
            if (!ok && failure.empty()) failure = std::string("Prova não satisfeita: ") + proof;
        };
        switch (script->kind) {
        case Scenario::Entry:
            require("entrada cruzada", entered && observed.zone == entrance,
                    {{"origem", zoneName(initialState.zone)}, {"destino_esperado", zoneName(entrance)}, {"destino", zoneName(observed.zone)}});
            [[fallthrough]];
        case Scenario::Door: {
            const auto& door = player.doors[frontDoor];
            require("porta aberta por E", doorUsed && door.open && !door.blocked && door.angle >= fullSwing,
                    {{"porta", frontDoor}, {"acionada_por_E", doorUsed}, {"bloqueada", door.blocked},
                     {"angulo_esperado_rad", fullSwing}, {"angulo_rad", door.angle}});
            break;
        }
        case Scenario::Stairs:
            require("subida até o patamar", climbedRamp && upstairs && player.floor >= 2.999f &&
                    player.position.y > room.stairs.w && observed.zone && observed.zone->floor >= 3.f,
                    {{"passou_pela_escada", climbedRamp}, {"altura_esperada_m", 3}, {"altura_piso_m", player.floor},
                     {"fim_da_escada_z", view.origin.global().z + room.stairs.w}, {"posicao_z", view.origin.global().z + player.position.y}, {"zona", zoneName(observed.zone)}});
            break;
        case Scenario::Clue:
            require("pista examinada por E", examinedClue && observed.inspection == expectedClue && view.zoom >= 2.84f,
                    {{"pista_esperada", expectedClue}, {"pista_em_inspecao", observed.inspection}, {"pistas_examinadas", observed.examined}, {"zoom", view.zoom}});
            break;
        case Scenario::Object: {
            const int object = room.byRole(vg10::dragRole);
            const float moved = glm::distance(player.moving[object].center, room.bodies[object].center);
            require(vg10::dragGoal, heldObject && releasedObject && observed.held < 0 && moved >= minimumDrag,
                    {{"agarrou", heldObject}, {"soltou", releasedObject}, {"deslocamento_minimo_m", minimumDrag}, {"deslocamento_m", moved}});
            break;
        }
        case Scenario::Kitchen: // As etapas da cozinha já são verificadas no quadro correspondente.
        case Scenario::Neighborhood: // Os marcos incluem posição, zona e as máscaras reais das folhas.
        case Scenario::None: break;
        }
    }

    void writeRoute(const Json& row) {
        if (!(recordingOut << row << '\n')) fileError("Falha gravando a rota", partial);
    }

    void frame(const View& view, const Exploration& player) {
        ++number;
        const auto observed = observe(view, player);
        auto events = changes(observed, chosen.reset ? initialState : previous);
        eventsCount += unsigned(events.size());
        std::string_view marker;
        switch (mode) {
        case Mode::Scenario:
            marker = prove(view, player, observed);
            if (terminal) scenarioResult(view, player, observed);
            if (!events.is_null()) report["eventos"].push_back({{"quadro", number}, {"eventos", std::move(events)}});
            break;
        case Mode::Record: {
            if (number == 1) {
                writeRoute({{"versao", routeVersion}, {"frequencia_hz", 60}, {"semente_audio", audioSeed},
                            {"camera_inicial", {{"olho", vec(initial.origin.toGlobal(LocalPoint{initial.eye}).value)}, {"olhar", vec(initial.forward)}}}});
                marker = "início";
            } else if (chosen.reset || observed.zone != previous.zone || observed.level != previous.level ||
                       observed.held != previous.held || observed.inspection != previous.inspection ||
                       observed.open != previous.open || observed.closed != previous.closed)
                marker = "mudança na exploração";
            else if (chosen.toggleFlashlight || chosen.toggleLamp || chosen.nextPeriod || chosen.nextWeather)
                marker = "mudança de iluminação ou clima";
            Json row{{"quadro", number}, {"entrada", pack(chosen)}, {"estado", snapshot(view, player, observed)}};
            if (!marker.empty()) row["marco"] = marker;
            if (!events.is_null()) row["eventos"] = std::move(events);
            writeRoute(row);
            break;
        }
        case Mode::Verify: {
            auto changed = difference(saved.at("estado"), snapshot(view, player, observed));
            const char* group = "estado";
            if (!changed) {
                const auto expectedEvents = saved.find("eventos");
                static const Json noEvents;
                changed = difference(expectedEvents == saved.end() ? noEvents : *expectedEvents, events);
                group = "eventos";
            }
            if (changed) {
                auto field = std::string(group) + (changed->field.empty() || changed->field.front() == '[' ? "" : ".") + changed->field;
                failure = "Quadro " + std::to_string(number) + ": " + field + ", esperado " + changed->expected.dump() +
                          ", obtido " + changed->actual.dump();
                report["divergencia"] = {{"quadro", number}, {"campo", std::move(field)},
                                        {"esperado", std::move(changed->expected)}, {"obtido", std::move(changed->actual)}};
                terminal = true;
                marker = "primeira divergência";
                break;
            }
            [[fallthrough]];
        }
        case Mode::Play:
            if (auto it = saved.find("marco"); it != saved.end())
                checkpoint(it->get_ref<const std::string&>(), observed);
            readNext();
            if (pendingPath.empty() && terminal) marker = "fim";
            break;
        }
        if (!marker.empty()) checkpoint(marker, observed);
        previous = observed;
    }

    void checkpoint(std::string_view marker, const Observed& observed) {
        pendingPath = (output / ("quadro-" + std::to_string(number) + ".png")).string();
        pending = {{"quadro", number}, {"marco", marker}, {"png", pendingPath}, {"zona", zoneName(observed.zone)}};
    }

    void presented() {
        if (pendingPath.empty()) return;
        report["marcos"].push_back(std::move(pending));
        pendingPath.clear();
    }

    void finish() {
        if (finished) return;
        finished = true;
        if (mode == Mode::Record) {
            if (number == 0) failure = "Gravação encerrada sem quadros";
            else {
                writeRoute({{"fim", number}});
                recordingOut.close();
                if (!recordingOut) fileError("Falha encerrando a gravação", partial);
                std::error_code error;
                fs::rename(partial, route, error);
                if (error) fileError("Não foi possível publicar a rota gravada", route);
                partial.clear();
            }
        } else if ((!terminal || !pendingPath.empty()) && failure.empty()) failure = "Execução interrompida";
        const auto reportPath = output / "relatorio.json";
        report["ok"] = failure.empty();
        report["quadros"] = number;
        report["total_eventos"] = eventsCount;
        report["zona_final"] = zoneName(previous.zone);
        if (!failure.empty()) report["erro"] = failure;
        std::ofstream file(reportPath);
        file << std::setw(2) << report << '\n';
        file.close();
        if (!file) fileError("Não foi possível salvar o relatório", reportPath);
        std::printf("Relatório: %s\n", reportPath.string().c_str());
        if (!failure.empty()) throw std::runtime_error(failure);
    }
};

Replay::Replay(std::string_view mode, std::string_view value, const Room& room, const View& initial) {
    if (!mode.empty()) state = std::make_unique<State>(mode, value, room, initial);
}
Replay::~Replay() = default;
bool Replay::active() const { return bool(state); }
bool Replay::live() const { return state && state->mode == Mode::Record; }
bool Replay::done() const { return state && state->terminal && state->pendingPath.empty(); }
const View& Replay::startingView() const { return state->initial; }
ReplayInput Replay::input(const ReplayInput& live, const View&, const Exploration& player) {
    return state ? state->input(live, player) : live;
}
void Replay::frame(const View& view, const Exploration& player) { if (state) state->frame(view, player); }
const char* Replay::capture() const { return state && !state->pendingPath.empty() ? state->pendingPath.c_str() : nullptr; }
void Replay::captureView(View& view) const {
    if (!state || !state->script || state->pendingPath.empty()) return;
    if (state->script->kind == Scenario::Neighborhood) {
        const auto& proof = state->pending["marco"].get_ref<const std::string&>();
        if (proof == "ruptura") {
            view.eye = view.origin.toLocal(GlobalPoint{glm::dvec3(fractureEye)}).value;
            view.forward = {0, 0, 1};
        } else if (proof == "rua entre os lotes") {
            view.eye = view.origin.toLocal(GlobalPoint{glm::dvec3(overviewEye)}).value;
            view.forward = glm::normalize(overviewTarget - overviewEye);
        } else if (proof == "portão A cruzado" || proof == "portão B cruzado") {
            const int door = proof == "portão A cruzado" ? state->frontDoor : state->neighborDoor;
            const float x = state->room.bodies[door].center.x;
            view.eye = {x + .70f, 1.90f, gateZ - 2.6f};
            view.forward = glm::normalize(glm::vec3(x, .85f, gateZ) - view.eye);
        }
        view.time = 0;
        view.daylight = {1, 0, 0};
        view.rain = view.wetness = view.lightning = 0;
        view.exposure = 1;
        view.autoExposure = false;
        view.temporal = false;
        return;
    }
    if (state->script->kind != Scenario::Kitchen || (state->number > 2 && state->number != state->script->frames)) return;
    // Só a apresentação muda de câmera; circuitos e folhas vêm da simulação.
    view.eye = view.origin.toLocal(state->initial.origin.toGlobal(LocalPoint{state->evidenceEye})).value;
    view.forward = state->evidenceForward;
    view.time = 0;
    view.autoExposure = false;
    view.temporal = false;
}
void Replay::presented() { if (state) state->presented(); }
void Replay::finish() { if (state) state->finish(); }
} // namespace venn
