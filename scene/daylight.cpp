#include "vertex.hpp"
#include <embree4/rtcore.h>
#include <glm/glm.hpp>
#include <glm/packing.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace {
using glm::vec3;
using venn::Vertex;
#include "daylight.glsl"

struct Pane {
    vec3 center, horizontal, vertical;
};
static_assert(sizeof(Pane) == 36);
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
    constexpr int count = 64;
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
}

// Leitura direta dos arrays contíguos do bake; o vidro não entra na BVH.
extern "C" int daylight(Vertex* vertices, uint32_t count, const uint32_t* indices, uint32_t triangles,
                         const Pane* windows, uint32_t panes, const vec3* towardSun, vec3* reflected) {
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

    std::array<vec3,64> hemisphere;
    for (size_t i = 0; i < hemisphere.size(); ++i) {
        float r2 = (float(i)+.5f)/hemisphere.size(), a = i*2.39996323f;
        hemisphere[i] = {std::sqrt(r2)*std::cos(a),std::sqrt(r2)*std::sin(a),std::sqrt(1.f-r2)};
    }
    const vec3 sun = glm::normalize(*towardSun);
    #pragma omp parallel for schedule(dynamic,256)
    for (uint32_t i = 0; i < count; ++i) {
        auto& v = vertices[i];
        float light = 0;
        for (uint32_t j = 0; j < panes; ++j) light += skylight(scene,v,windows[j]);
        v.sky = light;
        float cosine = glm::dot(v.normal,sun);
        vec3 incident = light * skylightColor;
        if (cosine > 0) {
            auto r = ray(v.position + v.normal*.001f, sun, 10.f);
            rtcOccluded1(scene,&r);
            if (r.tfar >= 0) incident += cosine * sunlight;
        }
        // Reutilizar a refletância linear como radiância de saída para a segunda passagem.
        reflected[i] *= incident;
    }

    // O primeiro impacto pode estar fora da tela. Interpolar a radiância dos
    // três vértices; os mesmos raios medem o contato de curto alcance.
    #pragma omp parallel for schedule(dynamic,256)
    for (uint32_t i = 0; i < count; ++i) {
        auto& v = vertices[i];
        vec3 n = v.normal, p = v.position + n*.001f;
        vec3 u = glm::normalize(glm::cross(std::abs(n.y) < .95f ? vec3(0,1,0) : vec3(1,0,0), n));
        vec3 w = glm::cross(n,u);
        vec3 bounce(0.f);
        float blocked = 0;
        for (vec3 h : hemisphere) {
            RTCRayHit hit{};
            hit.ray = ray(p, u*h.x + w*h.y + n*h.z, 10.f);
            hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            rtcIntersect1(scene,&hit);
            if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) continue;
            const auto* face = indices + 3*hit.hit.primID;
            float a = hit.hit.u, b = hit.hit.v;
            bounce += (1.f-a-b)*reflected[face[0]] + a*reflected[face[1]] + b*reflected[face[2]];
            float near = std::max(0.f,1.f - hit.ray.tfar/.46f);
            blocked += near*near;
        }
        v.occlusion *= 1.f - .84f*blocked/hemisphere.size();
        // A raiz preserva precisão nas sombras. O vertex shader lineariza antes de interpolar.
        v.bounce = glm::packUnorm4x8(glm::vec4(glm::sqrt(bounce / float(hemisphere.size())),0.f));
    }
    rtcReleaseScene(scene);
    rtcReleaseDevice(device);
    return 0;
}
