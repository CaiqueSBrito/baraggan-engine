#include "creature_panel.hpp"
#include "audio.hpp"
#include "creature_lab.hpp"
#include "editor_ui.hpp"
#include "search.hpp"
#include "text_input.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <utility>

namespace venn {
using Json = nlohmann::json;
using ui::amber;
using ui::px;
using ui::warning;
using Tone = CreatureView::Tone;

struct CreaturePanel::Group {
    int step;
    const char *path, *title, *stem, *fresh, *help;
    Kind kind;
    bool named; // Tem identificador próprio, que outros campos citam.
};

const CreaturePanel::Group CreaturePanel::groups[] = {
    {2,"/corpo/partes","PARTES","Parte","+ Nova","Marque no modelo ou crie aqui.",Kind::Part,true},
    {2,"/corpo/estagios","ESTÁGIOS","Estágio","+ Novo","Ocupam o lugar das partes numa criatura sem corpo.",Kind::Stage,true},
    {2,"/corpo/formas","FORMAS","Forma","+ Nova","Quais partes existem em cada forma de um metamórfico.",Kind::Form,true},
    {2,"/corpo/mutacoes","MUTAÇÕES","Mutação","+ Nova","O que muda por perda, tempo, alimentação ou exposição.",Kind::Mutation,true},
    {4,"/mente/sentidos","SENTIDOS","Sentido","+ Novo","Sem sentidos, a criatura não percebe nada.",Kind::Part,false},
    {4,"/mente/comportamentos","COMPORTAMENTOS","Comportamento","+ Novo","O primeiro da lista que servir é o que vale.",Kind::Part,false},
    {5,"/habilidades","HABILIDADES","Habilidade","+ Nova","Comece pela mecânica exclusiva da espécie.",Kind::Skill,true},
    {6,"/mundo/contramedidas","CONTRAMEDIDAS","Contramedida","+ Nova","O que o jogador faz para explorar a fraqueza.",Kind::Counter,true},
};
const Json CreaturePanel::blank = "";

namespace {
constexpr std::string_view scheme = "especie:";
constexpr const char* homes[] = {"/base","/corpo","/movimento","/mente","/habilidades","/mundo","/teste"};
constexpr ImVec4 good{.55f,.8f,.66f,1};
constexpr struct { const char *key, *label; } answers[] = {
    {"aquisicao","Aquisição"},{"processamento","Processamento"},{"execucao","Execução"},{"custo","Custo"},
    {"limitacao","Limitação"},{"evidencia","Evidência"},{"contramedida","Contramedida"},
};
constexpr struct { const char *key, *label, *help; } clipRows[] = {
    {"parado","Parado",nullptr},{"andar","Andar",nullptr},{"alerta","Alerta",nullptr},{"ataque","Ataque",nullptr},
    {"recuo","Recuo",nullptr},{"dor","Dor",nullptr},{"morte","Morte",nullptr},{"mutacao","Mutação",nullptr},
    {"fuga","Fuga","Anda quando foge. Sem clipe, usa Andar."},
    {"recolhido","Recolhida","Encolhida e parada, com medo. Sem clipe, usa Parado."},
};
const Json unset;

Json::json_pointer at(const std::string& path) { return Json::json_pointer(path); }
std::string& words(Json& row, const char* key) { return row.at(key).get_ref<std::string&>(); }
const std::string& words(const Json& row, const char* key) { return row.at(key).get_ref<const std::string&>(); }
double rounded(double value) { return std::round(value*1e4)/1e4; }
bool lists(const Json& list, const Json& value) { return std::ranges::find(list,value) != list.end(); }

// O aviso cita o campo da habilidade; a opção fica um nível abaixo.
std::string_view bare(std::string_view path) {
    constexpr std::string_view tail = "/opcao";
    if (path.ends_with(tail)) path.remove_suffix(tail.size());
    return path;
}
bool inside(std::string_view path, std::string_view owner) {
    return path.starts_with(owner) && (path.size() == owner.size() || path[owner.size()] == '/');
}
int stepOf(std::string_view path) {
    for (int i = 0; i < int(std::size(homes)); ++i) if (inside(path,homes[i])) return i+1;
    return 1;
}

// Sinal de completo desenhado: a fonte do editor não tem esse caractere.
void tick(ImDrawList& list, ImVec2 middle, float size, ImU32 color) {
    const ImVec2 points[] = {{middle.x-size*.5f,middle.y},{middle.x-size*.12f,middle.y+size*.38f},{middle.x+size*.55f,middle.y-size*.42f}};
    list.AddPolyline(points,3,color,0,px(1.7f));
}

void hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s",text);
}
void wrapped(const ImVec4& color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text,color);
    ImGui::TextWrapped("%s",text);
    ImGui::PopStyleColor();
}
void faint(const char* text) { wrapped(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),text); }

// Leva o próximo item à borda direita da janela.
void toRight(float width) {
    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),ImGui::GetCursorPosX()+ImGui::GetContentRegionAvail().x-width));
}

// Texto cortado na largura, com o que não coube na dica.
void clipped(ImVec2 from, float right, ImU32 color, const std::string& text) {
    auto& list = *ImGui::GetWindowDrawList();
    const ImVec4 clip{from.x,from.y,right,from.y+ImGui::GetTextLineHeight()+1};
    list.AddText(nullptr,0,from,color,text.data(),text.data()+text.size(),0,&clip);
}

// Rótulo na coluna antes do campo; o nome dado pelo autor pode não caber e aparece inteiro na dica.
void caption(const char* text) {
    const float room = px(136)-ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    if (ImGui::CalcTextSize(text).x <= room) return ImGui::TextUnformatted(text);
    const ImVec2 from = ImGui::GetCursorScreenPos();
    clipped({from.x,from.y+ImGui::GetStyle().FramePadding.y},from.x+room,ImGui::GetColorU32(ImGuiCol_Text),text);
    ImGui::Dummy({room,ImGui::GetFrameHeight()});
    hint(text);
}

// Linha de uma lista de escolha; o motivo de estar apagada fica ao lado.
bool option(const std::string& text, bool chosen, const std::string& reason, bool stays = false) {
    const float side = stays ? px(20) : 0, gap = px(14);
    const float room = side+ImGui::CalcTextSize(text.c_str()).x+(reason.empty() ? 0 : gap+ImGui::CalcTextSize(reason.c_str()).x);
    const bool usable = reason.empty() || (stays && chosen); // O que não serve mais ainda pode ser retirado.
    const bool pressed = ImGui::Selectable("##opcao",chosen && !stays,
        (usable ? 0 : ImGuiSelectableFlags_Disabled) | (stays ? ImGuiSelectableFlags_NoAutoClosePopups : 0),
        {std::max(room,ImGui::GetContentRegionAvail().x),0});
    const ImVec2 low = ImGui::GetItemRectMin();
    auto& list = *ImGui::GetWindowDrawList();
    const float x = low.x+ImGui::GetStyle().ItemSpacing.x*.5f, y = low.y+ImGui::GetStyle().ItemSpacing.y*.5f;
    const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    if (stays && chosen) tick(list,{x+px(6),y+ImGui::GetTextLineHeight()*.5f},px(10),ImGui::GetColorU32(good));
    list.AddText({x+side,y},reason.empty() ? ImGui::GetColorU32(ImGuiCol_Text) : dim,text.c_str());
    if (!reason.empty()) list.AddText({x+side+gap+ImGui::CalcTextSize(text.c_str()).x,y},ImGui::GetColorU32({warning.x,warning.y,warning.z,.75f}),reason.c_str());
    return pressed;
}

enum class Move { None, Up, Down, Remove };
// Subir, descer e apagar uma linha.
Move moves(std::size_t index, std::size_t count, float side) {
    Move result = Move::None;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{0,0});
    auto& list = *ImGui::GetWindowDrawList();
    const struct { const char *id, *help; Move move; bool off; } buttons[] = {
        {"##subir","Subir",Move::Up,index == 0},{"##descer","Descer",Move::Down,index+1 >= count},
        {"##apagar","Apagar",Move::Remove,false},
    };
    for (const auto& b : buttons) {
        ImGui::BeginDisabled(b.off);
        if (ImGui::Button(b.id,{side,side})) result = b.move;
        const ImVec2 low = ImGui::GetItemRectMin(), middle{low.x+side*.5f,low.y+side*.5f};
        const float r = side*.2f;
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        if (b.move == Move::Remove) {
            list.AddLine({middle.x-r,middle.y-r},{middle.x+r,middle.y+r},ink,px(1.6f));
            list.AddLine({middle.x-r,middle.y+r},{middle.x+r,middle.y-r},ink,px(1.6f));
        } else {
            const float s = b.move == Move::Up ? 1.f : -1.f;
            const ImVec2 left{middle.x-r*1.3f,middle.y+s*r*.7f}, right{middle.x+r*1.3f,middle.y+s*r*.7f}, tip{middle.x,middle.y-s*r};
            s > 0 ? list.AddTriangleFilled(left,tip,right,ink) : list.AddTriangleFilled(left,right,tip,ink);
        }
        ImGui::EndDisabled();
        hint(b.help);
        if (b.move != Move::Remove) ImGui::SameLine(0,px(2));
    }
    ImGui::PopStyleVar();
    return result;
}
// Aplica o movimento e devolve onde a linha ficou; -1 se ela saiu.
int apply(Json& list, std::size_t index, Move move) {
    if (move == Move::Remove) {
        list.erase(index);
        return -1;
    }
    const std::size_t other = move == Move::Up ? index-1 : index+1;
    std::swap(list[index],list[other]);
    return int(other);
}

std::string shorten(const std::string& resource) {
    const auto file = std::filesystem::path(resource);
    // Um arquivo importado tem o próprio conteúdo como nome.
    return resource.starts_with("imports/") ? "Importado  "+file.stem().string().substr(0,8) : file.filename().string();
}

std::string percent(double value) { return std::to_string(std::lround(value*100))+"%"; }
std::string decimal(double value) {
    char text[32];
    std::snprintf(text,sizeof(text),"%g",value);
    std::ranges::replace(text,'.',',');
    return text;
}

std::string fixed(double value, int digits) {
    char text[32];
    std::snprintf(text,sizeof(text),"%.*f",digits,value);
    std::ranges::replace(text,'.',',');
    return text;
}
std::string tenth(double value) { return fixed(value,1); }
std::string hundredth(double value) { return fixed(value,2); }
// Minutos e segundos, com horas quando houver.
std::string clock(double seconds) {
    const auto tenths = std::llround(seconds*10);
    const auto minutes = tenths/600;
    char text[48];
    if (minutes >= 60) std::snprintf(text,sizeof(text),"%lld:%02lld:%02lld,%lld",minutes/60,minutes%60,tenths/10%60,tenths%10);
    else std::snprintf(text,sizeof(text),"%lld:%02lld,%lld",minutes,tenths/10%60,tenths%10);
    return text;
}

// Mesmo conteúdo jogável: a publicação e a prova se referem a ele.
bool sameSheet(const Json& a, const Json& b) {
    for (const auto& [key,value] : a.items()) if (key != "publicada" && key != "teste" && value != b.at(key)) return false;
    return true;
}

int identifierInput(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag != ImGuiInputTextFlags_CallbackCharFilter) return resizeText(data);
    if (data->EventChar >= 'A' && data->EventChar <= 'Z') data->EventChar += 'a'-'A';
    if (data->EventChar == ' ' || data->EventChar == '_') data->EventChar = '-';
    const auto c = data->EventChar;
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ? 0 : 1;
}

// Um campo comum às seções com o que não altera o jogo.
bool sheet() {
    if (!ui::section("Ficha")) return false;
    faint("Estes textos descrevem a espécie e não mudam a simulação.");
    return true;
}
} // namespace

CreaturePanel::CreaturePanel() = default;
CreaturePanel::~CreaturePanel() = default;

// Rascunho.

void CreaturePanel::open(const Json& species, const Json& disk, const Json& revision, const Json& analysis) {
    draft = checkpoint = species;
    saved = disk;
    token = revision;
    remembered = {};
    view.clear();
    shaped = blocked = marking = modelView = false;
    touched = -1;
    clip.clear();
    said.clear();
    typing.clear();
    refusal.clear();
    filter = Filter::None;
    hush();
    lab.reset();
    proof.reset();
    released = proven = nullptr;
    unable.clear();
    proofNews.clear();
    findings.clear();
    analyse(analysis);
    unchecked = false;
    other = true;
    go(1);
}

void CreaturePanel::reset() {
    draft = checkpoint = saved = token = options = nullptr;
    hush();
    lab.reset();
    proof.reset();
    notes.clear();
    review.clear();
    locks.clear();
    steps = {};
    item.clear();
    view.clear();
    shaped = blocked = marking = unchecked = false;
    touched = -1;
    other = news = stale = true;
}

void CreaturePanel::discard() {
    if (token.is_null()) return reset();
    draft = saved; // Mais um passo: Ctrl+Z recupera o rascunho.
    drop();
}

void CreaturePanel::analyse(const Json& analysis) {
    options = analysis.at("opcoes");
    notes.clear();
    for (const auto& row : analysis.at("avisos")) {
        const auto& target = words(row,"target");
        notes.push_back({target.substr(target.find('/')),words(row,"text"),words(row,"fix"),row.at("etapa"),row.at("bloqueia")});
    }
    review = analysis.at("revisar").get<std::vector<std::string>>();
    locks = analysis.at("travados").get<decltype(locks)>();
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const auto& row = analysis.at("etapas").at(i);
        steps[i] = {row.at("nome"),row.at("estado")};
    }
    digest = analysis.at("digest");
    news = true;
}

void CreaturePanel::receive(const Json& operation, const Json& reply) {
    const auto& op = words(operation,"op");
    if (op == "list") {
        shelf = reply;
        news = true;
        return;
    }
    if (op == "open") return open(reply.at("especie"),reply.at("especie"),reply.at("token"),reply.at("analise"));
    if (op == "new") return open(reply.at("especie"),nullptr,nullptr,reply.at("analise"));
    if (op == "mesh") {
        const Shape made{operation.at("recurso"),operation.at("animacoes"),operation.at("clipe"),
                         operation.at("eixo_z_para_cima"),operation.at("escala")};
        const bool keep = shaped && made.resource == shape.resource && made.upright == shape.upright && made.scale == shape.scale;
        if (!view.load(reply,keep)) return refuse(operation);
        shape = made;
        shaped = true;
        blocked = false;
        return;
    }
    if (op == "import") draft = reply.at("especie");
    else if (op == "save") {
        saved = operation.at("especie");
        token = reply.at("token");
        stale = true;
    } else if (op == "publish") {
        token = reply.at("token");
        // A publicação é do arquivo: não vira um passo do desfazer.
        for (Json* copy : {&draft,&saved,&checkpoint}) (*copy)["publicada"] = reply.at("analise").at("digest");
        stale = true;
    }
    unchecked = false;
    analyse(reply.at("analise"));
    drop();
}

