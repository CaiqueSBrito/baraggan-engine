#include "animation_graph.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"
#include <imgui_internal.h> // Alvo do arraste em todo o quadro e foco por teclado.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <tuple>

namespace venn {
using namespace graphui;
namespace {
using Json = nlohmann::json;
using Index = std::size_t;

constexpr float cardHeight = GraphSheet::headerHeight+2*GraphSheet::rowHeight+6;
constexpr double tick = .05; // s, passo do ensaio.
constexpr int horizon = 200, longest = 6000; // Passos pedidos adiante do cursor e no ensaio inteiro.
constexpr const char* held = "Salve ou cancele a prévia do relevo primeiro: até lá, o projeto não pode ser lido nem gravado.";
constexpr double shortest = .4; // s, tempo mínimo que uma transição fica destacada.
constexpr std::size_t deepest = 200; // Passos do desfazer.
constexpr unsigned readClips = 1, readCatalog = 2, readGraph = 4;

struct Look { const char *type, *icon, *label; ImVec4 tone; };
constexpr Look looks[] = {{"auto",ICON_FOOTPRINTS,"Automático",skin::rgb(0x9fb4c0)},
                          {"clip",ICON_PLAY,"Clipe",skin::rgb(0x78f5cb)},
                          {"blend1d",ICON_SLIDERS_HORIZONTAL,"Mistura 1D",skin::rgb(0x8bcbed)},
                          {"blend2d",ICON_SLIDERS_HORIZONTAL,"Mistura 2D",skin::rgb(0x8bcbed)},
                          {"graph",ICON_WORKFLOW,"Subgrafo",skin::rgb(0xb79ef2)}};
bool isBlend(std::string_view type) { return type == "blend1d" || type == "blend2d"; }
const Look& lookOf(std::string_view type) {
    const auto found = std::ranges::find_if(looks,[&](const Look& look) { return type == look.type; });
    return found == std::end(looks) ? looks[0] : *found;
}

struct Named { const char *id, *label; };
constexpr Named kinds[] = {{"bool","Sim ou não"},{"int","Inteiro"},{"float","Decimal"},{"trigger","Gatilho"}};
constexpr Named layerModes[] = {{"override","Sobrepor"},{"additive","Somar à pose"}};
constexpr std::array<const char*, animation::AdjustmentCount> adjustmentLabels{
    "Dor","Alegria","Medo","Raiva","Sobrancelha","Respiração"
};
constexpr Named regions[] = {{"tronco","Tronco"},{"cabeca","Cabeça"},{"bracos","Braços"},
                             {"braco_esquerdo","Braço esquerdo"},{"braco_direito","Braço direito"},
                             {"maos","Mãos"},{"mao_esquerda","Mão esquerda"},{"mao_direita","Mão direita"}};
constexpr Named operators[] = {{"==","Igual a"},{"!=","Diferente de"},{"<","Menor que"},{"<=","Menor ou igual a"},
                               {">","Maior que"},{">=","Maior ou igual a"}};
const char* labelOf(std::span<const Named> names, std::string_view id) {
    const auto found = std::ranges::find_if(names,[&](const Named& entry) { return id == entry.id; });
    return found == names.end() ? "?" : found->label;
}
std::span<const Named> operatorsOf(std::string_view kind) {
    const std::span<const Named> all(operators);
    return kind == "bool" ? all.first(2) : kind == "int" ? all : kind == "float" ? all.subspan(2) : all.first(0);
}

bool flagOf(const Json& row, const char* key, bool fallback) {
    const auto& value = field(row,key);
    return value.is_boolean() ? value.get<bool>() : fallback;
}
double numberOf(const Json& row, const char* key, double fallback = 0) {
    const auto& value = field(row,key);
    return value.is_number() ? value.get<double>() : fallback;
}
// O valor igual ao padrão não é gravado.
void assign(Json& row, const char* key, Json value, const Json& standard) {
    if (value == standard) row.erase(key);
    else row[key] = std::move(value);
}
Json complete(Json definition) {
    if (!definition.contains("parameters")) definition["parameters"] = Json::object();
    if (!definition.contains("transitions")) definition["transitions"] = Json::array();
    return definition;
}
const std::string& stateName(const Json& draft, const std::string& id) {
    const auto& name = text(field(field(draft,"states"),id),"name");
    return name.empty() ? id : name;
}
bool touches(const Json& item, const std::string& id) { return text(item,"from") == id || text(item,"to") == id; }

// ID a partir de um nome: minúsculas e números, com hífen entre as palavras.
std::string slug(std::string_view name, const char* fallback) {
    std::string out;
    for (const char c : search::fold(name)) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
        if (letter) out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? fallback : out;
}
// Por que `id` não serve de nome interno; vazio se serve.
const char* idProblem(const std::string& id, const Json& used) {
    if (id.find_first_not_of(" \t") == id.npos) return "Informe um nome.";
    if (id.front() == ' ' || id.back() == ' ' || id.front() == '\t' || id.back() == '\t') return "Tire os espaços das pontas.";
    if (id.find('/') != id.npos) return "Use um nome sem barra.";
    return used.contains(id) ? "Este nome já existe." : "";
}

bool nameField(Json& owner) {
    std::string value = text(owner,"name");
    if (!inputText("##nome","Nome",value)) return false;
    if (value.empty()) owner.erase("name");
    else owner["name"] = std::move(value);
    return true;
}
// Valor de um parâmetro, na largura já escolhida para o próximo item.
bool valueField(std::string_view kind, Json& value) {
    if (kind == "bool") {
        bool on = value.is_boolean() && value.get<bool>();
        if (!ui::checkbox("##valor",&on)) return false;
        value = on;
    } else if (kind == "int") {
        int number = value.is_number() ? value.get<int>() : 0;
        if (!ImGui::InputInt("##valor",&number,0,0)) return false;
        value = number;
    } else {
        double number = value.is_number() ? value.get<double>() : 0;
        if (!ImGui::InputDouble("##valor",&number,0,0,"%.6g") || !std::isfinite(number)) return false;
        value = number;
    }
    return true;
}
Json zeroOf(std::string_view kind) {
    if (kind == "bool") return false;
    if (kind == "int") return 0;
    return 0.;
}
// Condição nova sobre um parâmetro, já com um operador que o tipo dele aceita.
Json conditionOn(const std::string& name, std::string_view kind) {
    Json out{{"param",name}};
    if (kind == "trigger") return out;
    out["op"] = kind == "bool" ? "==" : kind == "int" ? ">=" : ">";
    out["value"] = kind == "bool" ? Json(true) : zeroOf(kind);
    return out;
}
// Troca o que o estado toca, mantendo o nome e o lugar dele.
void setSource(Json& item, const std::string& type, const std::string& id) {
    for (const char* field : {"clip","graph","speed","direction","samples"}) item.erase(field);
    item["type"] = type;
    if (isBlend(type)) item["samples"] = Json::array();
    else if (type != "auto") item[type] = id;
}

void appendSample(Json& item, std::string clipId = {}) {
    auto& samples = item.at("samples");
    double speed = 0;
    if (!samples.empty()) {
        speed = 1;
        for (const auto& row : samples) speed = std::max(speed,numberOf(row,"speed")+1.);
    }
    Json sample{{"speed",speed},{"clip",std::move(clipId)}};
    if (speed > 0 && text(item,"type") == "blend2d") sample["direction"] = 0.;
    samples.push_back(std::move(sample));
}
} // namespace

// Leitura e gravação.

Json AnimationGraph::read() const {
    if (reads & readClips) return {{"op","list"},{"graph",true}};
    if (reads & readCatalog) return {{"op","controller-list"},{"graph",true}};
    // Um controlador novo ainda não existe no projeto.
    if ((reads & readGraph) && !controller.empty() && (draft.is_null() || !base.is_null()))
        return {{"op","controller-show"},{"id",controller},{"graph",true}};
    return nullptr;
}

Json AnimationGraph::save() const {
    return {{"op","controller-apply"},{"id",controller},{"definition",draft},{"revision",revision},{"graph",true}};
}

const std::string& AnimationGraph::name() const {
    const auto& given = text(draft,"name");
    return given.empty() ? controller : given;
}

bool AnimationGraph::shared() const {
    return std::ranges::any_of(usedBy,[](const Json& rows) { return !rows.empty(); });
}

void AnimationGraph::users(std::span<const CharacterInfo> characters) const {
    const auto group = [&](const char* key, const char* title, auto&& label) {
        const auto& rows = field(usedBy,key);
        if (rows.empty()) return;
        ImGui::TextDisabled("%s",title);
        for (const auto& row : rows) ImGui::BulletText("%s",label(text(row)).c_str());
    };
    group("models","Modelos",[&](const std::string& id) -> const std::string& {
        const auto found = std::ranges::find(characters,id,&CharacterInfo::id);
        return found == characters.end() ? id : found->name;
    });
    group("instances","NPCs",[](const std::string& id) -> const std::string& { return id; });
    group("controllers","Controladores",[&](const std::string& id) -> const std::string& { return controllerName(id); });
}

void AnimationGraph::say(std::string words, bool bad) {
    message = std::move(words);
    failed = bad;
}

void AnimationGraph::reply(const Json& request, Json result) {
    const auto& op = text(request,"op");
    if (op == "list") {
        reads &= ~readClips;
        clips = std::move(result.at("clips"));
        profiles = std::move(result.at("profiles"));
        canRevert = flagOf(result,"can_undo",false);
        outdated = true;
    } else if (op == "controller-list") {
        reads &= ~readCatalog;
        catalog = std::move(result);
        canRevert = flagOf(catalog,"can_undo",false);
        orderRead = false;
        outdated = true;
        if (draft.is_null()) {
            if (!known(controller)) close();
        } else if (base.is_null()) {
            // Outro controlador com o mesmo ID apareceu: aplicar este o apagaria.
            if (known(controller)) conflict = true;
            else revision = text(catalog,"revision");
        } else if (!known(controller)) {
            if (changed) {
                conflict = true;
                reads &= ~readGraph;
            } else close();
        }
    } else if (op == "controller-show") {
        reads &= ~readGraph;
        if (text(result,"id") != controller) return;
        auto stored = complete(std::move(result.at("definition")));
        canRevert = flagOf(result,"can_undo",false);
        usedBy = std::move(result.at("used_by"));
        if (draft.is_null()) {
            adopt(std::move(stored));
            framing = true;
        } else if (stored == base || stored == draft) {
            base = std::move(stored);
            changed = draft != base;
            conflict = false;
        } else if (draft == base) adopt(std::move(stored));
        else {
            conflict = true;
            return; // A revisão antiga fica, para a gravação ser recusada.
        }
        revision = text(result,"revision");
    } else if (op == "controller-check") say("Conferido: o jogo aceita este controlador. Nada foi gravado.",false);
    else if (op == "controller-apply") {
        base = complete(std::move(result.at("definition")));
        revision = text(result,"revision");
        usedBy = std::move(result.at("used_by"));
        changed = draft != base;
        conflict = false;
        canRevert = true;
        reads |= readCatalog;
        say("Controlador aplicado.",false);
    } else if (op == "controller-bind") {
        reads |= readCatalog | readGraph;
        say("Vínculo gravado. Desfazer gravação volta atrás.",false);
    } else if (op == "undo") {
        reads = ~0u;
        say("Última gravação desfeita.",false);
    } else if (op == "controller-preview") {
        asking = false;
        const auto& frames = result.at("frames");
        shots.clear();
        shots.reserve(frames.size());
        for (const auto& entry : frames) {
            Shot shot{.state=text(entry,"state")};
            const auto& sources = entry.at("sources");
            shot.sourceCount = sources.size();
            if (!sources.empty()) {
                const auto& active = sources.back();
                shot.alpha = static_cast<float>(numberOf(active,"alpha",1));
                shot.phase = static_cast<float>(numberOf(active,"phase"));
                const auto& samples = field(active,"samples");
                shot.samples.reserve(samples.size());
                for (const auto& sample : samples)
                    shot.samples.push_back({text(sample,"clip"),static_cast<float>(numberOf(sample,"weight"))});
            }
            const auto& overlays = field(entry,"layers");
            shot.overlays.reserve(overlays.size());
            for (const auto& overlay : overlays) {
                Shot::Overlay pose{static_cast<float>(numberOf(overlay,"weight")),
                                   static_cast<float>(numberOf(overlay,"seconds"))};
                const auto& adjustments = field(overlay,"adjustments");
                for (Index i = 0; i < animation::AdjustmentCount; ++i) {
                    const auto* id = animation::AdjustmentChannels[i].id;
                    if (adjustments.contains(id)) {
                        pose.adjusted.set(i);
                        pose.adjustments[i] = static_cast<float>(numberOf(adjustments,id));
                    }
                }
                shot.overlays.push_back(std::move(pose));
            }
            if (!shots.empty()) {
                const auto& last = shots.back();
                const bool moved = last.state != shot.state || shot.sourceCount > last.sourceCount;
                shot.since = moved ? static_cast<int>(shots.size()) : last.since;
            }
            shots.push_back(std::move(shot));
        }
        const int end = static_cast<int>(shots.size())-1;
        cursor = std::clamp(std::exchange(advancing,false) ? cursor+1 : cursor,0,std::max(0,end));
        if (failed) say({},false);
    }
}

void AnimationGraph::refuse(const Json& request, std::string words) {
    const auto& op = text(request,"op");
    if (op == "list" || op == "controller-list" || op == "controller-show") reads = 0; // Reler tenta de novo.
    if (op == "controller-preview") stopRehearsal();
    say(std::move(words),true);
}

void AnimationGraph::close() {
    controller.clear();
    revision.clear();
    base = draft = settled = usedBy = nullptr;
    undos.clear();
    redos.clear();
    changed = touched = conflict = moving = pulling = false;
    state.clear();
    idOwner.clear();
    pendingFrom.clear();
    transition = none;
    outdated = true;
    stopRehearsal();
}

void AnimationGraph::open(std::string id) {
    close();
    say({},false);
    controller = std::move(id);
    reads |= readGraph;
}

void AnimationGraph::create(const std::string& id, const std::string& title) {
    close();
    say({},false);
    controller = id;
    revision = text(catalog,"revision");
    draft = {{"name",title},{"entry","parado"},{"parameters",Json::object()},
             {"states",{{"parado",{{"type","auto"},{"name","Parado"},{"position",Json::array({0,0})}}}}},
             {"transitions",Json::array()}};
    settled = draft;
    changed = framing = true;
    chooseState("parado");
}

void AnimationGraph::adopt(Json definition) {
    draft = settled = definition;
    base = std::move(definition);
    undos.clear();
    redos.clear();
    changed = touched = conflict = moving = pulling = false;
    outdated = true;
    keepSelection();
    stopRehearsal();
}

void AnimationGraph::discard() {
    if (base.is_null() || (conflict && !known(controller))) return close();
    if (conflict) return open(std::string(controller));
    draft = base;
    touch();
    commit();
    keepSelection();
    say({},false);
}

// A escolha que o rascunho não tem mais é esquecida.
void AnimationGraph::keepSelection() {
    const auto& states = field(draft,"states");
    if (!states.contains(state)) state.clear();
    if (!states.contains(pendingFrom)) pendingFrom.clear();
    if (transition != none && transition >= field(draft,"transitions").size()) transition = none;
    idOwner.clear();
}

void AnimationGraph::touch() {
    touched = changed = outdated = true;
    stopRehearsal();
    if (!failed) message.clear(); // A recusa fica à vista enquanto é corrigida.
}

void AnimationGraph::commit() {
    touched = false;
    if (draft.is_null()) return;
    changed = draft != base;
    if (draft == settled) return;
    if (undos.size() == deepest) undos.erase(undos.begin());
    undos.push_back(std::move(settled));
    settled = draft;
    redos.clear();
}

void AnimationGraph::history(bool redo) {
    if (moving) return;
    if (touched) commit();
    auto &from = redo ? redos : undos, &to = redo ? undos : redos;
    if (from.empty()) return;
    to.push_back(std::move(settled));
    settled = std::move(from.back());
    from.pop_back();
    draft = settled;
    touch();
    touched = false;
    changed = draft != base;
    keepSelection();
}

// O pedido escolhido neste quadro ou, sem ele, o ensaio à espera.
Json AnimationGraph::dispatch() {
    Json out = std::exchange(job,nullptr);
    // Um valor em digitação lança um só ensaio, quando o campo é solto.
    if (out.is_null() && asking && !draft.is_null() && ImGui::GetActiveID() == 0) out = {{"op","controller-preview"},{"script",script()}};
    if (out.is_null()) return out;
    const auto op = text(out,"op");
    if (op == "controller-apply") return save();
    if (op == "controller-check" || op == "controller-preview") {
        out["id"] = controller;
        out["definition"] = draft;
    }
    if (op == "controller-check" || op == "controller-bind") out["revision"] = revision;
    out["graph"] = true;
    return out;
}

void AnimationGraph::act(Json action) { job = std::move(action); }

void AnimationGraph::requestApply() {
    if (draft.is_null() || !changed) return;
    if (conflict) say("O catálogo tem outra versão deste controlador. Descarte o rascunho para lê-la.",true);
    else if (shared()) dialog = Dialog::Share;
    else act({{"op","controller-apply"}});
}

// Consulta do que está no rascunho e no projeto.

bool AnimationGraph::known(std::string_view id) const {
    return std::ranges::any_of(field(catalog,"controllers"),[&](const Json& row) { return text(row,"id") == id; });
}

const std::string& AnimationGraph::controllerName(const std::string& id) const {
    for (const auto& row : field(catalog,"controllers")) if (text(row,"id") == id) return text(row,"name");
    return id;
}

const Json* AnimationGraph::clip(std::string_view id) const {
    const auto found = std::ranges::find_if(clips,[&](const Json& row) { return text(row,"id") == id; });
    return found == clips.end() ? nullptr : &*found;
}

std::string AnimationGraph::transitionText(const Json& item) const {
    std::string out;
    char number[32];
    for (const auto& condition : field(item,"when")) {
        if (!out.empty()) out += " e ";
        const auto &name = text(condition,"param"), &op = text(condition,"op");
        const auto& value = field(condition,"value");
        if (value.is_boolean() && value.get<bool>() != (op == "==")) out += "não ";
        out += name;
        if (!value.is_number()) continue;
        std::snprintf(number,sizeof(number),"%.6g",value.get<double>());
        out.append(1,' ').append(op == "==" ? "=" : op).append(1,' ').append(number);
    }
    if (flagOf(item,"wait_end",false)) out += out.empty() ? "fim" : " e fim";
    if (out.empty()) out = "sempre";
    const double duration = numberOf(item,"duration");
    if (duration <= 0) out += " · corte";
    else {
        std::snprintf(number,sizeof(number)," · %.2f s",duration);
        out += number;
    }
    if (flagOf(item,"sync",false)) out += " · passada";
    return out;
}

// Cartões e fios do rascunho, com lugar para os estados que não têm.
void AnimationGraph::describe() {
    if (!outdated) return;
    outdated = false;
    cards.clear();
    wires.clear();
    const auto& states = field(draft,"states");
    const auto& entry = text(draft,"entry");
    bool loose = false;
    for (auto it = states.begin(); it != states.end(); ++it) {
        const auto& item = *it;
        Card card{it.key(),stateName(draft,it.key()),text(item,"type"),{},{},0,0,false,it.key() == entry,false};
        const auto& id = text(item,card.kind == "graph" ? "graph" : "clip");
        if (card.kind == "clip") {
            const auto* found = clip(id);
            card.lost = !found && !clips.is_null();
            card.detail = found ? text(*found,"name") : id.empty() ? "Nenhum clipe escolhido" : id;
            if (found) {
                char timing[48];
                std::snprintf(timing,sizeof(timing),"%.2f s%s",numberOf(*found,"duration"),flagOf(*found,"loop",false) ? " · repete" : "");
                card.timing = timing;
            } else if (card.lost && !id.empty()) card.timing = "ausente da biblioteca";
        } else if (card.kind == "graph") {
            card.lost = !known(id) && !catalog.is_null();
            card.detail = id.empty() ? "Nenhum controlador escolhido" : controllerName(id);
            if (card.lost && !id.empty()) card.timing = "ausente do projeto";
        } else if (isBlend(card.kind)) {
            const auto& speed = text(item,"speed"), &direction = text(item,"direction");
            card.detail = speed.empty() ? "Escolher velocidade" : speed;
            if (!direction.empty()) card.detail += " · "+direction;
            const auto& samples = field(item,"samples");
            card.timing = plural(samples.size(),"nenhuma amostra","amostra","amostras");
            card.lost = speed.empty() || (card.kind == "blend2d" && direction.empty()) || samples.empty() ||
                        (!clips.is_null() && std::ranges::any_of(samples,[&](const Json& sample) {
                            const auto* entry = clip(text(sample,"clip"));
                            return !entry || !flagOf(*entry,"loop",false);
                        }));
        } else card.detail = "Movimento automático";
        const auto& position = field(item,"position");
        if (position.is_array() && position.size() == 2 && position[0].is_number() && position[1].is_number()) {
            card.x = position[0].get<float>();
            card.y = position[1].get<float>();
            card.placed = true;
        } else loose = true;
        cards.push_back(std::move(card));
    }
    const auto find = [&](const std::string& id) {
        const auto found = std::ranges::find(cards,id,&Card::id);
        return found == cards.end() ? none : static_cast<Index>(found-cards.begin());
    };
    for (const auto& item : field(draft,"transitions")) {
        Wire wire{find(text(item,"from")),find(text(item,"to")),0,transitionText(item)};
        wire.lane = static_cast<int>(std::ranges::count_if(wires,[&](const Wire& other) {
            return other.from == wire.from && other.to == wire.to;
        }));
        wires.push_back(std::move(wire));
    }
    if (!loose) return;

    // Colunas pela distância da entrada: as voltas não empurram ninguém.
    std::vector<Index> level(cards.size(),none), queue;
    if (const auto first = find(entry); first != none) {
        level[first] = 0;
        queue.push_back(first);
    }
    std::vector<graphlayout::Wire> ahead;
    for (Index at = 0; at < queue.size(); ++at)
        for (const auto& wire : wires) {
            if (wire.from != queue[at] || wire.to == none) continue;
            if (level[wire.to] == none) {
                level[wire.to] = level[wire.from]+1;
                queue.push_back(wire.to);
            }
            if (level[wire.to] == level[wire.from]+1) ahead.push_back({wire.from,wire.to});
        }
    std::vector<graphlayout::Card> places;
    places.reserve(cards.size());
    for (const auto& card : cards) places.push_back({card.x,card.y,cardHeight,card.placed,false});
    graphlayout::columns(places,ahead,{0,cardWidth,150,80});
    for (Index i = 0; i < cards.size(); ++i) {
        cards[i].x = places[i].x;
        cards[i].y = places[i].y;
    }
}

// Grava o lugar de todos, para nenhum cartão se rearranjar sozinho.
void AnimationGraph::place() {
    describe();
    auto& states = draft.at("states");
    for (const auto& card : cards) states.at(card.id)["position"] = Json::array({std::round(card.x),std::round(card.y)});
}

// Clipes, o automático e os controladores; com `kind`, só os desse tipo. O ID vem depois de "tipo:".
std::vector<search::Entry> AnimationGraph::sources(std::string_view kind, bool loopsOnly) const {
    std::vector<search::Entry> out;
    if (kind.empty()) {
        out.push_back({.id="auto:",.label="Automático",.note="Movimento automático",.group="Estado"});
        out.push_back({.id="blend1d:",.label="Mistura 1D",.note="Por velocidade",.group="Estado"});
        out.push_back({.id="blend2d:",.label="Mistura 2D",.note="Por velocidade e direção",.group="Estado"});
    }
    if (kind.empty() || kind == "clip") for (const auto& row : clips) {
        if (loopsOnly && !flagOf(row,"loop",false)) continue;
        const auto& id = text(row,"id");
        char timing[32];
        std::snprintf(timing,sizeof(timing),"%.2f s",numberOf(row,"duration"));
        out.push_back({.id="clip:"+id,.label=text(row,"name"),.detail=id,.note=timing,.extra=text(row,"category"),.group="Clipes"});
    }
    if (kind.empty() || kind == "graph") for (const auto& row : field(catalog,"controllers")) {
        const auto& id = text(row,"id");
        out.push_back({.id="graph:"+id,.label=text(row,"name"),.detail=id,
                       .why=id == controller ? "Um controlador não contém a si mesmo." : "",.group="Subgrafos"});
    }
    return out;
}

// Mudanças do rascunho.

void AnimationGraph::chooseState(std::string id) {
    state = std::move(id);
    transition = none;
}

void AnimationGraph::chooseTransition(Index index) {
    transition = index;
    state.clear();
}

void AnimationGraph::addState(std::string_view source, float x, float y) {
    place();
    const auto colon = source.find(':');
    const std::string type(source.substr(0,colon)), id(colon == source.npos ? std::string_view{} : source.substr(colon+1));
    const auto* found = type == "clip" ? clip(id) : nullptr;
    std::string title = found ? text(*found,"name") : type == "graph" ? controllerName(id) : lookOf(type).label;
    auto& states = draft.at("states");
    const auto key = freeName(states,slug(title,"estado"));
    Json item{{"name",std::move(title)},{"position",Json::array({std::round(x),std::round(y)})}};
    setSource(item,type,id);
    states[key] = std::move(item);
    chooseState(key);
    touch();
}

void AnimationGraph::renameState(const std::string& from, const std::string& to) {
    auto& states = draft.at("states");
    Json item = std::move(states.at(from));
    states.erase(from);
    states[to] = std::move(item);
    for (auto& entry : draft.at("transitions")) for (const char* side : {"from","to"})
        if (text(entry,side) == from) entry[side] = to;
    if (text(draft,"entry") == from) draft["entry"] = to;
    if (pendingFrom == from) pendingFrom = to;
    if (state == from) state = to;
    touch();
}

void AnimationGraph::removeState(const std::string& id) {
    auto& states = draft.at("states");
    if (states.size() < 2) return say("O último estado não pode ser apagado.",true);
    place();
    auto& list = draft.at("transitions");
    list.erase(std::remove_if(list.begin(),list.end(),[&](const Json& item) { return touches(item,id); }),list.end());
    states.erase(id);
    if (!states.contains(text(draft,"entry"))) draft["entry"] = states.begin().key();
    transition = none;
    keepSelection();
    touch();
}

void AnimationGraph::connect(const std::string& from, const std::string& to) {
    place();
    Json item{{"from",from},{"to",to},{"duration",.25}};
    // Um clipe que não repete costuma tocar até o fim.
    const auto& origin = draft.at("states").at(from);
    if (const auto* found = text(origin,"type") == "clip" ? clip(text(origin,"clip")) : nullptr; found && !flagOf(*found,"loop",false))
        item["wait_end"] = true;
    auto& list = draft.at("transitions");
    list.push_back(std::move(item));
    pendingFrom.clear();
    chooseTransition(list.size()-1);
    touch();
}

void AnimationGraph::eraseChosen() {
    if (transition != none) {
        eraseAt(draft.at("transitions"),transition);
        transition = none;
        touch();
    } else if (!state.empty()) removeState(std::string(state));
}

std::string AnimationGraph::stateCombo(const char* id, const std::string& shown, const std::string& current) const {
    std::string chosen;
    if (!ui::beginCombo(id,shown.c_str())) return chosen;
    const auto& states = field(draft,"states");
    for (auto it = states.begin(); it != states.end(); ++it) {
        pushKey(it.key());
        if (ImGui::Selectable(stateName(draft,it.key()).c_str(),it.key() == current) && it.key() != current) chosen = it.key();
        ImGui::SetItemTooltip("ID: %s",it.key().c_str());
        ImGui::PopID();
    }
    ImGui::EndCombo();
    return chosen;
}

// Ensaio.

void AnimationGraph::stopRehearsal() {
    shots.clear();
    events.clear();
    cursor = 0;
    clock = 0;
    playing = asking = advancing = false;
}

void AnimationGraph::advance(float dt) {
    if (!playing || asking) return;
    for (clock += dt; clock >= tick; clock -= tick) {
        if (cursor+1 < static_cast<int>(shots.size())) {
            ++cursor;
            continue;
        }
        clock = 0;
        if (cursor < longest) asking = true;
        else {
            playing = false;
            say("O ensaio chegou ao limite de tempo. Reinicie para continuar.",false);
        }
        return;
    }
}

// Os valores mudados antes de cada passo, até adiante do cursor.
Json AnimationGraph::script() const {
    Json out = Json::array();
    Index next = 0;
    for (int i = 0; i < cursor+horizon; ++i) {
        for (; next < events.size() && events[next].first == i; ++next) out.push_back(events[next].second);
        out.push_back({{"step",tick}});
    }
    return out;
}

Json AnimationGraph::rehearsed(const std::string& parameter, const Json& spec) const {
    for (auto it = events.rbegin(); it != events.rend(); ++it)
        if (const auto& set = field(it->second,"set"); set.contains(parameter)) return set.at(parameter);
    const auto& standard = field(spec,"default");
    return standard.is_null() ? zeroOf(text(spec,"type")) : standard;
}

AnimationGraph::Live AnimationGraph::live() const {
    Live out;
    if (cursor >= static_cast<int>(shots.size())) return out;
    const auto split = [](std::string_view path) {
        const auto slash = path.find('/');
        return std::pair{path.substr(0,slash),slash == path.npos ? std::string_view{} : path.substr(slash+1)};
    };
    const auto& shot = shots[static_cast<Index>(cursor)];
    std::tie(out.state,out.inner) = split(shot.state);
    if (shot.since == 0) return out;
    const bool blending = shot.sourceCount > 1;
    if (!blending && (cursor-shot.since)*tick >= shortest) return out;
    const auto& before = shots[static_cast<Index>(shot.since)-1].state;
    const auto from = split(before).first;
    if (from == out.state && before != shot.state) return out; // Transição de dentro do subgrafo.
    out.from = from;
    out.to = out.state;
    if (blending) out.weight = shot.alpha;
    return out;
}

void AnimationGraph::rehearsal() {
    if (!ui::section("Ensaio")) return;
    if (draft.is_null()) return ImGui::TextDisabled("Abra um controlador para ensaiar.");
    const auto start = [&] {
        if (shots.empty()) asking = true;
    };
    // Ao lado do anterior ou, sem espaço para o texto inteiro, na linha de baixo.
    const auto next = [](const char* label) {
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < ui::buttonWidth(label)) ImGui::NewLine();
        return ui::choice(label);
    };
    if (ui::choice(playing ? ICON_PAUSE "  Pausar###tocar" : ICON_PLAY "  Tocar###tocar",playing)) {
        playing = !playing;
        clock = 0;
        if (playing) start();
    }
    if (next(ICON_ARROW_RIGHT "  Passo")) {
        playing = false;
        if (cursor+1 < static_cast<int>(shots.size())) ++cursor;
        else if (cursor < longest) asking = advancing = true;
    }
    ImGui::SetItemTooltip("Avança %.2f s",tick);
    if (next(ICON_REFRESH_CW "  Reiniciar")) {
        const bool on = playing;
        stopRehearsal();
        playing = asking = on;
    }
    ImGui::SetItemTooltip("Volta à entrada, com os valores iniciais.");
    const auto now = live();
    if (now.state.empty()) ImGui::TextDisabled("Toca o rascunho, sem gravar nada.");
    else {
        ImGui::TextWrapped("%.2f s · %s%s%.*s",cursor*tick,stateName(draft,std::string(now.state)).c_str(),
                           now.inner.empty() ? "" : " / ",static_cast<int>(now.inner.size()),now.inner.data());
        if (now.weight < 1) ImGui::TextColored(ui::notice,"Mistura %.0f %%, vindo de %s",now.weight*100,
                                               stateName(draft,std::string(now.from)).c_str());
    }
    const auto& specs = field(draft,"parameters");
    ImGui::PushID("valores");
    for (auto it = specs.begin(); it != specs.end(); ++it) {
        const auto& kind = text(*it,"type");
        pushKey(it.key());
        ui::label(it.key().c_str());
        // O cursor só anda para a frente: nenhum valor já dado fica adiante dele.
        if (kind == "trigger") {
            if (ImGui::Button(ICON_ZAP "  Disparar")) {
                events.emplace_back(cursor,Json{{"fire",it.key()}});
                asking = true;
            }
        } else if (Json value = rehearsed(it.key(),*it); valueField(kind,value)) {
            if (!events.empty() && events.back().first == cursor && field(events.back().second,"set").contains(it.key()))
                events.back().second["set"][it.key()] = std::move(value);
            else events.emplace_back(cursor,Json{{"set",{{it.key(),std::move(value)}}}});
            asking = true;
        }
        ImGui::PopID();
    }
    ImGui::PopID();

