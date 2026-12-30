#include "editor_help.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"

#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <memory>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;

void appendFolded(std::string& out, std::string_view input) {
    // Mesmos acentos Latin-1 da busca do menu; zero mantém o caractere original.
    constexpr char latin1[] = "aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0\0"
                              "aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0y";
    for (std::size_t at = 0; at < input.size();) {
        unsigned int code = 0;
        const auto count = static_cast<std::size_t>(
            ImTextCharFromUtf8(&code,input.data()+at,input.data()+input.size()));
        if (code >= 'A' && code <= 'Z') out.push_back(static_cast<char>(code-'A'+'a'));
        else if (code >= 0xC0 && code <= 0xFF && latin1[code-0xC0]) out.push_back(latin1[code-0xC0]);
        else if (code < 0x0300 || code > 0x036F) out.append(input.substr(at,count));
        at += count;
    }
}

void addSearchField(std::string& search, std::string_view field) {
    appendFolded(search,field);
    search.push_back('\0'); // Impede uma correspondência que atravesse dois campos.
}

Json* member(Json& item, const char* name, Json::value_t type) {
    const auto it = item.find(name);
    return it != item.end() && it->type() == type ? &*it : nullptr;
}

bool stringList(const Json* list) {
    return list && std::ranges::all_of(*list,[](const Json& value) { return value.is_string(); });
}

std::vector<std::string> takeStrings(Json& list, std::string& search) {
    std::vector<std::string> strings;
    strings.reserve(list.size());
    for (Json& value : list) {
        auto& text = value.get_ref<std::string&>();
        addSearchField(search,text);
        strings.push_back(std::move(text));
    }
    return strings;
}

void wrapped(const char* text) {
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
}

void sameLineFor(const char* button) {
    const float right = ImGui::GetCursorScreenPos().x+ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x+ImGui::GetStyle().ItemSpacing.x+ui::buttonWidth(button) <= right)
        ImGui::SameLine();
}
} // namespace

void EditorHelp::loadCatalog() {
    catalogRead_ = true;
    const char* base = SDL_GetBasePath();
    if (!base || !*base) return;
    std::ifstream file(std::filesystem::u8path(base)/".."/"scene"/"tutorials.json",std::ios::binary);
    if (!file) return;
    Json catalog;
    try {
        catalog = Json::parse(file,nullptr,false);
    } catch (const std::ios_base::failure&) {
        return;
    }
    if (file.bad() || !catalog.is_array()) return;

    std::unordered_set<std::string_view> ids;
    for (Json& item : catalog) {
        auto* id = member(item,"id",Json::value_t::string);
        auto* group = member(item,"group",Json::value_t::string);
        auto* title = member(item,"title",Json::value_t::string);
        auto* result = member(item,"result",Json::value_t::string);
        auto* steps = member(item,"steps",Json::value_t::array);
        auto* commands = member(item,"commands",Json::value_t::array);
        if (!id || !group || !title || !result || !stringList(steps) || !stringList(commands)) continue;
        const auto& name = id->get_ref<const std::string&>();
        if (!ids.emplace(name).second) continue;

        auto& groupName = group->get_ref<std::string&>();
        Guide guide;
        guide.title = std::move(title->get_ref<std::string&>());
        guide.result = std::move(result->get_ref<std::string&>());
        addSearchField(guide.search,name);
        addSearchField(guide.search,groupName);
        addSearchField(guide.search,guide.title);
        addSearchField(guide.search,guide.result);
        guide.steps = takeStrings(*steps,guide.search);
        guide.commands = takeStrings(*commands,guide.search);
        const std::size_t index = guides_.size();
        const auto existing = std::ranges::find(groups_,groupName,&Group::name);
        if (existing == groups_.end()) groups_.push_back({std::move(groupName),{index}});
        else existing->guides.push_back(index);
        guides_.push_back(std::move(guide));
        if (name == "primeiros-passos") selectGuide(index);
    }
    if (selected_ == noGuide && !guides_.empty()) selectGuide(0);
}

void EditorHelp::selectGuide(std::size_t index) {
    if (index == selected_) return;
    selected_ = index;
    resetDetailScroll_ = true;
    copy_ = Copy::None;
}

void EditorHelp::filterGuides() {
    std::string folded;
    folded.reserve(query_.size());
    appendFolded(folded,query_);
    std::size_t first = noGuide;
    for (const Group& group : groups_) {
        for (std::size_t index : group.guides) {
            Guide& guide = guides_[index];
            guide.visible = guide.search.find(folded) != std::string::npos;
            if (guide.visible && first == noGuide) first = index;
        }
    }
    if (selected_ == noGuide || !guides_[selected_].visible) selectGuide(first);
}

