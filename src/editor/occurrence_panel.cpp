#include "occurrence_panel.hpp"
#include "canvas.hpp"
#include "../ui/editor_ui.hpp"
#include "../ui/overlay.hpp"
#include "../gameplay/playable.hpp"
#include "../platform/text_input.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using glm::dvec3;
using glm::vec3;
using mapview::field;
using ui::accent;
using ui::warning;

Json::json_pointer at(const std::string& path) { return Json::json_pointer(path); }
double rounded(double value, double scale) { return std::round(value*scale)/scale; }
std::string& words(Json& row, const char* key) { return row.at(key).get_ref<std::string&>(); }
const std::string& words(const Json& row, const char* key) { return row.at(key).get_ref<const std::string&>(); }
dvec3 world(const Json& p) { return {p.at(0).get<double>(),p.at(1).get<double>(),p.at(2).get<double>()}; }
Json coordinates(dvec3 p) { return {rounded(p.x,1000),rounded(p.y,1000),rounded(p.z,1000)}; }

// Item da lista a que pertence um campo qualquer do manifesto.
std::string item(std::string_view path) {
    if (path.empty()) return {};
    if (path.starts_with("/local/area")) return "/local/area";
    if (path.starts_with("/regras")) return "/regras";
    for (std::string_view group : {"/vestigios/","/vigilia/","/criaturas/"}) if (path.starts_with(group)) {
        const auto number = path.substr(group.size(),path.substr(group.size()).find('/'));
        return std::string(group)+std::string(number)+(group == "/vigilia/" ? "" : "/posicao");
    }
    if (path.starts_with("/abertura/estacionamento")) return "/abertura/estacionamento/posicao";
    if (path.starts_with("/abertura/degrau")) return "/abertura/degrau";
    if (path.starts_with("/abertura")) return "/abertura/olho";
    if (path.starts_with("/deposito")) return "/deposito/posicao";
    if (path.starts_with("/disjuntor")) return "/disjuntor";
    if (path.starts_with("/local") || path.starts_with("/elenco")) return "/local";
    return "/contrato";
}
bool pinned(std::string_view path) { return !path.empty() && path != "/local" && path != "/contrato" && path != "/regras"; }
Json rectangle(double x0, double z0, double x1, double z1) {
    constexpr double least = 1; // Uma área tem ao menos um metro de lado.
    const double left = std::min(x0,x1), top = std::min(z0,z1);
    return {rounded(left,100),rounded(top,100),rounded(std::max(std::max(x0,x1),left+least),100),
            rounded(std::max(std::max(z0,z1),top+least),100)};
}

std::string traceName(const Json& trace, size_t i) {
    const auto& title = words(trace,"titulo");
    return title.empty() ? "Vestígio "+std::to_string(i+1) : title;
}

std::string creatureName(const Json& row) { return words(row,"especie")+"  ("+words(row,"id")+")"; }

using Named = std::vector<std::pair<std::string,std::string>>; // Identificador e nome.
void gather(const Json& list, Named& into) {
    for (const auto& row : list) into.push_back({words(row,"id"),words(row,"nome").empty() ? words(row,"id") : words(row,"nome")});
}
bool has(const Named& list, const std::string& id) { return std::ranges::find(list,id,&Named::value_type::first) != list.end(); }
// O que pode estar ferido: partes de quem tem corpo e estágios de quem não tem.
Named limbs(const Json& species) {
    Named result;
    for (const char* group : {"partes","estagios"}) gather(species.at("corpo").at(group),result);
    return result;
}
Named counters(const Json& species) {
    Named result;
    gather(species.at("mundo").at("contramedidas"),result);
    return result;
}

// Lugar de uma ocorrência como o editor o abre.
Json address(const Json& local) {
    if (local.contains("planta")) return {{"source",local.at("planta")}};
    return {{"source",local.at("bairro")},{"casa",local.at("casa")}};
}
std::string describe(const Json& local) {
    const auto& source = words(local,local.contains("planta") ? "planta" : "bairro");
    const auto name = source.substr(0,source.rfind(".json"));
    if (local.contains("planta")) return name;
    const auto& casa = local.at("casa");
    return name+(casa.is_null() ? ", sem casa" : ", casa "+casa.get<std::string>());
}

void line(Json& row, const char* key, const char* label) {
    ui::label(label);
    inputText((std::string("##")+key).c_str(),"",words(row,key));
}
// O campo tem uma linha; o texto que não cabe nela aparece inteiro embaixo.
void paragraph(Json& row, const char* key, const char* label) {
    line(row,key,label);
    const auto& value = words(row,key);
    if (ImGui::CalcTextSize(value.c_str()).x > ImGui::GetItemRectSize().x-2*ImGui::GetStyle().FramePadding.x)
        ImGui::TextWrapped("%s",value.c_str());
}
void amount(Json& row, const char* key, const char* label, int low, int high) {
    int value = row.at(key).get<int>();
    ui::label(label);
    if (ImGui::InputInt((std::string("##")+key).c_str(),&value)) row[key] = std::clamp(value,low,high);
}
void reach(Json& row) {
    float value = row.at("alcance").get<float>();
    ui::label("Alcance");
    if (ImGui::DragFloat("##alcance",&value,.02f,.1f,20.f,"%.2f m",ImGuiSliderFlags_AlwaysClamp))
        row["alcance"] = rounded(value,100);
}
void hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",text);
}
// Item de menu com o motivo de não estar disponível.
bool command(const char* label, const std::string& why) {
    const bool pressed = ImGui::MenuItem(label,nullptr,false,why.empty());
    if (!why.empty()) hint(why.c_str());
    return pressed;
}
} // namespace

void OccurrencePanel::locate(Json place, dvec3 corner) {
    spot = std::move(place);
    origin = corner;
}

bool OccurrencePanel::here(const Json& local) const {
    if (whole && local.contains("bairro") && spot.contains("bairro")) return local.at("bairro") == spot.at("bairro");
    for (const char* key : {"planta","bairro","casa"})
        if (field(local,key) != field(spot,key) || local.contains(key) != spot.contains(key)) return false;
    return true;
}

bool OccurrencePanel::housed() const {
    const auto& local = draft.at("local");
    return local.contains("planta") || !local.at("casa").is_null();
}

void OccurrencePanel::open(const Json& manifest, const Json& disk, const Json& revision) {
    draft = checkpoint = manifest;
    saved = disk;
    token = revision;
    notes.clear();
    selected = "/contrato";
    wanted.clear();
    dragging = checking = link = drawing = false;
    corner = -1;
    drawStart.reset();
    other = news = true;
}

void OccurrencePanel::reset() {
    draft = checkpoint = saved = token = nullptr;
    notes.clear();
    selected.clear();
    wanted.clear();
    dragging = checking = link = drawing = false;
    corner = -1;
    drawStart.reset();
    other = news = stale = true;
}

void OccurrencePanel::discard() {
    if (token.is_null()) return reset();
    // Volta ao disco como mais um passo: Ctrl+Z recupera o rascunho.
    draft = saved;
    notes.clear();
    drop();
    news = stale = true;
}

void OccurrencePanel::drop() {
    if (selected.empty()) return;
    if (draft.is_null() || (pinned(selected) && (!draft.contains(at(selected)) || draft.at(at(selected)).is_null()))) selected.clear();
}

void OccurrencePanel::align() {
    if (token.is_null()) return;
    draft["id"] = saved.at("id");
    auto& local = draft.at("local");
    if (!local.contains("bairro")) return;
    const auto& disk = saved.at("local");
    const bool same = field(disk,"bairro") == local.at("bairro") && field(disk,"casa") == local.at("casa");
    local["revisao"] = same ? disk.at("revisao") : Json("");
}

const Json* OccurrencePanel::find(const Json& id) const {
    if (listing.is_object()) for (const auto& row : listing.at("items")) if (row.at("id") == id) return &row;
    return nullptr;
}

const Json* OccurrencePanel::entry() const { return token.is_null() ? nullptr : find(saved.at("id")); }

bool OccurrencePanel::running(const char* kind) const {
    return jobs.contains(kind) && jobs.at(kind).at("running") == true;
}

const Json* OccurrencePanel::playTask() const {
    const auto job = jobs.find("play");
    return job == jobs.end() ? nullptr : &*job;
}

std::string OccurrencePanel::playTaskTitle() const {
    const auto& job = *playTask();
    const auto& phase = words(job,"state");
    const char* label = phase == "checking" ? "Verificando " : phase == "preparing" ? "Preparando " :
                        phase == "ready" ? "Pronto para jogar: " : "Jogar: ";
    return label+words(job,"title");
}