void CreaturePanel::refuse(const Json& operation) {
    if (operation.at("op") != "mesh") return;
    if (!clip.empty()) { // O clipe não serve; a pose de repouso continua valendo.
        clip.clear();
        return;
    }
    failed = wanted();
    blocked = true;
    shaped = false;
    view.clear();
}

CreaturePanel::Shape CreaturePanel::wanted() const {
    const auto& model = draft.at("corpo").at("modelo");
    return {words(model,"recurso"),clip.empty() ? std::string{} : words(draft.at("movimento"),"animacoes"),clip,
            model.at("eixo_z_para_cima"),model.at("escala")};
}

Json CreaturePanel::update(bool open) {
    if (!open) hush();
    if (std::exchange(stale,false)) return {{"op","list"}};
    if (draft.is_null() || ImGui::IsAnyItemActive()) return nullptr;
    if (std::exchange(unchecked,false)) return {{"op","check"},{"especie",draft}};
    if (!open) return nullptr;
    const auto next = wanted();
    if (next.resource.empty()) {
        if (view.ready()) view.clear();
        shaped = false;
        return nullptr;
    }
    if ((shaped && next == shape) || (blocked && next == failed)) return nullptr;
    return {{"op","mesh"},{"recurso",next.resource},{"animacoes",next.animations},{"eixo_z_para_cima",next.upright},
            {"escala",next.scale},{"clipe",next.clip}};
}

Json CreaturePanel::save() const { return {{"op","save"},{"especie",draft},{"token",token}}; }
Json CreaturePanel::publication() const { return {{"op","publish"},{"id",opened()},{"token",token}}; }
Json CreaturePanel::import(const std::string& target, const std::string& file) const {
    return {{"op","import"},{"especie",draft},{"alvo",target},{"arquivo",file}};
}
bool CreaturePanel::renewed() { return std::exchange(other,false); }
bool CreaturePanel::changed() { return std::exchange(news,false); }

bool CreaturePanel::settle(Json& before, bool force) {
    if (draft.is_null() || (!force && ImGui::IsAnyItemActive()) || draft == checkpoint) return false;
    before = std::exchange(checkpoint,draft);
    unchecked = true;
    compare();
    return true;
}

void CreaturePanel::swap(Json& alternate) {
    draft.swap(alternate);
    if (!saved.is_null()) draft["publicada"] = saved.at("publicada");
    checkpoint = draft;
    unchecked = true;
    typing.clear();
    refusal.clear();
    compare();
    drop();
}

bool CreaturePanel::cancelInteraction() {
    if (lab && lab->pending() > 0) {
        lab->stopSkipping();
        return true;
    }
    said.clear();
    return std::exchange(marking,false);
}

std::vector<Problem> CreaturePanel::problems() const {
    std::vector<Problem> result;
    if (!draft.is_null()) for (const auto& note : notes)
        result.push_back({note.blocks ? Problem::Level::Error : Problem::Level::Notice,
                          std::string(scheme)+opened()+note.path,note.text,note.fix});
    if (shelf.is_object()) for (const auto& row : shelf.at("erros"))
        result.push_back({Problem::Level::Error,{},"Espécie "+words(row,"id")+": "+words(row,"message"),words(row,"fix")});
    return result;
}

// Navegação.

void CreaturePanel::choose(std::string path) {
    if (item != path) reveal = true;
    item = std::move(path);
    remembered[std::size_t(step-1)] = item;
    touched = -1;
    said.clear();
}

void CreaturePanel::go(int number) {
    step = number;
    auto path = remembered[std::size_t(step-1)];
    if (path.empty() || !draft.contains(at(path))) {
        path = homes[step-1];
        if (step == 5 && !draft.at("habilidades").empty()) path += "/0";
    }
    choose(std::move(path));
    if (step != 2) marking = false;
    if (step != 3) clip.clear();
}

void CreaturePanel::drop() {
    if (draft.is_null()) return item.clear();
    if (item.empty() || !draft.contains(at(item))) go(step);
}

const CreaturePanel::Group* CreaturePanel::groupOf(std::string_view path) const {
    for (const auto& group : groups) if (inside(path,group.path) && path.size() > std::string_view(group.path).size()) return &group;
    return nullptr;
}

void CreaturePanel::select(std::string_view path) {
    if (draft.is_null()) return;
    // O aviso diz a etapa: a contramedida de uma habilidade se escolhe na 6.
    const auto note = std::ranges::find(notes,path,&Note::path);
    const int number = note != notes.end() ? note->step : stepOf(path);
    go(number);
    if (const auto* group = groupOf(path); group && group->step == number) {
        const auto from = std::string_view(group->path).size()+1;
        std::string row(path.substr(0,path.find('/',from)));
        if (draft.contains(at(row))) choose(std::move(row));
    } else choose(homes[number-1]);
}

std::string CreaturePanel::describe(std::string_view path) const {
    const auto note = std::ranges::find(notes,path,&Note::path);
    const int number = note != notes.end() ? note->step : stepOf(path);
    std::string result = "Etapa "+std::to_string(number)+" · "+steps[std::size_t(number-1)].name;
    if (const auto* group = groupOf(path)) {
        const auto from = std::string_view(group->path).size()+1;
        const std::string row(path.substr(0,path.find('/',from)));
        if (draft.contains(at(row))) result += " · "+title(*group,draft.at(at(row)),std::stoul(row.substr(from)));
    }
    return result;
}

// Análise.

const Json& CreaturePanel::choices(const std::string& path) const {
    static const Json none = Json::array();
    if (const auto exact = options.find(path); exact != options.end()) return *exact;
    std::string general;
    for (std::size_t i = 0; i < path.size(); ++i) {
        general += path[i];
        if (path[i] != '/') continue;
        std::size_t end = i+1;
        while (end < path.size() && std::isdigit(static_cast<unsigned char>(path[end]))) ++end;
        if (end > i+1 && (end == path.size() || path[end] == '/')) {
            general += '*';
            i = end-1;
        }
    }
    const auto found = options.find(general);
    return found == options.end() ? none : *found;
}

std::string CreaturePanel::label(const std::string& path, const Json& value) const {
    for (const auto& row : choices(path)) if (row.at("id") == value) return words(row,"rotulo");
    return value.is_string() ? value.get<std::string>() : value.dump();
}

const CreaturePanel::Lock* CreaturePanel::lock(std::string_view path) const {
    for (const auto& entry : locks) if (inside(path,entry.first)) return &entry;
    return nullptr;
}

bool CreaturePanel::marked(std::string_view path) const {
    return std::ranges::any_of(review,[&](const auto& entry) { return inside(entry,path); }) ||
           std::ranges::any_of(notes,[&](const Note& note) { return note.blocks && inside(note.path,path); });
}

bool CreaturePanel::noted(std::string_view path) const {
    return std::ranges::any_of(notes,[&](const Note& note) { return inside(note.path,path); }) || marked(path);
}

void CreaturePanel::remarks(const std::string& path) const {
    const auto field = bare(path);
    const bool revised = std::ranges::any_of(review,[&](const auto& entry) { return bare(entry) == field; });
    for (const auto& note : notes) if (note.path == field && (note.blocks || revised)) wrapped(warning,note.whole().c_str());
}

void CreaturePanel::gate(const std::string& path) const {
    if (const auto* closed = lock(path)) wrapped(amber,closed->second.c_str());
}

// Campos.

void CreaturePanel::begin(const std::string& path, const char* title) {
    const auto field = bare(path);
    const bool wrong = std::ranges::any_of(review,[&](const auto& entry) { return bare(entry) == field; }) ||
                       std::ranges::any_of(notes,[&](const Note& note) { return note.blocks && note.path == field; });
    ImGui::PushID(path.c_str());
    ImGui::BeginDisabled(lock(path) != nullptr);
    ImGui::AlignTextToFramePadding();
    if (wrong) {
        ImGui::TextColored(warning,"!");
        ImGui::SameLine(0,px(5));
    }
    caption(title);
    ImGui::SameLine(px(142));
    ImGui::SetNextItemWidth(-FLT_MIN);
}

void CreaturePanel::end(const std::string& path, const char* help) {
    ImGui::EndDisabled();
    if (const auto* closed = lock(path)) hint(closed->second.c_str());
    else if (help) hint(help);
    remarks(path);
    ImGui::PopID();
}

void CreaturePanel::text(Json& row, const std::string& path, const char* key, const char* title, const char* hint) {
    const auto field = path+"/"+key;
    begin(field,title);
    inputText("##texto",hint,words(row,key));
    end(field);
}

// O campo tem uma linha; o texto que não cabe nela aparece inteiro embaixo.
void CreaturePanel::paragraph(Json& row, const std::string& path, const char* key, const char* title) {
    const auto field = path+"/"+key;
    begin(field,title);
    const auto& value = words(row,key);
    inputText("##texto","",words(row,key));
    if (ImGui::CalcTextSize(value.c_str()).x > ImGui::GetItemRectSize().x-2*ImGui::GetStyle().FramePadding.x) {
        ImGui::Indent(px(142)-ImGui::GetStyle().WindowPadding.x);
        faint(value.c_str());
        ImGui::Unindent(px(142)-ImGui::GetStyle().WindowPadding.x);
    }
    end(field);
}

void CreaturePanel::number(Json& row, const std::string& path, const char* key, const char* title, const char* format,
                           float speed, const char* help, float high) {
    const auto field = path+"/"+key;
    begin(field,title);
    float value = row.at(key).get<float>();
    ImGui::SetNextItemWidth(std::min(px(170),ImGui::GetContentRegionAvail().x));
    if (ImGui::DragFloat("##numero",&value,speed,0,high,format,ImGuiSliderFlags_AlwaysClamp)) row[key] = rounded(value);
    end(field,help ? help : "Arraste, ou dê dois cliques para digitar.");
}

void CreaturePanel::whole(Json& row, const std::string& path, const char* key, const char* title) {
    const auto field = path+"/"+key;
    begin(field,title);
    int value = row.at(key).get<int>();
    ImGui::SetNextItemWidth(std::min(px(170),ImGui::GetContentRegionAvail().x));
    if (ImGui::InputInt("##inteiro",&value)) row[key] = std::clamp(value,0,1000);
    end(field);
}

void CreaturePanel::toggle(Json& row, const std::string& path, const char* key, const char* title, const char* help) {
    const auto field = path+"/"+key;
    begin(field,title);
    bool value = row.at(key).get<bool>();
    if (ImGui::Checkbox("##sim",&value)) row[key] = value;
    ImGui::SameLine();
    ImGui::TextDisabled(value ? "Sim" : "Não");
    end(field,help);
}

