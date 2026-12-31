#include "cast_panel.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

namespace venn {
namespace {
using Json = nlohmann::json;
using namespace ui;

const Json& field(const Json& object, const char* key) {
    static const Json absent;
    if (object.is_object()) {
        const auto it = object.find(key);
        if (it != object.end()) return *it;
    }
    return absent;
}

const std::string& text(const Json& object, const char* key) {
    static const std::string empty;
    const auto& value = field(object, key);
    return value.is_string() ? value.get_ref<const std::string&>() : empty;
}

bool danger(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Button, {.46f, .19f, .15f, 1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.58f, .24f, .19f, 1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.66f, .27f, .21f, 1});
    const bool pressed = ImGui::Button(label);
    ImGui::PopStyleColor(3);
    return pressed;
}

void pushKey(std::string_view key) {
    ImGui::PushID(static_cast<int>(std::hash<std::string_view>{}(key)));
}

char32_t nextChar(std::string_view& input) {
    const auto first = static_cast<unsigned char>(input.front());
    input.remove_prefix(1);
    if (first < 0xc0) return first;
    const unsigned extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (input.size() < extra) return first;
    char32_t result = first & (0x7f >> (extra + 1));
    for (unsigned i = 0; i < extra; ++i) {
        const auto byte = static_cast<unsigned char>(input[i]);
        if ((byte & 0xc0) != 0x80) return first;
        result = (result << 6) | (byte & 0x3f);
    }
    input.remove_prefix(extra);
    return result;
}

char32_t folded(char32_t c) {
    if (c >= U'A' && c <= U'Z') return c + (U'a' - U'A');
    if (c >= U'À' && c <= U'Þ' && c != U'×') c += U'à' - U'À';
    switch (c) {
        case U'à': case U'á': case U'â': case U'ã': case U'ä': return U'a';
        case U'ç': return U'c';
        case U'è': case U'é': case U'ê': case U'ë': return U'e';
        case U'ì': case U'í': case U'î': case U'ï': return U'i';
        case U'ò': case U'ó': case U'ô': case U'õ': case U'ö': return U'o';
        case U'ù': case U'ú': case U'û': case U'ü': return U'u';
        default: return c;
    }
}

bool matches(std::string_view value, std::string_view needle) {
    if (needle.empty()) return true;
    const auto first = folded(nextChar(needle));
    while (!value.empty()) {
        if (folded(nextChar(value)) != first) continue;
        if (needle.empty()) return true;
        auto tail = value;
        auto rest = needle;
        while (!rest.empty() && !tail.empty() && folded(nextChar(tail)) == folded(nextChar(rest))) {
            if (rest.empty()) return true;
        }
    }
    return false;
}

void line(ImDrawList& draw, ImVec2 pos, float right, ImU32 color, std::string_view label) {
    if (label.empty() || right <= pos.x) return;
    auto* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    const float width = right - pos.x;
    const auto* end = label.data() + label.size();
    const char* fit;
    const ImVec4 clip{pos.x, pos.y, right, pos.y + size + 1};
    font->CalcTextSizeA(size, width, 0, label.data(), end, &fit);
    if (fit == end) {
        draw.AddText(font, size, pos, color, label.data(), end, 0, &clip);
        return;
    }
    constexpr char ellipsis[] = "...";
    const float dots = font->CalcTextSizeA(size, FLT_MAX, 0, ellipsis).x;
    if (width <= dots) return;
    const float prefix = font->CalcTextSizeA(size, width - dots, 0, label.data(), end, &fit).x;
    if (fit != label.data()) draw.AddText(font, size, pos, color, label.data(), fit, 0, &clip);
    draw.AddText(font, size, {pos.x + prefix, pos.y}, color, ellipsis, nullptr, 0, &clip);
}

void warn(std::string_view message) {
    ImGui::PushStyleColor(ImGuiCol_Text, warning);
    ImGui::TextWrapped("%.*s", int(message.size()), message.data());
    ImGui::PopStyleColor();
}

void muted(std::string_view message) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%.*s", int(message.size()), message.data());
    ImGui::PopStyleColor();
}

