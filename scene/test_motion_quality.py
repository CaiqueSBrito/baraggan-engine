"""Qualidade e regressão do Motion Matching (motion.cpp e actors.cpp): trajetória preditiva, horizonte 0.2/0.4/0.6s,
transição suave de andar, orientation warping, teto de stretch, breakdown de custos, Dead Blending e MotionDebug.

Compila sondas C++ nativas usando a build existente (`probes.py`), sem GPU.
Rodar: `python3 tools/monitor.py run -- python3 -m unittest engine/scene/test_motion_quality.py`.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest

import motion_base as base
import probes
import project

SCENE = Path(__file__).resolve().parent
ENGINE = SCENE.parent
BUILD = ENGINE / 'build'
MESHOPT = BUILD / '_deps/meshoptimizer-build/libmeshoptimizer.a'

CORE_PROBE_SRC = r'''
#include "animation/motion.hpp"

#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace venn::motion;

namespace {
void check(bool ok, const std::string& msg) {
    if (!ok) {
        std::cerr << "FALHOU: " << msg << '\n';
        std::exit(1);
    }
}

bool finiteVec2(glm::vec2 v) {
    return std::isfinite(v.x) && std::isfinite(v.y);
}

bool finiteVec3(glm::vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

void checkTraceInvariants(const Library& lib, const Trace& tr, const std::string& ctx) {
    check(tr.clip < lib.clips().size(), ctx + ": clip fora da faixa");
    const auto& clip = lib.clips()[tr.clip];
    check(tr.frame >= clip.first && tr.frame < clip.first + clip.count, ctx + ": frame fora do clipe");
    check(std::isfinite(tr.rate) && tr.rate > 0.f, ctx + ": rate invalido");
    check(std::isfinite(tr.stretch) && tr.stretch >= 0.49f && tr.stretch <= 1.45f + 1e-4f,
          ctx + ": stretch fora de [0.5, 1.45] (" + std::to_string(tr.stretch) + ")");
    check(std::isfinite(tr.cost) && tr.cost >= 0.f, ctx + ": cost invalido");
    check(std::isfinite(tr.poseCost) && tr.poseCost >= 0.f, ctx + ": poseCost invalido");
    float sumAll = 0.f;
    for (size_t i = 0; i < tr.costs.size(); ++i) {
        check(std::isfinite(tr.costs[i]) && tr.costs[i] >= 0.f, ctx + ": costs[" + std::to_string(i) + "] invalido");
        sumAll += tr.costs[i];
    }
    const float sumPose = tr.costs[0] + tr.costs[1] + tr.costs[2];
    check(std::abs(sumAll - tr.cost) <= 1e-3f * (1.f + tr.cost),
          ctx + ": soma de costs (" + std::to_string(sumAll) + ") != cost (" + std::to_string(tr.cost) + ")");
    check(std::abs(sumPose - tr.poseCost) <= 1e-3f * (1.f + tr.poseCost),
          ctx + ": soma pose (" + std::to_string(sumPose) + ") != poseCost (" + std::to_string(tr.poseCost) + ")");
    for (size_t k = 0; k < 3; ++k) {
        check(finiteVec2(tr.queryPath[k]), ctx + ": queryPath nao finito");
        check(finiteVec2(tr.matchedPath[k]), ctx + ": matchedPath nao finito");
        check(finiteVec2(tr.queryFacing[k]), ctx + ": queryFacing nao finito");
        check(finiteVec2(tr.matchedFacing[k]), ctx + ": matchedFacing nao finito");
    }
}

float yawOfDelta(glm::quat after, glm::quat before) {
    const glm::quat dq = after * glm::inverse(before);
    const glm::vec3 fwd = dq * glm::vec3{0.f, 0.f, 1.f};
    return std::atan2(fwd.x, fwd.z);
}

float signedYawXZ(glm::vec2 after, glm::vec2 before) {
    const float sinA = after.x * before.y - after.y * before.x;
    const float cosA = after.x * before.x + after.y * before.y;
    return std::atan2(sinA, cosA);
}

void testHorizon(const Library& lib, const Profile& profile) {
    constexpr float dt = 1.f / 30.f;
    Mover mover;
    Intent steady{{0.f, 1.0f}, 0.f, Tag::Idle, None};
    mover.advance(lib, profile, steady, 1.f, dt);
    const Trace& tr = mover.trace();
    checkTraceInvariants(lib, tr, "horizon_steady");
    constexpr std::array<float, 3> expectedZ{0.20f, 0.40f, 0.60f};
    for (size_t k = 0; k < 3; ++k) {
        check(std::abs(tr.queryPath[k].x) < 2e-3f, "horizon steady x[" + std::to_string(k) + "]");
        check(std::abs(tr.queryPath[k].y - expectedZ[k]) < 2e-3f,
              "horizon steady z[" + std::to_string(k) + "] = " + std::to_string(tr.queryPath[k].y));
        check(std::abs(tr.queryFacing[k].x) < 2e-3f && std::abs(tr.queryFacing[k].y - 1.f) < 2e-3f,
              "horizon steady facing[" + std::to_string(k) + "]");
    }

    // Curva constante sem wish: direcao futura acompanha 0.2, 0.4, 0.6 s.
    Mover turnMover;
    Intent turning{{0.f, 1.0f}, 0.8f, Tag::Idle, None};
    turnMover.advance(lib, profile, turning, 1.f, dt);
    const Trace& ttr = turnMover.trace();
    checkTraceInvariants(lib, ttr, "horizon_turn");
    for (size_t k = 0; k < 3; ++k) {
        const float a = 0.8f * expectedZ[k];
        check(std::abs(ttr.queryFacing[k].x - std::sin(a)) < 5e-3f &&
              std::abs(ttr.queryFacing[k].y - std::cos(a)) < 5e-3f,
              "horizon turn facing[" + std::to_string(k) + "]");
    }

    // Mola critica em regime constante (wishVelocity == velocity) tambem bate 0.2, 0.4, 0.6 s.
    Mover springSteady;
    Intent wishSame{{0.f, 1.0f}, 0.f, Tag::Idle, None, glm::vec2{0.f, 1.0f}, 0.f, 0.22f};
    springSteady.advance(lib, profile, wishSame, 1.f, dt);
    const Trace& str = springSteady.trace();
    checkTraceInvariants(lib, str, "horizon_spring_steady");
    for (size_t k = 0; k < 3; ++k) {
        check(std::abs(str.queryPath[k].x) < 1e-2f, "spring steady x[" + std::to_string(k) + "]");
        check(std::abs(str.queryPath[k].y - expectedZ[k]) < 2e-2f,
              "spring steady z[" + std::to_string(k) + "] = " + std::to_string(str.queryPath[k].y));
    }
}

void testPredictiveTrajectory(const Library& lib, const Profile& profile) {
    constexpr float dt = 1.f / 30.f;
    Mover predictive, reactive;
    Intent idle{{0.f, 0.f}, 0.f, Tag::Idle, None};
    for (int i = 0; i < 15; ++i) {
        predictive.advance(lib, profile, idle, 1.f, dt);
        reactive.advance(lib, profile, idle, 1.f, dt);
    }

    // Arrancada de parado (velocity = 0) com wishVelocity = (0, 1.5).
    int predMovingFrame = -1, reactMovingFrame = -1;
    auto isMovingFrame = [&](const Trace& tr) {
        return lib.gait(tr.frame) > 0 || lib.pace(tr.frame) > 0.25f || tr.matchedPath[2].y > 0.25f;
    };

    for (int step = 0; step < 40; ++step) {
        const float v = std::min(1.5f, float(step) * 0.04f); // 1.2 m/s^2 a 30 Hz.
        Intent pIntent{{0.f, v}, 0.f, Tag::Idle, None, glm::vec2{0.f, 1.5f}, std::nullopt, 0.22f};
        Intent rIntent{{0.f, v}, 0.f, Tag::Idle, None};
        predictive.advance(lib, profile, pIntent, 1.f, dt);
        reactive.advance(lib, profile, rIntent, 1.f, dt);
        const Trace& ptr = predictive.trace();
        const Trace& rtr = reactive.trace();
        checkTraceInvariants(lib, ptr, "predictive_" + std::to_string(step));
        checkTraceInvariants(lib, rtr, "reactive_" + std::to_string(step));

        if (step == 0) {
            check(ptr.queryPath[2].y > 0.3f,
                  "wishVelocity arrancada queryPath[2].y = " + std::to_string(ptr.queryPath[2].y) + " <= 0.3");
            check(ptr.queryPath[0].y > 0.f && ptr.queryPath[1].y > ptr.queryPath[0].y &&
                  ptr.queryPath[2].y > ptr.queryPath[1].y,
                  "queryPath nao cresce monotonicamente na arrancada");
            check(rtr.queryPath[2].y < 0.05f,
                  "modo reativo com velocity=0 deveria ter queryPath[2].y ~ 0");
        }
        if (predMovingFrame < 0 && isMovingFrame(ptr)) predMovingFrame = step;
        if (reactMovingFrame < 0 && isMovingFrame(rtr)) reactMovingFrame = step;
    }
    check(predMovingFrame >= 0, "modo preditivo nunca entrou em movimento");
    check(reactMovingFrame >= 0, "modo reativo nunca entrou em movimento");
    check(predMovingFrame < reactMovingFrame,
          "modo preditivo (" + std::to_string(predMovingFrame) +
          ") nao antecipou movimento frente ao reativo (" + std::to_string(reactMovingFrame) + ")");
}

void testSmoothGaitTransitions(const Library& lib, const Profile& profile) {
    constexpr float dt = 1.f / 30.f;

    // Limiar Idle <-> Walk.
    {
        Mover mover;
        Intent idle{{0.f, 0.f}, 0.f, Tag::Idle, None};
        for (int i = 0; i < 10; ++i) mover.advance(lib, profile, idle, 1.f, dt);

        Intent nearWalk{{0.f, profile.walk * 1.05f}, 0.f, Tag::Idle, None};
        mover.advance(lib, profile, nearWalk, 1.f, dt);
        check(mover.trace().gaits == 3u,
              "perto do limiar walk esperado gaits=3, obtido " + std::to_string(mover.trace().gaits));

        Mover wishWalkMover;
        for (int i = 0; i < 10; ++i) wishWalkMover.advance(lib, profile, idle, 1.f, dt);
        Intent wishWalk{{0.f, 0.f}, 0.f, Tag::Idle, None, glm::vec2{0.f, profile.walk * 3.f}, std::nullopt, 0.22f};
        wishWalkMover.advance(lib, profile, wishWalk, 1.f, dt);
        check(wishWalkMover.trace().gaits == 3u,
              "wishVelocity cruzando walk esperado gaits=3, obtido " + std::to_string(wishWalkMover.trace().gaits));
    }

    // Limiar Walk <-> Run.
    {
        Mover mover;
        const float midWalk = 0.5f * (profile.walk + profile.run);
        Intent walk{{0.f, midWalk}, 0.f, Tag::Idle, None};
        for (int i = 0; i < 10; ++i) mover.advance(lib, profile, walk, 1.f, dt);

        Intent nearRun{{0.f, profile.run * 0.98f}, 0.f, Tag::Idle, None};
        mover.advance(lib, profile, nearRun, 1.f, dt);
        check(mover.trace().gaits == 6u,
              "perto do limiar run esperado gaits=6, obtido " + std::to_string(mover.trace().gaits));

        Mover wishRunMover;
        for (int i = 0; i < 10; ++i) wishRunMover.advance(lib, profile, walk, 1.f, dt);
        Intent wishRun{{0.f, midWalk}, 0.f, Tag::Idle, None, glm::vec2{0.f, profile.run * 1.3f}, std::nullopt, 0.22f};
        wishRunMover.advance(lib, profile, wishRun, 1.f, dt);
        check(wishRunMover.trace().gaits == 6u,
              "wishVelocity cruzando run esperado gaits=6, obtido " + std::to_string(wishRunMover.trace().gaits));
    }
}

void testStretchAndOrientationWarping(const Library& lib, const Profile& profile) {
    constexpr float dt = 1.f / 30.f;

    // 1. Teto de stretch <= 1.45f mesmo sob velocidade extrema.
    {
        Mover mover;
        for (int i = 0; i < 90; ++i) {
            Intent sprint{{0.f, 6.0f}, 0.f, Tag::Idle, None, glm::vec2{0.f, 6.0f}, std::nullopt, 0.22f};
            mover.advance(lib, profile, sprint, 1.f, dt);
            check(std::isfinite(mover.stretch()) && mover.stretch() <= 1.45f + 1e-4f,
                  "stretch passou de 1.45: " + std::to_string(mover.stretch()));
            check(std::abs(mover.trace().stretch - mover.stretch()) < 1e-5f, "trace().stretch diverge de mover.stretch()");
        }
        for (int i = 0; i < 90; ++i) {
            Intent slow{{0.f, 0.1f}, 0.f, Tag::Idle, None};
            mover.advance(lib, profile, slow, 1.f, dt);
            check(std::isfinite(mover.stretch()) && mover.stretch() >= 0.49f && mover.stretch() <= 1.45f + 1e-4f,
                  "stretch fora de [0.5, 1.45] lento: " + std::to_string(mover.stretch()));
        }
    }

    // 2. Orientation Warping em Mapping::apply com esqueleto identidade (1:1 com a base).
    std::vector<Bind> binds(Joints);
    std::vector<int32_t> parents(lib.parents().begin(), lib.parents().end());
    std::vector<uint32_t> order(Joints);
    std::vector<glm::quat> rest(Joints, glm::quat{1.f, 0.f, 0.f, 0.f});
    for (uint32_t j = 0; j < Joints; ++j) {
        binds[j] = {j, glm::quat{1.f, 0.f, 0.f, 0.f}};
        order[j] = j;
    }
    Mapping mapping(lib, std::move(binds), std::move(parents), std::move(order), std::move(rest), lib.build());

    // Escolhe um quadro de caminhada com boa separacao horizontal entre tornozelos.
    uint32_t bestClip = None;
    float bestTime = 0.f, bestSpan = 0.f;
    Pose bestPose{};
    glm::vec3 bestHips{};
    for (uint32_t c : profile.clips[size_t(Tag::Walk)]) {
        const auto& clip = lib.clips()[c];
        for (uint32_t f = clip.first; f < lib.end(c); f += 3) {
            if (lib.gait(f) != 1) continue;
            Pose p{};
            glm::vec3 h{};
            lib.sample(c, float(f), false, p, h);
            std::array<glm::quat, Joints> turned;
            std::array<glm::vec3, Joints> at;
            turned[Hips] = p[Hips];
            at[Hips] = h;
            for (uint32_t j = 1; j < Joints; ++j) {
                const uint32_t up = uint32_t(lib.parents()[j]);
                turned[j] = turned[up] * p[j];
                at[j] = at[up] + turned[up] * lib.offsets()[j];
            }
            const float span = glm::length(glm::vec2{at[LeftAnkle].x - at[RightAnkle].x,
                                                     at[LeftAnkle].z - at[RightAnkle].z});
            if (span > bestSpan) {
                bestSpan = span;
                bestClip = c;
                bestTime = float(f);
                bestPose = p;
                bestHips = h;
            }
        }
        if (bestSpan > 0.35f) break;
    }
    check(bestClip != None && bestSpan > 0.15f, "nao encontrou quadro de caminhada para testar warping");
    (void)bestTime;

    // FK de referencia sem warp.
    std::array<glm::quat, Joints> refTurned;
    refTurned[Hips] = bestPose[Hips];
    for (uint32_t j = 1; j < Joints; ++j)
        refTurned[j] = refTurned[uint32_t(lib.parents()[j])] * bestPose[j];

    // Heading reto {0, 1}: nao distorce.
    std::array<glm::quat, Joints> worldStraight{};
    const auto targetStraight = mapping.apply(lib, bestPose, bestHips, 1.f, {0.f, 1.f}, worldStraight);
    check(finiteVec3(targetStraight.hips) && finiteVec3(targetStraight.ankles[0]) && finiteVec3(targetStraight.ankles[1]),
          "targetStraight nao finito");
    check(std::abs(glm::dot(worldStraight[Hips], refTurned[Hips])) > 0.9999f, "heading (0,1) distorceu Hips");
    check(std::abs(glm::dot(worldStraight[Head], refTurned[Head])) > 0.9999f, "heading (0,1) distorceu Head");
    check(glm::distance(targetStraight.hips, bestHips) < 1e-4f, "heading (0,1) distorceu target.hips");

    // Heading diagonal esquerda normalize({0.5, 0.866}) (~+30 graus em torno de +Y).
    const glm::vec2 diagLeft = glm::normalize(glm::vec2{0.5f, 0.8660254f});
    std::array<glm::quat, Joints> worldDiag{};
    const auto targetDiag = mapping.apply(lib, bestPose, bestHips, 1.f, diagLeft, worldDiag);
    check(finiteVec3(targetDiag.hips) && finiteVec3(targetDiag.ankles[0]) && finiteVec3(targetDiag.ankles[1]),
          "targetDiag nao finito");

    const float hipsYaw = yawOfDelta(worldDiag[Hips], worldStraight[Hips]);
    const float headYaw = yawOfDelta(worldDiag[Head], worldStraight[Head]);
    const glm::vec2 straightSpan{targetStraight.ankles[0].x - targetStraight.ankles[1].x,
                                 targetStraight.ankles[0].z - targetStraight.ankles[1].z};
    const glm::vec2 diagSpan{targetDiag.ankles[0].x - targetDiag.ankles[1].x,
                             targetDiag.ankles[0].z - targetDiag.ankles[1].z};
    const float ankleYaw = signedYawXZ(diagSpan, straightSpan);

    check(hipsYaw > 0.15f && hipsYaw < 0.65f,
          "hipsYaw diagonal inesperado: " + std::to_string(hipsYaw));
    check(ankleYaw > 0.15f && ankleYaw < 0.65f,
          "ankleYaw diagonal inesperado: " + std::to_string(ankleYaw));
    check(std::abs(headYaw) < 0.15f && std::abs(headYaw) < std::abs(hipsYaw) * 0.5f,
          "cabeca nao compensou warp: headYaw=" + std::to_string(headYaw) + ", hipsYaw=" + std::to_string(hipsYaw));

    // Heading diagonal direita: sinal oposto no quadril, cabeca compensada.
    const glm::vec2 diagRight = glm::normalize(glm::vec2{-0.5f, 0.8660254f});
    std::array<glm::quat, Joints> worldRight{};
    mapping.apply(lib, bestPose, bestHips, 1.f, diagRight, worldRight);
    const float rightHipsYaw = yawOfDelta(worldRight[Hips], worldStraight[Hips]);
    const float rightHeadYaw = yawOfDelta(worldRight[Head], worldStraight[Head]);
    check(rightHipsYaw < -0.15f && rightHipsYaw > -0.65f,
          "hipsYaw diagonal direita inesperado: " + std::to_string(rightHipsYaw));
    check(std::abs(rightHeadYaw) < 0.15f, "cabeca diagonal direita nao compensou");

    // Heading para tras {0, -1}: nao torce o quadril em 180 graus.
    std::array<glm::quat, Joints> worldBack{};
    mapping.apply(lib, bestPose, bestHips, 1.f, {0.f, -1.f}, worldBack);
    const float backHipsYaw = yawOfDelta(worldBack[Hips], worldStraight[Hips]);
    check(std::abs(backHipsYaw) < 0.65f,
          "heading (0,-1) torceu demais o quadril: " + std::to_string(backHipsYaw));

    // Stretch > 1.15 abaixa levemente o quadril sem explodir.
    std::array<glm::quat, Joints> worldStretched{};
    const auto targetStretched = mapping.apply(lib, bestPose, bestHips, 1.40f, {0.f, 1.f}, worldStretched);
    check(targetStretched.hips.y < targetStraight.hips.y &&
          (targetStraight.hips.y - targetStretched.hips.y) < 0.2f,
          "stretch 1.40 nao abaixou suavemente hips.y");
}

void testCostBreakdownSequence(const Library& lib, const Profile& profile) {
    constexpr float dt = 1.f / 30.f;
    Mover mover;
    const std::array<Intent, 6> phases{{
        {{0.f, 0.f}, 0.f, Tag::Idle, None, glm::vec2{0.f, 1.2f}, std::nullopt, 0.22f},
        {{0.4f, 1.1f}, 0.7f, Tag::Idle, None, glm::vec2{0.5f, 1.2f}, 0.7f, 0.22f},
        {{-0.6f, 0.8f}, -0.9f, Tag::Idle, None, glm::vec2{-0.6f, 0.8f}, -0.9f, 0.22f},
        {{0.f, 2.4f}, 0.f, Tag::Idle, None, glm::vec2{0.f, 2.5f}, 0.f, 0.22f},
        {{0.f, -0.9f}, 0.3f, Tag::Idle, None, glm::vec2{0.f, -0.9f}, 0.3f, 0.22f},
        {{0.f, 0.f}, 0.f, Tag::Idle, None, glm::vec2{0.f, 0.f}, 0.f, 0.22f},
    }};
    int jumps = 0;
    for (size_t p = 0; p < phases.size(); ++p) {
        for (int i = 0; i < 15; ++i) {
            if (mover.advance(lib, profile, phases[p], 1.f, dt)) ++jumps;
            checkTraceInvariants(lib, mover.trace(), "seq_" + std::to_string(p) + "_" + std::to_string(i));
        }
    }
    check(jumps >= 2, "sequencia de teste deveria provocar ao menos 2 saltos");
}
}

int main(int argc, char** argv) {
    check(argc == 2, "argc == 2");
    Library lib(argv[1]);
    Profiles profiles(lib);
    const Profile& profile = profiles.find("", "");

    testHorizon(lib, profile);
    testPredictiveTrajectory(lib, profile);
    testSmoothGaitTransitions(lib, profile);
    testStretchAndOrientationWarping(lib, profile);
    testCostBreakdownSequence(lib, profile);

    std::cout << "OK\n";
    return 0;
}
'''

ACTORS_PROBE_SRC = r'''
#include "actors/actors.hpp"
#include "physics/ragdoll.hpp"

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace venn::ragdoll {
std::span<const Pose> Falls::pose(std::string_view) const { return {}; }
}

using namespace venn;

namespace {
void check(bool ok, const std::string& msg) {
    if (!ok) {
        std::cerr << "FALHOU: " << msg << '\n';
        std::exit(1);
    }
}

bool finiteVec2(glm::vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
bool finiteVec3(glm::vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finiteQuat(glm::quat q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

void checkPaletteFinite(const Actors& actors, const std::string& ctx) {
    for (const auto& m : actors.palette()) {
        for (int c = 0; c < 3; ++c) {
            for (int r = 0; r < 4; ++r) {
                const float v = m[c][r];
                check(std::isfinite(v) && std::abs(v) < 1e4f, ctx + ": paleta com NaN/Inf/explosao");
            }
        }
    }
}

void checkDebugInvariants(const MotionDebug& dbg, const std::string& ctx) {
    check(finiteVec3(dbg.feet) && std::isfinite(dbg.yaw), ctx + ": feet/yaw invalidos");
    check(std::isfinite(dbg.rate) && dbg.rate > 0.f, ctx + ": rate invalido");
    check(std::isfinite(dbg.stretch) && dbg.stretch >= 0.49f && dbg.stretch <= 1.45f + 1e-4f,
          ctx + ": stretch fora de [0.5, 1.45] (" + std::to_string(dbg.stretch) + ")");
    check(std::isfinite(dbg.cost) && dbg.cost >= 0.f, ctx + ": cost invalido");
    check(std::isfinite(dbg.poseCost) && dbg.poseCost >= 0.f, ctx + ": poseCost invalido");
    float sumAll = 0.f;
    for (float c : dbg.costs) {
        check(std::isfinite(c) && c >= 0.f, ctx + ": custo parcial invalido");
        sumAll += c;
    }
    const float sumPose = dbg.costs[0] + dbg.costs[1] + dbg.costs[2];
    check(std::abs(sumAll - dbg.cost) <= 1e-3f * (1.f + dbg.cost), ctx + ": soma costs != cost");
    check(std::abs(sumPose - dbg.poseCost) <= 1e-3f * (1.f + dbg.poseCost), ctx + ": soma pose != poseCost");
    for (size_t k = 0; k < 3; ++k) {
        check(finiteVec2(dbg.queryPath[k]) && finiteVec2(dbg.matchedPath[k]), ctx + ": path nao finito");
        check(finiteVec2(dbg.queryFacing[k]) && finiteVec2(dbg.matchedFacing[k]), ctx + ": facing nao finito");
    }
}
}

int main(int argc, char** argv) {
    check(argc == 3, "argc == 3");
    Actors actors(argv[1]);
    const auto before = actors.usage();
    actors.includeSpecies(argv[2]);
    actors.includeSpecies(argv[2]);
    check(actors.usage().catalog == before.catalog + 1 && actors.usage().loaded == before.loaded,
          "registrar especie repetida abriu o modelo ou duplicou o catalogo");
    actors.partBounds("probe-species");
    check(actors.usage().loaded == before.loaded + 1 && actors.takeTrouble().empty(),
          "primeira consulta nao ativou a especie");
    const auto chars = actors.characters();
    check(!chars.empty(), "pacote de elenco sem personagens");
    const std::string modelId = chars[0].id;

    // 1. Dead Blending + Actors::motionDebug em saltos sucessivos (reversoes bruscas + ensaio).
    constexpr float dt = 1.f / 60.f;
    BanePose hiddenBane{};
    hiddenBane.visible = false;

    PlacedActor actor;
    actor.id = "probe-actor";
    actor.modelId = modelId;
    actor.feet = {0.f, 0.f, 0.f};
    actor.yaw = 0.f;
    actor.motion = ResidentMotion::Auto;

    const std::array<glm::vec2, 6> wishes{{
        {0.f, 0.f}, {0.f, 1.6f}, {0.f, -1.6f}, {2.4f, 0.f}, {0.f, 2.8f}, {0.f, 0.f},
    }};
    std::vector<ragdoll::Pose> prevWorld;
    int jumps = 0;
    int debugFrames = 0;

    for (size_t p = 0; p < wishes.size(); ++p) {
        const glm::vec2 targetVel = wishes[p];
        for (int i = 0; i < 24; ++i) {
            const float alpha = std::min(1.f, float(i + 1) / 8.f);
            const glm::vec2 prevVel = p > 0 ? wishes[p - 1] : glm::vec2{0.f};
            const glm::vec2 curVel = glm::mix(prevVel, targetVel, alpha);
            actor.feet.x += curVel.x * dt;
            actor.feet.z += curVel.y * dt;
            // O corpo vira depressa, mas não de uma vez: o jogo também limita a taxa (navigation::turn).
            if (glm::length(curVel) > 0.2f) {
                const float delta = std::remainder(std::atan2(curVel.x, curVel.y) - actor.yaw, 6.28318531f);
                actor.yaw += std::clamp(delta, -12.f * dt, 12.f * dt);
            }
            actor.wishVelocity = targetVel;

            std::array<PlacedActor, 1> list{actor};
            actors.animate(actor.feet + glm::vec3{0.f, 1.6f, -3.f}, dt, hiddenBane, list);
            const std::string ctx = "deadblend_" + std::to_string(p) + "_" + std::to_string(i);
            checkPaletteFinite(actors, ctx);

            if (const auto dbg = actors.motionDebug(actor.id)) {
                ++debugFrames;
                checkDebugInvariants(*dbg, ctx);
                check(!dbg->style.empty(), ctx + ": style vazio em Roam");
                if (dbg->jumped) ++jumps;
            }

            if (const auto fig = actors.figure(actor.id)) {
                check(!fig->world.empty(), ctx + ": figure sem juntas");
                for (size_t j = 0; j < fig->world.size(); ++j) {
                    const auto& w = fig->world[j];
                    check(finiteVec3(w.origin) && finiteQuat(w.rotation), ctx + ": junta NaN/Inf");
                    check(std::abs(glm::length(w.rotation) - 1.f) < 2e-2f, ctx + ": quat nao unitario");
                    check(glm::distance(w.origin, actor.feet) < 3.5f,
                          ctx + ": overshoot/explosao na junta " + std::to_string(j));
                    if (!prevWorld.empty() && prevWorld.size() == fig->world.size()) {
                        check(glm::distance(w.origin, prevWorld[j].origin) < 0.6f,
                              ctx + ": salto brusco/tranco na junta " + std::to_string(j));
                    }
                }
                prevWorld = fig->world;
            }
        }
    }
    check(debugFrames > 60, "motionDebug nao retornou dados suficientes para o ator");
    check(jumps >= 2, "sequencia de reversao provocou poucos saltos (" + std::to_string(jumps) + ")");

    // 2. Circuito rehearse() do editor tambem mantem estavel sem NaN e expoe motionDebug.
    for (int i = 0; i < 120; ++i) {
        const float t = float(i) * (1.f / 30.f);
        PlacedActor r = rehearse("probe-rehearse", modelId, {0.f, 0.f, 0.f}, Posture::Normal, t);
        std::array<PlacedActor, 1> list{r};
        actors.animate({0.f, 1.6f, -3.f}, 1.f / 30.f, hiddenBane, list);
        checkPaletteFinite(actors, "rehearse_" + std::to_string(i));
        if (const auto dbg = actors.motionDebug("probe-rehearse")) {
            checkDebugInvariants(*dbg, "rehearse_" + std::to_string(i));
        }
    }

    // 3. Jogador (BanePose) com wishVelocity expoe motionDebug("") e antecipa a arrancada.
    BanePose player{};
    player.visible = true;
    player.feet = {0.f, 0.f, 0.f};
    player.yaw = 0.f;
    for (int i = 0; i < 20; ++i) {
        actors.animate({0.f, 1.6f, -3.f}, 1.f / 30.f, player, {});
    }
    player.wishVelocity = glm::vec2{0.f, 1.5f}; // mundo XZ: +Z com yaw=0 -> frente do corpo.
    actors.animate({0.f, 1.6f, -3.f}, 1.f / 30.f, player, {});
    checkPaletteFinite(actors, "player_start");
    const auto pdbg = actors.motionDebug("");
    check(pdbg.has_value(), "motionDebug(\"\") ausente para jogador visivel");
    checkDebugInvariants(*pdbg, "player_start");
    check(pdbg->queryPath[2].y > 0.3f,
          "jogador com wishVelocity=(0,1.5) nao antecipou trajetoria: " + std::to_string(pdbg->queryPath[2].y));

    std::cout << "OK\n";
    return 0;
}
'''


def _base_command(env):
    cmd = probes.template('CMakeFiles/vigilia-engine.dir/src/app/main.cpp.o', env)
    cmd = [flag for flag in cmd if flag != '-O3']
    return [*cmd, '-iquote', str(ENGINE / 'src'), '-O1', '-ffunction-sections', '-fdata-sections']


class CoreMotionQualityCase(unittest.TestCase):
    """Testa motion.cpp isoladamente contra o pacote recém-gerado por motion_base.pack."""

    def test_motion_matching_quality_contracts(self):
        with TemporaryDirectory() as folder:
            tmp = Path(folder)
            pkg = tmp / 'movimento.vig'
            base.pack(pkg)
            src = tmp / 'motion_quality_probe.cpp'
            src.write_text(CORE_PROBE_SRC, encoding='utf-8')
            env = probes.environment()
            cmd = _base_command(env)
            objects = probes.compile_all(tmp / 'obj', [(cmd, 'src/animation/motion.cpp'), (cmd, src)], env)
            exe = tmp / 'motion_quality_probe'
            subprocess.run([cmd[0], '-Wl,--gc-sections', *map(str, objects), '-o', str(exe)],
                           cwd=BUILD, env=env, check=True)
            res = subprocess.run([str(exe), str(pkg)], capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
            self.assertEqual(res.stdout.strip(), 'OK')


class RuntimeActorsQualityCase(unittest.TestCase):
    """Testa Dead Blending, wishVelocity no runtime e Actors::motionDebug sem GPU."""

    def test_dead_blending_and_motion_debug(self):
        cast_pkg = project.BUILD / 'elenco.vig'
        if not cast_pkg.is_file():
            self.skipTest(f'{cast_pkg} ausente: gere os pacotes do projeto para testar Actors')
        if not MESHOPT.is_file():
            self.skipTest(f'{MESHOPT} ausente: compile a engine antes de rodar a sonda de Actors')
        with TemporaryDirectory() as folder:
            tmp = Path(folder)
            src = tmp / 'actors_motion_quality_probe.cpp'
            src.write_text(ACTORS_PROBE_SRC, encoding='utf-8')
            env = probes.environment()
            cmd = _base_command(env)
            sources = ('src/actors/actors.cpp', 'src/animation/gesture.cpp', 'src/animation/motion.cpp',
                       'src/animation/state_poses.cpp', src)
            objects = probes.compile_all(tmp / 'obj', [(cmd, s) for s in sources], env)
            exe = tmp / 'actors_motion_quality_probe'
            subprocess.run([cmd[0], '-pthread', '-Wl,--gc-sections', *map(str, objects), str(MESHOPT), '-o', str(exe)],
                           cwd=BUILD, env=env, check=True)
            import actors
            species = tmp / 'probe-species.vig'
            actors.write_package(species, [(actors.KIND_CREATURE, 'probe-species', 'Prova', 2., .2, 0., None, [])], [], [])
            res = subprocess.run([str(exe), str(cast_pkg), str(species)], capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
            self.assertEqual(res.stdout.strip(), 'OK')


if __name__ == '__main__':
    unittest.main()