void CreaturePanel::picker(Json& value, const std::string& path, const char* empty, const Json* none, float width) {
    const bool vacant = none && value == *none;
    const auto* closed = lock(path);
    // Só o próprio campo travado mostra o motivo no lugar do valor; numa seção travada ele aparece uma vez, no alto.
    const bool named = closed && closed->first == bare(path);
    const std::string shown = !vacant ? label(path,value) : named ? closed->second : empty;
    if (vacant) ImGui::PushStyleColor(ImGuiCol_Text,named ? amber : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::SetNextItemWidth(width);
    const bool opened = ImGui::BeginCombo("##escolha",shown.c_str(),ImGuiComboFlags_HeightLarge);
    if (vacant) ImGui::PopStyleColor();
    if (!opened) return;
    int index = 0;
    if (none) {
        ImGui::PushID(index++);
        if (option(empty,vacant,{})) value = *none;
        ImGui::PopID();
    }
    const auto& list = choices(path);
    for (const auto& row : list) {
        ImGui::PushID(index++);
        const bool chosen = row.at("id") == value;
        if (option(words(row,"rotulo"),chosen,words(row,"motivo"))) value = row.at("id");
        if (chosen) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    if (list.empty()) ImGui::TextDisabled("Nada para escolher ainda.");
    ImGui::EndCombo();
}

void CreaturePanel::combo(Json& row, const std::string& path, const char* key, const char* title, const char* empty,
                          const Json* none) {
    const auto field = path+"/"+key;
    begin(field,title);
    picker(row.at(key),field,empty,none);
    end(field);
}

void CreaturePanel::many(Json& row, const std::string& path, const char* key, const char* title, const char* empty) {
    const auto field = path+"/"+key;
    begin(field,title);
    auto& chosen = row.at(key);
    std::string shown;
    for (const auto& value : chosen) shown += (shown.empty() ? "" : ", ")+label(field,value);
    const float room = ImGui::GetContentRegionAvail().x-ImGui::GetFrameHeight()-2*ImGui::GetStyle().FramePadding.x;
    const bool overflow = ImGui::CalcTextSize(shown.c_str()).x > room;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (chosen.empty()) ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    const bool opened = ImGui::BeginCombo("##escolhas",chosen.empty() ? empty : shown.c_str(),ImGuiComboFlags_HeightLarge);
    if (chosen.empty()) ImGui::PopStyleColor();
    if (opened) {
        const auto& list = choices(field);
        int index = 0;
        Json changed;
        for (const auto& entry : list) {
            ImGui::PushID(index++);
            if (option(words(entry,"rotulo"),lists(chosen,entry.at("id")),words(entry,"motivo"),true)) changed = entry.at("id");
            ImGui::PopID();
        }
        // O que a ficha cita e não existe mais continua à vista até o autor retirar.
        for (const auto& value : chosen) {
            if (std::ranges::any_of(list,[&](const Json& entry) { return entry.at("id") == value; })) continue;
            ImGui::PushID(index++);
            if (option(value.get<std::string>(),true,"não existe mais",true)) changed = value;
            ImGui::PopID();
        }
        if (!index) ImGui::TextDisabled("Nada para escolher ainda.");
        if (!changed.is_null()) {
            if (const auto found = std::ranges::find(chosen,changed); found != chosen.end()) chosen.erase(found);
            else chosen.push_back(std::move(changed));
        }
        ImGui::EndCombo();
    }
    if (overflow && !opened) {
        ImGui::Indent(px(142)-ImGui::GetStyle().WindowPadding.x);
        faint(shown.c_str());
        ImGui::Unindent(px(142)-ImGui::GetStyle().WindowPadding.x);
    }
    end(field);
}

void CreaturePanel::identifier(Json& row, const std::string& path, Kind kind) {
    const auto field = path+"/id";
    begin(field,"Identificador");
    if (typing != field) typed = words(row,"id");
    ImGui::InputTextWithHint("##id","minúsculas, números e hífen",typed.data(),typed.capacity()+1,
        ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CallbackCharFilter,identifierInput,&typed);
    if (ImGui::IsItemActive()) {
        if (typing != field) refusal.clear();
        typing = field;
    }
    if (ImGui::IsItemDeactivated() && typing == field) {
        typing.clear();
        std::string id = typed.substr(std::min(typed.find_first_not_of('-'),typed.size()),32);
        const std::string before = words(row,"id");
        if (id != before && !id.empty()) {
            if (taken(id,kind,&row)) refusal = field;
            else {
                rename(kind,before,id);
                row["id"] = std::move(id);
            }
        }
    }
    end(field,"Nome curto que os outros campos citam. Mudar aqui muda também onde ele é citado.");
    if (refusal == field) wrapped(warning,"Já existe outro item com este identificador. O anterior foi mantido.");
}

// Itens.

std::string CreaturePanel::title(const Group& group, const Json& row, std::size_t index) const {
    const std::string number = std::string(group.stem)+" "+std::to_string(index+1);
    const auto path = std::string(group.path)+"/"+std::to_string(index);
    if (group.named) {
        const auto& given = words(row,"nome");
        return given.empty() ? number : given;
    }
    if (row.contains("fazer")) {
        const auto &when = row.at("quando"), &what = row.at("fazer");
        if (when == "" && what == "") return number;
        return (when == "" ? "Sem condição" : label(path+"/quando",when))+": "+(what == "" ? "nada escolhido" : label(path+"/fazer",what));
    }
    return row.at("id") == "" ? number : label(path+"/id",row.at("id"));
}

bool CreaturePanel::taken(const std::string& id, Kind kind, const Json* except) const {
    const auto used = [&](const char* path) {
        const auto& list = draft.at(at(path));
        return std::ranges::any_of(list,[&](const Json& row) { return &row != except && row.at("id") == id; });
    };
    switch (kind) {
    // Sentidos e mutações citam partes e estágios no mesmo campo, ao lado de "corpo" e "ambiente".
    case Kind::Part: case Kind::Stage:
        return id == "corpo" || id == "ambiente" || used("/corpo/partes") || used("/corpo/estagios");
    case Kind::Form: return used("/corpo/formas");
    case Kind::Mutation: return used("/corpo/mutacoes");
    case Kind::Skill: return used("/habilidades");
    case Kind::Counter: return id == "vulnerabilidade" || used("/mundo/contramedidas");
    }
    return false;
}

std::string CreaturePanel::freshId(const std::string& name, Kind kind) const {
    std::string stem;
    for (const char c : search::fold(name)) { // Já em minúsculas e sem acento.
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) stem += c;
        else if (!stem.empty() && stem.back() != '-') stem += '-';
    }
    stem.resize(std::min<std::size_t>(stem.size(),28));
    while (stem.ends_with('-')) stem.pop_back();
    if (stem.empty()) stem = "item";
    if (!taken(stem,kind,nullptr)) return stem;
    for (int number = 2;; ++number)
        if (auto id = stem+"-"+std::to_string(number); !taken(id,kind,nullptr)) return id;
}

void CreaturePanel::rename(Kind kind, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    const auto one = [&](Json& value) { if (value == from) value = to; };
    const auto each = [&](Json& list) { for (auto& value : list) one(value); };
    // Citação composta, como "parte:manto" ou "mordida:luz_forte".
    const auto pair = [&](Json& value, const std::string& before, const std::string& after, bool whole) {
        const auto& text = value.get_ref<const std::string&>();
        if (whole ? text == before : text.starts_with(before)) value = after+text.substr(before.size());
    };
    auto &body = draft.at("corpo"), &skills = draft.at("habilidades"), &mind = draft.at("mente"), &world = draft.at("mundo");
    if (kind == Kind::Part || kind == Kind::Stage) {
        const bool limb = kind == Kind::Part;
        for (auto& sense : mind.at("sentidos")) one(sense.at("meio"));
        for (auto& mutation : body.at("mutacoes")) {
            each(mutation.at("retira"));
            each(mutation.at("acrescenta"));
            if (limb) each(mutation.at("partes"));
        }
        if (limb) for (auto& form : body.at("formas")) each(form.at("partes"));
        for (auto& skill : skills) {
            each(skill.at(limb ? "partes" : "estagios"));
            const std::string head = limb ? "parte:" : "estagio:";
            pair(skill.at("execucao").at("opcao"),head+from,head+to,true);
            if (limb && !skill.at("regenera").is_null()) one(skill.at("regenera").at("parte"));
        }
    } else if (kind == Kind::Form) {
        for (auto& mutation : body.at("mutacoes")) one(mutation.at("forma"));
    } else if (kind == Kind::Skill) {
        for (auto& stage : body.at("estagios")) each(stage.at("habilidades"));
        for (auto& mutation : body.at("mutacoes")) each(mutation.at("libera"));
        for (auto& part : body.at("partes")) for (auto& row : part.at("dependem"))
            if (row.at("tipo") == "habilidade") one(row.at("alvo"));
        pair(world.at("vulnerabilidade").at("opcao"),from+":",to+":",false);
        for (auto& counter : world.at("contramedidas")) pair(counter.at("explora"),from+":",to+":",false);
    } else if (kind == Kind::Counter) {
        for (auto& skill : skills) one(skill.at("contramedida").at("opcao"));
    }
}

void CreaturePanel::add(const Group& group) {
    const std::string_view path = group.path;
    const Json note{{"opcao",""},{"nota",""}}, moment{{"condicao",""},{"valor",0}}, none = Json::array();
    Json row;
    // As medidas nascem neutras; toda escolha nasce vazia.
    if (path == "/corpo/partes")
        row = {{"malhas",none},{"ossos",none},{"resistencia",1.0},{"letal",false},{"arranca",false},{"dependem",none}};
    else if (path == "/corpo/estagios")
        row = {{"resistencia",1.0},{"surge",moment},{"termina",moment},{"ambiente",""},{"percebe",""},{"afeta",none},{"habilidades",none}};
    else if (path == "/corpo/formas") row = {{"partes",none}};
    else if (path == "/corpo/mutacoes")
        row = {{"causa",""},{"partes",none},{"perdas",1},{"segundos",0},{"estado",""},{"consome",""},{"quantidade",0},{"agente",""},
               {"transicao",0},{"retira",none},{"acrescenta",none},{"forma",""},{"libera",none}};
    else if (path == "/mente/sentidos")
        row = {{"id",""},{"meio",""},{"alcance",5.0},{"limiar",.1},{"angulo",360.0},{"atravessa",false}};
    else if (path == "/mente/comportamentos") row = {{"quando",""},{"fazer",""},{"ritmo",1.0}};
    else if (path == "/habilidades") {
        row = {{"exclusiva",false},{"tipo",""},{"liberada",true},{"partes",none},{"estagios",none},{"sentido",""},{"pd",0},
               {"alcance",0},{"preparo",0},{"duracao",0},{"recuo",0},{"recarga",0},{"dano",0},{"arco",0},{"regenera",nullptr}};
        for (const auto& answer : answers) row[answer.key] = note;
    } else row = {{"explora",""}};
    if (group.named) {
        row["nome"] = "";
        row["id"] = freshId(std::string(group.stem)+"-"+std::to_string(draft.at(at(group.path)).size()+1),group.kind);
    }
    auto& list = draft.at(at(group.path));
    list.push_back(std::move(row));
    choose(std::string(path)+"/"+std::to_string(list.size()-1));
}

// Lista da esquerda.

Json CreaturePanel::outline(const Area& area) {
    Json action;
    if (area.size.x <= 0) return action;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::Begin("##criatura_lista",nullptr,ui::fixed & ~ImGuiWindowFlags_NoScrollbar);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(amber,"CRIATURA");
    toRight(ui::menuWidth("Trocar"));
    if (ui::menuArrow("Trocar")) ImGui::OpenPopup("##especies");
    const auto species = [&](bool state) {
        if (!shelf.is_object()) return ImGui::TextDisabled("Lendo as espécies...");
        for (const auto& row : shelf.at("itens")) {
            const auto& id = words(row,"id");
            ImGui::PushID(id.c_str());
            const auto& given = words(row,"nome").empty() ? id : words(row,"nome");
            const auto& note = words(row,"estado");
            const bool current = !token.is_null() && id == opened();
            if (ImGui::Selectable("##especie",current) && !current) action = {{"op","open"},{"id",id}};
            const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax(), gap = ImGui::GetStyle().ItemSpacing;
            const float x = low.x+gap.x*.5f, y = low.y+gap.y*.5f;
            const float right = high.x-px(4)-(state ? ImGui::CalcTextSize(note.c_str()).x : 0), end = right-(state ? px(10) : 0);
            clipped({x,y},end,ImGui::GetColorU32(ImGuiCol_Text),given);
            if (x+ImGui::CalcTextSize(given.c_str()).x > end) hint(given.c_str());
            if (state) ImGui::GetWindowDrawList()->AddText({right,y},ImGui::GetColorU32(ImGuiCol_TextDisabled),note.c_str());
            ImGui::PopID();
        }
        if (shelf.at("itens").empty()) ImGui::TextDisabled("Nenhuma espécie ainda.");
    };
    ImGui::SetNextWindowSizeConstraints({px(300),0},{px(300),px(460)});
    if (ImGui::BeginPopup("##especies")) {
        if (ImGui::IsWindowAppearing()) stale = true; // As fichas podem ter mudado fora do editor.
        if (ImGui::MenuItem("Nova criatura...")) naming = true;
        if (!draft.is_null()) {
            if (ImGui::MenuItem(token.is_null() ? "Descartar a criatura nova" : "Descartar alterações",nullptr,false,dirty())) discard();
            if (!dirty()) hint("Não há alterações.");
            if (ImGui::MenuItem("Reabrir do disco",nullptr,false,!token.is_null())) action = {{"op","open"},{"id",opened()}};
            hint(token.is_null() ? "A criatura nova ainda não foi salva." : "Lê de novo a ficha, caso tenha mudado fora do editor.");
        }
        ImGui::Separator();
        species(true);
        if (shelf.is_object()) for (const auto& row : shelf.at("erros")) {
            ImGui::Selectable((words(row,"id")+"  (inválida)").c_str(),false,ImGuiSelectableFlags_Disabled);
            hint(words(row,"message").c_str());
        }
        ImGui::EndPopup();
    }
    if (draft.is_null()) {
        ImGui::Spacing();
        faint("Nenhuma espécie aberta. Escolha uma ou crie outra.");
        ImGui::Spacing();
        species(true);
        ImGui::Spacing();
        if (ImGui::Button("Nova criatura",{-FLT_MIN,0})) naming = true;
        ImGui::End();
        return action;
    }
    const auto& core = draft.at("base");
    const auto& given = words(draft,"nome");
    ImGui::TextWrapped("%s",given.empty() ? opened().c_str() : given.c_str());
    std::string kind = core.at("classe") == "" ? "Sem classe" : label("/base/classe",core.at("classe"));
    kind += "\n"+(core.at("inteligencia").is_null() ? std::string("Sem inteligência") : label("/base/inteligencia",core.at("inteligencia")));
    faint(kind.c_str());
    ImGui::Spacing();
    stepList();
    bool first = true;
    for (const auto& group : groups) if (group.step == step) {
        // A lista do outro tipo de corpo só aparece se ainda guarda algo.
        const auto& type = draft.at("corpo").at("tipo");
        const bool foreign = (group.kind == Kind::Stage && type == "corpo") || (group.path == std::string_view("/corpo/partes") && type == "manifestacao");
        if (foreign && draft.at(at(group.path)).empty()) continue;
        if (std::exchange(first,false) && step != 5) {
            ImGui::Separator();
            const bool open = item == homes[step-1];
            if (ImGui::Selectable(step == 2 ? "Corpo e modelo" : step == 4 ? "Memória e rotina" : "Mundo",open)) choose(homes[step-1]);
        }
        groupList(group);
    }
    ImGui::Spacing();
    ImGui::Separator();
    faint("As etapas abrem em qualquer ordem.");
    const float line = ImGui::GetTextLineHeight();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    tick(*ImGui::GetWindowDrawList(),{from.x+px(5),from.y+line*.5f},px(10),ImGui::GetColorU32(good));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+px(16));
    ImGui::TextDisabled("completa");
    ImGui::SameLine(0,px(12));
    ImGui::TextColored(amber,"!");
    ImGui::SameLine(0,px(5));
    ImGui::TextDisabled("falta revisar");
    ImGui::End();
    return action;
}

void CreaturePanel::stepList() {
    auto& list = *ImGui::GetWindowDrawList();
    const float height = ImGui::GetFrameHeight();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{ImGui::GetStyle().ItemSpacing.x,px(2)});
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign,{0,.5f});
    for (int i = 0; i < int(steps.size()); ++i) {
        const auto& entry = steps[std::size_t(i)];
        if (ImGui::Selectable((std::to_string(i+1)+". "+entry.name).c_str(),step == i+1,0,{0,height})) go(i+1);
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const ImVec2 middle{high.x-px(12),(low.y+high.y)*.5f};
        if (entry.state == "completa") {
            tick(list,middle,px(11),ImGui::GetColorU32(good));
            hint("Completa");
        } else if (entry.state == "revisar") {
            const auto size = ImGui::CalcTextSize("!");
            list.AddText({middle.x-size.x*.5f,middle.y-size.y*.5f},ImGui::GetColorU32(amber),"!");
            hint("Falta algo ou há uma escolha a revisar");
        } else hint("Vazia");
    }
    ImGui::PopStyleVar(2);
}

void CreaturePanel::groupList(const Group& group) {
    auto& rows = draft.at(at(group.path));
    ImGui::PushID(group.path);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(amber,"%s",group.title);
    const auto* closed = lock(group.path);
    toRight(ui::buttonWidth(group.fresh));
    ImGui::BeginDisabled(closed);
    const bool create = ImGui::Button(group.fresh);
    ImGui::EndDisabled();
    hint(closed ? closed->second.c_str() : group.help);
    remarks(group.path);
    Move move = Move::None;
    std::size_t moved = 0;
    const float side = px(20), height = ImGui::GetFrameHeight();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto path = std::string(group.path)+"/"+std::to_string(i);
        const bool chosen = item == path;
        ImGui::PushID(int(i));
        const auto name = title(group,rows[i],i);
        if (ImGui::Selectable("##item",chosen,ImGuiSelectableFlags_AllowOverlap,{0,height})) choose(path);
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const float gap = ImGui::GetStyle().ItemSpacing.x*.5f, right = high.x-gap-(chosen ? 3*side+px(8) : 0);
        const bool wrong = marked(path);
        float x = low.x+gap;
        const float y = low.y+(high.y-low.y-ImGui::GetTextLineHeight())*.5f;
        if (wrong) {
            ImGui::GetWindowDrawList()->AddText({x,y},ImGui::GetColorU32(warning),"!");
            x += px(10);
        }
        clipped({x,y},right,ImGui::GetColorU32(chosen ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text)),name);
        if (x+ImGui::CalcTextSize(name.c_str()).x > right) hint(name.c_str());
        if (chosen) {
            if (std::exchange(reveal,false)) ImGui::SetScrollHereY();
            const ImVec2 next = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos({right+px(4),low.y+(high.y-low.y-side)*.5f});
            ImGui::BeginDisabled(closed);
            if (const auto wanted = moves(i,rows.size(),side); wanted != Move::None) {
                move = wanted;
                moved = i;
            }
            ImGui::EndDisabled();
            ImGui::SetCursorScreenPos(next);
        }
        ImGui::PopID();
    }
    if (rows.empty()) faint(group.help);
    ImGui::PopID();
    if (create) add(group);
    else if (move != Move::None) {
        refusal.clear();
        const int place = apply(rows,moved,move);
        if (place >= 0) choose(std::string(group.path)+"/"+std::to_string(place));
        else if (rows.empty()) choose(homes[step-1]);
        else choose(std::string(group.path)+"/"+std::to_string(std::min(moved,rows.size()-1)));
    }
}

