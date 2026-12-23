#include "occurrence_panel.hpp"
#include "canvas.hpp"
#include "overlay.hpp"
#include "text_input.hpp"

#include <algorithm>
#include <cmath>

namespace venn {
namespace {
using Json = nlohmann::json;
using glm::vec3;
using mapview::amber;
using mapview::field;
constexpr ImVec4 warning{1,.59f,.46f,1};

Json::json_pointer at(const std::string& path) { return Json::json_pointer(path); }
double rounded(double value, double scale) { return std::round(value*scale)/scale; }
std::string& words(Json& row, const char* key) { return row.at(key).get_ref<std::string&>(); }

void caption(const char* label) {
    ImGui::TextDisabled("%s",label);
}
void line(Json& row, const char* key, const char* label, const char* hint = "") {
    caption(label);
    inputText((std::string("##")+key).c_str(),hint,words(row,key));
}
// O campo tem uma linha; o texto que não cabe nela aparece inteiro embaixo.
void paragraph(Json& row, const char* key, const char* label) {
    line(row,key,label);
    const auto& value = words(row,key);
    const float room = ImGui::GetContentRegionAvail().x-2*ImGui::GetStyle().FramePadding.x;
    if (ImGui::CalcTextSize(value.c_str()).x > room) ImGui::TextWrapped("%s",value.c_str());
}
void amount(Json& row, const char* key, const char* label, int low, int high) {
    int value = row.at(key).get<int>();
    ImGui::SetNextItemWidth(120);
    if (ImGui::InputInt(label,&value)) row[key] = std::clamp(value,low,high);
}
void reach(Json& row) {
    float value = row.at("alcance").get<float>();
    ImGui::SetNextItemWidth(120);
    if (ImGui::DragFloat("Alcance",&value,.02f,.1f,20.f,"%.2f m",ImGuiSliderFlags_AlwaysClamp))
        row["alcance"] = rounded(value,100);
}
}

void OccurrencePanel::open(const Json& manifest, const Json& disk, const Json& revision) {
    draft = manifest;
    saved = disk;
    token = revision;
    steps.assign(1,draft);
    cursor = 0;
    dragging = false;
    selected.clear();
}

void OccurrencePanel::drop() {
    if (!selected.empty() && !draft.contains(at(selected))) selected.clear();
}

void OccurrencePanel::reset() {
    draft = saved = token = nullptr;
    steps.clear();
    cursor = 0;
    selected.clear();
    dragging = false;
    stale = true;
}

const Json* OccurrencePanel::entry() const {
    if (token.is_null() || !listing.contains("items")) return nullptr;
    for (const auto& item : listing.at("items")) if (item.at("id") == saved.at("id")) return &item;
    return nullptr;
}

void OccurrencePanel::receive(const Json& reply) {
    const bool finished = std::ranges::any_of(jobs.items(),[&](const auto& job) {
        return job.value().at("running") == true && reply.at("jobs").at(job.key()).at("running") == false;
    });
    jobs = reply.at("jobs");
    if (finished) stale = true;
    if (!reply.contains("items")) return;
    listing = reply;
    stale = false;
    const auto& written = reply.at("saved");
    if (written.is_null() && dirty()) return; // O rascunho aberto vale mais que a cópia do disco.
    if (draft.is_null()) return;
    const Json id = written.is_null() ? saved.at("id") : written;
    for (const auto& item : listing.at("items")) if (item.at("id") == id) {
        // Salvar mantém o que Ctrl+Z ainda pode desfazer, menos o rascunho anterior à criação.
        if (token.is_null()) {
            open(item.at("manifest"),item.at("manifest"),item.at("token"));
            return;
        }
        draft = saved = item.at("manifest");
        token = item.at("token");
        steps[cursor] = draft;
        drop();
        return;
    }
    reset();
    stale = false;
}

Json OccurrencePanel::save() const {
    return {{"op","save"},{"manifest",draft},{"token",token}};
}

void OccurrencePanel::record() {
    if (draft.is_null() || dragging || ImGui::IsAnyItemActive() || draft == steps[cursor]) return;
    steps.resize(cursor+1);
    steps.push_back(draft);
    ++cursor;
}

void OccurrencePanel::history(bool redo) {
    if (redo ? !canRedo() : !canUndo()) return;
    cursor = redo ? cursor+1 : cursor-1;
    draft = steps[cursor];
    drop();
}

bool OccurrencePanel::cancelInteraction() {
    if (!dragging) return false;
    dragging = false;
    place(selected,start);
    return true;
}

vec3 OccurrencePanel::position(const std::string& path) const {
    const auto& p = draft.at(at(path));
    return {p.at(0).get<float>(),p.at(1).get<float>(),p.at(2).get<float>()};
}

void OccurrencePanel::place(const std::string& path, vec3 p) {
    draft[at(path)] = {rounded(p.x,1000),rounded(p.y,1000),rounded(p.z,1000)};
}

std::vector<OccurrencePanel::Marker> OccurrencePanel::markers() const {
    std::vector<Marker> result;
    if (draft.is_null()) return result;
    auto add = [&](std::string path, std::string name, float range) {
        const auto p = position(path);
        result.push_back({std::move(path),std::move(name),p,range});
    };
    add("/abertura/olho","Abertura",0);
    if (!field(draft.at("abertura"),"degrau").is_null()) add("/abertura/degrau","Degrau",0);
    if (const auto& box = draft.at("deposito"); !box.is_null())
        add("/deposito/posicao","Depósito",box.at("alcance").get<float>());
    if (!draft.at("disjuntor").is_null()) add("/disjuntor","Disjuntor",0);
    for (size_t i = 0; i < draft.at("vigilia").size(); ++i)
        add("/vigilia/"+std::to_string(i),"Vigília "+std::to_string(i+1),0);
    for (size_t i = 0; i < draft.at("vestigios").size(); ++i) {
        const auto& trace = draft.at("vestigios")[i];
        const auto& title = trace.at("titulo").get_ref<const std::string&>();
        add("/vestigios/"+std::to_string(i)+"/posicao",title.empty() ? "Vestígio "+std::to_string(i+1) : title,
            trace.at("alcance").get<float>());
    }
    return result;
}

void OccurrencePanel::viewport(const Overlay& overlay, vec3& eye) {
    const auto& io = ImGui::GetIO();
    const auto list = markers();
    const vec3 ray = overlay.ray(io.MousePos);
    if (!io.WantCaptureMouse && ImGui::IsMouseClicked(0)) {
        selected.clear();
        float closest = 16.f;
        for (const auto& marker : list) {
            ImVec2 p;
            if (!overlay.project(marker.position,p)) continue;
            const float distance = std::hypot(p.x-io.MousePos.x,p.y-io.MousePos.y);
            if (distance >= closest) continue;
            closest = distance;
            selected = marker.path;
            start = marker.position;
        }
        if (!selected.empty()) {
            dragging = reveal = true;
            anchor = overlay.eye+ray*glm::dot(start-overlay.eye,overlay.forward);
        }
    }
    if (dragging && !ImGui::IsMouseDown(0)) dragging = false;
    // O ponto acompanha o cursor no plano da tela, como as luzes e os sons.
    else if (dragging && ImGui::IsMouseDragging(0))
        place(selected,start+overlay.eye+ray*glm::dot(anchor-overlay.eye,overlay.forward)-anchor);
    for (const auto& marker : list) {
        const bool chosen = marker.path == selected;
        const ImU32 color = chosen ? ImGui::GetColorU32(amber) : IM_COL32(190,220,205,230);
        const vec3 p = chosen ? position(marker.path) : marker.position;
        if (chosen && marker.reach > 0)
            overlay.ring(p,vec3(marker.reach,0,0),vec3(0,0,marker.reach),color);
        if (marker.path == "/abertura/olho") {
            const auto& forward = draft.at("abertura").at("frente");
            const vec3 facing(forward.at(0).get<float>(),forward.at(1).get<float>(),forward.at(2).get<float>());
            if (std::hypot(facing.x,facing.z) > .01f) overlay.arrow(p,glm::normalize(facing),.7f,color);
        }
        ImVec2 middle;
        if (!overlay.project(p,middle)) continue;
        const float size = chosen ? 8.f : 6.f;
        overlay.list.AddCircleFilled(middle,size,IM_COL32(8,16,23,200));
        overlay.list.AddCircle(middle,size,color,0,chosen ? 2.f : 1.3f);
        overlay.list.AddCircleFilled(middle,2.f,color);
        mapview::label(overlay.list,{middle.x,middle.y+size+12.f},color,marker.name.c_str());
    }
    if (!selected.empty() && !io.WantCaptureKeyboard && ImGui::IsKeyPressed(ImGuiKey_F,false))
        eye = position(selected)-overlay.forward*1.6f;
}

bool OccurrencePanel::mark(const std::string& path, const char* label) {
    const bool chosen = selected == path;
    if (ImGui::Selectable(label,chosen)) selected = path;
    if (chosen && reveal) {
        ImGui::SetScrollHereY();
        reveal = false;
    }
    return selected == path;
}

void OccurrencePanel::point(const std::string& path, Camera& camera) {
    const auto p = position(path);
    float values[]{p.x,p.y,p.z};
    ImGui::SetNextItemWidth(-1);
    if (ImGui::DragFloat3("##posicao",values,.01f,0,0,"%.2f")) place(path,{values[0],values[1],values[2]});
    if (ImGui::Button("Colocar na mira")) {
        place(path,camera.aim());
        selected = path;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Põe o ponto na superfície que está no centro da vista 3D.");
    ImGui::SameLine();
    if (ImGui::Button("Ver")) {
        camera.eye = position(path)-camera.forward*1.6f;
        selected = path;
    }
}

void OccurrencePanel::contract() {
    if (token.is_null()) line(draft,"id","Identificador","vig-003");
    line(draft,"rotulo","Rótulo","OCORRÊNCIA VIG-003");
    line(draft,"titulo","Título");
    auto& row = draft.at("contrato");
    line(row,"contratante","Contratante");
    line(row,"cliente","Cliente");
    line(row,"endereco","Endereço");
    paragraph(row,"pedido","Pedido");
    amount(row,"valor","Pagamento (R$)",1,1'000'000);
    amount(row,"desconto_dano","Desconto por dano (%)",0,100);
    amount(draft.at("kit"),"socorro","Socorros no kit",0,99);
    const int clock = draft.at("relogio").get<int>();
    int hour = clock/3600, minute = clock/60%60;
    ImGui::SetNextItemWidth(56);
    bool changed = ImGui::DragInt("##hora",&hour,.1f,0,23,"%02d h",ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(56);
    changed |= ImGui::DragInt("Início",&minute,.2f,0,59,"%02d min",ImGuiSliderFlags_AlwaysClamp);
    if (changed) draft["relogio"] = hour*3600+minute*60;
}

void OccurrencePanel::opening(Camera& camera) {
    auto& row = draft.at("abertura");
    paragraph(row,"aviso","Aviso ao começar");
    if (!mark("/abertura/olho","Onde o jogador começa")) return;
    ImGui::PushID("olho");
    if (ImGui::Button("Usar a câmera atual",{-1,0})) {
        place("/abertura/olho",camera.stand());
        const auto f = camera.forward;
        row["frente"] = {rounded(f.x,10000),rounded(f.y,10000),rounded(f.z,10000)};
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Posição e direção da vista 3D, na altura dos olhos.");
    if (ImGui::Button("Ver como o jogador",{-1,0})) {
        const auto& f = row.at("frente");
        camera.eye = position("/abertura/olho");
        camera.forward = glm::normalize(vec3(f.at(0).get<float>(),f.at(1).get<float>(),f.at(2).get<float>()));
    }
    ImGui::PopID();
}

void OccurrencePanel::deposit(Camera& camera) {
    auto& row = draft.at("deposito");
    bool present = !row.is_null();
    if (ImGui::Checkbox("Ponto de equipamento",&present)) {
        if (present) {
            row = listing.at("deposit");
            place("/deposito/posicao",camera.aim());
            selected = "/deposito/posicao";
        } else {
            row = nullptr;
            selected.clear();
        }
    }
    if (row.is_null() || !mark("/deposito/posicao","Depósito")) return;
    ImGui::PushID("deposito");
    point("/deposito/posicao",camera);
    reach(row);
    amount(row,"cartuchos","Cartuchos",0,999);
    amount(row,"socorro","Socorros",0,99);
    amount(row,"cameras","Câmeras",0,99);
    amount(row,"sensores","Sensores",0,99);
    amount(row,"armadilhas","Armadilhas",0,99);
    paragraph(row,"aviso","Aviso ao abrir");
    ImGui::PopID();
}

void OccurrencePanel::breaker(Camera& camera) {
    bool present = !draft.at("disjuntor").is_null();
    if (ImGui::Checkbox("Quadro de luz",&present)) {
        if (present) {
            place("/disjuntor",camera.aim());
            selected = "/disjuntor";
        } else {
            draft["disjuntor"] = nullptr;
            selected.clear();
        }
    }
    if (!present || !mark("/disjuntor","Disjuntor")) return;
    ImGui::PushID("disjuntor");
    point("/disjuntor",camera);
    ImGui::PopID();
}

void OccurrencePanel::watch(Camera& camera) {
    auto& list = draft.at("vigilia");
    int removed = -1;
    for (int i = 0; i < int(list.size()); ++i) {
        const auto path = "/vigilia/"+std::to_string(i);
        ImGui::PushID(i);
        if (mark(path,("Ponto "+std::to_string(i+1)).c_str())) {
            point(path,camera);
            ImGui::SameLine();
            if (ImGui::Button("Remover")) removed = i;
        }
        ImGui::PopID();
    }
    if (removed >= 0) {
        list.erase(removed);
        selected.clear();
    }
    if (ImGui::Button("Adicionar onde está a câmera",{-1,0})) {
        list.push_back(Json::array({0,0,0}));
        selected = "/vigilia/"+std::to_string(list.size()-1);
        place(selected,camera.stand());
        reveal = true;
    }
}

void OccurrencePanel::traces(Camera& camera) {
    auto& list = draft.at("vestigios");
    int removed = -1;
    for (int i = 0; i < int(list.size()); ++i) {
        const auto path = "/vestigios/"+std::to_string(i)+"/posicao";
        auto& trace = list[size_t(i)];
        const auto& title = trace.at("titulo").get_ref<const std::string&>();
        ImGui::PushID(i);
        if (mark(path,((title.empty() ? "Vestígio "+std::to_string(i+1) : title)+"##vestigio").c_str())) {
            line(trace,"titulo","Título");
            paragraph(trace,"nota","Nota no caderno");
            line(trace,"id","Identificador");
            reach(trace);
            point(path,camera);
            ImGui::SameLine();
            if (ImGui::Button("Remover")) removed = i;
        }
        ImGui::PopID();
    }
    if (removed >= 0) {
        list.erase(removed);
        selected.clear();
    }
    if (ImGui::Button("Adicionar na mira",{-1,0})) {
        std::string id;
        for (size_t n = list.size()+1;; ++n) {
            id = "vestigio-"+std::to_string(n);
            if (std::ranges::none_of(list,[&](const Json& trace) { return trace.at("id") == id; })) break;
        }
        list.push_back({{"id",id},{"titulo",""},{"nota",""},{"posicao",{0,0,0}},{"alcance",1.6}});
        selected = "/vestigios/"+std::to_string(list.size()-1)+"/posicao";
        place(selected,camera.aim());
        reveal = true;
    }
}

Json OccurrencePanel::draw(Camera camera, bool sceneDirty) {
    Json action;
    if (stale) {
        stale = false;
        action = {{"op","list"}};
    }
    if (listing.is_null()) {
        if (ImGui::Button("Ler ocorrências",{-1,0})) stale = true;
        return action;
    }
    const bool running = std::ranges::any_of(jobs,[](const Json& job) { return job.at("running") == true; });
    if (running && action.is_null() && ImGui::GetTime() >= nextCheck) {
        nextCheck = ImGui::GetTime()+.5;
        action = {{"op","status"}};
    }
    const bool modified = dirty();
    ImGui::TextColored(amber,"OCORRÊNCIAS");
    ImGui::BeginDisabled(modified);
    const std::string current = draft.is_null() ? "Escolha uma ocorrência" : token.is_null() ? "Nova ocorrência" :
        saved.at("id").get_ref<const std::string&>()+"  "+saved.at("titulo").get_ref<const std::string&>();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##ocorrencia",current.c_str())) {
        for (const auto& item : listing.at("items")) {
            const auto& manifest = item.at("manifest");
            const auto label = item.at("id").get_ref<const std::string&>()+"  "+
                               manifest.at("titulo").get_ref<const std::string&>();
            if (ImGui::Selectable(label.c_str(),!token.is_null() && item.at("id") == saved.at("id")))
                open(manifest,manifest,item.at("token"));
        }
        if (listing.at("items").empty()) ImGui::TextDisabled("Nenhuma nesta casa.");
        ImGui::EndCombo();
    }
    if (ImGui::Button("Nova ocorrência",{-1,0})) {
        open(listing.at("template"),nullptr,nullptr);
        place("/abertura/olho",camera.stand());
        steps[0] = draft;
    }
    ImGui::EndDisabled();
    if (modified && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Salve ou descarte esta ocorrência antes de abrir outra.");
    ImGui::PushStyleColor(ImGuiCol_Text,warning);
    for (const auto& broken : listing.at("errors"))
        ImGui::TextWrapped("%s",broken.at("message").get_ref<const std::string&>().c_str());
    ImGui::PopStyleColor();
    if (draft.is_null()) return action;

    const auto* item = entry();
    const float half = (ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f;
    ImGui::BeginDisabled(!modified);
    if (ImGui::Button("Descartar alterações",{-1,0})) {
        ImGui::EndDisabled();
        if (token.is_null()) reset();
        else {
            // Volta ao disco como mais um passo: Ctrl+Z recupera o rascunho.
            draft = saved;
            steps.resize(cursor+1);
            steps.push_back(draft);
            ++cursor;
            drop();
            stale = true;
        }
        return action;
    }
    ImGui::EndDisabled();
    if (item) {
        const std::string blocked = modified || sceneDirty ? "Salve as alterações primeiro." :
                                    running ? "Aguarde o processo em andamento." : "";
        auto launch = [&](const char* label, const char* op, bool ready, const std::string& reason) {
            ImGui::BeginDisabled(!ready);
            if (ImGui::Button(label,{half,0})) action = {{"op",op},{"id",item->at("id")}};
            ImGui::EndDisabled();
            if (!ready && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",reason.c_str());
        };
        const bool ready = item->at("ready").get<bool>();
        const auto& reason = item->at("stale").get_ref<const std::string&>();
        launch("Preparar","prepare",blocked.empty() && !ready,blocked.empty() ? "A cena já está preparada." : blocked);
        ImGui::SameLine();
        launch("Jogar ocorrência","play",blocked.empty() && ready,blocked.empty() ? reason : blocked);
        ImGui::PushTextWrapPos();
        if (!ready) ImGui::TextDisabled("%s",reason.c_str());
        for (const auto& [kind, job] : jobs.items()) {
            const auto& id = job.at("id").get_ref<const std::string&>();
            if (job.at("running") == true)
                ImGui::TextColored(amber,kind == "play" ? "%s aberta em outra janela." : "Preparando a cena de %s...",id.c_str());
            else if (job.at("failed") == true)
                ImGui::TextColored(warning,"%s: %s",id.c_str(),job.at("message").get_ref<const std::string&>().c_str());
        }
        ImGui::PopTextWrapPos();
    }
    ImGui::Separator();
    if (ImGui::BeginChild("##ocorrencia_campos")) {
        auto section = [&](const char* label, const char* prefix, auto&& body) {
            // Um clique no marcador abre a seção dele.
            if (reveal && *prefix && selected.starts_with(prefix)) ImGui::SetNextItemOpen(true);
            if (!ImGui::CollapsingHeader(label,ImGuiTreeNodeFlags_DefaultOpen)) return;
            ImGui::PushID(label);
            body();
            ImGui::PopID();
        };
        section("Contrato","",[&] { contract(); });
        section("Abertura","/abertura",[&] { opening(camera); });
        section("Vestígios","/vestigios",[&] { traces(camera); });
        section("Pontos de vigília","/vigilia",[&] { watch(camera); });
        section("Depósito e quadro","/d",[&] {
            deposit(camera);
            breaker(camera);
        });
    }
    ImGui::EndChild();
    reveal = false;
    record();
    return action;
}
} // namespace venn
