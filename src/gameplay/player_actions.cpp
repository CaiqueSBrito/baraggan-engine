#include "player_actions.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <set>

namespace venn {
namespace {
using Json = nlohmann::json;

std::set<std::string, std::less<>> askedIn(const Json& blueprints) {
    std::set<std::string, std::less<>> out;
    const auto& graphs = blueprints.at("graphs");
    const auto rules = blueprints.find("rules");
    for (const auto& [owner, binding] : blueprints.at("bindings").items()) {
        if (rules != blueprints.end() && rules->contains(owner) &&
            !rules->at(owner).at("auto") && !rules->at(owner).value("free", false)) continue;
        for (const auto& node : graphs.at(binding.at("graph").get_ref<const std::string&>()).at("nodes")) {
            const auto values = node.find("values");
            if (values == node.end() || !node.at("type").get_ref<const std::string&>().starts_with("acao.")) continue;
            if (const auto action = values->find("acao"); action != values->end()) out.insert(action->get<std::string>());
        }
    }
    return out;
}
} // namespace

SDL_Scancode PlayerActions::keyNamed(std::string_view name) {
    if (name == "Tab") return SDL_SCANCODE_TAB;
    if (name == "Enter") return SDL_SCANCODE_RETURN;
    if (name.size() == 2 && name[0] == 'F') return SDL_Scancode(SDL_SCANCODE_F1 + (name[1] - '1'));
    if (name == "0") return SDL_SCANCODE_0;
    return name[0] <= '9' ? SDL_Scancode(SDL_SCANCODE_1 + (name[0] - '1')) : SDL_Scancode(SDL_SCANCODE_A + (name[0] - 'A'));
}

const char* PlayerActions::keyName(SDL_Scancode key) {
    for (const char* name : keys) if (keyNamed(name) == key) return name;
    return key == SDL_SCANCODE_LEFTBRACKET ? "[" : key == SDL_SCANCODE_RIGHTBRACKET ? "]" : "";
}

const char* PlayerActions::keep(std::string text) { return texts_.emplace_back(std::move(text)).c_str(); }

void PlayerActions::adopt(const Json* blueprints) {
    const auto asked = blueprints ? askedIn(*blueprints) : std::set<std::string, std::less<>>{};
    table_.assign(std::begin(caseActions), std::end(caseActions));
    places_.clear();
    texts_.clear();
    for (const auto& action : table_) {
        Place place{{}, nullptr, asked.contains(action.id), false};
        for (const auto& one : casePad.buttons) if (!place.name && one.key == action.key && one.shift == action.shift)
            place = {one.button, one.label, place.asked, one.laden};
        for (const auto& page : casePad.wheel) for (const auto& one : page.choices)
            if (!place.name && one.key == action.key && !action.shift) place.name = one.label;
        places_.push_back(place);
    }
    const auto own = blueprints ? blueprints->find("actions") : Json::const_iterator{};
    if (!blueprints || own == blueprints->end()) return;
    for (const auto& [id, item] : own->items()) {
        const bool shift = item.value("shift", false), hold = item.value("segurar", false);
        const auto name = item.at("rotulo").get<std::string>(), key = item.at("tecla").get<std::string>();
        const auto label = (hold ? "Segure " : "") + std::string(shift ? "Shift+" : "") + key + ' ' + name;
        auto row = std::ranges::find(table_, id, &CaseAction::id);
        if (row == table_.end()) {
            row = table_.insert(row, {keep(id), {}, {}, {}, {}, table_.back().line + 1});
            places_.push_back({{}, nullptr, asked.contains(id), false});
        }
        *row = {row->id, keyNamed(key), shift, hold, keep(label), row->line};
        Place& place = places_[std::size_t(row - table_.begin())];
        place.name = keep(name);
        if (const auto button = item.find("controle"); button != item.end())
            place.button = std::ranges::find(buttons, button->get<std::string>(), &std::pair<const char*, PadButton>::first)->second;
    }
    // Duas ações de fábrica dividem um rótulo, com as duas teclas nele: trocada uma, a outra passa a ter o seu.
    for (std::size_t i = 1; i < std::size(caseActions); ++i) {
        const bool before = own->contains(caseActions[i - 1].id), after = own->contains(caseActions[i].id);
        if (caseActions[i].label || before == after) continue;
        const std::size_t left = before ? i : i - 1;
        table_[left].label = keep(std::string(keyName(table_[left].key)) + ' ' + places_[left].name);
    }
}

const CaseAction* PlayerActions::named(std::string_view id) const {
    const auto found = std::ranges::find_if(table_, [&](const CaseAction& one) { return id == one.id; });
    return found == table_.end() ? nullptr : &*found;
}

std::optional<ActionId> PlayerActions::at(SDL_Scancode key, bool shift) const {
    const auto listed = [&](bool with) {
        return std::ranges::any_of(table_, [&](const CaseAction& one) { return one.key == key && one.shift == with; });
    };
    if (shift && listed(true)) return idOf(key, true);
    if (listed(false)) return idOf(key, false);
    return std::nullopt;
}

std::optional<ActionId> PlayerActions::find(std::string_view id) const {
    const CaseAction* action = named(id);
    return action ? std::optional(idOf(action->key, action->shift)) : std::nullopt;
}

bool PlayerActions::held(ActionId action) const { return down_.test(std::size_t(action) & ~std::size_t(shifted)); }

std::string_view PlayerActions::label(std::string_view id) const {
    const CaseAction* action = named(id);
    return action && action->label ? action->label : std::string_view{};
}

std::string PlayerActions::key(std::string_view id) const {
    const CaseAction* action = named(id);
    return action ? (action->shift ? "Shift+" : "") + std::string(keyName(action->key)) : std::string{};
}

std::string PlayerActions::guide() const {
    std::string text;
    int line = 0;
    for (std::size_t i = 0; i < table_.size(); ++i) {
        const auto& action = table_[i];
        if (!action.label || !(places_[i].asked || native(action.id))) continue;
        if (!text.empty()) text += action.line == line ? " · " : "\n";
        text += action.label;
        line = action.line;
    }
    return text;
}

PadMap PlayerActions::pad(const PadMap& base) {
    constexpr std::size_t perPage = 8;
    buttons_.assign(base.buttons.begin(), base.buttons.end());
    choices_.clear();
    pages_.assign(base.wheel.begin(), base.wheel.end());
    const auto reached = [&](SDL_Scancode key, bool shift) {
        return std::ranges::any_of(buttons_, [&](const PadBinding& one) { return one.key == key && one.shift == shift; }) ||
               (!shift && std::ranges::contains(choices_, key, &PadChoice::key));
    };
    // Usar, lanterna, arrastar e pausa ficam onde estão; o resto de `base` cede o botão e vai para a roda.
    const auto fixed = [](PadButton button) {
        return button == PadButton::A || button == PadButton::Y || button == PadButton::RB || button == PadButton::Start;
    };
    for (const bool chosen : {true, false}) // Os botões que o projeto escolheu valem antes dos de fábrica.
        for (std::size_t i = 0; i < table_.size(); ++i) {
            const auto& action = table_[i];
            const Place& place = places_[i];
            const bool own = place.button && std::ranges::none_of(casePad.buttons, [&](const PadBinding& one) { return one.label == place.name; });
            if (!place.asked || own != chosen || reached(action.key, action.shift)) continue;
            if (place.button && !(fixed(*place.button) && !place.laden)) {
                const auto taken = std::ranges::find_if(buttons_, [&](const PadBinding& one) {
                    return one.button == *place.button && one.laden == place.laden;
                });
                const PadBinding binding{*place.button, action.key, place.name, action.shift, place.laden};
                if (taken == buttons_.end()) {
                    buttons_.push_back(binding);
                    continue;
                }
                if (std::ranges::contains(base.buttons, taken->label, &PadBinding::label)) {
                    const PadChoice moved{taken->key, taken->label};
                    *taken = binding;
                    if (!reached(moved.key, false)) choices_.push_back(moved);
                    continue;
                }
            }
            if (!action.shift) choices_.push_back({action.key, place.name ? place.name : action.label});
        }
    // Uma tecla de `base` que uma regra atende leva o nome da ação dela.
    for (std::size_t i = 0; i < table_.size(); ++i) {
        const auto& action = table_[i];
        if (!places_[i].asked || !places_[i].name || action.shift) continue;
        for (auto& one : choices_) if (one.key == action.key) one.label = places_[i].name;
        for (auto& one : buttons_) if (one.key == action.key && !one.shift && !fixed(one.button)) one.label = places_[i].name;
    }
    // Só agora: `choices_` não muda mais de lugar.
    const std::size_t count = (choices_.size() + perPage - 1) / perPage;
    for (std::size_t i = 0; i < count; ++i)
        pages_.insert(pages_.begin() + std::ptrdiff_t(i),
                      {"Ações", std::span(choices_).subspan(i * perPage, std::min(perPage, choices_.size() - i * perPage))});
    return {buttons_, pages_, base.aim};
}

} // namespace venn
