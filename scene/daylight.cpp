#include "vertex.hpp"
#include <embree4/rtcore.h>
#include <glm/glm.hpp>
#include <glm/packing.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

namespace {
using glm::vec3;
using venn::Vertex;
#include "daylight.slang"

struct Pane {
    vec3 center, horizontal, vertical;
};
static_assert(sizeof(Pane) == 36);
struct Lamp {
    vec3 position;
    float power, radius;
};
static_assert(sizeof(Lamp) == 20);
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

// Um raio liga o receptor a um triângulo. Reutilizar a ligação nas quatro
// fontes e nas três iterações sem guardar posições ou repetir interseções.
struct Link {
    uint32_t triangle, barycentric;
};

uint32_t pack(vec3 light) {
    return glm::packUnorm4x8(glm::vec4(glm::sqrt(light),0.f));
}

// Onde uma peça atravessa outra, os vértices enterrados recebem a luz do outro lado,
// e a interpolação a traz para a face visível. Eles passam a repetir os vizinhos da mesma face.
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

// Cubo ambiente em cada célula de 25 cm no térreo, onde há objetos móveis.
// O alfa no plano do dia guarda o céu visível.
using Light = glm::mat4x3;
void volume(RTCScene scene, const uint32_t* indices, const Light* source, const Pane* windows,
            uint32_t panes, glm::uvec3 grid, uint32_t* data, const float* limits, const uint8_t* cellMask) {
    constexpr int rays = 256;
    std::array<vec3,rays> sphere;
    for (int j = 0; j < rays; ++j) {
        float y = (2.f*j+1)/rays - 1.f, r = std::sqrt(1.f-y*y), a = j*2.39996323f;
        sphere[j] = {r*std::cos(a),y,r*std::sin(a)};
    }
    uint32_t cells = grid.x*grid.y*grid.z;
    #pragma omp parallel for schedule(static)
    for (uint32_t i = 0; i < cells; ++i) {
        if (cellMask && !cellMask[i]) continue;
        vec3 p = vec3(limits[0],0.f,limits[1]) + .125f + .25f*vec3(i%grid.x,i/grid.x%grid.y,i/(grid.x*grid.y));
        Light sum[6];
        for (auto& s : sum) s = Light(0.f);
        for (vec3 d : sphere) {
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
        for (int face = 0; face < 6; ++face) {
            Vertex v{.position = p, .normal = vec3(0.f)};
            v.normal[face/2] = face%2 ? -1.f : 1.f;
            float sky = 0;
            for (uint32_t j = 0; j < panes; ++j) sky += skylight(scene,v,windows[j]);
            for (int k = 0; k < 4; ++k) {
                auto light = sum[face][k]*(4.f/rays);
                data[(6*k + face)*cells + i] = glm::packUnorm4x8(glm::vec4(glm::sqrt(light),k == 0 ? sky : 0.f));
            }
        }
    }
}
}

// Leitura direta dos arrays contíguos do bake; o vidro não entra na BVH.
extern "C" int bake_daylight(Vertex* vertices, uint32_t count, const uint32_t* indices, uint32_t triangles,
                             const Pane* windows, uint32_t panes, const vec3* towardSun,
                             const Lamp* lamp, uint32_t lamps, const vec3* reflectance,
                             const glm::uvec3* grid, uint32_t* field, const float* limits,
                             const uint8_t* vertexMask, const uint8_t* cellMask) {
    auto device = rtcNewDevice(nullptr);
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

    constexpr size_t samples = 64;
    std::array<vec3,samples> hemisphere;
    for (size_t i = 0; i < hemisphere.size(); ++i) {
        float r2 = (float(i)+.5f)/hemisphere.size(), a = i*2.39996323f;
        hemisphere[i] = {std::sqrt(r2)*std::cos(a),std::sqrt(r2)*std::sin(a),std::sqrt(1.f-r2)};
    }
    vec3 sun[3];
    for (int k = 0; k < 3; ++k) sun[k] = glm::normalize(towardSun[k]);
    auto direct = std::make_unique_for_overwrite<Light[]>(count);
    auto outgoing = std::make_unique_for_overwrite<Light[]>(count);
    auto next = std::make_unique_for_overwrite<Light[]>(count);
    auto local = std::make_unique_for_overwrite<vec3[]>(count);
    auto links = std::make_unique_for_overwrite<Link[]>(size_t(count)*samples);
    auto buried = std::make_unique_for_overwrite<uint8_t[]>(count);
    #pragma omp parallel for schedule(dynamic,256)
    for (uint32_t i = 0; i < count; ++i) {
        auto& v = vertices[i];
        float light = 0;
        const bool outside = v.position.x < limits[0] || v.position.x > limits[2] ||
                             v.position.z < limits[1] || v.position.z > limits[3] || v.position.y > limits[4];
        if (!outside)
            for (uint32_t j = 0; j < panes; ++j) light += skylight(scene,v,windows[j]);
        const vec3 n = v.normal, p = v.position + n*.001f;
        for (int k = 0; k < 3; ++k) {
            vec3 incident = light * skyColor(k);
            float cosine = glm::dot(n,sun[k]);
            if (cosine > 0) {
                auto r = ray(p, sun[k], 36.f);
                rtcOccluded1(scene,&r);
                if (r.tfar >= 0) incident += cosine * sunColor(k);
            }
            direct[i][k] = reflectance[i] * incident;
        }
        // Começar fora da cúpula, com a mesma exclusão do cubo de sombras.
        vec3 delta = p - lamp->position;
        float major = std::max(std::abs(delta.x), std::max(std::abs(delta.y),std::abs(delta.z)));
        vec3 bulb(0.f);
        if (major > lamp->radius && glm::dot(n,delta) < 0) {
            auto r = ray(lamp->position,delta,.9999f);
            r.tnear = lamp->radius / major;
            rtcOccluded1(scene,&r);
            if (r.tfar >= 0) {
                vec3 l = -glm::normalize(delta);
                float transmission = .32f + .68f*glm::smoothstep(.32f,.78f,std::abs(l.y));
                bulb = tungsten * (lamp->power * transmission * glm::dot(n,l) / (.07f + glm::dot(delta,delta)));
            }
        }
        // As luminárias fixas compartilham o circuito. Só o abajur da sala
        // repete o teste de visibilidade por pixel em tempo real.
        vec3 fixed(0.f);
        for (uint32_t j = 1; j < lamps; ++j) {
            auto d = p - lamp[j].position;
            float d2 = glm::dot(d,d);
            if (d2 > 49.f || glm::dot(n,d) >= 0) continue;
            float radius = lamp[j].radius;
            float distance = std::sqrt(d2);
            auto r = ray(lamp[j].position,d,.9999f);
            r.tnear = radius / distance;
            if (distance > radius) rtcOccluded1(scene,&r);
            if (r.tfar < 0) continue;
            fixed += tungsten * (lamp[j].power * -glm::dot(n,d) / (distance * (.16f + d2)));
        }
        local[i] = fixed;
        direct[i][3] = reflectance[i] * (bulb + fixed);

        vec3 u = glm::normalize(glm::cross(std::abs(n.y) < .95f ? vec3(0,1,0) : vec3(1,0,0), n));
        vec3 w = glm::cross(n,u);
        auto link = links.get() + i*samples;
        float blocked = 0;
        int inner = 0;
        for (vec3 h : hemisphere) {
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
        v.sky = light;
        if (outside)
            for (int k = 0; k < 3; ++k) direct[i][k] += reflectance[i] * (light * skyColor(k));
        v.occlusion *= 1.f - .84f*blocked/hemisphere.size();
    }

    // Jacobi: cada iteração lê apenas a radiância de saída anterior.
    // O termo direto entra uma vez por caminho; o receptor só aplica o
    // próprio albedo no shader para manter intacto o detalhe das texturas.
    constexpr int bounces = 3;
    for (int pass = 1; pass <= bounces; ++pass) {
        const auto* source = pass == 1 ? direct.get() : outgoing.get();
        #pragma omp parallel for schedule(static)
        for (uint32_t i = 0; i < count; ++i) {
            // A luz pode vir de outros cômodos. Só a última recepção é local.
            if (pass == bounces && vertexMask && !vertexMask[i]) continue;
            Light incoming(0.f);
            const auto* row = links.get() + i*samples;
            for (size_t j = 0; j < samples; ++j) {
                if (row[j].triangle == RTC_INVALID_GEOMETRY_ID) continue;
                const auto* face = indices + 3*row[j].triangle;
                auto ab = glm::unpackUnorm2x16(row[j].barycentric);
                float c = std::max(0.f,1.f-ab.x-ab.y);
                incoming += source[face[0]]*c + source[face[1]]*ab.x + source[face[2]]*ab.y;
            }
            incoming *= 1.f/samples;
            if (pass != bounces) {
                for (int k = 0; k < 4; ++k)
                    next[i][k] = direct[i][k] + reflectance[i]*incoming[k];
            } else {
                auto& v = vertices[i];
                v.day = pack(incoming[0]);
                v.dusk = pack(incoming[1]);
                v.night = pack(incoming[2]);
                v.lamp = pack(incoming[3] + local[i]);
            }
        }
        if (pass != bounces) outgoing.swap(next);
    }
    unbury(vertices,count,indices,triangles,buried.get(),vertexMask);
    volume(scene,indices,outgoing.get(),windows,panes,*grid,field,limits,cellMask);
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
    return 0;
}
