#include "mark.hpp"

#include <algorithm>
#include <array>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace venn {
namespace {
constexpr std::pair<std::string_view, MarkKind> KindNames[] = {
#define VENN_MARK_KIND(label, kind) {label, MarkKind::kind},
#include "../catalog/mark_kinds.inc"
#undef VENN_MARK_KIND
};
constexpr std::pair<std::string_view, BodyPart> PartNames[] = {
#define VENN_BODY_PART(label, part) {label, BodyPart::part},
#include "../catalog/body_parts.inc"
#undef VENN_BODY_PART
};
constexpr std::pair<std::string_view, BodySide> SideNames[] = {
#define VENN_BODY_SIDE(label, side) {label, BodySide::side},
#include "../catalog/body_sides.inc"
#undef VENN_BODY_SIDE
};

constexpr std::array<std::string_view, 7> MarkKeys{"kind", "part", "side", "along", "radius", "amount", "age"};

template <typename T, size_t N>
std::optional<T> lookup(const std::pair<std::string_view, T> (&table)[N], std::string_view name) {
    for (const auto& [label, value] : table)
        if (label == name) return value;
    return std::nullopt;
}

template <typename T, size_t N>
std::string_view labelOf(const std::pair<std::string_view, T> (&table)[N], T value) {
    for (const auto& [label, item] : table)
        if (item == value) return label;
    return {};
}

// Texto obrigatório da marca; qualquer outro tipo é recusado.
std::string textOf(const nlohmann::json& json, const std::string& key) {
    const auto& value = json.at(key);
    if (!value.is_string()) throw std::invalid_argument("\"" + key + "\" da marca precisa ser texto");
    return value.get<std::string>();
}

// Número obrigatório dentro da faixa; bool e NaN caem aqui.
float numberOf(const nlohmann::json& json, const std::string& key, float least, float most) {
    const auto& value = json.at(key);
    if (!value.is_number()) throw std::invalid_argument("\"" + key + "\" da marca precisa ser número");
    const auto number = value.get<float>();
    if (!(number >= least && number <= most)) throw std::invalid_argument("\"" + key + "\" da marca está fora da faixa permitida");
    return number;
}
// A cabeça é pequena: o mesmo raio a cobriria inteira.
float headScale(BodyPart part) { return part == BodyPart::Head ? .45f : 1.f; }
}

void MarkList::erase(size_t index) {
    for (size_t i = index + 1; i < count; ++i) items[i - 1] = items[i];
    --count;
}

bool MarkList::operator==(const MarkList& other) const {
    return std::equal(begin(), end(), other.begin(), other.end());
}

Mark lesion(const Hurt& hurt) {
    Mark mark;
    mark.part = hurt.part;
    mark.side = hurt.side;
    mark.along = hurt.along;
    if (hurt.dressed) {
        mark.kind = MarkKind::Dressing;
        mark.radius = .045f + .03f * hurt.size;
    } else {
        mark.kind = MarkKind::Wound;
        mark.radius = (.025f + .04f * hurt.size) * headScale(hurt.part);
        mark.amount = hurt.amount;
        mark.age = hurt.age;
    }
    return mark;
}

Mark bleeding(const Hurt& hurt) {
    Mark mark;
    mark.kind = MarkKind::Blood;
    mark.part = hurt.part;
    mark.side = hurt.side;
    mark.along = hurt.along;
    if (hurt.dressed) {
        mark.radius = .035f + .02f * hurt.size;
        mark.amount = .7f * hurt.blood;
        mark.age = std::max(hurt.age, .6f);
    } else {
        mark.radius = (.05f + .08f * hurt.size) * headScale(hurt.part);
        mark.amount = hurt.blood;
        mark.age = hurt.age;
    }
    return mark;
}

std::optional<MarkKind> markKindNamed(std::string_view name) { return lookup(KindNames, name); }
std::optional<BodyPart> bodyPartNamed(std::string_view name) { return lookup(PartNames, name); }
std::optional<BodySide> bodySideNamed(std::string_view name) { return lookup(SideNames, name); }

Mark markOf(const nlohmann::json& json) {
    if (!json.is_object()) throw std::invalid_argument("marca precisa ser um objeto");
    for (const auto& key : MarkKeys)
        if (!json.contains(std::string(key))) throw std::invalid_argument("marca sem o campo \"" + std::string(key) + "\"");
    for (const auto& [key, value] : json.items())
        if (std::find(MarkKeys.begin(), MarkKeys.end(), std::string_view(key)) == MarkKeys.end())
            throw std::invalid_argument("campo \"" + key + "\" não existe na marca");

    Mark mark;
    const auto kindName = textOf(json, "kind");
    const auto kind = markKindNamed(kindName);
    if (!kind) throw std::invalid_argument("tipo de marca desconhecido: \"" + kindName + "\"");
    mark.kind = *kind;

    const auto partName = textOf(json, "part");
    const auto part = bodyPartNamed(partName);
    if (!part) throw std::invalid_argument("parte do corpo desconhecida: \"" + partName + "\"");
    mark.part = *part;

    const auto sideName = textOf(json, "side");
    const auto side = bodySideNamed(sideName);
    if (!side) throw std::invalid_argument("lado do corpo desconhecido: \"" + sideName + "\"");
    mark.side = *side;

    mark.along = numberOf(json, "along", 0.f, 1.f);
    mark.radius = numberOf(json, "radius", leastMarkRadius, mostMarkRadius);
    mark.amount = numberOf(json, "amount", 0.f, 1.f);
    mark.age = numberOf(json, "age", 0.f, 1.f);
    return mark;
}

nlohmann::json jsonOf(const Mark& mark) {
    return {{"kind", std::string(labelOf(KindNames, mark.kind))},
            {"part", std::string(labelOf(PartNames, mark.part))},
            {"side", std::string(labelOf(SideNames, mark.side))},
            {"along", mark.along},
            {"radius", mark.radius},
            {"amount", mark.amount},
            {"age", mark.age}};
}

MarkList marksOf(const nlohmann::json& list) {
    if (!list.is_array()) throw std::invalid_argument("marcas precisam ser uma lista");
    if (list.size() > MaxMarks) throw std::invalid_argument("o corpo aceita até " + std::to_string(MaxMarks) + " marcas");
    MarkList marks;
    for (const auto& item : list) marks.add(markOf(item));
    return marks;
}

nlohmann::json jsonOf(const MarkList& list) {
    auto out = nlohmann::json::array();
    for (const auto& mark : list) out.push_back(jsonOf(mark));
    return out;
}
}