std::string formatMeters(const Json& value) {
    char buf[32];
    const double h = value.is_number() ? value.get<double>() : 0.0;
    std::snprintf(buf, sizeof(buf), "%.2f m", h);
    return buf;
}

std::string formatSeconds(const Json& value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f s", value.is_number() ? value.get<double>() : 0.0);
    return buf;
}

std::string formatMemory(const Json& value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f MiB", (value.is_number() ? value.get<double>() : 0.0) / (1024.0 * 1024.0));
    return buf;
}

const char* preparationState(const Json& model) {
    return model.value("cached", false) ? "Reaproveitado" : "Refeito";
}
} // namespace

bool CastPanel::validId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    if (id.find("..") != std::string_view::npos) return false;
    const auto first = static_cast<unsigned char>(id.front());
    if (!std::isalnum(first)) return false;
    for (char ch : id) {
        const auto c = static_cast<unsigned char>(ch);
        if (!std::isalnum(c) && ch != '.' && ch != '_' && ch != '-') return false;
    }
    return true;
}

bool CastPanel::idTaken(std::string_view id) const {
    const auto& chars = field(listing, "personagens");
    if (!chars.is_array()) return false;
    return std::ranges::any_of(chars, [&](const Json& row) { return text(row, "id") == id; });
}

const Json* CastPanel::findCharacter(std::string_view id) const {
    const auto& chars = field(listing, "personagens");
    if (!chars.is_array()) return nullptr;
    for (const auto& row : chars) {
        if (text(row, "id") == id) return &row;
    }
    return nullptr;
}

std::string CastPanel::formatClips(const Json& entry) const {
    const auto& clips = field(entry, "clips");
    if (!clips.is_array() || clips.empty()) return "Só andar";
    std::string out;
    for (size_t i = 0; i < clips.size(); ++i) {
        if (i) out += ", ";
        out += text(clips[i], "rotulo");
    }
    return out;
}

std::string CastPanel::formatUses(const Json& entry) {
    const auto& count = field(entry, "use_count");
    const int n = count.is_number_integer() ? count.get<int>() : 0;
    if (n <= 0) return "Sem uso";
    if (n == 1) return "1 lugar";
    return std::to_string(n) + " lugares";
}

void CastPanel::resetForm() {
    modelPath.clear();
    clipsPath.clear();
    report = Json{};
    checkError.clear();
    formId.clear();
    formName.clear();
    formMovesLike.clear();
    autoFilled = false;
    checkPending = false;
    clipBindings.clear();
}

void CastPanel::openImport() {
    resetForm();
    modalOpenPending = true;
}

void CastPanel::offerFile(const std::string& target, std::string path) {
    if (target == "cast_model") {
        modelPath = std::move(path);
        autoFilled = false;
        clipBindings.clear();
        report = Json{};
        checkError.clear();
    } else if (target == "cast_clips") {
        clipsPath = std::move(path);
    }
    if (!modelPath.empty()) checkPending = true;
    if (!modalOpen) modalOpenPending = true;
}

void CastPanel::setStatus(bool running, const std::string& nextStage, float nextShare) {
    rebuilding = running;
    stage = nextStage;
    share = std::clamp(nextShare, 0.f, 1.f);
}

void CastPanel::fillSuggestions() {
    if (!autoFilled && report.is_object() && report.value("valido", false)) {
        formId = text(report, "id_sugerido");
        formName = text(report, "nome_sugerido");
        autoFilled = true;
    }
    // Pré-seleciona clipes auto-detectados sem sobrescrever escolhas manuais já feitas.
    if (!report.is_object()) return;
    for (const char* key : {"clipes", "clipes_externos"}) {
        const auto& list = field(report, key);
        if (!list.is_array()) continue;
        const bool external = std::string_view(key) == "clipes_externos";
        for (const auto& clip : list) {
            if (external && !clip.value("compativel", false)) continue;
            const auto& role = text(clip, "papel_sugerido");
            const auto& name = text(clip, "nome");
            if (role.empty() || name.empty() || clipBindings.contains(role)) continue;
            clipBindings[role] = external ? (clipsPath + ":" + name) : name;
        }
    }
}

