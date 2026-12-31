#include "snapshot.hpp"
#include "../blueprint/blueprint.hpp"
#include "../blueprint/domain.hpp"
#include "exploration.hpp"
#include "../render/view.hpp"

#include <bit>
#include <cstdio>
#include <cstdlib>
#include "../platform/atomic_file.hpp"

namespace venn {
namespace snapshot {
namespace {
constexpr std::uintmax_t maxFileSize = 8 * 1024 * 1024;
}

void expect(bool condition) {
    if (!condition) throw std::runtime_error("dados fora do formato da partida salva");
}

bool replaceFile(const std::filesystem::path& path, const std::string& data) {
    return writeAtomic(path, data);
}

bool writeDocument(const std::filesystem::path& path, const Json& document) {
    auto data = document.dump();
    data.push_back('\n');
    return data.size() <= maxFileSize && replaceFile(path, data);
}

Json readDocument(std::ifstream& file) {
    const std::streamoff size = file.tellg();
    expect(size > 0 && std::uintmax_t(size) <= maxFileSize);
    file.seekg(0);
    // Ler um tamanho fixo também limita o custo se o arquivo for alterado durante a leitura.
    std::string data(std::size_t(size), '\0');
    expect(bool(file.read(data.data(), std::streamsize(size))) && file.peek() == std::char_traits<char>::eof());
    return Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
        expect(depth <= 16);
        return true;
    });
}
} // namespace snapshot

using namespace snapshot;
namespace {
constexpr auto body = [](auto& ar, auto& v) {
    ar.field("centro", v.center, pointXZ);
    ar.field("meia_extensao", v.half);
    ar.field("eixo", v.axis);
    ar.field("base", v.bottom);
    ar.field("topo", v.top);
};
constexpr auto door = [](auto& ar, auto& v) {
    ar.field("angulo", v.angle);
    ar.field("abrindo", v.open);
    ar.field("obstruida", v.blocked);
};
// Índices das luzes acesas. Sessões anteriores guardavam um número com um bit por luz.
constexpr auto circuits = [](auto& ar, auto& mask) {
    if constexpr (ar.reading) {
        mask.reset();
        if (ar.data.is_number_unsigned()) {
            for (auto bits = ar.data.template get<std::uint64_t>(); bits; bits &= bits - 1) mask.set(std::countr_zero(bits));
            return;
        }
        expect(ar.data.is_array() && ar.data.size() <= maxLights);
        for (const auto& item : ar.data) {
            expect(item.is_number_unsigned() && item.template get<std::uint64_t>() < maxLights);
            mask.set(item.template get<std::size_t>());
        }
    } else {
        ar.data = Json::array();
        for (std::size_t i = 0; i < maxLights; ++i) if (mask[i]) ar.data.push_back(i);
    }
};
constexpr auto viewFields = [](auto& ar, auto& v) {
    ar.field("olho", v.eye, snapshot::point);
    ar.field("frente", v.forward);
    ar.field("exposicao", v.exposure);
    ar.field("luminaria", v.lamp);
    ar.field("lanterna", v.flashlight);
    ar.field("deslocamento_lampada", v.bulbOffset);
    ar.field("luz_do_dia", v.daylight);
    ar.field("tempo_visual", v.time);
    ar.field("chuva", v.rain);
    ar.field("umidade", v.wetness);
    ar.field("relampago", v.lightning);
    ar.field("autoexposicao", v.autoExposure);
    ar.optionalMember("profundidade_de_campo", v, &View::depthOfField); // Partidas antigas não o têm.
    ar.field("zoom", v.zoom);
    ar.field("circuitos", v.circuits, circuits);
};
// As poses rotativas são locais à base da casa: ao gravar com outra base, a origem entra na translação de cada uma.
constexpr auto motionFields = [](auto& ar, auto& v, const OriginFrame& origin) {
    if constexpr (!ar.reading) {
        const glm::dvec3 base = origin.global();
        if (base.x != 0.0 || base.z != 0.0) {
            auto moved = v.motion;
            const glm::vec2 o(base.x, base.z);
            for (auto& pose : moved) {
                const glm::vec2 r(pose.x, pose.y);
                if (r == glm::vec2(0.f) || r == glm::vec2(1.f, 0.f)) continue;
                const glm::vec2 turned(r.x*o.x - r.y*o.y, r.y*o.x + r.x*o.y);
                const glm::vec2 shift = o - turned;
                pose.z += shift.x;
                pose.w += shift.y;
            }
            ar.field("movimento", moved, arrayOf(moved.size()));
            return;
        }
    }
    ar.field("movimento", v.motion, arrayOf(v.motion.size()));
};
} // namespace

