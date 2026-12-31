#include "dialogue_panel.hpp"
#include "../case/dialogue.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using namespace ui;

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

void interviewLabel(const char* text) {
    ImGui::PushTextWrapPos();
    ImGui::TextColored(skin::soft, "%s", text);
    ImGui::PopTextWrapPos();
    ImGui::SetNextItemWidth(-FLT_MIN);
}

// Só transfere o texto ao rascunho ao concluir a edição.
bool interviewText(Json& item, const char* key, const char* label, bool optional = false) {
    const auto previous = item.find(key);
    auto value = previous == item.end() ? std::string{} : previous->get<std::string>();
    ImGui::PushID(key);
    interviewLabel(label);
    inputText("##valor", "", value);
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::PopID();
    if (!done) return false;

    value = trim(value);
    if (optional && value.empty()) return item.erase(key) != 0;
    if (previous != item.end() && *previous == value) return false;
    item[key] = std::move(value);
    return true;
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

// Posição no texto sob um ponto do bloco quebrado em linhas, pela mesma regra de quebra do ImGui.
int caretAt(const std::string& text, float width, ImVec2 point) {
    auto* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    const char *begin = text.data(), *end = begin + text.size(), *line = begin;
    for (float bottom = size;; bottom += size) {
        const char* paragraph = std::find(line, end, '\n');
        const char* stop = font->CalcWordWrapPositionA(size / font->FontSize, line, paragraph, width);
        const char* next = stop;
        while (next < paragraph && (*next == ' ' || *next == '\t')) ++next;
        if (next == paragraph && next < end) ++next;
        if (point.y < bottom || next >= end || next == line) {
            const char* at = line;
            font->CalcTextSizeA(size, std::max(point.x, 0.f), 0, line, stop, &at);
            return static_cast<int>(at - begin);
        }
        line = next;
    }
}

struct SpeechInput {
    std::string* buffer;
    int* caret;
};

int speechCallback(ImGuiInputTextCallbackData* data) {
    const auto& input = *static_cast<SpeechInput*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        input.buffer->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = input.buffer->data();
    } else if (*input.caret >= 0) {
        data->CursorPos = data->SelectionStart = data->SelectionEnd = std::min(*input.caret, data->BufTextLen);
        // Com o botão ainda apertado, o ImGui moveria o cursor pela linha sem quebra.
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) *input.caret = -1;
    }
    return 0;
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

Json* DialoguePanel::open(Json& draft, const std::string& npcId) {
    if (!draft.contains("npcs") || !draft.at("npcs").is_object()) return nullptr;
    auto npcIt = draft.at("npcs").find(npcId);
    if (npcIt == draft.at("npcs").end() || !npcIt->is_object()) return nullptr;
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
    return &categories;
}

bool DialoguePanel::draw(Json& draft, const std::string& npcId) {
    Json* categories = open(draft, npcId);
    if (!categories || !section("Falas")) return false;
    ImGui::PushID("falas");
    bool changed = false;
    // Os mesmos campos em dois lugares disputariam o texto em edição.
    if (enlarged) ImGui::TextDisabled("Abertas na janela grande.");
    else {
        if (ImGui::Button("Abrir em tamanho grande", {-1.f, 0.f})) enlarge = true;
        changed = drawCategories(*categories);
        ImGui::Separator();
        changed |= drawLines(*categories);
    }
    ImGui::PopID();
    return changed;
}

bool DialoguePanel::expanded(Json& draft) {
    constexpr const char* id = "###falas_ampliadas";
    if (enlarge) ImGui::OpenPopup(id);
    enlarge = false;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x * .5f, screen.y * .5f}, ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowSize({std::min(px(1180), screen.x * .92f), screen.y * .86f});
    const auto name = Json::json_pointer("/npcs") / activeNpc / "name";
    const std::string title = "Falas de " + (draft.contains(name) ? draft.at(name).get<std::string>() : activeNpc) + id;
    bool stay = true;
    enlarged = ImGui::BeginPopupModal(title.c_str(), &stay, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                                            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    if (!enlarged) return false;
    bool changed = false;
    if (Json* categories = open(draft, activeNpc)) {
        if (ImGui::BeginChild("##categorias", {px(320), 0}, ImGuiChildFlags_Borders)) changed = drawCategories(*categories);
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##falas", {0, 0}, ImGuiChildFlags_Borders)) changed |= drawLines(*categories);
        ImGui::EndChild();
    } else ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return changed;
}