void CastPanel::receive(const Json& operation, const Json& reply) {
    const auto& op = text(operation, "op");
    if (op == "list") {
        listing = reply;
        listed = true;
        listingInFlight = false;
        listingFailed = false;
        if (!selected.empty() && !findCharacter(selected)) selected.clear();
        return;
    }
    if (op == "report") {
        preparation = reply;
        return;
    }
    if (op == "check") {
        report = reply;
        checkError.clear();
        fillSuggestions();
        return;
    }
    if (op == "add" || op == "set" || op == "remove" || op == "undo") {
        listed = false;
        if (op == "remove" && text(operation, "id") == selected) selected.clear();
    }
}

void CastPanel::refuse(const Json& operation, const std::string& message) {
    const auto& op = text(operation, "op");
    if (op == "list") {
        listingInFlight = false;
        listingFailed = true;
        return;
    }
    if (op == "report") {
        preparation = Json::object();
        return;
    }
    if (op == "check") {
        report = Json{};
        checkError = message;
    }
}

void CastPanel::drawPreparation() const {
    const auto& models = field(preparation, "models");
    if (!models.is_array() || models.empty()) return;
    const auto rebuilt = std::ranges::count_if(models, [](const Json& model) { return !model.value("cached", false); });
    const std::string summary = "Última preparação: " + formatSeconds(field(preparation, "duration_s")) +
                                "  ·  pico de " + formatMemory(field(preparation, "peak_bytes")) + "  ·  " +
                                std::to_string(rebuilt) + " de " + std::to_string(models.size()) + " refeitos";
    if (ImGui::Button("Detalhes##preparacao")) ImGui::OpenPopup("##preparacao");
    ImGui::SetItemTooltip("Tempo, tamanho e motivo de cada personagem.");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", summary.c_str());
    ImGui::SetItemTooltip("%s", summary.c_str());

    if (!ImGui::BeginPopup("##preparacao")) return;
    ImGui::TextUnformatted(summary.c_str());
    const float width = std::min(px(700), ImGui::GetIO().DisplaySize.x * .9f);
    const float height = std::clamp(float(models.size() + 2) * ImGui::GetTextLineHeightWithSpacing(), px(120), px(320));
    if (ImGui::BeginTable("##modelos", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, {width, height})) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Personagem", ImGuiTableColumnFlags_WidthFixed, px(150));
        ImGui::TableSetupColumn("Situação", ImGuiTableColumnFlags_WidthFixed, px(105));
        ImGui::TableSetupColumn("Tempo", ImGuiTableColumnFlags_WidthFixed, px(75));
        ImGui::TableSetupColumn("Tamanho", ImGuiTableColumnFlags_WidthFixed, px(85));
        ImGui::TableSetupColumn("Motivo", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& model : models) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", text(model, "name").c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(preparationState(model));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(formatSeconds(field(model, "duration_s")).c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(formatMemory(field(model, "bytes")).c_str());
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", text(model, "reason").c_str());
        }
        ImGui::EndTable();
    }
    ImGui::EndPopup();
}

