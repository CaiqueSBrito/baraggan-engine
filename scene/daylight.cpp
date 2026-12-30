#include "daylight.hpp"
#include <embree4/rtcore.h>
#include <glm/glm.hpp>
#include <glm/packing.hpp>
#include <meshoptimizer.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <omp.h>
#include <string>
#include <span>
#include <vector>

namespace {
using glm::vec3;
using venn::Vertex;
#include "daylight.slang"

constexpr float pi = std::numbers::pi_v<float>;

RTCRay ray(vec3 p, vec3 d, float end) {
    return {p.x,p.y,p.z,.0008f, d.x,d.y,d.z,0, end,~0u,0,0};
}

// Integração sobre a área dos vidros. O peso converte a área de cada
// amostra em ângulo sólido; somente os raios livres alcançam o exterior.
float skylight(RTCScene scene, const Vertex& v, const Pane& pane) {
    const vec3 area = glm::cross(pane.horizontal, pane.vertical);
    const vec3 center = pane.center - v.position;
    const float projected = -glm::dot(area,center);
    if (projected <= 0) return 0;
    const bool linen = v.layer == 1;
    if (!linen && glm::dot(center,v.normal) + std::abs(glm::dot(pane.horizontal,v.normal))
        + std::abs(glm::dot(pane.vertical,v.normal)) <= 0) return 0;
    float sum = 0;
    const float distance2 = glm::dot(center,center);
    const int count = distance2 < 25 ? 64 : distance2 < 81 ? 16 : 8;
    for (int i = 0; i < count; ++i) {
        // Látice de baixa discrepância, idêntica nos dois lados de cada costura de UV.
        float u = (2.f*i+1)/count - 1.f, w = (2.f*((i*39)%count)+1)/count - 1.f;
        vec3 d = center + pane.horizontal*u + pane.vertical*w;
        float cosine = glm::dot(v.normal,d);
        if (cosine <= 0 && !linen) continue;
        float side = cosine < 0 ? -1.f : 1.f;
        float d2 = glm::dot(d,d);
        auto r = ray(v.position + v.normal*(.001f*side),d,1.f + .08f/std::sqrt(d2));
        rtcOccluded1(scene,&r);
        if (r.tfar < 0) continue;
        float sky = .67f + .33f*d.y/std::sqrt(d2);
        sum += sky * std::max(cosine,-.32f*cosine) / (d2*d2);
    }
    return std::min(1.f, sum * projected * (4.f/(count*pi)));
}

// Céu que o vidro joga no ar para dentro e para baixo: um facho largo a 35 graus do horizonte.
float shaft(RTCScene scene, vec3 position, const Pane& pane) {
    const vec3 area = glm::cross(pane.horizontal,pane.vertical), inward = glm::normalize(area);
    const float depth = glm::dot(inward,position - pane.center);
    if (depth < -.25f) return 0;
    // Junto ao vidro, dos dois lados, vale a luz de 20 cm para dentro: a interpolação não apaga a janela.
    position += inward*std::max(0.f,.2f - depth);
    const vec3 center = pane.center - position, aim = glm::normalize(vec3(0,.57f,0) - .82f*inward);
    const float distance2 = glm::dot(center,center);
    const int count = distance2 < 25 ? 64 : distance2 < 81 ? 16 : 8;
    float sum = 0;
    for (int i = 0; i < count; ++i) {
        float u = (2.f*i+1)/count - 1.f, w = (2.f*((i*39)%count)+1)/count - 1.f;
        vec3 d = center + pane.horizontal*u + pane.vertical*w;
        float d2 = glm::dot(d,d), away = std::sqrt(d2);
        auto r = ray(position,d,1.f + .08f/away);
        rtcOccluded1(scene,&r);
        if (r.tfar < 0) continue;
        float lobe = std::max(0.f,glm::dot(d,aim)/away);
        lobe *= lobe; lobe *= lobe; lobe *= lobe; lobe *= lobe; lobe *= lobe;
        sum -= (.08f + 3.f*lobe)*glm::dot(d,inward)/(d2*away);
    }
    return sum*4.f*glm::length(area)/count;
}

// Um raio liga o receptor a um triângulo. Reutilizar a ligação nas quatro
// fontes e nas três iterações sem guardar posições ou repetir interseções.
struct Link {
    uint32_t triangle, barycentric;
};

uint32_t pack(vec3 light) {
    return glm::packUnorm4x8(glm::vec4(glm::sqrt(light),0.f));
}

// Cubo ambiente em cada célula de 25 cm no térreo, onde há objetos móveis.
// O alfa do plano do dia guarda o céu visível; o do entardecer, a raiz da luz de janela no ar.
using Light = glm::mat4x3;
void volume(RTCScene scene, const uint32_t* indices, const Light* source, std::span<const std::vector<Pane>> windows,
            glm::uvec3 grid, uint32_t* data, std::span<const Volume> volumes, const uint8_t* cellMask) {
    constexpr int rays = 256;
    std::array<vec3,rays> around;
    for (int j = 0; j < rays; ++j) around[j] = sphere(j,rays);
    uint32_t cells = grid.x*grid.y*grid.z;
    #pragma omp parallel for schedule(static)
    for (uint32_t i = 0; i < cells; ++i) {
        if (cellMask && !cellMask[i]) continue;
        const uint32_t x = i%grid.x, z = i/(grid.x*grid.y);
        const auto* place = &volumes.back();
        while (place->at > x) --place;
        if (z >= place->depth) {
            for (int plane = 0; plane < 24; ++plane) data[plane*cells + i] = 0;
            continue;
        }
        vec3 p = vec3(place->left,0.f,place->front) + .125f + .25f*vec3(x-place->at,i/grid.x%grid.y,z);
        Light sum[6];
        for (auto& s : sum) s = Light(0.f);
        for (vec3 d : around) {
            RTCRayHit h{};
            h.ray = ray(p,d,12.f);
            h.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            rtcIntersect1(scene,&h);
            if (h.hit.geomID == RTC_INVALID_GEOMETRY_ID) continue;
            const auto* f = indices + 3*h.hit.primID;
            Light radiance = source[f[0]]*(1.f-h.hit.u-h.hit.v) + source[f[1]]*h.hit.u + source[f[2]]*h.hit.v;
            for (int axis = 0; axis < 3; ++axis)
                sum[2*axis + (d[axis] < 0)] += radiance*std::abs(d[axis]);
        }
        float air = 0;
        for (const auto& pane : windows[place-volumes.data()]) air += shaft(scene,p,pane);
        for (int face = 0; face < 6; ++face) {
            Vertex v{.position = p, .normal = vec3(0.f)};
            v.normal[face/2] = face%2 ? -1.f : 1.f;
            float sky = 0;
            for (const auto& pane : windows[place-volumes.data()]) sky += skylight(scene,v,pane);
            for (int k = 0; k < 4; ++k) {
                auto light = sum[face][k]*(4.f/rays);
                data[(6*k + face)*cells + i] = glm::packUnorm4x8(glm::vec4(glm::sqrt(light),k == 0 ? sky : k == 1 ? std::sqrt(air) : 0.f));
            }
        }
    }
}
}

