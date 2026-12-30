#include "screen_lights.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace venn {
namespace {
constexpr float around = 40;      // m fora da visão em que a luz ainda conta, para o reflexo do ambiente
constexpr float bulbReach = .45f; // m em que uma luz apagada escurece o próprio bulbo; repetido em room.frag.slang
constexpr float bulbSight = 60;   // m até onde isso se nota
constexpr float fadeSeconds = .35f;
}

void ScreenLights::choose(const RoomLights& room, const View& view, const Frustum& frustum, float reach, float dt, bool cut) {
    const size_t count = room.lights.size();
    if (presence.size() != count) {
        presence.assign(count,0);
        was.assign(count,0);
        begun.assign(count,0);
        cut = true;
    }
    ranked.clear();
    dark.clear();
    chosen.clear();
    for (size_t i = 0; i < count; ++i) {
        const glm::vec3 place(room.lights[i]);
        // Farol apagado não entra como luz apagada: fica fora da escolha.
        if (int(i) >= room.roaming && room.lights[i].w <= 0) {
            presence[i] = was[i] = begun[i] = 0;
            continue;
        }
        const float level = room.lit(view,int(i)), away = glm::distance(place,view.eye), range = room.lightColors[i].w;
        begun[i] = level > 0 && !was[i];
        was[i] = level > 0;
        if (level <= 0) {
            presence[i] = 0;
            if (away < bulbSight) dark.emplace_back(away,int(i));
            continue;
        }
        // A principal acesa tem mapa e soma próprios.
        if (int(i) == room.mainLight) continue;
        if (away-range > reach) { presence[i] = 0; continue; }
        const bool inside = frustum.sees({place,glm::vec3(range)});
        if (!inside && away-range > around) { presence[i] = 0; continue; }
        // Quem já está na tela só perde a vaga para uma luz claramente mais próxima.
        ranked.emplace_back((away+(inside ? 0.f : around))*(presence[i] > 0 ? .85f : 1.f),int(i));
    }
    const bool contested = ranked.size() > litLimit;
    if (contested) std::ranges::nth_element(ranked,ranked.begin()+litLimit);
    const float step = cut || !contested ? 1.f : dt/fadeSeconds;
    size_t leaving = 0;
    for (size_t k = 0; k < ranked.size(); ++k) {
        const int i = ranked[k].second;
        auto& shown = presence[i];
        if (k < litLimit) shown = std::min(1.f,shown+(begun[i] ? 1.f : step));
        else shown = leaving < leavingLimit ? std::max(0.f,shown-step) : 0.f;
        if (shown <= 0) continue;
        if (k >= litLimit) ++leaving;
        chosen.push_back({i,room.lights[i].w*room.lit(view,i)*shown,glm::distance(glm::vec3(room.lights[i]),view.eye)});
    }
    litCount = chosen.size();
    if (dark.size() > darkLimit) {
        std::ranges::nth_element(dark,dark.begin()+darkLimit);
        dark.resize(darkLimit);
    }
    for (const auto& [away,i] : dark) chosen.push_back({i,-1,away});
}

void ScreenLights::write(const RoomLights& room, glm::vec3 eye, std::span<const int16_t> cubes,
                         std::span<const float> strengths, bool shadows, const Buffer& target) {
    origin = (glm::floor(glm::vec2(eye.x,eye.z)/cell)-side*.5f)*cell;
    auto* lights = static_cast<Light*>(target.mapped);
    auto* cells = reinterpret_cast<uint32_t*>(static_cast<std::byte*>(target.mapped)+lightBytes);
    auto* items = cells+side*side;
    // Células cujo quadrado a luz alcança no plano do chão.
    const auto covered = [&](size_t k, auto&& visit) {
        const int i = chosen[k].light;
        const float range = k < litCount ? room.lightColors[i].w : bulbReach;
        const glm::vec2 centre = (glm::vec2(room.lights[i].x,room.lights[i].z)-origin)/cell;
        const float r = range/cell;
        const auto low = glm::max(glm::ivec2(glm::floor(centre-r)),glm::ivec2(0));
        const auto high = glm::min(glm::ivec2(glm::floor(centre+r)),glm::ivec2(side-1));
        for (int z = low.y; z <= high.y; ++z)
            for (int x = low.x; x <= high.x; ++x) {
                const auto gap = glm::max(glm::vec2(x,z)-centre,glm::max(centre-glm::vec2(x+1,z+1),glm::vec2(0)));
                if (glm::dot(gap,gap) < r*r) visit(z*side+x);
            }
    };
    counts.fill(0);
    for (size_t k = 0; k < chosen.size(); ++k) {
        // Com as sombras desligadas, todas valem inteiras.
        const int i = chosen[k].light, cube = shadows ? cubes[i] : 0;
        const float strength = shadows ? cube < 0 ? 0.f : strengths[i] : 1.f;
        const bool street = room.lightPublic[i];
        // Sem mapa de sombra, a luz de dentro de uma casa atravessaria a parede.
        const float power = k < litCount && !street ? chosen[k].power*strength : chosen[k].power;
        lights[k] = {glm::vec4(glm::vec3(room.lights[i]),power),room.lightColors[i],room.lightCones[i],
                     {float(cube),strength,float(street),0}};
        covered(k,[&](int c) { ++counts[c]; });
    }
    uint32_t total = 0;
    std::array<uint32_t,side*side> next;
    for (size_t c = 0; c < counts.size(); ++c) {
        if (total+counts[c] > itemLimit) counts[c] = 0;
        next[c] = total;
        cells[c] = total << 9 | counts[c];
        total += counts[c];
    }
    for (size_t k = 0; k < chosen.size(); ++k)
        covered(k,[&](int c) { if (counts[c]) items[next[c]++] = uint32_t(k); });
    check(vmaFlushAllocation(target.allocator,target.memory,0,VK_WHOLE_SIZE));
}
}