template<class A, class P>
void Snapshot::fields(A& ar, P& p) {
    auto field = [&](const char* name, auto ptr, auto... codec) { ar.member(name, p, ptr, codec...); };
    field("examinado", &Exploration::examined);
    field("pose_dos_objetos", &Exploration::moving, arrayOf(Room::maxMotion, body));
    field("portas", &Exploration::doors, arrayOf(Room::maxDoors, door));
    field("posicao_xz", &Exploration::position, pointXZ);
    field("direcao_anterior", &Exploration::oldDirection);
    field("piso", &Exploration::floor);
    field("agachamento", &Exploration::lowered);
    field("passada", &Exploration::gait);
    field("esforco", &Exploration::effort);
    field("foco", &Exploration::focus);
    field("velocidade_de_queda", &Exploration::fallSpeed);
    field("no_chao", &Exploration::grounded);
    field("alvo", &Exploration::target);
    field("vestigio", &Exploration::evidence);
    field("objeto_seguro", &Exploration::held);
    field("inspecao", &Exploration::inspection);
    field("interruptor", &Exploration::trigger);
    field("estados_dos_circuitos", &Exploration::states, arrayOf(maxLights));
}

void Snapshot::save(Json& document, const Exploration& player, const View& view) {
    Archive<false> exploration{document["exploracao"], view.origin};
    fields(exploration, player);
    Archive<false> camera{document["camera"], view.origin};
    viewFields(camera, view);
    motionFields(camera, view, view.origin);
    if (player.machine) player.machine->save(document["blueprints"], player.targets(), view.origin);
    if (player.animationOps)
        if (auto state = player.animationOps->save(player); !state.is_null()) document["animacao"] = std::move(state);
    if (!player.systems) return;
    for (const Domain* one : player.systems->domains) {
        Json state;
        one->save(state);
        if (!state.is_null()) document["mundo"][std::string(one->key())] = std::move(state);
    }
}

Exploration Snapshot::player(Json& document, const Exploration& now, const OriginFrame& origin) {
    Exploration restored(now);
    restored.footing = {}; // a cópia salva não herda o tropeço de quem a carregou
    Archive<true> exploration{document.at("exploracao"),origin};
    fields(exploration, restored);
    // Sessões anteriores guardavam um número fixo de circuitos, maior que o de luzes.
    restored.states.resize(now.room.lights.size());
    restored.restart();
    return restored;
}

void Snapshot::world(const Json& document, Exploration& restored, const OriginFrame& origin) {
    // Sem o campo, a sessão é anterior aos blueprints com estado e eles começam do zero.
    const auto blueprints = document.find("blueprints");
    const bool saved = blueprints != document.end();
    if (saved && !restored.machine) restored.machine = std::make_shared<Machine>();
    if (restored.machine) restored.machine->restore(saved ? *blueprints : Json(),origin);
    const auto animation = document.find("animacao");
    if (animation != document.end() && !animation->is_object())
        throw std::invalid_argument("a parte \"animacao\" do arquivo está errada");
    if (restored.animationOps) {
        const Json absent;
        restored.animationOps->restore(restored, animation == document.end() ? absent : *animation);
    } else if (animation != document.end()) {
        throw std::invalid_argument("falta o pacote de animação da partida salva");
    }
    restored.checkAnimationWaits();
    const auto world = document.find("mundo");
    if (world == document.end()) return;
    if (!world->is_object()) throw std::invalid_argument("a parte \"mundo\" do arquivo está errada");
    if (!restored.systems) return;
    for (const Domain* one : restored.systems->domains)
        if (const auto state = world->find(one->key()); state != world->end()) one->check(*state);
}

void Snapshot::place(Exploration& player, View& view, RestorePose pose) {
    player.position = view.origin.toLocal(pose.feet).value;
    view.eye = view.origin.toLocal(pose.eye).value;
}