Json CastPanel::draw(const char* blocked) {
    Json action;
    const auto* payload = ImGui::GetDragDropPayload();
    const bool tryingClip = payload && payload->IsDataType("VENN_CLIP");
    const bool canUndo = listing.value("pode_desfazer", false) && !rebuilding;
    inputText("##busca_personagem", "Buscar personagem", query, std::min(px(220), ImGui::GetContentRegionAvail().x * .35f));
    const bool typing = ImGui::IsItemActive();
    ImGui::SameLine();
    if (ImGui::Button("Importar personagem...")) openImport();
    ImGui::SameLine();
    ImGui::BeginDisabled(!canUndo);
    if (ImGui::Button("Desfazer")) action = {{"op", "undo"}};
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", rebuilding ? "Aguarde a atualização do elenco." :
                          canUndo ? "Desfazer a última alteração de elenco." : "Nada a desfazer.");
    ImGui::SameLine();
    const char* help = tryingClip ? "Solte o clipe no personagem para ensaiar sem gravar." :
                       blocked ? blocked : "Arraste para a cena para criar um NPC, ou clique para ver detalhes.";
    const auto at = ImGui::GetCursorScreenPos();
    const float room = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy({std::max(1.f, room), ImGui::GetFrameHeight()});
    line(*ImGui::GetWindowDrawList(), {at.x, at.y + ImGui::GetStyle().FramePadding.y}, at.x + room,
         ImGui::GetColorU32(blocked && !tryingClip ? notice : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)), help);
    ImGui::SetItemTooltip("%s", help);

    if (rebuilding) {
        char overlay[128];
        std::snprintf(overlay, sizeof(overlay), "%s (%d%%)", stage.empty() ? "Preparando elenco..." : stage.c_str(), int(share * 100.f));
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, accent);
        ImGui::ProgressBar(share, {-FLT_MIN, 0}, overlay);
        ImGui::PopStyleColor();
    } else drawPreparation();

    if (ImGui::BeginChild("##grade_personagens")) {
        const auto& chars = field(listing, "personagens");
        std::vector<const Json*> shown;
        if (chars.is_array()) {
            for (const auto& row : chars) {
                if (matches(text(row, "name"), query) || matches(text(row, "id"), query)) shown.push_back(&row);
            }
        }
        if (shown.empty()) {
            muted(!listed ? "Carregando elenco..." : chars.is_array() && !chars.empty() ?
                  "Nada corresponde à busca." : "Nenhum personagem no elenco. Use Importar personagem...");
        } else {
            const float gap = px(6), width = px(228), height = ImGui::GetTextLineHeight() * 4.2f + px(14);
            const int count = int(shown.size());
            const int columns = std::max(1, int((ImGui::GetContentRegionAvail().x + gap) / (width + gap)));
            const auto found = std::ranges::find_if(shown, [&](const Json* row) { return text(*row, "id") == selected; });
            int current = found == shown.end() ? -1 : int(found - shown.begin());
            int chosen = -1, placed = -1;
            if (!tryingClip && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && (typing || !ImGui::IsAnyItemActive()) &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
                int next = current;
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) next = current < 0 ? 0 : std::min(current + columns, count - 1);
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && current >= columns) next = current - columns;
                if (!typing && ImGui::IsKeyPressed(ImGuiKey_RightArrow)) next = std::min(current + 1, count - 1);
                if (!typing && ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && current > 0) next = current - 1;
                if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
                    if (current < 0) next = 0;
                    else if (!blocked) placed = current;
                }
                if (next != current) chosen = current = next;
            }

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {gap, gap});
            for (int i = 0; i < count; ++i) {
                if (i % columns) ImGui::SameLine();
                const Json& row = *shown[i];
                const auto& cid = text(row, "id");
                const auto& cname = text(row, "name");
                const bool isSelected = cid == selected;
                const bool isFree = row.value("livre", false);
                const auto& warnings = field(row, "warnings");
                const bool hasWarn = warnings.is_array() && !warnings.empty();

                pushKey(cid);
                const auto pos = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::Selectable("##personagem", isSelected, ImGuiSelectableFlags_AllowDoubleClick, {width, height});
                if (clicked) {
                    chosen = i;
                    if (ImGui::IsMouseDoubleClicked(0) && !blocked) placed = i;
                }
                if (ImGui::IsItemVisible()) {
                    auto& drawList = *ImGui::GetWindowDrawList();
                    const float inset = px(7);
                    const float lh = ImGui::GetTextLineHeight();
                    const float right = pos.x + width - inset;
                    float y = pos.y + px(6);
                    const std::string title = isFree ? (cname + " [Livre]") : cname;
                    line(drawList, {pos.x + inset, y}, right,
                         ImGui::GetColorU32(isSelected ? accent : ImGui::GetStyleColorVec4(ImGuiCol_Text)), title);
                    y += lh;
                    const std::string meta = formatMeters(field(row, "height")) + "  ·  " + formatUses(row);
                    line(drawList, {pos.x + inset, y}, right, ImGui::GetColorU32(ImGuiCol_TextDisabled), meta);
                    y += lh;
                    line(drawList, {pos.x + inset, y}, right, ImGui::GetColorU32(ImGuiCol_TextDisabled), formatClips(row));
                    y += lh;
                    if (hasWarn) {
                        const std::string w = "! " + std::to_string(warnings.size()) +
                                              (warnings.size() == 1 ? " aviso" : " avisos");
                        line(drawList, {pos.x + inset, y}, right, ImGui::GetColorU32(warning), w);
                    }
                    drawList.AddRect(pos, {pos.x + width, pos.y + height},
                                     isSelected ? ImGui::GetColorU32(accent) : ImGui::GetColorU32(ImGuiCol_Border), 3);
                }
                if (tryingClip && ImGui::BeginDragDropTarget()) {
                    if (const auto* dropped = ImGui::AcceptDragDropPayload("VENN_CLIP")) {
                        action = {{"op","animation"},{"request",{{"op","retarget"},{"clip",static_cast<const char*>(dropped->Data)},{"character",cid},{"expect_file",text(row,"file")}}}};
                    }
                    ImGui::EndDragDropTarget();
                }
                if (!blocked && ImGui::BeginDragDropSource()) {
                    selected = cid;
                    ImGui::SetDragDropPayload("VENN_CHARACTER", cid.c_str(), cid.size() + 1, ImGuiCond_Once);
                    ImGui::TextUnformatted(cname.c_str());
                    ImGui::EndDragDropSource();
                } else if (ImGui::BeginItemTooltip()) {
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
                    ImGui::TextColored(accent, "%s", cname.c_str());
                    ImGui::Text("ID: %s", cid.c_str());
                    ImGui::Text("Altura: %s", formatMeters(field(row, "height")).c_str());
                    ImGui::TextWrapped("Clipes: %s", formatClips(row).c_str());
                    const auto& uses = field(row, "uses");
                    if (uses.is_array() && !uses.empty()) {
                        ImGui::TextUnformatted("Em uso:");
                        for (const auto& u : uses) {
                            ImGui::TextWrapped("  %s (%s)", text(u, "cena").c_str(), text(u, "peca").c_str());
                        }
                    } else {
                        muted("Sem uso nas cenas do projeto.");
                    }
                    if (hasWarn) {
                        ImGui::Spacing();
                        for (const auto& w : warnings) {
                            if (w.is_string()) warn(w.get_ref<const std::string&>());
                        }
                    }
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
                ImGui::PopID();
            }
            ImGui::PopStyleVar();

            if (chosen >= 0) {
                selected = text(*shown[chosen], "id");
                action = {{"op", "cast_inspect"}};
            }
            if (placed >= 0 && !blocked) {
                const auto& cid = text(*shown[placed], "id");
                selected = cid;
                action = {{"op", "cast_place"}, {"id", cid}};
            }
        }
    }
    ImGui::EndChild();
    return action;
}