Json OccurrencePanel::receive(const Json& operation, const Json& reply) {
    const auto& op = words(operation,"op");
    const auto& next = reply.at("jobs");
    const bool finished = std::ranges::any_of(jobs.items(),[&](const auto& job) {
        return job.value().at("running") == true &&
               (!next.contains(job.key()) || next.at(job.key()).at("running") == false);
    });
    playNews = playNews || field(jobs,"play") != field(next,"play");
    news = news || jobs != next;
    jobs = next;
    if (op == "check") checking = true;
    if (checking && !running("check") && jobs.contains("check")) {
        checking = false;
        notes = parse(field(jobs.at("check"),"problems"));
        news = true;
    }
    if (!reply.contains("items")) {
        stale = stale || finished;
        return nullptr;
    }
    listing = reply;
    news = true;
    stale = false;
    const auto& written = reply.at("saved");
    // Sem uma escolha explícita, só há um padrão seguro se o lugar identifica uma única ocorrência.
    if (op == "list" && draft.is_null()) {
        const Json* match = nullptr;
        for (const auto& row : listing.at("items")) {
            if (!here(row.at("manifest").at("local"))) continue;
            if (match) return nullptr;
            match = &row;
        }
        if (match) {
            const auto& manifest = match->at("manifest");
            open(manifest,manifest,match->at("token"));
            selected.clear(); // Não tirar a seleção da cena ao ler a lista em segundo plano.
        }
        return nullptr;
    }
    if (op == "save") {
        notes = parse(reply.at("problems"));
        if (written.is_null()) return nullptr; // Recusado: o rascunho continua como está.
    }
    if (draft.is_null() || (written.is_null() && token.is_null())) return nullptr;
    const auto* row = find(written.is_null() ? saved.at("id") : written);
    if (!row) {
        // O arquivo sumiu ou ficou inválido; o rascunho aberto vale mais que ele.
        if (!dirty()) reset();
        stale = false;
        return nullptr;
    }
    if (written.is_null() && dirty()) {
        // Preparar muda só a revisão: isso não é uma alteração do autor.
        if (row->at("token") != token) return nullptr;
        const bool settled = draft == checkpoint;
        saved = row->at("manifest");
        align();
        if (settled) checkpoint = draft;
        return nullptr;
    }
    draft = checkpoint = saved = row->at("manifest");
    token = row->at("token");
    drop();
    // O editor guarda uma cópia da cena: se a ocorrência pôs regras nela, o lugar reabre mesmo já estando aberto.
    if (op != "save" || (here(saved.at("local")) && !reply.value("cena",false))) return nullptr;
    // No mundo único, a cena relida é a do lugar em que se está, e não a da casa da ocorrência.
    auto place = address(whole ? spot : saved.at("local"));
    place["op"] = "open";
    place["id"] = saved.at("id");
    return place;
}

std::vector<Problem> OccurrencePanel::parse(const Json& rows) {
    std::vector<Problem> result;
    for (const auto& row : rows)
        result.push_back({row.at("level") == "error" ? Problem::Level::Error : Problem::Level::Notice,
                          row.at("target"),row.at("text"),row.at("fix")});
    return result;
}

std::vector<Problem> OccurrencePanel::problems() const {
    auto result = notes;
    if (listing.is_object()) for (const auto& row : listing.at("errors"))
        result.push_back({Problem::Level::Error,{},row.at("message"),row.at("fix")});
    if (const auto* job = playTask(); job && job->at("failed") == true)
        result.push_back({Problem::Level::Error,{},playTaskTitle()+": "+words(*job,"message"),{}});
    // O jogo recusa o indivíduo que cita o que a espécie não tem mais.
    static const Json none = Json::array();
    const auto found = draft.find("criaturas");
    const auto& living = draft.is_null() || found == draft.end() ? none : *found;
    for (size_t i = 0; i < living.size(); ++i) {
        const auto& row = living[i];
        const auto known = kinds.find(words(row,"especie"));
        if (known == kinds.end()) continue;
        const auto path = "/criaturas/"+std::to_string(i);
        const auto report = [&](const char* key, const std::string& text, const char* fix) {
            result.push_back({Problem::Level::Error,path+key,creatureName(row)+": "+text,fix});
        };
        if (known->second.is_null()) {
            report("/especie","a espécie não pôde ser aberta.","Escolha outra espécie, ou corrija esta na aba Criaturas.");
            continue;
        }
        const auto& species = known->second.at("especie");
        const auto parts = limbs(species), measures = counters(species);
        for (const auto& [id,share] : row.at("ferimentos").items())
            if (!has(parts,id)) report("/ferimentos","ferida em \""+id+"\", que a espécie não tem mais.","Zere o ferimento.");
        for (const auto& id : row.at("traumas")) if (const auto& name = id.get_ref<const std::string&>(); !has(measures,name))
            report("/traumas","trauma de \""+name+"\", que a espécie não tem mais.","Desmarque o trauma.");
    }
    return result;
}

std::vector<Task> OccurrencePanel::tasks() const {
    std::vector<Task> result;
    for (const auto& [kind,job] : jobs.items()) {
        const bool active = job.at("running") == true, failed = job.at("failed") == true;
        if (kind == "play") {
            const bool waiting = active || words(job,"state") == "ready";
            result.push_back({waiting ? Task::State::Running : failed ? Task::State::Failed : Task::State::Done,
                              "ocorrência/play",playTaskTitle(),words(job,"message")});
            continue;
        }
        const auto name = words(job,"id").empty() ? std::string("ocorrência nova") : words(job,"id");
        Task task{active ? Task::State::Running : failed ? Task::State::Failed : Task::State::Done,"ocorrência/"+kind,
                  (kind == "prepare" ? "Preparo de " : kind == "export" ? "Exportação de " :
                   kind == "campaign" ? "Campanha de teste de " : "Verificação de ")+name,
                  words(job,"message")};
        if (task.detail.empty()) {
            const auto found = field(job,"problems").size();
            task.detail = active ? "Em andamento." : !found ? kind == "check" ? "Nada a corrigir." : "Pronto." :
                          found == 1 ? "1 aviso em Problemas." : std::to_string(found)+" avisos em Problemas.";
        }
        result.push_back(std::move(task));
    }
    return result;
}

Json OccurrencePanel::save() const {
    return {{"op","save"},{"manifest",draft},{"token",token}};
}

Json OccurrencePanel::check() const {
    if (draft.is_null() || running("check")) return nullptr;
    return {{"op","check"},{"manifest",draft}};
}

bool OccurrencePanel::renewed() { return std::exchange(other,false); }
bool OccurrencePanel::changed() { return std::exchange(news,false); }

bool OccurrencePanel::settle(Json& before, bool force) {
    if (draft.is_null() || interacting() || (!force && ImGui::IsAnyItemActive()) || draft == checkpoint) return false;
    before = std::exchange(checkpoint,draft);
    news = true;
    return true;
}

void OccurrencePanel::swap(Json& alternate) {
    draft.swap(alternate);
    align();
    checkpoint = draft;
    news = true;
    drop();
}

Json OccurrencePanel::update(const Camera& camera, bool sceneDirty) {
    unsavedScene = sceneDirty;
    if (!wanted.empty()) add(std::exchange(wanted,{}),camera);
    if (stale) {
        stale = false;
        return {{"op","list"}};
    }
    if (!std::ranges::any_of(jobs,[](const Json& job) { return job.at("running") == true; }) ||
        ImGui::GetTime() < nextCheck) return nullptr;
    nextCheck = ImGui::GetTime()+.5;
    return {{"op","status"}};
}

std::vector<OccurrencePanel::Choice> OccurrencePanel::choices() const {
    std::vector<Choice> result;
    if (listing.is_object()) for (const auto& row : listing.at("items")) {
        const auto& manifest = row.at("manifest");
        const auto& id = words(row,"id");
        result.push_back({id,id+"  "+words(manifest,"titulo"),describe(manifest.at("local"))});
    }
    return result;
}

std::vector<OccurrencePanel::Place> OccurrencePanel::places() const {
    std::vector<Place> result;
    if (listing.is_object()) for (const auto& row : listing.at("places"))
        result.push_back({row.at("source"),row.at("neighborhood"),row.at("houses")});
    return result;
}