    // A lista pode variar com a fase sem deslocar os campos em que se digitam os parâmetros.
    if (now.state.empty()) return;
    const auto& shot = shots[static_cast<Index>(cursor)];
    if (!shot.samples.empty()) {
        ImGui::TextDisabled("Fase da passada: %.0f %%",shot.phase*100);
        for (const auto& sample : shot.samples) {
            const auto* entry = clip(sample.clip);
            ImGui::TextWrapped("%.0f %% · %s",sample.weight*100,(entry ? text(*entry,"name") : sample.clip).c_str());
        }
    }
    if (!shot.overlays.empty()) {
        ui::band("Camadas de pose");
        const auto& layers = draft.at("layers");
        for (Index i = 0; i < shot.overlays.size(); ++i) {
            const auto& pose = shot.overlays[i];
            const auto& name = text(layers[i],"name");
            ImGui::TextWrapped("%s · %.0f %% · %.2f s",
                               (name.empty() ? text(layers[i],"id") : name).c_str(),pose.weight*100,pose.seconds);
            if (pose.adjusted.any()) {
                ImGui::TextWrapped("Ajustes ponderados (antes dos limites do corpo)");
                for (Index j = 0; j < animation::AdjustmentCount; ++j)
                    if (pose.adjusted.test(j)) ImGui::TextWrapped("%s: %+.2f",adjustmentLabels[j],pose.adjustments[j]);
            }
        }
    }
}

