#include "playable.hpp"
#include <nlohmann/json.hpp>

namespace venn {
using Json = nlohmann::json;

std::optional<Gear> gearNamed(std::string_view id) {
#define VENN_GEAR(key, label, gear) if (id == key) return Gear::gear;
#include "gear.inc"
#undef VENN_GEAR
    return std::nullopt;
}

namespace {
Playable usualWho; // O de sempre; o de `elenco.vig`, posto por setUsualPlayable.
GearSet gearsOf(const Json& ids) {
    GearSet set;
    for (const auto& id : ids) set.set(size_t(gearNamed(id.get_ref<const std::string&>()).value()));
    return set;
}
}

std::vector<Playable> playablesOf(const Json& players) {
    std::vector<Playable> out;
    for (const auto& [id,item] : players.items()) {
        Playable who;
        who.id = id;
        who.name = item.value("name",std::string{});
        who.model = item.value("model",std::string{});
        if (who.model.empty()) who.model = usualPlayable().model;
        who.firstPerson = item.value("view",std::string{"terceira"}) == "primeira";
        who.eye = item.value("eye",1.78f);
        who.stoop = item.value("stoop",.70f);
        who.walk = item.value("walk",1.55f);
        who.run = item.value("run",3.75f);
        who.sneak = item.value("sneak",.82f);
        who.sway = item.value("sway",1.f);
        if (item.contains("carries")) who.carries = gearsOf(item.at("carries"));
        if (item.contains("starts")) who.starts = gearsOf(item.at("starts"));
        who.plays = item.value("plays",false);
        out.push_back(std::move(who));
    }
    return out;
}

std::optional<Playable> playableFrom(const std::vector<Playable>& players, std::string_view id) {
    if (id.empty()) {
        for (const auto& who : players) if (who.plays) return who;
        return usualPlayable();
    }
    if (id == Playable::usual) return usualPlayable();
    for (const auto& who : players) if (who.id == id) return who;
    return std::nullopt;
}
const Playable& usualPlayable() { return usualWho; }

void setUsualPlayable(Playable who) {
    Playable::usual = who.id;
    usualWho = std::move(who);
}

} // namespace venn
