#include "avatar.hpp"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>

namespace venn {
namespace {
constexpr glm::vec3 up{0,1,0};
constexpr glm::vec2 shoulder{.65f,-1.32f}, aimed{.48f,-.62f};
constexpr float rise = .45f; // Olhar para baixo não leva a câmera ao teto, acima dos lustres.
constexpr float walkFov = 75, aimFov = 49, placeFov = 55;
constexpr float lens = .085f;    // Raio da câmera: mantém o plano próximo fora da parede.
constexpr float nearBody = .5f;  // Na passagem para o olho, o corpo some a esta distância.
constexpr float graze = .12f;    // Folga ao lado: rente à parede, um grau de giro mudaria todo o recuo.
constexpr float foresight = .06f; // Metros que o braço pode encurtar por grau de giro.
constexpr float girth = .3f;     // Meia largura dos ombros, para saber se cobrem o ponto mirado.
constexpr float nearest = .55f;  // Menor recuo da câmera ao se aproximar do que se vai usar.
constexpr float lift = .36f;     // Sem espaço ao lado, a câmera passa por cima do ombro.
constexpr float better = .2f;   // Quanto o outro ombro precisa estar mais livre para a câmera trocar.
constexpr float backAfter = 1.f; // Segundos de lado direito livre antes de voltar a ele.
constexpr float farthest = 36;

glm::vec3 across(glm::vec3 forward) { return glm::normalize(glm::cross(forward,up)); }

template<class T> T ease(T from, T to, float dt) { return from + (to-from)*(1-std::exp(-12*dt)); }
}

void Avatar::gesture(const Stance& stance, const Actors& actors, float dt) {
    bane.action = stance.weapon.action;
    bane.seconds = bane.action == BaneMotion::Auto ? 0.f : stance.weapon.progress * actors.duration(bane.action);
    const bool firing = bane.action == BaneMotion::Recoil || bane.action == BaneMotion::Pump;
    const bool raised = (stance.aiming || firing) && bane.action != BaneMotion::Reload1;
    const float raise = actors.duration(BaneMotion::Raise);
    bane.aimTime = std::clamp(bane.aimTime + (raised ? dt : -dt),0.f,raise);
}

void Avatar::advance(const Exploration& player, const View& eye, const Stance& stance, const Movement& input,
                     const Actors& actors, float fov, float dt) {
    const auto& who = player.who();
    const bool own = !who.model.empty() && actors.findCharacter(who.model);
    // O corpo do pacote em primeira pessoa: só com o modelo de vista dele.
    const bool viewed = !own && who.firstPerson && actors.hasView(usualPlayable().id);
    const bool firstPerson = stance.firstPerson || player.focused() || viewed || (own && who.firstPerson);
    const auto forward = glm::normalize(eye.forward), right = across(forward), above = glm::cross(right,forward);
    const glm::vec3 level = glm::cross(up,right); // Horizontal, para onde o olhar aponta.
    const float steady = viewed || (own && firstPerson) ? who.sway : 1.f; // Balanço da planta; só vale com a vista do corpo.
    gesture(stance,actors,dt);

    bane.model = own ? std::string_view{who.model} : std::string_view{};
    bane.first = viewed || (own && firstPerson);
    bane.eye = eye.eye;
    bane.feet = player.feet();
    bane.wishVelocity = player.wishVelocity();
    bane.yaw = std::atan2(right.z,-right.x);
    bane.pitch = std::asin(std::clamp(forward.y,-1.f,1.f));
    bane.crouched = input.crouch;
    bane.aiming = stance.aiming;
    bane.hurt = stance.hurt;
    bane.carrying = stance.carrying;
    marks = stance.marks;
    bane.marks = marks;

    // Mãos livres para pegar: sem carga, sem mira, sem recarga, sem recuo, fora de cena e de primeira pessoa.
    // A direita só pega com a arma guardada.
    // Quem já segura aparelho erguido não tem essa mão livre.
    bool holding[2]{};
    for (const HeldItem* item : {&tool, &flash})
        if (item->lift > 0)
            if (const HeldInfo* info = actors.held(item->id)) holding[info->left ? 0 : 1] = true;
    const bool free = !stance.carrying && !stance.aiming && bane.action == BaneMotion::Auto && !stance.firstPerson && !stance.hidden;
    // Com o próprio corpo, a direita também fica livre com a arma no ombro.
    const Able able{free && !holding[0], (own ? free : free && !stance.armed) && !holding[1], glm::length(player.balance().velocity) < .25f, bane.first};
    hands.advance(player, eye.eye, eye.forward, able, stance.work, stance.tending, dt);
    bane.hands = hands.targets();
    bane.feet += hands.step();
    bane.armed = stance.armed && !hands.both();
    // Aparelhos: sobem e descem em .28 s; baixam ao carregar, conversar, tocar ou correr (a um terço).
    const bool busy = stance.carrying || stance.firstPerson || stance.tending || stance.work.has_value();
    const auto settle = [&](HeldItem& item, std::string_view id) {
        if (item.id != id && item.lift <= 0) item.id = id; // O antigo desceu; só então o novo sobe.
        const float want = item.id == id && !id.empty() && !busy ? (input.sprint ? 1.f/3 : 1.f) : 0.f;
        item.lift = item.lift < want ? std::min(want,item.lift+dt/.28f) : std::max(want,item.lift-dt/.28f);
    };
    settle(tool, own ? stance.tool : std::string_view{});
    settle(flash, own && eye.flashlight ? std::string_view{"lanterna"} : std::string_view{});

    // Fração do caminho livre de parede, parando a `slack` metros dela.
    const auto open = [&](glm::vec3 from, glm::vec3 path, float slack = .02f) {
        const float length = glm::length(path);
        if (length <= 0) return 1.f;
        const float hit = player.sweep(from,path/length,length,lens).distance;
        return hit < length ? std::max(0.f,hit-slack)/length : 1.f;
    };
    // Metros livres atrás. As sondas ao lado antecipam a parede: girando, o braço encurta aos poucos e não de uma vez.
    const auto behind = [&](glm::vec3 from, glm::vec3 back) {
        const float length = glm::length(back);
        float result = open(from,back)*length;
        for (const float turn : {-18.f,-12.f,-8.f,-4.f,4.f,8.f,12.f,18.f})
            if (const float slack = foresight*std::abs(turn); slack < result)
                result = std::min(result,open(from,glm::angleAxis(glm::radians(turn),up)*back)*length+slack);
        return result;
    };
    // Aparelhos na mão: a pega vai ao referencial do olhar, que segue a vista com .75 do ângulo.
    const float look = .75f*bane.pitch;
    const glm::vec3 hf = std::cos(look)*level + std::sin(look)*up, hr = across(hf), hu = glm::cross(hr,hf);
    const auto toEye = [&](glm::vec3 v) { return -hr*v.x + hu*v.y + hf*v.z; };
    std::optional<glm::vec3> lantern; // Frente da lanterna erguida, para o facho.
    bool taken[2]{}; // Mão de cada aparelho neste quadro: a segunda vez, o outro espera.
    glm::vec3 pulled[2]{}; // Quanto a parede puxou a pega de cada aparelho (tool, flash); a outra mão recebe o mesmo.
    // Mistura o alvo da mão com o do aparelho, pelo peso do gesto.
    const auto blend = [](HandTarget& hand, const HandTarget& held) {
        const float g = hand.weight;
        hand = HandTarget{glm::mix(held.point,hand.point,g), glm::mix(held.palm,hand.palm,g), glm::mix(held.fingers,hand.fingers,g),
                          std::max(held.weight,g), glm::mix(held.tip,hand.tip,g), glm::mix(held.open,hand.open,g),
                          glm::mix(held.close,hand.close,g)};
    };
    for (HeldItem* item : {&tool, &flash}) {
        const HeldInfo* info = item->lift > 0 ? actors.held(item->id) : nullptr;
        if (!info || taken[info->left ? 0 : 1]) continue;
        taken[info->left ? 0 : 1] = true;
        const size_t side = info->left ? 0 : 1;
        const Clasp& clasp = info->main;
        const glm::vec3 grip = eye.eye + toEye(info->at + clasp.grip);
        glm::vec3 lamp = grip;
        // A parede encurta o alcance até .22 m e baixa a pega em até .10 m.
        if (const float k = open(eye.eye,lamp+hf*info->ahead-eye.eye); k < 1) {
            const float z = glm::dot(lamp-eye.eye,hf);
            lamp -= hf*(z-std::min(z,std::max(.22f,z*k))) + hu*(.10f*(1-k));
        }
        pulled[item == &flash] = lamp - grip;
        if (item == &flash) {
            const glm::vec3 far = lamp+hf*(info->ahead+.03f)-eye.eye;
            lantern = eye.eye + far*open(eye.eye,far);
        }
        // A mão em repouso parte da própria pega, um pouco abaixo e atrás dela.
        const glm::vec3 rest = lamp - hu*.35f - hf*.15f;
        // O gesto vence pelo próprio peso; sem gesto, a mão fica no aparelho.
        const HandTarget held{glm::mix(rest,lamp,item->lift), toEye(clasp.palm), toEye(clasp.fingers), item->lift,
                              0.f, 0.f, clasp.close < 0 ? .5f : clasp.close};
        blend(bane.hands[side], held);
    }
    // A outra mão segura a segunda pega do aparelho se nada ocupa esse lado e o gesto não a usa; a lanterna acesa vem antes.
    for (HeldItem* item : {&flash, &tool}) {
        const HeldInfo* info = item->lift > 0 ? actors.held(item->id) : nullptr;
        if (!info || info->other.close < 0) continue;
        const size_t side = info->left ? 1 : 0;
        if (taken[side] || bane.hands[side].weight > 0) continue;
        taken[side] = true;
        const Clasp& other = info->other;
        const glm::vec3 grip = eye.eye + toEye(info->at + other.grip) + pulled[item == &flash];
        bane.hands[side] = HandTarget{grip, toEye(other.palm), toEye(other.fingers), item->lift, 0.f, 0.f, other.close};
    }
    bane.held = tool.lift > 0 ? tool.id : std::string_view{};
    bane.light = flash.lift > 0 ? flash.id : std::string_view{};

    const bool close = stance.aiming || stance.placing;
    auto wanted = firstPerson ? glm::vec2{} : close ? aimed : shoulder;
    const float ahead = player.gaze(eye,std::min(stance.figure,farthest));
    const bool pointed = stance.pointing || stance.figure < farthest || player.pointing();
    // Com o alvo perto, a câmera encosta no ombro: de longe, a linha até ele passaria pelo corpo.
    if (pointed && !firstPerson && !close)
        wanted.y = -std::clamp(ahead*glm::length(glm::vec2(forward.x,forward.z))*(wanted.x/(girth+.05f)-1),nearest,-shoulder.y);
    const float natural = std::tan(glm::radians(fov)*.5f);
    const float field = stance.aiming ? aimFov : stance.placing ? placeFov : walkFov;
    const float spread = std::tan(glm::radians(field)*.5f);
    const auto trail = [&](float length) {
        auto back = forward*length;
        back.y = rise*std::tanh(back.y/rise);
        return back;
    };
    // Parcela do desvio lateral que cabe: a livre de parede e a que mantém o corpo no quadro. Quanto menos recuo há
    // atrás, mais perto do corpo a câmera fica; indo na direção de uma parede oblíqua, ela perde recuo no caminho.
    struct Room { float clear, framed, behind; };
    const auto aside = [&](glm::vec3 side, glm::vec3 back) {
        const float clear = open(eye.eye,side,graze), length = glm::length(back);
        const float near = open(eye.eye,back)*length, there = open(eye.eye+side*clear,back)*length;
        const float lost = std::max(0.f,near-there)/std::max(clear,.05f);
        return Room{clear,(girth+spread*near)/std::max(glm::length(side)+spread*lost,1e-3f),near};
    };
    // Com uma parede encostada num ombro, a câmera vai para o outro. Na mira ela não troca.
    if (firstPerson) mirrored = false;
    else if (!stance.aiming) {
        const auto back = trail(wanted.y);
        const auto a = aside(right*wanted.x,back), b = aside(right*-wanted.x,back);
        const float usual = std::min(a.clear,a.framed), other = std::min(b.clear,b.framed);
        clearTime = mirrored && usual > .95f ? clearTime+dt : 0;
        if (!mirrored) mirrored = other > usual+better;
        else if (usual > other+better || clearTime > backAfter) mirrored = false;
    }
    if (mirrored) wanted.x = -wanted.x;
    const float factor = firstPerson ? 1.f : natural/spread;
    const float opened = firstPerson || stance.aiming || stance.riding ? 0.f : 1.f;
    opening = placed ? ease(opening,opened,dt) : opened;
    if (std::abs(opening-opened) < 1e-3f) opening = opened;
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
    const glm::vec2 lean = steady*glm::vec2{balance.lean.x*right.x+balance.lean.y*right.z,
                         glm::dot(balance.lean,glm::normalize(glm::vec2(forward.x,forward.z)))};
    sway = placed ? ease(sway,lean,dt) : lean;
    if (glm::distance(sway,lean) < 1e-3f) sway = lean;
    if (!bane.first) bane.yaw -= .35f*sway.x; // Na primeira pessoa, o giro é o do olhar.
    bane.lean = .4f*sway;
    if (balance.stumble > 0) bane.hurt = std::max(stance.hurt,.5f);

    // Primeiro para o lado, depois para trás: com a parede às costas a câmera fica ao lado da cabeça.
    // Sem espaço ao lado ela sobe; se nem isso couber, o recuo encurta junto, senão a cabeça cobriria o centro da tela.
    // Na primeira pessoa o balanço sai do deslocamento final, abaixo, e não daqui.
    const float loose = bane.first ? 0.f : 1.f;
    const auto side = right*(arm.x+loose*.10f*sway.x);
    auto back = trail(arm.y+loose*.10f*sway.y);
    back.y -= loose*.06f*glm::length(sway);
    // A parede encurta o braço na hora; a volta é gradual para a câmera não pular em cada batente.
    const auto limit = placed ? glm::min(reach+2.5f*dt,glm::vec2{1}) : glm::vec2{1};
    const auto room = aside(side,back);
    reach.x = std::min({room.clear,limit.x,firstPerson ? 1.f : room.framed});
    const float over = firstPerson ? 0.f : std::min(lift*(1-room.clear),.1f+.6f*room.behind);
    raise = placed ? ease(raise,over,dt) : over;
    if (std::abs(raise-over) < 1e-3f) raise = over;
    auto base = eye.eye + side*reach.x;
    const float raised = raise*open(base,up*raise);
    base.y += raised;
    reach.y = std::min({behind(base,back)/std::max(glm::length(back),1e-3f),limit.y,std::max(room.clear,raised/lift)});
    position = base + back*reach.y;
    if (bane.first) {
        // Corpo do próprio personagem: respiração, passo ferido e tropeço, tudo escalado por `sway`; a parede segura.
        spent = input.sprint ? 1.f : std::max(0.f,spent-dt/6);
        breath += 6.2831853f*(.25f+.25f*spent)*dt;
        stride += dt*glm::length(player.balance().velocity)*2.2f;
        const float breathing = steady*(.003f+.004f*spent)*std::sin(breath);
        const float stumbling = steady*.012f*bane.hurt*(1-std::cos(stride))*.5f;
        const glm::vec3 off = right*(.12f*sway.x) + level*(.12f*sway.y) - up*(.06f*glm::length(sway)+stumbling-breathing);
        position = eye.eye + off*open(eye.eye,off);
    }
    target = eye.eye + (forward + right*stance.aimDrift.x + above*stance.aimDrift.y)*ahead;
    // Em terceira pessoa o corpo nunca some; o shader só dissolve o que encosta na lente.
    bane.visible = bane.first ? !stance.hidden && (!stance.firstPerson || !stance.speaker.empty())
                              : !stance.hidden && (!firstPerson || glm::distance(position,eye.eye) > nearBody);

    // Lanterna na mão, à frente do tronco, sem atravessar a parede em que o corpo encosta.
    // Com a arma no ombro ela passa à frente das mãos, que fariam sombra no centro do facho.
    const float drawing = actors.duration(BaneMotion::Raise);
    const float ready = drawing > 0 ? bane.aimTime/drawing : 0.f;
    const auto hand = right*.16f - above*.13f + forward*(.3f+.6f*ready);
    const float span = glm::length(hand);
    torch.from = eye.eye + hand/span*player.sweep(eye.eye,hand/span,span,.12f).distance;
    if (lantern) torch.from = glm::mix(torch.from,*lantern,flash.lift);
    torch.to = eye.eye + forward*(3/eye.zoom);
    bane.sights.reset();
    if (viewed && !stance.riding) sight(player,forward,stance,input,eye.flashlight,dt);
    bane.ride.reset();
    if (stance.riding && stance.riding->profile) board(*stance.riding,eye,stance.hidden);
    placed = true;
}

// No veículo: o corpo vai ao banco, as mãos ao volante e os pés aos pedais do perfil, levados pelo chassi.
void Avatar::board(const Stance::Riding& riding, const View& eye, bool hidden) {
    const VehicleProfile& car = *riding.profile;
    const VehicleView& chassis = eye.vehicle;
    const glm::quat turn = chassis.present ? chassis.rotation : glm::quat{1,0,0,0};
    const glm::vec3 base((chassis.present ? chassis.position : glm::dvec3(car.origin)) - eye.origin.global());
    // Os pontos do perfil são do motorista; o passageiro os usa espelhados no eixo do chassi.
    const auto place = [&](glm::vec3 point) {
        if (riding.passenger) point.z = 2*car.center.y-point.z;
        return base+turn*point;
    };
    const float amount = glm::clamp(riding.amount,0.f,1.f);
    const float rest = glm::smoothstep(0.f,1.f,riding.rest);
    const glm::vec3 seat = base+turn*(riding.passenger ? car.passenger : car.seat);
    // O corpo nasce voltado para +Z e o chassi para +X.
    bane.ride = BanePose::Ride{seat,turn*glm::angleAxis(glm::half_pi<float>(),up),{place(car.feet[0]),place(car.feet[1])},amount};
    bane.hands = {};
    const auto lap = [&](size_t i) { return seat+turn*glm::vec3(.27f,.10f,i == 0 ? -.15f : .15f); };
    if (!riding.passenger) {
        std::array<glm::vec3,2> rim = car.hands;
        if (rim[0].z > rim[1].z) std::swap(rim[0],rim[1]); // Esquerda primeiro: olhando para +X, ela fica em -Z.
        const glm::vec3 hub = (rim[0]+rim[1])*.5f;
        // A coluna aponta do volante para os olhos; as mãos giram com ele só o que o braço alcança.
        const glm::quat wheel = glm::angleAxis(-chassis.steeringWheel,glm::normalize(car.eye-hub));
        const size_t shifter = car.shift.z < car.seat.z ? 0 : 1;
        for (size_t i = 0; i < rim.size(); ++i) {
            glm::vec3 point = hub+wheel*(rim[i]-hub);
            if (i == shifter) point = glm::mix(point,car.shift,glm::clamp(riding.shift,0.f,1.f));
            const glm::vec3 palm = glm::normalize(wheel*(hub-rim[i])+glm::vec3(.1f,0,0));
            bane.hands[i] = HandTarget{glm::mix(base+turn*point,lap(i),rest),turn*glm::mix(palm,-up,rest),
                turn*glm::normalize(glm::vec3(1,.4f*(1.f-rest),0)),amount,0.f,0.f,.6f*(1.f-rest)};
        }
    } else if (rest > 0.f) {
        for (size_t i = 0; i < bane.hands.size(); ++i)
            bane.hands[i] = HandTarget{lap(i),turn*(-up),turn*glm::vec3(1,0,0),amount*rest,0.f,0.f,0.f};
    }
    bane.armed = false;
    bane.carrying = bane.crouched = bane.aiming = false;
    bane.held = bane.light = {};
    bane.lean = {};
    bane.wishVelocity = glm::vec2(0);
    // Do banco não se vê a própria cabeça; de outra câmera o corpo aparece inteiro.
    bane.first = glm::distance(eye.eye,place(car.eye)) < .45f;
    bane.visible = !hidden;
    if (bane.first) position = eye.eye;
}

void Avatar::sight(const Exploration& player, glm::vec3 forward, const Stance& stance, const Movement& input,
                   bool flashlight, float dt) {
    const auto toward = [](float from, float to, float step) { return from < to ? std::min(to,from+step) : std::max(to,from-step); };
    // O que as mãos devem fazer agora; vazio: nada na tela. A carga vence o socorro, que vence a arma e as mãos vazias.
    // Com a arma, o gesto de uma mão no mundo a tira do quadro.
    std::optional<ViewPose> want;
    if (stance.firstPerson || stance.hidden) {}
    else if (stance.carrying) want = ViewPose::Carry;
    else if (stance.tending || stance.work) want = ViewPose::Rescue;
    else if (!bane.armed) want = ViewPose::Empty;
    else if (bane.hands[0].weight <= .2f && bane.hands[1].weight <= .2f) want = ViewPose::Gun;
    const bool holds = want == ViewPose::Empty && !hands.both();
    const std::string_view held = holds ? stance.tool : std::string_view{};
    const std::string_view light = holds && flashlight ? std::string_view{"lanterna"} : std::string_view{};
    // A troca é por baixo: o que está em cena desce, sai do quadro e só então sobe o novo.
    if (want && (!placed || view.lower >= 1.f)) {
        view.pose = *want;
        shownHeld = held;
        shownLight = light;
    }
    const bool out = !want || *want != view.pose || shownHeld != held || shownLight != light;
    view.held = shownHeld;
    view.light = shownLight;
    const float speed = glm::length(player.balance().velocity);
    view.time += dt;
    view.lower = placed ? toward(view.lower,out ? 1.f : 0.f,dt/.28f) : out ? 1.f : 0.f;
    view.aim = toward(view.aim,stance.aiming && !out && view.pose == ViewPose::Gun && bane.action != BaneMotion::Reload1 ? 1.f : 0.f,dt/.22f);
    const bool sprint = input.sprint && !input.crouch && speed > .5f;
    view.runWeight = toward(view.runWeight,sprint ? 1.f : 0.f,dt/.26f);
    walked += speed*dt;
    constexpr float cycleDistance = 1.5f; // Mede a passada pelo deslocamento depois da colisão.
    view.stridePhase = std::fmod(walked/cycleDistance,1.f);
    const float gait = !out && view.pose == ViewPose::Gun ? glm::smoothstep(.05f,.8f,speed) : 0.f;
    view.moveWeight = toward(view.moveWeight,gait,dt/.20f);
    // Virando, a arma fica um pouco para trás; a guinada que cresce é para a esquerda.
    const float turn = placed && dt > 0 ? std::remainder(bane.yaw-heading,glm::two_pi<float>())/dt : 0;
    heading = bane.yaw;
    lag = ease(lag,glm::clamp(glm::vec2(turn*.006f,(bane.pitch-tilt)/std::max(dt,1e-3f)*-.006f*(placed && dt > 0)),-.022f,.022f),dt);
    tilt = bane.pitch;
    const float steady = 1-.75f*view.aim;
    const float stepping = std::min(speed/1.55f,2.f);
    pace = placed ? ease(pace,stepping,dt) : stepping;
    const float step = pace*steady;
    view.bob = {std::sin(walked*4.5f)*.006f*step, -std::abs(std::cos(walked*4.5f))*.009f*step};
    view.lag = lag*steady;
    view.eye = position;
    view.forward = forward;
    // A mira desenhada aponta para o mesmo rumo do retículo e do disparo.
    // O domínio da arma zera aimDrift enquanto o jogador segura o fôlego.
    if (view.aim > 0.f && stance.aimDrift != glm::vec2(0.f)) {
        const auto right = across(forward);
        const auto drift = view.aim * stance.aimDrift;
        view.forward = glm::normalize(forward + right*drift.x + glm::cross(right,forward)*drift.y);
    }
    view.fov = verticalFov;
    bane.sights = view;
}

const View& Avatar::frame(const View& eye) {
    shown = eye;
    shown.eye = position;
    shown.zoom *= magnification;
    shown.torch = torch;
    shown.clearing = {eye.eye-up*.5f,opening}; // Até o peito.
    shown.body = bane.first && bane.visible;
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