// Lista à esquerda.

void AnimationGraph::outline() {
    const float edge = ImGui::GetStyle().WindowPadding.x, side = ImGui::GetFrameHeight();
    ui::title("Controladores");
    ImGui::SameLine(ImGui::GetWindowWidth()-edge-side);
    ImGui::BeginDisabled(catalog.is_null());
    if (ui::choice(ICON_PLUS "##novo",false,{side,0})) requestNew();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Novo controlador");

    const std::string* next = nullptr;
    const char* mark = conflict ? "conflito" : changed ? "não aplicado" : "";
    ImGui::PushID("lista");
    if (!draft.is_null() && base.is_null()) {
        pushKey(controller);
        ui::row(name().c_str(),true,{.icon=ICON_WORKFLOW,.note=mark});
        ImGui::PopID();
    }
    const auto& rows = field(catalog,"controllers");
    for (const auto& row : rows) {
        const auto& id = text(row,"id");
        const bool on = id == controller && !(base.is_null() && !draft.is_null());
        ImGui::PushID("gravado");
        pushKey(id);
        if (ui::row(on && !draft.is_null() ? name().c_str() : text(row,"name").c_str(),on,{.icon=ICON_WORKFLOW,.note=on ? mark : ""}) && !on)
            next = &id;
        ImGui::SetItemTooltip("ID: %s",id.c_str());
        ImGui::PopID();
        ImGui::PopID();
    }
    ImGui::PopID();
    if (rows.empty() && draft.is_null() && !catalog.is_null()) ImGui::TextDisabled("Nenhum controlador ainda.");
    if (next) {
        if (changed) {
            wanted = *next;
            dialog = Dialog::Leave;
        } else open(*next);
    }
    if (draft.is_null()) return;
    parameters();
    rehearsal();
}

void AnimationGraph::requestNew() {
    if (!changed) {
        dialog = Dialog::Create;
        return;
    }
    wanted.clear();
    dialog = Dialog::Leave;
}

void AnimationGraph::parameters() {
    auto& specs = draft.at("parameters");
    ImGui::PushID("parametros");
    if (heading("Parâmetros","Novo parâmetro")) {
        parameterName.clear();
        parameterType = "trigger";
        ImGui::OpenPopup("##novo");
    }
    if (listPopup("##novo",300)) {
        ImGui::TextUnformatted("Nome do parâmetro");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = inputText("##nome","",parameterName,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ui::beginCombo("##tipo",labelOf(kinds,parameterType))) {
            for (const auto& kind : kinds) if (ImGui::Selectable(kind.label,parameterType == kind.id)) parameterType = kind.id;
            ImGui::EndCombo();
        }
        const char* problem = idProblem(parameterName,specs);
        ImGui::TextDisabled("%s",*problem ? problem : " ");
        ImGui::BeginDisabled(*problem);
        const bool apply = ui::primary("Criar") || (enter && !*problem);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancelar") || apply) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (apply) {
            specs[parameterName] = {{"type",parameterType}};
            touch();
        }
    }
    if (specs.empty()) ImGui::TextWrapped("Um parâmetro é o que o jogo informa para uma transição sair: um gatilho, um sim ou não ou um número.");
    const float side = ImGui::GetFrameHeight();
    std::string removed;
    for (auto it = specs.begin(); it != specs.end(); ++it) {
        const auto kind = text(*it,"type");
        pushKey(it.key());
        ui::label(it.key().c_str());
        if (kind == "trigger") ImGui::TextDisabled("Gatilho");
        else {
            ImGui::SetNextItemWidth(-(side+ImGui::GetStyle().ItemSpacing.x));
            const auto standard = zeroOf(kind);
            Json value = field(*it,"default");
            if (valueField(kind,value)) {
                assign(*it,"default",std::move(value),standard);
                touch();
            }
            ImGui::SetItemTooltip("Valor inicial · %s",labelOf(kinds,kind));
        }
        const bool conditionUses = std::ranges::any_of(draft.at("transitions"),[&](const Json& item) {
            return std::ranges::any_of(field(item,"when"),[&](const Json& condition) { return text(condition,"param") == it.key(); });
        });
        const bool blendUses = std::ranges::any_of(draft.at("states"),[&](const Json& item) {
            return it.key() == text(item,"speed") || it.key() == text(item,"direction");
        });
        const bool layerUses = std::ranges::any_of(field(draft,"layers"),[&](const Json& item) {
            return it.key() == text(item,"param");
        });
        ImGui::SameLine(ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x-side-
                        (ImGui::GetScrollMaxY() > 0 ? ImGui::GetStyle().ScrollbarSize : 0));
        ImGui::BeginDisabled(conditionUses || blendUses || layerUses);
        if (ui::choice(ICON_TRASH_2 "##remover",false,{side,0})) removed = it.key();
        ImGui::EndDisabled();
        explain(blendUses ? "Uma árvore usa este parâmetro. Troque o parâmetro na árvore antes de remover." :
                layerUses ? "Uma camada usa este parâmetro. Troque a influência antes de remover." :
                conditionUses ? "Uma transição usa este parâmetro. Tire a condição antes de remover." : "Remover parâmetro");
        ImGui::PopID();
    }
    if (!removed.empty()) {
        specs.erase(removed);
        touch();
    }
    ImGui::PopID();
}

