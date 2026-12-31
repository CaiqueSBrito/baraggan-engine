// Prova isolada de relógios lógicos, poses e custo da animação de residentes.
#include "actors/actors.hpp"
#include "physics/ragdoll.hpp"
#include <nlohmann/json.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace venn;
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr float Dt = 1.f / 60.f;

void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Rig {
    std::string model;
    ragdoll::Figure neutral;
    uint32_t shoulder, elbow;
};

Rig choose(const Actors& actors) {
    for (const auto& character : actors.characters()) {
        auto figure = actors.figure(character.id, glm::vec3{0.f}, glm::quat{1.f, 0.f, 0.f, 0.f});
        if (!figure) continue;
        const auto& rig = *figure->rig;
        const auto shoulder = rig.roles[motion::LeftShoulder], elbow = rig.roles[motion::LeftElbow];
        if (shoulder == motion::None || elbow == motion::None || rig.roles[motion::LeftWrist] == motion::None ||
            rig.roles[motion::LeftAnkle] == motion::None || rig.roles[motion::RightAnkle] == motion::None ||
            rig.parents[shoulder] < 0) continue;
        return {character.id, std::move(*figure), shoulder, elbow};
    }
    throw std::runtime_error("elenco sem humano com ombro, cotovelo, punho e tornozelos necessários");
}

void package(const fs::path& folder, const Rig& body) {
    check(fs::create_directory(folder), "não foi possível criar pasta da animação");
    const auto& rig = *body.neutral.rig;
    const auto& joints = body.neutral.world;
    const float sign = joints[body.elbow].origin.x >= joints[body.shoulder].origin.x ? 1.f : -1.f;
    constexpr unsigned frames = 25;
    std::ofstream binary(folder / "animacao.bin", std::ios::binary);
    std::vector<float> frame(rig.parents.size() * animation::ClipPoses::Stride);
    for (unsigned i = 0; i < frames; ++i) {
        const float angle = sign * std::numbers::pi_v<float> * .25f *
                            std::sin(std::numbers::pi_v<float> * float(i) / float(frames - 1));
        for (size_t j = 0; j < rig.parents.size(); ++j) {
            auto at = joints[j].origin;
            auto turn = joints[j].rotation;
            if (j == body.shoulder) turn = glm::angleAxis(angle, glm::vec3{0.f, 0.f, 1.f}) * turn;
            if (rig.parents[j] >= 0) {
                const auto& parent = joints[rig.parents[j]];
                const auto inverse = glm::conjugate(parent.rotation);
                at = inverse * (at - parent.origin);
                turn = inverse * turn;
            }
            const std::array sample{at.x, at.y, at.z, turn.x, turn.y, turn.z, turn.w};
            std::copy(sample.begin(), sample.end(), frame.begin() + j * animation::ClipPoses::Stride);
        }
        binary.write(reinterpret_cast<const char*>(frame.data()), std::streamsize(frame.size() * sizeof(float)));
    }
    binary.close();
    check(bool(binary), "não gravou amostras do aceno");
    const Json timing{{"duration", .4}, {"loop", false}, {"markers", {{{"id", "alto"}, {"time", .11}}}}};
    const Json graph{{"entry", "auto"}, {"states", {{"auto", {{"type", "auto"}}}}},
        {"layers", {{{"id", "braco"}, {"clip", "aceno"}, {"mode", "override"}, {"weight", 0},
                      {"fade", .08}, {"mask", {{"braco_esquerdo", 1}}}}}}};
    std::ofstream manifest(folder / "animacao.json");
    manifest << Json{{"format", 1}, {"clips", {{"aceno", timing}}}, {"controllers", {{"morador", graph}}},
        {"models", {{body.model, "morador"}}}, {"poses", {{body.model, {{"parents", rig.parents},
            {"clips", {{"aceno", {{"frames", frames}, {"offset", 0}}}}}}}}}};
    manifest.close();
    check(bool(manifest), "não gravou índice do aceno");
}