View Snapshot::view(Json& document, const View& now, RestorePose* pose) {
    // Não derive a nova base das cópias float usadas pelas validações na planta.
    if (pose) {
        Archive<true>{document.at("exploracao")}.field("posicao_xz",pose->feet.value);
        Archive<true>{document.at("camera")}.field("olho",pose->eye.value);
    }
    View camera = now;
    camera.origin = {}; // Os formatos legados carregam na base zero.
    ++camera.cameraCut;
    // Poses acrescentadas depois da gravação ficam em repouso.
    if (auto& motion = document.at("camera").at("movimento"); motion.is_array())
        while (motion.size() < View{}.motion.size()) motion.push_back({1,0,0,0});
    Archive<true> visual{document.at("camera"), camera.origin};
    viewFields(visual, camera);
    motionFields(visual, camera, camera.origin);
    return camera;
}

void Snapshot::check(const Exploration& now, Exploration& restored, const View& camera) {
    const Room& room = now.room;
    expect(restored.doors.size() == now.doors.size() && restored.moving.size() == now.moving.size());
    const int clues = int(room.clues.size());
    expect(clues >= 32 || restored.examined < (1u << clues));
    expect(between(restored.evidence, -1, clues - 1) &&
           between(restored.inspection, -1, clues - 1) && (!restored.focused() || restored.evidence >= 0));
    expect(restored.held == -1 || room.draggable(restored.held));
    expect(restored.target >= -1 && restored.trigger >= -1);
    if (restored.target >= int(room.bodies.size())) restored.target = -1;
    if (restored.trigger >= int(room.triggers.size())) restored.trigger = -1;
    expect(worldPoint(camera.origin.toGlobal(LocalPoint{{restored.position.x, restored.floor, restored.position.y}}).value, room.heightGrid.get()) &&
           between(restored.lowered, 0.f, 1.f) &&
           between(restored.effort, 0.f, 1.f) && between(restored.focus, 0.f, 1.f) &&
           between(restored.gait, 0.f, 3.f) && std::abs(restored.fallSpeed) <= 10000.f);
    expect(unit(restored.oldDirection) && worldPoint(camera.origin.toGlobal(LocalPoint{camera.eye}).value, room.heightGrid.get()) && unit(camera.forward) &&
           glm::dot(glm::vec2(camera.forward.x, camera.forward.z), glm::vec2(camera.forward.x, camera.forward.z)) > 1e-6f);
    for (const auto& v : restored.doors) expect(between(v.angle, 0.f, 1.571f));
    for (const auto& v : restored.moving)
        expect(worldPoint(camera.origin.toGlobal(LocalPoint{{v.center.x, v.bottom, v.center.y}}).value, room.heightGrid.get()) && unit(v.axis) &&
               v.half.x >= 0.f && v.half.y >= 0.f && between(v.top, v.bottom, 10000.f));
    for (const auto& v : camera.motion)
        expect(unit(glm::vec2(v)) && std::abs(v.z) <= 20000.f && std::abs(v.w) <= 20000.f);
    for (const auto value : restored.states) expect(value <= 1);
    expect(camera.time >= 0. && camera.exposure > 0.f && between(camera.zoom, .1f, 10.f) &&
           between(camera.rain, 0.f, 1.f) && between(camera.wetness, 0.f, 1.f) &&
           between(camera.lightning, 0.f, 1.f));
}

void Snapshot::adopt(const Json& document, Exploration& player, Exploration& restored, View& view, const View& camera) {
    Commit commit{restored};
    fields(commit, player);
    player.machine = std::move(restored.machine);
    player.bound = std::move(restored.bound);
    player.controllers = std::move(restored.controllers);
    player.animationChoices = std::move(restored.animationChoices);
    player.animated = std::move(restored.animated);
    player.halted.clear();
    view = camera;
    if (!player.systems) return;
    player.systems->signals.clear();
    // Antes do primeiro avanço da máquina: os alvos que ela leu pelo ID procuram a cena já como estava.
    const Json world = document.value("mundo", Json::object());
    for (Domain* one : player.systems->domains) one->load(world.value(one->key(), Json()));
}
} // namespace venn
