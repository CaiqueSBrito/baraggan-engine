#include "footing.hpp"
#include "../world/room.hpp"
#include "../world/navigation.hpp"
#include <algorithm>
#include <cmath>

namespace venn {
namespace {
using glm::vec2;
constexpr float hurried = 1.1f, flatOut = 2.4f; // Passeios por segundo: onde o chão começa a cobrar e onde cobra tudo.
constexpr float traction = 5.f;                 // m/s² que sobram em sabão; num piso melhor, dividido pelo slip.
constexpr float grip = .1f;                     // Atrito mínimo para a volta do firme; evita divisão por zero.
constexpr float limp = .5f, apart = 2.5f;       // Segundos de corrida cortada e entre dois tropeços.
constexpr float recovery = 5.f;                 // Do prumo, por segundo.
} // namespace

bool Footing::step(vec2 wish, float slip, float stroll, float dt) {
    const bool wasSliding = sliding;
    sliding = false;
    stumble = std::max(0.f,stumble-dt);
    rest = std::max(0.f,rest-dt);
    lean *= std::exp(-recovery*dt);
    if (glm::length(lean) < 1e-3f) lean = {};
    const float before = glm::length(velocity), pace = std::max(before,glm::length(wish));
    const float loss = slip > 0 ? slip*glm::smoothstep(hurried*stroll,flatOut*stroll,pace) : 0.f;
    const vec2 change = wish-velocity;
    const float gap = glm::length(change);
    // Firme e sem deslize pendente: a velocidade é a da intenção, como sempre.
    if (loss <= 0 && !wasSliding) {
        velocity = wish;
        return false;
    }
    // Quem já deslizava segue até alcançar a intenção, na tração do chão (menor no sabão); cortar de uma vez é o salto.
    const float most = traction*dt/std::max(slip,grip);
    float upset = loss*std::min(1.f,gap/(flatOut*stroll));
    vec2 way = gap > 0 ? change/gap : vec2(0);
    // Ao entrar na mancha os pés disparam à frente e o tronco cai para trás.
    if (!wasSliding && before > 0 && .6f*loss > upset) {
        upset = .6f*loss;
        way = -velocity/before;
    }
    velocity = gap <= most ? wish : velocity+change*(most/gap);
    sliding = loss > 0 || gap > most;
    if (upset > glm::length(lean)) {
        if (glm::length(lean) < .15f && upset > .15f) jolt = upset;
        lean = way*upset;
    }
    return true;
}

bool Footing::trip(vec2 way, float stroll) {
    if (rest > 0 || glm::length(velocity) <= hurried*stroll || way == vec2(0)) return false;
    stumble = limp;
    rest = apart;
    lean = glm::normalize(way);
    jolt = 1;
    return true;
}

float Footing::along(const Room& room, float wetness, glm::vec3 feet, glm::vec3 next, float speed, float stroll,
                     float last, float width, float dt) {
    // Zera aqui, antes do tropeço, para que o `jolt` do tropeço deste passo sobreviva.
    jolt = 0;
    if (const float rate = glm::length(velocity); rate > last) velocity *= last/rate; // Parou ou bateu desde então.
    const vec2 to = xz(next-feet);
    if (to == vec2(0)) return speed;
    const vec2 way = glm::normalize(to);
    if (glm::length(velocity) > hurried*stroll && room.snag(feet,way*(speed*dt),width)) trip(way,stroll);
    if (stumble > 0) speed = std::min(speed,.5f*stroll);
    if (!step(way*speed,room.slip(feet,wetness),stroll,dt)) return speed;
    return std::clamp(glm::dot(velocity,way),0.f,glm::length(velocity));
}
} // namespace venn