Json OccurrencePanel::choose(const std::string& id) {
    const auto* row = find(id);
    if (!row || row == entry()) return nullptr;
    const auto& manifest = row->at("manifest");
    if (!dirty() && here(manifest.at("local"))) {
        open(manifest,manifest,row->at("token"));
        return nullptr;
    }
    auto place = address(manifest.at("local"));
    place["op"] = "open";
    place["id"] = id;
    return place;
}

void OccurrencePanel::create(const Camera& camera) {
    auto manifest = listing.at("template");
    manifest["local"] = spot;
    open(manifest,nullptr,nullptr);
    place("/abertura/olho",camera.stand());
    checkpoint = draft;
}

bool OccurrencePanel::begin(vec3& eye, vec3& forward) const {
    if (draft.is_null()) return false;
    eye = position("/abertura/olho");
    forward = glm::normalize(vec3(world(draft.at("abertura").at("frente"))));
    return true;
}

void OccurrencePanel::select(std::string_view path) {
    selected = item(path);
    drop();
    reveal = !selected.empty();
}

void OccurrencePanel::look(vec3& eye, vec3 forward) const {
    if (!pinned(selected)) return;
    if (selected != "/local/area") {
        eye = position(selected)-forward*1.6f;
        return;
    }
    const auto& box = draft.at("local").at("area");
    const float x0 = box.at(0).get<float>(), z0 = box.at(1).get<float>(), x1 = box.at(2).get<float>(), z1 = box.at(3).get<float>();
    eye = vec3(dvec3((x0+x1)*.5f,0,(z0+z1)*.5f)-dvec3(origin.x,0,origin.z))-forward*std::max({x1-x0,z1-z0,8.f});
}

bool OccurrencePanel::cancelInteraction() {
    if (dragging) draft[at(selected)] = start;
    else if (corner >= 0 || drawStart) {
        if (start.is_null()) draft.at("local").erase("area");
        else draft.at("local")["area"] = start;
    } else if (drawing || link) {
        drawing = link = false;
        return true;
    } else return false;
    dragging = drawing = false;
    corner = -1;
    drawStart.reset();
    return true;
}

// Retângulo da área sobre o relevo, com os cantos para puxar; armado, um arraste no chão a desenha.
void OccurrencePanel::areaViewport(const Overlay& overlay, const Ground& ground, bool& taken) {
    auto& local = draft.at("local");
    if (!local.contains("bairro")) return;
    const auto& io = ImGui::GetIO();
    const vec3 ray = overlay.ray(io.MousePos);
    const auto spot = [&](float x, float z) { // XZ do mundo para a vista, sobre o relevo.
        const glm::vec2 at{float(x-origin.x),float(z-origin.z)};
        return vec3(at.x,ground.height(at)+.15f,at.y);
    };
    const bool pressed = ImGui::IsMouseClicked(0) && overlay.over(io.MousePos);
    if (drawing && pressed) {
        if (const auto hit = ground.hit(ray)) {
            start = local.contains("area") ? local.at("area") : Json();
            drawStart = glm::vec2(float(hit->x+origin.x),float(hit->z+origin.z));
            selected = "/local/area";
            taken = true;
        }
    } else if (!taken && pressed && local.contains("area")) {
        const auto& box = local.at("area");
        for (int i = 0; i < 4 && corner < 0; ++i) {
            ImVec2 p;
            if (!overlay.project(spot(box.at(i&1 ? 2 : 0).get<float>(),box.at(i&2 ? 3 : 1).get<float>()),p)) continue;
            if (std::hypot(p.x-io.MousePos.x,p.y-io.MousePos.y) > 12.f) continue;
            corner = i;
            start = box;
            selected = "/local/area";
            reveal = taken = true;
        }
    }
    if (drawStart || corner >= 0) {
        taken = true;
        if (const auto hit = ground.hit(ray); hit && ImGui::IsMouseDragging(0)) {
            const double x = hit->x+origin.x, z = hit->z+origin.z;
            if (drawStart) local["area"] = rectangle(drawStart->x,drawStart->y,x,z);
            else {
                const int left = corner&1 ? 0 : 2, top = corner&2 ? 1 : 3; // O canto oposto fica parado.
                local["area"] = rectangle(start.at(size_t(left)).get<double>(),start.at(size_t(top)).get<double>(),x,z);
            }
        }
        if (!ImGui::IsMouseDown(0)) {
            if (drawStart) drawing = false;
            drawStart.reset();
            corner = -1;
        }
    }
    if (!local.contains("area")) return;
    const auto& box = local.at("area");
    const float x0 = box.at(0).get<float>(), z0 = box.at(1).get<float>(), x1 = box.at(2).get<float>(), z1 = box.at(3).get<float>();
    const bool chosen = selected == "/local/area";
    const ImU32 color = chosen ? ImGui::GetColorU32(accent) : IM_COL32(190,220,205,230);
    constexpr int steps = 24; // Trechos por lado, para o contorno acompanhar o relevo.
    const glm::vec2 corners[]{{x0,z0},{x1,z0},{x1,z1},{x0,z1}};
    for (int side = 0; side < 4; ++side) for (int k = 0; k < steps; ++k) {
        const auto a = glm::mix(corners[side],corners[(side+1)%4],float(k)/steps);
        const auto b = glm::mix(corners[side],corners[(side+1)%4],float(k+1)/steps);
        overlay.stroke(spot(a.x,a.y),spot(b.x,b.y),color,chosen ? 2.f : 1.4f);
    }
    for (const auto& at : corners) if (ImVec2 p; overlay.project(spot(at.x,at.y),p))
        overlay.list.AddRectFilled({p.x-4,p.y-4},{p.x+4,p.y+4},color);
}

void OccurrencePanel::contents(const Json& npcs, const Json& objects) {
    people.clear();
    things.clear();
    for (const auto& [id,row] : npcs.items()) people.push_back(id);
    for (const auto& [id,row] : objects.items()) things.push_back(id);
}

std::vector<OccurrencePanel::Pin> OccurrencePanel::pins() const {
    std::vector<Pin> result;
    if (!listing.is_object()) return result;
    const auto open = opened();
    for (const auto& row : listing.at("items")) {
        const auto& manifest = row.at("manifest");
        if (row.at("id") == open || !here(manifest.at("local"))) continue;
        const auto& title = words(manifest,"titulo");
        const auto& id = words(row,"id");
        result.push_back({id,title.empty() ? id : id+"  "+title,vec3(world(manifest.at("abertura").at("olho"))-origin)});
    }
    return result;
}

std::vector<std::string> OccurrencePanel::linkedHouses() const {
    std::vector<std::string> result;
    if (draft.is_null()) return result;
    const auto& local = draft.at("local");
    if (const auto casa = local.find("casa"); casa != local.end() && !casa->is_null()) result.push_back(casa->get<std::string>());
    if (const auto extra = local.find("casas"); extra != local.end())
        for (const auto& house : *extra) result.push_back(house.get<std::string>());
    return result;
}

void OccurrencePanel::toggleHouse(const std::string& house) {
    if (draft.is_null() || !draft.at("local").contains("bairro")) return;
    auto& local = draft.at("local");
    Json extra = local.value("casas",Json::array());
    const auto found = std::ranges::find(extra,Json(house));
    if (local.at("casa") == house) {
        // Sem a principal, a primeira das outras passa a sê-lo.
        if (extra.empty()) {
            local["casa"] = nullptr;
            draft["disjuntor"] = nullptr; // Sem casa não há quadro de luz nem picape.
            draft.at("abertura")["cabine"] = false;
        } else {
            local["casa"] = extra.front();
            extra.erase(size_t(0));
        }
    } else if (found != extra.end()) extra.erase(found);
    else if (local.at("casa").is_null()) local["casa"] = house;
    else extra.push_back(house);
    if (extra.empty()) local.erase("casas");
    else local["casas"] = std::move(extra);
    align();
}

vec3 OccurrencePanel::position(const std::string& path) const {
    return vec3(world(draft.at(at(path)))-origin);
}

void OccurrencePanel::place(const std::string& path, vec3 p) {
    draft[at(path)] = coordinates(dvec3(p)+origin);
}