struct Context {
    Actors actors;
    std::string model;
    std::shared_ptr<const animation::Bank> bank;
    const animation::ModelPoses* poses;
    std::vector<std::unique_ptr<animation::Instance>> controllers;
    std::vector<PlacedActor> npcs;
    std::vector<std::vector<animation::Event>> events;
    size_t markers{}, ends{};

    Context(const fs::path& cast, const Rig& rig, const fs::path& folder, int population, bool reduce, bool parallel)
        : actors(cast), model(rig.model), bank(animation::loadBank(folder)), poses(nullptr) {
        check(bool(bank), "banco de animação ausente");
        auto use = bank->use("", model);
        check(bool(use.definition) && use.poses, "controlador ou poses ausentes no banco");
        poses = use.poses;
        actors.setResidentPosePolicy(reduce, parallel);
        const auto thread = std::this_thread::get_id();
        actors.setGround([thread](glm::vec3 p) {
            check(std::this_thread::get_id() == thread, "solo consultado fora da thread chamadora");
            return .03f * std::sin(p.z);
        });
        controllers.reserve(population);
        npcs.reserve(population);
        events.resize(population);
        for (int i = 0; i < population; ++i)
            controllers.push_back(i % 2 ? nullptr : std::make_unique<animation::Instance>(use.definition));
    }

    void step(int tick, bool wave, std::string_view distance, bool returning = false, size_t stressBodies = 0) {
        npcs.clear();
        for (size_t i = 0; i < controllers.size(); ++i) {
            auto& instance = controllers[i];
            events[i].clear();
            if (instance) {
                if (wave) check(instance->setWeight("braco", 1.f), "não ativou aceno");
                instance->step(Dt);
                events[i] = instance->take();
                for (const auto& event : events[i]) {
                    if (event.kind == animation::EventKind::Marker) ++markers;
                    if (event.kind == animation::EventKind::End) {
                        ++ends;
                        check(instance->setWeight("braco", 0.f), "não encerrou aceno");
                    }
                }
            }
            const glm::vec3 center{.5f * float(i % 8), 0.f, .5f * float((i / 8) % 8)};
            auto npc = rehearse("npc-" + std::to_string(i), model, center, Posture::Normal, 1.6f + tick * Dt);
            npc.crowd = distance != "budget";
            npc.concealed = distance == "hidden" && !returning;
            if (instance) npc.controller = animation::Playback{instance->sources(), poses, instance->boneLayers()};
            npcs.push_back(std::move(npc));
        }
        glm::vec3 viewer = distance == "near" || returning ? glm::vec3{0.f, 1.6f, 0.f} : glm::vec3{0.f, 1.6f, -40.f};
        BanePose bane{};
        if (distance == "offscreen") {
            bane.visible = false;
            Sights sights;
            sights.eye = viewer;
            sights.forward = returning ? glm::vec3{0.f, 0.f, 1.f} : glm::vec3{0.f, 0.f, -1.f};
            bane.sights = sights;
        }
        for (size_t i = 0; i < stressBodies; ++i) {
            PlacedActor extra;
            extra.id = "extra-" + std::to_string(i);
            extra.modelId = model;
            extra.feet = viewer - glm::vec3{0.f, 1.6f, 0.f};
            npcs.push_back(std::move(extra));
        }
        actors.animate(viewer, Dt, bane, npcs);
    }

    void counts(const std::string& where) const {
        const auto stats = actors.residentPoseStats();
        check(stats.bodies == controllers.size() && stats.omitted == 0 &&
              stats.controlled == (controllers.size() + 1) / 2,
              where + ": população=" + std::to_string(controllers.size()) + " corpos=" +
              std::to_string(stats.bodies) + " omitidos=" + std::to_string(stats.omitted) +
              " controlados=" + std::to_string(stats.controlled));
    }
};

double percentile(const std::vector<double>& samples, double p) {
    return samples[size_t(std::ceil(p * samples.size())) - 1];
}

