#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace venn {
// Rascunho do perfil; as propostas, recusas e a gravação pertencem à autoria compartilhada.
class AnimationRetargetPanel {
public:
    nlohmann::json draw(const nlohmann::json& clip, const nlohmann::json& profiles, int availableFrames);
    void selectSource(const std::string& id);
    void reply(const nlohmann::json& request, nlohmann::json& result);
    const std::string& focusedBone() const { return focused; }

private:
    nlohmann::json bodies, report, pairs = nlohmann::json::object(), translate = nlohmann::json::array();
    std::string source, body, mode, profile, name, query, focused;
    bool requested = false, checked = false;
    int meshFrame = 0;

    void forget();
    nlohmann::json edits(const char* operation) const;
    void bones();
};
} // namespace venn