bool DialoguePanel::drawCategories(Json& categories) {
    bool changed = false;
    if (!error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, warning);
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    group("Categorias");
    const bool enterNew = inputText("##nova_categoria", "Nova categoria", newCategory,
                                    std::max(px(80), ImGui::GetContentRegionAvail().x - px(66)),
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
                              {std::max(px(40), ImGui::GetContentRegionAvail().x - px(108)), 0.f})) {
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

    if (selectedCategory < 0) return changed;
    Json& category = categories[static_cast<std::size_t>(selectedCategory)];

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

    return changed;
}

bool DialoguePanel::drawLines(Json& categories) {
    if (selectedCategory < 0) return false;
    bool changed = false;
    Json& category = categories[static_cast<std::size_t>(selectedCategory)];
    if (!category.contains("lines") || !category.at("lines").is_array())
        category["lines"] = Json::array();

    const std::string currentName = category.value("name", "");
    group(("Falas · "+currentName).c_str());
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
        ImGui::SameLine(std::max(px(120), ImGui::GetContentRegionMax().x - px(88)));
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

        changed |= speech(line, preview.text);
        if (ImGui::CollapsingHeader("Identidade e entrevista")) {
            changed |= interviewText(line, "id", "ID da fala", true);
            changed |= interview(line);
        }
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

bool DialoguePanel::interview(Json& line) {
    auto when = line.find("when");
    if (when == line.end() || !when->contains("entrevista")) {
        const auto title = line.find("title");
        if (title == line.end() || !title->is_string() || title->get_ref<const std::string&>().empty() ||
            !ImGui::Button("+ Respostas condicionais"))
            return false;
        line["when"]["entrevista"] = {{"fato", ""}, {"variantes", Json::array()}};
        return true;
    }

    if (ImGui::Button("Remover respostas condicionais")) {
        when->erase("entrevista");
        if (when->empty()) line.erase(when);
        return true;
    }

    ImGui::TextWrapped("A primeira variante elegível reutiliza o texto e a voz da fala de resposta. "
                       "Ao salvar, vale a mesma validação do terminal.");

    auto& policy = when->at("entrevista");
    bool changed = interviewText(policy, "fato", "ID do fato lembrado");
    auto& variants = policy.at("variantes");
    if (ImGui::Button("+ Variante")) {
        variants.push_back({{"fala", ""}, {"modo", "desconhece"}, {"procedencia", ""}});
        changed = true;
    }

    static constexpr std::array modes{"direta", "relato", "desconhece", "omite", "engano"};
    int moveFrom = -1, moveTo = -1, remove = -1;
    for (std::size_t i = 0; i < variants.size(); ++i) {
        auto& variant = variants[i];
        const int index = static_cast<int>(i);
        ImGui::PushID(index);
        ImGui::Separator();
        ImGui::TextDisabled("Variante %zu", i + 1);

        changed |= interviewText(variant, "fala", "ID da fala de resposta");
        ImGui::TextWrapped("Use uma fala sem título da mesma pessoa.");

        auto& modeValue = variant.at("modo");
        const std::string_view storedMode = modeValue.get_ref<const std::string&>();
        int mode = static_cast<int>(std::find(modes.begin(), modes.end(), storedMode) - modes.begin());
        interviewLabel("Modo");
        const bool modeChanged = ui::combo("##modo", &mode, modes);
        if (modeChanged) modeValue = modes[mode];
        const bool reported = modeValue == "relato";
        if (modeChanged) {
            if (!reported) variant.erase("fonte");
            changed = true;
        }

        changed |= interviewText(variant, "procedencia", "Fonte declarada no caderno");
        changed |= interviewText(variant, "perfil", "ID do perfil", true);
        changed |= interviewText(variant, "disposicao", "Expressão exigida", true);
        changed |= interviewText(variant, "prova", "ID de prova apresentada", true);
        if (reported)
            changed |= interviewText(variant, "fonte", "ID do informante imediato", true);

        bool minimum = variant.contains("confianca_min");
        if (ImGui::Checkbox("Exigir confiança mínima", &minimum)) {
            if (minimum) variant["confianca_min"] = .5;
            else variant.erase("confianca_min");
            changed = true;
        }
        if (minimum) {
            const double previous = variant.at("confianca_min").get<double>();
            double confidence = previous;
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputDouble("##confianca_min", &confidence, 0., 0., "%.6g");
            const bool done = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SetItemTooltip("De 0 a 1.");
            if (done && std::isfinite(confidence)) {
                confidence = std::clamp(confidence, 0., 1.);
                if (confidence != previous) {
                    variant["confianca_min"] = confidence;
                    changed = true;
                }
            }
        }

        const bool actionsFit = ImGui::GetContentRegionAvail().x >= buttonWidth("Remover variante") +
            2 * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x);
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##subir", ImGuiDir_Up)) {
            moveFrom = index;
            moveTo = index - 1;
        }
        ImGui::SetItemTooltip("Subir");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(i + 1 == variants.size());
        if (ImGui::ArrowButton("##descer", ImGuiDir_Down)) {
            moveFrom = index;
            moveTo = index + 1;
        }
        ImGui::SetItemTooltip("Descer");
        ImGui::EndDisabled();
        if (actionsFit) ImGui::SameLine();
        if (ImGui::Button("Remover variante")) remove = index;
        ImGui::PopID();
    }

    if (moveFrom >= 0) {
        std::swap(variants[static_cast<std::size_t>(moveFrom)], variants[static_cast<std::size_t>(moveTo)]);
        changed = true;
    } else if (remove >= 0) {
        variants.erase(variants.begin() + remove);
        changed = true;
    }
    return changed;
}

