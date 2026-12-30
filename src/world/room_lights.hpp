#pragma once

#include "lights.hpp"
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace venn {
struct View;
// Fonte de luz presente na luz pré-calculada do pacote.
struct BakedLamp {
    glm::vec3 position;
    float power, radius;
};
// Espelho posto numa parede ou num móvel; `side` e `up` são os meios lados do vidro.
struct Mirror { glm::vec3 center, normal, side, up; };
struct RoomLights {
    std::vector<BakedLamp> bakedLamps; // A principal primeiro.
    std::vector<Mirror> mirrors;
    std::vector<glm::vec4> lights;
    // Meia aresta do cubo que contém a própria luminária; ela não faz sombra em si.
    std::vector<float> lightRadii;
    std::vector<float> lightBounce;     // multiplica só a luz que rebate nas superfícies
    std::vector<glm::vec4> lightColors; // RGB linear e alcance em metros
    std::vector<glm::vec4> lightCones;  // direção e cosseno da borda do cone; -2 ilumina em volta
    std::vector<uint8_t> lightPublic;   // energia da rua: não dependem do disjuntor e acendem pela hora
    std::vector<std::string> lightIds;
    int roaming = 0; // Primeira das luzes que andam com os carros; lights.size() sem elas.
    // Quanto a luz `light` está acesa agora, de 0 a 1.
    float lit(const View& view, int light) const;
    LightMask controlled;
    int mainLight = -1;
};

// Quanto a iluminação da rua está acesa: do fim da tarde ao amanhecer.
float streetLevel(const View& view);

// Hora e clima de abertura; a ordem é a dos canais de luz pré-calculada.
constexpr const char* periods[] = {"Dia", "Entardecer", "Noite"};
constexpr const char* skies[] = {"Seco", "Chuva", "Tempestade"};
} // namespace venn
