#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>

namespace venn {
struct DialoguePanel {
    bool draw(nlohmann::json& draft, const std::string& npcId);
    // Janela grande com as falas do último NPC mostrado. Chamar em todo quadro, fora de outra janela.
    bool expanded(nlohmann::json& draft);
    static bool hasDialogues(const nlohmann::json& draft, const std::string& npcId);

private:
    std::string activeNpc;
    std::string newCategory;
    std::string renameBuffer;
    std::string error;
    int selectedCategory = -1;
    bool renaming = false, enlarge = false, enlarged = false;
    std::string titleBuffer;
    std::string textBuffer;
    unsigned activeText = 0; // ImGuiID da fala em edição.
    int caret = -1;          // Posição pedida pelo clique no texto quebrado.

    nlohmann::json* open(nlohmann::json& draft, const std::string& npcId);
    bool drawCategories(nlohmann::json& categories);
    bool drawLines(nlohmann::json& categories);
    bool interview(nlohmann::json& line);
    bool speech(nlohmann::json& line, const std::string& text);
};
} // namespace venn