void CreaturePanel::dialogs(Json& action) {
    constexpr const char* window = "Nova criatura";
    if (std::exchange(naming,false)) {
        name.clear();
        ImGui::OpenPopup(window);
    }
    const auto& screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x*.5f,screen.y*.5f},ImGuiCond_Always,{.5f,.5f});
    if (!ImGui::BeginPopupModal(window,nullptr,ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
    ImGui::TextUnformatted("A espécie nasce vazia, com um identificador tirado do nome.");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = inputText("##nome","Nome da espécie",name,px(380),ImGuiInputTextFlags_EnterReturnsTrue);
    const bool usable = name.find_first_not_of(' ') != name.npos;
    ImGui::Spacing();
    if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    ImGui::BeginDisabled(!usable);
    if ((ImGui::Button("Criar") || enter) && usable) {
        action = {{"op","new"},{"nome",name}};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::EndPopup();
}

// Campos da direita.

Json CreaturePanel::inspector(const Area& area) {
    Json action;
    if (area.size.x <= 0) return action;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::Begin("##criatura_ficha",nullptr,ui::fixed & ~ImGuiWindowFlags_NoScrollbar);
    if (draft.is_null()) {
        faint("Os campos da espécie aparecem aqui.");
        ImGui::End();
        return action;
    }
    // Mudar de item não pode levar o campo em edição para o item novo.
    const std::string path = item;
    ImGui::PushID(path.c_str());
    std::string head = "ETAPA "+std::to_string(step)+" · "+steps[std::size_t(step-1)].name;
    for (std::size_t i = head.find(" · "); i < head.size(); ++i) head[i] = char(std::toupper(static_cast<unsigned char>(head[i])));
    ImGui::TextColored(amber,"%s",head.c_str());
    const auto* group = groupOf(path);
    gate(group ? group->path : path);
    if (group) {
        const auto index = std::stoul(path.substr(std::string_view(group->path).size()+1));
        auto& row = draft.at(at(path));
        ImGui::TextWrapped("%s",title(*group,row,index).c_str());
        remarks(path);
        ImGui::Spacing();
        const std::string_view list = group->path;
        if (list == "/corpo/partes") part(row,path);
        else if (list == "/corpo/estagios") stage(row,path);
        else if (list == "/corpo/formas") form(row,path);
        else if (list == "/corpo/mutacoes") mutation(row,path);
        else if (list == "/mente/sentidos") sense(row,path);
        else if (list == "/mente/comportamentos") behaviour(row,path);
        else if (list == "/habilidades") skill(row,path);
        else counter(row,path);
    } else {
        ImGui::Spacing();
        switch (step) {
        case 1: base(); break;
        case 2: body(action); break;
        case 3: movement(action); break;
        case 4: mind(); break;
        case 5: faint("Escolha uma habilidade na lista ou crie uma. A mecânica exclusiva vem primeiro: é a decisão que o "
                      "jogador só precisa tomar diante desta espécie."); break;
        case 6: world(); break;
        default: test(action); break;
        }
    }
    ImGui::PopID();
    footer();
    ImGui::End();
    return action;
}

void CreaturePanel::footer() {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const auto button = [&](int number, bool forward) {
        const std::string text = std::to_string(number)+". "+steps[std::size_t(number-1)].name;
        const auto& style = ImGui::GetStyle();
        const float mark = px(14), width = ImGui::CalcTextSize(text.c_str()).x+2*style.FramePadding.x+mark;
        ImGui::PushID(number);
        const bool pressed = ImGui::Button("##etapa",{width,0});
        ImGui::PopID();
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        auto& list = *ImGui::GetWindowDrawList();
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        const float r = px(4), y = (low.y+high.y)*.5f, x = forward ? high.x-style.FramePadding.x-r : low.x+style.FramePadding.x+r;
        const float s = forward ? 1.f : -1.f;
        const ImVec2 top{x-s*r*.6f,y-r}, bottom{x-s*r*.6f,y+r}, tip{x+s*r*.8f,y};
        forward ? list.AddTriangleFilled(top,tip,bottom,ink) : list.AddTriangleFilled(top,bottom,tip,ink);
        list.AddText({low.x+style.FramePadding.x+(forward ? 0 : mark),low.y+style.FramePadding.y},ink,text.c_str());
        return pressed;
    };
    int next = 0;
    if (step > 1 && button(step-1,false)) next = step-1;
    if (step > 1 && step < 7) ImGui::SameLine();
    if (step < 7 && button(step+1,true)) next = step+1;
    if (step < 7) {
        constexpr const char* text = "Soltar na sala de teste";
        const float width = ui::buttonWidth(text);
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x >= width) toRight(width);
        else ImGui::NewLine();
        ImGui::PushStyleColor(ImGuiCol_Button,ImGui::GetStyleColorVec4(ImGuiCol_Header));
        if (ImGui::Button(text)) {
            release();
            next = 7;
        }
        ImGui::PopStyleColor();
        hint("Põe a criatura desta ficha para viver na etapa 7, com as regras do jogo.");
    }
    if (next) go(next);
}

void CreaturePanel::base() {
    text(draft,"","nome","Nome");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Identificador");
    ImGui::SameLine(px(142));
    ImGui::TextDisabled("%s",opened().c_str());
    hint("Nome do arquivo da espécie. Vem do primeiro nome e não muda.");
    auto& core = draft.at("base");
    const std::string path = "/base";
    combo(core,path,"classe","Classe");
    many(core,path,"secundarias","Secundárias");
    combo(core,path,"inteligencia","Inteligência","Escolher",&unset);

    // Dado que só certas classes pedem: quem cria e quem retira é o autor.
    const auto extra = [&](const char* key, const char* name, const char* create, Json fresh) {
        auto& value = core.at(key);
        const auto field = path+"/"+key;
        const bool present = !value.is_null();
        if (!present && !noted(field)) return false;
        ImGui::PushID(key);
        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(amber,"%s",name);
        toRight(ui::buttonWidth(present ? "Remover" : create));
        if (ImGui::Button(present ? "Remover" : create)) value = present ? Json() : std::move(fresh);
        for (const auto& note : notes) if (note.path == field) faint(note.whole().c_str());
        ImGui::PopID();
        return !value.is_null();
    };
    if (extra("vinculo","Vínculo com o hospedeiro","Definir vínculo",{{"aceitos",""},{"efeito",""},{"morre_junto",false}}))
        toggle(core.at("vinculo"),"/base/vinculo","morre_junto","Morre junto","A criatura morre quando o hospedeiro morre.");
    if (!sheet()) return;
    paragraph(core,path,"origem","Origem");
    if (!core.at("vinculo").is_null()) {
        paragraph(core.at("vinculo"),"/base/vinculo","aceitos","Hospedeiros");
        paragraph(core.at("vinculo"),"/base/vinculo","efeito","Efeito");
    }
    if (extra("influencia","Influência sobre a mente","Definir influência",{{"alvo",""},{"efeito",""},{"segundos",0}})) {
        auto& row = core.at("influencia");
        paragraph(row,"/base/influencia","alvo","Quem é afetado");
        paragraph(row,"/base/influencia","efeito","Como");
        number(row,"/base/influencia","segundos","Por quanto tempo","%.1f s",.5f);
    }
    if (extra("local","Condições do local","Definir condições",{{"condicoes",""}}))
        paragraph(core.at("local"),"/base/local","condicoes","Condições");
    if (extra("transito","Passagem entre realidades","Definir passagem",{{"entrada",""},{"saida",""}})) {
        paragraph(core.at("transito"),"/base/transito","entrada","Entrada");
        paragraph(core.at("transito"),"/base/transito","saida","Saída");
    }
}

void CreaturePanel::resource(Json& row, const std::string& path, const char* key, const char* title, const char* target,
                             Json& action) {
    const auto field = path+"/"+key;
    auto& value = words(row,key);
    begin(field,title);
    ImGui::TextDisabled("%s",value.empty() ? "Nenhum arquivo" : shorten(value).c_str());
    if (!value.empty()) hint(value.c_str());
    ImGui::SetCursorPosX(px(142));
    if (ImGui::Button(value.empty() ? "Importar..." : "Trocar...")) action = {{"op","pick"},{"alvo",target}};
    if (!value.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Remover")) value.clear();
    }
    end(field);
}

void CreaturePanel::body(Json& action) {
    auto &body = draft.at("corpo"), &model = body.at("modelo");
    const std::string path = "/corpo", shape = "/corpo/modelo";
    combo(body,path,"tipo","Corpo");
    number(body,path,"vida","Vida","%.2f",.01f,"Dano geral que mata a criatura.");
    if (ui::section("Modelo")) {
        resource(model,shape,"recurso","Arquivo","modelo",action);
        number(model,shape,"escala","Escala","%.3f",.005f);
        toggle(model,shape,"eixo_z_para_cima","Eixo Z para cima","Marque se o modelo aparece deitado.");
        number(model,shape,"altura","Altura","%.3f m",.002f,"Espaço que o corpo ocupa ao andar. O cilindro aparece sobre o modelo.");
        number(model,shape,"raio","Raio","%.3f m",.002f,"Espaço que o corpo ocupa ao andar. O cilindro aparece sobre o modelo.");
    }
}

void CreaturePanel::part(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Part);
    many(row,path,"malhas","Malhas");
    many(row,path,"ossos","Ossos","Nenhum");
    if (view.ready()) {
        ImGui::SetCursorPosX(px(142));
        if (ImGui::Button(marking ? "Parar de marcar" : "Marcar no modelo")) {
            marking = !marking;
            modelView = true;
            said.clear();
        }
    }
    number(row,path,"resistencia","Resistência","%.2f",.01f,"Dano que destrói a parte.");
    toggle(row,path,"letal","Letal","Destruir esta parte mata a criatura.");
    toggle(row,path,"arranca","Pode ser arrancada");
    if (ui::section("Se a parte for perdida")) {
        auto& depend = row.at("dependem");
        const auto closed = lock(path) != nullptr;
        Move move = Move::None;
        std::size_t moved = 0;
        for (std::size_t i = 0; i < depend.size(); ++i) {
            auto& line = depend[i];
            const auto field = path+"/dependem/"+std::to_string(i);
            ImGui::PushID(int(i));
            begin(field+"/tipo","O que depende");
            const float side = px(20);
            picker(line.at("tipo"),field+"/tipo","Escolher",&blank,-3*side-px(14));
            ImGui::SameLine();
            if (const auto wanted = moves(i,depend.size(),side); wanted != Move::None) {
                move = wanted;
                moved = i;
            }
            end(field+"/tipo");
            combo(line,field,"alvo","Qual");
            combo(line,field,"efeito","Sem a parte");
            if (line.at("efeito") != "para" || marked(field+"/fator"))
                number(line,field,"fator","Sobra","%.2f",.005f,"Fração que continua funcionando: 0,5 é metade.",1);
            ImGui::PopID();
            ImGui::Separator();
        }
        if (depend.empty()) faint("Nada depende desta parte.");
        ImGui::BeginDisabled(closed);
        if (ImGui::Button("+ Dependência")) depend.push_back({{"tipo",""},{"alvo",""},{"efeito",""},{"fator",.5}});
        ImGui::EndDisabled();
        if (move != Move::None) apply(depend,moved,move);
        ImGui::Spacing();
        faint(loss(row,std::stoul(path.substr(path.rfind('/')+1))).c_str());
    }
}

std::string CreaturePanel::loss(const Json& row, std::size_t index) const {
    std::string result;
    const auto line = [&](const std::string& text) { result += (result.empty() ? "" : "\n")+text; };
    if (row.at("letal") == true) line("Perder esta parte mata a criatura.");
    // Efeito padrão quando a perda não está declarada em dependem.
    const auto declared = [&](const char* kind, const Json& target) {
        for (const auto& need : row.at("dependem"))
            if (need.at("tipo") == kind && need.at("alvo") == target) return true;
        return false;
    };
    for (std::size_t i = 0; i < row.at("dependem").size(); ++i) {
        const auto& need = row.at("dependem")[i];
        if (need.at("alvo") == "" || need.at("efeito") == "") continue;
        const auto path = "/corpo/partes/"+std::to_string(index)+"/dependem/"+std::to_string(i)+"/alvo";
        line(label(path,need.at("alvo"))+(need.at("efeito") == "para" ? ": para de funcionar." :
             ": cai para "+percent(need.at("fator").get<double>())+"."));
    }
    for (const auto& sense : draft.at("mente").at("sentidos"))
        if (sense.at("meio") == row.at("id") && !declared("sentido",sense.at("id")))
            line(label("/mente/sentidos/*/id",sense.at("id"))+" parte desta parte: para de funcionar.");
    bool returns = false;
    for (std::size_t i = 0; i < draft.at("habilidades").size(); ++i) {
        const auto& skill = draft.at("habilidades")[i];
        const auto name = words(skill,"nome").empty() ? "Habilidade "+std::to_string(i+1) : words(skill,"nome");
        if (lists(skill.at("partes"),row.at("id")))
            line(declared("habilidade",skill.at("id")) ? name+" usa esta parte." :
                 name+" usa esta parte: para quando nenhuma das suas partes restar.");
        const auto& regrowth = skill.at("regenera");
        if (regrowth.is_null() || regrowth.at("parte") != row.at("id")) continue;
        returns = true;
        line("Volta a crescer em "+decimal(regrowth.at("segundos").get<double>())+" s, com "+name+", e gasta "+
             percent(regrowth.at("vida").get<double>())+" da vida.");
    }
    if (!returns) line("Não volta a crescer.");
    return result;
}

void CreaturePanel::timing(Json& row, const std::string& path, const char* key, const char* title) {
    const auto field = path+"/"+key;
    auto& moment = row.at(key);
    combo(moment,field,"condicao",title);
    const auto& when = words(moment,"condicao");
    if ((when.empty() || when == "sempre" || when == "nunca") && !marked(field+"/valor")) return;
    const bool time = when == "tempo" || when == "silencio", near = when == "presenca";
    number(moment,field,"valor",time ? "Segundos" : near ? "Distância" : when == "ferida" ? "Ferimento" : "Intensidade",time ? "%.1f s" : near ? "%.1f m" : "%.2f",
           time || near ? .1f : .01f);
}