// Faixa de ferramentas; verdadeiro quando o autor pede o outro modo.
bool AnimationGraph::tools(const Area& area) {
    if (!strip("##animacao_ferramentas",area)) return false;
    enum { Add, Order, Frame, Check, Discard, Revert, Again };
    const float edge = ImGui::GetCursorPosX(), gap = ImGui::GetStyle().ItemSpacing.x;
    const char* closed = draft.is_null() ? "Abra um controlador primeiro." : "";
    const Tool items[] = {
        {ICON_PLUS "  Adicionar estado",closed,"Espaço"},{ICON_LAYOUT_GRID "  Organizar",closed,""},
        {ICON_SCAN "  Enquadrar",closed,""},
        {ICON_LIST_CHECKS "  Conferir",closed,"Passa o rascunho pelo mesmo validador do jogo, sem gravar"},
        {ICON_X "  Descartar",changed ? "" : "Não há alterações.","Volta à última versão lida do projeto"},
        {ICON_UNDO_2 "  Desfazer gravação",changed ? "Aplique ou descarte o rascunho antes." : canRevert ? "" : "Nenhuma gravação para desfazer.",
         "Desfaz a última gravação das animações do projeto, inclusive a da Biblioteca"},
        {ICON_REFRESH_CW "  Reler","","Lê de novo os clipes e os controladores do projeto"}};
    constexpr const char* apply = ICON_SAVE "  Aplicar";
    const float right = area.size.x-edge-ui::buttonWidth(apply)-ui::px(6);
    const bool gameplay = modes(true);
    ImGui::SameLine(0,2*gap);
    if (!draft.is_null()) {
        ImGui::AlignTextToFramePadding();
        const float room = std::max(ui::px(40),(right-ImGui::GetCursorPosX())*.24f);
        const auto at = ImGui::GetCursorScreenPos();
        const float width = std::min(room,ImGui::CalcTextSize(name().c_str()).x);
        ui::clipped({at.x,at.y+ImGui::GetStyle().FramePadding.y},at.x+width,ImGui::GetColorU32(skin::chosen),name());
        ImGui::Dummy({width,ImGui::GetFrameHeight()});
        ImGui::SameLine();
        if (changed) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ui::notice,ICON_PENCIL " não aplicado");
            ImGui::SameLine(0,2*gap);
        }
    }
    const int picked = toolRow(items,right);
    ImGui::SameLine(std::max(right,ImGui::GetCursorPosX()));
    const char* why = *closed ? closed : !changed ? "Não há alterações." : conflict ? "O projeto tem outra versão deste controlador. Descarte o rascunho para lê-la." : "";
    ImGui::BeginDisabled(*why);
    if (ui::primary(apply)) saving = true;
    ImGui::EndDisabled();
    explain(*why ? why : "Grava o controlador no projeto (Ctrl+S)");
    ImGui::End();

    switch (picked) {
    case Add: adding = true; break;
    case Order:
        for (auto& item : draft.at("states")) item.erase("position");
        outdated = true;
        place();
        framing = touched = changed = true;
        break;
    case Frame: framing = true; break;
    case Check: act({{"op","controller-check"}}); break;
    case Discard:
        if (base.is_null() || conflict) { // Não há desfazer que traga este rascunho de volta.
            wanted = controller;
            dialog = Dialog::Leave;
        } else discard();
        break;
    case Revert: act({{"op","undo"}}); break;
    case Again:
        stale();
        say({},false);
        break;
    default: break;
    }
    return gameplay;
}

void AnimationGraph::dialogs(const Cast& cast) {
    constexpr const char *create = "##novo_controlador", *share = "##aplicar_controlador", *leave = "##descartar_controlador";
    if (const auto asked = std::exchange(dialog,Dialog::None); asked != Dialog::None) {
        if (asked == Dialog::Create) draftName.clear();
        ImGui::OpenPopup(asked == Dialog::Create ? create : asked == Dialog::Share ? share : leave);
    }
    ui::dialogBounds(360);
    if (ImGui::BeginPopup(create)) {
        ui::title("Novo controlador");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = inputText("##nome","Nome",draftName,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
        const bool blank = draftName.find_first_not_of(" \t") == draftName.npos;
        const auto stem = slug(draftName,"controlador");
        auto id = stem;
        for (int i = 2; known(id); ++i) id = stem+'-'+std::to_string(i);
        ImGui::TextDisabled("%s",blank ? "Informe um nome." : ("ID: "+id).c_str());
        ui::foot({"Cancelar","Criar"});
        const bool cancel = ui::choice("Cancelar");
        ImGui::SameLine();
        ImGui::BeginDisabled(blank);
        const bool apply = ui::primary("Criar") || (enter && !blank);
        ImGui::EndDisabled();
        if (cancel || apply) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (apply) this->create(id,draftName);
    }
    ui::dialogBounds(400);
    if (ImGui::BeginPopup(share)) {
        ui::title("Aplicar o controlador?");
        ImGui::TextWrapped("%s já está em uso. A mudança vale para todos eles:",name().c_str());
        if (ImGui::BeginChild("##quem",{0,0},ImGuiChildFlags_AutoResizeY)) users(cast.characters);
        ImGui::EndChild();
        ui::foot({"Cancelar","Confirmar"});
        const bool cancel = ui::choice("Cancelar");
        ImGui::SameLine();
        const bool apply = ui::primary("Confirmar");
        if (cancel || apply) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (apply) act({{"op","controller-apply"}});
    }
    ui::dialogBounds(400);
    if (ImGui::BeginPopup(leave)) {
        ui::title("Descartar o rascunho?");
        ImGui::TextWrapped("As mudanças em %s ainda não foram aplicadas e serão perdidas.",name().c_str());
        ui::foot({"Cancelar","Descartar"});
        const bool cancel = ui::choice("Cancelar");
        ImGui::SameLine();
        ui::redButton();
        const bool apply = ImGui::Button("Descartar");
        ImGui::PopStyleColor(4);
        if (cancel || apply) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (!apply) return;
        if (wanted.empty()) {
            close();
            dialog = Dialog::Create;
        } else if (wanted == controller) discard();
        else open(std::exchange(wanted,{}));
    }
}

// Quadro.

AnimationGraph::Curve AnimationGraph::curve(const Area& area, const Wire& wire) const {
    const auto &from = cards[wire.from], &to = cards[wire.to];
    const auto at = [&](float x, float y) { return screen(area,x,y); };
    const float lane = static_cast<float>(wire.lane);
    if (wire.from == wire.to) { // Laço por cima do cartão.
        const float y = from.y-52-30*lane;
        return {at(from.x+cardWidth*.85f,from.y),at(from.x+cardWidth*.95f,y),at(from.x+cardWidth*.42f,y),at(from.x+cardWidth*.52f,from.y)};
    }
    if (to.x+cardWidth+10 <= from.x) { // Volta por baixo dos dois.
        const float x0 = from.x+cardWidth*.4f, x1 = to.x+cardWidth*.6f, y0 = from.y+cardHeight, y1 = to.y+cardHeight;
        const float low = std::max(y0,y1)+48+30*lane;
        return {at(x0,y0),at(x0,low),at(x1,low),at(x1,y1)};
    }
    // As do mesmo par se alternam acima e abaixo da primeira.
    const float side = wire.lane%2 ? (lane+1)*.5f : -lane*.5f;
    const float y0 = from.y+cardHeight*.5f+6*side, y1 = to.y+cardHeight*.5f+6*side, spread = 27*side;
    if (to.x >= from.x+cardWidth+10) {
        const float x0 = from.x+cardWidth, x1 = to.x, bend = std::max(34.f,(x1-x0)*.45f);
        return {at(x0,y0),at(x0+bend,y0+spread),at(x1-bend,y1+spread),at(x1,y1)};
    }
    // Um sobre o outro: desce pela direita e sobe pela esquerda.
    const bool down = to.y >= from.y;
    const float x0 = from.x+(down ? cardWidth : 0), x1 = to.x+(down ? cardWidth : 0);
    const float x = down ? std::max(x0,x1)+100 : std::min(x0,x1)-100;
    // Na direita do destino fica a porta de saída dele: a ponta chega acima dela.
    const float end = down ? std::max(to.y+6,to.y+cardHeight*.5f-22-5*lane) : y1;
    return {at(x0,y0),at(x,y0+spread),at(x,end+spread),at(x1,end)};
}

Area AnimationGraph::pill(const Area& area, const Wire& wire) const {
    const auto line = curve(area,wire);
    const float unit = scale(), size = textSize*.84f*unit;
    const ImVec2 middle{(line.a.x+3*line.c.x+3*line.d.x+line.b.x)/8,(line.a.y+3*line.c.y+3*line.d.y+line.b.y)/8};
    const float width = std::min(190*unit,ImGui::GetFont()->CalcTextSizeA(size,FLT_MAX,0,wire.label.c_str()).x+12*unit), height = size+6*unit;
    return {{middle.x-width*.5f,middle.y-height*.5f},{width,height}};
}

Index AnimationGraph::cardAt(const Area& area, ImVec2 at) const {
    if (!area.contains(at)) return none;
    const auto p = point(area,at);
    for (Index i = cards.size(); i-- > 0;)
        if (p.x >= cards[i].x && p.y >= cards[i].y && p.x < cards[i].x+cardWidth && p.y < cards[i].y+cardHeight) return i;
    return none;
}

void AnimationGraph::spawnAt(const Area& area, bool cursorToo) {
    const auto mouse = ImGui::GetIO().MousePos;
    if (cursorToo && area.contains(mouse)) {
        const auto at = point(area,mouse);
        spawnX = at.x;
        spawnY = at.y;
    } else {
        spawnX = panX+area.size.x*.5f/scale()-cardWidth*.5f;
        spawnY = panY+area.size.y*.5f/scale()-cardHeight*.5f;
    }
    picking = true;
}

void AnimationGraph::canvas(const Area& area) {
    const auto& io = ImGui::GetIO();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape,false) && (moving || !pendingFrom.empty())) {
        moving = pulling = false;
        pendingFrom.clear();
        outdated = escapeUsed = true; // Os lugares gravados no rascunho voltam a valer.
        ImGui::ClearActiveID();
        describe();
    }
    if (moving && !ImGui::IsMouseDown(0)) {
        place();
        moving = false;
        touched = changed = true;
    }
    if (std::exchange(framing,false) && !cards.empty()) {
        ImVec2 low{cards[0].x,cards[0].y}, high = low;
        for (const auto& card : cards) {
            low = {std::min(low.x,card.x),std::min(low.y,card.y)};
            high = {std::max(high.x,card.x+cardWidth),std::max(high.y,card.y+cardHeight)};
        }
        fit(area.size,{low.x,low.y-60},{high.x,high.y+60}); // Espaço para os laços e as voltas.
    }
    navigate(area);
    const float unit = scale(), right = area.at.x+area.size.x, bottom = area.at.y+area.size.y;
    auto& nav = *ImGui::GetCurrentContext();
    const bool keyboard = (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) != 0 && nav.NavWindow == ImGui::GetCurrentWindow();
    const bool steered = steering();
    if (steered && nav.NavJustMovedToId != 0) for (const auto& card : cards) {
        if (!arrived(card.id)) continue;
        const auto a = screen(area,card.x,card.y);
        if (a.x < area.at.x || a.y < area.at.y || a.x+cardWidth*unit > right || a.y+cardHeight*unit > bottom)
            centerOn(area.size,card.x+cardWidth*.5f,card.y+cardHeight*.5f);
        break;
    }
    const auto entered = [&] {
        return steered && ImGui::IsItemFocused() &&
               (!ImGui::IsAnyItemActive() || (ImGui::IsItemActive() && nav.ActiveIdSource != ImGuiInputSource_Mouse)) &&
               (ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false));
    };
    // As mudanças esperam o fim do laço, que lê os cartões.
    std::string from, to;
    const auto aim = [&](const Card& card) { // Escolhe o cartão ou, com uma transição à espera, termina nele.
        if (pendingFrom.empty() || pulling) return chooseState(card.id);
        from = pendingFrom;
        to = card.id;
    };
    for (Index i = 0; i < cards.size(); ++i) {
        auto& card = cards[i];
        card.hovered = card.focused = card.port = false;
        const ImVec2 a = screen(area,card.x,card.y), size{cardWidth*unit,cardHeight*unit};
        // O arraste continua fora da tela, e a navegação chega aos cartões que estão fora dela.
        const bool visible = state == card.id || ImGui::IsRectVisible({a.x-6*unit,a.y},{a.x+size.x+12*unit,a.y+size.y});
        if (!visible && !keyboard) continue;
        pushKey(card.id);
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##no",size,ImGuiButtonFlags_EnableNav);
        card.hovered = ImGui::IsItemHovered();
        card.focused = steered && ImGui::IsItemFocused();
        if (entered()) aim(card);
        if (nav.ActiveIdSource == ImGuiInputSource_Mouse) {
            if (ImGui::IsItemActivated()) {
                aim(card);
                grabX = (io.MousePos.x-a.x)/unit;
                grabY = (io.MousePos.y-a.y)/unit;
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0,3) && from.empty()) {
                moving = true;
                card.x = std::round(panX+(io.MousePos.x-area.at.x)/unit-grabX);
                card.y = std::round(panY+(io.MousePos.y-area.at.y)/unit-grabY);
            }
        }
        if (ImGui::BeginItemTooltip()) {
            ImGui::TextUnformatted(card.name.c_str());
            ImGui::TextDisabled("ID: %s",card.id.c_str());
            ImGui::Text("%s · %s",lookOf(card.kind).label,card.detail.c_str());
            if (card.lost) ImGui::TextColored(ui::warning,"%s",card.timing.empty() ? "Escolha o que este estado toca." : card.timing.c_str());
            ImGui::EndTooltip();
        }
        if (visible) {
            ImGui::SetCursorScreenPos({a.x+size.x-10*unit,a.y+size.y*.5f-13*unit});
            ImGui::InvisibleButton("##saida",{22*unit,26*unit});
            card.port = ImGui::IsItemHovered() || pendingFrom == card.id;
            if (ImGui::IsItemActivated()) {
                if (pendingFrom.empty()) {
                    chooseState(card.id);
                    pendingFrom = card.id;
                    pulling = true;
                } else if (pendingFrom == card.id) pendingFrom.clear();
                else aim(card);
            }
            ImGui::SetItemTooltip("Arraste até o próximo estado, ou clique aqui e depois nele.");
        }
        ImGui::PopID();
    }
    ImGui::PushID("transicoes");
    for (Index i = 0; i < wires.size(); ++i) {
        auto& wire = wires[i];
        wire.hovered = false;
        if (wire.from == none || wire.to == none) continue;
        const auto label = pill(area,wire);
        if (!ImGui::IsRectVisible(label.at,{label.at.x+label.size.x,label.at.y+label.size.y})) continue;
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(label.at);
        const bool pressed = ImGui::InvisibleButton("##rotulo",{std::max(1.f,label.size.x),std::max(1.f,label.size.y)},ImGuiButtonFlags_EnableNav);
        wire.hovered = ImGui::IsItemHovered() || (steered && ImGui::IsItemFocused());
        if (entered() || (pressed && nav.ActiveIdSource == ImGuiInputSource_Mouse)) chooseTransition(i);
        ImGui::SetItemTooltip("%s para %s\n%s",cards[wire.from].name.c_str(),cards[wire.to].name.c_str(),wire.label.c_str());
        ImGui::PopID();
    }
    ImGui::PopID();

    Index target = none;
    const bool over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (!pendingFrom.empty() && over) target = cardAt(area,io.MousePos);
    if (pulling && !ImGui::IsMouseDown(0)) {
        pulling = false;
        // O clique simples na porta deixa a transição à espera; soltar um arraste no vazio desiste dela.
        const bool dragged = io.MouseDragMaxDistanceSqr[0] > 36;
        const bool home = target != none && cards[target].id == pendingFrom &&
                          io.MousePos.x > screen(area,cards[target].x+cardWidth-14,0).x;
        if (dragged && target == none) pendingFrom.clear();
        else if (dragged && !home) {
            from = pendingFrom;
            to = cards[target].id;
        }
    }
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
        if (ImGui::IsMouseClicked(0)) {
            if (pendingFrom.empty()) {
                state.clear();
                transition = none;
            } else if (!pulling) pendingFrom.clear();
        }
        if (ImGui::IsMouseReleased(1)) spawnAt(area,true);
    }
    if (!from.empty()) connect(from,to);

    if (ImGui::BeginDragDropTargetCustom({area.at,{right,bottom}},ImGui::GetID("##soltar"))) {
        constexpr auto flags = ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect;
        if (const auto* payload = ImGui::AcceptDragDropPayload("VENN_CLIP",flags)) {
            target = cardAt(area,io.MousePos);
            if (payload->IsDelivery()) {
                const std::string id(static_cast<const char*>(payload->Data));
                if (target != none) {
                    chooseState(cards[target].id);
                    auto& item = draft.at("states").at(state);
                    if (isBlend(text(item,"type"))) {
                        const auto* entry = clip(id);
                        if (entry && flagOf(*entry,"loop",false)) {
                            appendSample(item,id);
                            touch();
                        } else say("A árvore só usa clipes que repetem. Ative Repetir na Biblioteca.",true);
                    } else {
                        setSource(item,"clip",id);
                        touch();
                    }
                } else {
                    const auto at = point(area,io.MousePos);
                    addState("clip:"+id,at.x-cardWidth*.5f,at.y-headerHeight*.5f);
                }
                target = none;
            }
        }
        ImGui::EndDragDropTarget();
    }

    constexpr const char* popup = "##novo_estado";
    if (std::exchange(picking,false)) {
        box.open(sources());
        ImGui::OpenPopup(popup);
    }
    // O popup inteiro cabe na janela, mesmo aberto perto da borda.
    const auto spawn = screen(area,spawnX,spawnY);
    ImGui::SetNextWindowPos({std::max(0.f,std::min(spawn.x,io.DisplaySize.x-ui::px(430))),
                             std::max(0.f,std::min(spawn.y,io.DisplaySize.y-ui::px(360)))});
    if (listPopup(popup,420)) {
        if (const auto* entry = box.draw("Buscar clipe, automático ou subgrafo")) addState(entry->id,spawnX,spawnY);
        ImGui::EndPopup();
    }
    describe(); // O que mudou acima já aparece neste quadro.
    paint(area,target);
}

