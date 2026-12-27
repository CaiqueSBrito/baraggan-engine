#include "movement_panel.hpp"
#include "actors.hpp"
#include "editor_ui.hpp"
#include "motion.hpp"
#include "search.hpp"
#include "text_input.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

namespace venn {
namespace {
using Json = nlohmann::json;
using namespace ui;

constexpr size_t StateMaxLen = 40;
constexpr const char* NormalState = "Normal";
constexpr std::array<const char*, 4> OptionalFields{"speeds", "rate", "depth", "weights"};

struct WhenOption {
    const char* key;
    const char* label;
};

constexpr std::array<WhenOption, 7> WhenOptions{{
    {"", "Só por blueprint"},
    {"idle", "Parado"},
    {"walk", "Andando"},
    {"run", "Correndo"},
    {"limp", "Ferido"},
    {"crouch", "Agachado"},
    {"armed", "Mirando"},
}};

const char* whenLabelFor(std::string_view key) {
    for (const auto& opt : WhenOptions)
        if (key == opt.key) return opt.label;
    return "";
}

size_t utf8Len(std::string_view s) {
    size_t count = 0;
    for (char c : s)
        if ((uint8_t(c) & 0xC0u) != 0x80u) ++count;
    return count;
}

bool isSpace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string trimCopy(std::string_view s) {
    size_t start = 0;
    size_t end = s.size();
    while (start < end && isSpace(uint8_t(s[start]))) ++start;
    while (end > start && isSpace(uint8_t(s[end - 1]))) --end;
    return std::string(s.substr(start, end - start));
}

// ID sem acento, com hífen no lugar do que não é letra nem número.
std::string slugify(std::string_view name) {
    std::string out;
    for (const char c : search::fold(name)) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
        if (out.size() >= 48) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string("movimento") : out;
}

std::string uniqueSlug(std::string_view name, const Json& projectMovements) {
    const std::string base = slugify(name);
    if (!projectMovements.is_object() || !projectMovements.contains(base)) return base;
    for (int n = 2; n < 10000; ++n) {
        const std::string candidate = base.substr(0, std::min<size_t>(base.size(), 58)) + "-" + std::to_string(n);
        if (!projectMovements.contains(candidate)) return candidate;
    }
    return base + "-novo";
}

double rounded(float v) {
    return std::round(double(v) * 100.0) / 100.0;
}

void clearOwnerMovement(Json& draft, const std::string& owner) {
    const auto motionIt = draft.find("motion");
    if (motionIt == draft.end() || !motionIt->is_object()) return;
    const auto ownerIt = motionIt->find(owner);
    if (ownerIt == motionIt->end() || !ownerIt->is_object()) return;
    ownerIt->erase("movement");
    if (ownerIt->empty()) motionIt->erase(ownerIt);
    if (motionIt->empty()) draft.erase(motionIt);
}

bool hasStateNamed(const Json& mov, std::string_view stateName) {
    if (!mov.is_object()) return false;
    const auto it = mov.find("states");
    if (it == mov.end() || !it->is_array()) return false;
    for (const auto& st : *it)
        if (st.is_object() && st.contains("name") && st["name"].is_string() && st["name"] == stateName)
            return true;
    return false;
}

bool sameScene(std::string_view useScene, std::string_view currentScene) {
    if (currentScene.empty()) return false;
    if (useScene == currentScene) return true;
    if (useScene.size() == currentScene.size() + 6 && useScene.starts_with("cenas/") &&
        useScene.substr(6) == currentScene)
        return true;
    return false;
}

struct Usage {
    int totalUses = 0;
    int otherDraftCount = 0;
    int otherSceneUses = 0;
    int diskUses = 0;
    bool inUse = false;
};

Usage countUsage(const Json& draft, const std::string& owner, const std::string& chosenId,
                 const Json& mov, std::string_view currentScene) {
    Usage u;
    int draftCount = 0;
    if (const auto motionIt = draft.find("motion"); motionIt != draft.end() && motionIt->is_object()) {
        for (const auto& [k, v] : motionIt->items()) {
            if (v.is_object() && v.contains("movement") && v["movement"].is_string() && v["movement"] == chosenId) {
                ++draftCount;
                if (k != owner) ++u.otherDraftCount;
            }
        }
    }
    if (const auto usesIt = mov.find("uses"); usesIt != mov.end() && usesIt->is_array()) {
        u.diskUses = int(usesIt->size());
        for (const auto& entry : *usesIt) {
            const std::string cena = entry.is_object() && entry.contains("cena") && entry["cena"].is_string()
                ? entry["cena"].get<std::string>() : std::string{};
            if (!sameScene(cena, currentScene)) ++u.otherSceneUses;
        }
    }
    u.totalUses = std::max(1, draftCount + u.otherSceneUses);
    u.inUse = (u.diskUses > 0 || u.otherDraftCount > 0);
    return u;
}

std::string validateNewStateName(const std::string& candidate, const Json& states, int ignoreIndex = -1) {
    if (candidate.empty()) return "Escreva o nome do estado.";
    if (candidate == NormalState) return "\"Normal\" é reservado e volta ao automático.";
    if (utf8Len(candidate) > StateMaxLen) return "Use no máximo 40 caracteres.";
    if (states.is_array()) {
        for (int i = 0; i < int(states.size()); ++i) {
            if (i == ignoreIndex) continue;
            if (states[i].is_object() && states[i].contains("name") && states[i]["name"].is_string() &&
                states[i]["name"] == candidate)
                return "Já existe um estado com este nome.";
        }
    }
    return {};
}

} // namespace

MovementPanel::Reply MovementPanel::draw(Json& draft, const std::string& owner, const Json& projectMovements,
                                         const Actors& actors, bool rehearsing,
                                         const std::string& activeState, std::string_view currentScene) {
    Reply reply;

    std::string chosenId;
    bool lost = false; // Aponta para um movimento que saiu do projeto.
    if (const auto motionIt = draft.find("motion"); motionIt != draft.end() && motionIt->is_object()) {
        if (const auto ownerIt = motionIt->find(owner); ownerIt != motionIt->end() && ownerIt->is_object()) {
            if (const auto mIt = ownerIt->find("movement"); mIt != ownerIt->end() && mIt->is_string()) {
                const std::string candidate = mIt->get<std::string>();
                if (projectMovements.is_object() && projectMovements.contains(candidate))
                    chosenId = candidate;
                else lost = true;
            }
        }
    }

    if (owner != lastOwner || chosenId != lastMovId) {
        lastOwner = owner;
        lastMovId = chosenId;
        stateNameBuffers.clear();
        dragKey.clear();
        dragging = false;
    }

    const Json* mov = (!chosenId.empty() && projectMovements.is_object()) ? &projectMovements.at(chosenId) : nullptr;
    const std::string chosenName = mov
        ? mov->value("name", chosenId)
        : std::string(lost ? "Movimento apagado" : "Básico");

    // 1. Movimento
    label("Movimento");
    if (ui::beginCombo("##movimento", chosenName.c_str())) {
        if (ImGui::Selectable("Básico", chosenId.empty() && !lost) && (lost || !chosenId.empty())) {
            clearOwnerMovement(draft, owner);
            reply.sceneChanged = true;
            if (!activeState.empty()) {
                reply.stateChanged = true;
                reply.rehearsalState.clear();
            }
            chosenId.clear();
            mov = nullptr;
        }
        if (projectMovements.is_object() && !projectMovements.empty()) {
            ImGui::Separator();
            std::vector<std::pair<std::string, std::string>> sorted;
            for (const auto& [mid, spec] : projectMovements.items()) {
                if (spec.is_object())
                    sorted.emplace_back(spec.value("name", mid), mid);
            }
            std::ranges::sort(sorted, [](const auto& a, const auto& b) {
                return a.first != b.first ? a.first < b.first : a.second < b.second;
            });
            for (const auto& [labelText, mid] : sorted) {
                ImGui::PushID(mid.c_str());
                if (ImGui::Selectable(labelText.c_str(), mid == chosenId) && mid != chosenId) {
                    draft["motion"][owner]["movement"] = mid;
                    reply.sceneChanged = true;
                    if (!activeState.empty() && !hasStateNamed(projectMovements.at(mid), activeState)) {
                        reply.stateChanged = true;
                        reply.rehearsalState.clear();
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::Separator();
        if (ImGui::Selectable("Novo movimento...")) {
            newMovementName.clear();
            openNewModal = true;
        }
        ImGui::EndCombo();
    }

    // Modal "Novo movimento"
    constexpr const char* newModalTitle = "Novo movimento";
    if (openNewModal) {
        ImGui::OpenPopup(newModalTitle);
        openNewModal = false;
    }
    const auto displaySize = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({displaySize.x * .5f, displaySize.y * .5f}, ImGuiCond_Appearing, {.5f, .5f});
    ImGui::SetNextWindowSizeConstraints({ui::px(420),0},{FLT_MAX,FLT_MAX});
    if (ImGui::BeginPopupModal(newModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const bool enter = inputText("##nome_mov", "Ex.: Idoso cansado", newMovementName, -FLT_MIN,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(-1);
        const std::string trimmed = trimCopy(newMovementName);
        ui::foot({"Cancelar","Criar"});
        if (ui::choice("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        ImGui::BeginDisabled(trimmed.empty());
        if (ui::primary("Criar") || (enter && !trimmed.empty())) {
            const std::string newId = uniqueSlug(trimmed, projectMovements);
            draft["motion"][owner]["movement"] = newId;
            reply.sceneChanged = true;
            reply.castAction = {
                {"op", "movement_set"},
                {"id", newId},
                {"name", trimmed},
                {"states", Json::array()},
            };
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    // Quando "Básico": mostra só o botão "Ver movimento" e retorna.
    if (chosenId.empty() || !mov) {
        ImGui::Spacing();
        if (ImGui::Button(rehearsing ? "Parar" : "Ver movimento", {-1, 0}))
            reply.toggleRehearsal = true;
        ImGui::SetItemTooltip("Ele anda, faz curva, corre, recua, vai de lado e vira, sem mudar nada na cena.");
        return reply;
    }

    // 2. Frase de usos e botões Renomear / Duplicar / Apagar
    const Usage usage = countUsage(draft, owner, chosenId, *mov, currentScene);
    ImGui::PushTextWrapPos();
    if (usage.totalUses == 1)
        ImGui::TextDisabled("1 personagem usa este movimento.");
    else
        ImGui::TextDisabled("%d personagens usam este movimento. O que mudar aqui muda em todos.", usage.totalUses);
    ImGui::PopTextWrapPos();

    bool single = false;
    const float btnWidth = actionWidth({"Renomear", "Duplicar", "Apagar"}, single);
    if (ImGui::Button("Renomear", {btnWidth, 0})) {
        renameBuffer = chosenName;
        openRenameModal = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Duplicar", {btnWidth, 0})) {
        const std::string copyName = chosenName + " (cópia)";
        const std::string copyId = uniqueSlug(copyName, projectMovements);
        Json action = {
            {"op", "movement_set"},
            {"id", copyId},
            {"name", copyName},
            {"states", mov->contains("states") && mov->at("states").is_array() ? mov->at("states") : Json::array()},
        };
        for (const char* opt : OptionalFields)
            if (mov->contains(opt)) action[opt] = mov->at(opt);
        draft["motion"][owner]["movement"] = copyId;
        reply.sceneChanged = true;
        reply.castAction = std::move(action);
    }
    if (single) ImGui::SameLine();
    std::string delWhy;
    if (usage.inUse) {
        if (usage.otherDraftCount > 0 || usage.otherSceneUses > 0)
            delWhy = "Em uso por " + std::to_string(usage.totalUses) + " personagens. Troque para Básico antes de apagar.";
        else
            delWhy = "Em uso na cena salva. Troque para Básico e salve (Ctrl+S) antes de apagar.";
    }
    redButton();
    if (act("Apagar", delWhy.c_str(), "Remove este movimento do projeto.", btnWidth)) {
        clearOwnerMovement(draft, owner);
        reply.sceneChanged = true;
        reply.castAction = {{"op", "movement_remove"}, {"id", chosenId}};
        if (!activeState.empty()) {
            reply.stateChanged = true;
            reply.rehearsalState.clear();
        }
    }
    ImGui::PopStyleColor(4);

    // Modal "Renomear movimento"
    constexpr const char* renameModalTitle = "Renomear movimento";
    if (openRenameModal) {
        ImGui::OpenPopup(renameModalTitle);
        openRenameModal = false;
    }
    ImGui::SetNextWindowPos({displaySize.x * .5f, displaySize.y * .5f}, ImGuiCond_Appearing, {.5f, .5f});
    ImGui::SetNextWindowSizeConstraints({ui::px(420),0},{FLT_MAX,FLT_MAX});
    if (ImGui::BeginPopupModal(renameModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const bool enter = inputText("##renomear_mov", "Nome do movimento", renameBuffer, -FLT_MIN,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(-1);
        const std::string trimmed = trimCopy(renameBuffer);
        const bool canSave = !trimmed.empty() && trimmed != chosenName;
        ui::foot({"Cancelar","Salvar"});
        if (ui::choice("Cancelar")) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        ImGui::BeginDisabled(!canSave);
        if (ui::primary("Salvar") || (enter && canSave)) {
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"name", trimmed}};
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }

    // 3. Estados
    const Json states = mov->contains("states") && mov->at("states").is_array() ? mov->at("states") : Json::array();
    if (stateNameBuffers.size() != states.size()) {
        stateNameBuffers.resize(states.size());
        for (size_t i = 0; i < states.size(); ++i)
            stateNameBuffers[i] = states[i].is_object() ? states[i].value("name", std::string{}) : std::string{};
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Estados");
    if (states.empty()) ImGui::TextDisabled("Nenhum estado. Vale o básico.");

    const auto styles = actors.motionStyles();
    const float gap = px(4);
    for (size_t i = 0; i < states.size(); ++i) {
        const Json& st = states[i];
        if (!st.is_object()) continue;
        const std::string sname = st.value("name", std::string{});
        const std::string whenKey = st.contains("when") && st["when"].is_string() ? st["when"].get<std::string>() : std::string{};
        const char* wLabel = whenKey.empty() ? "" : whenLabelFor(whenKey);
        const std::string header = sname + (wLabel[0] ? std::string(" · ") + wLabel : std::string{}) + "###estado";

        ImGui::PushID(int(i));
        if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding)) {
            // Nome
            label("Nome");
            inputText("##nome", "Nome do estado", stateNameBuffers[i], -FLT_MIN);
            if (!ImGui::IsItemActive() && !ImGui::IsItemDeactivatedAfterEdit() && stateNameBuffers[i] != sname) {
                stateNameBuffers[i] = sname;
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const std::string nextName = trimCopy(stateNameBuffers[i]);
                if (nextName != sname) {
                    const std::string problem = validateNewStateName(nextName, states, int(i));
                    if (!problem.empty()) {
                        reply.notice = problem;
                        stateNameBuffers[i] = sname;
                    } else {
                        Json nextStates = states;
                        nextStates[i]["name"] = nextName;
                        reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"states", std::move(nextStates)}};
                        if (rehearsing && activeState == sname) {
                            reply.stateChanged = true;
                            reply.rehearsalState = nextName;
                        }
                    }
                } else {
                    stateNameBuffers[i] = sname;
                }
            }

            // Animação (estilos)
            label("Animação");
            const Json stStyles = st.contains("styles") && st["styles"].is_array() ? st["styles"] : Json::array();
            auto usesStyle = [&](const std::string& sid) {
                return std::ranges::find(stStyles, Json(sid)) != stStyles.end();
            };
            std::string shownStyles;
            for (const auto& style : styles)
                if (usesStyle(style.id)) shownStyles += (shownStyles.empty() ? "" : ", ") + style.label;
            if (shownStyles.empty()) shownStyles = "Nenhum";
            if (ui::beginCombo("##estilos", shownStyles.c_str(), ImGuiComboFlags_HeightLarge)) {
                const bool several = ImGui::GetIO().KeyCtrl;
                for (const auto& style : styles) {
                    const bool used = usesStyle(style.id);
                    if (ImGui::Selectable(style.label.c_str(), used, several ? ImGuiSelectableFlags_NoAutoClosePopups : 0)) {
                        Json nextList = Json::array();
                        if (several) {
                            for (const auto& other : styles)
                                if (usesStyle(other.id) != (other.id == style.id)) nextList.push_back(other.id);
                        } else {
                            nextList.push_back(style.id);
                        }
                        if (!nextList.empty() && nextList != stStyles) {
                            Json nextStates = states;
                            nextStates[i]["styles"] = std::move(nextList);
                            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"states", std::move(nextStates)}};
                        }
                    }
                    ImGui::SetItemTooltip("%s", style.description.c_str());
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Capturas de onde sai o movimento. Ctrl + clique soma ou tira um estilo.");

            // Usar quando
            label("Usar quando");
            const char* whenPreview = wLabel[0] ? wLabel : "Só por blueprint";
            if (ui::beginCombo("##quando", whenPreview)) {
                for (const auto& opt : WhenOptions) {
                    const bool isCurrent = whenKey == opt.key;
                    bool usedByOther = false;
                    if (opt.key[0] != '\0') {
                        for (size_t j = 0; j < states.size(); ++j) {
                            if (j == i || !states[j].is_object()) continue;
                            const auto ow = states[j].find("when");
                            if (ow != states[j].end() && ow->is_string() && *ow == opt.key) {
                                usedByOther = true;
                                break;
                            }
                        }
                    }
                    ImGui::BeginDisabled(usedByOther);
                    if (ImGui::Selectable(opt.label, isCurrent) && !isCurrent) {
                        Json nextStates = states;
                        if (opt.key[0] == '\0') nextStates[i].erase("when");
                        else nextStates[i]["when"] = opt.key;
                        reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"states", std::move(nextStates)}};
                    }
                    ImGui::EndDisabled();
                    if (usedByOther && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Já usado em outro estado.");
                }
                ImGui::EndCombo();
            }

            // Botões Ver e Remover
            const float half = std::floor((ImGui::GetContentRegionAvail().x - gap) * .5f);
            if (ImGui::Button("Ver", {half, 0})) {
                reply.startState = true;
                reply.rehearsalState = sname;
            }
            ImGui::SameLine(0, gap);
            redButton();
            if (ImGui::Button("Remover", {half, 0})) {
                Json nextStates = Json::array();
                for (size_t j = 0; j < states.size(); ++j)
                    if (j != i) nextStates.push_back(states[j]);
                reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"states", std::move(nextStates)}};
                if (activeState == sname) {
                    reply.stateChanged = true;
                    reply.rehearsalState.clear();
                }
            }
            ImGui::PopStyleColor(4);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    ImGui::Spacing();
    const bool enterState = inputText("##novo_estado", "Nome do novo estado", newStateName, -FLT_MIN,
                                      ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string candidate = trimCopy(newStateName);
    const std::string createWhy = validateNewStateName(candidate, states);
    if (act("Criar estado", createWhy.c_str(), "Cria um estado com Só por blueprint e estilo Neutro.", -1) ||
        (enterState && createWhy.empty())) {
        Json nextStates = states;
        nextStates.push_back({{"name", candidate}, {"styles", Json::array({"Neutral"})}});
        newStateName.clear();
        reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"states", std::move(nextStates)}};
    }

    // 4. Ajustes finos (fechado por padrão)
    if (section("Ajustes finos", false)) {
        const Json base = actors.motionProfile("", "", Json::object());
        auto baseNum = [&](const Json::json_pointer& path, float fallback) -> float {
            return base.contains(path) && base.at(path).is_number() ? base.at(path).get<float>() : fallback;
        };
        auto ownNum = [&](const char* group, const char* key, float fallback) -> float {
            const auto g = mov->find(group);
            if (g == mov->end() || !g->is_object()) return fallback;
            const auto v = g->find(key);
            return v != g->end() && v->is_number() ? v->get<float>() : fallback;
        };

        // Corre a partir de
        const float baseWalk = baseNum(Json::json_pointer("/speeds/walk"), 1.0f);
        const float baseRun = baseNum(Json::json_pointer("/speeds/run"), 3.0f);
        const bool hasOwnRun = mov->contains("speeds") && mov->at("speeds").is_object() &&
                               mov->at("speeds").contains("run");
        if (label("Corre a partir de", hasOwnRun)) {
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"speeds", {{"run", nullptr}}}};
        }
        const std::string runDragKey = chosenId + "/run";
        float runVal = (dragging && dragKey == runDragKey) ? dragValues[0] : ownNum("speeds", "run", baseRun);
        if (ImGui::DragFloat("##run", &runVal, .01f, baseWalk + .1f, 8.f, "%.2f m/s", ImGuiSliderFlags_AlwaysClamp) &&
            std::isfinite(runVal)) {
            dragKey = runDragKey;
            dragValues[0] = runVal;
            dragging = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const double val = rounded(dragging && dragKey == runDragKey ? dragValues[0] : runVal);
            dragKey.clear();
            dragging = false;
            if (std::abs(val - double(baseRun)) < 1e-4)
                reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"speeds", {{"run", nullptr}}}};
            else
                reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"run_from", val}};
        }
        ImGui::SetItemTooltip("Abaixo desta velocidade ele anda.");

        // Ritmo
        const float baseRateLo = baseNum(Json::json_pointer("/rate/0"), .75f);
        const float baseRateHi = baseNum(Json::json_pointer("/rate/1"), 1.35f);
        const bool hasOwnRate = mov->contains("rate") && mov->at("rate").is_array() && mov->at("rate").size() == 2;
        if (label("Ritmo", hasOwnRate)) {
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"reset", Json::array({"rate"})}};
        }
        const std::string rateDragKey = chosenId + "/rate";
        float limits[2] = {
            (dragging && dragKey == rateDragKey) ? dragValues[0] : (hasOwnRate ? mov->at("rate")[0].get<float>() : baseRateLo),
            (dragging && dragKey == rateDragKey) ? dragValues[1] : (hasOwnRate ? mov->at("rate")[1].get<float>() : baseRateHi),
        };
        const float rateWidth = std::floor((ImGui::GetContentRegionAvail().x - gap) * .5f);
        bool rateEnded = false;
        for (int i = 0; i < 2; ++i) {
            ImGui::PushID(i);
            if (i) ImGui::SameLine(0, gap);
            ImGui::SetNextItemWidth(rateWidth);
            if (ImGui::DragFloat("##ritmo", limits + i, .01f, i ? 1.f : .5f, i ? 2.f : 1.f,
                                 i ? "até %.2f x" : "de %.2f x", ImGuiSliderFlags_AlwaysClamp) &&
                std::isfinite(limits[i])) {
                dragKey = rateDragKey;
                dragValues[0] = limits[0];
                dragValues[1] = limits[1];
                dragging = true;
            }
            rateEnded |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SetItemTooltip("Quanto a passada pode desacelerar ou acelerar para acompanhar o corpo.");
            ImGui::PopID();
        }
        if (rateEnded) {
            const double lo = rounded(dragging && dragKey == rateDragKey ? dragValues[0] : limits[0]);
            const double hi = rounded(dragging && dragKey == rateDragKey ? dragValues[1] : limits[1]);
            dragKey.clear();
            dragging = false;
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"rate", Json::array({lo, hi})}};
        }

        // Desce ao agachar
        const float baseDepth = baseNum(Json::json_pointer("/depth"), 0.f);
        const bool hasOwnDepth = mov->contains("depth") && mov->at("depth").is_number();
        if (label("Desce ao agachar", hasOwnDepth)) {
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"reset", Json::array({"depth"})}};
        }
        const std::string depthDragKey = chosenId + "/depth";
        float depthVal = (dragging && dragKey == depthDragKey) ? dragValues[0]
                       : (hasOwnDepth ? mov->at("depth").get<float>() : baseDepth);
        if (ImGui::DragFloat("##depth", &depthVal, .01f, 0.f, .5f, "%.2f m", ImGuiSliderFlags_AlwaysClamp) &&
            std::isfinite(depthVal)) {
            dragKey = depthDragKey;
            dragValues[0] = depthVal;
            dragging = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const double val = rounded(dragging && dragKey == depthDragKey ? dragValues[0] : depthVal);
            dragKey.clear();
            dragging = false;
            reply.castAction = {{"op", "movement_set"}, {"id", chosenId}, {"depth", val}};
        }
        ImGui::SetItemTooltip("Quanto o corpo desce além da captura.");

        // Pesos
        if (section("Pesos", false)) {
            for (const auto& w : motion::weights()) {
                const std::string wkey(w.key);
                const bool hasOwnWeight = mov->contains("weights") && mov->at("weights").is_object() &&
                                          mov->at("weights").contains(wkey);
                ImGui::PushID(wkey.c_str());
                if (label(w.text.data(), hasOwnWeight)) {
                    reply.castAction = {
                        {"op", "movement_set"},
                        {"id", chosenId},
                        {"weights", {{wkey, nullptr}}},
                    };
                }
                const float baseW = baseNum(Json::json_pointer("/weights") / wkey, 1.f);
                const std::string wDragKey = chosenId + "/w/" + wkey;
                float wVal = (dragging && dragKey == wDragKey) ? dragValues[0] : ownNum("weights", wkey.c_str(), baseW);
                if (ImGui::DragFloat("##w", &wVal, .01f, 0.f, 10.f, "%.2f", ImGuiSliderFlags_AlwaysClamp) &&
                    std::isfinite(wVal)) {
                    dragKey = wDragKey;
                    dragValues[0] = wVal;
                    dragging = true;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    const double val = rounded(dragging && dragKey == wDragKey ? dragValues[0] : wVal);
                    dragKey.clear();
                    dragging = false;
                    reply.castAction = {
                        {"op", "movement_set"},
                        {"id", chosenId},
                        {"weights", {{wkey, val}}},
                    };
                }
                ImGui::SetItemTooltip("Quanto isto pesa na escolha do próximo trecho da captura.");
                ImGui::PopID();
            }
        }
    }

    // 5. Ver movimento
    ImGui::Spacing();
    label("Estado");
    const char* statePreview = activeState.empty() ? NormalState : activeState.c_str();
    if (ui::beginCombo("##estado", statePreview)) {
        if (ImGui::Selectable(NormalState, activeState.empty()) && !activeState.empty()) {
            reply.stateChanged = true;
            reply.rehearsalState.clear();
        }
        for (size_t i = 0; i < states.size(); ++i) {
            if (!states[i].is_object()) continue;
            const std::string sname = states[i].value("name", std::string{});
            if (sname.empty()) continue;
            ImGui::PushID(int(i));
            if (ImGui::Selectable(sname.c_str(), activeState == sname) && activeState != sname) {
                reply.stateChanged = true;
                reply.rehearsalState = sname;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button(rehearsing ? "Parar" : "Ver movimento", {-1, 0}))
        reply.toggleRehearsal = true;
    ImGui::SetItemTooltip("Ele anda, faz curva, corre, recua, vai de lado e vira, sem mudar nada na cena.");
    return reply;
}

} // namespace venn