void CreaturePanel::stage(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Stage);
    timing(row,path,"surge","Surge");
    timing(row,path,"termina","Termina");
    number(row,path,"resistencia","Resistência","%.2f",.01f,"Dano que interrompe o estágio.");
    many(row,path,"afeta","O que fere","Nada");
    many(row,path,"habilidades","Habilidades");
    if (!sheet()) return;
    paragraph(row,path,"ambiente","No ambiente");
    paragraph(row,path,"percebe","O jogador percebe");
}

void CreaturePanel::form(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Form);
    many(row,path,"partes","Partes");
    faint("Só as partes escolhidas aparecem e funcionam nesta forma.");
}

void CreaturePanel::mutation(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Mutation);
    combo(row,path,"causa","Causa");
    const auto& cause = words(row,"causa");
    // Um campo de outra causa só aparece se guarda algo que impede a publicação.
    const auto shown = [&](bool own, const char* key) { return own || marked(path+"/"+key); };
    if (shown(cause == "perda","partes")) many(row,path,"partes","Partes perdidas","Qualquer uma");
    if (shown(cause == "perda","perdas")) whole(row,path,"perdas","Perdas");
    if (shown(cause == "alimentacao","consome")) text(row,path,"consome","Consome");
    if (shown(cause == "alimentacao","quantidade")) number(row,path,"quantidade","Quantidade","%.2f",.05f);
    if (shown(cause == "exposicao","agente")) combo(row,path,"agente","Exposta a");
    if (shown(cause == "tempo" || cause == "exposicao","segundos")) number(row,path,"segundos","Por quanto tempo","%.1f s",.5f);
    if (shown(cause == "tempo","estado")) combo(row,path,"estado","Enquanto está");
    if (ui::section("O que muda")) {
        number(row,path,"transicao","Transição","%.1f s",.1f,"Tempo que a mudança leva.");
        many(row,path,"retira","Perde","Nada");
        many(row,path,"acrescenta","Ganha","Nada");
        combo(row,path,"forma","Nova forma","Nenhuma");
        many(row,path,"libera","Libera");
    }
}

void CreaturePanel::movement(Json& action) {
    auto& moving = draft.at("movimento");
    const std::string path = "/movimento", gaits = path+"/deslocamentos";
    auto& owned = moving.at("deslocamentos");
    for (const auto& row : choices(gaits)) {
        const auto& id = words(row,"id");
        const auto field = gaits+"/"+id;
        const auto& name = words(row,"rotulo");
        begin(field,name.c_str());
        bool has = owned.contains(id);
        const bool changed = ImGui::Checkbox("##tem",&has);
        ImGui::SameLine();
        ImGui::TextDisabled(has ? "Sim" : "Não");
        end(field);
        if (changed) {
            if (!has) owned.erase(id);
            else {
                owned[id] = {{"velocidade",1.0}};
                if (id == "fresta") owned[id]["folga"] = .01;
            }
        }
        if (!owned.contains(id)) continue;
        number(owned.at(id),field,"velocidade","Velocidade","%.2f m/s",.01f);
        if (owned.at(id).contains("folga"))
            number(owned.at(id),field,"folga","Folga","%.3f m",.001f,"Menor abertura por onde a criatura passa.");
    }
    remarks(gaits);
    if (!ui::section("Animações")) return;
    resource(moving,path,"animacoes","Arquivo","animacoes",action);
    if (words(moving,"animacoes").empty()) faint("Sem arquivo próprio, valem as animações do modelo.");
    gate("/movimento/clipes");
    auto& clips = moving.at("clipes");
    const float side = ImGui::GetFrameHeight();
    for (const auto& row : clipRows) {
        const auto field = path+"/clipes/"+row.key;
        begin(field,row.label);
        picker(clips.at(row.key),field,"Nenhum",&blank,-side-px(4));
        ImGui::SameLine(0,px(4));
        const auto& chosen = words(clips,row.key);
        const bool playing = !chosen.empty() && chosen == clip;
        ImGui::BeginDisabled(chosen.empty() || !view.ready());
        if (ImGui::Button("##tocar",{side,side})) clip = playing ? std::string{} : chosen;
        const ImVec2 low = ImGui::GetItemRectMin();
        const float r = side*.2f;
        const ImVec2 middle{low.x+side*.5f,low.y+side*.5f};
        const ImU32 ink = ImGui::GetColorU32(playing ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        auto& list = *ImGui::GetWindowDrawList();
        if (playing) list.AddRectFilled({middle.x-r,middle.y-r},{middle.x+r,middle.y+r},ink);
        else list.AddTriangleFilled({middle.x-r*.8f,middle.y-r*1.2f},{middle.x+r*1.2f,middle.y},{middle.x-r*.8f,middle.y+r*1.2f},ink);
        ImGui::EndDisabled();
        hint(chosen.empty() ? "Escolha um clipe para tocar." : playing ? "Parar" : "Tocar no modelo");
        end(field,row.help);
    }
    number(moving,path,"passada","Passada","%.2f m",.01f,"Distância percorrida a cada ciclo de Andar.");
}

void CreaturePanel::mind() {
    auto& mind = draft.at("mente");
    auto& memory = mind.at("memoria");
    const std::string path = "/mente/memoria";
    many(memory,path,"guarda","Memória","Nada");
    number(memory,path,"segundos","Lembra por","%.1f s",.1f);
    if (!ui::section("Rotina")) return;
    auto& routine = mind.at("rotina");
    Move move = Move::None;
    std::size_t moved = 0;
    for (std::size_t i = 0; i < routine.size(); ++i) {
        const auto field = "/mente/rotina/"+std::to_string(i);
        ImGui::PushID(int(i));
        begin(field+"/acao",(std::to_string(i+1)+". Ação").c_str());
        const float side = px(20);
        picker(routine[i].at("acao"),field+"/acao","Escolher",&blank,-3*side-px(14));
        ImGui::SameLine();
        if (const auto wanted = moves(i,routine.size(),side); wanted != Move::None) {
            move = wanted;
            moved = i;
        }
        end(field+"/acao");
        number(routine[i],field,"segundos","Duração","%.1f s",.1f);
        ImGui::PopID();
    }
    if (routine.empty()) faint("Sem rotina, a criatura fica parada até perceber algo.");
    if (ImGui::Button("+ Ação")) routine.push_back({{"acao",""},{"segundos",5.0}});
    if (move != Move::None) apply(routine,moved,move);
}

void CreaturePanel::sense(Json& row, const std::string& path) {
    combo(row,path,"id","Sentido");
    combo(row,path,"meio","Parte de");
    number(row,path,"alcance","Alcance","%.1f m",.05f);
    number(row,path,"limiar","Limiar","%.2f",.005f,"Menor estímulo que a criatura percebe. Quanto maior, menos ela nota.");
    number(row,path,"angulo","Ângulo","%.0f graus",1,"360 percebe em toda a volta.",360);
    toggle(row,path,"atravessa","Atravessa paredes");
}

void CreaturePanel::behaviour(Json& row, const std::string& path) {
    combo(row,path,"quando","Quando");
    combo(row,path,"fazer","Fazer");
    number(row,path,"ritmo","Ritmo","%.2f",.01f,"Multiplica a velocidade enquanto o comportamento vale.");
    ImGui::Spacing();
    faint("Os comportamentos valem na ordem da lista: o primeiro que servir é o escolhido.");
}

void CreaturePanel::skill(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Skill);
    toggle(row,path,"exclusiva","Mecânica exclusiva","A decisão que o jogador só precisa tomar diante desta espécie.");
    combo(row,path,"tipo","Tipo");
    toggle(row,path,"liberada","Já liberada","Sem marcar, só funciona depois de uma mutação que a libere.");
    const auto& kind = draft.at("corpo").at("tipo");
    if (kind != "manifestacao" || !row.at("partes").empty()) many(row,path,"partes","Partes");
    if (kind != "corpo" || !row.at("estagios").empty()) many(row,path,"estagios","Estágios","Nenhum");
    combo(row,path,"sentido","Sentido","Nenhum");
    if (ui::section("Como funciona")) for (const auto& answer : answers)
        combo(row.at(answer.key),path+"/"+answer.key,"opcao",answer.label);

    const auto& type = words(row,"tipo");
    auto& regrowth = row.at("regenera");
    if (const auto field = path+"/regenera"; (type == "regeneracao" || !regrowth.is_null()) && ui::section("Regeneração")) {
        remarks(field);
        if (regrowth.is_null()) {
            if (ImGui::Button("Definir o que volta a crescer")) regrowth = {{"parte",""},{"segundos",60.0},{"vida",0.0}};
        } else {
            combo(regrowth,field,"parte","Parte que volta");
            number(regrowth,field,"segundos","Em quanto tempo","%.1f s",.5f);
            number(regrowth,field,"vida","Vida gasta","%.2f",.005f);
            if (ImGui::Button("Remover")) regrowth = nullptr;
        }
    }
    if (ui::section(type == "ataque" ? "Ataque###medidas" : "Medidas###medidas",type == "ataque")) {
        combo(row,path,"pd","Dano ao cenário","",nullptr);
        number(row,path,"dano","Dano","%.2f",.01f);
        number(row,path,"alcance","Alcance","%.2f m",.01f);
        number(row,path,"arco","Arco","%.2f m",.01f,"Altura do salto durante o golpe.");
        number(row,path,"preparo","Preparo","%.2f s",.01f,"Tempo do aviso antes do golpe.");
        number(row,path,"duracao","Duração","%.2f s",.01f);
        number(row,path,"recuo","Recuo","%.2f s",.01f,"Tempo exposta depois do golpe.");
        number(row,path,"recarga","Recarga","%.1f s",.05f);
    }
    if (!row.at("partes").empty() && ui::section("Se a parte for perdida")) {
        const auto& parts = draft.at("corpo").at("partes");
        for (std::size_t i = 0; i < parts.size(); ++i) if (lists(row.at("partes"),parts[i].at("id"))) {
            ImGui::PushID(int(i));
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(title(groups[0],parts[i],i).c_str());
            toRight(ui::buttonWidth("Abrir a parte"));
            const bool open = ImGui::Button("Abrir a parte");
            ImGui::PopID();
            if (open) {
                go(2);
                choose("/corpo/partes/"+std::to_string(i));
                return;
            }
            faint(loss(parts[i],i).c_str());
        }
    }
    if (sheet()) for (const auto& answer : answers) paragraph(row.at(answer.key),path+"/"+answer.key,"nota",answer.label);
}

void CreaturePanel::world() {
    auto& world = draft.at("mundo");
    const std::string path = "/mundo";
    combo(world.at("vulnerabilidade"),path+"/vulnerabilidade","opcao","Vulnerabilidade");
    if (auto& skills = draft.at("habilidades"); !skills.empty() && ui::section("Contramedida de cada habilidade")) {
        if (world.at("contramedidas").empty()) faint("Crie uma contramedida na lista para poder escolhê-la aqui.");
        for (std::size_t i = 0; i < skills.size(); ++i)
            combo(skills[i].at("contramedida"),"/habilidades/"+std::to_string(i)+"/contramedida","opcao",
                  title(groups[6],skills[i],i).c_str());
    }
    if (!sheet()) return;
    paragraph(world,path,"ecologia","Ecologia");
    paragraph(world.at("vulnerabilidade"),path+"/vulnerabilidade","nota","Vulnerabilidade");
    paragraph(world,path,"assinatura","Vestígios");
    paragraph(world,path,"consequencia","Consequência");
}

void CreaturePanel::counter(Json& row, const std::string& path) {
    text(row,path,"nome","Nome");
    identifier(row,path,Kind::Counter);
    combo(row,path,"explora","Explora");
    ImGui::Spacing();
    faint("Depois de criada, a contramedida pode ser escolhida em cada habilidade cuja limitação ela explora.");
}

// Sala de teste.

void CreaturePanel::hush() { audio.reset(); }

void CreaturePanel::release() {
    unable.clear();
    hush();
    try {
        lab = std::make_unique<CreatureLab>(draft);
        released = draft;
        outdated = false;
    } catch (const std::runtime_error& error) {
        lab.reset();
        unable = error.what();
    }
}

void CreaturePanel::compare() {
    unable.clear();
    if (lab) outdated = !sameSheet(draft,released);
    if (proven.is_null() || sameSheet(draft,proven)) return;
    if (std::exchange(proof,nullptr)) proofNews = "A ficha mudou durante a prova. Prove de novo.";
    findings.clear();
    proven = nullptr;
}

void CreaturePanel::prove() {
    unable.clear();
    findings.clear();
    proofNews.clear();
    try {
        proof = std::make_unique<CoherenceProof>(draft);
        proven = draft;
        provenDigest = digest;
    } catch (const std::runtime_error& error) {
        unable = error.what();
    }
}

void CreaturePanel::concludeProof() {
    const auto done = std::move(proof);
    // Um campo ainda em edição já mudou a ficha, antes de virar um passo do histórico.
    if (!sameSheet(draft,proven)) return compare();
    Json results = Json::object();
    for (const auto& result : done->results()) {
        findings[idOf(result.sense)] = result.detail;
        if (result.outcome != CoherenceProof::Outcome::Unheard) results[idOf(result.sense)] = idOf(result.outcome);
    }
    if (results.empty()) proofNews = "Nenhum sentido recebeu estímulo no roteiro. Nada foi gravado.";
    else draft["teste"] = {{"digest",provenDigest},{"provas",std::move(results)}};
}

void CreaturePanel::obstacle() {
    const auto end = unable.find(": ");
    const std::string path = unable.starts_with('/') && end != unable.npos ? unable.substr(0,end) : std::string{};
    wrapped(warning,"A ficha ainda não pode ser simulada.");
    ImGui::TextWrapped("%s",path.empty() ? unable.c_str() : (describe(path)+": "+unable.substr(end+2)).c_str());
    if (!path.empty() && ImGui::Button("Ir para o campo")) select(path);
}