std::vector<OccurrencePanel::Marker> OccurrencePanel::markers() const {
    std::vector<Marker> result;
    auto add = [&](std::string path, std::string name, float range) {
        const auto p = position(path);
        result.push_back({std::move(path),std::move(name),p,range});
    };
    add("/abertura/olho","Abertura",0);
    if (draft.at("abertura").contains("estacionamento")) add("/abertura/estacionamento/posicao","Vaga",0);
    if (!field(draft.at("abertura"),"degrau").is_null()) add("/abertura/degrau","Degrau",0);
    if (const auto& box = draft.at("deposito"); !box.is_null())
        add("/deposito/posicao","Depósito",box.at("alcance").get<float>());
    if (!draft.at("disjuntor").is_null()) add("/disjuntor","Quadro de luz",0);
    for (size_t i = 0; i < draft.at("vigilia").size(); ++i)
        add("/vigilia/"+std::to_string(i),"Vigília "+std::to_string(i+1),0);
    for (size_t i = 0; i < draft.at("vestigios").size(); ++i) {
        const auto& trace = draft.at("vestigios")[i];
        add("/vestigios/"+std::to_string(i)+"/posicao",traceName(trace,i),trace.at("alcance").get<float>());
    }
    if (const auto found = draft.find("criaturas"); found != draft.end()) for (size_t i = 0; i < found->size(); ++i)
        add("/criaturas/"+std::to_string(i)+"/posicao",creatureName((*found)[i]),0);
    return result;
}

bool OccurrencePanel::viewport(const Overlay& overlay, vec3& eye, const Ground& ground) {
    if (draft.is_null()) return false;
    const auto& io = ImGui::GetIO();
    const auto list = markers();
    const vec3 ray = overlay.ray(io.MousePos);
    bool taken = dragging;
    if (!drawing && corner < 0 && ImGui::IsMouseClicked(0) && overlay.over(io.MousePos)) {
        float closest = 16.f;
        const Marker* hit = nullptr;
        for (const auto& marker : list) {
            ImVec2 p;
            if (!overlay.project(marker.position,p)) continue;
            const float distance = std::hypot(p.x-io.MousePos.x,p.y-io.MousePos.y);
            if (distance >= closest) continue;
            closest = distance;
            hit = &marker;
        }
        if (hit) {
            selected = hit->path;
            start = draft.at(at(selected));
            anchor = overlay.eye+ray*glm::dot(hit->position-overlay.eye,overlay.forward);
            taken = dragging = reveal = true;
        }
    }
    if (dragging && !ImGui::IsMouseDown(0)) dragging = false;
    // O ponto acompanha o cursor no plano da tela, como as luzes e os sons.
    else if (dragging && ImGui::IsMouseDragging(0))
        draft[at(selected)] = coordinates(world(start)+
            dvec3(overlay.eye+ray*glm::dot(anchor-overlay.eye,overlay.forward)-anchor));
    for (const auto& marker : list) {
        const bool chosen = marker.path == selected;
        const ImU32 color = chosen ? ImGui::GetColorU32(accent) : IM_COL32(190,220,205,230);
        const vec3 p = chosen ? position(marker.path) : marker.position;
        if (chosen && marker.reach > 0)
            overlay.ring(p,vec3(marker.reach,0,0),vec3(0,0,marker.reach),color);
        if (marker.path == "/abertura/estacionamento/posicao") {
            const float angle = glm::radians(draft.at("abertura").at("estacionamento").at("graus").get<float>());
            overlay.arrow(p,{std::cos(angle),0,std::sin(angle)},2.f,color);
        }
        if (marker.path == "/abertura/olho") {
            const vec3 facing(world(draft.at("abertura").at("frente")));
            if (std::hypot(facing.x,facing.z) > .01f) overlay.arrow(p,glm::normalize(facing),.7f,color);
        }
        if (marker.path.starts_with("/criaturas/")) {
            const auto& row = draft.at(at(marker.path).parent_pointer());
            const float yaw = glm::radians(row.at("direcao").get<float>());
            overlay.arrow(p,{std::sin(yaw),0,std::cos(yaw)},.45f,color);
            if (const auto& land = row.at("territorio"); chosen && !land.is_null()) {
                const float reach = land.at("raio").get<float>();
                overlay.ring(vec3(world(land.at("centro"))-origin),vec3(reach,0,0),vec3(0,0,reach),color);
            }
        }
        ImVec2 middle;
        if (!overlay.project(p,middle)) continue;
        const float size = chosen ? 8.f : 6.f;
        overlay.list.AddCircleFilled(middle,size,IM_COL32(8,16,23,200));
        overlay.list.AddCircle(middle,size,color,0,chosen ? 2.f : 1.3f);
        overlay.list.AddCircleFilled(middle,2.f,color);
        mapview::label(overlay.list,{middle.x,middle.y+size+ui::px(12)},color,marker.name.c_str());
    }
    areaViewport(overlay,ground,taken);
    if (!io.WantCaptureKeyboard && ImGui::IsKeyPressed(ImGuiKey_F,false)) look(eye,overlay.forward);
    return taken;
}

std::string OccurrencePanel::blocked(std::string_view operation, bool sceneDirty) const {
    if (draft.is_null()) return "Nenhuma ocorrência aberta. Escolha uma na aba Ocorrências.";
    const bool play = operation == "play";
    if (token.is_null() || dirty() || sceneDirty)
        return play ? "Salve a cena e a ocorrência antes de jogar. O preparo é automático." : "Salve as alterações primeiro.";
    if (running("prepare")) return "Há um preparo em andamento.";
    if (exporting()) return "Há uma exportação em andamento.";
    if (const auto* job = playTask()) {
        const auto& phase = words(*job,"state");
        if (phase == "checking" || phase == "preparing" || phase == "ready" || (phase == "cancelled" && running("play")))
            return "Há uma verificação ou um preparo para jogar em andamento.";
        if (play && running("play")) return "A ocorrência já está aberta ou sendo aberta.";
    }
    if (play) return {};
    const auto* row = entry();
    if (!row) return "Aguarde a leitura das ocorrências.";
    return row->at("ready") == true ? "A cena já está preparada." : "";
}

Json OccurrencePanel::selector(float space) {
    Json action;
    std::string current = draft.is_null() ? "Escolher ocorrência" :
                          token.is_null() ? "Ocorrência nova" : words(saved,"id")+"  "+words(saved,"titulo");
    if (dirty()) current += " *";
    const auto rows = choices();
    const auto& style = ImGui::GetStyle();
    float width = ui::px(300);
    for (const auto& row : rows)
        width = std::max(width,ImGui::CalcTextSize(row.label.c_str()).x+ImGui::CalcTextSize(row.detail.c_str()).x+ui::px(28));
    width += 2*style.WindowPadding.x+style.ScrollbarSize;
    ImGui::SetNextItemWidth(space);
    ImGui::SetNextWindowSizeConstraints({width,0},{width,ui::px(460)});
    if (!ui::beginCombo("##ocorrencia",current.c_str(),ImGuiComboFlags_HeightLargest)) {
        if (!draft.is_null()) hint(describe(draft.at("local")).c_str());
        return action;
    }
    auto aside = [&](const char* text) {
        ImGui::SameLine(width-style.WindowPadding.x-style.ScrollbarSize-ImGui::CalcTextSize(text).x);
        ImGui::TextDisabled("%s",text);
    };
    if (listing.is_null()) {
        // Uma leitura que falhou é refeita quando o autor abre a lista de novo.
        if (ImGui::IsWindowAppearing()) stale = true;
        ImGui::TextDisabled("Lendo as ocorrências...");
        ImGui::EndCombo();
        return action;
    }
    const auto* open = entry();
    for (const auto& row : rows) {
        if (ImGui::Selectable(row.label.c_str(),open && open->at("id") == row.id)) action = choose(row.id);
        aside(row.detail.c_str());
    }
    for (const auto& row : listing.at("errors")) {
        ImGui::Selectable(words(row,"id").c_str(),false,ImGuiSelectableFlags_Disabled);
        hint(words(row,"message").c_str());
        aside("inválida");
    }
    if (rows.empty() && listing.at("errors").empty()) ImGui::TextDisabled("Nenhuma ocorrência ainda.");
    ImGui::Separator();
    if (command("Nova ocorrência aqui",{})) action = {{"op","new"}};
    if (command("Preparar cena para teste",blocked("prepare",unsavedScene))) action = operate("prepare");
    if (command(!draft.is_null() && token.is_null() ? "Descartar a ocorrência nova" : "Descartar alterações",
                dirty() ? "" : "Não há alterações na ocorrência.")) discard();
    ImGui::EndCombo();
    return action;
}

