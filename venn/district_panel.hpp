#pragma once

#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
namespace mapview { struct Canvas; }
struct Workspace;

// Mapa dos lotes do bairro. Cada operação devolvida é um passo do rascunho da cena.
class DistrictPanel {
public:
    using Json = nlohmann::json;
    // Lista em `outline`, ferramentas em `tools`, mapa em `center` e propriedades em `inspector`.
    // Sem `editable`, só permite olhar e selecionar.
    Json draw(const Json& district, bool editable, const Workspace& workspace);
    bool cancelInteraction();

private:
    using Point = glm::dvec2;
    enum class Tool { Select, House, Create, Duplicate };
    enum class Gesture { None, Pan, Move, Resize, Draw };
    struct Lot {
        const Json* row;
        std::string_view id;
        Point a, b, position;
        bool playable;
    };
    struct Values {
        Point position{};
        double width = 0., height = 0., depth = 0.;
        bool operator==(const Values&) const = default;
    };

    // Referências ao mapa do quadro.
    std::vector<Lot> lots;
    std::vector<std::string> known;
    std::string selection;
    Tool tool = Tool::Select;
    Gesture gesture = Gesture::None;
    Point center{}, panStart{}, anchor{};
    double scale = 8., newHeight = 6.;
    int frame = -1;
    bool fit = true, snapping = true;
    Values source, value;

    void describe(const Json& district);
    void list(std::string_view open);
    void toolbar(bool editable);
    void canvas(const mapview::Canvas& map, const Json& district, bool editable, Json& action);
    void inspector(const Lot* chosen, std::string_view open, Json& action);
    const Lot* find(std::string_view id) const;
    const Lot* pick(Point point) const;
    Point snap(Point point) const;
};
} // namespace venn
