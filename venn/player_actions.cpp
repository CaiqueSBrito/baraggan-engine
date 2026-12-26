#include "player_actions.hpp"
#include "case_actions.hpp"

namespace venn {
namespace {
constexpr std::uint16_t shifted = 1u << 15;
static_assert(SDL_SCANCODE_COUNT <= shifted);

constexpr ActionId idOf(SDL_Scancode key, bool shift) { return ActionId(std::uint16_t(key | (shift ? shifted : 0))); }
} // namespace

std::optional<ActionId> actionOf(SDL_Scancode key, bool shift) {
    const auto listed = [&](bool with) {
        return std::ranges::any_of(caseActions, [&](const CaseAction& one) { return one.key == key && one.shift == with; });
    };
    if (shift && listed(true)) return idOf(key, true);
    if (listed(false)) return idOf(key, false);
    return std::nullopt;
}

std::optional<ActionId> PlayerActions::find(std::string_view id) const {
    const CaseAction* action = findAction(id);
    return action ? std::optional(idOf(action->key, action->shift)) : std::nullopt;
}

bool PlayerActions::held(ActionId action) const { return down_.test(std::size_t(action) & ~std::size_t(shifted)); }

} // namespace venn