Json OccurrencePanel::createMenu(const Camera& camera) {
    const std::string closed = draft.is_null() ? "Escolha uma ocorrência na aba Ocorrências." : "";
    auto once = [&](bool present, const char* reason) { return !closed.empty() ? closed : present ? std::string(reason) : closed; };
    if (command("Vestígio",closed)) add("/vestigios",camera);
    if (command("Ponto de vigília",closed)) add("/vigilia",camera);
    if (command("Depósito",once(!draft.is_null() && !draft.at("deposito").is_null(),"A ocorrência já tem um depósito.")))
        add("/deposito",camera);
    if (command("Quadro de luz",once(!draft.is_null() && (!housed() || !draft.at("disjuntor").is_null()),
            !draft.is_null() && !housed() ? "Sem casa, não há quadro de luz." : "A ocorrência já tem um quadro de luz.")))
        add("/disjuntor",camera);
    return nullptr;
}

void OccurrencePanel::add(const std::string& kind, const Camera& camera) {
    std::string path = kind;
    vec3 p = camera.aim();
    if (kind == "/local/area") {
        const dvec3 middle = dvec3(p)+origin;
        draft.at("local")["area"] = rectangle(middle.x-10,middle.z-10,middle.x+10,middle.z+10);
        selected = kind;
        reveal = true;
        return;
    }
    if (kind == "/vestigios") {
        auto& list = draft.at("vestigios");
        std::string id;
        for (size_t n = list.size()+1;; ++n) {
            id = "vestigio-"+std::to_string(n);
            if (std::ranges::none_of(list,[&](const Json& trace) { return trace.at("id") == id; })) break;
        }
        list.push_back({{"id",id},{"titulo",""},{"nota",""},{"posicao",nullptr},{"alcance",1.6}});
        path += "/"+std::to_string(list.size()-1)+"/posicao";
    } else if (kind == "/vigilia") {
        auto& list = draft.at("vigilia");
        path += "/"+std::to_string(list.size());
        list.push_back(nullptr);
        p = camera.stand();
    } else if (kind == "/deposito") {
        draft["deposito"] = listing.at("deposit");
        path += "/posicao";
    }
    place(path,p);
    selected = path;
    reveal = true;
}

void OccurrencePanel::row(const std::string& path, const char* icon, const std::string& label, const char* note, float indent) {
    const bool chosen = selected == path;
    const bool troubled = std::ranges::any_of(notes,[&](const Problem& note) { return item(note.target) == path; });
    ImGui::PushID(path.c_str());
    if (ui::row(label.c_str(),chosen,{.icon = icon,.note = troubled ? "!" : note,.indent = indent,
                                      .tint = troubled ? warning : skin::dim,.ink = troubled ? warning : skin::text})) selected = path;
    if (chosen && reveal) {
        ImGui::SetScrollHereY();
        reveal = false;
    }
    ImGui::PopID();
}

void OccurrencePanel::missing(const char* kind, const char* label, float indent) {
    ImGui::PushID(kind);
    if (ui::row(label,false,{.icon = ICON_PLUS,.indent = indent,.ink = skin::dim})) wanted = kind;
    ImGui::PopID();
    hint(std::string_view(kind) == "/vigilia" ? "Põe um ponto onde está a câmera." :
         std::string_view(kind) == "/local/area" ? "Uma área de 20 m no centro da vista, para redimensionar no mapa." :
         "Põe no ponto que está no centro da vista 3D.");
}

Json OccurrencePanel::outline() {
    if (draft.is_null()) {
        ImGui::Dummy({0,ui::px(4)});
        ImGui::PushTextWrapPos();
        ImGui::TextColored(skin::soft,"Nenhuma ocorrência aberta. Escolha uma acima ou crie outra no lugar aberto.");
        ImGui::PopTextWrapPos();
        return nullptr;
    }
    const float inside = ui::px(14);
    const auto count = [](size_t n) { return n ? std::to_string(n) : std::string(); };
    ui::group("Configuração");
    row("/contrato",ICON_FILE_TEXT,"Contrato");
    row("/regras",ICON_WORKFLOW,"Regras e efeitos",count(field(draft,"regras").size()).c_str());
    row("/local",ICON_MAP_PIN,whole ? "Casas e elenco" : "Local e elenco",describe(draft.at("local")).c_str());
    if (const auto& local = draft.at("local"); local.contains("bairro")) {
        if (local.contains("area")) row("/local/area",ICON_SCAN,"Área");
        else missing("/local/area","Área");
    }
    row("/abertura/olho",ICON_VIDEO,"Ponto de chegada");
    if (draft.at("abertura").contains("estacionamento"))
        row("/abertura/estacionamento/posicao",ICON_ROUTE,"Estacionamento");
    if (field(draft.at("abertura"),"degrau").is_null()) missing("/abertura/degrau","Degrau");
    else row("/abertura/degrau",ICON_FOOTPRINTS,"Degrau");
    if (draft.at("deposito").is_null()) missing("/deposito","Depósito");
    else row("/deposito/posicao",ICON_PACKAGE,"Depósito");
    if (!draft.at("disjuntor").is_null()) row("/disjuntor",ICON_ZAP,"Quadro de luz");
    else if (housed()) missing("/disjuntor","Quadro de luz");
    const auto& traces = draft.at("vestigios");
    ui::group(("Pistas (vestígios)  "+count(traces.size())).c_str());
    for (size_t i = 0; i < traces.size(); ++i)
        row("/vestigios/"+std::to_string(i)+"/posicao",ICON_FINGERPRINT,traceName(traces[i],i),"",inside);
    missing("/vestigios","Pista",inside);
    ui::group(("Pontos de vigília  "+count(draft.at("vigilia").size())).c_str());
    for (size_t i = 0; i < draft.at("vigilia").size(); ++i)
        row("/vigilia/"+std::to_string(i),ICON_EYE,"Ponto "+std::to_string(i+1),"",inside);
    missing("/vigilia","Ponto de vigília",inside);
    const auto found = draft.find("criaturas");
    const size_t living = found == draft.end() ? 0 : found->size();
    ui::group(("Criaturas  "+count(living)).c_str());
    for (size_t i = 0; i < living; ++i)
        row("/criaturas/"+std::to_string(i)+"/posicao",ICON_BUG,creatureName((*found)[i]),"",inside);
    ImGui::PushTextWrapPos();
    ImGui::TextDisabled("Arraste da Biblioteca uma espécie publicada.");
    ImGui::PopTextWrapPos();
    return nullptr;
}

const std::string& OccurrencePanel::name() const { return words(draft,"titulo"); }

std::string OccurrencePanel::title() const {
    if (draft.is_null()) return {};
    const auto& name = words(draft,"titulo");
    const auto label = token.is_null() ? std::string("Ocorrência nova") : words(saved,"id");
    return name.empty() ? label : label+"  ·  "+name;
}

bool OccurrencePanel::canAim() const { return !draft.is_null() && pinned(selected) && selected != "/local/area"; }
void OccurrencePanel::aim(const Camera& camera) { place(selected,camera.aim()); }

void OccurrencePanel::point(const std::string& path, Camera& camera) {
    const auto p = position(path);
    float values[]{p.x,p.y,p.z};
    ui::label("Posição");
    if (ImGui::DragFloat3("##posicao",values,.01f,0,0,"%.2f")) {
        auto& stored = draft.at(at(path));
        for (int axis = 0; axis < 3; ++axis) // Os eixos que o autor não tocou ficam como estavam.
            if (values[axis] != p[axis]) stored[size_t(axis)] = rounded(double(values[axis])+origin[axis],1000);
    }
    if (ImGui::Button("Colocar na mira")) place(path,camera.aim());
    hint("Põe o ponto na superfície que está no centro da vista 3D.");
    ImGui::SameLine();
    if (ImGui::Button("Ver")) look(camera.eye,camera.forward);
}

