#include "hands.hpp"
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace venn {
namespace {
constexpr glm::vec3 up{0,1,0};
constexpr float handReach = .68f;   // alcance do braço a partir do ombro
constexpr float grabReach = .75f;   // até onde a mão procura parede para se apoiar
constexpr float armSpan = .20f;     // do centro do corpo até o ombro
constexpr float maxStep = .5f; // passo máximo do corpo por quadro, em metros
constexpr float workStep = 1.4f; // quem socorre anda até a pessoa, em metros
constexpr float lean = .08f; // quanto o tronco completa, em metros
// Braço, tronco inclinado e passo: até onde a mão alcança o puxador.
constexpr float touchReach = handReach + lean + maxStep;
// Alcance para começar o ato, como antes: 1,94 m do ombro.
constexpr float startReach = 1.94f;
constexpr float fadeRate = 5.f;     // por segundo: o passo some ou volta em cerca de .2 s
constexpr float calmNeed = .30f;    // segundos parado antes de buscar apoio
constexpr float slackMax = .2f;     // segundos em movimento antes de soltar o apoio
constexpr float restTime = .4f; // pausa depois de soltar um apoio
constexpr float workGap = .60f; // distância mínima, na horizontal, entre os pés de quem trabalha e o ponto
constexpr float walkSpeed = 1.5f; // ritmo de quem anda, em m/s: dá o span de Work
constexpr float strideSpeed = 2.25f; // m/s: enquanto há mão em Work, o corpo anda no máximo isso
constexpr float forever = std::numeric_limits<float>::infinity();

glm::vec2 planar(glm::vec3 v) { return {v.x, v.z}; }
glm::vec2 turn2(glm::vec2 v) { return {-v.y, v.x}; }
glm::vec3 lift(glm::vec2 p, float y) { return {p.x, y, p.y}; }
bool allowed(int h, const Able& able) { return h == 0 ? able.left : able.right; }

HandTarget aim(glm::vec3 point, glm::vec3 palm, glm::vec3 fingers, float tip, float open) {
    HandTarget t;
    t.point = point;
    t.palm = palm;
    t.fingers = fingers;
    t.weight = 1;
    t.tip = tip;
    t.open = open;
    return t;
}

// Direção que não zera quando as duas metades se anulam: nesse caso fica com o destino.
glm::vec3 mixDir(glm::vec3 a, glm::vec3 b, float k) {
    const glm::vec3 m = glm::mix(a, b, k);
    return glm::length(m) > 1e-5f ? glm::normalize(m) : b;
}

HandTarget blend(const HandTarget& a, const HandTarget& b, float k) {
    HandTarget t;
    t.point = glm::mix(a.point, b.point, k);
    t.palm = mixDir(a.palm, b.palm, k);
    t.fingers = mixDir(a.fingers, b.fingers, k);
    t.weight = glm::mix(a.weight, b.weight, k);
    t.tip = glm::mix(a.tip, b.tip, k);
    t.open = glm::mix(a.open, b.open, k);
    t.close = glm::mix(a.close, b.close, k);
    return t;
}
} // namespace

void Hands::advance(const Exploration& player, glm::vec3 eye, glm::vec3 forward, const Able& able,
                    std::optional<Grip> work, bool tending, float dt) {
    // Guinada do personagem: a frente horizontal do olho. Sem direção horizontal, mantém a anterior.
    const glm::vec2 flat = planar(forward);
    if (glm::length(flat) > 1e-4f) {
        const float yaw = std::atan2(flat.x, flat.y);
        front_ = {std::sin(yaw), 0, std::cos(yaw)};
        left_ = {std::cos(yaw), 0, -std::sin(yaw)};
    }
    feet_ = player.feet();
    rooted_ = able.rooted;
    shoulderY_ = eye.y - feet_.y - .27f;
    clock_ += dt;
    calm_ = able.still ? calm_ + dt : 0;
    slack_ = able.still ? 0 : slack_ + dt;
    rest_ = std::max(0.f, rest_ - dt);
    fade_ = glm::clamp(fade_ + (able.still ? dt : -dt) * fadeRate, 0.f, 1.f);

    for (int h = 0; h < 2; ++h) {
        Act& a = acts_[h];
        if (a.doing == Doing::Idle) continue;
        a.age += dt;
        if (a.leaving) {
            a.leave += dt;
            if (a.leave >= timing(a).leave) a = Act{};
        } else if (a.age >= timing(a).hold) {
            leave(h, dt);
        }
    }

    // Arrastar um móvel ocupa as duas mãos e tem prioridade sobre os outros atos.
    const int body = player.dragging();
    if (body < 0) {
        if (dragging_ >= 0) {
            for (int h = 0; h < 2; ++h)
                if (acts_[h].doing == Doing::Drag) leave(h, dt);
            dragging_ = -1;
        }
    } else if (body != dragging_) {
        dragging_ = body;
        pickFace(player);
        for (int h = 0; h < 2; ++h) start(h, Doing::Drag, {});
    }

    const bool tend = tending && dragging_ < 0;
    for (int h = 0; h < 2; ++h) {
        const Act& a = acts_[h];
        if (tend) {
            if (a.doing != Doing::Tend || a.leaving) start(h, Doing::Tend, {});
        } else if (a.doing == Doing::Tend) {
            leave(h, dt);
        }
    }

    for (int h = 0; h < 2; ++h) {
        Act& a = acts_[h];
        if (work && allowed(h, able)) {
            if (a.doing == Doing::Idle) {
                if (inReach(h, work->point, player, .01f, workStep)) {
                    start(h, Doing::Work, *work);
                    a.span = std::max(.30f, lack(h, work->point) / walkSpeed) + .3f * kneel(work->point.y - feet_.y);
                }
            } else if (a.doing == Doing::Work) a.grip = *work;
        } else if (a.doing == Doing::Work) {
            leave(h, dt);
        }
    }

    // As duas mãos de Work dividem o maior span, para subirem e descerem juntas.
    if (acts_[0].doing == Doing::Work && acts_[1].doing == Doing::Work && !acts_[0].leaving && !acts_[1].leaving) {
        acts_[0].span = acts_[1].span = std::max(acts_[0].span, acts_[1].span);
    }

    const Exploration::Use& use = player.use();
    if (seen_ && *seen_ != use.count) startUse(player, use, able);
    seen_ = use.count;

    for (int h = 0; h < 2; ++h) {
        Act& a = acts_[h];
        if (a.leaving) continue;
        // Mão impedida (mira, recarga, carga, arma) solta o que segura; arrastar e cuidar seguem.
        if (a.doing != Doing::Drag && a.doing != Doing::Tend && !allowed(h, able)) {
            leave(h, dt);
        } else if (a.doing == Doing::Grasp) {
            // Durante a entrada a distância não solta; depois, só até touchReach (startReach, preso à câmera).
            const auto knob = player.knob(a.door, eye);
            const bool entering = a.age < timing(a).enter;
            const float limit = rooted_ ? startReach : touchReach;
            if (knob && (entering || glm::distance(shoulder(h), knob->point) <= limit)) a.grip = *knob;
            else leave(h, dt);
        } else if (a.doing == Doing::Work && !inReach(h, a.grip.point, player, .05f, workStep)) {
            leave(h, dt);
        } else if (a.doing == Doing::Brace) {
            const float d = glm::distance(shoulder(h), a.grip.point);
            if (d < .20f || d > handReach + .10f || slack_ > slackMax) leave(h, dt);
        }
    }

    if (acts_[0].doing == Doing::Idle && acts_[1].doing == Doing::Idle && calm_ > calmNeed && rest_ <= 0) {
        for (int h = 0; h < 2; ++h) {
            Grip grip;
            if (allowed(h, able) && bracePoint(h, player, grip)) {
                start(h, Doing::Brace, grip);
                break;
            }
        }
    }

    for (int h = 0; h < 2; ++h) {
        const Act& a = acts_[h];
        if (a.doing == Doing::Idle) {
            targets_[h] = rest(h);
        } else if (a.leaving) {
            HandTarget t = a.frozen;
            t.point = world(a.anchor);
            t.weight = a.frozen.weight * (1.f - glm::smoothstep(0.f, timing(a).leave, a.leave));
            targets_[h] = t;
        } else {
            targets_[h] = blend(a.start, goal(h, player), glm::smoothstep(0.f, timing(a).enter, a.age));
        }
    }

    // Passo: a mão mais longe do alcance puxa o corpo na direção dela, até onde o caminho estiver livre.
    // Sai em todo quadro, também na pausa: zerá-lo com dt nulo faria o corpo saltar.
    glm::vec3 wanted{};
    glm::vec3 dir{};
    float best = 0;
    for (int h = 0; h < 2; ++h) {
        const HandTarget& t = targets_[h];
        const Act& a = acts_[h];
        if (t.weight <= 0) continue;
        const bool working = a.doing == Doing::Work;
        // Quem trabalha anda até o ponto de trabalho; a mão, misturada a partir do repouso, alongaria o passo.
        const glm::vec3 goal = working ? a.grip.point : t.point;
        float amount = glm::clamp(lack(h, goal), 0.f, working ? workStep : maxStep) * t.weight;
        if (amount <= 0) continue;
        const glm::vec3 d = goal - shoulder(h);
        const glm::vec3 step = glm::normalize(glm::vec3{d.x, 0, d.z});
        // Quem trabalha não encosta os pés no que está no chão.
        if (working && !a.leaving) amount = std::min(amount, workRoom(t.point, step));
        if (amount > best) {
            best = amount;
            dir = step;
        }
    }
    // Preso à câmera, o corpo não anda: o tronco volta à câmera e só empurraria as pernas.
    if (best > 0 && !able.rooted) {
        const float free = player.sweep(feet_ + up * .9f, dir, best, .22f).distance;
        wanted = dir * std::min(best, free) * fade_;
    }
    bool working = false;
    for (const Act& a : acts_) working = working || a.doing == Doing::Work;
    if (working) glide_ = true;
    if (!glide_) {
        stride_ = wanted;
        return;
    }
    // Com mão em Work o corpo anda até o passo desejado, no máximo strideSpeed por segundo; dt nulo o mantém.
    const glm::vec3 gap = wanted - stride_;
    const float gapLen = glm::length(gap), reach = strideSpeed * dt;
    if (gapLen <= reach) {
        stride_ = wanted;
        glide_ = working;
    } else {
        stride_ += gap * (reach / gapLen);
    }
}

bool Hands::both() const {
    const auto busy = [](const Act& a) {
        return !a.leaving && (a.doing == Doing::Drag || a.doing == Doing::Tend || a.doing == Doing::Work);
    };
    return busy(acts_[0]) && busy(acts_[1]);
}

Hands::Timing Hands::timing(const Act& a) {
    switch (a.doing) {
    case Doing::Grasp: return {.22f, .72f, .28f};
    case Doing::Press: return {.20f, .34f, .28f};
    case Doing::Take: return {.24f + .50f * a.crouch, 1.25f + .60f * a.crouch, .30f};
    case Doing::Brace: return {.35f, forever, .35f};
    case Doing::Work: return {a.span, forever, a.span};
    case Doing::Drag: case Doing::Tend: return {.30f, forever, .30f};
    case Doing::Idle: break;
    }
    return {};
}

void Hands::start(int h, Doing doing, const Grip& grip, int door) {
    Act& a = acts_[h];
    a = Act{};
    a.doing = doing;
    a.grip = grip;
    a.door = door;
    a.crouch = doing == Doing::Take ? kneel(grip.point.y - feet_.y) : 0.f;
    a.start = targets_[h];
}

void Hands::leave(int h, float dt) {
    Act& a = acts_[h];
    if (a.doing == Doing::Idle || a.leaving) return;
    a.leaving = true;
    a.leave = dt;
    a.frozen = targets_[h];
    a.anchor = local(targets_[h].point);
    if (a.doing == Doing::Brace) rest_ = restTime;
}

// Quanto falta, na horizontal, para a mão `h` alcançar `point`; joelhos e tronco baixam o ombro.
float Hands::lack(int h, glm::vec3 point) const {
    const glm::vec3 d = point - shoulder(h);
    // O que está baixo se alcança dobrando, não andando.
    const float drop = std::max(0.f, -d.y);
    const float bent = std::min(std::max(0.f, drop - .30f), .55f + .35f * kneel(point.y - feet_.y));
    const float reach = std::sqrt(std::max(0.f, (handReach + lean) * (handReach + lean) - (std::abs(d.y) - bent) * (std::abs(d.y) - bent)));
    return glm::length(planar(d)) - reach;
}

bool Hands::inReach(int h, glm::vec3 point, const Exploration& player, float slop, float step) const {
    const float need = lack(h, point);
    if (need <= 0) return true;
    const glm::vec2 v = planar(point - shoulder(h));
    const float free = player.sweep(feet_ + up * .9f, glm::normalize(glm::vec3{v.x, 0, v.y}), step, .22f).distance;
    return need <= std::min(step, free) + slop;
}

float Hands::workRoom(glm::vec3 point, glm::vec3 step) const {
    const glm::vec2 v = planar(point - feet_);
    const glm::vec2 s = planar(step);
    const float along = glm::dot(v, s);
    const float across = glm::dot(v, v) - along * along;
    if (across >= workGap * workGap) return forever;
    return std::max(0.f, along - std::sqrt(workGap * workGap - across));
}

void Hands::startUse(const Exploration& player, const Exploration::Use& use, const Able& able) {
    if (use.kind == Handling::Drag || use.kind == Handling::Work || use.kind == Handling::Brace) return;
    const auto can = [&](int h) { return acts_[h].doing == Doing::Idle && allowed(h, able); };
    // Pega com a mão do lado do alvo; a outra só entra se a primeira estiver ocupada ou não alcança.
    int h = (!able.right || glm::dot(planar(use.grip.point) - planar(feet_), planar(left_)) > 0) ? 0 : 1;
    if (!can(h)) h = 1 - h;
    if (!can(h)) return;
    switch (use.kind) {
    case Handling::Grasp:
        // Só começa se o puxador já está ao alcance de interação.
        if (glm::distance(shoulder(h), use.grip.point) <= startReach) start(h, Doing::Grasp, use.grip, use.door);
        break;
    case Handling::Press:
    case Handling::Take:
        if (!inReach(h, use.grip.point, player, .01f, maxStep)) {
            h = 1 - h;
            if (!can(h) || !inReach(h, use.grip.point, player, .01f, maxStep)) return;
        }
        start(h, use.kind == Handling::Press ? Doing::Press : Doing::Take, use.grip);
        break;
    default: break;
    }
}

// Parede de canto ou quina que a mão alcança sem porta no caminho e sem nada logo além dela.
bool Hands::bracePoint(int h, const Exploration& player, Grip& out) const {
    const glm::vec3 origin = shoulder(h);
    const glm::vec3 dir = glm::normalize(side(h) * .866f + front_ * .5f);
    const RayHit wall = player.sweep(origin, dir, grabReach);
    if (wall.distance >= grabReach || std::abs(wall.normal.y) >= .3f || glm::length(wall.normal) < .5f) return false;
    if (wall.body >= 0 && wall.body < player.house().doors) return false;
    if (player.sweep(origin, front_, grabReach).distance < grabReach) return false;
    const float d = wall.distance;
    if (player.sweep(origin + front_ * grabReach, dir, d + .45f).distance < d + .45f) return false;
    out.point = origin + dir * d;
    out.point.y = origin.y - .18f;
    out.normal = wall.normal;
    return true;
}

void Hands::pickFace(const Exploration& player) {
    const Body& b = player.solid(dragging_);
    const glm::vec2 from = planar(feet_) - b.center;
    float best = -forever;
    for (const bool along : {true, false}) {
        for (const float s : {1.f, -1.f}) {
            const glm::vec2 n = s * (along ? b.axis : turn2(b.axis));
            const float score = glm::dot(n, from);
            if (score > best) {
                best = score;
                alongAxis_ = along;
                face_ = s;
            }
        }
    }
}

HandTarget Hands::goal(int h, const Exploration& player) const {
    const Act& a = acts_[h];
    switch (a.doing) {
    case Doing::Grasp: {
        // Além do alcance a mão só se estende na direção do puxador; preso à câmera, o braço estica até ele.
        glm::vec3 point = a.grip.point;
        const glm::vec3 reach = point - shoulder(h);
        const float gap = glm::length(reach);
        if (!rooted_ && gap > touchReach) point = shoulder(h) + reach * (touchReach / gap);
        return aim(point, -a.grip.normal, up, 0, .15f);
    }
    case Doing::Press: {
        const glm::vec3 n = a.grip.normal;
        return aim(a.grip.point, glm::normalize(-n + glm::vec3{0,-.5f,0}), -n, 1, .6f);
    }
    case Doing::Take: {
        // Face vertical: pose de Press, ponta dos dedos e palma para a face.
        const glm::vec3 n = a.grip.normal;
        const HandTarget clue = std::abs(n.y) < .5f
            ? aim(a.grip.point, glm::normalize(-n + glm::vec3{0,-.5f,0}), -n, 1, .6f)
            : aim(a.grip.point, {0,-1,0}, glm::normalize(front_ + glm::vec3{0,-1,0}), .7f, .3f);
        // Com a câmera presa ao corpo, o peito enche a tela enquanto a pista está ampliada: a mão vai ao bolso.
        const HandTarget second = rooted_
            ? aim(world({h == 0 ? .22f : -.22f, .92f, .10f}), -up, -side(h), 0, .3f)
            : aim(world({h == 0 ? .06f : -.06f, 1.22f, .34f}), -front_, up, 0, .3f);
        return blend(clue, second, glm::smoothstep(.40f + .60f * a.crouch, .70f + .60f * a.crouch, a.age));
    }
    case Doing::Drag:
        return dragTarget(h, player);
    case Doing::Work: {
        const bool pair = acts_[0].doing == Doing::Work && acts_[1].doing == Doing::Work;
        const glm::vec3 offset = pair ? side(h) * .07f : glm::vec3{};
        return aim(a.grip.point + offset, -a.grip.normal, glm::normalize(up + front_), 0, .5f);
    }
    case Doing::Brace:
        return aim(a.grip.point, -a.grip.normal, glm::normalize(up * .906f + front_ * .423f), 0, 1);
    case Doing::Tend: {
        const float sway = .05f - .015f * std::sin(6.2831853f * 1.1f * clock_);
        return aim(world({h == 0 ? sway : -sway, 1.12f, .30f}), glm::normalize(-side(h) - up * .6f), front_, 0, .3f);
    }
    case Doing::Idle: break;
    }
    return rest(h);
}

// Mão sobre a face escolhida do móvel, deslocada para o lado da mão e presa dentro das bordas.
HandTarget Hands::dragTarget(int h, const Exploration& player) const {
    const Body& b = player.solid(dragging_);
    const glm::vec2 cross2 = turn2(b.axis);
    const glm::vec2 n = face_ * (alongAxis_ ? b.axis : cross2);
    const glm::vec2 t = alongAxis_ ? cross2 : b.axis;
    const float half = alongAxis_ ? b.half.y : b.half.x;
    const glm::vec2 base = b.center + n * (alongAxis_ ? b.half.x : b.half.y);
    const float c = glm::dot(planar(feet_) - b.center, t);
    const float lean = glm::dot(t, planar(left_)) >= 0 ? 1.f : -1.f;
    const float s = h == 0 ? 1.f : -1.f;
    const float tc = glm::clamp(c + .21f * lean * s, -(half - .05f), half - .05f);
    return aim(lift(base + t * tc, b.top), {0,-1,0}, -lift(n, 0), 0, .5f);
}

HandTarget Hands::rest(int h) const {
    HandTarget t = aim(world(glm::vec3{h == 0 ? armSpan : -armSpan, shoulderY_ - .3f, .15f}), front_, up, 0, 0);
    t.weight = 0;
    return t;
}

glm::vec3 Hands::shoulder(int h) const {
    return world(glm::vec3{h == 0 ? armSpan : -armSpan, shoulderY_, 0.f});
}

glm::vec3 Hands::side(int h) const {
    return left_ * (h == 0 ? 1.f : -1.f);
}

glm::vec3 Hands::local(glm::vec3 p) const {
    const glm::vec3 d = p - feet_;
    return {glm::dot(d, left_), d.y, glm::dot(d, front_)};
}

glm::vec3 Hands::world(glm::vec3 a) const {
    return feet_ + left_ * a.x + up * a.y + front_ * a.z;
}
} // namespace venn