void AnimationGraph::paint(const Area& area, Index target) const {
    const float unit = scale(), line = textSize*unit;
    auto& list = *ImGui::GetWindowDrawList();
    const auto accent = ImGui::GetColorU32(ui::accent), muted = ImGui::GetColorU32(ImGuiCol_TextDisabled),
               ink = ImGui::GetColorU32(ImGuiCol_Text), warm = ImGui::GetColorU32(ui::notice), bad = ImGui::GetColorU32(ui::warning);
    const auto now = live();
    const auto active = [&](const Wire& wire) {
        return !now.from.empty() && cards[wire.from].id == now.from && cards[wire.to].id == now.to;
    };
    const auto tint = [&](Index i) {
        return active(wires[i]) ? warm : i == transition ? accent : ImGui::GetColorU32(wires[i].hovered ? skin::text : skin::dim);
    };
    ground(list,area,area);
    for (Index i = 0; i < wires.size(); ++i) {
        if (wires[i].from == none || wires[i].to == none) continue;
        const auto shape = curve(area,wires[i]);
        const auto [x0,x1] = std::minmax({shape.a.x,shape.b.x,shape.c.x,shape.d.x});
        const auto [y0,y1] = std::minmax({shape.a.y,shape.b.y,shape.c.y,shape.d.y});
        if (!ImGui::IsRectVisible({x0-8*unit,y0-8*unit},{x1+8*unit,y1+8*unit})) continue;
        const auto color = tint(i);
        const float width = std::max(1.f,(active(wires[i]) || i == transition ? 3.f : 2.f)*unit);
        // A ponta chega na direção em que a curva termina.
        ImVec2 way{shape.b.x-shape.d.x,shape.b.y-shape.d.y};
        const float length = std::max(1e-3f,std::hypot(way.x,way.y));
        way = {way.x/length,way.y/length};
        const ImVec2 neck{shape.b.x-way.x*10*unit,shape.b.y-way.y*10*unit};
        list.AddBezierCubic(shape.a,shape.c,shape.d,neck,color,width);
        list.AddTriangleFilled(shape.b,{neck.x-way.y*6*unit,neck.y+way.x*6*unit},{neck.x+way.y*6*unit,neck.y-way.x*6*unit},color);
    }
    for (Index i = 0; i < cards.size(); ++i) {
        const auto& card = cards[i];
        const ImVec2 a = screen(area,card.x,card.y), b{a.x+cardWidth*unit,a.y+cardHeight*unit};
        if (!ImGui::IsRectVisible({a.x-6*unit,a.y-24*unit},{b.x+12*unit,b.y})) continue;
        const auto& look = lookOf(card.kind);
        shell(list,a,b,{look.tone,card.lost ? bad : ImGui::GetColorU32(ImGuiCol_Border),card.hovered,state == card.id,card.focused});
        const auto label = [&](float x, float y, float end, ImU32 color, std::string_view value, ImFont* font = nullptr) {
            const ImVec4 clip{a.x,a.y,end,b.y};
            list.AddText(font,line,{x,y},color,value.data(),value.data()+value.size(),0,&clip);
        };
        const float small = line*.84f, side = ImGui::GetFont()->CalcTextSizeA(small,FLT_MAX,0,look.label).x;
        label(a.x+9*unit,a.y+6*unit,b.x,ImGui::GetColorU32(look.tone),look.icon);
        label(a.x+28*unit,a.y+6*unit,b.x-8*unit,ink,card.name,ui::type.bold);
        list.AddText(nullptr,small,{b.x-8*unit-side,a.y+7*unit+line},muted,look.label);
        label(a.x+28*unit,a.y+5*unit+line,b.x-14*unit-side,muted,card.id);
        const float row = a.y+(headerHeight+6)*unit;
        label(a.x+10*unit,row,b.x-12*unit,card.lost ? bad : ink,card.detail);
        label(a.x+10*unit,row+rowHeight*unit,b.x-12*unit,card.lost ? bad : muted,card.timing);
        if (card.entry) {
            constexpr const char* mark = ICON_FLAG " Entrada";
            list.AddText(nullptr,small,{a.x,a.y-small-4*unit},accent,mark);
        }
        // Estado do ensaio, também em texto; durante a mistura, os dois lados mostram quanto pesam.
        const bool on = card.id == now.state, leaving = card.id == now.from && now.weight < 1 && !on;
        if (on || leaving) {
            char weight[32];
            const float share = (on ? now.weight : 1-now.weight)*100;
            if (now.weight < 1) std::snprintf(weight,sizeof(weight),on ? "ativo %.0f %%" : "saindo %.0f %%",share);
            else std::snprintf(weight,sizeof(weight),"ativo");
            const float width = ui::type.bold->CalcTextSizeA(line,FLT_MAX,0,weight).x;
            const ImVec2 at{b.x-18*unit-width,row+rowHeight*unit};
            list.AddRectFilled({at.x-4*unit,at.y-unit},{b.x-14*unit,at.y+line+2*unit},ImGui::GetColorU32(skin::center),2);
            list.AddText(ui::type.bold,line,at,warm,weight);
            const float gap = 3*unit;
            if (on) list.AddRect({a.x-gap,a.y-gap},{b.x+gap,b.y+gap},warm,2*unit+gap,0,std::max(1.5f,2.5f*unit));
        }
        if (i == target) list.AddRect({a.x-2,a.y-2},{b.x+2,b.y+2},accent,2*unit,0,2.5f);
        const ImVec2 port{b.x,(a.y+b.y)*.5f};
        list.AddCircleFilled(port,5*unit,card.port ? accent : ImGui::GetColorU32(skin::center));
        list.AddCircle(port,5*unit,card.port ? accent : muted,0,1.5f);
    }
    const float small = textSize*.84f*unit;
    for (Index i = 0; i < wires.size(); ++i) {
        const auto& wire = wires[i];
        if (wire.from == none || wire.to == none) continue;
        const auto place = pill(area,wire);
        const ImVec2 a = place.at, b{a.x+place.size.x,a.y+place.size.y};
        if (!ImGui::IsRectVisible(a,{b.x,b.y+small+6*unit})) continue;
        const auto color = tint(i);
        list.AddRectFilled(a,b,ImGui::GetColorU32(i == transition ? skin::selection : skin::popup),3*unit);
        list.AddRect(a,b,color,3*unit,0,i == transition ? 2.f : 1.f);
        const ImVec4 clip{a.x,a.y,b.x-4*unit,b.y};
        list.AddText(nullptr,small,{a.x+6*unit,a.y+3*unit},i == transition ? ink : ImGui::GetColorU32(skin::soft),wire.label.c_str(),nullptr,0,&clip);
        if (!active(wire)) continue;
        char weights[48];
        if (now.weight < 1) std::snprintf(weights,sizeof(weights),"%.0f %% para %.0f %%",(1-now.weight)*100,now.weight*100);
        else std::snprintf(weights,sizeof(weights),"trocou");
        const float width = ImGui::GetFont()->CalcTextSizeA(small,FLT_MAX,0,weights).x;
        const ImVec2 at{(a.x+b.x-width)*.5f,b.y+3*unit};
        list.AddRectFilled({at.x-4*unit,at.y-unit},{at.x+width+4*unit,at.y+small+2*unit},ImGui::GetColorU32(skin::center),2);
        list.AddText(nullptr,small,at,warm,weights);
    }
    if (const auto mouse = ImGui::GetIO().MousePos; !pendingFrom.empty() && area.contains(mouse))
        if (const auto found = std::ranges::find(cards,pendingFrom,&Card::id); found != cards.end())
            wire(list,screen(area,found->x+cardWidth,found->y+cardHeight*.5f),mouse,accent);
}