vec3 hemisphere(int i, int count) {
    const float r2 = (float(i)+.5f)/count, a = i*2.39996323f;
    return {std::sqrt(r2)*std::cos(a),std::sqrt(r2)*std::sin(a),std::sqrt(1.f-r2)};
}

vec3 sphere(int i, int count) {
    const float y = (2.f*i+1)/count - 1.f, r = std::sqrt(1.f-y*y), a = i*2.39996323f;
    return {r*std::cos(a),y,r*std::sin(a)};
}

std::vector<std::vector<Pane>> glassOf(std::span<const Volume> volumes, std::span<const Pane> windows) {
    std::vector<std::vector<Pane>> glass(volumes.size());
    for (const auto& pane : windows) {
        const bool owned = std::ranges::any_of(volumes,[&](const Volume& at) { return at.holds(pane.center); });
        for (size_t at = 0; at < volumes.size(); ++at)
            if (!owned || volumes[at].holds(pane.center)) glass[at].push_back(pane);
    }
    return glass;
}

void unbury(Vertex* vertices, uint32_t count, const uint32_t* indices, uint32_t triangles,
            uint8_t* buried, const uint8_t* mask) {
    struct Sum {
        glm::vec4 light[4]{};
        float occlusion = 0, sky = 0, weight = 0;
    };
    std::vector<uint32_t> slot(count,~0u), list;
    for (uint32_t i = 0; i < count; ++i)
        if (buried[i] && (!mask || mask[i])) {
            slot[i] = uint32_t(list.size());
            list.push_back(i);
        }
    std::vector<Sum> sums(list.size());
    constexpr int rings = 3;
    for (int ring = 0; ring < rings; ++ring) {
        std::ranges::fill(sums,Sum{});
        for (uint32_t t = 0; t < 3*triangles; ++t) {
            const uint32_t to = indices[t];
            if (slot[to] == ~0u || !buried[to]) continue;
            for (uint32_t j = 1; j < 3; ++j) {
                const uint32_t from = indices[t - t%3 + (t+j)%3];
                if (buried[from] || (mask && !mask[from])) continue;
                auto& sum = sums[slot[to]];
                const auto& v = vertices[from];
                const uint32_t packed[] {v.day,v.dusk,v.night,v.lamp};
                for (int k = 0; k < 4; ++k) sum.light[k] += glm::unpackUnorm4x8(packed[k]);
                sum.occlusion += v.occlusion;
                sum.sky += v.sky;
                ++sum.weight;
            }
        }
        for (size_t i = 0; i < list.size(); ++i) {
            const auto& sum = sums[i];
            if (sum.weight == 0) continue;
            auto& v = vertices[list[i]];
            uint32_t* const packed[] {&v.day,&v.dusk,&v.night,&v.lamp};
            for (int k = 0; k < 4; ++k) *packed[k] = glm::packUnorm4x8(sum.light[k]/sum.weight);
            v.occlusion = sum.occlusion/sum.weight;
            v.sky = sum.sky/sum.weight;
            buried[list[i]] = 0;
        }
    }
}