Json OccurrencePanel::local() {
    Json action;
    auto& local = draft.at("local");
    const bool neighborhood = local.contains("bairro");
    const auto source = words(local,neighborhood ? "bairro" : "planta");
    const auto files = places();
    // Sem casa não há quadro de luz; fora do mundo único, também não há picape.
    auto leave = [&] {
        draft["disjuntor"] = nullptr;
        if (!whole) draft.at("abertura")["cabine"] = false;
    };
    bool moved = false;
    if (!whole) {
        ui::label("Arquivo");
        if (ui::beginCombo("##arquivo",source.c_str())) {
            for (const auto& file : files)
                if (ImGui::Selectable(file.source.c_str(),file.source == source) && file.source != source) {
                    if (file.neighborhood) local = {{"bairro",file.source},{"casa",nullptr},{"revisao",""}};
                    else local = {{"planta",file.source}};
                    leave();
                    draft.erase("regras"); // São da cena do outro arquivo.
                    moved = true;
                }
            ImGui::EndCombo();
        }
    }
    const auto file = std::ranges::find(files,source,&Place::source);
    if (neighborhood && !moved) {
        const Json casa = local.at("casa");
        ui::label("Casa principal");
        if (ui::beginCombo("##casa",casa.is_null() ? "Sem casa" : casa.get_ref<const std::string&>().c_str())) {
            Json next = casa;
            if (ImGui::Selectable("Sem casa",casa.is_null())) next = nullptr;
            if (file != files.end()) for (const auto& house : file->houses)
                if (ImGui::Selectable(house.c_str(),casa == house)) next = house;
            if (next != casa) {
                local["casa"] = next;
                if (next.is_null()) leave();
                else if (const auto extra = local.find("casas"); extra != local.end()) {
                    if (const auto found = std::ranges::find(*extra,next); found != extra->end()) extra->erase(found);
                    if (extra->empty()) local.erase("casas");
                }
                moved = true;
            }
            ImGui::EndCombo();
        }
    }
    if (moved) align();
    const auto& cast = words(draft,"elenco");
    std::string chosen = cast;
    std::string label = cast;
    for (const auto& row : listing.at("casts")) if (row.at("id") == cast) label = words(row,"label");
    ui::label("Elenco");
    if (ui::beginCombo("##elenco",label.c_str())) {
        for (const auto& row : listing.at("casts"))
            if (ImGui::Selectable(words(row,"label").c_str(),row.at("id") == cast)) chosen = words(row,"id");
        ImGui::EndCombo();
    }
    if (chosen != cast) draft["elenco"] = chosen;
    if (neighborhood && ui::section("Casas vinculadas")) {
        const auto linked = linkedHouses();
        if (file != files.end()) for (const auto& house : file->houses) {
            bool on = std::ranges::find(linked,house) != linked.end();
            const bool main = !linked.empty() && draft.at("local").at("casa") == house;
            ImGui::PushID(house.c_str());
            if (ui::checkbox(("Casa "+house+(main ? "  (principal)" : "")).c_str(),&on)) toggleHouse(house);
            ImGui::PopID();
        }
        if (ui::choice(link ? "Concluir marcação" : "Marcar casas no mapa",link)) link = !link;
        hint("Clique numa casa do mundo para vinculá-la ou soltá-la.");
    }
    if (const auto linked = linkedHouses(); !linked.empty() && ui::section("Moradores e objetos das casas")) {
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Quem mora e o que há em cada casa fazem parte dela; abra a casa para editar.");
        ImGui::PopTextWrapPos();
        for (const auto& house : linked) {
            const auto prefix = house+"/";
            const auto names = [&](const std::vector<std::string>& ids) {
                std::string result;
                for (const auto& id : ids) if (id.starts_with(prefix))
                    result += (result.empty() ? "" : ", ")+id.substr(prefix.size());
                return result.empty() ? std::string("nenhum") : result;
            };
            ImGui::PushID(house.c_str());
            ImGui::TextWrapped("Casa %s\nMoradores: %s\nObjetos: %s",house.c_str(),names(people).c_str(),names(things).c_str());
            if (ImGui::Button(("Abrir a casa "+house).c_str(),{-FLT_MIN,0})) action = {{"op","house"},{"id",house}};
            ImGui::PopID();
        }
    }
    ImGui::Spacing();
    ImGui::PushTextWrapPos();
    if (!housed()) ImGui::TextDisabled("Sem casa, a ocorrência não tem quadro de luz.");
    if (!here(draft.at("local"))) ImGui::TextDisabled("A vista passa para este lugar quando você salvar.");
    ImGui::PopTextWrapPos();
    return action;
}

void OccurrencePanel::area(Camera& camera) {
    auto& box = draft.at("local").at("area");
    float low[]{box.at(0).get<float>(),box.at(1).get<float>()}, high[]{box.at(2).get<float>(),box.at(3).get<float>()};
    ui::label("Canto mínimo X, Z");
    bool changed = ImGui::DragFloat2("##minimo",low,.1f,0,0,"%.2f m");
    ui::label("Canto máximo X, Z");
    changed |= ImGui::DragFloat2("##maximo",high,.1f,0,0,"%.2f m");
    if (changed) box = rectangle(low[0],low[1],high[0],high[1]);
    if (ui::choice(drawing ? "Cancelar desenho" : "Desenhar no mapa",drawing)) drawing = !drawing;
    hint("Arraste no chão do mundo de um canto ao outro.");
    ImGui::SameLine();
    if (ImGui::Button("Ver")) look(camera.eye,camera.forward);
    ImGui::PushTextWrapPos();
    ImGui::TextDisabled("Os cantos do retângulo na cena também se puxam.");
    ImGui::PopTextWrapPos();
}

void OccurrencePanel::players(const Json& table) {
    if (table == castSeen) return;
    castSeen = table;
    cast.clear();
    for (const auto& [id, row] : table.items()) cast.push_back({id, row.value("name",id)});
}

// Quem joga a ocorrência. Sem `jogador` vale o escolhido da cena; o id do personagem de sempre aparece com o nome dele. Id que a cena não tem aparece com o id.
void OccurrencePanel::player() {
    const bool inherited = !draft.contains("jogador");
    const std::string current = inherited ? std::string{} : draft.at("jogador").get<std::string>();
    const bool usual = current == Playable::usual;
    const auto known = std::ranges::find(cast,current,&std::pair<std::string,std::string>::first);
    const std::string shown = inherited ? "O da cena" : usual ? usualPlayable().name + " (de sempre)" : known == cast.end() ? current : known->second;
    ui::label("Personagem");
    if (ui::beginCombo("##personagem",shown.c_str())) {
        if (ImGui::Selectable("O da cena",inherited)) draft.erase("jogador");
        if (ImGui::Selectable((usualPlayable().name + " (de sempre)").c_str(),usual)) draft["jogador"] = Playable::usual;
        for (const auto& [id, name] : cast) if (ImGui::Selectable(name.c_str(),current == id)) draft["jogador"] = id;
        ImGui::EndCombo();
    }
    if (!inherited && !usual && known == cast.end()) ImGui::TextColored(warning,"Não há \"%s\" nesta cena.",current.c_str());
}

void OccurrencePanel::rules(const Json& table, const Json& bindings) {
    if (table != rulesSeen) {
        rulesSeen = table;
        ruled.clear();
        for (const auto& [id, row] : table.items())
            ruled.push_back({id,words(row,"name"),row.at("auto").get<bool>(),false});
    }
    for (auto& rule : ruled) rule.bound = bindings.contains(rule.id);
}

// Regras desligadas que valem nesta ocorrência. A chave `regras` só existe quando há alguma.
void OccurrencePanel::citations() {
    if (!ui::section("Regras desta ocorrência")) return;
    const auto& place = draft.at("local");
    ImGui::PushTextWrapPos();
    if (field(place,"bairro") != field(spot,"bairro") || field(place,"planta") != field(spot,"planta")) {
        ImGui::TextDisabled("As regras deste lugar aparecem depois que você salvar.");
        ImGui::PopTextWrapPos();
        return;
    }
    static const Json none = Json::array();
    const auto found = draft.find("regras");
    const auto& cited = found == draft.end() ? none : *found;
    std::string turned; // Regra marcada, desmarcada ou tirada neste quadro.
    bool any = false;
    for (const auto& rule : ruled) {
        bool on = std::ranges::any_of(cited,[&](const Json& id) { return id == rule.id; });
        if (rule.automatic && !on) continue;
        any = true;
        ImGui::PushID(rule.id.c_str());
        ImGui::BeginDisabled(!rule.bound && !on); // Citada, ela ainda pode ser desmarcada.
        if (ui::checkbox(rule.name.c_str(),&on)) turned = rule.id;
        ImGui::EndDisabled();
        hint(!rule.bound ? "Sem blueprint, esta regra não faz nada. Escolha um para ela em Regras da cena." :
             rule.automatic ? "Esta regra está sempre ligada: vale com ou sem esta marca." : rule.id.c_str());
        if (on && !rule.bound) ImGui::TextColored(warning,"Esta regra está sem blueprint. Escolha um ou desmarque-a.");
        ImGui::PopID();
    }
    for (const auto& row : cited) {
        const auto& id = row.get_ref<const std::string&>();
        if (std::ranges::find(ruled,id,&Rule::id) != ruled.end()) continue;
        ImGui::PushID(id.c_str());
        ImGui::TextColored(warning,"A regra \"%s\" não existe mais nesta cena.",id.c_str());
        if (ImGui::Button("Tirar")) turned = id;
        ImGui::PopID();
    }
    if (!any) ImGui::TextDisabled("Este lugar não tem regra desligada. Sem nada selecionado, crie uma em Regras da cena e "
                                  "desmarque Sempre ligada.");
    ImGui::PopTextWrapPos();
    if (turned.empty()) return;
    auto& list = draft["regras"];
    if (list.is_null()) list = Json::array();
    if (const auto held = std::ranges::find(list,Json(turned)); held == list.end()) list.push_back(turned);
    else list.erase(held);
    if (list.empty()) draft.erase("regras");
}

