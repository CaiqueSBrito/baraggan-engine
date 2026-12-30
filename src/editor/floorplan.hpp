#pragma once

#include "../ui/workspace.hpp"
#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct View;

class FloorPlan {
public:
    using Json = nlohmann::json;
    // Desenha as três áreas da planta; `element` é a escolha única (ID da planta ou de objeto).
    Json draw(const Json& sheet, View& view, const Workspace& workspace, std::string& element);
    // Área da prévia 3D dentro de `workspace.center`; vazia quando a prévia está desligada.
    Area preview(const Workspace& workspace) const;
    bool cancelInteraction();

private:
    using Point = glm::dvec2;
    enum class Kind { Room, Wall, Pillar, Beam, Stairs };
    enum class Tool { Select, Room, Wall, Pillar, Beam, Stairs, Hit, Opening };
    // Press: botão sobre a parede já escolhida, à espera do limiar de arraste; Move: arrastando a parede.
    enum class Gesture { None, Draw, Pan, Press, Move };

    struct Element {
        const Json* row;
        std::string_view id;
        Point a, b;
        int floor;
        Kind kind;
        double thickness = 0.;
    };
    struct WallProperties {
        int core = 0;
        bool bearing = false;
        double thickness = .10, height = 2.84;
        bool operator==(const WallProperties&) const = default;
    };
    struct Position {
        int axis = 0;
        double start = 0., end = 0., line = 0.;
        bool operator==(const Position&) const = default;
    };
    struct Opening {
        int kind = 0;
        double center = 0., width = .90;
        bool reverse = false;
        bool operator==(const Opening&) const = default;
    };
    struct Slab {
        int floorCore, ceilingCore, flooring, ceiling;
        bool operator==(const Slab&) const = default;
    };
    template<class T> struct Draft {
        T source{}, value{};
        void sync(T current, bool reset) {
            if (reset || !(source == current)) value = source = current;
        }
        bool changed() const { return !(value == source); }
    };
    struct Hit {
        std::string target;
        Point point{};
        double height = 1.25, radius = .35;
        int pd = 2, side = 1;
    };
    struct Canvas;

    // Apenas referências ao sheet do quadro; nunca gravam dados de autoria.
    std::vector<Element> elements;
    std::string house, inspected;
    std::string shown; // Escolha vista no quadro anterior; diferença = escolha vinda de fora.
    int floor = 0, highest = 0, frame = -1;
    std::array<bool, 5> unfolded{true}; // Grupos abertos na lista, na ordem de Kind.
    Tool tool = Tool::Select;
    bool deform = true; // Arrastar muda o tamanho; senão, leva a peça inteira.
    Gesture gesture = Gesture::None;
    Point center{}, anchor{}, panStart{}, moveA{}, moveB{};
    Point pullA{}, pullB{}; // Quanto cada ponta segue o arraste, por eixo: 0 ou 1.
    double scale = 48.;
    ImVec2 fittedSize{};
    bool autoFit = true;
    bool fit = true, snapping = true, showSupports = true, showPreview = true;
    WallProperties newWall;
    int memberCore = 0;
    std::array<char, 96> roomName{};
    Draft<WallProperties> wall;
    Draft<Position> position;
    Draft<Opening> opening;
    Draft<Slab> slab;
    Hit hit;

    void describe(const Json& sheet);
    void chooseFloor(int level);
    std::string nameOf(const Element& e) const;
    void toolbar();
    void elementList(std::string& element, bool reveal);
    void syncInspector(const Element* chosen);
    void canvas(const Canvas& map, const Json& damage, const Element* chosen, std::string& element, Json& action);
    void outerSizes(const Canvas& map) const;
    void inspector(const Json& damage, const Element* chosen, std::string& element, Json& action);
    void diagnose(const Json& damage, const Element* chosen, std::string& element);
    const Element* find(std::string_view id) const;
    const Element* target(std::string_view id) const;
    // Lado de um cômodo: 0 a 3 na ordem de `rect`, oeste, norte, leste e sul.
    struct Side { const Element* room; int index; };
    std::vector<Side> sides(const Element& wall) const; // O da parede e os que dividem a linha; vazio se ela é solta.
    void grab(const Element& e, Point p);
    const Element* pick(Point point, bool impact, const Element* ignored = nullptr) const;
    Point snap(Point point, bool guides, const Element* ignored = nullptr) const;
    Json drawShape(Point a, Point b) const;
};
} // namespace venn
