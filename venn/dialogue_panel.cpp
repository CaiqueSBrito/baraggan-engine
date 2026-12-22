#include "dialogue_panel.hpp"
#include "dialogue.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <string_view>

namespace venn {
namespace {
using Json = nlohmann::json;
constexpr ImVec4 amber{.95f, .74f, .47f, 1.f};
constexpr ImVec4 warning{1.f, .59f, .46f, 1.f};

std::string trim(std::string_view text) {
    std::size_t first = 0;
    while (first < text.size() && (text[first] == ' ' || text[first] == '\t' ||
           text[first] == '\r' || text[first] == '\n' || text[first] == '\f' || text[first] == '\v'))
        ++first;
    std::size_t last = text.size();
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t' ||
           text[last - 1] == '\r' || text[last - 1] == '\n' || text[last - 1] == '\f' || text[last - 1] == '\v'))
        --last;
    return std::string(text.substr(first, last - first));
}

int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto& buffer = *static_cast<std::string*>(data->UserData);
        buffer.resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = buffer.data();
    }
    return 0;
}

bool inputText(const char* label, const char* hint, std::string& value, float width = -FLT_MIN,
               ImGuiInputTextFlags flags = 0) {
    ImGui::SetNextItemWidth(width);
    return ImGui::InputTextWithHint(label, hint, value.data(), value.capacity() + 1,
                                    flags | ImGuiInputTextFlags_CallbackResize, resizeCallback, &value);
}

bool inputMultiline(const char* label, std::string& value, ImVec2 size, ImGuiInputTextFlags flags = 0) {
    return ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, size,
                                     flags | ImGuiInputTextFlags_CallbackResize, resizeCallback, &value);
}

bool categoryExists(const Json& categories, const std::string& name, int ignoreIndex = -1) {
    for (std::size_t i = 0; i < categories.size(); ++i) {
        if (static_cast<int>(i) == ignoreIndex) continue;
        const auto& cat = categories[i];
        if (cat.is_object() && cat.contains("name") && cat.at("name").is_string() &&
            trim(cat.at("name").get_ref<const std::string&>()) == name)
            return true;
    }
    return false;
}
} // namespace

bool DialoguePanel::hasDialogues(const Json& draft, const std::string& npcId) {
    auto npcsIt = draft.find("npcs");
    if (npcsIt == draft.end() || !npcsIt->is_object()) return false;
    auto npcIt = npcsIt->find(npcId);
    if (npcIt == npcsIt->end() || !npcIt->is_object()) return false;
    if (auto cats = npcIt->find("categories"); cats != npcIt->end() && cats->is_array() && !cats->empty())
        return true;
    if (auto unc = npcIt->find("uncategorized"); unc != npcIt->end() && unc->is_array() && !unc->empty())
        return true;
    return false;
}

