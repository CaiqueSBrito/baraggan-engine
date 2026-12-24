#pragma once

#include "mesh.hpp"
#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
namespace mapview { struct Canvas; }
struct Workspace;
struct Overlay;

// Casas, construções e ruas do bairro, no mapa e na cena 3D. Cada operação devolvida é um passo do rascunho da cena.
class DistrictPanel {
public:
    using Json = nlohmann::json;
    // Lista em `outline`, ferramentas em `tools`, mapa em `center` e propriedades em `inspector`.
    // Sem `editable`, só permite olhar e selecionar.
    Json draw(const Json& district, bool editable, const Workspace& workspace);
    // Os mesmos gestos sobre a cena. `reach` é a profundidade do que já foi acertado; verdadeiro se o
    // clique é do bairro. A casa aberta fica de fora.
    bool scene(const Json& district, const Overlay& overlay, glm::vec3 ray, bool inside, float reach, Json& action);
    // Escolhido na cena ou ferramenta em uso; as propriedades saem na janela atual.
    bool active() const { return shown || tool != Tool::Select; }
    bool interacting() const { return gesture != Gesture::None; }
    const Bounds* chosenBounds() const { return shown ? &box : nullptr; }
    std::vector<Bounds> volumes(const Json& district); // Casas e construções; sem nenhuma, as ruas.
    const std::string& chosen() const { return selection; }
    Json properties(const Json& district);
    void items(const Json& district); // Lista na janela atual.
    enum class Start { House, Scenery, Street };
    void begin(Start what);
    void duplicate();
    void release();
    bool cancelInteraction();

private:
    using Point = glm::dvec2;
    enum class Tool { Select, House, Create, Street, Duplicate };
    enum class Type { House, Scenery, Street };
    enum class Gesture { None, Pan, Move, Resize, Draw };
    struct Lot {
        const Json* row;
        std::string_view id;
        Point a, b, position;
        Type type;
    };
    struct Values {
        Point position{};
        double width = 0., height = 0., depth = 0.;
        bool operator==(const Values&) const = default;
    };

    struct Pointer {
        Point p;
        const Lot* under;
        int grip;
        bool probing, hovered;
    };
    struct Ghost { Point a{}, b{}; bool visible = false; };

    // Referências ao mapa do quadro.
    std::vector<Lot> lots;
    std::vector<std::string> known;
    std::string selection;
    Tool tool = Tool::Select;
    Gesture gesture = Gesture::None;
    Point center{}, panStart{}, anchor{}, aim{};
    glm::vec2 hold{};   // Do cursor à base do lote levado na cena, em pixels.
    Bounds box{};       // Volume do lote mostrado na cena.
    bool shown = false; // Há um lote mostrado na cena.
    double scale = 8., newHeight = 6., newWidth = 0.;
    std::string newKind = "casa";
    std::string held; // Controle deslizante em uso; só vira passo do rascunho ao soltar.
    float heldValue = 0.f;
    std::string naming, name; // Rua com o nome em edição.
    std::array<float,3> tint{};
    bool tinting = false;
    int frame = -1;
    bool fit = true, snapping = true, reveal = false;
    Values source, value;

    void refresh(const Json& district, bool editable);
    Ghost interact(const Pointer& pointer, const Json& district, bool editable, const Lot*& chosen, Json& action);
    Bounds volumeOf(const Lot& lot) const;
    // O canto oposto a este fica parado ao redimensionar.
    static Point corner(const Lot& lot, int i) { return {i&1 ? lot.b.x : lot.a.x,i&2 ? lot.b.y : lot.a.y}; }
    void describe(const Json& district);
    void list(std::string_view open, const Json& kinds);
    void toolbar(bool editable);
    void canvas(const mapview::Canvas& map, const Json& district, bool editable, Json& action);
    void inspector(const Lot* chosen, const Json& district, std::string_view open, Json& action);
    void scenery(const Lot& lot, const Json& options, Json& action);
    void street(const Lot& lot, const Json& options, Json& action);
    void distances(const Json& district, Json& action);
    bool slide(const char* label, const std::string& key, double saved, const Json& range, const char* format, double& chosen);
    const Lot* find(std::string_view id) const;
    const Lot* pick(Point point) const;
    Point snap(Point point) const;
};
} // namespace venn