// Leitura direta dos arrays contíguos do bake; o vidro não entra na BVH.
// Os vértices a partir de `yard` são do exterior. Neles o canal das lâmpadas guarda só os postes, as `posts`
// últimas luzes, que apontam para baixo e seguem a hora da rua, não a energia de uma casa.
// `group` diz em que rodada cada vértice é resolvido: o grupo 0 é o comum e vem primeiro; cada casa de um bairro
// é um dos outros e rebate a luz do que já foi resolvido. Só um grupo por vez guarda ligações, que são a maior
// parte da memória. De `groups` em diante o vértice só recebe luz, sem rebatê-la. `progress` recebe a parcela feita.
extern "C" int bake_daylight(Vertex* vertices, uint32_t count, uint32_t yard,
                             const uint8_t* group, uint32_t groups, const uint32_t* indices, uint32_t triangles,
                             const Pane* windows, uint32_t panes, const vec3* towardSun,
                             const Lamp* lamp, uint32_t lamps, uint32_t posts, const vec3* reflectance,
                             const glm::uvec3* grid, uint32_t* field, const Volume* places, uint32_t placeCount,
                             const uint8_t* vertexMask, const uint8_t* cellMask, void (*progress)(float)) {
    const auto budget = "threads=" + std::to_string(omp_get_max_threads());
    auto device = rtcNewDevice(budget.c_str());
    if (!device) return -1;
    auto scene = rtcNewScene(device);
    auto mesh = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
    rtcSetSharedGeometryBuffer(mesh,RTC_BUFFER_TYPE_VERTEX,0,RTC_FORMAT_FLOAT3,vertices,0,sizeof(Vertex),count);
    rtcSetSharedGeometryBuffer(mesh,RTC_BUFFER_TYPE_INDEX,0,RTC_FORMAT_UINT3,indices,0,3*sizeof(uint32_t),triangles);
    rtcCommitGeometry(mesh);
    rtcAttachGeometry(scene,mesh);
    rtcReleaseGeometry(mesh);
    rtcCommitScene(scene);
    if (auto error = rtcGetDeviceError(device); error != RTC_ERROR_NONE) {
        rtcReleaseScene(scene);
        rtcReleaseDevice(device);
        return error;
    }

    const std::span volumes(places,placeCount);
    const auto glass = glassOf(volumes,{windows,panes});
    constexpr size_t samples = 64;
    std::array<vec3,samples> dome;
    for (size_t i = 0; i < samples; ++i) dome[i] = hemisphere(int(i),samples);
    vec3 sun[3];
    for (int k = 0; k < 3; ++k) sun[k] = glm::normalize(towardSun[k]);
    auto outgoing = std::make_unique_for_overwrite<Light[]>(count);
    auto buried = std::make_unique<uint8_t[]>(count);

    // Quem ainda não foi resolvido entra com uma estimativa da luz que vem de fora.
    #pragma omp parallel for schedule(dynamic,256)
    for (uint32_t i = 0; i < count; ++i) {
        if (group[i] == 0) continue;
        auto& v = vertices[i];
        const vec3 n = v.normal;
        float sky = 0;
        const vec3 p = v.position + n*.001f;
        const vec3 u = glm::normalize(glm::cross(std::abs(n.y) < .95f ? vec3(0,1,0) : vec3(1,0,0), n));
        const vec3 w = glm::cross(n,u);
        for (size_t j = 0; j < samples; j += 4) {
            RTCRayHit hit{};
            hit.ray = ray(p, u*dome[j].x + w*dome[j].y + n*dome[j].z, 32.f);
            hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            rtcIntersect1(scene,&hit);
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID && hit.ray.dir_y > 0)
                sky += (.67f + .33f*hit.ray.dir_y)/(samples/4);
        }
        for (int k = 0; k < 3; ++k) {
            vec3 incident = sky * skyColor(k);
            float cosine = glm::dot(n,sun[k]);
            if (cosine > 0) {
                auto r = ray(v.position + n*.001f, sun[k], 36.f);
                rtcOccluded1(scene,&r);
                if (r.tfar >= 0) incident += cosine * sunColor(k);
            }
            outgoing[i][k] = reflectance[i] * incident;
        }
        outgoing[i][3] = vec3(0.f);
    }

    std::vector<uint32_t> order;
    uint64_t passed = 0;
    for (uint32_t turn = 0; turn < groups; ++turn) {
        if (progress) progress(.1f+.8f*float(passed)/float(count));
        order.clear();
        for (uint32_t i = 0; i < count; ++i) if (group[i] == turn) order.push_back(i);
        const auto solved = uint32_t(order.size());
        passed += solved;
        auto next = std::make_unique_for_overwrite<Light[]>(solved);
        auto links = std::make_unique_for_overwrite<Link[]>(size_t(solved)*samples);
        #pragma omp parallel for schedule(dynamic,256)
        for (uint32_t k = 0; k < solved; ++k) {
            const uint32_t i = order[k];
            auto& v = vertices[i];
            float light = 0;
            const auto home = std::ranges::find_if(volumes,[&](const Volume& at) { return at.holds(v.position); });
            const bool outside = home == volumes.end();
            if (!outside)
                for (const auto& pane : glass[home-volumes.begin()]) light += skylight(scene,v,pane);
            const vec3 n = v.normal, p = v.position + n*.001f;
            for (int k = 0; k < 3; ++k) {
                vec3 incident = light * skyColor(k);
                float cosine = glm::dot(n,sun[k]);
                if (cosine > 0) {
                    auto r = ray(p, sun[k], 36.f);
                    rtcOccluded1(scene,&r);
                    if (r.tfar >= 0) incident += cosine * sunColor(k);
                }
                outgoing[i][k] = reflectance[i] * incident;
            }
            // Começar fora da cúpula, com a mesma exclusão do cubo de sombras.
            vec3 delta = p - lamp->position;
            float major = std::max(std::abs(delta.x), std::max(std::abs(delta.y),std::abs(delta.z)));
            vec3 bulb(0.f);
            const bool street = i >= yard;
            if (!street && major > lamp->radius && glm::dot(n,delta) < 0) {
                auto r = ray(lamp->position,delta,.9999f);
                r.tnear = lamp->radius / major;
                rtcOccluded1(scene,&r);
                if (r.tfar >= 0) {
                    vec3 l = -glm::normalize(delta);
                    float transmission = .32f + .68f*glm::smoothstep(.32f,.78f,std::abs(l.y));
                    bulb = tungsten * (lamp->power * transmission * glm::dot(n,l) / (.07f + glm::dot(delta,delta)));
                }
            }
            // A chegada direta de todas as luzes é calculada por pixel em tempo real;
            // aqui ela só alimenta os rebatimentos.
            vec3 fixed(0.f);
            for (uint32_t j = street ? lamps : 1; j < (street ? lamps+posts : lamps); ++j) {
                auto d = p - lamp[j].position;
                float d2 = glm::dot(d,d);
                if (d2 > (street ? 196.f : 49.f) || glm::dot(n,d) >= 0) continue;
                if (street && -d.y < .3f*std::sqrt(d2)) continue; // Fora do cone do poste.
                float radius = lamp[j].radius;
                float distance = std::sqrt(d2);
                auto r = ray(lamp[j].position,d,.9999f);
                r.tnear = radius / distance;
                if (distance > radius) rtcOccluded1(scene,&r);
                if (r.tfar < 0) continue;
                fixed += tungsten * (lamp[j].power * -glm::dot(n,d) / (distance * (.16f + d2)));
            }
            outgoing[i][3] = reflectance[i] * (bulb + fixed);

            vec3 u = glm::normalize(glm::cross(std::abs(n.y) < .95f ? vec3(0,1,0) : vec3(1,0,0), n));
            vec3 w = glm::cross(n,u);
            auto link = links.get() + size_t(k)*samples;
            float blocked = 0;
            int inner = 0;
            for (vec3 h : dome) {
                RTCRayHit hit{};
                hit.ray = ray(p, u*h.x + w*h.y + n*h.z, 32.f);
                hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
                rtcIntersect1(scene,&hit);
                link->triangle = hit.hit.geomID == RTC_INVALID_GEOMETRY_ID ? RTC_INVALID_GEOMETRY_ID : hit.hit.primID;
                if (link->triangle != RTC_INVALID_GEOMETRY_ID)
                    link->barycentric = glm::packUnorm2x16({hit.hit.u,hit.hit.v});
                ++link;
                if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                    if (outside && hit.ray.dir_y > 0) light += (.67f + .33f*hit.ray.dir_y)/samples;
                    continue;
                }
                float near = std::max(0.f,1.f - hit.ray.tfar/.46f);
                blocked += near*near;
                const auto& seen = vertices[indices[3*hit.hit.primID]].normal;
                inner += glm::dot(seen,vec3(hit.ray.dir_x,hit.ray.dir_y,hit.ray.dir_z)) > 0;
            }
            buried[i] = inner*4 >= int(samples);
            if (!vertexMask || vertexMask[i]) {
                v.sky = light;
                if (outside)
                    for (int k = 0; k < 3; ++k) outgoing[i][k] += reflectance[i] * (light * skyColor(k));
                v.occlusion *= 1.f - .84f*blocked/samples;
            }
        }

        // Jacobi: cada iteração lê apenas a radiância de saída anterior e acumula o
        // rebote. O termo direto entra uma vez por caminho; o receptor só aplica o
        // próprio albedo no shader para manter intacto o detalhe das texturas.
        constexpr int bounces = 3;
        for (int pass = 1; pass <= bounces; ++pass) {
            #pragma omp parallel for schedule(static)
            for (uint32_t k = 0; k < solved; ++k) {
                const uint32_t i = order[k];
                // A luz pode vir de outros cômodos. Só a última recepção é local.
                if (pass == bounces && vertexMask && !vertexMask[i]) continue;
                Light incoming(0.f);
                const auto* row = links.get() + size_t(k)*samples;
                for (size_t j = 0; j < samples; ++j) {
                    if (row[j].triangle == RTC_INVALID_GEOMETRY_ID) continue;
                    const auto* face = indices + 3*row[j].triangle;
                    auto ab = glm::unpackUnorm2x16(row[j].barycentric);
                    float c = std::max(0.f,1.f-ab.x-ab.y);
                    incoming += outgoing[face[0]]*c + outgoing[face[1]]*ab.x + outgoing[face[2]]*ab.y;
                }
                incoming *= 1.f/samples;
                if (pass != bounces) {
                    for (int k2 = 0; k2 < 4; ++k2)
                        next[k][k2] = outgoing[i][k2] + reflectance[i]*incoming[k2];
                } else {
                    auto& v = vertices[i];
                    v.day = pack(incoming[0]);
                    v.dusk = pack(incoming[1]);
                    v.night = pack(incoming[2]);
                    v.lamp = pack(incoming[3]);
                }
            }
            if (pass == bounces) break;
            #pragma omp parallel for schedule(static)
            for (uint32_t k = 0; k < solved; ++k) outgoing[order[k]] = next[k];
        }
    }
    if (progress) progress(.9f);
    unbury(vertices,count,indices,triangles,buried.get(),vertexMask);
    #pragma omp parallel for schedule(dynamic,256)
    for (uint32_t i = 0; i < count; ++i) {
        if (group[i] < groups || (vertexMask && !vertexMask[i])) continue;
        auto& v = vertices[i];
        const vec3 n = v.normal, p = v.position + n*.001f;
        const vec3 u = glm::normalize(glm::cross(std::abs(n.y) < .95f ? vec3(0,1,0) : vec3(1,0,0), n));
        const vec3 w = glm::cross(n,u);
        float light = 0, blocked = 0;
        Light incoming(0.f);
        for (vec3 h : dome) {
            RTCRayHit hit{};
            hit.ray = ray(p, u*h.x + w*h.y + n*h.z, 32.f);
            hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            rtcIntersect1(scene,&hit);
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
                if (hit.ray.dir_y > 0) light += (.67f + .33f*hit.ray.dir_y)/samples;
                continue;
            }
            const float near = std::max(0.f,1.f - hit.ray.tfar/.46f);
            blocked += near*near;
            const auto* face = indices + 3*hit.hit.primID;
            incoming += outgoing[face[0]]*(1.f-hit.hit.u-hit.hit.v) + outgoing[face[1]]*hit.hit.u + outgoing[face[2]]*hit.hit.v;
        }
        incoming *= 1.f/samples;
        v.sky = light;
        v.occlusion *= 1.f - .84f*blocked/samples;
        v.day = pack(incoming[0]);
        v.dusk = pack(incoming[1]);
        v.night = pack(incoming[2]);
        v.lamp = pack(incoming[3]);
    }
    volume(scene,indices,outgoing.get(),glass,*grid,field,volumes,cellMask);
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
    return 0;
}