bool DialoguePanel::draw(Json& draft, const std::string& npcId) {
    if (!draft.contains("npcs") || !draft.at("npcs").is_object()) return false;
    auto npcIt = draft.at("npcs").find(npcId);
    if (npcIt == draft.at("npcs").end() || !npcIt->is_object()) return false;
    Json& npc = *npcIt;
    if (!npc.contains("categories") || !npc.at("categories").is_array())
        npc["categories"] = Json::array();
    Json& categories = npc.at("categories");

    if (activeNpc != npcId) {
        activeNpc = npcId;
        newCategory.clear();
        renameBuffer.clear();
        error.clear();
        renaming = false;
        selectedCategory = categories.empty() ? -1 : 0;
    }

    if (categories.empty()) {
        selectedCategory = -1;
        renaming = false;
    } else if (selectedCategory < 0 || static_cast<std::size_t>(selectedCategory) >= categories.size()) {
        selectedCategory = static_cast<int>(categories.size()) - 1;
        renaming = false;
    }

    if (!ImGui::CollapsingHeader("Falas", ImGuiTreeNodeFlags_DefaultOpen)) return false;

    bool changed = false;
    if (!error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, warning);
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    ImGui::TextColored(amber, "Categorias");
    const bool enterNew = inputText("##nova_categoria", "Nova categoria", newCategory,
                                    std::max(80.f, ImGui::GetContentRegionAvail().x - 66.f),
                                    ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Criar", {-1.f, 0.f}) || enterNew) {
        const std::string name = trim(newCategory);
        if (name.empty()) {
            error = "Informe o nome da categoria.";
        } else if (categoryExists(categories, name)) {
            error = "Já existe uma categoria com esse nome.";
        } else {
            categories.push_back({{"name", name}, {"lines", Json::array()}});
            selectedCategory = static_cast<int>(categories.size()) - 1;
            newCategory.clear();
            error.clear();
            renaming = false;
            changed = true;
        }
    }

    if (categories.empty()) {
        ImGui::TextDisabled("Nenhuma categoria criada.");
        return changed;
    }

    int moveCatFrom = -1, moveCatTo = -1, deleteCat = -1;
    for (std::size_t i = 0; i < categories.size(); ++i) {
        const auto& cat = categories[i];
        const std::string catName = cat.is_object() ? cat.value("name", "") : "";
        ImGui::PushID(static_cast<int>(i));
        const bool isSelected = static_cast<int>(i) == selectedCategory;
        if (ImGui::Selectable(catName.c_str(), isSelected, 0,
                              {std::max(40.f, ImGui::GetContentRegionAvail().x - 108.f), 0.f})) {
            selectedCategory = static_cast<int>(i);
            renaming = false;
            error.clear();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##subir", ImGuiDir_Up)) {
            moveCatFrom = static_cast<int>(i);
            moveCatTo = static_cast<int>(i) - 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == categories.size());
        if (ImGui::ArrowButton("##descer", ImGuiDir_Down)) {
            moveCatFrom = static_cast<int>(i);
            moveCatTo = static_cast<int>(i) + 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::SmallButton("×")) deleteCat = static_cast<int>(i);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Apagar categoria");
        ImGui::PopID();
    }

    if (moveCatFrom >= 0 && moveCatTo >= 0) {
        std::swap(categories[static_cast<std::size_t>(moveCatFrom)],
                  categories[static_cast<std::size_t>(moveCatTo)]);
        if (selectedCategory == moveCatFrom) selectedCategory = moveCatTo;
        else if (selectedCategory == moveCatTo) selectedCategory = moveCatFrom;
        error.clear();
        changed = true;
    } else if (deleteCat >= 0) {
        categories.erase(categories.begin() + deleteCat);
        if (categories.empty()) selectedCategory = -1;
        else if (selectedCategory >= static_cast<int>(categories.size()))
            selectedCategory = static_cast<int>(categories.size()) - 1;
        renaming = false;
        error.clear();
        changed = true;
    }

    if (selectedCategory < 0 || static_cast<std::size_t>(selectedCategory) >= categories.size())
        return changed;

    Json& category = categories[static_cast<std::size_t>(selectedCategory)];
    if (!category.contains("lines") || !category.at("lines").is_array())
        category["lines"] = Json::array();

    ImGui::Spacing();
    if (!renaming) {
        if (ImGui::Button("Renomear categoria")) {
            renameBuffer = category.value("name", "");
            renaming = true;
            error.clear();
        }
    } else {
        const bool enterRename = inputText("##renomear_categoria", "Novo nome", renameBuffer, -1.f,
                                           ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("Aplicar") || enterRename) {
            const std::string name = trim(renameBuffer);
            if (name.empty()) {
                error = "Informe o nome da categoria.";
            } else if (categoryExists(categories, name, selectedCategory)) {
                error = "Já existe uma categoria com esse nome.";
            } else {
                category["name"] = name;
                renaming = false;
                error.clear();
                changed = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancelar")) {
            renaming = false;
            error.clear();
        }
    }

    ImGui::Separator();
    const std::string currentName = category.value("name", "");
    ImGui::TextColored(amber, "Falas · %s", currentName.c_str());
    if (ImGui::Button("+ Nova fala", {-1.f, 0.f})) {
        category.at("lines").push_back({{"text", "Nova fala"}});
        error.clear();
        changed = true;
    }

    Json& lines = category.at("lines");
    int moveLineFrom = -1, moveLineTo = -1, deleteLine = -1;
    for (std::size_t j = 0; j < lines.size(); ++j) {
        Json& line = lines[j];
        if (!line.is_object()) continue;
        ImGui::PushID(static_cast<int>(j));
        ImGui::Separator();

        dialogue::SpeechLine preview;
        preview.text = line.value("text", "");
        preview.title = line.contains("title") && line.at("title").is_string()
                            ? line.at("title").get<std::string>()
                            : std::string{};
        const std::string summary = dialogue::lineLabel(preview, 32);

        ImGui::TextDisabled("%zu. %s", j + 1, summary.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(j == 0);
        if (ImGui::ArrowButton("##subir_fala", ImGuiDir_Up)) {
            moveLineFrom = static_cast<int>(j);
            moveLineTo = static_cast<int>(j) - 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(j + 1 == lines.size());
        if (ImGui::ArrowButton("##descer_fala", ImGuiDir_Down)) {
            moveLineFrom = static_cast<int>(j);
            moveLineTo = static_cast<int>(j) + 1;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::SmallButton("×##f")) deleteLine = static_cast<int>(j);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Apagar fala");

        titleBuffer = preview.title;
        if (inputText("##titulo", "Título (opcional)", titleBuffer)) {
            const std::string cleanTitle = trim(titleBuffer);
            if (cleanTitle.empty()) line.erase("title");
            else line["title"] = titleBuffer;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;

        textBuffer = preview.text;
        const bool textEdited = inputMultiline("##texto", textBuffer, {-FLT_MIN, ImGui::GetTextLineHeight() * 3.5f});
        if (textEdited) {
            if (trim(textBuffer).empty()) {
                error = "O texto da fala não pode ficar vazio.";
            } else {
                line["text"] = textBuffer;
                error.clear();
            }
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
        ImGui::PopID();
    }

    if (moveLineFrom >= 0 && moveLineTo >= 0) {
        std::swap(lines[static_cast<std::size_t>(moveLineFrom)],
                  lines[static_cast<std::size_t>(moveLineTo)]);
        error.clear();
        changed = true;
    } else if (deleteLine >= 0) {
        lines.erase(lines.begin() + deleteLine);
        error.clear();
        changed = true;
    }

    return changed;
}
} // namespace venn
