#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstdint>

namespace venn {
// VIG6: intervalos contíguos de índices, em coordenadas de repouso.
struct Batch {
    glm::vec3 center, half;
    uint32_t end, motion;
};
static_assert(sizeof(Batch) == 32);

struct Bounds {
    glm::vec3 center, half;

    void place(const Batch& b, glm::vec4 pose) {
        const glm::mat2 rotation{{pose.x,pose.y},{-pose.y,pose.x}};
        auto c = rotation * glm::vec2(b.center.x,b.center.z) + glm::vec2(pose.z,pose.w);
        auto r = glm::abs(rotation[0])*b.half.x + glm::abs(rotation[1])*b.half.z;
        center = {c.x,b.center.y,c.y};
        half = {r.x,b.half.y,r.y};
    }
};

struct Frustum {
    std::array<glm::vec4,6> planes;

    explicit Frustum(const glm::mat4& vp) {
        // Em Vulkan o plano próximo é z = 0, não z = -w.
        auto r = glm::transpose(vp);
        planes = {r[3]+r[0],r[3]-r[0],r[3]+r[1],r[3]-r[1],r[2],r[3]-r[2]};
    }
    bool sees(const Bounds& box) const {
        for (const auto& p : planes) {
            glm::vec3 n(p);
            if (glm::dot(n,box.center) + p.w + glm::dot(glm::abs(n),box.half) < 0) return false;
        }
        return true;
    }
};
}