void OccurrencePanel::contract() {
    if (token.is_null()) line(draft,"id","Identificador");
    line(draft,"rotulo","Rótulo");
    line(draft,"titulo","Título");
    player();
    ImGui::Separator();
    auto& row = draft.at("contrato");
    line(row,"contratante","Contratante");
    line(row,"cliente","Cliente");
    line(row,"endereco","Endereço");
    paragraph(row,"pedido","Pedido");
    amount(row,"valor","Valor",1,1'000'000);
    std::string currency = row.value("moeda",std::string{});
    ui::label("Moeda");
    if (inputText("##moeda","Sem moeda",currency)) {
        if (currency.empty()) row.erase("moeda");
        else row["moeda"] = currency;
    }
    amount(row,"desconto_dano","Desconto (%)",0,100);
    hint("Desconto no pagamento por dano à casa.");
    amount(draft.at("kit"),"socorro","Socorros",0,99);
    hint("Socorros no kit do jogador.");
    const int clock = draft.at("relogio").get<int>();
    int hour = clock/3600, minute = clock/60%60;
    ui::label("Início");
    ImGui::SetNextItemWidth(ui::px(64));
    bool changed = ImGui::DragInt("##hora",&hour,.1f,0,23,"%02d h",ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui::px(72));
    changed |= ImGui::DragInt("##minuto",&minute,.2f,0,59,"%02d min",ImGuiSliderFlags_AlwaysClamp);
    if (changed) draft["relogio"] = hour*3600+minute*60;
}

void OccurrencePanel::opening(Camera& camera) {
    auto& row = draft.at("abertura");
    paragraph(row,"aviso","Aviso");
    if (whole || housed()) {
        bool cab = row.at("cabine").get<bool>();
        if (ui::checkbox("Chegar embarcado",&cab)) row["cabine"] = cab;
        hint("Escolha elenco com cabine e configure a vaga ou o degrau de saída.");
    }
    if (whole && !row.contains("estacionamento") && ImGui::Button("Marcar vaga na mira",{-1,0})) {
        row["estacionamento"] = {{"posicao",coordinates(dvec3(camera.aim())+origin)},{"graus",0}};
        selected = "/abertura/estacionamento/posicao";
    }
    if (ImGui::Button("Usar a câmera atual",{-1,0})) {
        place("/abertura/olho",camera.stand());
        const auto f = camera.forward;
        row["frente"] = {rounded(f.x,10000),rounded(f.y,10000),rounded(f.z,10000)};
    }
    hint("Posição e direção da vista 3D, na altura dos olhos.");
    if (ImGui::Button("Ver como o jogador",{-1,0})) begin(camera.eye,camera.forward);
}

void OccurrencePanel::deposit(Camera& camera) {
    auto& row = draft.at("deposito");
    point("/deposito/posicao",camera);
    reach(row);
    amount(row,"cartuchos","Cartuchos",0,999);
    amount(row,"socorro","Socorros",0,99);
    amount(row,"cameras","Câmeras",0,99);
    amount(row,"sensores","Sensores",0,99);
    amount(row,"armadilhas","Armadilhas",0,99);
    paragraph(row,"aviso","Aviso");
}

void OccurrencePanel::trace(size_t index, Camera& camera) {
    auto& row = draft.at("vestigios")[index];
    line(row,"titulo","Título");
    paragraph(row,"nota","Nota");
    line(row,"id","Identificador");
    reach(row);
    point(selected,camera);
}

void OccurrencePanel::bring(const std::string& species, vec3 point) {
    auto& list = draft["criaturas"];
    if (list.is_null()) list = Json::array();
    std::string id;
    for (size_t n = list.size()+1;; ++n) {
        id = "criatura-"+std::to_string(n);
        if (std::ranges::none_of(list,[&](const Json& row) { return row.at("id") == id; })) break;
    }
    list.push_back({{"id",id},{"especie",species},{"posicao",coordinates(dvec3(point)+origin)},{"direcao",0.},
                    {"ferimentos",Json::object()},{"memoria",Json::array()},{"traumas",Json::array()},
                    {"adaptacoes",Json::array()},{"territorio",nullptr},{"hospedeiro",nullptr}});
    selected = "/criaturas/"+std::to_string(list.size()-1)+"/posicao";
    reveal = true;
}

std::string OccurrencePanel::unread() const {
    if (const auto found = draft.find("criaturas"); found != draft.end())
        for (const auto& row : *found) if (const auto& name = words(row,"especie"); !kinds.contains(name)) return name;
    return {};
}