void EditorHelp::drawGuideList() {
    for (const Group& group : groups_) {
        bool shown = false;
        for (std::size_t index : group.guides) {
            const Guide& guide = guides_[index];
            if (!guide.visible) continue;
            if (!shown) {
                ImGui::PushFont(ui::type.bold);
                ImGui::PushStyleColor(ImGuiCol_Text,skin::dim);
                wrapped(group.name.c_str());
                ImGui::PopStyleColor();
                ImGui::PopFont();
                ImGui::Indent(ui::px(8));
                shown = true;
            }
            const auto at = ImGui::GetCursorScreenPos();
            const float width = std::max(1.f,ImGui::GetContentRegionAvail().x);
            const char* text = guide.title.c_str();
            const float height = std::max(ImGui::GetTextLineHeight(),ImGui::CalcTextSize(text,nullptr,false,width).y);
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::Selectable("##guia",index == selected_,0,{width,height})) selectGuide(index);
            if (ImGui::IsItemVisible()) {
                const auto color = ImGui::GetColorU32(index == selected_ ? skin::chosen : skin::text);
                ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(),ImGui::GetFontSize(),at,color,text,nullptr,width);
            }
            ImGui::PopID();
        }
        if (shown) ImGui::Unindent(ui::px(8));
    }
}

void EditorHelp::drawGuideDetail() {
    const Guide& guide = guides_[selected_];
    ImGui::PushID(static_cast<int>(selected_));
    ImGui::PushFont(ui::type.bold);
    wrapped(guide.title.c_str());
    ImGui::PopFont();
    ImGui::Separator();
    for (std::size_t i = 0; i < guide.steps.size(); ++i) {
        ImGui::Text("%zu.",i+1);
        ImGui::SameLine();
        wrapped(guide.steps[i].c_str());
    }
    ui::title("Resultado");
    wrapped(guide.result.c_str());
    if (!guide.commands.empty()) ui::title("Comandos");
    for (std::size_t i = 0; i < guide.commands.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const auto& command = guide.commands[i];
        ImGui::PushFont(ui::type.mono);
        wrapped(command.c_str());
        ImGui::PopFont();
        if (ImGui::Button("Copiar")) {
            copiedCommand_ = i;
            copy_ = SDL_SetClipboardText(command.c_str()) ? Copy::Success : Copy::Failure;
        }
        if (i == copiedCommand_ && copy_ != Copy::None) {
            ImGui::PushStyleColor(ImGuiCol_Text,copy_ == Copy::Success ? ui::accent : ui::warning);
            wrapped(copy_ == Copy::Success ? "Comando copiado." : "Não foi possível copiar o comando.");
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

void EditorHelp::draw() {
    if (!catalogRead_) loadCatalog();
    if (ImGui::BeginChild("##conteudo-ajuda")) {
        if (ImGui::Button("Reabrir tour")) reopenTour_ = true;
        if (markerFailed_) {
            ImGui::PushStyleColor(ImGuiCol_Text,ui::warning);
            wrapped("Não foi possível salvar a preferência do tour. Ele foi encerrado nesta sessão.");
            ImGui::PopStyleColor();
        }

        if (guides_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text,ui::warning);
            wrapped("Catálogo de ajuda indisponível ou sem guias válidos.");
            ImGui::PopStyleColor();
        } else {
            if (inputText("##busca-ajuda","Buscar na ajuda",query_)) filterGuides();
            const auto room = ImGui::GetContentRegionAvail();
            const bool wide = selected_ != noGuide && room.x >= ui::px(720) && room.y >= ui::px(240);
            const bool layoutChanged = std::exchange(wideLayout_,wide) != wide;
            if (layoutChanged) ImGui::SetScrollY(0);
            if (selected_ == noGuide) {
                wrapped("Nenhum guia encontrado");
                if (std::exchange(resetDetailScroll_,false)) ImGui::SetScrollY(0);
            } else if (wide) {
                if (ImGui::BeginChild("##lista-ajuda",{ui::px(248),room.y})) drawGuideList();
                ImGui::EndChild();
                ImGui::SameLine();
                if (std::exchange(resetDetailScroll_,false) || layoutChanged) ImGui::SetNextWindowScroll({-1,0});
                if (ImGui::BeginChild("##detalhe-ajuda",{0,room.y})) drawGuideDetail();
                ImGui::EndChild();
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ui::beginCombo("##lista-compacta-ajuda","Escolher guia")) {
                    drawGuideList();
                    ImGui::EndCombo();
                }
                if (std::exchange(resetDetailScroll_,false)) ImGui::SetScrollY(0);
                drawGuideDetail();
            }
        }
    }
    ImGui::EndChild();
}

void EditorHelp::loadTour() {
    const std::unique_ptr<char,decltype(&SDL_free)> preferences(SDL_GetPrefPath("Baraggan","Baraggan Engine"),SDL_free);
    if (preferences && *preferences.get()) marker_ = std::filesystem::u8path(preferences.get())/"editor-tour.seen";
    std::error_code error;
    if (!marker_.empty() && std::filesystem::is_regular_file(marker_,error)) return;
    markerPending_ = true;
    step_ = TourStep::Offer;
}

void EditorHelp::closeTour() {
    step_ = TourStep::Closed;
    if (!std::exchange(markerPending_,false)) return;
    if (marker_.empty()) {
        markerFailed_ = true;
        return;
    }
    // A criação exclusiva nunca trunca um marcador que já exista.
    std::ofstream marker(marker_,std::ios::out | std::ios::noreplace);
    if (marker.is_open()) {
        marker.close();
        markerFailed_ = marker.fail();
    } else {
        std::error_code error;
        markerFailed_ = !std::filesystem::is_regular_file(marker_,error);
    }
}

void EditorHelp::observeTour(const TourFrame& before, const TourFrame& now) {
    const bool editing = !before.playing && !now.playing;
    switch (step_) {
    case TourStep::Select:
        if (editing && now.space == Space::Scene && !before.hasSelection && now.hasSelection) step_ = TourStep::Drawer;
        break;
    case TourStep::Drawer:
        if (editing && before.drawerOpen != now.drawerOpen) step_ = TourStep::Test;
        break;
    case TourStep::Test:
        if (editing && before.space != Space::Test && now.space == Space::Test) step_ = TourStep::Play;
        break;
    case TourStep::Play:
        if (!before.playing && now.playing) step_ = TourStep::Return;
        break;
    case TourStep::Return:
        if (!now.playing) step_ = TourStep::Help;
        break;
    case TourStep::Help:
        if (!now.playing && now.space == Space::Help) closeTour();
        break;
    default:
        break;
    }
}

void EditorHelp::tour(Space current, bool playing, bool hasSelection, bool drawerOpen, bool& requestHelp) {
    const auto before = std::exchange(previous_,TourFrame{current,playing,hasSelection,drawerOpen});
    if (!before) loadTour();
    const TourStep start = step_;
    if (std::exchange(reopenTour_,false)) step_ = TourStep::Select;
    else if (before) observeTour(*before,*previous_);

    if (step_ == TourStep::Closed || (current == Space::Help && step_ == TourStep::Offer) ||
        (playing && step_ != TourStep::Return) ||
        ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopup)) return;

    const auto* viewport = ImGui::GetMainViewport();
    const float width = std::min(ui::px(340),viewport->Size.x*.8f);
    const float top = ui::px(Workspace::barHeight+Workspace::toolsHeight+8);
    const float height = viewport->Size.y-top-ui::px(Workspace::statusHeight+8);
    if (width < 1 || height < 1) return;
    ImGui::SetNextWindowPos({viewport->Pos.x+(viewport->Size.x-width)*.5f,viewport->Pos.y+top});
    ImGui::SetNextWindowSizeConstraints({width,0},{width,height});
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_AlwaysAutoResize;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    const bool shown = ImGui::Begin(playing ? "##tour-baraggan-teste" : "##tour-baraggan",nullptr,
                                    flags | (playing ? ImGuiWindowFlags_NoInputs : 0));
    ImGui::PopStyleVar();
    if (shown) {
        // Mantém o cartão visível sobre os painéis, sem transferir foco.
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (playing) {
            wrapped("Esc volta ao editor");
        } else if (step_ == TourStep::Offer) {
            ui::title("Tour do editor");
            wrapped("Conheça o editor em cinco etapas. Você pode pular etapas ou dispensar o tour.");
            if (ui::primary("Começar tour")) step_ = TourStep::Select;
            sameLineFor("Dispensar");
            if (ImGui::Button("Dispensar")) closeTour();
        } else {
            constexpr const char* prompts[] = {
                "Na aba Cena, selecione um objeto. Se já houver seleção, desmarque e selecione de novo.",
                "Use Ctrl+B para abrir ou fechar a gaveta.",
                "Abra a aba Teste. Se ela já estiver aberta, saia e volte.",
                "No Teste, escolha Começo da cena e clique em Jogar. Depois, pressione Esc para voltar.",
                "Pressione F1 ou clique em Abrir Ajuda para concluir o tour.",
            };
            const int index = static_cast<int>(step_);
            ImGui::PushFont(ui::type.bold);
            ImGui::Text("Tour do editor · %d/5",index+1);
            ImGui::PopFont();
            wrapped(prompts[index]);
            const bool last = step_ == TourStep::Help;
            if (last) {
                if (ui::primary("Abrir Ajuda")) requestHelp = true;
                sameLineFor("Pular etapa");
            }
            ImGui::BeginDisabled(last || step_ != start);
            if (ImGui::Button("Pular etapa")) step_ = static_cast<TourStep>(index+1);
            ImGui::EndDisabled();
            if (last && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Abra a Ajuda para concluir ou dispense o tour.");
            sameLineFor("Dispensar");
            if (ImGui::Button("Dispensar")) closeTour();
        }
    }
    ImGui::End();
}
} // namespace venn
