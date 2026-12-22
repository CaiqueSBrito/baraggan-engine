#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>

namespace venn {
struct DialoguePanel {
    bool draw(nlohmann::json& draft, const std::string& npcId);
    static bool hasDialogues(const nlohmann::json& draft, const std::string& npcId);

private:
    std::string activeNpc;
    std::string newCategory;
    std::string renameBuffer;
    std::string error;
    int selectedCategory = -1;
    bool renaming = false;
    std::string titleBuffer;
    std::string textBuffer;
};
} // namespace venn