void CreaturePanel::labNow() {
    if (!ui::section("Agora")) return;
    const auto& c = lab->creature();
    const auto& now = c.decision();
    const auto source = [&](int presence) -> std::string {
        if (presence < 0) return "um ruído";
        if (presence == CreatureLab::visitor) return "o visitante";
        for (const auto& morsel : lab->morsels()) if (morsel.id == presence) return morsel.food;
        return "alimento";
    };
    const auto row = [](const char* name) {
        ImGui::TextDisabled("%s",name);
        ImGui::SameLine(px(142));
    };
    row("Decidiu");
    ImGui::TextColored(amber,"%s",venn::label(now));
    row("Por quê");
    ImGui::TextWrapped("%s",reason(now).c_str());
    row("Fazendo");
    ImGui::Text("%s, a %s m/s",clipRows[std::size_t(c.pose())].label,tenth(c.speed()).c_str());
    // Duas linhas por lista: sem isso, os botões abaixo saltam a cada som ou visita.
    const auto close = [](float top) {
        const float left = top+2*ImGui::GetTextLineHeightWithSpacing()-ImGui::GetCursorPosY()-ImGui::GetStyle().ItemSpacing.y;
        if (left > 0) ImGui::Dummy({0,left});
        ImGui::EndGroup();
    };
    row("Percebe");
    ImGui::BeginGroup();
    float top = ImGui::GetCursorPosY();
    for (const auto& p : c.percepts())
        ImGui::TextWrapped("%s: %s, força %s, a %s m%s",venn::label(p.sense),source(p.presence).c_str(),hundredth(p.strength).c_str(),
                           tenth(p.distance).c_str(),p.threat ? ", ameaça" : "");
    if (c.percepts().empty()) ImGui::TextDisabled("Nada");
    close(top);
    row("Lembra");
    ImGui::BeginGroup();
    top = ImGui::GetCursorPosY();
    for (const auto& m : c.memory()) {
        const auto what = label("/mente/memoria/guarda",idOf(m.keep));
        if (m.keep == Species::Keep::Place) ImGui::TextWrapped("%s",what.c_str());
        else ImGui::TextWrapped("%s: %s por %s, esquece em %s s",what.c_str(),source(m.presence).c_str(),venn::label(m.sense),tenth(m.left).c_str());
    }
    if (c.memory().empty()) ImGui::TextDisabled("Nada");
    close(top);
}

void CreaturePanel::labBody() {
    if (!ui::section("Corpo")) return;
    const auto& c = lab->creature();
    const auto& species = lab->species();
    const auto& wounds = c.wounds();
    const auto named = [](const auto& item) { return (item.name.empty() ? item.id : item.name).c_str(); };
    const auto inner = lab->inner();
    const auto bar = [](float share, float width, const std::string& text) {
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram,{.35f,.46f,.44f,1});
        ImGui::ProgressBar(std::clamp(share,0.f,1.f),{width,0},text.c_str());
        ImGui::PopStyleColor();
    };
    const auto name = [](const char* text) {
        caption(text);
        ImGui::SameLine(px(142));
    };
    name("Vida");
    bar(species.life > 0 ? wounds.life()/species.life : 0,-FLT_MIN,
        c.alive() ? hundredth(std::max(0.f,wounds.life()))+" de "+hundredth(species.life) : "morta");
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float buttons = ui::buttonWidth("Ferir")+std::max(ui::buttonWidth("Arrancar"),ui::buttonWidth("Destruir"))+2*gap;
    if (!species.bodiless) for (std::size_t i = 0; i < species.parts.size(); ++i) {
        const auto& part = species.parts[i];
        const int index = int(i);
        ImGui::PushID(index);
        name(named(part));
        const float left = std::max(0.f,part.resistance-wounds.wound(index)), back = c.regrowth(index);
        bar(wounds.lost(index) ? std::max(0.f,back) : part.resistance > 0 ? left/part.resistance : 0,-buttons,
            !wounds.there(index) ? "não existe agora" : back >= 0 ? "voltando, "+percent(back) : wounds.lost(index) ? "perdida" :
            hundredth(left)+" de "+hundredth(part.resistance));
        if (part.lethal) hint("Letal");
        ImGui::BeginDisabled(!c.alive() || !wounds.usable(index));
        ImGui::SameLine();
        if (ImGui::Button("Ferir")) lab->wound(index,false);
        hint("Um golpe de um quarto da resistência. Também tira vida.");
        ImGui::SameLine();
        if (ImGui::Button(part.detaches ? "Arrancar" : "Destruir",{buttons-2*gap-ui::buttonWidth("Ferir"),0})) lab->wound(index,true);
        hint("Tira o que resta da parte. O mesmo dano sai da vida.");
        ImGui::EndDisabled();
        ImGui::PopID();
    } else if (c.stage() < 0) {
        name("Estágio");
        ImGui::TextDisabled("%s",c.alive() ? "Nenhum: não está manifestada" : "Nenhum");
    } else {
        const auto& stage = species.stages[std::size_t(c.stage())];
        name("Estágio");
        ImGui::TextWrapped("%s, há %s s",named(stage),tenth(inner.stageSeconds).c_str());
        name("Resistência");
        const float left = std::max(0.f,stage.resistance-inner.stageWound), width = ui::buttonWidth("Encerrar")+gap;
        bar(stage.resistance > 0 ? left/stage.resistance : 0,-width,hundredth(left)+" de "+hundredth(stage.resistance));
        ImGui::SameLine();
        ImGui::BeginDisabled(!c.alive() || stage.harms.empty());
        if (ImGui::Button("Encerrar")) lab->endStage();
        ImGui::EndDisabled();
        hint(stage.harms.empty() ? "Nada fere este estágio: só a condição de término o encerra." :
                                   "Aplica o dano que interrompe o estágio. Ele não volta a surgir.");
    }
    if (!species.forms.empty()) {
        name("Forma");
        ImGui::TextUnformatted(c.form() < 0 ? "Original" : named(species.forms[std::size_t(c.form())]));
    }
    for (std::size_t i = 0; i < species.mutations.size(); ++i) {
        const auto& mutation = species.mutations[i];
        const float done = inner.mutations[i];
        name(named(mutation));
        if (c.mutation() == int(i)) bar(c.mutationProgress(),-FLT_MIN,"mudando, "+percent(c.mutationProgress()));
        else if (mutation.amount > 0) {
            using Cause = Species::Cause;
            const char* unit = mutation.cause == Cause::Loss ? " perdas" : mutation.cause == Cause::Feeding ? " de alimento" : " s";
            const auto count = [&](float value) { return mutation.cause == Cause::Loss ? std::to_string(std::lround(value)) : tenth(value); };
            bar(done/mutation.amount,-FLT_MIN,count(done)+" de "+count(mutation.amount)+unit);
        } else ImGui::TextDisabled("Sem causa completa: não acontece.");
    }
}

void CreaturePanel::labProvoke() {
    const auto agents = lab->agents();
    const auto foods = lab->foods();
    const bool bond = lab->species().diesWithHost;
    if ((agents.empty() && foods.empty() && !bond && !lab->climbs()) || !ui::section("Provocar")) return;
    ImGui::BeginDisabled(!lab->creature().alive());
    // Vários botões por linha, tantos quantos couberem.
    const auto button = [](const std::string& text, bool first) {
        if (!first) {
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < ui::buttonWidth(text.c_str())) ImGui::NewLine();
        }
        return ImGui::Button(text.c_str());
    };
    bool first = true;
    for (const auto agent : agents) {
        const bool shot = agent == Agent::Shot;
        if (button(shot ? std::string("Atirar") : std::string(venn::label(agent))+" por 1 s",std::exchange(first,false))) lab->expose(agent);
        hint(shot ? "Um tiro de dano 1 no estágio atual." : "Conta como um segundo de exposição, onde quer que ela esteja.");
    }
    first = true;
    for (const auto& food : foods) {
        if (button("Dar "+food,std::exchange(first,false))) lab->feed(food);
        hint("Ela consome uma unidade na hora.");
        if (!lab->forages()) continue;
        if (button("Pôr "+food+" no chão",false)) lab->serve(food);
        hint("Fica onde está o visitante. Ela precisa perceber e ir comer.");
    }
    if (lab->climbs()) {
        if (ImGui::Button("Fazer ruído no patamar")) lab->noiseAbove();
        hint("O patamar fica no canto da sala. Só chega lá quem sobe pela parede ou voa.");
    }
    if (bond) {
        if (ImGui::Button("Matar o hospedeiro")) lab->hostDies();
        hint("O vínculo desta espécie faz a criatura morrer junto.");
    }
    ImGui::EndDisabled();
}

void CreaturePanel::labSenses() {
    const auto& senses = lab->species().senses;
    if (!ui::section("Sentidos")) return;
    if (senses.empty()) return faint("A espécie não tem sentidos.");
    faint("Desmarque para retirar o sentido deste exemplar.");
    for (const auto& organ : senses) {
        bool works = !lab->muted(organ.sense);
        ImGui::PushID(int(organ.sense));
        if (ImGui::Checkbox(label("/mente/sentidos/*/id",idOf(organ.sense)).c_str(),&works)) lab->mute(organ.sense,!works);
        ImGui::SameLine();
        const float acuity = lab->creature().acuity(organ.sense);
        ImGui::TextDisabled("%s",!works ? "retirado" : acuity <= 0 ? "não funciona agora" : ("funciona a "+percent(acuity)).c_str());
        ImGui::PopID();
    }
}

void CreaturePanel::labTimeline() {
    if (!ui::section("Linha do tempo")) return;
    if (ImGui::BeginChild("##linha",{0,px(190)},ImGuiChildFlags_Borders)) {
        const auto& entries = lab->timeline();
        for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
            using Kind = CreatureLab::Entry::Kind;
            ImGui::TextDisabled("%s",clock(entry->time).c_str());
            ImGui::SameLine(px(76));
            const auto text = entry->count > 1 ? entry->text+"  (× "+std::to_string(entry->count)+")" : entry->text;
            wrapped(entry->kind == Kind::Event ? amber : ImGui::GetStyleColorVec4(entry->kind == Kind::Author ? ImGuiCol_TextDisabled : ImGuiCol_Text),
                    text.c_str());
        }
    }
    ImGui::EndChild();
}

void CreaturePanel::labProof() {
    if (!ui::section("Prova de coerência")) return;
    const auto& test = draft.at("teste");
    const auto& proofs = test.at("provas");
    const auto& senses = draft.at("mente").at("sentidos");
    faint(("O mesmo roteiro de "+std::to_string(std::lround(CoherenceProof::seconds()))+" s roda com todos os sentidos e depois sem cada um. "
           "Quem age igual sem um sentido, e sem outra fonte que explique, usa uma informação que não deveria ter.").c_str());
    if (proof) {
        ImGui::ProgressBar(proof->progress(),{-ui::buttonWidth("Cancelar")-ImGui::GetStyle().ItemSpacing.x,0},"Provando");
        ImGui::SameLine();
        if (ImGui::Button("Cancelar")) proof.reset();
        return;
    }
    const bool none = std::ranges::none_of(senses,[](const Json& row) { return row.at("id") != ""; });
    ImGui::BeginDisabled(none || unchecked || draft != checkpoint);
    if (ImGui::Button(proofs.empty() ? "Provar" : "Provar de novo")) prove();
    ImGui::EndDisabled();
    if (none) hint("A espécie não tem sentidos para provar.");
    if (lab && !unable.empty()) obstacle(); // Sem ninguém na sala, o motivo aparece no centro.
    if (!proofNews.empty()) wrapped(warning,proofNews.c_str());
    if (!proofs.empty() && test.at("digest") != digest) wrapped(warning,"A espécie mudou depois desta prova. O resultado abaixo venceu.");
    for (std::size_t i = 0; i < senses.size(); ++i) {
        const auto& id = words(senses[i],"id");
        if (id.empty()) continue;
        const auto result = proofs.find(id);
        const auto finding = findings.find(id);
        const std::string shown = result == proofs.end() ? finding == findings.end() ? "falta provar" : "sem estímulo no roteiro" :
                                  *result == "muda" ? "muda de comportamento" : *result == "igual" ? "age igual" : "age igual, e outra fonte explica";
        ImGui::Text("Sem %s:",label("/mente/sentidos/"+std::to_string(i)+"/id",id).c_str());
        ImGui::SameLine();
        ImGui::TextColored(result == proofs.end() || *result == "igual" ? warning : good,"%s",shown.c_str());
        if (finding != findings.end()) faint(finding->second.c_str());
    }
}

void CreaturePanel::labTools(const Area& area) {
    if (area.size.x <= 0) return;
    ui::panel(area,"##criatura_ferramentas",ui::centered(area));
    if (!lab) return ImGui::End();
    using Visit = CreatureLab::Visit;
    using Light = CreatureLab::Light;
    static constexpr const char* visits[] = {"ausente","parado","andando"};
    static constexpr const char* lights[] = {"apagada","acesa","sol"};
    const float gap = ImGui::GetStyle().ItemSpacing.x, room = area.size.x-2*ImGui::GetStyle().WindowPadding.x-px(24);
    const std::string visit = std::string("Visitante: ")+visits[std::size_t(lab->visiting())],
                      light = std::string("Luz: ")+lights[std::size_t(lab->lighting())], door = lab->doorOpen() ? "Fechar porta" : "Abrir porta";
    const float views = ui::menuWidth("Vista"), follow = ui::buttonWidth("Seguir")+gap, noise = ui::buttonWidth("Fazer ruído")+gap;
    const float closed = ui::buttonWidth("Fechar porta")+gap, menus = ui::menuWidth("Visitante: andando")+ui::menuWidth("Luz: apagada")+2*gap;
    const float brief = ui::menuWidth("Visitante")+ui::menuWidth("Luz")+2*gap;
    // Num centro estreito os menus perdem o valor e a porta e a câmera passam para dentro deles.
    const bool wide = menus+noise+closed+follow+views <= room, split = brief+noise+views <= room;
    const auto doorItem = [&] { if (ImGui::MenuItem("Porta aberta",nullptr,lab->doorOpen())) lab->door(!lab->doorOpen()); };
    const auto menu = [](const char* id, const std::string& text, auto&& body) {
        ImGui::PushID(id);
        if (ui::menuArrow(text.c_str())) ImGui::OpenPopup("##itens");
        if (ImGui::BeginPopup("##itens")) {
            body();
            ImGui::EndPopup();
        }
        ImGui::PopID();
        ImGui::SameLine();
    };
    const auto visitItems = [&] {
        for (int i = 0; i < 3; ++i) if (ImGui::MenuItem((std::string("Visitante ")+visits[i]).c_str(),nullptr,int(lab->visiting()) == i)) lab->visit(Visit(i));
    };
    const auto lightItems = [&] {
        static constexpr const char* names[] = {"Luz apagada","Luz acesa","Sol pela claraboia"};
        for (int i = 0; i < 3; ++i) if (ImGui::MenuItem(names[i],nullptr,int(lab->lighting()) == i)) lab->light(Light(i));
    };
    if (split) {
        menu("visita",wide ? visit : "Visitante",visitItems);
        menu("luz",wide ? light : "Luz",[&] {
            lightItems();
            if (wide) return;
            ImGui::Separator();
            doorItem();
        });
        if (ImGui::Button("Fazer ruído")) lab->noise();
        hint("Um ruído forte onde está o visitante, mesmo ausente. Arraste-o na sala.");
        ImGui::SameLine();
        if (wide) {
            if (ImGui::Button(door.c_str(),{ui::buttonWidth("Fechar porta"),0})) lab->door(!lab->doorOpen());
            hint("Fechada, só quem se espreme passa por baixo.");
            ImGui::SameLine();
        }
    } else menu("sala","Sala",[&] {
        visitItems();
        ImGui::Separator();
        lightItems();
        ImGui::Separator();
        doorItem();
        if (ImGui::MenuItem("Fazer ruído")) lab->noise();
    });
    toRight(views+(wide ? follow : 0));
    if (wide) {
        ImGui::PushStyleColor(ImGuiCol_Button,ImGui::GetStyleColorVec4(arena.following() ? ImGuiCol_Header : ImGuiCol_Button));
        if (ImGui::Button("Seguir")) arena.follow(!arena.following());
        ImGui::PopStyleColor();
        hint("A câmera acompanha a criatura de perto.");
        ImGui::SameLine();
    }
    menu("vista","Vista",[&] {
        if (ImGui::MenuItem("Em órbita")) arena.look(LabView::Look::Orbit);
        if (ImGui::MenuItem("De cima")) arena.look(LabView::Look::Top);
        if (ImGui::MenuItem("Seguir a criatura",nullptr,arena.following())) arena.follow(!arena.following());
        ImGui::Separator();
        if (ImGui::MenuItem("Enquadrar a sala","F")) arena.look(LabView::Look::Orbit);
    });
    ImGui::End();
}

