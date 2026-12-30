#pragma once

#include "../world/room_lights.hpp"
#include "gpu.hpp"
#include "../world/visibility.hpp"
#include <array>
#include <span>
#include <vector>

namespace venn {
// As luzes que o quadro soma, escolhidas entre todas as do mapa, e a grade que diz ao pixel
// quais delas alcançam o trecho de chão em que ele está.
class ScreenLights {
public:
    // Acesas ao mesmo tempo; as que ainda se apagam ao perder a vaga; apagadas, só para escurecer o bulbo.
    static constexpr size_t litLimit = 256, leavingLimit = 32, darkLimit = 64;
    static constexpr size_t capacity = litLimit+leavingLimit+darkLimit; // repetido em lights.slang
    static constexpr int side = 128;     // células; repetido em lights.slang
    static constexpr float cell = 4;     // m
    static constexpr size_t itemLimit = 1 << 16;
    struct Light {
        glm::vec4 position; // W: potência; negativa, apagada.
        glm::vec4 color;    // W: alcance em metros.
        glm::vec4 cone;
        glm::vec4 shadow;   // Cubo de sombra ou -1, quanto ele vale e luz da rua.
    };
    static constexpr vk::DeviceSize lightBytes = capacity*sizeof(Light);
    static constexpr vk::DeviceSize bytes = lightBytes+(side*side+itemLimit)*sizeof(uint32_t);
    static_assert(lightBytes%256 == 0); // Maior alinhamento que um buffer de armazenamento pode exigir.
    struct Chosen {
        int light;
        float power, away; // `away`: metros da vista até a luz.
    };

    // `reach`: metros até onde uma luz ainda conta. `cut`: a vista pulou, sem transição.
    void choose(const RoomLights& room, const View& view, const Frustum& frustum, float reach, float dt, bool cut);
    // `cubes` e `strengths` são por luz do mapa.
    void write(const RoomLights& room, glm::vec3 eye, std::span<const int16_t> cubes, std::span<const float> strengths,
               bool shadows, const Buffer& target);
    std::span<const Chosen> lit() const { return {chosen.data(),litCount}; }
    bool started(int light) const { return begun[light]; } // Acendeu neste quadro.
    glm::vec4 grid() const { return {origin,1.f/cell,float(side)}; }

private:
    std::vector<Chosen> chosen;          // Primeiro as acesas, depois as apagadas próximas.
    size_t litCount{};
    std::vector<float> presence;         // Entrada e saída graduais de quem disputa a vaga.
    std::vector<uint8_t> was, begun;
    std::vector<std::pair<float,int>> ranked, dark;
    std::array<uint16_t,side*side> counts{};
    glm::vec2 origin{};
};
}