// Avisos por cima do quadro, sem receber o mouse.
void AnimationGraph::overlay(const Area& area) const {
    auto& list = *ImGui::GetWindowDrawList();
    const float edge = ui::px(10), inside = ui::px(8);
    float y = area.at.y+edge;
    const auto banner = [&](const char* icon, const char* words, const ImVec4& tint) {
        const float mark = ui::px(22), wrap = std::max(1.f,std::min(area.size.x-2*(edge+inside)-mark,ui::px(620)));
        const auto size = ImGui::CalcTextSize(words,nullptr,false,wrap);
        const ImVec2 a{area.at.x+edge,y}, b{a.x+size.x+2*inside+mark,a.y+size.y+2*ui::px(5)};
        list.AddRectFilled(a,b,ImGui::GetColorU32(skin::rgb(0x15191c,.95f)),2);
        list.AddRect(a,b,ImGui::GetColorU32(tint),2);
        list.AddText({a.x+inside,a.y+ui::px(5)},ImGui::GetColorU32(tint),icon);
        list.AddText(nullptr,0,{a.x+inside+mark,a.y+ui::px(5)},ImGui::GetColorU32(skin::text),words,nullptr,wrap);
        y = b.y+ui::px(6);
    };
    if (conflict) banner(ICON_TRIANGLE_ALERT,"O projeto mudou por fora e tem outra versão deste controlador. Seu rascunho continua aqui; "
                                             "Descartar lê a versão gravada.",ui::notice);
    if (!message.empty()) banner(failed ? ICON_CIRCLE_ALERT : ICON_CHECK,message.c_str(),failed ? ui::warning : ui::accent);
    if (draft.is_null()) return;
    const std::string hint = pendingFrom.empty() ? plural(cards.size(),"nenhum estado","estado","estados")+" · "+
                                                       plural(wires.size(),"nenhuma transição","transição","transições") :
                                                   stateName(draft,pendingFrom)+": escolha o estado de destino. Esc cancela.";
    ui::chip(list,{area.at.x+edge,area.at.y+area.size.y-edge-ImGui::GetFrameHeight()},ICON_WORKFLOW,hint.c_str(),
             pendingFrom.empty() ? skin::soft : skin::text);
}

// Inspetor.

void AnimationGraph::inspector(const Cast& cast) {
    // O ID digitado vale mesmo se o autor escolheu outro estado sem sair do campo.
    if (idOwner != state) {
        const auto& states = draft.at("states");
        if (!idOwner.empty() && idText != idOwner && states.contains(idOwner) && !*idProblem(idText,states))
            renameState(std::string(idOwner),std::string(idText));
        idOwner = idText = state;
    }
    if (!state.empty()) stateForm();
    else if (transition != none) transitionForm();
    else controllerForm(cast);
}

void AnimationGraph::stateForm() {
    const std::string id = state;
    auto& states = draft.at("states");
    auto& item = states.at(id);
    std::string type = text(item,"type");
    const auto& look = lookOf(type);
    const bool entry = text(draft,"entry") == id;
    pushKey(id);
    ui::headline(look.icon,stateName(draft,id).c_str(),entry ? "Estado de entrada" : "Estado");
    ui::label("Nome");
    if (nameField(item)) touch();
    ui::label("ID");
    inputText("##id","",idText);
    const char* problem = idText == id ? "" : idProblem(idText,states);
    if (ImGui::IsItemDeactivated()) {
        const auto wantedId = *problem ? id : idText;
        idText = wantedId;
        if (wantedId != id) {
            renameState(id,wantedId);
            idOwner = state;
            ImGui::PopID();
            return;
        }
    }
    if (*problem) issue(problem);
    ui::label("Tipo");
    if (ui::beginCombo("##tipo",look.label)) {
        for (const auto& option : looks) if (ImGui::Selectable(option.label,type == option.type) && type != option.type) {
            type = option.type;
            setSource(item,type,{});
            touch();
        }
        ImGui::EndCombo();
    }
    if (type == "clip" || type == "graph") {
        const bool clipped = type == "clip";
        const std::string source = text(item,type.c_str());
        const auto* found = clipped ? clip(source) : nullptr;
        const bool lost = clipped ? !found : !known(source);
        ui::label(clipped ? "Clipe" : "Controlador");
        ImGui::PushID("fonte");
        const auto shown = source.empty() ? std::string("Escolher") : found ? text(*found,"name") : clipped ? source : controllerName(source);
        if (const auto* chosen = pick(box,shown,clipped ? "Buscar por nome ou ID" : "Buscar controlador",[&] { return sources(type); })) {
            setSource(item,type,chosen->id.substr(chosen->id.find(':')+1));
            touch();
        }
        ImGui::PopID();
        if (!source.empty() && lost) issue(clipped ? "Este clipe está ausente da biblioteca. Escolha outro ou importe-o de novo." :
                                                     "Este controlador está ausente do projeto. Escolha outro.");
        else if (found) ImGui::TextDisabled("%s · %.2f s%s",source.c_str(),numberOf(*found,"duration"),flagOf(*found,"loop",false) ? " · repete" : "");
    } else if (isBlend(type)) blendForm(item,type == "blend2d");
    else ImGui::TextWrapped("O personagem segue o movimento automático do jogo.");
    if (ui::act("Tornar entrada",entry ? "Este já é o estado de entrada." : "","O controlador começa neste estado",-FLT_MIN)) {
        draft["entry"] = id;
        touch();
    }
    ui::band("Transições que saem");
    const auto& list = draft.at("transitions");
    Index chosen = none;
    bool any = false;
    for (Index i = 0; i < list.size(); ++i) {
        if (text(list[i],"from") != id) continue;
        any = true;
        ImGui::PushID(static_cast<int>(i));
        const auto label = transitionText(list[i]);
        if (ui::row(stateName(draft,text(list[i],"to")).c_str(),false,{.icon=ICON_ARROW_RIGHT})) chosen = i;
        ImGui::SetItemTooltip("%s",label.c_str());
        ImGui::TextDisabled("%s",label.c_str());
        ImGui::PopID();
    }
    if (!any) ImGui::TextDisabled("Nenhuma: o estado não sai sozinho.");
    ui::label("Nova para");
    if (const auto to = stateCombo("##nova","Escolher estado",{}); !to.empty()) connect(id,to);
    else if (chosen != none) chooseTransition(chosen);
    ImGui::Dummy({0,ui::px(6)});
    if (ui::act(ICON_TRASH_2 "  Apagar estado",draft.at("states").size() < 2 ? "O último estado não pode ser apagado." : "",
                "Apaga também as transições dele",-FLT_MIN)) removeState(id);
    ImGui::PopID();
}

void AnimationGraph::blendForm(Json& item, bool directional) {
    const auto& specs = draft.at("parameters");
    const auto axis = [&](const char* field, const char* label, const char* other) {
        const auto& current = text(item,field), &used = text(item,other);
        ui::label(label);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (!ui::beginCombo(field,current.empty() ? "Escolher parâmetro decimal" : current.c_str())) return;
        bool any = false;
        const std::string* selected = nullptr;
        for (auto it = specs.begin(); it != specs.end(); ++it) {
            if (text(*it,"type") != "float" || it.key() == used) continue;
            any = true;
            if (ImGui::Selectable(it.key().c_str(),it.key() == current) && it.key() != current) selected = &it.key();
        }
        if (!any) ImGui::TextDisabled("Crie um parâmetro Decimal na lista à esquerda.");
        ImGui::EndCombo();
        if (selected) {
            item[field] = *selected;
            touch();
        }
    };
    axis("speed","Velocidade (m/s)","direction");
    if (directional) {
        axis("direction","Direção (graus)","speed");
        ImGui::TextWrapped("0° frente, 90° direita, 180° trás, −90° esquerda. O repouso não tem direção.");
    }
    ui::band("Amostras");
    ImGui::TextWrapped("Use uma amostra a 0 m/s para o repouso. Os clipes repetem e começam no mesmo ponto da passada.");
    auto& samples = item.at("samples");
    Index remove = none;
    for (Index i = 0; i < samples.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        auto& row = samples[i];
        ui::label("Clipe");
        const auto& clipId = text(row,"clip");
        const auto* found = clip(clipId);
        const auto shown = found ? text(*found,"name") : clipId.empty() ? "Escolher clipe" : clipId;
        if (const auto* chosen = pick(box,shown,"Buscar clipe que repete",[&] { return sources("clip",true); })) {
            row["clip"] = chosen->id.substr(chosen->id.find(':')+1);
            touch();
        } else if (!clipId.empty() && (!found || !flagOf(*found,"loop",false))) {
            issue("Escolha um clipe que repete ou confira a Biblioteca.");
        }
        double speed = numberOf(row,"speed");
        ui::label("Velocidade (m/s)");
        if (ImGui::InputDouble("##speed",&speed,0,0,"%.4g") && std::isfinite(speed)) {
            speed = std::max(0.,speed);
            row["speed"] = speed;
            if (speed == 0.) row.erase("direction");
            else if (directional && !row.contains("direction")) row["direction"] = 0.;
            touch();
        }
        if (directional && speed > 0.) {
            double direction = numberOf(row,"direction");
            ui::label("Direção (graus)");
            if (ImGui::InputDouble("##direction",&direction,0,0,"%.4g") && std::isfinite(direction)) {
                row["direction"] = direction;
                touch();
            }
        }
        if (ImGui::SmallButton(ICON_TRASH_2 "  Tirar amostra")) remove = i;
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove != none) {
        eraseAt(samples,remove);
        touch();
    }
    if (ImGui::Button(ICON_PLUS "  Adicionar amostra",{-FLT_MIN,0})) {
        appendSample(item);
        touch();
    }
}