// O campo do ImGui não quebra linha. Parado, fica transparente sobre o texto quebrado; em edição, mostra
// a linha corrida e o texto quebrado logo abaixo. As quebras são só do desenho e nunca entram no texto.
bool DialoguePanel::speech(Json& line, const std::string& text) {
    const ImGuiID id = ImGui::GetID("##texto");
    const bool editing = id == activeText;
    const auto& pad = ImGui::GetStyle().FramePadding;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, wrap = std::max(px(40), width - 2 * pad.x);
    const float row = ImGui::GetTextLineHeight();
    const float tall = std::max(row, ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap).y);
    const auto typed = static_cast<float>(std::ranges::count(text, '\n') + 1);
    const float height = (editing ? row * std::min(typed, 6.f) : tall) + 2 * pad.y;
    if (!editing) {
        auto& list = *ImGui::GetWindowDrawList();
        list.AddRectFilled(at, {at.x + width, at.y + height}, ImGui::GetColorU32(ImGuiCol_FrameBg),
                           ImGui::GetStyle().FrameRounding);
        list.AddText(ImGui::GetFont(), ImGui::GetFontSize(), {at.x + pad.x, at.y + pad.y},
                     ImGui::GetColorU32(ImGuiCol_Text), text.data(), text.data() + text.size(), wrap);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, 0);
    }

    textBuffer = text;
    SpeechInput input{&textBuffer, &caret};
    const bool edited = ImGui::InputTextMultiline("##texto", textBuffer.data(), textBuffer.capacity() + 1, {width, height},
        ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CallbackAlways, speechCallback, &input);
    if (!editing) ImGui::PopStyleColor(2);
    if (edited) {
        if (trim(textBuffer).empty()) {
            error = "O texto da fala não pode ficar vazio.";
        } else {
            line["text"] = textBuffer;
            error.clear();
        }
    }
    if (ImGui::IsItemActivated()) {
        activeText = id;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        // Pelo teclado, o ImGui já escolhe a posição.
        caret = ImGui::IsMouseClicked(ImGuiMouseButton_Left)
                    ? caretAt(text, wrap, {mouse.x - at.x - pad.x, mouse.y - at.y - pad.y}) : -1;
    } else if (editing && !ImGui::IsItemActive()) activeText = 0;
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    if (editing) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped("%s", textBuffer.c_str());
        ImGui::PopStyleColor();
    }
    return done;
}
} // namespace venn
