#include "editor.hpp"
#include "editor_ui.hpp"
#include "overlay.hpp"
#include "renderer.hpp"
#include <imgui_internal.h> // Encerrar o campo em edição e fechar só o último menu.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;

constexpr float standingEye = 1.48f;

void Editor::draw(View& view) {
    auto& io = ImGui::GetIO();
    auto size = io.DisplaySize;
    workspace.arrange(size);
    auto pressed = [&](ImGuiKey key) {
        return !io.WantCaptureKeyboard && !dragging && ImGui::IsKeyPressed(key,false);
    };
    // Cada Esc desfaz um só passo; um campo em edição consome o seu.
    bool escape = !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape,false);
    if (escape && ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
        ImGui::ClosePopupToLevel(ImGui::GetCurrentContext()->OpenPopupStack.Size-1,true);
        escape = false;
    } else if (escape && dragging) {
        transform(objects[selected],start);
        dragging = escape = false;
    }
    if (mode == Editing && io.KeyCtrl && !dragging && !occurrences.interacting() && !ImGui::GetTopMostPopupModal()) {
        const bool leaving = ImGui::IsKeyPressed(ImGuiKey_Q,false);
        if (leaving || ImGui::IsKeyPressed(ImGuiKey_S,false)) {
            command = leaving ? Command::Quit : Command::Save;
            settling = 2;
            ImGui::ClearActiveID();
        }
    }
    if (pending && ImGui::GetTime() >= nextCheck && !dragging && !ImGui::IsAnyItemActive()) {
        nextCheck = ImGui::GetTime()+.25;
        if (request("ready",house)) {
            pending = false;
            request("show",house);
        }
    }
#ifdef VIGILIA_DEVELOPMENT
    if (mode == Editing && pressed(ImGuiKey_F8)) request("shaders",house);
    constexpr auto shaderHint = "F8 recarregar shaders    ";
#else
    constexpr auto shaderHint = "";
