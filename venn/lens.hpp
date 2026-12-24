#pragma once

#include "renderer.hpp"
#include <algorithm>
#include <cmath>
#include <optional>

namespace venn {
// Foco automático: gira o anel até a distância pedida e abre ou fecha a lente aos poucos.
class Lens {
public:
    static constexpr float talk = .020f, photo = .030f; // Diâmetros em metros.

    // `distance` em metros ao longo do olhar; sem ela, a lente fecha onde está.
    void follow(View& view, std::optional<float> distance, float aperture, float dt) {
        if (!view.depthOfField) {
            *this = {};
            view.focus = {};
            return;
        }
        if (distance) {
            wanted = 1/std::max(*distance,.2f);
            if (open == 0) power = wanted; // Fechada, nada denuncia o salto.
        }
        ease(open,distance ? aperture : 0,5*dt,1e-4f);
        ease(power,wanted,8*dt,1e-3f);
        view.focus.distance = 1/power;
        view.focus.aperture = open;
    }

private:
    // Chega de fato ao valor: a imagem só assenta com o foco parado.
    static void ease(float& value, float to, float step, float close) {
        value += (to-value)*(1-std::exp(-step));
        if (std::abs(to-value) < close) value = to;
    }
    float open = 0, power = .5f, wanted = .5f; // Abertura; inverso da distância, atual e pedido.
};
}