void AnimationGraph::transitionForm() {
    auto& list = draft.at("transitions");
    auto& item = list[transition];
    ImGui::PushID("transicao");
    ImGui::PushID(static_cast<int>(transition));
    const auto from = text(item,"from"), to = text(item,"to");
    ui::headline(ICON_ARROW_RIGHT,(stateName(draft,from)+" para "+stateName(draft,to)).c_str(),"Transição");
    ui::label("Origem");
    if (auto chosen = stateCombo("##origem",stateName(draft,from),from); !chosen.empty()) {
        item["from"] = std::move(chosen);
        touch();
    }
    ui::label("Destino");
    if (auto chosen = stateCombo("##destino",stateName(draft,to),to); !chosen.empty()) {
        item["to"] = std::move(chosen);
        touch();
    }
    conditions(item);
    ui::band("Passagem");
    const auto option = [&](const char* text, const char* key, bool standard, const char* why, const char* hint) {
        bool on = flagOf(item,key,standard);
        ImGui::BeginDisabled(*why);
        if (ui::checkbox(text,&on)) {
            assign(item,key,on,standard);
            touch();
        }
        ImGui::EndDisabled();
        explain(*why ? why : hint);
    };
    const bool clipped = text(field(draft.at("states"),text(item,"from")),"type") == "clip", waits = flagOf(item,"wait_end",false);
    option("Esperar fim do clipe","wait_end",false,clipped || waits ? "" : "Só um estado de clipe tem fim para esperar.",
           "Sai quando o clipe termina ou, se ele repete, na virada do ciclo");
    if (!clipped && waits) issue("A origem não é um clipe: desmarque a espera pelo fim.");
    const auto cyclic = [&](const std::string& id) {
        const auto& state = field(draft.at("states"),id);
        const auto& type = text(state,"type");
        if (isBlend(type)) return std::ranges::any_of(field(state,"samples"),[](const Json& sample) {
            return numberOf(sample,"speed") > 0.;
        });
        if (type != "clip") return type == "graph"; // O validador resolve os estados do subgrafo.
        const auto* source = clip(text(state,"clip"));
        return source && flagOf(*source,"loop",false);
    };
    option("Sincronizar passada","sync",false,
           flagOf(item,"sync",false) || (cyclic(text(item,"from")) && cyclic(text(item,"to"))) ? "" :
           "A origem e o destino precisam de um ciclo de passada.",
           "O destino começa na fase da passada que está saindo.");
    ui::label("Duração (s)");
    double duration = numberOf(item,"duration");
    if (ImGui::InputDouble("##duracao",&duration,0,0,"%.3g") && std::isfinite(duration)) {
        item["duration"] = std::max(0.,duration);
        touch();
    }
    ImGui::SetItemTooltip("Tempo da mistura entre os dois estados; 0 troca de uma vez.");
    ui::label("Curva");
    const bool linear = text(item,"curve") == "linear";
    if (ui::beginCombo("##curva",linear ? "Linear" : "Suave")) {
        for (const bool straight : {false,true}) if (ImGui::Selectable(straight ? "Linear" : "Suave",straight == linear) && straight != linear) {
            assign(item,"curve",straight ? "linear" : "smooth","smooth");
            touch();
        }
        ImGui::EndCombo();
    }
    option("Interrompível","interruptible",true,"","Desmarcada, nada sai do destino até a mistura acabar");
    ui::label("Prioridade");
    int priority = static_cast<int>(numberOf(item,"priority"));
    if (ImGui::InputInt("##prioridade",&priority)) {
        assign(item,"priority",priority,0);
        touch();
    }
    ImGui::SetItemTooltip("Quando duas transições podem sair, vence a maior.");

    // Só as que saem do mesmo estado disputam a ordem.
    const auto& source = text(item,"from");
    Index before = none, after = none, rank = 1;
    for (Index i = 0; i < list.size(); ++i) {
        if (i == transition || text(list[i],"from") != source) continue;
        if (i < transition) {
            before = i;
            ++rank;
        } else if (after == none) after = i;
    }
    ui::label("Desempate");
    const float half = (ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f;
    Index other = none;
    if (ui::act("Subir",before == none ? "Já é a primeira deste estado." : "","Na mesma prioridade, vence a primeira",half)) other = before;
    ImGui::SameLine();
    if (ui::act("Descer",after == none ? "Já é a última deste estado." : "","Na mesma prioridade, vence a primeira",half)) other = after;
    ImGui::TextDisabled("%zuª transição de %s",rank,stateName(draft,source).c_str());
    if (other != none) {
        std::swap(list[transition],list[other]);
        transition = other;
        touch();
    }
    ImGui::Dummy({0,ui::px(6)});
    if (ImGui::Button(ICON_TRASH_2 "  Apagar transição",{-FLT_MIN,0})) eraseChosen();
    ImGui::PopID();
    ImGui::PopID();
}

void AnimationGraph::conditions(Json& item) {
    const auto& specs = draft.at("parameters");
    ImGui::PushID("condicoes");
    ui::band("Condições");
    Index removed = none;
    const auto count = field(item,"when").size();
    if (!count) ImGui::TextWrapped("%s",flagOf(item,"wait_end",false) ? "Nenhuma: sai quando o clipe termina." : "Nenhuma: sai assim que puder.");
    const auto choose = [&](const char* id, const char* shown, const std::string& current) {
        const std::string* chosen = nullptr;
        if (!ui::beginCombo(id,shown)) return chosen;
        for (auto it = specs.begin(); it != specs.end(); ++it) {
            pushKey(it.key());
            if (ImGui::Selectable(it.key().c_str(),it.key() == current) && it.key() != current) chosen = &it.key();
            ImGui::PopID();
        }
        ImGui::EndCombo();
        return chosen;
    };
    const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    for (Index i = 0; i < count; ++i) {
        auto& condition = item["when"][i];
        const std::string param = text(condition,"param"), kind = text(field(specs,param),"type");
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(-(side+gap));
        if (const auto* chosen = choose("##parametro",param.c_str(),param)) {
            condition = conditionOn(*chosen,text(field(specs,*chosen),"type"));
            touch();
            ImGui::SameLine();
            ImGui::Dummy({side,side});
            ImGui::PopID();
            continue;
        }
        ImGui::SameLine();
        if (ui::choice(ICON_TRASH_2 "##tirar",false,{side,0})) removed = i;
        ImGui::SetItemTooltip("Tirar condição");
        if (kind.empty()) issue("Este parâmetro não existe mais.");
        else if (kind == "trigger") ImGui::TextDisabled("Sai quando o gatilho é disparado.");
        else {
            const std::string op = text(condition,"op");
            ImGui::SetNextItemWidth(std::floor((ImGui::GetContentRegionAvail().x-gap)*.58f));
            if (ui::beginCombo("##operador",labelOf(operators,op))) {
                for (const auto& option : operatorsOf(kind)) if (ImGui::Selectable(option.label,op == option.id) && op != option.id) {
                    condition["op"] = option.id;
                    touch();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (valueField(kind,condition["value"])) touch();
            if (kind == "bool") {
                ImGui::SameLine();
                ImGui::TextUnformatted(flagOf(condition,"value",false) ? "Sim" : "Não");
            }
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(specs.empty());
    ImGui::SetNextItemWidth(-FLT_MIN);
    const auto* added = choose("##adicionar","Adicionar condição",{});
    ImGui::EndDisabled();
    if (specs.empty()) explain("Crie um parâmetro na lista à esquerda primeiro.");
    if (added) {
        auto& when = item["when"];
        if (!when.is_array()) when = Json::array();
        when.push_back(conditionOn(*added,text(field(specs,*added),"type")));
        touch();
    } else if (removed != none) {
        eraseAt(item["when"],removed);
        if (item["when"].empty()) item.erase("when");
        touch();
    }
    ImGui::PopID();
}

void AnimationGraph::controllerForm(const Cast& cast) {
    pushKey(controller);
    ui::headline(ICON_WORKFLOW,name().c_str(),"Controlador de animação");
    ImGui::TextDisabled("ID: %s",controller.c_str());
    ui::label("Nome");
    if (nameField(draft)) touch();
    ui::label("Entrada");
    const auto entry = text(draft,"entry");
    if (auto chosen = stateCombo("##entrada",stateName(draft,entry),entry); !chosen.empty()) {
        draft["entry"] = std::move(chosen);
        touch();
    }
    ImGui::TextWrapped("Selecione um estado ou uma transição no quadro para editar.");
    if (ui::section("Camadas de pose",false)) layersForm();
    if (ui::section("Quem usa")) {
        if (shared()) users(cast.characters);
        else ImGui::TextDisabled("Ninguém ainda.");
    }
    if (ui::section("Vínculos")) bindings(cast);
    ImGui::PopID();
}

void AnimationGraph::layersForm() {
    ImGui::TextWrapped("As camadas entram na ordem abaixo, sobre a pose do estado. Não alteram quadril nem pernas.");
    const Index count = field(draft,"layers").size();
    Index removed = none, moveFrom = none, moveTo = none;
    for (Index i = 0; i < count; ++i) {
        auto& row = draft["layers"][i];
        const auto& id = text(row,"id"), &name = text(row,"name");
        pushKey(id);
        const auto* title = name.empty() ? id.c_str() : name.c_str();
        if (ImGui::TreeNode("##camada","%s",title)) {
            ImGui::TextDisabled("ID: %s",id.c_str());
            layerForm(row);
            bool singleLine;
            const float width = ui::actionWidth({"Subir","Descer"},singleLine);
            if (ui::act("Subir",i == 0 ? "Já é a primeira camada." : "","Aplicar antes da camada anterior",width)) {
                moveFrom = i;
                moveTo = i-1;
            }
            if (singleLine) ImGui::SameLine();
            if (ui::act("Descer",i+1 == count ? "Já é a última camada." : "","Aplicar depois da camada seguinte",width)) {
                moveFrom = i;
                moveTo = i+1;
            }
            if (ImGui::SmallButton(ICON_TRASH_2 "  Tirar camada")) removed = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removed != none) {
        auto& layers = draft["layers"];
        eraseAt(layers,removed);
        if (layers.empty()) draft.erase("layers");
        touch();
    } else if (moveFrom != none) {
        auto& layers = draft["layers"];
        std::swap(layers[moveFrom],layers[moveTo]);
        touch();
    }

    ui::label("Nome da nova camada");
    const bool enter = inputText("##nome-camada","Ex. Carregar",layerName,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    const bool named = layerName.find_first_not_of(" \t") != std::string::npos;
    ImGui::BeginDisabled(!named);
    const bool add = ImGui::Button(ICON_PLUS "  Adicionar camada",{-FLT_MIN,0}) || (named && enter);
    ImGui::EndDisabled();
    if (!add) return;
    const auto stem = slug(layerName,"camada");
    auto id = stem;
    auto& layers = draft["layers"];
    if (layers.is_null()) layers = Json::array();
    for (unsigned suffix = 2; std::ranges::any_of(layers,[&](const Json& row) { return text(row,"id") == id; }); ++suffix)
        id = stem + "-" + std::to_string(suffix);
    layers.push_back({{"id",std::move(id)},{"name",std::move(layerName)},{"clip",""},
                      {"mode","override"},{"mask",{{"bracos",1.}}}});
    layerName.clear();
    touch();
}

void AnimationGraph::layerForm(Json& layer) {
    ui::label("Nome");
    if (nameField(layer)) touch();
    const auto chooseClip = [&](const char* label, Json& row) {
        ImGui::PushID(label);
        ui::label(label);
        const auto& id = text(row,"clip");
        const auto* found = clip(id);
        const auto* shown = found ? text(*found,"name").c_str() : id.empty() ? "Escolher clipe" : id.c_str();
        if (const auto* chosen = pick(box,shown,"Buscar clipe",[&] { return sources("clip"); })) {
            row["clip"] = chosen->id.substr(chosen->id.find(':')+1);
            touch();
        } else if (!id.empty() && !found) issue("O clipe não está na Biblioteca.");
        ImGui::PopID();
    };
    chooseClip("Clipe",layer);

    ui::label("Composição");
    bool additive = text(layer,"mode") == "additive";
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui::beginCombo("##modo",layerModes[additive].label)) {
        for (const auto& mode : layerModes) {
            if (ImGui::Selectable(mode.label,text(layer,"mode") == mode.id) && text(layer,"mode") != mode.id) {
                layer["mode"] = mode.id;
                additive = text(layer,"mode") == "additive";
                if (additive) layer["reference"] = {{"clip",text(layer,"clip")}};
                else {
                    layer.erase("reference");
                    layer.erase("adjustments");
                }
                touch();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Sobrepor não usa referência nem ajustes de rosto e respiração.");

    if (additive) {
        auto& reference = layer.at("reference");
        chooseClip("Clipe de referência",reference);
        double seconds = numberOf(reference,"seconds");
        ui::label("Instante da referência (s)");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputDouble("##instante",&seconds,0,0,"%.4g") && std::isfinite(seconds)) {
            assign(reference,"seconds",std::max(0.,seconds),0.);
            touch();
        }
        ImGui::SetItemTooltip("A camada soma a diferença entre o clipe e esta pose.");

        ui::band("Rosto e respiração");
        ImGui::TextWrapped("Ajustes assinados, misturados pelo peso atual da camada. Zero mantém a base do corpo.");
        for (Index i = 0; i < animation::AdjustmentCount; ++i) {
            const auto& channel = animation::AdjustmentChannels[i];
            ImGui::PushID(channel.id);
            ui::label(adjustmentLabels[i]);
            float value = static_cast<float>(numberOf(field(layer,"adjustments"),channel.id));
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderFloat("##ajuste",&value,-channel.limit,channel.limit,"%+.2f",ImGuiSliderFlags_AlwaysClamp)) {
                auto& adjustments = layer["adjustments"];
                if (adjustments.is_null()) adjustments = Json::object();
                assign(adjustments,channel.id,value,0.f);
                if (adjustments.empty()) layer.erase("adjustments");
                touch();
            }
            ImGui::PopID();
        }
    }

    ui::label("Peso máximo");
    float weight = static_cast<float>(numberOf(layer,"weight",1));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##peso",&weight,0.f,1.f,"%.2f",ImGuiSliderFlags_AlwaysClamp)) {
        assign(layer,"weight",weight,1.f);
        touch();
    }
    ui::label("Influência");
    const auto& current = text(layer,"param");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui::beginCombo("##influencia",current.empty() ? "Sem parâmetro" : current.c_str())) {
        if (ImGui::Selectable("Sem parâmetro",current.empty()) && !current.empty()) {
            layer.erase("param");
            touch();
        }
        const auto& parameters = draft.at("parameters");
        for (auto it = parameters.begin(); it != parameters.end(); ++it) {
            const auto& type = text(*it,"type");
            if (type != "bool" && type != "float") continue;
            const bool on = it.key() == text(layer,"param");
            if (ImGui::Selectable(it.key().c_str(),on) && !on) {
                layer["param"] = it.key();
                touch();
            }
        }
        ImGui::EndCombo();
    }
    ui::label("Tempo para variar o peso (s)");
    double fade = numberOf(layer,"fade",.25);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputDouble("##tempo",&fade,0,0,"%.4g") && std::isfinite(fade)) {
        assign(layer,"fade",std::max(0.,fade),.25);
        touch();
    }

    ui::band("Máscara");
    ImGui::TextWrapped("Uma região mais específica substitui a geral. Peso 0 exclui a região.");
    auto& mask = layer.at("mask");
    for (const auto& region : regions) {
        if (!mask.contains(region.id)) continue;
        ImGui::PushID(region.id);
        ui::label(region.label);
        const float side = ImGui::GetFrameHeight();
        ImGui::SetNextItemWidth(-(side+ImGui::GetStyle().ItemSpacing.x));
        float value = static_cast<float>(numberOf(mask,region.id));
        if (ImGui::SliderFloat("##regiao",&value,0.f,1.f,"%.2f",ImGuiSliderFlags_AlwaysClamp)) {
            mask[region.id] = value;
            touch();
        }
        ImGui::SameLine();
        if (ui::choice(ICON_TRASH_2 "##tirar",false,{side,side})) {
            mask.erase(region.id);
            touch();
        }
        ImGui::SetItemTooltip("Remover região da máscara");
        ImGui::PopID();
    }
    if (mask.size() == std::size(regions)) return;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui::beginCombo("##mais-regiao","Incluir região")) {
        for (const auto& region : regions) if (!mask.contains(region.id) && ImGui::Selectable(region.label)) {
            mask[region.id] = 1.;
            touch();
        }
        ImGui::EndCombo();
    }
}

void AnimationGraph::bindings(const Cast& cast) {
    if (base.is_null()) return ImGui::TextWrapped("Aplique o controlador antes de vinculá-lo: o vínculo usa a versão gravada.");
    if (changed) return ImGui::TextWrapped("Aplique ou descarte o rascunho antes de vincular: o vínculo usa a versão gravada.");
    if (cast.characters.empty()) return ImGui::TextWrapped("O elenco do projeto não está carregado.");
    const auto& stored = field(catalog,"bindings");
    const auto &models = field(stored,"models"), &instances = field(stored,"instances");
    const auto character = [&](std::string_view id) {
        const auto found = std::ranges::find(cast.characters,id,&CharacterInfo::id);
        return found == cast.characters.end() ? nullptr : &*found;
    };
    const auto follows = [&](const std::string& id) {
        return id.empty() ? std::string("movimento automático") : controllerName(id);
    };
    if (!character(modelId)) {
        const auto user = std::ranges::find_if(cast.characters,[&](const CharacterInfo& entry) {
            return text(field(models,entry.id),"controller") == controller;
        });
        modelId = cast.chosen && character(cast.chosen->model) ? std::string(cast.chosen->model) :
                  user != cast.characters.end() ? user->id : cast.characters.front().id;
        orderRead = false;
    }
    ImGui::PushID("modelo");
    ui::group("Todos de um modelo");
    ui::label("Modelo");
    if (ui::beginCombo("##modelo",character(modelId)->name.c_str())) {
        for (const auto& entry : cast.characters) {
            pushKey(entry.id);
            if (ImGui::Selectable(entry.name.c_str(),entry.id == modelId) && entry.id != modelId) {
                modelId = entry.id;
                orderRead = false;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const auto& row = field(models,modelId);
    const auto& written = field(row,"profiles");
    if (!orderRead) {
        order.clear();
        for (const auto& id : written) order.push_back(text(id));
        orderRead = true;
    }
    const std::string current = text(row,"controller");
    ImGui::TextWrapped("Controlador atual: %s",follows(current).c_str());

    ImGui::TextUnformatted("Perfis de retargeting, por ordem de escolha");
    const auto profile = [&](const std::string& id) -> const std::string& {
        const auto& title = text(field(profiles,id),"name");
        return title.empty() ? id : title;
    };
    const float side = ImGui::GetFrameHeight();
    Index removed = none, raised = none;
    for (Index i = 0; i < order.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(i == 0);
        if (ImGui::Button("Subir")) raised = i;
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ui::choice(ICON_X "##tirar",false,{side,0})) removed = i;
        ImGui::SetItemTooltip("Tirar este perfil do modelo");
        ImGui::SameLine();
        ImGui::TextWrapped("%s",profile(order[i]).c_str());
        if (!profiles.contains(order[i])) issue("Este perfil não existe mais.");
        ImGui::PopID();
    }
    if (raised != none) std::swap(order[raised],order[raised-1]);
    else if (removed != none) order.erase(order.begin()+static_cast<std::ptrdiff_t>(removed));
    ImGui::BeginDisabled(profiles.empty());
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ui::beginCombo("##perfil","Adicionar perfil")) {
        for (auto it = profiles.begin(); it != profiles.end(); ++it) {
            if (std::ranges::find(order,it.key()) != order.end()) continue;
            pushKey(it.key());
            if (ImGui::Selectable(profile(it.key()).c_str())) order.push_back(it.key());
            ImGui::SetItemTooltip("ID: %s\nCorpo: %s",it.key().c_str(),text(*it,"body").c_str());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (profiles.empty()) explain("Crie um perfil na Biblioteca, em Experimentar em outro corpo.");
    if (order.empty()) issue("Sem perfil, os clipes não chegam ao corpo e o preparo do jogo recusa o vínculo.");

    bool any = false;
    for (const auto& npc : cast.npcs) {
        if (npc.model != modelId) continue;
        if (!std::exchange(any,true)) ImGui::TextUnformatted("NPCs deste modelo no lugar aberto");
        const auto own = instances.find(npc.id);
        ImGui::Bullet();
        ImGui::TextWrapped("%.*s: %s",static_cast<int>(npc.name.size()),npc.name.data(),
                           own == instances.end() ? "muda com o modelo" : ("vínculo próprio, "+follows(text(*own,"controller"))).c_str());
    }
    if (!any) ImGui::TextDisabled("Nenhum NPC deste modelo no lugar aberto.");
    const bool ordered = written.size() == order.size() && std::equal(order.begin(),order.end(),written.begin(),
        [](const std::string& a, const Json& b) { return a == text(b); });
    if (current != controller) ImGui::TextColored(ui::notice,"Vincular troca %s por %s.",follows(current).c_str(),name().c_str());
    const Json target{{"op","controller-bind"},{"model",modelId}};
    if (ui::act("Vincular ao modelo",current == controller && ordered ? "Este modelo já usa este controlador." : "",
                "Vale para todos os NPCs do modelo sem vínculo próprio",-FLT_MIN)) {
        act(target);
        job["controller"] = controller;
        job["profiles"] = order;
    }
    if (ui::act("Gravar só os perfis",ordered ? "Os perfis já estão gravados." : "","Para quando só um NPC do modelo usa o controlador",-FLT_MIN)) {
        act(target);
        job["profiles"] = order;
    }
    if (ui::act("Desligar no modelo",current.empty() ? "Este modelo já segue o movimento automático." : "",
                "Os NPCs do modelo voltam ao movimento automático",-FLT_MIN)) {
        act(target);
        job["controller"] = "";
    }
    ImGui::PopID();

    ImGui::PushID("npc");
    ui::group("NPC escolhido na cena");
    if (!cast.chosen) ImGui::TextWrapped("Escolha um NPC na aba Cena para vincular só ele.");
    else if (const auto& npc = *cast.chosen; !character(npc.model)) ImGui::TextWrapped("Este NPC não tem um modelo do elenco.");
    else {
        const auto own = instances.find(npc.id);
        const auto& shared = text(field(models,npc.model),"controller");
        const std::string effective = own == instances.end() ? shared : text(*own,"controller");
        ImGui::TextWrapped("%.*s · %s",static_cast<int>(npc.name.size()),npc.name.data(),character(npc.model)->name.c_str());
        ImGui::TextWrapped("Usa agora: %s (%s)",follows(effective).c_str(),own == instances.end() ? "do modelo" : "vínculo próprio");
        if (field(field(models,npc.model),"profiles").empty()) issue("O modelo dele não tem perfil gravado: o preparo do jogo recusa o vínculo.");
        const Json single{{"op","controller-bind"},{"model",npc.model},{"instance",npc.id}};
        const bool mine = own != instances.end();
        if (ui::act("Vincular só a este",mine && effective == controller ? "Este NPC já tem este vínculo." : "","Vence o controlador do modelo",-FLT_MIN)) {
            act(single);
            job["controller"] = controller;
        }
        if (ui::act("Desligar neste",mine && effective.empty() ? "Este NPC já está desligado." : "","Este NPC segue o movimento automático",-FLT_MIN)) {
            act(single);
            job["controller"] = "";
        }
        if (ui::act("Herdar do modelo",mine ? "" : "Este NPC já segue o modelo.","Tira o vínculo próprio",-FLT_MIN)) act(single);
    }
    ImGui::PopID();
}

AnimationGraph::Reply AnimationGraph::draw(const Workspace& workspace, const Cast& cast) {
    Reply out;
    if (const int now = ImGui::GetFrameCount(); now > std::exchange(frame,now)+1) {
        stale(); // O projeto pode ter mudado fora daqui.
        playing = false;
    }
    escapeUsed = false;
    if (cast.busy && catalog.is_null()) say(held,true);
    else if (!cast.busy && message == held) say({},false);
    constexpr auto panel = ui::fixed & ~ImGuiWindowFlags_NoScrollbar;
    // A lista pode abrir por cima do quadro; clicar nele não a cobre.
    constexpr auto middle = ui::fixed | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus;
    const auto& io = ImGui::GetIO();
    ImGui::PushID(this);
    advance(io.DeltaTime);
    if (region("##animacao_lista",workspace.outline,panel)) {
        outline();
        ImGui::End();
    }
    dialogs(cast);
    out.gameplay = tools(workspace.tools);

    const auto& area = workspace.center;
    if (std::exchange(adding,false)) spawnAt(area,false);
    if (!draft.is_null() && !moving && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space,false)) spawnAt(area,true);
        else if (ImGui::IsKeyPressed(ImGuiKey_Delete,false)) eraseChosen();
    }
    if (!moving) describe();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    // O quadro tem deslocamento próprio; o ImGui não deve rolar a janela ao focar um cartão.
    if (area.size.x > 0 && area.size.y > 0) ImGui::SetNextWindowContentSize({1,1});
    const bool shown = region("##animacao_quadro",area,middle | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    if (shown) {
        if (!draft.is_null()) canvas(area);
        else {
            ImGui::GetWindowDrawList()->AddRectFilled(area.at,{area.at.x+area.size.x,area.at.y+area.size.y},ImGui::GetColorU32(skin::center));
            const bool empty = field(catalog,"controllers").empty();
            if (!catalog.is_null() && controller.empty() &&
                invite(area,empty ? "Nenhum controlador ainda. Os personagens seguem o movimento automático; um controlador diz quando "
                                    "cada um troca de animação." : "Escolha um controlador na lista ou crie outro.","Novo controlador"))
                dialog = Dialog::Create;
        }
        overlay(area);
        ImGui::End();
        if (!draft.is_null() && area.size.x > ui::px(260))
            if (const float asked = ui::zoomer("##animacao_zoom",area,zoom)) zoomTo(area,asked,area.middle());
    }
    if (region("##animacao_inspetor",workspace.inspector,panel)) {
        if (!draft.is_null()) inspector(cast);
        ImGui::End();
    }
    // Um passo do desfazer por gesto: o campo em edição só fecha o dele quando é solto.
    const auto active = ImGui::GetActiveID();
    if (touched && !moving && (active == 0 || active != holding)) commit();
    holding = active;
    if (std::exchange(saving,false)) requestApply();
    out.job = dispatch();
    if (cast.busy && !out.job.is_null()) {
        out.job = nullptr;
        stopRehearsal();
        say(held,true);
    }
    ImGui::PopID();
    return out;
}
} // namespace venn