Json measure(const fs::path& cast, const Rig& rig, const fs::path& folder, std::string distance,
             bool reduce, bool parallel, int population, int frames, int warmup) {
    Context context(cast, rig, folder, population, reduce, parallel);
    for (int tick = 0; tick < warmup; ++tick) {
        context.step(tick, false, distance);
        context.counts("aquecimento " + distance);
    }
    std::vector<double> samples;
    samples.reserve(frames);
    std::vector<ResidentPoseStats> statistics;
    statistics.reserve(frames);
    size_t evaluations = 0, reused = 0, ik = 0, bodies = 0, workers = 0;
    const auto cpuStart = std::clock();
    for (int tick = 0; tick < frames; ++tick) {
        const auto start = std::chrono::steady_clock::now();
        context.step(tick + warmup, tick % 90 == 0, distance);
        const auto end = std::chrono::steady_clock::now();
        samples.push_back(std::chrono::duration<double, std::milli>(end - start).count());
        statistics.push_back(context.actors.residentPoseStats());
    }
    const double cpu = 1000. * double(std::clock() - cpuStart) / CLOCKS_PER_SEC;
    for (size_t tick = 0; tick < statistics.size(); ++tick) {
        const auto& stats = statistics[tick];
        check(stats.bodies == size_t(population) && stats.omitted == 0 && stats.controlled == size_t((population + 1) / 2),
              distance + " quadro " + std::to_string(tick) + ": população=" + std::to_string(population) +
              " corpos=" + std::to_string(stats.bodies) + " omitidos=" + std::to_string(stats.omitted) +
              " controlados=" + std::to_string(stats.controlled));
        evaluations += stats.evaluated; reused += stats.reused; ik += stats.ik; bodies += stats.bodies;
        workers = std::max(workers, stats.workers);
    }
    rusage usage{};
    check(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage falhou");
    std::sort(samples.begin(), samples.end());
    return {{"ok", true}, {"distance", distance}, {"reduce", reduce}, {"parallel", parallel},
        {"population", population}, {"controlled", (population + 1) / 2}, {"uncontrolled", population / 2},
        {"evaluations", evaluations}, {"reused", reused}, {"ik_evaluations", ik}, {"bodies", bodies},
        {"workers_max", workers}, {"markers", context.markers}, {"ends", context.ends},
        {"cpu_ms", cpu / frames}, {"cpu_total_ms", cpu},
        {"p50_ms", percentile(samples, .5)}, {"p95_ms", percentile(samples, .95)},
        {"p99_ms", percentile(samples, .99)}, {"max_ms", samples.back()},
        {"rss_mib", double(usage.ru_maxrss) / 1024.}};
}

void sameVisual(const Context& a, const Context& b, const std::string& where) {
    const auto pa = a.actors.palette(), pb = b.actors.palette();
    check(pa.size() == pb.size(), where + ": tamanhos de paleta divergentes");
    for (size_t i = 0; i < pa.size(); ++i)
        for (int c = 0; c < 3; ++c) for (int r = 0; r < 4; ++r)
            check(std::abs(pa[i][c][r] - pb[i][c][r]) <= 1.e-6f, where + ": paleta divergente");
    const auto ia = a.actors.indices(), ib = b.actors.indices();
    check(ia.size() == ib.size() && std::equal(ia.begin(), ia.end(), ib.begin()), where + ": índices divergentes");
    const auto ba = a.actors.bodies(), bb = b.actors.bodies();
    check(ba.size() == bb.size(), where + ": corpos visuais divergentes");
    for (size_t i = 0; i < ba.size(); ++i) {
        const auto& x = ba[i]; const auto& y = bb[i];
        const auto& d = x.deformation; const auto& e = y.deformation;
        check(x.bands == y.bands && x.unseen == y.unseen && x.own == y.own &&
              x.bounds.center == y.bounds.center && x.bounds.half == y.bounds.half &&
              d.source == e.source && d.count == e.count && d.target == e.target && d.palette == e.palette &&
              d.origin == e.origin && d.collapse == e.collapse && d.gaze == e.gaze && d.morphs == e.morphs &&
              d.expression == e.expression && d.sway == e.sway && d.surface == e.surface,
              where + ": campos de corpo visual divergentes " + std::to_string(i));
    }
}

float shoulderAngle(const ragdoll::Figure& a, const ragdoll::Figure& b, uint32_t joint) {
    const auto parent = a.rig->parents[joint];
    const auto x = glm::conjugate(a.world[parent].rotation) * a.world[joint].rotation;
    const auto y = glm::conjugate(b.world[parent].rotation) * b.world[joint].rotation;
    return 2.f * std::acos(std::clamp(std::abs(glm::dot(x, y)), 0.f, 1.f));
}

Json verify(const fs::path& cast, const Rig& rig, const fs::path& folder, int population) {
    Json cases = Json::array();
    for (const std::string distance : {"near", "far", "hidden", "offscreen"}) {
        Context base(cast, rig, folder, population, false, false);
        Context serial(cast, rig, folder, population, true, false);
        Context parallel(cast, rig, folder, population, true, true);
        Context control(cast, rig, folder, population, false, false);
        for (auto& instance : control.controllers) instance.reset();
        size_t baseEval = 0, reducedEval = 0, baseIk = 0, reducedIk = 0, reuse = 0;
        std::vector<glm::vec3> initial(population);
        std::vector<int> markerCounts(population), endCounts(population);
        for (int tick = 0; tick < 48; ++tick) {
            const bool returning = (distance == "hidden" || distance == "offscreen") && tick >= 14;
            const std::string where = distance + " quadro " + std::to_string(tick);
            base.step(tick, tick == 0, distance, returning);
            serial.step(tick, tick == 0, distance, returning);
            parallel.step(tick, tick == 0, distance, returning);
            control.step(tick, false, distance, returning);
            base.counts(where); serial.counts(where); parallel.counts(where);
            const auto bs = base.actors.residentPoseStats(), rs = serial.actors.residentPoseStats();
            baseEval += bs.evaluated; reducedEval += rs.evaluated; baseIk += bs.ik; reducedIk += rs.ik;
            if (!returning) reuse += rs.reused;
            sameVisual(serial, parallel, where);
            if (distance == "near") sameVisual(base, serial, where);
            if (distance == "hidden" && !returning)
                for (const auto& body : serial.actors.bodies())
                    check(body.bands == std::array<uint32_t, 3>{}, where + ": corpo oculto com bandas");
            for (int i = 0; i < population; ++i) {
                const std::string id = "npc-" + std::to_string(i);
                const std::string label = where + " id " + id;
                const auto describe = [](const auto& events) {
                    Json result = Json::array();
                    for (const auto& event : events) result.push_back(animation::describe(event));
                    return result;
                };
                check(describe(base.events[i]) == describe(serial.events[i]) &&
                      describe(serial.events[i]) == describe(parallel.events[i]), label + ": eventos divergentes");
                for (const auto& event : base.events[i]) {
                    check(event.execution != 0, label + ": fato sem execução");
                    if (event.kind == animation::EventKind::Marker) {
                        check(event.marker == "alto" && markerCounts[i]++ == 0 && endCounts[i] == 0,
                              label + ": marcador inesperado ou fora de ordem");
                    } else if (event.kind == animation::EventKind::End) {
                        check(markerCounts[i] == 1 && endCounts[i]++ == 0,
                              label + ": fim inesperado ou fora de ordem");
                    } else {
                        check(false, label + ": interrupção inesperada");
                    }
                }
                if (base.controllers[i]) {
                    check(base.controllers[i]->state() == serial.controllers[i]->state() &&
                          base.controllers[i]->state() == parallel.controllers[i]->state() &&
                          base.controllers[i]->save() == serial.controllers[i]->save() &&
                          base.controllers[i]->save() == parallel.controllers[i]->save(), label + ": relógios divergentes");
                }
                const auto a = base.actors.motionDebug(id), b = serial.actors.motionDebug(id), c = parallel.actors.motionDebug(id);
                check(a && b && c, label + ": telemetria ausente");
                if (tick == 0) initial[i] = a->feet;
                check(glm::length(glm::vec2{a->feet.x - b->feet.x, a->feet.z - b->feet.z}) <= .001f &&
                      glm::length(glm::vec2{a->feet.x - c->feet.x, a->feet.z - c->feet.z}) <= .001f,
                      label + ": trajetória divergente");
                const auto sameTrace = [](const MotionDebug& x, const MotionDebug& y) {
                    return x.style == y.style && x.clip == y.clip && x.frame == y.frame && x.mirrored == y.mirrored &&
                           x.jumped == y.jumped && x.gait == y.gait && x.gaits == y.gaits;
                };
                check(sameTrace(*b, *c), label + ": traço serial/paralelo divergente");
                if (!a->style.empty() && !b->style.empty()) check(sameTrace(*a, *b), label + ": traço Roam divergente");
                check(b->footIk == c->footIk && b->poseEvaluated == c->poseEvaluated &&
                      b->sink == c->sink && b->footContact == c->footContact, label + ": apoio divergente");
                if (distance == "near")
                    check(a->footIk == b->footIk && a->poseEvaluated == b->poseEvaluated &&
                          a->sink == b->sink && a->footContact == b->footContact, label + ": apoio próximo divergente");
                if (returning && tick == 14) {
                    auto af = base.actors.figure(id), bf = serial.actors.figure(id), cf = parallel.actors.figure(id);
                    check(a->poseEvaluated && b->poseEvaluated && c->poseEvaluated && af && bf && cf &&
                          base.actors.palms(id) && serial.actors.palms(id) && parallel.actors.palms(id),
                          label + ": retorno sem pose ou mãos no primeiro quadro");
                    if (i % 2 == 0) {
                        auto reference = control.actors.figure(id);
                        check(bool(reference) && shoulderAngle(*af, *reference, rig.shoulder) > .10f &&
                              shoulderAngle(*bf, *reference, rig.shoulder) > .10f &&
                              shoulderAngle(*cf, *reference, rig.shoulder) > .10f,
                              label + ": aceno não visível no retorno");
                    }
                }
                if (tick == 13 && (distance == "hidden" || distance == "offscreen"))
                    check(glm::length(glm::vec2{a->feet.x - initial[i].x, a->feet.z - initial[i].z}) > .001f,
                          label + ": trajetória oculta não avançou");
            }
        }
        const size_t expected = (population + 1) / 2;
        for (int i = 0; i < population; ++i)
            check(markerCounts[i] == (i % 2 == 0) && endCounts[i] == (i % 2 == 0),
                  distance + " id npc-" + std::to_string(i) + ": contagem individual de fatos divergente");
        check(base.markers == expected && base.ends == expected && serial.markers == expected && serial.ends == expected &&
              parallel.markers == expected && parallel.ends == expected, distance + ": contagem absoluta de fatos divergente");
        if (distance != "near") check(reuse > 0, distance + ": nenhum reuso observado");
        if (distance == "far") check(reducedEval < baseEval && reducedIk < baseIk, distance + ": redução não diminuiu poses e IK");
        cases.push_back({{"distance", distance}, {"markers", expected}, {"ends", expected}, {"reused", reuse},
                         {"baseline_evaluations", baseEval}, {"reduced_evaluations", reducedEval},
                         {"baseline_ik", baseIk}, {"reduced_ik", reducedIk}});
    }
    Context base(cast, rig, folder, 2, false, false);
    Context subject(cast, rig, folder, 2, true, true);
    size_t stressBodies = 0, omitted = 0;
    const auto describe = [](const auto& events) {
        Json result = Json::array();
        for (const auto& event : events) result.push_back(animation::describe(event));
        return result;
    };
    for (int tick = 0; tick < 30; ++tick) {
        const std::string where = "budget quadro " + std::to_string(tick);
        base.step(tick, tick == 0, "budget");
        subject.step(tick, tick == 0, "budget", false, tick == 7 ? stressBodies : 0);
        if (tick == 0) {
            const auto bodies = subject.actors.bodies();
            check(!bodies.empty() && !subject.actors.palette().empty(), where + ": malha ou paleta ausente");
            const auto& body = bodies.front();
            const auto n = body.deformation.count;
            check(n > 0, where + ": corpo sem vértices");
            stressBodies = subject.actors.maxVertices() / n + 1;
        }
        check(bool(base.actors.figure("npc-0")), where + ": figura da referência ausente");
        check(describe(base.events[0]) == describe(subject.events[0]), where + ": eventos divergentes");
        check(base.controllers[0]->save() == subject.controllers[0]->save(), where + ": relógios divergentes");
        if (tick == 7) {
            omitted = subject.actors.residentPoseStats().omitted;
            check(omitted > 0 && !subject.actors.figure("npc-0"), where + ": corpo não omitido pelo orçamento");
            check(subject.events[0].size() == 1 &&
                  subject.events[0][0].kind == animation::EventKind::Marker &&
                  subject.events[0][0].marker == "alto" && subject.events[0][0].execution != 0,
                  where + ": marcador ausente ou inesperado");
        }
        if (tick == 8) {
            const auto debug = subject.actors.motionDebug("npc-0");
            const auto figure = subject.actors.figure("npc-0");
            check(debug && debug->poseEvaluated && figure && subject.actors.palms("npc-0"),
                  where + ": retorno sem pose ou mãos");
            check(shoulderAngle(*figure, rig.neutral, rig.shoulder) > .10f, where + ": aceno ausente no retorno");
            for (const auto& event : subject.events[0])
                check(event.kind != animation::EventKind::Marker, where + ": marcador repetido");
        }
    }
    check(base.markers == 1 && base.ends == 1 && subject.markers == 1 && subject.ends == 1,
          "budget: contagem de fatos divergente");
    return {{"ok", true}, {"equivalence", true}, {"reentry", true}, {"population", population}, {"cases", cases},
            {"budget", {{"marker_tick", 7}, {"recovery_tick", 8}, {"omitted", omitted}}}};
}

int integer(const char* value) {
    std::string text(value);
    size_t used = 0;
    const int result = std::stoi(text, &used);
    check(used == text.size(), "argumento inteiro inválido: " + text);
    return result;
}
}