Json CastPanel::importForm() {
    constexpr const char* title = "Importar personagem";
    if (modalOpenPending) {
        ImGui::OpenPopup(title);
        modalOpenPending = false;
    }
    const auto& size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x * .5f, size.y * .5f}, ImGuiCond_Appearing, {.5f, .5f});
    ImGui::SetNextWindowSize({std::min(px(720), size.x * .9f), 0}, ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints({px(560), 0}, {px(840), size.y * .85f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        modalOpen = false;
        return {};
    }
    modalOpen = true;
    Json action;

    if (checkPending && !modelPath.empty()) {
        checkPending = false;
        action = {{"op", "check"}, {"file", modelPath}, {"clips_file", clipsPath}};
    }

    if (section("Arquivo do modelo")) {
        const float pickW = buttonWidth("Escolher...");
        const float checkW = buttonWidth("Conferir");
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float fieldW = std::max(px(160), ImGui::GetContentRegionAvail().x - pickW - checkW - gap * 2);
        const bool enter = inputText("##modelo_path", "Caminho para .glb, .gltf ou .fbx", modelPath, fieldW,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if (ImGui::Button("Escolher...##modelo")) action = {{"op", "cast_pick"}, {"target", "cast_model"}};
        ImGui::SameLine();
        ImGui::BeginDisabled(modelPath.empty());
        if (ImGui::Button("Conferir") || (enter && !modelPath.empty())) {
            action = {{"op", "check"}, {"file", modelPath}, {"clips_file", clipsPath}};
        }
        ImGui::EndDisabled();
    }

    const bool hasReport = report.is_object() && report.contains("valido");
    const bool valid = hasReport && report.value("valido", false);

    if (section("Conferência")) {
        if (!checkError.empty()) {
            warn("Modelo recusado");
            warn(checkError);
        } else if (!hasReport) {
            muted("Escolha um arquivo .glb, .gltf ou .fbx e clique em Conferir.");
        } else if (!valid) {
            warn("Modelo recusado");
            const auto& problems = field(report, "problemas");
            if (problems.is_array()) {
                for (const auto& p : problems) {
                    if (p.is_string()) warn("! " + p.get_ref<const std::string&>());
                }
            }
            const auto& missing = field(report, "ossos_faltando");
            if (missing.is_array() && !missing.empty()) {
                std::string missText = "Ossos faltando: ";
                for (size_t i = 0; i < missing.size(); ++i) {
                    if (i) missText += ", ";
                    missText += missing[i].get_ref<const std::string&>();
                }
                ImGui::TextWrapped("%s", missText.c_str());
            }
            const auto& found = field(report, "ossos_achados");
            ImGui::TextDisabled("Ossos reconhecidos: %zu", found.is_array() ? found.size() : size_t(0));
        } else {
            const auto& found = field(report, "ossos_achados");
            const int tris = report.value("triangulos", 0);
            ImGui::TextColored(accent, "Modelo aprovado");
            ImGui::Text("Altura: %s  ·  Triângulos: %d  ·  Ossos achados: %zu",
                        formatMeters(field(report, "altura")).c_str(), tris, found.is_array() ? found.size() : size_t(0));
            const auto& warnings = field(report, "avisos");
            if (warnings.is_array()) {
                for (const auto& w : warnings) {
                    if (w.is_string()) warn(w.get_ref<const std::string&>());
                }
            }
            const auto& clips = field(report, "clipes");
            if (clips.empty()) {
                ImGui::TextWrapped("Sem clipes no arquivo: o andar e a corrida vêm da engine.");
            } else {
                std::string summary = "Clipes no arquivo: ";
                for (size_t i = 0; i < clips.size(); ++i) {
                    if (i) summary += ", ";
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), " (%.2f s)", clips[i].value("duracao", 0.0));
                    summary += text(clips[i], "nome") + buf;
                }
                ImGui::TextWrapped("%s", summary.c_str());
            }
            muted("Nomes automáticos procurados nos clipes incluem parado/idle, falando/talk, sentado/sit, caindo/fall, limpando/clean e demais poses da engine.");
        }
    }

    if (valid && section("Dados e clipes")) {
        label("Nome");
        inputText("##nome_personagem", "Nome exibido no editor", formName);
        label("ID");
        inputText("##id_personagem", "Ex.: visitante", formId);
        if (!formId.empty() && !validId(formId)) warn("Use apenas letras, números, ponto, hífen ou sublinhado.");
        else if (idTaken(formId)) warn("Este ID já existe no elenco.");

        label("Movimento como");
        const char* preview = formMovesLike.empty() ? "Nenhum" : formMovesLike.c_str();
        if (ui::beginCombo("##moves_like", preview)) {
            if (ImGui::Selectable("Nenhum", formMovesLike.empty())) formMovesLike.clear();
            const auto& chars = field(listing, "personagens");
            if (chars.is_array()) {
                for (const auto& row : chars) {
                    if (!field(row, "moves_like").is_null() && !text(row, "moves_like").empty()) continue;
                    const auto& cid = text(row, "id");
                    const std::string lbl = text(row, "name") + " (" + cid + ")";
                    if (ImGui::Selectable(lbl.c_str(), formMovesLike == cid)) formMovesLike = cid;
                }
            }
            ImGui::EndCombo();
        }

        label("Clipes externos");
        const float pickW = buttonWidth("Escolher...");
        const float readW = buttonWidth("Ler clipes");
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float fieldW = std::max(px(140), ImGui::GetContentRegionAvail().x - pickW - readW - gap * 2);
        inputText("##clips_path", "GLB opcional com animações extras", clipsPath, fieldW);
        ImGui::SameLine();
        if (ImGui::Button("Escolher...##clipes")) action = {{"op", "cast_pick"}, {"target", "cast_clips"}};
        ImGui::SameLine();
        ImGui::BeginDisabled(clipsPath.empty());
        if (ImGui::Button("Ler clipes")) action = {{"op", "check"}, {"file", modelPath}, {"clips_file", clipsPath}};
        ImGui::EndDisabled();

        // Monta opções de clipe: do modelo + externos compatíveis.
        struct Option { std::string label, value; };
        std::vector<Option> options;
        options.push_back({"Nenhum", ""});
        const auto& ownClips = field(report, "clipes");
        if (ownClips.is_array()) {
            for (const auto& c : ownClips) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), " (%.2f s)", c.value("duracao", 0.0));
                const auto& name = text(c, "nome");
                options.push_back({name + buf, name});
            }
        }
        const auto& extClips = field(report, "clipes_externos");
        if (extClips.is_array()) {
            for (const auto& c : extClips) {
                if (!c.value("compativel", false)) continue;
                char buf[64];
                std::snprintf(buf, sizeof(buf), " [externo, %.2f s]", c.value("duracao", 0.0));
                const auto& name = text(c, "nome");
                options.push_back({name + buf, clipsPath + ":" + name});
            }
        }

        if (ImGui::BeginChild("##tabela_clipes", {0, px(180)}, ImGuiChildFlags_Borders)) {
            if (ImGui::BeginTable("##clip_roles", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Papel", ImGuiTableColumnFlags_WidthFixed, px(140));
                ImGui::TableSetupColumn("Clipe", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                const auto& roles = field(listing, "papeis");
                if (roles.is_array()) {
                    for (const auto& role : roles) {
                        const auto& roleKey = text(role, "id");
                        const auto& roleLabel = text(role, "rotulo");
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(roleLabel.c_str());
                        ImGui::TableNextColumn();
                        const std::string currentVal = clipBindings.contains(roleKey) ? clipBindings[roleKey] : "";
                        std::string currentLabel = "Nenhum";
                        for (const auto& opt : options) {
                            if (opt.value == currentVal) { currentLabel = opt.label; break; }
                        }
                        ImGui::PushID(roleKey.c_str());
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        if (ui::beginCombo("##clipe", currentLabel.c_str())) {
                            for (const auto& opt : options) {
                                if (ImGui::Selectable(opt.label.c_str(), opt.value == currentVal)) {
                                    if (opt.value.empty()) clipBindings.erase(roleKey);
                                    else clipBindings[roleKey] = opt.value;
                                }
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
        }
        ImGui::EndChild();
    }

    ImGui::Spacing();
    ImGui::Separator();
    const bool nameEmpty = formName.find_first_not_of(" \t\r\n") == std::string::npos;
    const bool canImport = valid && validId(formId) && !idTaken(formId) && !nameEmpty;
    ImGui::BeginDisabled(!canImport);
    ImGui::PushStyleColor(ImGuiCol_Button, accent);
    ImGui::PushStyleColor(ImGuiCol_Text, {.06f, .09f, .1f, 1});
    if (ImGui::Button("Importar")) {
        Json clipsJson = Json::object();
        for (const auto& [k, v] : clipBindings) {
            if (!v.empty()) clipsJson[k] = v;
        }
        action = {
            {"op", "add"},
            {"file", modelPath},
            {"id", formId},
            {"name", formName},
        };
        if (!formMovesLike.empty()) action["moves_like"] = formMovesLike;
        if (!clipsJson.empty()) action["clips"] = std::move(clipsJson);
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return action;
}

bool CastPanel::inspector(const char* blocked, Json& action) {
    (void)blocked;
    if (selected.empty()) return false;
    const Json* entry = findCharacter(selected);
    if (!entry) return false;

    const auto& cid = text(*entry, "id");
    const auto& cname = text(*entry, "name");
    if (renameTarget != cid) {
        renameTarget = cid;
        renameBuffer = cname;
    }

    ImGui::PushID("personagem_selecionado");
    ImGui::PushStyleColor(ImGuiCol_Text, accent);
    ImGui::TextWrapped("%s", cname.c_str());
    ImGui::PopStyleColor();
    muted(entry->value("livre", false) ? "Personagem livre da engine" : "Personagem do projeto");
    ImGui::Text("ID: %s", cid.c_str());
    ImGui::Text("Altura: %s  ·  Raio: %s",
                formatMeters(field(*entry, "height")).c_str(),
                formatMeters(field(*entry, "radius")).c_str());

    if (section("Renomear")) {
        const bool enter = inputText("##novo_nome", "Nome exibido", renameBuffer, -FLT_MIN, ImGuiInputTextFlags_EnterReturnsTrue);
        const bool changed = !renameBuffer.empty() && renameBuffer != cname;
        ImGui::BeginDisabled(!changed);
        if (ImGui::Button("Salvar nome") || (enter && changed)) {
            action = {{"op", "set"}, {"id", cid}, {"name", renameBuffer}};
        }
        ImGui::EndDisabled();
    }

    if (section("Clipes")) {
        ImGui::TextWrapped("%s", formatClips(*entry).c_str());
    }

    if (const auto& models = field(preparation, "models"); models.is_array()) {
        const auto model = std::ranges::find_if(models, [&](const Json& row) { return text(row, "id") == cid; });
        if (model != models.end() && section("Última preparação")) {
            ImGui::TextWrapped("%s em %s  ·  %s", preparationState(*model),
                               formatSeconds(field(*model, "duration_s")).c_str(),
                               formatMemory(field(*model, "bytes")).c_str());
            ImGui::TextWrapped("Motivo: %s", text(*model, "reason").c_str());
        }
    }

    const auto& warnings = field(*entry, "warnings");
    if (warnings.is_array() && !warnings.empty() && section("Avisos")) {
        for (const auto& w : warnings) {
            if (w.is_string()) warn(w.get_ref<const std::string&>());
        }
    }

    if (section("Onde é usado")) {
        const auto& uses = field(*entry, "uses");
        if (!uses.is_array() || uses.empty()) {
            muted("Não está em uso em nenhuma cena nem em moves_like.");
        } else {
            for (const auto& u : uses) {
                ImGui::TextWrapped("%s (%s)", text(u, "cena").c_str(), text(u, "peca").c_str());
            }
        }
    }

    ImGui::Spacing();
    const bool canRemove = entry->value("can_remove", false);
    const auto& uses = field(*entry, "uses");
    const bool inUse = uses.is_array() && !uses.empty();
    ImGui::BeginDisabled(!canRemove || rebuilding);
    if (danger("Remover")) action = {{"op", "remove"}, {"id", cid}};
    ImGui::EndDisabled();
    if (!canRemove) {
        std::string tip = inUse ? "Em uso em: " : "O elenco precisa de pelo menos um personagem.";
        if (inUse) {
            for (size_t i = 0; i < uses.size(); ++i) {
                if (i) tip += "; ";
                tip += text(uses[i], "cena") + " (" + text(uses[i], "peca") + ")";
            }
        }
        ImGui::SetItemTooltip("%s", tip.c_str());
    } else if (rebuilding) {
        ImGui::SetItemTooltip("Aguarde a atualização do elenco.");
    }
    ImGui::PopID();
    return true;
}
} // namespace venn
