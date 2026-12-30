#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <span>
#include <string_view>

namespace venn {
enum class MarkKind : uint8_t { Wound, Blood, Dressing, Dirt }; // Na ordem de `field` em flesh.slang.
// Esquerda e direita são as de quem tem o corpo.
enum class BodyPart : uint8_t {
    Head, Torso, LeftArm, RightArm, LeftForearm, RightForearm, LeftLeg, RightLeg, LeftShin, RightShin, Count
};
enum class BodySide : uint8_t { Front, Back, Left, Right }; // Com os braços ao longo do corpo.
constexpr size_t MaxMarks = 8; // Por corpo; as que passam disso não aparecem.

// O que se vê num ponto do corpo, preso à pele em repouso. Num corpo de gente, o ponto é uma parte e um lado dela,
// e o curativo dá a volta na parte; `species`, o id de uma parte da espécie, cobre a parte inteira no lugar deles.
// O texto só precisa durar a chamada de Actors::animate.
struct Mark {
    MarkKind kind{};
    BodyPart part = BodyPart::Torso;
    BodySide side{};
    std::string_view species;
    float along = .5f;   // Do começo ao fim da parte: do quadril ao pescoço, do ombro ao cotovelo, do joelho ao pé.
    float radius = .06f; // Metros; no curativo, metade da largura da faixa.
    float amount = 1.f;  // 0 a 1.
    float age{};         // Ferida e sangue: 0 fresco, 1 seco.
    bool operator==(const Mark&) const = default;
};

// As marcas de um corpo, sem alocar; as que passam de MaxMarks não entram.
class MarkList {
public:
    void add(const Mark& mark) {
        if (count < MaxMarks) items[count++] = mark;
    }
    void erase(size_t index); // Mantém a ordem.
    void clear() { count = 0; }
    size_t size() const { return count; }
    bool empty() const { return count == 0; }
    const Mark* begin() const { return items.data(); }
    const Mark* end() const { return items.data() + count; }
    const Mark& operator[](size_t index) const { return items[index]; }
    Mark& operator[](size_t index) { return items[index]; }
    operator std::span<const Mark>() const { return {items.data(), count}; }
    bool operator==(const MarkList& other) const; // Compara só as marcas usadas.

private:
    std::array<Mark, MaxMarks> items{};
    size_t count = 0;
};

// Um ferimento num ponto do corpo; o desenho dele são duas marcas.
struct Hurt {
    BodyPart part = BodyPart::Torso;
    BodySide side{};
    float along = .5f, size = .5f; // `size` de 0 a 1: de um corte a um rasgo.
    float amount = 1.f, blood = 1.f; // De 0 a 1.
    float age{};
    bool dressed = false;
};
Mark lesion(const Hurt& hurt);   // A ferida ou, tratada, o curativo que a cobre.
Mark bleeding(const Hurt& hurt); // O sangue em volta ou o que passou pelo curativo.

// Pelos nomes das tabelas .inc; nulo se não existe.
std::optional<MarkKind> markKindNamed(std::string_view name);
std::optional<BodyPart> bodyPartNamed(std::string_view name);
std::optional<BodySide> bodySideNamed(std::string_view name);

// Limites de autoria, repetidos em scene/blueprint.py.
constexpr float leastMarkRadius = .01f, mostMarkRadius = .4f;

// {"kind","part","side","along","radius","amount","age"}, todos obrigatórios; lança std::invalid_argument.
Mark markOf(const nlohmann::json& json);
nlohmann::json jsonOf(const Mark& mark); // Só marcas por parte de gente.
MarkList marksOf(const nlohmann::json& list);
nlohmann::json jsonOf(const MarkList& list);
}
