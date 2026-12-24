#include "avatar.hpp"

#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>

namespace venn {
namespace {
constexpr glm::vec3 up{0,1,0};
constexpr glm::vec2 shoulder{.65f,-1.32f}, aimed{.48f,-.62f};
constexpr float rise = .45f; // Olhar para baixo não leva a câmera ao teto, acima dos lustres.
constexpr float walkFov = 75, aimFov = 49, placeFov = 55;
constexpr float lens = .085f;    // Raio da câmera: mantém o plano próximo fora da parede.
constexpr float nearBody = .5f;  // Mais perto que isto a cabeça tomaria a tela.
constexpr float shortArm = .5f;  // Parcela do braço da câmera abaixo da qual o corpo já cobre meia tela.
constexpr float girth = .3f;     // Meia largura dos ombros, para saber se cobrem o ponto mirado.
constexpr float girthBack = .4f; // Folga para reaparecer sem piscar no limite.
constexpr float farthest = 36;

glm::vec3 across(glm::vec3 forward) { return glm::normalize(glm::cross(forward,up)); }

// O corpo é uma coluna vertical sob o olho: cobre o alvo se a linha da câmera passa por ela.
bool covers(glm::vec3 head, glm::vec3 camera, glm::vec3 target, float radius) {
    const auto ray = target-camera;
    const glm::vec2 flat{ray.x,ray.z}, body{head.x-camera.x,head.z-camera.z};
    const float t = std::clamp(glm::dot(body,flat)/std::max(glm::dot(flat,flat),1e-6f),0.f,1.f);
    return glm::distance(body,flat*t) < radius && camera.y+ray.y*t < head.y+radius;
}

template<class T> T ease(T from, T to, float dt) { return from + (to-from)*(1-std::exp(-12*dt)); }
}

void Avatar::gesture(const Stance& stance, const Actors& actors, float dt) {
    if (!placed) shots = stance.shots;
    if (stance.shots != shots) {
        shots = stance.shots;
        shotTime = 0;
    } else if (shotTime >= 0) shotTime += dt;
    const float recoil = actors.duration(BaneMotion::Recoil), pump = actors.duration(BaneMotion::Pump);
    if (stance.reload || shotTime >= recoil+pump) shotTime = -1;

    const float raise = actors.duration(BaneMotion::Raise);
    const bool raised = (stance.aiming || shotTime >= 0) && !stance.reload;
    bane.aimTime = std::clamp(bane.aimTime + (raised ? dt : -dt),0.f,raise);
    bane.action = BaneMotion::Auto;
    bane.seconds = 0;
    if (stance.reload) {
        bane.action = BaneMotion::Reload1;
        bane.seconds = std::clamp(*stance.reload,0.f,1.f)*actors.duration(BaneMotion::Reload1);
    } else if (shotTime >= 0) {
        const bool kick = shotTime < recoil;
        bane.action = kick ? BaneMotion::Recoil : BaneMotion::Pump;
        bane.seconds = kick ? shotTime : shotTime-recoil;
    }
}

void Avatar::advance(const Exploration& player, const View& eye, const Stance& stance, const Movement& input,
                     const Actors& actors, float fov, float dt) {
    const bool firstPerson = stance.firstPerson || player.focused();
    const auto forward = glm::normalize(eye.forward), right = across(forward), above = glm::cross(right,forward);
    gesture(stance,actors,dt);

    bane.feet = player.feet();
    bane.yaw = std::atan2(right.z,-right.x);
    bane.pitch = std::asin(std::clamp(forward.y,-1.f,1.f));
    bane.crouched = input.crouch;
    bane.aiming = stance.aiming;
    bane.hurt = stance.hurt;
    bane.carrying = stance.carrying;
    bane.armed = stance.armed;
    marks = stance.marks;
    bane.marks = marks;

    const bool close = stance.aiming || stance.placing;
    const auto wanted = firstPerson ? glm::vec2{} : close ? aimed : shoulder;
    const float natural = std::tan(glm::radians(fov)*.5f);
    const float field = stance.aiming ? aimFov : stance.placing ? placeFov : walkFov;
    const float factor = firstPerson ? 1.f : natural/std::tan(glm::radians(field)*.5f);
    if (placed) {
        arm = ease(arm,wanted,dt);
        magnification = ease(magnification,factor,dt);
        // Parar de fato: o histórico temporal só acumula com a câmera imóvel.
        if (glm::distance(arm,wanted) < 1e-3f) arm = wanted;
        if (std::abs(magnification-factor) < 1e-3f) magnification = factor;
    } else {
        arm = wanted;
        magnification = factor;
    }
    verticalFov = 2*std::atan(natural/(eye.zoom*magnification));

    // O tronco acompanha o desequilíbrio do passo; parado, o lean é zero e nada muda.
    const auto& balance = player.balance();
    const glm::vec2 lean{balance.lean.x*right.x+balance.lean.y*right.z,
                         glm::dot(balance.lean,glm::normalize(glm::vec2(forward.x,forward.z)))};
    sway = placed ? ease(sway,lean,dt) : lean;
    if (glm::distance(sway,lean) < 1e-3f) sway = lean;
    bane.yaw -= .35f*sway.x;
    bane.lean = .4f*sway;
    if (balance.stumble > 0) bane.hurt = std::max(stance.hurt,.5f);

    // Primeiro para o lado, depois para trás: com a parede às costas a câmera fica ao lado da cabeça.
    // Sem espaço ao lado, o recuo encurta junto, senão a cabeça cobriria o centro da tela.
    const auto side = right*(arm.x+.10f*sway.x);
    auto back = forward*(arm.y+.10f*sway.y);
    back.y = rise*std::tanh(back.y/rise) - .06f*glm::length(sway);
    const auto open = [&](glm::vec3 from, glm::vec3 path) {
        const float length = glm::length(path);
        if (length <= 0) return 1.f;
        const float hit = player.sweep(from,path/length,length,lens).distance;
        return hit < length ? std::max(0.f,hit-.02f)/length : 1.f;
    };
    // A parede encurta o braço na hora; a volta é gradual para a câmera não pular em cada batente.
    const auto limit = placed ? glm::min(reach+2.5f*dt,glm::vec2{1}) : glm::vec2{1};
    reach.x = std::min(open(eye.eye,side),limit.x);
    reach.y = std::min({open(eye.eye+side*reach.x,back),limit.y,reach.x});
    position = eye.eye + side*reach.x + back*reach.y;
    target = eye.eye + forward*player.gaze(eye,std::min(stance.figure,farthest));
    bane.visible = !stance.hidden &&
                   glm::distance(position,eye.eye) > std::max(nearBody,shortArm*glm::length(arm)) &&
                   !covers(eye.eye,position,target,bane.visible ? girth : girthBack);

    // Lanterna na mão, à frente do tronco, sem atravessar a parede em que o corpo encosta.
    // Com a arma no ombro ela passa à frente das mãos, que fariam sombra no centro do facho.
    const float raise = actors.duration(BaneMotion::Raise);
    const float raised = raise > 0 ? bane.aimTime/raise : 0.f;
    const auto hand = right*.16f - above*.13f + forward*(.3f+.6f*raised);
    const float span = glm::length(hand);
    torch.from = eye.eye + hand/span*player.sweep(eye.eye,hand/span,span,.12f).distance;
    torch.to = eye.eye + forward*(3/eye.zoom);
    placed = true;
}

const View& Avatar::frame(const View& eye) {
    shown = eye;
    shown.eye = position;
    shown.zoom *= magnification;
    shown.torch = torch;
    // O foco vale para o olho; daqui ele fica mais longe, e o corpo e a arma à frente continuam nítidos.
    shown.focus.distance += glm::dot(eye.eye-position,glm::normalize(eye.forward));
    shown.focus.front = !bane.visible;
    return shown;
}

glm::vec2 Avatar::reticle(const View& eye, float aspect) const {
    const auto forward = glm::normalize(eye.forward), right = across(forward), above = glm::cross(right,forward);
    const auto ray = target-position;
    const float depth = std::max(.01f,glm::dot(ray,forward))*std::tan(verticalFov*.5f);
    return {.5f+.5f*glm::dot(ray,right)/(depth*aspect),.5f-.5f*glm::dot(ray,above)/depth};
}
}