int main(int argc, char** argv) {
    try {
        check(argc == 5 || argc == 9, "uso: sonda ELENCO PASTA verify POPULATION ou ELENCO PASTA DISTANCE REDUCE PARALLEL POPULATION FRAMES WARMUP");
        const bool proof = argc == 5;
        check(!proof || std::string_view(argv[3]) == "verify", "modo inválido");
        const int population = integer(argv[proof ? 4 : 6]);
        check(population >= 2 && population <= 64, "population deve estar entre 2 e 64");
        int frames = 0, warmup = 0, reduce = 0, parallel = 0;
        std::string distance;
        if (!proof) {
            distance = argv[3]; reduce = integer(argv[4]); parallel = integer(argv[5]);
            frames = integer(argv[7]); warmup = integer(argv[8]);
            check((distance == "near" || distance == "far" || distance == "hidden") &&
                  (reduce == 0 || reduce == 1) && (parallel == 0 || parallel == 1) && frames >= 1 && warmup >= 0,
                  "argumentos de medição inválidos");
        }
        Actors cast(argv[1]);
        const Rig rig = choose(cast);
        const fs::path folder = fs::path(argv[2]) / ("animation-" + std::to_string(getpid()));
        package(folder, rig);
        const auto result = proof ? verify(argv[1], rig, folder, population) :
            measure(argv[1], rig, folder, distance, reduce != 0, parallel != 0, population, frames, warmup);
        std::cout << result.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