#endif
    const bool modified = dirty(), unsaved = modified || occurrences.dirty();
    bool reload = false;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{9,6});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{14,12});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{8,6});
    ImGui::PushStyleColor(ImGuiCol_Button,{.16f,.24f,.26f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.29f,.38f,.39f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.42f,.31f,.21f,1});
    ImGui::PushStyleColor(ImGuiCol_Header,{.35f,.25f,.17f,1});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,{.24f,.32f,.33f,1});
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,{.39f,.29f,.2f,1});
    ImGui::SetNextWindowPos({0,0});
    ImGui::SetNextWindowSize({size.x,52});
    ImGui::Begin("##toolbar",nullptr,fixed);
    ImGui::AlignTextToFramePadding();
    if (mode == Editing) {
        ImGui::BeginDisabled(dragging || occurrences.interacting());
        const bool own = panel == Occurrences; // O rascunho da ocorrência tem histórico próprio.
        const bool undo = own ? occurrences.canUndo() : cursor || (!modified && undos);
        const bool redo = own ? occurrences.canRedo() : cursor < edits.size() || (!modified && redos);
        auto step = [&](bool forward) { own ? occurrences.history(forward) : history(forward); };
        const bool resources = panel == Library || panel == Blueprints;
        enum Tool { Undo, Redo, Reopen, Resources, Drawing, Materials, District, Occurrence, Create, None };
        const struct { const char* label; bool enabled, shown = true; } tools[] = {
            {"Desfazer",undo},{"Refazer",redo},{"Reabrir",true},{resources ? "Cena 3D" : "Biblioteca",true},
            {panel == Plan ? "Cena 3D" : "Planta",true},{panel == Surface ? "Cena 3D" : "Materiais",true},
            {panel == Lots ? "Cena 3D" : "Bairro",true,!district.empty()},{own ? "Cena 3D" : "Ocorrência",true},
            {"Criar objeto",true},
        };
        constexpr const char *title = "UmbraCore  /  EDITOR 3D", *more = "Mais", *validateLabel = "Validar",
                             *saveLabel = "Salvar  Ctrl+S", *playLabel = "Jogar  F5";
        const auto& style = ImGui::GetStyle();
        const float gap = style.ItemSpacing.x, inset = style.WindowPadding.x;
        auto width = [&](const char* label) { return ImGui::CalcTextSize(label).x+2*style.FramePadding.x; };
        const float right = size.x-inset-width(validateLabel)-width(saveLabel)-width(playLabel)-2*gap;
        float total = 0;
        for (const auto& tool : tools) if (tool.shown) total += width(tool.label)+gap;
        // O título cede lugar aos botões, e os que ainda não couberem vão para "Mais".
        const float heading = ImGui::CalcTextSize(title).x+3*gap;
        if (inset+heading+total <= right) {
            ImGui::TextColored(amber,"%s",title);
            ImGui::SameLine(0,3*gap);
        }
        const bool all = ImGui::GetCursorPosX()+total <= right;
        int used = None;
        size_t next = 0;
        for (; next < std::size(tools); ++next) {
            const auto& tool = tools[next];
            if (!tool.shown) continue;
            if (!all && ImGui::GetCursorPosX()+width(tool.label)+gap+width(more)+gap > right) break;
            ImGui::BeginDisabled(!tool.enabled);
            if (ImGui::Button(tool.label)) used = int(next);
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        if (next < std::size(tools)) {
            if (ImGui::Button(more)) ImGui::OpenPopup("##mais");
            if (ImGui::BeginPopup("##mais")) {
                for (; next < std::size(tools); ++next)
                    if (tools[next].shown && ImGui::MenuItem(tools[next].label,nullptr,false,tools[next].enabled))
                        used = int(next);
                ImGui::EndPopup();
            }
            ImGui::SameLine();
        }
        auto toggle = [&](Panel target, bool open) { panel = open ? SceneList : target; };
        if (used == Undo || (undo && io.KeyCtrl && pressed(ImGuiKey_Z))) step(false);
        if (used == Redo || (redo && io.KeyCtrl && pressed(ImGuiKey_Y))) step(true);
        if (used == Reopen) reload = true;
        if (used == Resources) toggle(Library,resources);
        if (used == Drawing) toggle(Plan,panel == Plan);
        if (used == Materials) toggle(Surface,panel == Surface);
        if (used == District) toggle(Lots,panel == Lots);
        if (used == Occurrence) toggle(Occurrences,own);
        if (used == Create) {
            vec3 p;
            if (spawnPoint(view,p)) {
                vec3 dir(view.forward.x,0.f,view.forward.z);
                const float len = glm::length(dir);
                dir = len > 1e-4f ? dir/len : vec3(0.f,0.f,1.f);
                const float yaw = glm::degrees(std::atan2(-dir.x,-dir.z));
                arrange({{"op","create_object"},{"position",{p.x,p.y,p.z}},{"yaw",yaw}},p);
                panel = SceneList;
            } else message = "Nenhum piso visível dentro de um cômodo à frente da câmera; gire ou aproxime a câmera.";
        }
        ImGui::SameLine(right);
        ImGui::BeginDisabled(!modified);
        if (ImGui::Button(validateLabel)) request("preview",house);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!unsaved);
        if (ImGui::Button(saveLabel)) save();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,amber);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{1,.83f,.57f,1});
        ImGui::PushStyleColor(ImGuiCol_Text,{.06f,.09f,.1f,1});
        if ((ImGui::Button(playLabel) || pressed(ImGuiKey_F5)) &&
            request("preview",house)) mode = Playing;
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        if (escape && !(panel == Blueprints && graph.cancelConnection()) &&
            !(panel == Plan && plan.cancelInteraction()) && !(panel == Lots && lots.cancelInteraction()) &&
            !occurrences.cancelInteraction()) {
            if (panel != SceneList) panel = SceneList;
            else select(-1);
        }
    } else {
        ImGui::TextColored(amber,"UmbraCore  /  %s",mode == Paused ? "PAUSA" : "EM JOGO");
        ImGui::SameLine(234);
        ImGui::Text("Casa %s   /   Teste sem gravação",houses[house].c_str());
        ImGui::SameLine(size.x-330);
        if (ImGui::Button(mode == Paused ? "Retomar  F6" : "Pausar  F6",{150,0}) || pressed(ImGuiKey_F6))
            mode = mode == Paused ? Playing : Paused;
        ImGui::SameLine();
        if (ImGui::Button("Parar  Esc",{-1,0}) || escape || closing) {
            mode = Editing;
            if (!sheet.at("damage").at("hits").empty())
                request("construct",house,{{"op","resetDamage"}});
        }
    }
    ImGui::End();

    if (mode == Editing) {
        ImGui::SetNextWindowPos({12,64});
        float width = panel == SceneList ? 248.f : panel == Library || panel == Occurrences ? 360.f :
                      panel == Surface ? 400.f : size.x-24;
        ImGui::SetNextWindowSize({width,size.y-142});
        ImGui::Begin("##hierarchy",nullptr,fixed);
        if (panel == Plan) {
            auto action = plan.draw(sheet,view);
            if (!action.is_null() && request("construct",house,action)) recordStudio();
        } else if (panel == Surface) {
            if (Finishes::draw(draft,layers,houses[house])) request("show",house);
        } else if (panel == Lots) {
            const auto action = lots.draw(district,!unsaved);
            if (!action.is_null()) {
                if (action.at("op") == "open") {
                    const auto at = std::ranges::find(houses,action.at("id").get_ref<const std::string&>());
                    if (request("reload",uint32_t(at-houses.begin()))) panel = SceneList;
                } else request("district",house,action);
            }
        } else if (panel == Occurrences) {
            auto stand = [&] {
                const auto* zone = mesh.room->zone(view.eye);
                float depth = 80.f;
                const float floor = zone ? zone->floor :
                    pick(mesh,view.eye,vec3(0,-1,0),depth) < 0 ? 0.f : view.eye.y-depth;
                return vec3(view.eye.x,floor+standingEye,view.eye.z);
            };
            auto aim = [&] {
                float depth = 80.f;
                if (pick(mesh,view.eye,view.forward,depth) < 0) depth = 2.f;
                return view.eye+view.forward*(depth-.02f); // À frente da superfície, sem ficar dentro dela.
            };
            const auto action = occurrences.draw({view.eye,view.forward,stand,aim},modified);
            if (!action.is_null()) request("occurrence",house,action);
        } else if (panel != SceneList) {
            ImGui::TextColored(amber,"BIBLIOTECA");
            ImGui::SameLine();
            if (ImGui::Button(panel == Blueprints ? "Recursos" : "Blueprints"))
                panel = panel == Blueprints ? Library : Blueprints;
            ImGui::Separator();
            if (panel == Blueprints) graph.draw(draft,types);
            else {
                auto action = library.draw(catalog,draft,selection);
                if (!action.is_null()) {
                    vec3 p = view.eye+view.forward*2.f;
                    if (auto* zone = mesh.room->zone(view.eye)) p.y = zone->floor;
                    arrange(std::move(action),p);
                }
            }
        } else {
        ImGui::TextColored(amber,"CENA  /  %s",source.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Casa");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        ImGui::BeginDisabled(unsaved || houses.size() < 2);
        if (ImGui::BeginCombo("##casa",houses[house].c_str())) {
            for (uint32_t i = 0; i < houses.size(); ++i)
                if (ImGui::Selectable(houses[i].c_str(),house == i) && i != house) request("reload",i);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (unsaved && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Salve ou descarte as alterações antes de trocar de casa.");
        auto choose = [](const char* text, const char* id, int& value, std::span<const char* const> options) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(text);
            ImGui::SameLine(64);
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo(id,&value,options.data(),int(options.size()));
        };
        choose("Hora","##hora",preview.period,periods);
        choose("Clima","##clima",preview.sky,skies);
        ImGui::Checkbox("Acender todas",&preview.lights);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Só para olhar a cena. Desligado, mostra as luzes como o jogo começa.");
        ImGui::Checkbox("Abrir portas",&preview.doors);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Só para olhar a cena e a luz que passa. O jogo começa com as portas fechadas.");
        const auto& unavailable = renderer->upscaleUnavailable();
        if (!unavailable.empty()) preview.upscale = 0;
        ImGui::BeginDisabled(!unavailable.empty());
        choose("DLSS","##dlss",preview.upscale,upscaleNames);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",unavailable.empty() ? upscaleCredit : unavailable.c_str());
        auto create = [&](const char* label, const char* op, float height, float width) {
            if (!ImGui::Button(label,{width,0})) return;
            vec3 p;
            if (spawnPoint(view,p)) arrange({{"op",op},{"position",{p.x,p.y+height,p.z}}},p);
            else message = "Nenhum piso visível dentro de um cômodo à frente da câmera; gire ou aproxime a câmera.";
        };
        create("Criar luz","create_light",2.2f,(ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
        ImGui::SameLine();
        create("Criar som","create_sound",1.f,-1);
        // Dica curta: a versão longa só entra se couber na largura disponível do campo.
        constexpr const char* longHint = "Objeto, modelo ou NPC";
        const float fieldWidth = ImGui::GetContentRegionAvail().x-2*ImGui::GetStyle().FramePadding.x;
        const char* hint = ImGui::CalcTextSize(longHint).x <= fieldWidth ? longHint : "Buscar";
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##buscar",hint,filter,sizeof(filter));
        ImGui::TextDisabled("Ctrl + clique: agrupar (%zu)",selection.size());
        ImGui::Spacing();
        ImGui::BeginChild("##objects");
        std::string_view room;
        for (size_t i = 0; i < objects.size(); ++i) {
            const auto& o = objects[i];
            if (i < bakedCount && mesh.batches[o.range.batch].removed()) continue;
            if (*filter && !strcasestr(o.path.c_str(),filter) && !strcasestr(o.room.c_str(),filter) &&
                !strcasestr(o.resource.c_str(),filter)) continue;
            if (o.room != room) {
                room = o.room;
                ImGui::Spacing();
                ImGui::PushTextWrapPos();
                ImGui::TextDisabled("%s",o.room.c_str());
                ImGui::PopTextWrapPos();
                ImGui::Separator();
            }
            ImGui::PushID(int(i));
            bool chosen = o.isSwitch || o.loose() ? int(i) == selected : std::ranges::find(selection,o.id) != selection.end();
            const char* label = o.isSwitch ? o.path.c_str() : o.loose() ? o.resource.c_str() : o.name();
            if (ImGui::Selectable(label,chosen,ImGuiSelectableFlags_AllowDoubleClick)) {
                select(int(i),io.KeyCtrl);
                reveal = false;
                if (ImGui::IsMouseDoubleClicked(0)) focus(view);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s/%s\n%s",houses[house].c_str(),o.path.c_str(),o.resource.c_str());
            if (reveal && selected == int(i)) ImGui::SetScrollHereY();
            if (o.pose != o.saved) {
                ImGui::SameLine(168);
                ImGui::TextColored(amber,"*");
            }
            ImGui::PopID();
        }
        reveal = false;
        ImGui::EndChild();
        }
        ImGui::End();
        if (panel == SceneList || panel == Library || panel == Occurrences) {
            viewport(view);
            if (selected >= 0 && panel != Occurrences) inspector(view);
            if (panel == Occurrences && !error && occurrences.dirty()) message.clear();
        } else if (panel == Surface) fly(view);
        if (ImGui::IsMouseReleased(0) || ImGui::IsKeyPressed(ImGuiKey_Enter,false)) recordStudio();
        if (command != Command::None && --settling == 0) {
            recordStudio();
            if (command == Command::Quit) closing = true;
            else if (dirty() || occurrences.dirty()) save();
            command = Command::None;
        }

        ImGui::SetNextWindowPos({0,size.y-66});
        ImGui::SetNextWindowSize({size.x,66});
        ImGui::Begin("##status",nullptr,fixed);
        ImGui::TextColored(error ? warning : amber,"%s",dirty() || occurrences.dirty() ? "Não salvo" : "Em disco");
        ImGui::SameLine(132);
        if (error) {
            ImGui::PushStyleColor(ImGuiCol_Text,warning);
            if (ImGui::BeginChild("##diagnostico")) ImGui::TextWrapped("%s",message.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else {
            if (!message.empty()) ImGui::TextUnformatted(message.c_str());
            else if (pending) ImGui::TextUnformatted("Preparando geometria e luz indireta. A vista 3D ainda mostra a versão anterior.");
            else if (panel == Plan) ImGui::TextUnformatted("Planta em metros. O teste de dano não é salvo.");
            else if (panel == Surface) ImGui::TextUnformatted("O acabamento não altera a resistência estrutural.");
            else if (panel == Lots) ImGui::TextUnformatted("Lotes em metros, vistos de cima.");
            else if (panel == Occurrences) ImGui::TextUnformatted("Arraste os marcadores na cena ou coloque-os na mira.");
            else if (panel == Blueprints) ImGui::TextUnformatted("Ligue a saída de um nó à entrada de outro.");
            else if (selected < 0) ImGui::TextUnformatted("Selecione um modelo na lista ou na cena.");
            else ImGui::TextUnformatted("Arraste o modelo na cena ou ajuste as medidas no inspetor.");
            if (pending && !message.empty()) ImGui::TextDisabled("Preparando geometria e luz indireta...");
            else if (panel == Blueprints) ImGui::TextDisabled("%sCtrl+Z/Y histórico    Esc cancelar ligação ou voltar à cena",shaderHint);
            else if (panel == Plan || panel == Lots) ImGui::TextDisabled("%sRoda: zoom    Botão central: deslocar    Ctrl+Z/Y: histórico    Esc: cancelar ou voltar",shaderHint);
            else ImGui::TextDisabled("%sWASD e Q/E voar    Mouse direito olhar    F focar    %sCtrl+Q sair",shaderHint,
                                     panel != SceneList ? "Esc voltar    " : selected >= 0 ? "Esc soltar    " : "");
        }
        ImGui::End();
    }
    constexpr const char* leave = "Sair do editor?";
    constexpr const char* discard = "Reabrir a cena?";
    constexpr const char* confirmCategory = "Confirmar troca de categoria";
    if (openCategoryConfirm) {
        ImGui::OpenPopup(confirmCategory);
        openCategoryConfirm = false;
    }
    ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
    if (ImGui::BeginPopupModal(confirmCategory,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Este NPC possui falas cadastradas.");
        ImGui::TextUnformatted("Trocar de categoria vai apagar as falas deste objeto.");
        ImGui::Spacing();
        if (ImGui::Button("Cancelar")) {
            pendingCatId.clear();
            pendingCatTarget.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,{.45f,.18f,.14f,1});
        if (ImGui::Button("Trocar e apagar falas")) {
            const std::string id = std::move(pendingCatId);
            const std::string target = std::move(pendingCatTarget);
            pendingCatId.clear();
            pendingCatTarget.clear();
            arrange({{"op","category"},{"id",id},{"category",target}},{});
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    if (closing || reload) {
        if (dirty() || occurrences.dirty()) ImGui::OpenPopup(closing ? leave : discard);
        else if (closing) quit = true;
        else request("reload",house);
        closing = false;
    }
    for (auto title : {leave,discard}) {
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
        if (ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(!occurrences.dirty() ? "Há alterações não salvas nesta casa." :
                                   dirty() ? "Há alterações não salvas nesta casa e na ocorrência." :
                                             "Há alterações não salvas na ocorrência.");
            ImGui::Spacing();
            if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (ImGui::Button("Descartar")) {
                ImGui::CloseCurrentPopup();
                if (title == leave) quit = true;
                else {
                    occurrences.reset();
                    request("reload",house);
                }
            }
            if (title == leave) {
                ImGui::SameLine();
                if (ImGui::Button("Salvar e sair")) {
                    ImGui::CloseCurrentPopup();
                    quit = save();
                }
            }
            ImGui::EndPopup();
        }
    }
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(3);
}
} // namespace venn