void OccurrencePanel::creature(size_t index, Camera& camera) {
    auto& row = draft.at("criaturas")[index];
    const auto& name = words(row,"especie");
    const auto known = kinds.find(name);
    line(row,"id","Identificador");
    point(selected,camera);
    float yaw = row.at("direcao").get<float>();
    ui::label("Direção");
    if (ImGui::DragFloat("##direcao",&yaw,.5f,0,0,"%.0f graus")) row["direcao"] = rounded(std::remainder(yaw,360.f),10);
    if (known == kinds.end() || known->second.is_null()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s",known == kinds.end() ? "Lendo a espécie..." :
                           "A espécie não pôde ser aberta. O motivo está em Problemas; os dados deste indivíduo continuam guardados.");
        return;
    }
    const auto& species = known->second.at("especie");
    const auto& options = known->second.at("analise").at("opcoes");
    if (words(species,"publicada").empty()) ImGui::TextColored(warning,"Esta espécie não está publicada.");
    // Nome de quem tem `id`; o que a espécie não tem mais aparece pelo próprio identificador.
    auto choose = [](const char* key, Json& value, const Json& list, const char* idKey, const char* nameKey) {
        const auto& now = value.get_ref<const std::string&>();
        auto label = [&](const Json& entry) { return words(entry,nameKey).empty() ? words(entry,idKey) : words(entry,nameKey); };
        std::string shown = now.empty() ? "Escolher" : now;
        for (const auto& entry : list) if (entry.at(idKey) == now) shown = label(entry);
        if (!ui::beginCombo(key,shown.c_str())) return;
        const Json before = value;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(int(i));
            if (ImGui::Selectable(label(list[i]).c_str(),list[i].at(idKey) == before)) value = list[i].at(idKey);
            ImGui::PopID();
        }
        if (list.empty()) ImGui::TextDisabled("A espécie não tem nenhum.");
        ImGui::EndCombo();
    };
    const float side = ImGui::GetFrameHeight(), gap = ui::px(4);
    if (ui::section("Ferimentos")) {
        auto& wounds = row.at("ferimentos");
        auto parts = limbs(species);
        for (const auto& [id,share] : wounds.items()) if (!has(parts,id)) parts.push_back({id,id+" (não existe mais)"});
        for (const auto& [id,label] : parts) {
            float share = wounds.contains(id) ? wounds.at(id).get<float>()*100 : 0;
            ImGui::PushID(id.c_str());
            ImGui::TextUnformatted(label.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderFloat("##ferimento",&share,0,100,share >= 100 ? "Perdida" : share > 0 ? "%.0f%%" : "Inteira",ImGuiSliderFlags_AlwaysClamp)) {
                if (share <= 0) wounds.erase(id);
                else wounds[id] = rounded(share/100,100);
            }
            ImGui::PopID();
        }
        if (parts.empty()) ImGui::TextDisabled("Esta espécie não tem partes nem estágios.");
    }
    size_t gone = 0;
    if (ui::section("Memória",!row.at("memoria").empty())) {
        auto& memory = row.at("memoria");
        static const Json none = Json::array();
        const auto senses = options.find("/habilidades/*/sentido");
        bool drop = false;
        for (size_t i = 0; i < memory.size(); ++i) {
            ImGui::PushID(int(i));
            ui::label("Percebeu por");
            ImGui::SetNextItemWidth(-side-gap);
            choose("##sentido",memory[i].at("sentido"),senses == options.end() ? none : *senses,"id","rotulo");
            ImGui::SameLine(0,gap);
            if (ImGui::Button("×",{side,0})) drop = true, gone = i;
            hint("Esquecer");
            point("/criaturas/"+std::to_string(index)+"/memoria/"+std::to_string(i)+"/posicao",camera);
            ImGui::Separator();
            ImGui::PopID();
        }
        if (drop) memory.erase(gone);
        if (ImGui::Button("+ Lembrança")) memory.push_back({{"sentido",""},{"posicao",coordinates(dvec3(camera.aim())+origin)}});
        hint("Algo que ela já percebeu, no ponto que está no centro da vista.");
    }
    if (ui::section("Traumas",!row.at("traumas").empty())) {
        auto& traumas = row.at("traumas");
        auto measures = counters(species);
        for (const auto& id : traumas) if (!has(measures,id)) measures.push_back({id,id.get<std::string>()+" (não existe mais)"});
        for (const auto& [id,label] : measures) {
            const auto found = std::ranges::find(traumas,Json(id));
            bool has = found != traumas.end();
            ImGui::PushID(id.c_str());
            if (ui::checkbox(label.c_str(),&has)) {
                if (has) traumas.push_back(id);
                else traumas.erase(found);
            }
            ImGui::PopID();
        }
        if (measures.empty()) ImGui::TextWrapped("A espécie ainda não tem contramedidas.");
        else hint("Contramedidas que este indivíduo já sofreu.");
    }
    if (ui::section("Adaptações",!row.at("adaptacoes").empty())) {
        auto& list = row.at("adaptacoes");
        bool drop = false;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(int(i));
            ui::label("Contra");
            ImGui::SetNextItemWidth(-side-gap);
            choose("##agente",list[i].at("agente"),options.at("/corpo/estagios/*/afeta"),"id","rotulo");
            ImGui::SameLine(0,gap);
            if (ImGui::Button("×",{side,0})) drop = true, gone = i;
            hint("Retirar");
            float factor = list[i].at("fator").get<float>();
            ui::label("Dano");
            if (ImGui::DragFloat("##fator",&factor,.01f,0,10,"x %.2f",ImGuiSliderFlags_AlwaysClamp)) list[i]["fator"] = rounded(factor,100);
            hint("Multiplica o dano desse agente: 0,5 é metade.");
            ImGui::PopID();
        }
        if (drop) list.erase(gone);
        if (ImGui::Button("+ Adaptação")) list.push_back({{"agente",""},{"fator",.5}});
    }
    if (ui::section("Território e hospedeiro")) {
        auto& land = row.at("territorio");
        bool has = !land.is_null();
        if (ui::checkbox("Tem território",&has)) land = has ? Json{{"centro",row.at("posicao")},{"raio",5.}} : Json();
        if (!land.is_null()) {
            ImGui::PushID("territorio");
            point("/criaturas/"+std::to_string(index)+"/territorio/centro",camera);
            float reach = land.at("raio").get<float>();
            ui::label("Raio");
            if (ImGui::DragFloat("##raio",&reach,.05f,.1f,200.f,"%.1f m",ImGuiSliderFlags_AlwaysClamp)) land["raio"] = rounded(reach,100);
            ImGui::PopID();
        }
        const std::string host = row.at("hospedeiro").is_null() ? "" : words(row,"hospedeiro");
        const bool known = host.empty() || std::ranges::find(people,host) != people.end();
        ui::label("Hospedeiro");
        if (ui::beginCombo("##hospedeiro",host.empty() ? "Nenhum" : host.c_str())) {
            if (ImGui::Selectable("Nenhum",host.empty())) row["hospedeiro"] = nullptr;
            for (const auto& id : people) if (ImGui::Selectable(id.c_str(),host == id)) row["hospedeiro"] = id;
            ImGui::EndCombo();
        }
        hint("Morador que ela ocupa.");
        if (!known) ImGui::TextColored(warning,"Não há \"%s\" nesta cena.",host.c_str());
    }
}

Json OccurrencePanel::inspector(Camera camera) {
    if (draft.is_null() || selected.empty()) return nullptr;
    const std::string path = selected;
    Json action;
    auto title = [this](const std::string& text) {
        const char* icon = selected == "/contrato" ? ICON_FILE_TEXT : selected == "/local" ? ICON_MAP_PIN :
            selected == "/regras" ? ICON_WORKFLOW :
            selected == "/local/area" ? ICON_SCAN :
            selected.starts_with("/abertura/olho") ? ICON_VIDEO : selected.starts_with("/abertura") ? ICON_FOOTPRINTS :
            selected.starts_with("/vestigios/") ? ICON_FINGERPRINT : selected.starts_with("/criaturas/") ? ICON_BUG :
            selected.starts_with("/vigilia/") ? ICON_EYE : selected == "/disjuntor" ? ICON_ZAP : ICON_PACKAGE;
        ui::headline(icon,text.c_str(),this->title().c_str());
        ImGui::Dummy({0,ui::px(4)});
    };
    // Mudar de item não pode levar o campo em edição para o item novo.
    ImGui::PushID(path.c_str());
    ImGui::BeginDisabled(dragging);
    if (path == "/contrato") {
        title("Contrato");
        contract();
    } else if (path == "/local") {
        title(whole ? "Casas e elenco" : "Local");
        action = local();
    } else if (path == "/regras") {
        title("Regras e efeitos");
        citations();
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Cada regra é um blueprint da cena: o que acontece quando ela vale se edita na aba Blueprint.");
        ImGui::PopTextWrapPos();
    } else if (path == "/local/area") {
        title("Área");
        area(camera);
        ui::redButton();
        const bool removed = ImGui::Button(ICON_TRASH_2 "  Remover",{-FLT_MIN,0});
        ImGui::PopStyleColor(4);
        if (removed) {
            draft.at("local").erase("area");
            selected.clear();
        }
    } else if (path == "/abertura/estacionamento/posicao") {
        title("Estacionamento");
        auto& opening = draft.at("abertura");
        auto& spot = opening.at("estacionamento");
        point(path,camera);
        float yaw = spot.at("graus").get<float>();
        ui::label("Direção");
        if (ImGui::DragFloat("##angulo",&yaw,.5f,-360,360,"%.1f°")) spot["graus"] = yaw;
        hint("0° aponta para +X. 90° aponta para +Z.");
        ImGui::TextWrapped("Na chegada embarcada, a vaga define os olhos e o degrau ao salvar.");
        if (ImGui::Button("Remover vaga",{-1,0})) {
            opening.erase("estacionamento");
            selected = "/abertura/olho";
        }
    } else if (path == "/abertura/olho") {
        title("Ponto de chegada");
        opening(camera);
    } else {
        const auto parent = at(path).parent_pointer();
        const bool traced = path.starts_with("/vestigios/"), living = path.starts_with("/criaturas/"),
                   listed = traced || living || path.starts_with("/vigilia/");
        const auto slot = traced || living ? parent : at(path);
        const size_t index = listed ? std::stoul(slot.back()) : 0;
        if (traced) {
            title(traceName(draft.at(slot),index));
            trace(index,camera);
        } else if (living) {
            title(creatureName(draft.at(slot)));
            creature(index,camera);
        } else if (listed) {
            title("Ponto de vigília "+std::to_string(index+1));
            point(path,camera);
        } else if (path == "/deposito/posicao") {
            title("Depósito");
            deposit(camera);
        } else {
            title(path == "/disjuntor" ? "Quadro de luz" : "Degrau");
            point(path,camera);
        }
        ImGui::Spacing();
        ui::redButton();
        const bool removed = ImGui::Button(ICON_TRASH_2 "  Remover",{-FLT_MIN,0});
        ImGui::PopStyleColor(4);
        if (removed) {
            if (listed) {
                auto& list = draft.at(slot.parent_pointer());
                list.erase(index);
                if (living && list.empty()) draft.erase("criaturas"); // A chave só existe quando há alguma.
            }
            else if (path == "/deposito/posicao") draft["deposito"] = nullptr;
            else draft[at(path)] = nullptr;
            selected.clear();
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return action;
}
} // namespace venn