namespace {
struct Skip { const char* text; float seconds; };
constexpr Skip skips[] = {{"1 passo",CreatureLab::step},{"10 s",10},{"1 min",60},{"10 min",600}};
constexpr const char* longestClock = "00:00:00,0";
}

float CreaturePanel::labTransportHeight(float width) const {
    // Mesma conta de labTransport: os botões passam para a linha de baixo quando não cabem.
    const auto& style = ImGui::GetStyle();
    float x = ui::buttonWidth("Reiniciar")+style.ItemSpacing.x+ui::buttonWidth("Pausar"), rows = 1;
    for (const auto& skip : skips) {
        x += style.ItemSpacing.x+ui::buttonWidth(skip.text);
        if (x > width) x = ui::buttonWidth(skip.text), ++rows;
    }
    if (x+style.ItemSpacing.x+ImGui::CalcTextSize(longestClock).x > width) ++rows;
    return rows*ImGui::GetFrameHeight()+(rows-1)*style.ItemSpacing.y;
}

void CreaturePanel::labTransport(float width) {
    const float left = ImGui::GetCursorPosX(), gap = ImGui::GetStyle().ItemSpacing.x;
    if (ImGui::Button("Reiniciar")) return release(); // A ficha de agora pode não servir: a sala fica vazia.
    hint(outdated ? "Solta outro exemplar, com a ficha como está agora." : "Solta outro exemplar da mesma ficha.");
    ImGui::SameLine();
    float x = ui::buttonWidth("Reiniciar")+gap+ui::buttonWidth("Pausar");
    if (ImGui::Button(lab->playing ? "Pausar" : "Tocar",{ui::buttonWidth("Pausar"),0})) lab->playing = !lab->playing;
    if (const float rest = lab->pending(); rest > 0) {
        const auto text = "Faltam "+clock(rest);
        ImGui::SameLine();
        if (ImGui::Button("Parar")) lab->stopSkipping();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text.c_str());
        return;
    }
    for (const auto& skip : skips) {
        const float w = ui::buttonWidth(skip.text);
        x += gap+w;
        if (x > width) x = w;
        else ImGui::SameLine();
        if (ImGui::Button(skip.text)) {
            if (skip.seconds > CreatureLab::step) lab->skip(skip.seconds);
            else {
                lab->playing = false;
                lab->advance();
            }
        }
        hint(skip.seconds > CreatureLab::step ? "Avança sem esperar e continua como estava." : "Pausa e avança um trigésimo de segundo.");
    }
    const auto time = clock(lab->time());
    if (x+gap+ImGui::CalcTextSize(longestClock).x <= width) ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),left+width-ImGui::CalcTextSize(time.c_str()).x));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(time.c_str());
}

void CreaturePanel::labCenter(const Area& area) {
    if (!lab) {
        const float width = std::min(area.size.x-px(32),px(380)), x = (area.size.x-width)*.5f;
        ImGui::SetCursorPos({x,area.size.y*.36f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
        ImGui::BeginChild("##soltar",{width,area.size.y*.6f});
        ImGui::PopStyleVar();
        if (unable.empty()) faint("A sala de teste usa as regras do jogo. Solte a criatura para ver o que ela percebe, lembra e decide.");
        else obstacle();
        ImGui::Spacing();
        if (ImGui::Button(unable.empty() ? "Soltar" : "Tentar de novo")) release();
        ImGui::EndChild();
        return;
    }
    const float pad = px(8), inner = area.size.x-2*pad, strip = labTransportHeight(inner)+2*pad;
    const Area scene{area.at,{area.size.x,std::max(0.f,area.size.y-strip)}};
    const auto& c = lab->creature();
    const auto& parts = released.at("corpo").at("partes");
    worn.clear();
    for (const auto& range : view.ranges()) {
        const int part = ownerOf(range,parts);
        auto& wear = worn.emplace_back(LabView::Wear{});
        if (part < 0) continue;
        if (!c.wounds().attached(part)) wear.reset();
        else wear = {c.wounds().lost(part) ? Tone::Faded : Tone::Plain,c.wounds().share(part)};
    }
    if (const auto feet = arena.draw(scene,*lab,view,worn)) lab->moveVisitor(*feet);
    if (ImGui::IsWindowHovered() && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F,false)) arena.look(LabView::Look::Orbit);

    std::string text = venn::label(c.decision());
    if (!c.manifested()) text = "Não manifestada";
    if (outdated) text += "\nA ficha mudou. Reinicie para testar a nova.";
    auto& list = *ImGui::GetWindowDrawList();
    const ImVec2 size = ImGui::CalcTextSize(text.c_str(),nullptr,false,std::min(px(330),scene.size.x-px(36))), from{area.at.x+px(10),area.at.y+px(10)};
    list.AddRectFilled(from,{from.x+size.x+2*pad,from.y+size.y+2*pad},IM_COL32(20,26,29,230),px(3));
    list.AddText(nullptr,0,{from.x+pad,from.y+pad},ImGui::GetColorU32(outdated ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text)),
                 text.c_str(),nullptr,std::min(px(330),scene.size.x-px(36)));
    ImGui::SetCursorScreenPos({area.at.x+pad,scene.at.y+scene.size.y+pad});
    ImGui::BeginGroup();
    labTransport(inner);
    ImGui::EndGroup();
}

void CreaturePanel::test(Json& action) {
    if (lab) {
        if (outdated) wrapped(amber,"A ficha mudou depois de soltar esta criatura. Reinicie para testar a nova.");
        labNow();
        labBody();
        labProvoke();
        labSenses();
        labTimeline();
    } else if (unable.empty()) faint("Solte a criatura na sala para acompanhar o que ela percebe, lembra e decide.");
    labProof();
    if (!ui::section("Publicação")) return;
    const auto& published = words(draft,"publicada");
    ImGui::TextUnformatted(published.empty() ? "Rascunho: ainda não pode entrar numa ocorrência." :
                           published == digest ? "Publicada, igual a esta ficha." : "Publicada, mas mudou depois disso.");
    std::size_t blocks = 0;
    for (const auto& note : notes) blocks += note.blocks;
    std::string chosen;
    if (blocks) {
        ImGui::Spacing();
        ImGui::TextColored(warning,blocks == 1 ? "1 item impede publicar" : "%zu itens impedem publicar",blocks);
        for (std::size_t i = 0; i < notes.size(); ++i) if (notes[i].blocks) {
            ImGui::PushID(int(i));
            const auto text = describe(notes[i].path)+": "+notes[i].whole();
            const float room = ImGui::GetContentRegionAvail().x;
            const ImVec2 from = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##bloqueio",false,0,{room,ImGui::CalcTextSize(text.c_str(),nullptr,false,room).y})) chosen = notes[i].path;
            ImGui::GetWindowDrawList()->AddText(nullptr,0,from,ImGui::GetColorU32(ImGuiCol_Text),text.c_str(),nullptr,room);
            hint("Ir para o campo");
            ImGui::PopID();
        }
    }
    if (const auto others = notes.size()-blocks)
        faint(((others == 1 ? std::string("1 aviso") : std::to_string(others)+" avisos")+" em Problemas. Avisos não impedem publicar.").c_str());
    ImGui::Spacing();
    const bool ready = !dirty() && published == digest;
    ImGui::BeginDisabled(blocks || unchecked);
    if (ImGui::Button(dirty() ? "Salvar e publicar" : ready ? "Publicar de novo" : "Publicar")) action = {{"op","publish"}};
    ImGui::EndDisabled();
    hint(blocks ? "Resolva antes o que impede publicar." : ready ? "Esta versão já está publicada. Refaz o pacote do modelo, se ele se perdeu." :
                  "Prepara a espécie para as ocorrências e para o jogo.");
    if (!chosen.empty()) select(chosen);
}

// Centro.

bool CreaturePanel::staged() const {
    if (draft.at("corpo").at("tipo") != "manifestacao") return false;
    return draft.at("corpo").at("modelo").at("recurso") == "" || !modelView;
}

int CreaturePanel::ownerOf(const CreatureView::Range& range, const Json& parts) const {
    const auto find = [&](const char* key, const std::string& name) {
        if (!name.empty()) for (std::size_t i = 0; i < parts.size(); ++i) if (lists(parts[i].at(key),name)) return int(i);
        return -1;
    };
    int found = find("malhas",range.mesh);
    if (found < 0) found = find("ossos",range.bone);
    for (std::size_t i = 0; found < 0 && i < range.above.size(); ++i) found = find("ossos",range.above[i]);
    return found;
}

void CreaturePanel::filterItem(const char* title, Filter kind, const std::string& value) {
    const bool chosen = filter == kind && filterValue == value;
    if (!ImGui::MenuItem(title,nullptr,chosen)) return;
    filter = chosen ? Filter::None : kind;
    filterValue = chosen ? std::string{} : value;
    touched = -1;
}

void CreaturePanel::partFilter() {
    if (ImGui::MenuItem("Sem realce",nullptr,filter == Filter::None)) filter = Filter::None;
    ImGui::Separator();
    const auto& parts = draft.at("corpo").at("partes");
    for (std::size_t i = 0; i < parts.size(); ++i) {
        ImGui::PushID(int(i));
        filterItem(title(groups[0],parts[i],i).c_str(),Filter::Part,words(parts[i],"id"));
        ImGui::PopID();
    }
    if (parts.empty()) ImGui::TextDisabled("Nenhuma parte ainda.");
    ImGui::Separator();
    filterItem("O que ainda não é de nenhuma parte",Filter::Free);
}

void CreaturePanel::senseFilter() {
    const auto& senses = draft.at("mente").at("sentidos");
    for (std::size_t i = 0; i < senses.size(); ++i) {
        ImGui::PushID(int(i));
        filterItem(title(groups[4],senses[i],i).c_str(),Filter::Sense,words(senses[i],"id"));
        ImGui::PopID();
    }
    if (senses.empty()) ImGui::TextDisabled("Nenhum sentido ainda.");
}

void CreaturePanel::harmFilter() {
    if (staged()) {
        for (const auto& row : choices("/corpo/estagios/*/afeta")) filterItem(words(row,"rotulo").c_str(),Filter::Harm,words(row,"id"));
        return;
    }
    filterItem("Partes letais",Filter::Lethal);
    filterItem("Partes que podem ser arrancadas",Filter::Loose);
    filterItem("Partes de que algo depende",Filter::Dependent);
}

void CreaturePanel::toolbar(const Area& area) {
    if (area.size.x <= 0) return;
    if (!draft.is_null() && step == 7) return labTools(area);
    ui::panel(area,"##criatura_ferramentas",ui::centered(area));
    if (draft.is_null()) return ImGui::End();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const bool stages = staged(), both = draft.at("corpo").at("tipo") == "manifestacao" && draft.at("corpo").at("modelo").at("recurso") != "";
    const bool shown = !stages && view.ready();
    const float room = area.size.x-2*ImGui::GetStyle().WindowPadding.x-px(24);
    const float swap = both ? ui::buttonWidth("Ver estágios")+gap : 0, marks = shown ? ui::buttonWidth("Marcar parte")+gap : 0;
    const float views = shown ? ui::menuWidth("Vista")+gap : 0, frame = shown ? ui::buttonWidth("Enquadrar")+gap : 0;
    const float filters = ui::menuWidth("Partes")+ui::menuWidth("Sentidos")+ui::menuWidth("Dano")+3*gap;
    // Cede lugar primeiro o botão que também está no menu Vista; depois os três filtros viram um.
    const bool wide = swap+marks+views+frame+filters <= room, split = swap+marks+views+filters <= room;
    if (both) {
        if (ImGui::Button(stages ? "Ver modelo" : "Ver estágios")) modelView = stages;
        ImGui::SameLine();
    }
    if (shown) {
        ImGui::PushStyleColor(ImGuiCol_Button,ImGui::GetStyleColorVec4(marking ? ImGuiCol_Header : ImGuiCol_Button));
        if (ImGui::Button("Marcar parte")) {
            marking = !marking;
            said.clear();
            if (marking && step != 2) go(2);
        }
        ImGui::PopStyleColor();
        hint("Clique numa malha ou num osso livre para acrescentar à parte aberta ou criar uma parte.");
        ImGui::SameLine();
    }
    const auto menu = [&](const char* text, auto&& body) {
        ImGui::PushID(text);
        if (ui::menuArrow(text)) ImGui::OpenPopup("##itens");
        if (ImGui::BeginPopup("##itens")) {
            body();
            ImGui::EndPopup();
        }
        ImGui::PopID();
        ImGui::SameLine();
    };
    if (split) {
        if (!stages) menu("Partes",[&] { partFilter(); });
        menu("Sentidos",[&] { senseFilter(); });
        menu("Dano",[&] { harmFilter(); });
    } else menu("Realçar",[&] {
        if (!stages && ImGui::BeginMenu("Partes")) { partFilter(); ImGui::EndMenu(); }
        if (ImGui::BeginMenu("Sentidos")) { senseFilter(); ImGui::EndMenu(); }
        if (ImGui::BeginMenu("Dano")) { harmFilter(); ImGui::EndMenu(); }
    });
    if (shown) {
        toRight(ui::menuWidth("Vista")+(wide ? frame : 0));
        if (wide) {
            if (ImGui::Button("Enquadrar")) view.frame();
            hint("F");
            ImGui::SameLine();
        }
        menu("Vista",[&] {
            if (ImGui::MenuItem("Frente")) view.look(CreatureView::Side::Front);
            if (ImGui::MenuItem("Lado")) view.look(CreatureView::Side::Left);
            if (ImGui::MenuItem("Cima")) view.look(CreatureView::Side::Top);
            ImGui::Separator();
            if (ImGui::MenuItem("Enquadrar","F")) view.frame();
        });
    }
    ImGui::End();
}