extern "C" size_t simplify_hlod(uint32_t* destination, const uint32_t* indices, size_t count,
                                const Vertex* vertices, size_t vertexCount) {
    const float weights[] = {1.f, 1.f, 1.f, .15f, .15f};
    const size_t targetCount = std::max(size_t{3}, (count / 2 / 3) * 3);
    return meshopt_simplifyWithAttributes(
        destination, indices, count, &vertices[0].position.x, vertexCount, sizeof(Vertex),
        &vertices[0].normal.x, sizeof(Vertex), weights, 5, nullptr, targetCount, .025f,
        meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute, nullptr);
}

// Refletância linear difusa do texel sob cada vértice. `maps` traz as cores de todas as camadas e, depois, as
// normais, que guardam no alfa quanto a superfície é metálica.
extern "C" void surface_reflectance(const Vertex* vertices, uint32_t count, const uint8_t* const* maps,
                                    uint32_t layers, uint32_t size, vec3* output) {
    std::array<float,256> decode;
    for (int i = 0; i < 256; ++i) {
        const float v = float(i)/255.f;
        decode[i] = v <= .04045f ? v/12.92f : std::pow((v+.055f)/1.055f,2.4f);
    }
    #pragma omp parallel for schedule(static)
    for (uint32_t i = 0; i < count; ++i) {
        const auto& v = vertices[i];
        const auto wrap = [&](float t) { t *= float(size); return uint32_t(std::min(t - std::floor(t/float(size))*float(size),float(size-1))); };
        const size_t at = 4*(size_t(wrap(v.uv.y))*size + wrap(v.uv.x)), layer = size_t(v.layer);
        const uint8_t* color = maps[layer] + at;
        output[i] = vec3(decode[color[0]],decode[color[1]],decode[color[2]])*(1.f-float(maps[layers+layer][at+3])/255.f);
    }
}
