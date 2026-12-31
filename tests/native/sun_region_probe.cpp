// Recorte do mapa do sol (SunRegion, scene.hpp). Compilado e conferido por test_sun_region.py.
#include "../../src/render/view.hpp"
#include "../../src/world/scene.hpp"
#include <cstdio>

using namespace venn;

int main() {
    int failures = 0;
    // Com a matriz identidade, x e y de -1 a 1 cobrem os 128 texels; cada caixa tem 17 de meia largura.
    constexpr vk::Extent2D size{128,128};
    const auto box = [](float x, float y) { return Bounds{{x,y,0},{.25f,.25f,0}}; };
    const auto check = [&](const SunRegion& region, vk::Rect2D want, const char* what) {
        const auto got = region.area(size);
        if (got == want) return;
        std::printf("%s: %d %d %u %u\n",what,got.offset.x,got.offset.y,got.extent.width,got.extent.height);
        ++failures;
    };
    const auto include = [&](SunRegion& region, float x, float y) { region.include(box(x,y),glm::mat4(1),size); };

    SunRegion region;
    include(region,0,0);
    check(region,{{47,47},{34,34}},"caixa dentro");
    include(region,3,.5f);        // Fora em x, dentro em y.
    include(region,.5f,-3);       // Fora em y, dentro em x.
    include(region,1.265625f,.5f); // Encosta na borda sem cobrir texel.
    check(region,{{47,47},{34,34}},"caixa fora do mapa alargou o recorte");
    include(region,1,0);
    check(region,{{47,47},{81,34}},"caixa na borda");

    SunRegion opposite;
    include(opposite,-3,0);
    include(opposite,3,0);
    include(opposite,0,-3);
    include(opposite,0,3);
    check(opposite,{},"caixas fora em lados opostos");
    SunMap fine{size}, broad{size};
    const auto sunlight = [](float slope) { return glm::normalize(glm::vec3(1,slope,0)); };
    fine.orient(sunlight(0),{16,8,32});   // Meio texel no eixo menor: 8/128/2 m.
    broad.orient(sunlight(0),{64,32,32});
    const auto require = [&](bool condition, const char* what) {
        if (!condition) { std::puts(what); ++failures; }
    };
    require(!fine.lightMoved(sunlight(.0009f)),"deriva abaixo de meio texel invalidou o mapa fino");
    require(fine.lightMoved(sunlight(.0011f)),"deriva acumulada acima de meio texel não invalidou o mapa fino");
    require(!broad.lightMoved(sunlight(.0011f)),"mapa largo herdou a tolerância do mapa fino");
    SunMap deep{size};
    deep.orient(sunlight(0),{16,8,4000}); // Um mundo de quilômetros não zera a tolerância.
    require(!deep.lightMoved(sunlight(.0009f)),"a profundidade do mundo refaz o mapa a cada quadro");
    require(deep.lightMoved(sunlight(.0011f)),"o mapa de um mundo profundo não acompanha o sol");
    require(fine.lightMoved(-sunlight(0)) && broad.lightMoved(-sunlight(0)),"troca abrupta da luz não invalidou os mapas");
    fine.vp = glm::mat4(1);
    fine.include(box(0,0));
    check(fine.dirty,{{47,47},{34,34}},"oclusor móvel tem recorte mesmo com luz estável");
    fine.direction = {}; // resun() invalida após uma reconstrução geométrica.
    require(fine.lightMoved(sunlight(0)),"mapa explicitamente invalidado não foi reativado");
    return failures != 0;
}