void CreaturePanel::center(const Area& area, Json& action) {
    if (area.size.x <= 0 || area.size.y <= 0) return;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    // A lista aberta por cima do centro não some quando se clica nele.
    ImGui::Begin("##criatura_centro",nullptr,ui::fixed | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();
    const auto invite = [&](const char* text, const char* button) {
        const float width = std::min(area.size.x-px(32),px(380));
        const float height = ImGui::CalcTextSize(text,nullptr,false,width).y+px(12)+(button ? ImGui::GetFrameHeight() : 0);
        const float x = (area.size.x-width)*.5f;
        ImGui::SetCursorPos({x,std::max(px(12),(area.size.y-height)*.5f)});
        ImGui::PushTextWrapPos(x+width);
        ImGui::TextDisabled("%s",text);
        ImGui::PopTextWrapPos();
        if (!button) return false;
        ImGui::SetCursorPos({x,ImGui::GetCursorPosY()+px(8)});
        return ImGui::Button(button);
    };
    if (draft.is_null()) {
        if (invite("Crie uma espécie ou escolha uma na lista. O jogo usa os mesmos dados que você edita aqui.","Nova criatura")) naming = true;
    } else if (step == 7) labCenter(area);
    else if (staged()) sequence(area);
    else if (view.ready()) model(area);
    else if (blocked) {
        if (invite("O modelo não pôde ser lido. O motivo está em Problemas.","Tentar de novo")) blocked = false;
    } else if (draft.at("corpo").at("modelo").at("recurso") != "") invite("Lendo o modelo...",nullptr);
    else if (draft.at("corpo").at("tipo") == "") {
        if (invite("Diga na etapa 2 se a criatura tem corpo ou se aparece em estágios.",step == 2 ? nullptr : "Ir para a etapa 2")) go(2);
    } else if (lock("/corpo/modelo") == nullptr) {
        if (invite("Esta criatura tem corpo. Importe um arquivo GLB para marcar as partes nele.","Importar modelo...")) action = {{"op","pick"},{"alvo","modelo"}};
    } else invite(lock("/corpo/modelo")->second.c_str(),nullptr);
    ImGui::End();
}

void CreaturePanel::highlight(std::vector<CreatureView::Label>& labels) {
    const auto& ranges = view.ranges();
    const auto& parts = draft.at("corpo").at("partes");
    owner.resize(ranges.size());
    for (std::size_t r = 0; r < ranges.size(); ++r) owner[r] = ownerOf(ranges[r],parts);
    // Partes que o realce pede: o filtro, o último clique ou o item aberto, nesta ordem.
    std::vector<char> lit(parts.size());
    bool any = false, free = false;
    const auto light = [&](const Json& id) {
        for (std::size_t i = 0; i < parts.size(); ++i) if (parts[i].at("id") == id) lit[i] = any = true;
    };
    const auto medium = [&](const Json& sense) {
        if (sense.at("meio") == "corpo") std::ranges::fill(lit,any = true);
        else light(sense.at("meio"));
    };
    switch (filter) {
    case Filter::Part: light(filterValue); break;
    case Filter::Free: free = any = true; break;
    case Filter::Sense:
        for (const auto& sense : draft.at("mente").at("sentidos")) if (sense.at("id") == filterValue) medium(sense);
        break;
    case Filter::Lethal: case Filter::Loose: case Filter::Dependent:
        for (std::size_t i = 0; i < parts.size(); ++i)
            lit[i] = filter == Filter::Dependent ? !parts[i].at("dependem").empty() :
                     parts[i].at(filter == Filter::Lethal ? "letal" : "arranca") == true;
        any = true;
        break;
    case Filter::Harm: case Filter::None:
        if (touched >= 0 && std::size_t(touched) < parts.size()) lit[std::size_t(touched)] = any = true;
        else if (const auto* group = groupOf(item)) {
            const auto& row = draft.at(at(item));
            const std::string_view list = group->path;
            if (list == "/corpo/partes") light(row.at("id"));
            else if (list == "/mente/sentidos") medium(row);
            else if (list == "/corpo/formas" || list == "/corpo/mutacoes" || list == "/habilidades")
                for (const auto& id : row.at("partes")) light(id);
        }
        break;
    }
    tones.assign(ranges.size(),any ? Tone::Faded : Tone::Plain);
    for (std::size_t r = 0; r < ranges.size(); ++r) {
        const int part = owner[r];
        if (part < 0) {
            if (free) tones[r] = Tone::Marked;
        } else if (parts[std::size_t(part)].at("letal") == true) tones[r] = Tone::Lethal;
        else if (lit[std::size_t(part)]) tones[r] = Tone::Marked;
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const bool lethal = parts[i].at("letal") == true;
        if (!lit[i] && !lethal) continue;
        CreatureView::Label label{title(groups[0],parts[i],i)+(lethal ? " · letal" : ""),ImGui::GetColorU32(lethal ? ImVec4(.96f,.5f,.45f,1) : amber),{}};
        for (std::size_t r = 0; r < ranges.size(); ++r) if (owner[r] == int(i)) label.ranges.push_back(int(r));
        labels.push_back(std::move(label));
    }
}

void CreaturePanel::model(const Area& area) {
    std::vector<CreatureView::Label> labels;
    highlight(labels);
    CreatureView::Volume volume;
    if (step == 2 && item == "/corpo") {
        const auto& body = draft.at("corpo").at("modelo");
        volume = {body.at("altura").get<float>(),body.at("raio").get<float>()};
    }
    const auto pointed = view.draw(area,tones,labels,volume);
    if (ImGui::IsWindowHovered() && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F,false)) view.frame();
    const auto& parts = draft.at("corpo").at("partes");
    if (pointed.hovered >= 0) {
        const auto& range = view.ranges()[std::size_t(pointed.hovered)];
        const int part = owner[std::size_t(pointed.hovered)];
        const auto& name = range.mesh.empty() ? range.bone : range.mesh;
        if (part >= 0) ImGui::SetTooltip("%s",title(groups[0],parts[std::size_t(part)],std::size_t(part)).c_str());
        else ImGui::SetTooltip("Livre: %s",name.empty() ? "malha sem nome" : name.c_str());
    }
    if (pointed.clicked) touch(pointed.hovered,false);
    else if (pointed.twice) touch(pointed.hovered,true);

    // Faixa do alto: o que o clique faz ou o que depende da parte clicada.
    std::string text;
    if (marking) {
        const auto* group = groupOf(item);
        text = !said.empty() ? said : group && group->path == std::string_view("/corpo/partes") ?
            "Clique numa malha livre para somar a "+title(*group,draft.at(at(item)),std::stoul(item.substr(item.rfind('/')+1)))+"." :
            "Clique numa malha livre para criar uma parte com ela.";
    } else if (step != 2 && touched >= 0 && std::size_t(touched) < parts.size()) {
        text = title(groups[0],parts[std::size_t(touched)],std::size_t(touched))+"\n"+loss(parts[std::size_t(touched)],std::size_t(touched))+
               "\nDuplo clique abre a parte.";
    } else if (!clip.empty()) text = "Tocando: "+clip;
    else if (parts.empty()) text = "Nenhuma parte ainda. Use Marcar parte.";
    if (text.empty()) return;
    const float width = std::min(px(330),area.size.x-px(24)), pad = px(8);
    const ImVec2 size = ImGui::CalcTextSize(text.c_str(),nullptr,false,width-2*pad), from{area.at.x+px(10),area.at.y+px(10)};
    auto& list = *ImGui::GetWindowDrawList();
    list.AddRectFilled(from,{from.x+size.x+2*pad,from.y+size.y+2*pad},IM_COL32(20,26,29,230),px(3));
    list.AddText(nullptr,0,{from.x+pad,from.y+pad},ImGui::GetColorU32(ImGuiCol_Text),text.c_str(),nullptr,width-2*pad);
}

void CreaturePanel::touch(int range, bool twice) {
    if (marking) {
        if (range >= 0 && !twice) mark(range);
        return;
    }
    const int part = range < 0 ? -1 : owner[std::size_t(range)];
    filter = Filter::None;
    if (part >= 0 && (step == 2 || twice)) {
        if (step != 2) go(2);
        choose("/corpo/partes/"+std::to_string(part));
    }
    touched = part;
}

void CreaturePanel::mark(int range) {
    const auto& ranges = view.ranges();
    const auto& hit = ranges[std::size_t(range)];
    auto& parts = draft.at("corpo").at("partes");
    if (const int part = owner[std::size_t(range)]; part >= 0) {
        said = "Já está em "+title(groups[0],parts[std::size_t(part)],std::size_t(part))+". Retire de lá antes de marcar aqui.";
        return;
    }
    // Uma malha repartida entre ossos é marcada osso a osso; as outras, inteiras.
    const bool divided = std::ranges::count(ranges,hit.mesh,&CreatureView::Range::mesh) > 1 && !hit.bone.empty();
    const auto& name = divided || hit.mesh.empty() ? hit.bone : hit.mesh;
    const char* key = divided || hit.mesh.empty() ? "ossos" : "malhas";
    if (name.empty()) {
        said = "Esta malha não tem nome no arquivo. Dê um nome a ela no programa de modelagem e importe de novo.";
        return;
    }
    const std::string chosen = name;
    if (const auto* group = groupOf(item); !group || group->path != std::string_view("/corpo/partes")) {
        add(groups[0]);
        auto& row = parts.back();
        row["nome"] = chosen;
        row["id"] = nullptr; // O identificador provisório não conta como ocupado.
        row["id"] = freshId(chosen,Kind::Part);
    }
    auto& row = draft.at(at(item));
    row.at(key).push_back(chosen);
    said = chosen+" agora faz parte de "+title(groups[0],row,std::stoul(item.substr(item.rfind('/')+1)))+".";
}

// Criatura sem corpo: os estágios na ordem em que acontecem, sem fingir um modelo.
void CreaturePanel::sequence(const Area& area) {
    const auto& stages = draft.at("corpo").at("estagios");
    ImGui::SetCursorPos({px(14),px(10)});
    if (ImGui::BeginChild("##estagios",{area.size.x-px(28),area.size.y-px(20)})) {
        faint(stages.empty() ? "Uma criatura sem corpo aparece em estágios. Crie o primeiro na lista da etapa 2." :
                               "Sem corpo: os estágios acontecem nesta ordem.");
        ImGui::Spacing();
        const float width = std::min(px(560),ImGui::GetContentRegionAvail().x), pad = px(10);
        auto& list = *ImGui::GetWindowDrawList();
        for (std::size_t i = 0; i < stages.size(); ++i) {
            const auto& stage = stages[i];
            const auto path = "/corpo/estagios/"+std::to_string(i);
            const auto moment = [&](const char* key) {
                const auto& value = stage.at(key);
                const auto& when = words(value,"condicao");
                if (when.empty()) return std::string("falta escolher");
                auto text = label(path+"/"+key+"/condicao",when);
                if (when == "sempre" || when == "nunca") return text;
                return text+"  ("+decimal(value.at("valor").get<double>())+(when == "tempo" || when == "silencio" ? " s)" : when == "presenca" ? " m)" : ")");
            };
            const auto joined = [&](const char* key) {
                std::string text;
                for (const auto& value : stage.at(key)) text += (text.empty() ? "" : ", ")+label(path+"/"+key,value);
                return text;
            };
            std::vector<std::pair<const char*,std::string>> lines{{"Surge",moment("surge")},{"Termina",moment("termina")}};
            const auto line = [&](const char* name, std::string text) { if (!text.empty()) lines.push_back({name,std::move(text)}); };
            line("No ambiente",words(stage,"ambiente"));
            line("Percebe-se",words(stage,"percebe"));
            line("Ferida por",joined("afeta"));
            line("Usa",joined("habilidades"));
            bool lit = item == path;
            if (filter == Filter::Harm) lit = lists(stage.at("afeta"),filterValue);
            else if (filter == Filter::Sense) {
                lit = false;
                for (const auto& sense : draft.at("mente").at("sentidos"))
                    lit = lit || (sense.at("id") == filterValue && (sense.at("meio") == stage.at("id") || sense.at("meio") == "ambiente"));
            } else if (const auto* group = groupOf(item); group && group->kind == Kind::Skill)
                lit = lists(draft.at(at(item)).at("estagios"),stage.at("id"));
            const float column = px(104), space = width-2*pad-column, row = ImGui::GetTextLineHeight();
            float height = pad*2+row+px(6);
            for (const auto& [name,text] : lines) height += ImGui::CalcTextSize(text.c_str(),nullptr,false,space).y+px(3);
            const ImVec2 from = ImGui::GetCursorScreenPos(), to{from.x+width,from.y+height};
            ImGui::PushID(int(i));
            const bool pressed = ImGui::InvisibleButton("##estagio",{width,height});
            const bool over = ImGui::IsItemHovered();
            ImGui::PopID();
            list.AddRectFilled(from,to,ImGui::GetColorU32(over ? ImGuiCol_HeaderHovered : ImGuiCol_FrameBg),px(4));
            list.AddRect(from,to,ImGui::GetColorU32(lit ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Border)),px(4),0,px(lit ? 2.f : 1.f));
            float y = from.y+pad;
            list.AddText({from.x+pad,y},ImGui::GetColorU32(amber),(std::to_string(i+1)+". "+title(groups[1],stage,i)).c_str());
            y += row+px(6);
            for (const auto& [name,text] : lines) {
                list.AddText({from.x+pad,y},ImGui::GetColorU32(ImGuiCol_TextDisabled),name);
                list.AddText(nullptr,0,{from.x+pad+column,y},ImGui::GetColorU32(ImGuiCol_Text),text.c_str(),nullptr,space);
                y += ImGui::CalcTextSize(text.c_str(),nullptr,false,space).y+px(3);
            }
            if (pressed) {
                if (step != 2) go(2);
                choose(path);
            }
            if (i+1 < stages.size()) {
                const float x = from.x+width*.5f, top = to.y+px(3), r = px(5);
                list.AddLine({x,top},{x,top+px(9)},ImGui::GetColorU32(ImGuiCol_TextDisabled),px(1.5f));
                list.AddTriangleFilled({x-r,top+px(8)},{x+r,top+px(8)},{x,top+px(15)},ImGui::GetColorU32(ImGuiCol_TextDisabled));
                ImGui::Dummy({1,px(16)});
            }
        }
    }
    ImGui::EndChild();
}

Json CreaturePanel::draw(const Workspace& workspace) {
    // Juntos, cabem num quadro de 60 Hz com folga para desenhar.
    constexpr double simulating = 4, proving = 4;
    if (lab && step == 7) {
        lab->update(ImGui::GetIO().DeltaTime,simulating);
        if (!audio && lab->playing) {
            audio = std::make_unique<Audio>();
            audio->setRoom(lab->room(),lab->acoustics());
        }
        if (audio) lab->sound(*audio,ImGui::GetIO().AppFocusLost);
    } else hush();
    if (proof && proof->advance(proving)) concludeProof();
    Json action = outline(workspace.outline);
    toolbar(workspace.tools);
    center(workspace.center,action);
    if (auto asked = inspector(workspace.inspector); !asked.is_null()) action = std::move(asked);
    dialogs(action);
    return action;
}
} // namespace venn
