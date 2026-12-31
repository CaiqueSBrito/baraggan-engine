#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"
#include "../render/lens.hpp"
#include "../render/renderer.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace venn {
using glm::vec3;
using namespace ui;
namespace {
constexpr const char *magnetText = ICON_MAGNET "  Ímã", *settleText = ICON_ARROW_DOWN_TO_LINE "  Apoiar no piso",
                     *lightsText = ICON_LIGHTBULB "  Luzes", *doorsText = ICON_DOOR_OPEN "  Portas", *viewText = "Vista",
                     *aimText = ICON_CROSSHAIR "  Colocar na mira", *prepareText = ICON_HOURGLASS "  Preparar", *testText = ICON_PLAY "  Testar";
constexpr const char *periodIcons[] = {ICON_SUN,ICON_SUNSET,ICON_MOON}, *skyIcons[] = {ICON_CLOUD,ICON_CLOUD_RAIN,ICON_CLOUD_LIGHTNING};

// Escolha com o ícone do valor atual; a lista abre embaixo.
float pickWidth(std::span<const char* const> names) {
    float widest = 0;
    for (const char* name : names) widest = std::max(widest,ImGui::CalcTextSize(name).x);
    return widest+px(20)+2*ImGui::GetStyle().FramePadding.x;
}
void pick(const char* id, int& value, std::span<const char* const> icons, std::span<const char* const> names, float bottom) {
    const std::string text = std::string(icons[size_t(value)])+"  "+names[size_t(value)]+id;
    if (choice(text.c_str())) ImGui::OpenPopup(id);
    if (!ImGui::IsPopupOpen(id)) return;
    ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x,bottom});
    if (!ImGui::BeginPopup(id)) return;
    for (int i = 0; i < int(names.size()); ++i)
        if (ImGui::MenuItem((std::string(icons[size_t(i)])+"  "+names[size_t(i)]).c_str(),nullptr,value == i)) value = i;
    ImGui::EndPopup();
}

// Dica do último item, também quando ele está apagado.
void hint(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",text);
}

constexpr const char *baseNames[] = {"Plana","Com ruído"},
                     *brushNames[] = {"Elevar","Rebaixar","Suavizar","Nivelar","Rampa","Ruído","Início do jogador","Pintar material","Pintar proteção"},
                     *brushIcons[] = {ICON_UPLOAD,ICON_ARROW_DOWN_TO_LINE,ICON_SPLINE,ICON_MINUS,ICON_ARROW_UP_RIGHT,ICON_ACTIVITY,
                                      ICON_PERSON_STANDING,ICON_PALETTE,ICON_SHIELD},
                     *mapFormats[] = {"f32le","u16le"}, *mapTurns[] = {"+z","-z"};

// O decimal que o autor digitou: 0,1f segue como 0.1, ou o tamanho deixaria de ser múltiplo do espaçamento.
double decimal(float value) {
    char digits[32];
    const auto end = std::to_chars(digits,digits+sizeof(digits),value).ptr;
    double exact = value;
    std::from_chars(digits,end,exact);
    return exact;
}

void wrapped(const std::string& text, const ImVec4& ink = skin::soft) {
    ImGui::PushStyleColor(ImGuiCol_Text,ink);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void fact(const char* name, const std::string& value) {
    label(name);
    wrapped(value,skin::text);
}

// Medida digitada ou arrastada no nome; fora da faixa vai ao limite e o que não é finito não entra.
// O arraste anda um centésimo da casa decimal do valor por pixel, e nunca menos que `least`.
void measure(const char* name, const char* id, float& value, const char* format, float low = -FLT_MAX, float least = .01f) {
    const float size = std::max(std::abs(value),least);
    dragLabel(name,value,format,std::max(least,std::pow(10.f,std::floor(std::log10(size)))*.01f),low,FLT_MAX);
    float typed = value;
    if (ImGui::InputFloat(id,&typed,0,0,format) && std::isfinite(typed)) value = std::max(low,typed);
}

// Controle deslizante; no nome, 200 pixels percorrem a faixa toda.
void slide(const char* name, const char* id, float& value, const char* format, float low, float high) {
    dragLabel(name,value,format,(high-low)/200,low,high);
    ImGui::SliderFloat(id,&value,low,high,format,ImGuiSliderFlags_AlwaysClamp);
}

// Semente do ruído, em toda a faixa de 32 bits; no nome, uma unidade a cada quatro pixels.
void seedField(uint32_t& value) {
    dragLabel("Semente",value,"%u",.25f,0,UINT32_MAX);
    ImGui::InputScalar("##semente",ImGuiDataType_U32,&value);
}

void measures(const char* name, const char* id, float (&value)[2], float low = -FLT_MAX) {
    label(name);
    float typed[2] = {value[0],value[1]};
    if (ImGui::InputFloat2(id,typed,"%.6g m"))
        for (int i = 0; i < 2; ++i) if (std::isfinite(typed[i])) value[i] = std::max(low,typed[i]);
}

void showEstimate(const nlohmann::json& estimate) {
    constexpr double mebi = 1024.*1024.;
    fact("Amostras",std::format("{}",estimate.at("samples").get<uint64_t>()));
    fact("Memória",std::format("{:.1f} MiB",estimate.at("ram_bytes").get<double>()/mebi));
    fact("Disco",std::format("{:.1f} MiB",estimate.at("disk_bytes").get<double>()/mebi));
}

// Lista só de leitura, com rolagem própria quando passa de seis linhas.
template<class Line> void readList(const char* id, const nlohmann::json& items, Line&& line) {
    const int count = int(items.size());
    if (!count) return;
    const float height = ImGui::GetTextLineHeightWithSpacing()*float(std::min(count,6));
    if (ImGui::BeginChild(id,{0,height})) {
        ImGuiListClipper clipper;
        clipper.Begin(count);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) ImGui::TextUnformatted(line(items[size_t(i)]).c_str());
    }
    ImGui::EndChild();
}

using Json = nlohmann::json;
constexpr size_t paletteLimit = 64; // Catálogo do mundo (scene/terrain_surface.py); cada região desenha até seis.

const std::string& word(const Json& at) { return at.get_ref<const std::string&>(); }

// Camadas do atlas que o mundo ocupa, e o que ainda cabe.
void showAtlas(const Json& atlas) {
    const auto total = atlas.at("total").get<int64_t>(), limit = atlas.at("limit").get<int64_t>();
    fact("Modelos",std::format("{} camadas",atlas.at("models").get<int64_t>()));
    fact("Solo",std::format("{} camadas  ·  {:.1f} MiB",atlas.at("terrain").get<int64_t>(),atlas.at("terrain_bytes").get<double>()/(1024.*1024.)));
    fact("Total",std::format("{} de {}  ·  {} vagas",total,limit,std::max<int64_t>(0,limit-total)));
    fact("Atlas principal",std::format("{:+} camadas",atlas.at("main_delta").get<int64_t>()));
}

const char* stageName(const std::string& stage) {
    return stage == "sculpt" ? "Escultura" : stage == "infrastructure" ? "Infraestrutura" : stage == "finish" ? "Acabamento" : stage.c_str();
}

struct Filter { const char *key, *name, *format; double low, high; };
constexpr Filter filters[] = {{"altitude","Altitude","%.10g m",-DBL_MAX,DBL_MAX},{"slope","Inclinação","%.10g°",0,90},
                              {"distance","Distância da margem","%.10g m",0,DBL_MAX}};

// O arquivo do projeto chega sem validação: os campos do editor precisam existir com o tipo certo.
bool editable(const Json& surface) {
    const auto text = [](const Json& at, const char* key) { const auto found = at.find(key); return found != at.end() && found->is_string(); };
    const auto real = [](const Json& at, const char* key) { const auto found = at.find(key); return found != at.end() && found->is_number(); };
    const auto list = [](const Json& at, const char* key) { const auto found = at.find(key); return found != at.end() && found->is_array(); };
    const auto pair = [](const Json& at) { return at.is_array() && at.size() == 2 && at[size_t(0)].is_number() && at[size_t(1)].is_number(); };
    if (!surface.is_object() || !text(surface,"base") || !list(surface,"palette") || !list(surface,"rules") || !list(surface,"water")) return false;
    for (const auto& entry : surface.at("palette"))
        if (!entry.is_object() || !text(entry,"id") || !text(entry,"source") || !text(entry,"file") || !text(entry,"step") || !real(entry,"meters") ||
            !real(entry,"dry") || !real(entry,"wet") || !entry.contains("opengl") || !entry.at("opengl").is_boolean() ||
            ((entry.contains("rolling_dry") || entry.contains("rolling_wet")) &&
             (!real(entry,"rolling_dry") || !real(entry,"rolling_wet")))) return false;
    for (const auto& rule : surface.at("rules")) {
        if (!rule.is_object() || !text(rule,"material") || !real(rule,"opacity")) return false;
        for (const auto& filter : filters) if (rule.contains(filter.key) && !pair(rule.at(filter.key))) return false;
    }
    for (const auto& line : surface.at("water"))
        if (!line.is_array() || !std::ranges::all_of(line,pair)) return false;
    return true;
}

void realField(const char* name, const char* id, Json& value, const char* format, double low, double high) {
    label(name);
    double typed = value.get<double>();
    if (ImGui::InputDouble(id,&typed,0,0,format) && std::isfinite(typed)) value = std::clamp(typed,low,high);
}

// Dois números lado a lado, na largura já marcada; o que não é finito não entra.
void pairField(const char* id, Json& value, const char* format, double low, double high) {
    double typed[2] = {value.at(0).get<double>(),value.at(1).get<double>()};
    if (ImGui::InputScalarN(id,ImGuiDataType_Double,typed,2,nullptr,nullptr,format) && std::isfinite(typed[0]) && std::isfinite(typed[1]))
        value = Json::array({std::clamp(typed[0],low,high),std::clamp(typed[1],low,high)});
}

void textField(const char* name, const char* id, const char* example, Json& value) {
    label(name);
    std::string typed = word(value);
    if (inputText(id,example,typed)) value = std::move(typed);
}

bool inPalette(const Json& palette, const std::string& id) {
    return std::ranges::any_of(palette,[&](const Json& entry) { return word(entry.at("id")) == id; });
}

void materialField(const char* name, const char* id, Json& chosen, const Json& palette) {
    label(name);
    const std::string now = word(chosen);
    if (!beginCombo(id,now.empty() ? "Escolha um material" : now.c_str())) return;
    for (size_t k = 0; k < palette.size(); ++k) {
        const std::string& material = word(palette[k].at("id"));
        ImGui::PushID(int(k));
        if (ImGui::Selectable(material.c_str(),material == now)) chosen = material;
        if (material == now) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

void paletteFields(Json& draft) {
    Json &palette = draft.at("palette"), &base = draft.at("base"), &rules = draft.at("rules");
    group(std::format("Paleta: {} de {}",palette.size(),paletteLimit).c_str());
    if (palette.size() > 6) hint("Cada região do terreno usa até seis destes materiais.");
    ImGui::PushID("paleta");
    int removed = -1;
    for (int i = 0; i < int(palette.size()); ++i) {
        Json& entry = palette[size_t(i)];
        ImGui::PushID(i);
        // Depois de ### o nome não entra no ID: a entrada continua aberta enquanto é renomeada.
        const std::string shown = (word(entry.at("id")).empty() ? std::string("Sem ID") : word(entry.at("id")))+"###entrada";
        if (section(shown.c_str(),false)) {
            const std::string old = word(entry.at("id"));
            std::string id = old;
            label("ID");
            if (inputText("##id","Nome do material",id) && id != old) {
                // Um ID repetido misturaria as regras dos dois materiais; o rascunho guarda o último que era único.
                if (inPalette(palette,id)) wrapped("Outro material já usa esse ID. Continua valendo o anterior.",skin::notice);
                else {
                    if (word(base) == old) base = id;
                    for (auto& rule : rules) if (word(rule.at("material")) == old) rule["material"] = id;
                    entry["id"] = std::move(id);
                }
            }
            static constexpr const char *sources[] = {"engine","project"}, *sourceNames[] = {"Engine","Projeto"};
            int source = word(entry.at("source")) == sources[1];
            label("Origem");
            if (ui::combo("##origem",&source,sourceNames)) entry["source"] = sources[source];
            textField("Arquivo","##arquivo","Letras, números, _ e -",entry.at("file"));
            bool opengl = entry.at("opengl").get<bool>();
            label("Mapa normal");
            if (ui::checkbox("Padrão OpenGL",&opengl)) entry["opengl"] = opengl;
            realField("Tamanho","##metros",entry.at("meters"),"%.10g m",.1,100);
            hint("Metros de terreno que uma repetição da textura cobre.");
            realField("Atrito seco","##seco",entry.at("dry"),"%.10g",0,2);
            realField("Atrito molhado","##molhado",entry.at("wet"),"%.10g",0,2);
            bool rolling = entry.contains("rolling_dry");
            if (ui::checkbox("Resistência de rodagem própria",&rolling)) {
                if (rolling) {
                    entry["rolling_dry"] = .02;
                    entry["rolling_wet"] = .02;
                } else {
                    entry.erase("rolling_dry");
                    entry.erase("rolling_wet");
                }
            }
            if (rolling) {
                realField("Rodagem no seco","##rodagem-seco",entry.at("rolling_dry"),"%.10g",0,1);
                realField("Rodagem no molhado","##rodagem-molhado",entry.at("rolling_wet"),"%.10g",0,1);
                hint("Resistência dos pneus à rolagem, de 0 a 1, independente do atrito.");
            }
            textField("Som do passo","##passo","ID do efeito",entry.at("step"));
            if (ImGui::Button(ICON_TRASH_2 "  Remover material",{-FLT_MIN,0})) removed = i;
        }
        ImGui::PopID();
    }
    if (removed >= 0) palette.erase(palette.begin()+removed);
    if (act(ICON_PLUS "  Adicionar material",palette.size() >= paletteLimit ? "A paleta já tem 64 materiais." : "",
            "Acrescenta uma entrada para preencher.",-FLT_MIN)) {
        std::string id;
        for (int number = 1; id.empty() || inPalette(palette,id); ++number) id = std::format("material-{}",number);
        if (!inPalette(palette,word(base))) base = id;
        Json step = palette.empty() ? Json("") : palette.back().at("step");
        palette.push_back({{"id",std::move(id)},{"source","engine"},{"file",""},{"meters",1.},{"opengl",true},{"dry",.7},{"wet",.5},{"step",std::move(step)}});
    }
    ImGui::PopID();
    materialField("Base","##base",base,palette);
    hint("Material que cobre o que nenhuma regra alcança.");
}

void ruleFields(Json& draft) {
    Json& rules = draft.at("rules");
    const Json& palette = draft.at("palette");
    group(std::format("Regras: {}",rules.size()).c_str());
    wrapped("Cada regra cobre as anteriores. Um filtro vai de nenhum efeito, no início, ao efeito total, no fim; o início pode ser maior que o fim.");
    ImGui::PushID("regras");
    int removed = -1, raised = -1; // `raised` troca de lugar com a anterior.
    for (int i = 0; i < int(rules.size()); ++i) {
        Json& rule = rules[size_t(i)];
        ImGui::PushID(i);
        if (section(std::format("{}. {}###regra",i+1,word(rule.at("material"))).c_str(),false)) {
            materialField("Material","##material",rule.at("material"),palette);
            realField("Opacidade","##opacidade",rule.at("opacity"),"%.10g",0,1);
            for (const auto& filter : filters) {
                ImGui::PushID(filter.key);
                bool on = rule.contains(filter.key);
                if (ui::checkbox(filter.name,&on)) {
                    if (on) rule[filter.key] = Json::array({0.,1.});
                    else rule.erase(filter.key);
                }
                if (on) {
                    label("Início e fim");
                    pairField("##faixa",rule.at(filter.key),filter.format,filter.low,filter.high);
                }
                ImGui::PopID();
            }
            const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
            if (act("Mover acima",i == 0 ? "Esta já é a primeira regra." : "","Aplica esta regra antes.",half)) raised = i;
            ImGui::SameLine();
            if (act("Mover abaixo",i+1 == int(rules.size()) ? "Esta já é a última regra." : "","Aplica esta regra depois.",half)) raised = i+1;
            if (ImGui::Button(ICON_TRASH_2 "  Remover regra",{-FLT_MIN,0})) removed = i;
        }
        ImGui::PopID();
    }
    if (raised > 0) rules[size_t(raised)].swap(rules[size_t(raised-1)]);
    if (removed >= 0) rules.erase(rules.begin()+removed);
    if (act(ICON_PLUS "  Adicionar regra",palette.empty() ? "Adicione um material à paleta primeiro." : "","Entra por cima das outras.",-FLT_MIN))
        rules.push_back({{"material",palette.front().at("id")},{"opacity",1.},{"altitude",Json::array({0.,1.})}});
    ImGui::PopID();
}

// Margens em metros globais; uma nova começa no início do jogador.
void waterFields(Json& water, const Json& spawn) {
    group(std::format("Margens de água: {}",water.size()).c_str());
    wrapped("O filtro de distância mede até estas linhas.");
    ImGui::PushID("margens");
    int removed = -1;
    for (int i = 0; i < int(water.size()); ++i) {
        Json& line = water[size_t(i)];
        ImGui::PushID(i);
        if (section(std::format("Margem {}: {} pontos###margem",i+1,line.size()).c_str(),false)) {
            int dropped = -1;
            const float side = ImGui::GetFrameHeight();
            for (int k = 0; k < int(line.size()); ++k) {
                ImGui::PushID(k);
                label(std::format("Ponto {} X, Z",k+1).c_str());
                ImGui::SetNextItemWidth(std::max(1.f,ImGui::GetContentRegionAvail().x-side-ImGui::GetStyle().ItemSpacing.x));
                pairField("##ponto",line[size_t(k)],"%.10g m",-DBL_MAX,DBL_MAX);
                ImGui::SameLine();
                if (ImGui::Button(ICON_X "##remover",{side,0})) dropped = k;
                hint("Remover ponto");
                ImGui::PopID();
            }
            if (dropped >= 0) line.erase(line.begin()+dropped);
            if (line.size() < 2) wrapped("Uma margem precisa de pelo menos dois pontos.",skin::notice);
            if (ImGui::Button(ICON_PLUS "  Adicionar ponto",{-FLT_MIN,0})) {
                const Json& last = line.empty() ? spawn : line.back();
                Json next = Json::array({last.at(0).get<double>()+(line.empty() ? 0. : 1.),last.at(1).get<double>()});
                line.push_back(std::move(next));
            }
            if (ImGui::Button(ICON_TRASH_2 "  Remover margem",{-FLT_MIN,0})) removed = i;
        }
        ImGui::PopID();
    }
    if (removed >= 0) water.erase(water.begin()+removed);
    if (ImGui::Button(ICON_PLUS "  Adicionar margem",{-FLT_MIN,0})) {
        const double x = spawn.at(0).get<double>(), z = spawn.at(1).get<double>();
        Json line = Json::array();
        line.push_back(Json::array({x,z}));
        line.push_back(Json::array({x+10,z}));
        water.push_back(std::move(line));
    }
    ImGui::PopID();
}

struct Family { const char *kind, *name, *icon, *op; };
constexpr Family families[] = {{"road","Rua",ICON_ROUTE,"profile"},{"foundation","Fundação",ICON_HOUSE,"foundation"},
                               {"river","Rio",ICON_DROPLET,"water"},{"lake","Lago",ICON_DROPLET,"water"}};
const Family& familyOf(const Json& spec) {
    return *std::ranges::find_if(families,[&](const Family& family) { return word(spec.at("kind")) == family.kind; });
}

bool closedShore(const Json& path) { return path.size() > 1 && path.front() == path.back(); }

// Pontos e cotas do rio ou lago. No lago fechado, o último ponto repete o primeiro e não aparece na lista.
void shoreFields(Json& draft, const Json& spawn) {
    Json &path = draft.at("path"), &levels = draft.at("levels");
    const bool lake = word(draft.at("kind")) == "lake", closed = lake && closedShore(path);
    const int count = int(path.size())-int(closed);
    group(std::format("{}: {} pontos",lake ? closed ? "Margem fechada" : "Margem aberta" : "Eixo",count).c_str());
    if (!lake) wrapped("O rio corre do primeiro ao último ponto; cada cota precisa ser menor que a anterior.");
    int dropped = -1;
    const float side = ImGui::GetFrameHeight();
    for (int k = 0; k < count; ++k) {
        ImGui::PushID(k);
        label(std::format("Ponto {} X, Z",k+1).c_str());
        ImGui::SetNextItemWidth(std::max(1.f,ImGui::GetContentRegionAvail().x-side-ImGui::GetStyle().ItemSpacing.x));
        pairField("##ponto",path[size_t(k)],"%.10g m",-DBL_MAX,DBL_MAX);
        ImGui::SameLine();
        if (ImGui::Button(ICON_X "##remover",{side,0})) dropped = k;
        hint("Remover ponto");
        if (!lake) realField("Cota","##cota",levels[size_t(k)],"%.10g m",-DBL_MAX,DBL_MAX);
        ImGui::PopID();
    }
    if (dropped >= 0) {
        path.erase(path.begin()+dropped);
        levels.erase(levels.begin()+dropped);
    }
    if (closed) {
        if (dropped >= 0 && path.size() < 3) { // Sem dois vértices, o ponto que fechava a margem perde o sentido.
            path.erase(path.end()-1);
            levels.erase(levels.end()-1);
        } else path.back() = path.front();
    }
    if (lake && !levels.empty()) {
        realField("Cota da água","##cota",levels.front(),"%.10g m",-DBL_MAX,DBL_MAX);
        const double level = levels.front().get<double>();
        for (auto& at : levels) at = level;
    }
    if (ImGui::Button(ICON_PLUS "  Adicionar ponto",{-FLT_MIN,0})) {
        const bool shut = lake && closedShore(path);
        const Json& last = path.empty() ? spawn : path[path.size()-1-size_t(shut)];
        Json next = Json::array({last.at(0).get<double>()+(path.empty() ? 0. : 1.),last.at(1).get<double>()});
        const double level = levels.empty() ? 0. : levels.back().get<double>()-(lake ? 0. : .1);
        path.insert(path.end()-int(shut),std::move(next));
        levels.push_back(level);
    }
    if (lake && !closedShore(path) &&
        act("Fechar margem",path.size() < 3 ? "Adicione pelo menos três pontos." : "","Liga o último ponto ao primeiro.",-FLT_MIN)) {
        Json first = path.front(), level = levels.front();
        path.push_back(std::move(first));
        levels.push_back(std::move(level));
    }
}

// O trajeto da rua e o retângulo do lote vêm da planta e aqui só se leem.
void infraFields(Json& draft, const Json& spawn) {
    const std::string kind = word(draft.at("kind"));
    if (kind == "foundation") {
        static constexpr const char *modes[] = {"level","base"}, *names[] = {"Nivelar o terreno","Base própria"};
        int mode = word(draft.at("mode")) == modes[1];
        label("Modo");
        if (ui::combo("##modo",&mode,names)) draft["mode"] = modes[mode];
        hint("Nivelar leva o solo à altura do lote. Base própria mantém o solo, que já precisa apoiar a construção.");
        const Json& rect = draft.at("rect");
        const auto at = [&](size_t i) { return rect.at(i).get<double>(); };
        fact("Altura",std::format("{:.6g} m",draft.at("height").get<double>()));
        fact("Área X, Z",std::format("{:.6g}, {:.6g} a {:.6g}, {:.6g} m",at(0),at(1),at(2),at(3)));
    } else if (kind == "road") {
        static constexpr const char *modes[] = {"follow","grade"}, *names[] = {"Seguir o terreno","Cota por ponto"};
        const Json& path = draft.at("path");
        int mode = word(draft.at("mode")) == modes[1];
        label("Modo");
        if (ui::combo("##modo",&mode,names)) {
            draft["mode"] = modes[mode];
            draft["levels"] = mode ? Json(std::vector<double>(path.size())) : Json::array();
        }
        fact("Largura",std::format("{:.6g} m, com calçadas",draft.at("width").get<double>()));
        realField("Inclinação máxima","##inclinacao",draft.at("maxSlope"),"%.10g°",.1,45);
        group(std::format("Trajeto: {} pontos",path.size()).c_str());
        Json& levels = draft.at("levels");
        for (size_t i = 0; i < path.size(); ++i) {
            ImGui::PushID(int(i));
            fact(std::format("Ponto {} X, Z",i+1).c_str(),
                 std::format("{:.6g}, {:.6g} m",path[i].at(0).get<double>(),path[i].at(1).get<double>()));
            if (mode) realField("Cota","##cota",levels[i],"%.10g m",-DBL_MAX,DBL_MAX);
            ImGui::PopID();
        }
    } else {
        realField("Largura","##largura",draft.at("width"),"%.10g m",.01,DBL_MAX);
        realField("Profundidade","##profundidade",draft.at("depth"),"%.10g m",.01,DBL_MAX);
        shoreFields(draft,spawn);
    }
    realField("Transição","##transicao",draft.at("blend"),"%.10g m",0,DBL_MAX);
    hint("Metros além da borda até o solo voltar à altura natural.");
}

// O que falta no rascunho antes da prévia; as demais recusas vêm da validação do mundo.
std::string biomeBlocked(const Json& draft, int64_t total, int64_t limit) {
    const Json &palette = draft.at("palette"), &rules = draft.at("rules"), &water = draft.at("water");
    if (total > limit) return std::format("O atlas teria {} camadas e o limite é {}. Remova materiais ou modelos.",total,limit);
    if (palette.empty()) return "Adicione pelo menos um material à paleta.";
    if (palette.size() > paletteLimit) return "A paleta aceita até 64 materiais.";
    if (!inPalette(palette,word(draft.at("base")))) return "Escolha o material de base.";
    for (size_t i = 0; i < rules.size(); ++i) {
        const Json& rule = rules[i];
        if (!inPalette(palette,word(rule.at("material")))) return std::format("Escolha um material da paleta na regra {}.",i+1);
        if (std::ranges::none_of(filters,[&](const Filter& filter) { return rule.contains(filter.key); }))
            return std::format("Ligue pelo menos um filtro na regra {}.",i+1);
        if (water.empty() && rule.contains("distance")) return std::format("A regra {} usa distância: adicione uma margem de água.",i+1);
    }
    for (size_t i = 0; i < water.size(); ++i)
        if (water[i].size() < 2) return std::format("A margem {} precisa de pelo menos dois pontos.",i+1);
    return {};
}

// Campo de um objeto que pode faltar; sem ele, um objeto vazio.
const Json& part(const Json& at, const char* key) {
    static const Json none = Json::object();
    if (!at.is_object()) return none;
    const auto found = at.find(key);
    return found == at.end() || found->is_null() ? none : *found;
}

// Nomes do catálogo da geração; o que o catálogo tiver a mais aparece com o próprio ID.
struct Named { std::string_view key; const char* name; };
constexpr Named ruleKinds[] = {
    {"region","Região"},{"volume","Volume"},{"path","Caminho"},{"spline","Curva"},{"mask","Máscara"},{"surface","Superfície do solo"},
    {"selection","Construções"},{"resources","Recursos"},{"grid","Grade"},{"scatter","Espalhar"},{"along","Ao longo do caminho"},
    {"density","Densidade"},{"perlin","Ruído Perlin"},{"simplex","Ruído simplex"},{"worley","Ruído Worley"},{"altitude","Altitude"},
    {"slope","Inclinação"},{"material","Material do solo"},{"distance","Distância do caminho"},{"collision","Afastamento"},
    {"exclude","Excluir área"},{"project","Apoiar no solo"},{"align","Alinhar ao solo"},{"scale","Escala"},{"yaw","Giro"},
    {"choose","Escolher recurso"},{"instances","Instâncias"},{"set","Conjunto"},{"editable","Objetos editáveis"},
    {"subgraph","Subgrafo"},{"merge","Juntar"}};
constexpr Named rulePins[] = {{"area","Área"},{"path","Caminho"},{"mask","Máscara"},{"surface","Superfície"},{"points","Pontos"},
                              {"models","Recursos"},{"objects","Objetos"},{"a","Objetos A"},{"b","Objetos B"}};
constexpr Named ruleArgs[] = {{"spacing","Espaçamento"},{"attempts","Tentativas"},{"density","Densidade"},{"frequency","Frequência"},
                              {"min","Mínimo"},{"max","Máximo"},{"radius","Raio"},{"solid","Sólido"}};
const char* named(std::span<const Named> names, const std::string& key) {
    const auto found = std::ranges::find(names,std::string_view(key),&Named::key);
    return found == names.end() ? key.c_str() : found->name;
}

// Cor de cada tipo nos pinos e fios; o nome do tipo aparece sempre por escrito.
struct Tone { std::string_view key; ImVec4 color; };
constexpr Tone ruleTones[] = {
    {"area",{.56f,.82f,.74f,1}},{"path",{.98f,.84f,.4f,1}},{"mask",{.86f,.56f,.8f,1}},{"surface",{.84f,.66f,.48f,1}},
    {"points",{.52f,.82f,.56f,1}},{"models",{.72f,.62f,.95f,1}},{"objects",{.46f,.72f,.95f,1}}};
const ImVec4& toneOf(const std::string& type) {
    const auto found = std::ranges::find(ruleTones,std::string_view(type),&Tone::key);
    return found == std::end(ruleTones) ? skin::soft : found->color;
}

// Nó como as listas o mostram: o que ele é e o ID.
std::string nodeTitle(const Json& nodes, const std::string& id) {
    const auto node = nodes.find(id);
    return node == nodes.end() ? id : std::format("{}  ·  {}",named(ruleKinds,word(node->at("kind"))),id);
}

// O mesmo que a geração aceita: letras sem acento, números, - e _.
bool plainName(std::string_view name) {
    return !name.empty() && std::ranges::all_of(name,[](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

const char* nameBlocked(std::string_view name, const Json& used) {
    return name.empty() ? "Informe um nome." : !plainName(name) ? "Use só letras sem acento, números, - e _." :
           used.contains(name) ? "Esse nome já está em uso." : "";
}

std::string freeName(const Json& used, const std::string& base) {
    std::string name = base;
    for (int number = 2; used.contains(name); ++number) name = std::format("{}-{}",base,number);
    return name;
}

float room() { return std::max(1.f,ImGui::GetContentRegionAvail().x); }

// Rótulo de um campo do grafo: ao lado quando cabe na coluna, senão numa linha própria, com quebra.
void caption(const std::string& name) {
    const float column = std::max(px(112),std::floor(ImGui::GetWindowWidth()*.4f));
    if (ImGui::CalcTextSize(name.c_str()).x+px(6) <= column-ImGui::GetCursorPosX() && ImGui::GetWindowWidth()-column >= px(120)) {
        label(name.c_str());
        return;
    }
    wrapped(name);
    ImGui::SetNextItemWidth(-FLT_MIN);
}

// Número de um ajuste, ou o parâmetro do grafo que o substitui ("$nome"); o botão $ troca entre os dois.
void amountField(Json& value, const Json& params, const char* format, double low, double high, float width, bool whole = false) {
    const float side = ImGui::GetFrameHeight(), gap = px(2);
    ImGui::SetNextItemWidth(std::max(1.f,width-side-gap));
    const bool bound = value.is_string();
    const std::string now = bound ? word(value) : std::string();
    const std::string source = now.empty() ? std::string() : now.substr(1);
    if (bound) {
        if (beginCombo("##parametro",params.contains(source) ? now.c_str() : (now+" (ausente)").c_str())) {
            for (const auto& [name,amount] : params.items()) {
                ImGui::PushID(name.c_str());
                if (ImGui::Selectable(("$"+name).c_str(),name == source)) value = "$"+name;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    } else if (whole) {
        int typed = value.get<int>();
        if (ImGui::InputInt("##inteiro",&typed,0,0)) value = std::clamp(typed,int(low),int(high));
    } else {
        double typed = value.get<double>();
        if (ImGui::InputDouble("##numero",&typed,0,0,format) && std::isfinite(typed)) value = std::clamp(typed,low,high);
    }
    ImGui::SameLine(0,gap);
    const bool lacking = !bound && params.empty();
    ImGui::BeginDisabled(lacking);
    const bool swapped = choice("$",bound,{side,0});
    ImGui::EndDisabled();
    hint(lacking ? "Crie um parâmetro no grafo para usá-lo aqui." : bound ? "Voltar a um número próprio" : "Usar um parâmetro do grafo");
    if (!swapped) return;
    if (!bound) value = "$"+params.begin().key();
    else {
        const double typed = std::clamp(params.contains(source) ? params.at(source).get<double>() : 1.,low,high);
        if (whole) value = int(typed);
        else value = typed;
    }
}

// Coordenadas X, Z lado a lado na largura toda, menos `spare`.
void spotField(Json& x, Json& z, const Json& params, float spare = 0) {
    const float gap = px(4), wide = std::max(1.f,(room()-spare-gap)*.5f);
    ImGui::PushID("x");
    amountField(x,params,"X %.10g m",-DBL_MAX,DBL_MAX,wide);
    ImGui::PopID();
    ImGui::SameLine(0,gap);
    ImGui::PushID("z");
    amountField(z,params,"Z %.10g m",-DBL_MAX,DBL_MAX,wide);
    ImGui::PopID();
}

bool dropButton(const char* what) {
    ImGui::SameLine(0,px(4));
    const bool pressed = ImGui::Button(ICON_X "##remover",{ImGui::GetFrameHeight(),0});
    hint(what);
    return pressed;
}

// O que os ajustes de um nó podem citar.
struct RuleSources {
    const Json &graphs, &lots, &palette, &models;
    const std::string& graph; // Grafo em edição: não chama a si mesmo.
};

void idFields(Json& ids, const Json& known) {
    int removed = -1;
    for (int i = 0; i < int(ids.size()); ++i) {
        ImGui::PushID(i);
        std::string typed = word(ids[size_t(i)]);
        if (inputText("##id","ID",typed,std::max(1.f,room()-ImGui::GetFrameHeight()-px(4)))) ids[size_t(i)] = std::move(typed);
        if (dropButton("Remover ID")) removed = i;
        ImGui::PopID();
    }
    if (removed >= 0) ids.erase(ids.begin()+removed);
    if (!known.empty()) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (beginCombo("##conhecidos","Adicionar do mapa")) {
            for (size_t k = 0; k < known.size(); ++k) {
                const std::string& id = word(known[k].at("id"));
                if (std::ranges::any_of(ids,[&](const Json& at) { return word(at) == id; })) continue;
                ImGui::PushID(int(k));
                if (ImGui::Selectable(id.c_str())) ids.push_back(id);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (ImGui::Button(ICON_PLUS "  Adicionar ID",{-FLT_MIN,0})) ids.push_back("");
}

void resourceFields(Json& models, const Json& params, const Json& known) {
    int removed = -1;
    for (int i = 0; i < int(models.size()); ++i) {
        Json& model = models[size_t(i)];
        ImGui::PushID(i);
        group(std::format("Recurso {}",i+1).c_str());
        std::string typed = word(model.at("resource"));
        if (inputText("##recurso","ID importado ou caminho do modelo",typed,std::max(1.f,room()-ImGui::GetFrameHeight()-px(4))))
            model["resource"] = std::move(typed);
        if (dropButton("Remover recurso")) removed = i;
        caption("Da biblioteca");
        if (beginCombo("##biblioteca","Escolher")) {
            const std::string now = word(model.at("resource"));
            for (const auto& [id,entry] : known.items()) {
                ImGui::PushID(id.c_str());
                if (ImGui::Selectable(id.c_str(),id == now)) model["resource"] = id;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        caption("Peso");
        ImGui::PushID("peso");
        amountField(model.at("weight"),params,"%.10g",1e-6,DBL_MAX,room());
        ImGui::PopID();
        caption("Raio");
        ImGui::PushID("raio");
        amountField(model.at("radius"),params,"%.10g m",0,1000,room());
        ImGui::PopID();
        bool trunk = model.contains("trunk");
        if (ImGui::Checkbox("Só o tronco barra",&trunk)) {
            if (trunk) model["trunk"] = model.at("radius");
            else model.erase("trunk");
        }
        if (trunk) {
            caption("Raio do tronco");
            ImGui::PushID("tronco");
            amountField(model.at("trunk"),params,"%.10g m",.01,1000,room());
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    if (removed >= 0) models.erase(models.begin()+removed);
    if (ImGui::Button(ICON_PLUS "  Adicionar recurso",{-FLT_MIN,0})) models.push_back({{"resource",""},{"weight",1.},{"radius",1.}});
    hint("O peso diz com que frequência cada recurso é sorteado; o raio, o espaço que ele reserva.");
}

// Valores que este nó passa aos parâmetros do subgrafo no lugar dos que ele declara.
void overrideFields(Json& given, const Json& declared, const Json& params) {
    group("Parâmetros trocados");
    std::string removed;
    for (const auto& [name,value] : given.items()) {
        ImGui::PushID(name.c_str());
        caption(name);
        amountField(value,params,"%.10g",-DBL_MAX,DBL_MAX,std::max(1.f,room()-ImGui::GetFrameHeight()-px(4)));
        if (dropButton("Voltar ao valor do subgrafo")) removed = name;
        ImGui::PopID();
    }
    if (!removed.empty()) given.erase(removed);
    if (declared.empty()) return wrapped("O subgrafo não tem parâmetros.");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (!beginCombo("##trocar","Trocar parâmetro")) return;
    for (const auto& [name,value] : declared.items()) {
        if (given.contains(name)) continue;
        ImGui::PushID(name.c_str());
        if (ImGui::Selectable(name.c_str())) given[name] = value;
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

void argumentFields(Json& node, const Json& params, const RuleSources& from) {
    const std::string kind = word(node.at("kind"));
    Json& args = node.at("args");
    const bool noise = kind == "perlin" || kind == "simplex" || kind == "worley";
    const bool length = kind == "altitude" || kind == "distance", angle = kind == "slope" || kind == "yaw";
    for (const auto& [key,value] : args.items()) {
        ImGui::PushID(key.c_str());
        if (key == "rect") {
            wrapped("Canto mínimo");
            ImGui::PushID("minimo");
            spotField(value.at(0),value.at(1),params);
            ImGui::PopID();
            wrapped("Canto máximo");
            ImGui::PushID("maximo");
            spotField(value.at(2),value.at(3),params);
            ImGui::PopID();
        } else if (key == "path") {
            wrapped(std::format("Pontos: {}",value.size()));
            int removed = -1;
            for (int i = 0; i < int(value.size()); ++i) {
                Json& point = value[size_t(i)];
                ImGui::PushID(i);
                spotField(point.at(0),point.at(1),params,ImGui::GetFrameHeight()+px(4));
                if (dropButton("Remover ponto")) removed = i;
                ImGui::PopID();
            }
            if (removed >= 0) value.erase(value.begin()+removed);
            if (ImGui::Button(ICON_PLUS "  Adicionar ponto",{-FLT_MIN,0})) {
                // Um ponto ligado a parâmetro não tem número para continuar: o novo nasce igual a ele.
                Json next = value.empty() ? Json::array({0.,0.}) : value.back();
                if (Json& x = next.at(0); x.is_number()) x = x.get<double>()+5.;
                value.push_back(std::move(next));
            }
        } else if (key == "ids") idFields(value,kind == "material" ? from.palette : from.lots);
        else if (key == "models") resourceFields(value,params,from.models);
        else if (key == "graph") {
            const std::string now = word(value);
            caption("Grafo");
            if (beginCombo("##grafo",now.empty() ? "Escolha um grafo" : now.c_str())) {
                for (const auto& [name,graph] : from.graphs.items()) {
                    if (name == from.graph) continue;
                    ImGui::PushID(name.c_str());
                    if (ImGui::Selectable(name.c_str(),name == now) && name != now) {
                        value = name;
                        args.at("params") = Json::object(); // Os do grafo anterior podem não existir neste.
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        } else if (key == "params") overrideFields(value,part(part(from.graphs,word(args.at("graph")).c_str()),"params"),params);
        else if (value.is_boolean()) {
            bool on = value.get<bool>();
            if (ui::checkbox(named(ruleArgs,key),&on)) value = on;
        } else {
            caption(named(ruleArgs,key));
            const bool range = key == "min" || key == "max";
            const bool unit = key == "density" || (range && noise), meters = key == "spacing" || key == "radius" || (range && length);
            const double low = key == "attempts" ? 1 : key == "spacing" ? .001 : key == "frequency" ? 1e-6 : range && !noise ? -DBL_MAX : 0;
            const double high = key == "attempts" ? 32 : unit ? 1 : DBL_MAX;
            amountField(value,params,meters ? "%.10g m" : range && angle ? "%.10g°" : "%.10g",low,high,room(),key == "attempts");
        }
        ImGui::PopID();
    }
}

int linkInto(const Json& links, const std::string& node, const std::string& pin) {
    for (size_t i = 0; i < links.size(); ++i)
        if (word(links[i].at(1)) == node && word(links[i].at(2)) == pin) return int(i);
    return -1;
}

// O que falta no grafo antes da prévia; as demais recusas vêm da validação do mundo.
std::string graphBlocked(const Json& draft, const Json& catalog) {
    const Json &nodes = draft.at("nodes"), &links = draft.at("links");
    if (nodes.empty()) return "Adicione os nós do grafo.";
    for (const auto& [name,node] : nodes.items())
        for (const auto& [pin,type] : catalog.at(word(node.at("kind"))).at("inputs").items())
            if (linkInto(links,name,pin) < 0) return std::format("Ligue a entrada {} do nó {}.",named(rulePins,pin),name);
    if (!nodes.contains(word(draft.at("output")))) return "Escolha o nó de saída do grafo.";
    return {};
}

// A ligação fecharia um ciclo: `target` já alimenta `source`, ou são o mesmo nó.
bool closesCycle(const Json& links, const std::string& source, const std::string& target) {
    std::vector<const std::string*> open{&source};
    for (size_t i = 0; i < open.size(); ++i) {
        const std::string& at = *open[i];
        if (at == target) return true;
        for (const auto& link : links) {
            const std::string& from = word(link.at(0));
            if (word(link.at(1)) == at && std::ranges::none_of(open,[&](const std::string* seen) { return *seen == from; })) open.push_back(&from);
        }
    }
    return false;
}

// Liga `source` à entrada `pin` de `target` no lugar da ligação anterior; recusada, a anterior fica.
bool joinNodes(Json& links, std::string source, const std::string& target, const std::string& pin, const char*& message) {
    const int at = linkInto(links,target,pin);
    if (at >= 0 && word(links[size_t(at)].at(0)) == source) {
        message = "Essa ligação já existe.";
        return false;
    }
    if (closesCycle(links,source,target)) {
        message = "Essa ligação fecharia um ciclo. A anterior continua valendo.";
        return false;
    }
    if (at >= 0) links.erase(links.begin()+at);
    links.push_back(Json::array({std::move(source),target,pin}));
    message = nullptr;
    return true;
}

using CardPlaces = std::map<std::string,ImVec2,std::less<>>;

// Tira o nó escolhido, as ligações dele, o lugar dele na tela e, se for o caso, a saída do grafo.
void removeNode(Json& draft, std::string& chosen, CardPlaces& display) {
    Json& links = draft.at("links");
    for (size_t i = links.size(); i-- > 0;)
        if (word(links[i].at(0)) == chosen || word(links[i].at(1)) == chosen) links.erase(links.begin()+std::ptrdiff_t(i));
    if (word(draft.at("output")) == chosen) draft["output"] = "";
    draft.at("nodes").erase(chosen);
    if (const auto at = display.find(chosen); at != display.end()) display.erase(at);
    chosen.clear();
}

// Quadro do grafo na janela atual, com os gestos do quadro de Blueprint. `t` é o estado do painel Terreno.
void graphCanvas(auto& t, const Json& catalog) {
    // A 100%, como as posições dos nós. Mais estreito que o de Blueprint: a cadeia de regras tem mais colunas.
    constexpr float wide = 168, head = 44, line = 24, letters = 15, columnGap = 32;
    const auto& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetWindowPos(), size{std::max(1.f,ImGui::GetWindowSize().x),std::max(1.f,ImGui::GetWindowSize().y)};
    const ImVec2 end{origin.x+size.x,origin.y+size.y};
    Json &draft = t.pcgDraft, &nodes = draft.at("nodes"), &links = draft.at("links");
    std::string &chosen = t.pcgSelection, &pending = t.pcgPending;
    ImVec2& pan = t.pcgPan;
    CardPlaces& display = t.pcgDisplay;
    const auto inputsOf = [&](const Json& node) -> const Json& { return catalog.at(word(node.at("kind"))).at("inputs"); };
    const auto outputOf = [&](const Json& node) -> const std::string& { return word(catalog.at(word(node.at("kind"))).at("output")); };

    const auto tall = [&](const Json& node) { return head+line*float(inputsOf(node).size())+6; };
    // Lugar do cartão no quadro: o de tela, se houver, ou o do rascunho.
    const auto spot = [&](const std::string& name, const Json& node) {
        const auto shown = display.find(name);
        return shown != display.end() ? shown->second : ImVec2{node.at("x").template get<float>(),node.at("y").template get<float>()};
    };
    // Organiza em colunas. Com `all`, todos os cartões, e o rascunho guarda os lugares; sem ele, só os que estão um em
    // cima do outro, e só na tela. Verdadeiro se algum mudou de lugar.
    const auto arrange = [&](bool all) {
        std::vector<graphlayout::Card> cards;
        std::vector<const std::string*> names; // Em ordem, como as chaves do rascunho.
        for (const auto& [name,node] : nodes.items()) {
            const ImVec2 at = spot(name,node);
            cards.push_back({at.x,at.y,tall(node),!all,inputsOf(node).empty()});
            names.push_back(&name);
        }
        for (size_t i = 0; !all && i < cards.size(); ++i) for (size_t k = i+1; k < cards.size(); ++k)
            if (std::abs(cards[i].x-cards[k].x) < wide*.5f && std::abs(cards[i].y-cards[k].y) < head*.5f) cards[i].fixed = cards[k].fixed = false;
        if (std::ranges::all_of(cards,&graphlayout::Card::fixed)) return false;
        const auto indexOf = [&](const std::string& id) {
            return size_t(std::ranges::lower_bound(names,id,{},[](const std::string* name) -> const std::string& { return *name; })-names.begin());
        };
        std::vector<graphlayout::Wire> wires;
        for (const auto& link : links) wires.push_back({indexOf(word(link.at(0))),indexOf(word(link.at(1)))});
        graphlayout::columns(cards,wires,{12,wide,columnGap,line});
        size_t i = 0;
        for (const auto& [name,node] : nodes.items()) {
            const auto& card = cards[i++];
            if (all) {
                node["x"] = std::round(card.x);
                node["y"] = std::round(card.y);
            } else if (!card.fixed) display[name] = {std::round(card.x),std::round(card.y)};
        }
        if (all) display.clear();
        return true;
    };
    const auto frame = [&] {
        if (nodes.empty()) return;
        float left = FLT_MAX, top = FLT_MAX, right = -FLT_MAX, bottom = -FLT_MAX;
        for (const auto& [name,node] : nodes.items()) {
            const ImVec2 at = spot(name,node);
            left = std::min(left,at.x);
            top = std::min(top,at.y);
            right = std::max(right,at.x+wide);
            bottom = std::max(bottom,at.y+tall(node));
        }
        // A folga de cima e de baixo é a das barras do quadro.
        t.pcgZoom = std::clamp(std::min((size.x-px(48))/px(right-left),(size.y-px(96))/px(bottom-top)),.3f,1.f);
        pan = {size.x*.5f/px(t.pcgZoom)-(left+right)*.5f,size.y*.5f/px(t.pcgZoom)-(top+bottom)*.5f};
    };
    if (ImGui::IsWindowAppearing()) ImGui::SetWindowFocus(); // Voltar da prévia devolve o foco, não mexe na vista.
    if (std::exchange(t.pcgInitialView,false)) {
        if (arrange(false)) t.pcgMessage = "Cartões separados só na tela. Use Organizar para guardar a disposição.";
        frame();
    }
    ImGui::SetScrollX(0); // O foco do teclado pediria rolagem; aqui quem anda é o deslocamento do quadro.
    ImGui::SetScrollY(0);
    if (ImGui::IsMouseClicked(0)) t.pcgMessage = nullptr;
    const bool locked = ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled;
    if (!locked && ImGui::IsWindowFocused() && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput &&
        !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup) &&
        ImGui::IsKeyPressed(ImGuiKey_Delete,false) && nodes.contains(chosen)) removeNode(draft,chosen,display);
    if (!pending.empty() && (locked || !nodes.contains(pending) || ImGui::IsKeyPressed(ImGuiKey_Escape,false))) {
        pending.clear();
        t.pcgMessage = nullptr;
    }

    // O ponto do quadro sob `anchor` continua no mesmo lugar da tela.
    const auto zoomTo = [&](float value, ImVec2 anchor) {
        const float next = std::clamp(value,.3f,2.f), shift = 1/px(next)-1/px(t.pcgZoom);
        pan.x += (anchor.x-origin.x)*shift;
        pan.y += (anchor.y-origin.y)*shift;
        t.pcgZoom = next;
    };
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && (io.MouseWheel != 0 || io.MouseWheelH != 0)) {
        if (io.KeyCtrl) zoomTo(t.pcgZoom*std::pow(1.15f,io.MouseWheel),io.MousePos);
        else {
            const float step = 48/t.pcgZoom;
            pan.x += step*(io.KeyShift ? io.MouseWheel : io.MouseWheelH);
            if (!io.KeyShift) pan.y += step*io.MouseWheel;
        }
    }
    const float unit = px(t.pcgZoom), letter = letters*unit;
    const auto place = [&](const std::string& name, const Json& node) {
        const ImVec2 at = spot(name,node);
        return ImVec2{origin.x+(at.x+pan.x)*unit,origin.y+(at.y+pan.y)*unit};
    };
    const auto height = [&](const Json& node) { return tall(node)*unit; };
    // Barra de zoom no canto, como a de Blueprint, mas dentro do quadro: uma janela à parte ficaria atrás desta.
    const float square = px(24), percent = px(52), small = px(2), pad = px(3);
    const ImVec2 bar{2*square+percent+2*small+2*pad,ImGui::GetFrameHeight()+2*small};
    const ImVec2 barAt{end.x-px(10)-bar.x,end.y-px(10)-bar.y};
    const bool onBar = ImGui::IsMouseHoveringRect(barAt,{barAt.x+bar.x,barAt.y+bar.y});

    ImGui::SetCursorScreenPos(origin);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##fundo",size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    if (ImGui::IsItemActive()) {
        pan.x += io.MouseDelta.x/unit;
        pan.y += io.MouseDelta.y/unit;
    }
    if (ImGui::IsItemClicked() && pending.empty()) chosen.clear();

    // Soltar um arraste sem ligar desiste da ligação; o clique simples a mantém.
    const bool dropped = ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0] > 36;
    const std::string source = pending; // O clique deste quadro num pino de saída só vale no próximo.
    const std::string carried = source.empty() ? std::string() : outputOf(nodes.at(source));
    std::string over, focus, hot, target, targetPin;
    bool refused = false;
    int cut = -1;
    for (const auto& [name,node] : nodes.items()) {
        const ImVec2 low = place(name,node), whole{wide*unit,height(node)};
        ImGui::PushID(name.c_str());
        ImGui::SetCursorScreenPos(low);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##no",whole,ImGuiButtonFlags_EnableNav);
        const bool focused = ImGui::IsItemFocused() && io.NavVisible;
        if (ImGui::IsItemActivated()) {
            chosen = name;
            t.pcgGrab = {(io.MousePos.x-low.x)/unit,(io.MousePos.y-low.y)/unit};
        }
        if (focused) {
            focus = name;
            if (ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false)) chosen = name;
            // Só quando uma tecla trouxe o foco até aqui: reabrir a janela não desloca o quadro.
            if (ImGui::GetCurrentContext()->NavJustMovedToId == ImGui::GetItemID()) {
                if (low.x < origin.x || low.x+whole.x > end.x) pan.x += (origin.x+(size.x-whole.x)*.5f-low.x)/unit;
                if (low.y < origin.y || low.y+whole.y > end.y) pan.y += (origin.y+(size.y-whole.y)*.5f-low.y)/unit;
            }
        }
        if (ImGui::IsItemHovered()) over = name;
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left,3)) {
            node["x"] = std::round((io.MousePos.x-origin.x)/unit-pan.x-t.pcgGrab.x);
            node["y"] = std::round((io.MousePos.y-origin.y)/unit-pan.y-t.pcgGrab.y);
            if (const auto shown = display.find(name); shown != display.end()) display.erase(shown);
        }
        if (ImGui::BeginItemTooltip()) {
            ImGui::PushTextWrapPos(px(340));
            ImGui::TextUnformatted(name.c_str());
            ImGui::TextDisabled("%s",named(ruleKinds,word(node.at("kind"))));
            for (const auto& [pin,type] : inputsOf(node).items()) {
                const int at = linkInto(links,name,pin);
                ImGui::Text("%s: %s",named(rulePins,pin),at < 0 ? "sem ligação" : word(links[size_t(at)].at(0)).c_str());
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }

        ImGui::SetCursorScreenPos({low.x+(wide-30)*unit,low.y});
        ImGui::SetNextItemAllowOverlap(); // As barras do quadro passam por cima dos pinos.
        ImGui::InvisibleButton("##saida",{36*unit,head*unit});
        if (ImGui::IsItemActivated()) {
            chosen = name;
            if (pending == name) pending.clear();
            else pending = name;
        }
        if (ImGui::BeginItemTooltip()) {
            ImGui::Text("Saída: %s",named(rulePins,outputOf(node)));
            ImGui::TextDisabled("Arraste até uma entrada, ou clique aqui e depois nela.");
            ImGui::EndTooltip();
        }
        float row = head;
        for (const auto& [pin,type] : inputsOf(node).items()) {
            ImGui::PushID(pin.c_str());
            ImGui::SetCursorScreenPos({low.x-6*unit,low.y+row*unit});
            row += line;
            ImGui::SetNextItemAllowOverlap();
            const bool pressed = ImGui::InvisibleButton("##entrada",{(wide+6)*unit,line*unit});
            const bool under = !onBar && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                                              ImGuiHoveredFlags_AllowWhenOverlappedByItem);
            const int at = linkInto(links,name,pin);
            if (ImGui::IsItemActivated()) chosen = name;
            if (!source.empty()) {
                const bool fits = word(type) == carried && name != source;
                if (fits && under) hot = name+'/'+pin;
                if (pressed || (under && ImGui::IsMouseReleased(0))) {
                    if (fits) {
                        target = name;
                        targetPin = pin;
                    } else refused = true;
                }
            }
            if (ImGui::BeginItemTooltip()) {
                ImGui::Text("Entrada: %s",named(rulePins,pin));
                ImGui::TextDisabled("%s",at < 0 ? "Sem ligação." : ("Vem de "+word(links[size_t(at)].at(0))+". Botão direito: desligar.").c_str());
                ImGui::EndTooltip();
            }
            if (ImGui::BeginPopupContextItem("##ligacao")) {
                if (at < 0) ImGui::TextDisabled("Nenhuma ligação nesta entrada.");
                else if (ImGui::MenuItem(("Desligar de "+word(links[size_t(at)].at(0))+"###desligar").c_str())) cut = at;
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    if (cut >= 0) {
        links.erase(links.begin()+cut);
        t.pcgMessage = nullptr;
    } else if (!target.empty()) {
        if (joinNodes(links,source,target,targetPin,t.pcgMessage) || dropped) pending.clear();
    } else if (refused) {
        t.pcgMessage = "Estes pinos têm tipos diferentes ou são do mesmo nó. Escolha outra entrada.";
        if (dropped) pending.clear();
    } else if (dropped) pending.clear();

    auto& list = *ImGui::GetWindowDrawList();
    const auto ink = [](const ImVec4& color) { return ImGui::GetColorU32(color); };
    const auto write = [&](ImVec2 at, float right, ImU32 color, std::string_view value) {
        const ImVec4 clip{at.x,at.y,right,at.y+letter*1.4f};
        list.AddText(nullptr,letter,at,color,value.data(),value.data()+value.size(),0,&clip);
    };
    const auto wire = [&](ImVec2 a, ImVec2 b, ImU32 color, float thick) {
        const float bend = std::max(34*unit,std::abs(b.x-a.x)*.45f);
        list.AddBezierCubic(a,{a.x+bend,a.y},{b.x-bend,b.y},b,color,std::max(1.f,thick*unit));
    };
    const auto exit = [&](const std::string& name, const Json& node) {
        const ImVec2 low = place(name,node);
        return ImVec2{low.x+wide*unit,low.y+head*unit*.5f};
    };
    list.AddRectFilled(origin,end,ink(skin::center));
    float step = 24*unit;
    while (step < px(18)) step *= 2;
    const float dot = std::max(1.f,px(1));
    const ImU32 grid = ink(skin::rgb(0x39434a));
    for (float y = origin.y+std::fmod(pan.y*unit,step); y < end.y; y += step)
        for (float x = origin.x+std::fmod(pan.x*unit,step); x < end.x; x += step) list.AddRectFilled({x,y},{x+dot,y+dot},grid);
    for (const auto& link : links) {
        const std::string &from = word(link.at(0)), &to = word(link.at(1)), &pin = word(link.at(2));
        const auto first = nodes.find(from), last = nodes.find(to);
        if (first == nodes.end() || last == nodes.end()) continue;
        float at = 0;
        for (const auto& [name,type] : inputsOf(*last).items()) {
            if (name == pin) break;
            ++at;
        }
        const ImVec2 stop = place(to,*last);
        const bool touched = from == chosen || to == chosen;
        wire(exit(from,*first),{stop.x,stop.y+(head+line*(at+.5f))*unit},ink(toneOf(outputOf(*first))),touched ? 3.5f : 2.f);
    }
    const std::string output = word(draft.at("output"));
    for (const auto& [name,node] : nodes.items()) {
        const ImVec2 low = place(name,node), high{low.x+wide*unit,low.y+height(node)}, out = exit(name,node);
        if (high.x < origin.x-8*unit || high.y < origin.y || low.x > end.x+8*unit || low.y > end.y) continue;
        const bool on = name == chosen;
        list.AddRectFilled(low,high,ink(skin::panel),2*unit);
        list.AddRectFilled(low,{high.x,low.y+head*unit},ink(on ? skin::selection : skin::band),2*unit);
        list.AddRect(low,high,ink(on ? accent : name == over ? skin::soft : skin::outline),2*unit,0,on ? 2.f : 1.f);
        if (name == focus) { // Contorno solto do cartão: foco do teclado, diferente da escolha.
            const float gap = px(4);
            list.AddRect({low.x-gap,low.y-gap},{high.x+gap,high.y+gap},ink(skin::chosen),px(3),0,px(2));
        }
        const float x = low.x+12*unit, right = high.x-(name == output ? 36 : 14)*unit;
        write({x,low.y+4*unit},right,ink(on ? skin::chosen : skin::text),name);
        write({x,low.y+23*unit},right,ink(skin::soft),named(ruleKinds,word(node.at("kind"))));
        if (name == output) write({high.x-32*unit,low.y+4*unit},high.x,ink(accent),ICON_FLAG);
        list.AddCircleFilled(out,5*unit,ink(toneOf(outputOf(node))));
        if (name == pending) list.AddCircle(out,8*unit,ink(accent),0,std::max(1.f,2*unit));
        float y = low.y+(head+line*.5f)*unit;
        for (const auto& [pin,type] : inputsOf(node).items()) {
            const bool linked = linkInto(links,name,pin) >= 0, fits = !pending.empty() && name != pending && word(type) == outputOf(nodes.at(pending));
            const ImU32 color = ink(toneOf(word(type)));
            const float radius = (!hot.empty() && hot == name+'/'+pin ? 7 : 5)*unit;
            list.AddCircleFilled({low.x,y},radius,linked ? color : ink(skin::center));
            if (!linked) list.AddCircle({low.x,y},radius,color,0,std::max(1.f,1.5f*unit));
            if (fits) list.AddCircle({low.x,y},radius+3*unit,ink(accent),0,std::max(1.f,2*unit)); // Aceita a ligação em curso.
            const std::string shown = std::string(named(rulePins,pin))+(linked ? "" : "  ·  falta");
            write({x,y-letter*.5f},high.x-12*unit,ink(linked ? skin::soft : notice),shown);
            y += line*unit;
        }
    }
    if (const auto from = nodes.find(pending); from != nodes.end() && ImGui::IsMousePosValid()) wire(exit(pending,*from),io.MousePos,ink(accent),2);
    if (nodes.empty()) {
        const char* invite = "Escolha um tipo em Novo nó, no painel ao lado do quadro.";
        list.AddText(nullptr,0,{origin.x+px(16),origin.y+px(52)},ink(skin::soft),invite,nullptr,std::max(1.f,size.x-px(32)));
    }
    const std::string said = t.pcgMessage ? t.pcgMessage : !pending.empty() ? pending+": escolha a entrada. Esc cancela." :
                             std::format("{} nós  ·  {} ligações",nodes.size(),links.size());
    const float wrap = std::max(1.f,size.x-px(36)-bar.x);
    const ImVec2 room = ImGui::CalcTextSize(said.c_str(),nullptr,false,wrap), at{origin.x+px(12),end.y-room.y-px(10)};
    list.AddRectFilled({at.x-px(4),at.y-px(3)},{at.x+room.x+px(4),at.y+room.y+px(3)},ink(skin::center));
    list.AddText(nullptr,0,at,ink(t.pcgMessage ? warning : !pending.empty() ? skin::text : skin::soft),said.c_str(),nullptr,wrap);

    // Os botões ficam por último para receber o mouse antes dos cartões; o tamanho deles não segue a escala.
    const char *order = ICON_LAYOUT_GRID "  Organizar", *whole = ICON_SCAN "  Enquadrar";
    const bool brief = buttonWidth(order)+buttonWidth(whole)+px(24) > size.x; // Só os ícones, com o nome na dica.
    const char* empty = nodes.empty() ? "O quadro está vazio." : "";
    ImGui::SetCursorScreenPos({origin.x+px(8),origin.y+px(8)});
    if (act(brief ? ICON_LAYOUT_GRID "##organizar" : order,empty,"Organizar todos os cartões em colunas e guardar no rascunho.",0)) {
        arrange(true);
        frame();
    }
    ImGui::SameLine(0,px(4));
    if (act(brief ? ICON_SCAN "##enquadrar" : whole,empty,
            "Enquadrar o grafo inteiro. A roda anda pelo quadro; Ctrl e roda aproximam.",0)) frame();

    list.AddRectFilled(barAt,{barAt.x+bar.x,barAt.y+bar.y},ink(skin::rgb(0x15191c,.92f)),2);
    list.AddRect(barAt,{barAt.x+bar.x,barAt.y+bar.y},ink(skin::outline),2);
    ImGui::SetCursorScreenPos(barAt);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##barra",bar); // Um clique entre os botões não chega ao quadro.
    const ImVec2 middle{origin.x+size.x*.5f,origin.y+size.y*.5f};
    ImGui::SetCursorScreenPos({barAt.x+pad,barAt.y+small});
    if (choice(ICON_MINUS "##afastar",false,{square,0})) zoomTo(t.pcgZoom/1.25f,middle);
    ImGui::SameLine(0,small);
    if (choice(std::format("{:.0f} %###escala",t.pcgZoom*100).c_str(),false,{percent,0})) zoomTo(1,middle);
    hint("Voltar a 100 %");
    ImGui::SameLine(0,small);
    if (choice(ICON_PLUS "##aproximar",false,{square,0})) zoomTo(t.pcgZoom*1.25f,middle);
}

// Semente, permissões e parâmetros do grafo inteiro.
void graphFields(Json& draft, const Json& catalog, std::span<char> wanted) {
    const Json& nodes = draft.at("nodes");
    caption("Semente");
    uint32_t seed = draft.at("seed").get<uint32_t>();
    if (ImGui::InputScalar("##semente",ImGuiDataType_U32,&seed)) draft["seed"] = seed;
    hint("A mesma semente refaz os mesmos objetos.");
    bool runtime = draft.at("runtime").get<bool>();
    if (ui::checkbox("Permitir durante a partida",&runtime)) draft["runtime"] = runtime;
    const std::string output = word(draft.at("output"));
    caption("Saída");
    if (beginCombo("##saida",output.empty() ? "Escolha um nó" : nodeTitle(nodes,output).c_str())) {
        for (const auto& [name,node] : nodes.items()) {
            if (word(catalog.at(word(node.at("kind"))).at("output")) != "objects") continue;
            ImGui::PushID(name.c_str());
            if (ImGui::Selectable(nodeTitle(nodes,name).c_str(),name == output)) draft["output"] = name;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    hint("Nó cujos objetos vão para o mapa. Só aparecem os que produzem objetos.");
    Json& params = draft.at("params");
    group(std::format("Parâmetros: {}",params.size()).c_str());
    std::string removed;
    for (const auto& [name,value] : params.items()) {
        ImGui::PushID(name.c_str());
        caption("$"+name);
        ImGui::SetNextItemWidth(std::max(1.f,room()-ImGui::GetFrameHeight()-px(4)));
        double typed = value.get<double>();
        if (ImGui::InputDouble("##valor",&typed,0,0,"%.10g") && std::isfinite(typed)) {
            // Um inteiro continua inteiro: Tentativas, ligada a um parâmetro, recusa 8.0.
            if (std::trunc(typed) == typed && std::abs(typed) < 1e15) value = int64_t(typed);
            else value = typed;
        }
        if (dropButton("Remover parâmetro")) removed = name;
        ImGui::PopID();
    }
    if (!removed.empty()) params.erase(removed);
    caption("Novo");
    ImGui::InputTextWithHint("##parametro","Nome",wanted.data(),wanted.size());
    if (act(ICON_PLUS "  Adicionar parâmetro",nameBlocked(wanted.data(),params),"Vale nos ajustes pelo botão $.",-FLT_MIN)) {
        params[wanted.data()] = 1;
        wanted[0] = '\0';
    }
}

// Ligações, ajustes e remoção de um nó.
void nodeFields(Json& draft, const Json& catalog, std::string& chosen, const char*& message, CardPlaces& display, const RuleSources& from) {
    Json &nodes = draft.at("nodes"), &links = draft.at("links"), &node = nodes.at(chosen);
    const std::string kind = word(node.at("kind"));
    const Json& spec = catalog.at(kind);
    const bool objects = word(spec.at("output")) == "objects";
    headline(ICON_WORKFLOW,chosen.c_str(),named(ruleKinds,kind));
    fact("Produz",named(rulePins,word(spec.at("output"))));
    if (objects) {
        const bool current = word(draft.at("output")) == chosen;
        if (act(ICON_FLAG "  Usar como saída",current ? "Este nó já é a saída do grafo." : "","Os objetos deste nó vão para o mapa.",-FLT_MIN))
            draft["output"] = chosen;
    }
    const Json& inputs = spec.at("inputs");
    if (!inputs.empty()) group("Entradas");
    ImGui::PushID("entradas");
    for (const auto& [pin,type] : inputs.items()) {
        const int at = linkInto(links,chosen,pin);
        const std::string now = at < 0 ? std::string() : word(links[size_t(at)].at(0));
        std::string wanted = now;
        ImGui::PushID(pin.c_str());
        caption(named(rulePins,pin));
        if (beginCombo("##origem",now.empty() ? "Sem ligação" : nodeTitle(nodes,now).c_str())) {
            if (ImGui::Selectable("Sem ligação",now.empty())) wanted.clear();
            for (const auto& [name,other] : nodes.items()) {
                if (name == chosen || catalog.at(word(other.at("kind"))).at("output") != type) continue;
                ImGui::PushID(name.c_str());
                if (ImGui::Selectable(nodeTitle(nodes,name).c_str(),name == now)) wanted = name;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        hint("Só aparecem os nós que produzem o tipo desta entrada.");
        ImGui::PopID();
        if (wanted == now) continue;
        if (!wanted.empty()) joinNodes(links,wanted,chosen,pin,message);
        else links.erase(links.begin()+at);
    }
    ImGui::PopID();
    if (message) wrapped(std::string(ICON_TRIANGLE_ALERT "  ")+message,notice);
    if (!node.at("args").empty()) {
        group("Ajustes");
        ImGui::PushID("ajustes");
        argumentFields(node,draft.at("params"),from);
        ImGui::PopID();
    }
    if (section("Posição no quadro",false)) {
        const double x = node.at("x").get<double>(), y = node.at("y").get<double>();
        realField("X","##x",node.at("x"),"%.0f",-1e6,1e6);
        realField("Y","##y",node.at("y"),"%.0f",-1e6,1e6);
        // Digitada, a posição do rascunho vale também na tela.
        if (node.at("x").get<double>() != x || node.at("y").get<double>() != y)
            if (const auto shown = display.find(chosen); shown != display.end()) display.erase(shown);
    }
    ImGui::Dummy({0,px(4)});
    if (ImGui::Button(ICON_TRASH_2 "  Remover nó",{-FLT_MIN,0})) removeNode(draft,chosen,display);
    hint("Leva junto as ligações dele. Delete no quadro faz o mesmo.");
}

// Diferenças da prévia e o que cada nó recusou.
void showGeneration(const Json& report) {
    if (report.empty()) return;
    const Json &counts = part(report,"counts"), &ids = part(report,"ids");
    group("Objetos gerados");
    constexpr Named changes[] = {{"added","Novos"},{"removed","Removidos"},{"changed","Alterados"},{"kept","Mantidos"}};
    for (const auto& change : changes) {
        const std::string key(change.key);
        fact(change.name,std::format("{}",counts.value(key,int64_t{0})));
        ImGui::PushID(key.c_str());
        readList("##ids",part(ids,key.c_str()),[](const Json& id) { return id.get<std::string>(); });
        ImGui::PopID();
    }
    for (const auto& [name,graph] : part(report,"reports").items()) {
        ImGui::PushID(name.c_str());
        if (section(std::format("Grafo {}: {} objetos###grafo",name,graph.value("accepted",int64_t{0})).c_str())) {
            fact("Semente",std::format("{}",graph.value("seed",int64_t{0})));
            for (const auto& [node,stat] : part(graph,"nodes").items()) {
                wrapped(std::format("{}: {} de {} aceitos",node,stat.value("out",int64_t{0}),stat.value("in",int64_t{0})),skin::text);
                for (const auto& [reason,count] : part(stat,"rejects").items())
                    wrapped(std::format(ICON_TRIANGLE_ALERT "  {}: {}",reason,count.get<int64_t>()),skin::notice);
            }
        }
        ImGui::PopID();
    }
}
} // namespace

// Grafos e objetos gerados do mundo aberto. Quadro e campos mexem no mesmo rascunho, que só vale depois da prévia.
void Editor::graphPanel(Json& operation) {
    auto& t = terrainTool;
    const Json &catalogue = t.info.at("pcg_catalog"), &state = part(t.info,"pcg"), &graphs = part(state,"graphs");
    if (const std::string owner = source+'\n'+word(t.info.at("id")); t.pcgOwner != owner) {
        t.pcgDraft = t.pcgItemDraft = t.pcgItemSource = nullptr;
        t.pcgGraph.clear();
        t.pcgSelection.clear();
        t.pcgItem.clear();
        t.pcgFilter.clear();
        t.leaveGraph();
        t.resetGraphView();
        t.pcgOwner = owner;
    }
    const auto savedGraph = graphs.find(t.pcgGraph);
    const bool editing = !t.pcgDraft.is_null(), unchanged = editing && savedGraph != graphs.end() && *savedGraph == t.pcgDraft;
    // Um rascunho com mudanças só dá lugar a outro quando o autor o descarta.
    const char* busy = editing && !unchanged ? "Envie ou descarte o rascunho atual primeiro." : "";
    const auto edit = [&](const std::string& name, Json graph) {
        t.leaveGraph();
        t.resetGraphView();
        t.pcgDraft = std::move(graph);
        t.pcgGraph = name;
        t.pcgSelection.clear();
        t.pcgOpen = true;
    };
    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);

    const auto graphList = [&] {
        group(std::format("Grafos: {}",graphs.size()).c_str());
        ImGui::PushID("grafos");
        for (const auto& [name,graph] : graphs.items()) {
            const bool current = editing && t.pcgGraph == name;
            ImGui::PushID(name.c_str());
            wrapped(std::format("{}  ·  {} nós{}",name,part(graph,"nodes").size(),current ? "  ·  em edição" : ""),skin::text);
            if (act(ICON_PENCIL "  Editar",current ? "" : busy,"Abre o quadro deste grafo.",-FLT_MIN)) {
                if (current) t.pcgOpen = true;
                else edit(name,graph);
            }
            if (ImGui::Button(ICON_REFRESH_CW "  Regenerar",{half,0})) operation = {{"op","regenerate"},{"id",name}};
            hint("Refaz os objetos deste grafo e dos que dependem dele, com prévia.");
            ImGui::SameLine();
            if (ImGui::Button(ICON_TRASH_2 "  Remover",{half,0})) operation = {{"op","graph-remove"},{"id",name}};
            hint("Mostra uma prévia sem este grafo nem os objetos dele.");
            ImGui::PopID();
        }
        ImGui::PopID();
        if (editing && !unchanged) {
            wrapped(std::format(ICON_PENCIL "  Rascunho de {} ainda não enviado.",t.pcgGraph),skin::notice);
            if (ImGui::Button("Continuar",{half,0})) t.pcgOpen = true;
            ImGui::SameLine();
            if (ImGui::Button("Descartar",{half,0})) t.pcgDraft = nullptr;
            hint("Joga fora o rascunho. O grafo do mundo não muda.");
        }
        caption("Novo grafo");
        ImGui::InputTextWithHint("##grafo","Nome do grafo",t.graphId,sizeof(t.graphId));
        const char* why = *busy ? busy : nameBlocked(t.graphId,graphs);
        if (act(ICON_PLUS "  Criar grafo",why,"Abre um quadro vazio. Nada vale até a prévia.",-FLT_MIN))
            edit(t.graphId,{{"format",1},{"seed",1u},{"runtime",false},{"params",Json::object()},{"nodes",Json::object()},
                            {"links",Json::array()},{"output",""}});
    };

    const auto objectList = [&] {
        const Json &results = part(state,"results"), &manual = part(state,"manual"), &guarded = part(state,"protected");
        // A lista de protegidos vem em ordem.
        const auto isGuarded = [&](const std::string& id) {
            size_t low = 0, high = guarded.size();
            while (low < high) {
                const size_t middle = (low+high)/2;
                if (word(guarded[middle]) < id) low = middle+1;
                else high = middle;
            }
            return low < guarded.size() && word(guarded[low]) == id;
        };
        inputText("##filtro","Filtrar por grafo, nó ou recurso",t.pcgFilter);
        t.pcgRows.clear();
        size_t generated = 0; // Os gerados vêm antes dos manuais.
        for (const Json* items : {&results,&manual}) {
            for (auto at = items->begin(); at != items->end(); ++at) {
                const char* wanted = t.pcgFilter.c_str();
                if (*wanted && !ImStristr(at.key().c_str(),nullptr,wanted,nullptr) &&
                    !ImStristr(word(at->at("resource")).c_str(),nullptr,wanted,nullptr)) continue;
                t.pcgRows.push_back(&at.key());
            }
            if (items == &results) generated = t.pcgRows.size();
        }
        const int count = int(t.pcgRows.size());
        wrapped(std::format("{} de {} objetos",count,results.size()+manual.size()));
        const float tall = std::round(ImGui::GetTextLineHeight()+px(7));
        if (count && ImGui::BeginChild("##lista",{0,tall*float(std::min(count,8))})) {
            ImGuiListClipper clipper;
            clipper.Begin(count,tall);
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const std::string& id = *t.pcgRows[size_t(i)];
                const bool fromGraph = size_t(i) < generated;
                const Json& item = (fromGraph ? results : manual).at(id);
                const std::string& resource = word(item.at("resource"));
                const char* note = !fromGraph ? "manual" : isGuarded(id) ? "protegido" : word(item.at("node")).c_str();
                ImGui::PushID(id.c_str());
                if (row(resource.c_str()+resource.rfind('/')+1,t.pcgItem == id,{.icon = fromGraph ? ICON_TREES : ICON_HAND,.note = note})) {
                    t.pcgItem = id;
                    t.pcgItemSource = nullptr;
                }
                hint(id.c_str());
                ImGui::PopID();
            }
        }
        if (count) ImGui::EndChild();
        if (generated > 1 && ImGui::Button(std::format("Converter os {} gerados da lista###converter",generated).c_str(),{-FLT_MIN,0})) {
            Json ids = Json::array();
            for (size_t i = 0; i < generated; ++i) ids.push_back(*t.pcgRows[i]);
            operation = {{"op","bake"},{"ids",std::move(ids)}};
        }
        if (generated > 1) hint("Passam a manuais: a regeneração não mexe mais neles.");

        const bool fromGraph = results.contains(t.pcgItem);
        if (!fromGraph && !manual.contains(t.pcgItem)) return;
        const std::string& id = t.pcgItem;
        const Json& item = (fromGraph ? results : manual).at(id);
        const bool kept = fromGraph && isGuarded(id);
        ImGui::PushID("objeto");
        group(fromGraph ? "Objeto gerado" : "Objeto manual");
        fact("Recurso",word(item.at("resource")));
        fact("Origem",word(item.at("graph"))+" / "+word(item.at("node")));
        if (fromGraph) {
            const Json& at = item.at("position");
            fact("Posição",std::format("{:.6g}, {:.6g}, {:.6g} m",at.at(0).get<double>(),at.at(1).get<double>(),at.at(2).get<double>()));
            if (ImGui::Button(kept ? ICON_LOCK_OPEN "  Desproteger" : ICON_LOCK "  Proteger",{half,0}))
                operation = {{"op","protect"},{"id",id},{"enabled",!kept}};
            hint(kept ? "A regeneração volta a poder mudar este objeto." : "A regeneração mantém este objeto como está.");
            ImGui::SameLine();
            if (ImGui::Button(ICON_HAND "  Converter",{half,0})) operation = {{"op","bake"},{"ids",Json::array({id})}};
            hint("Passa a manual: dá para mudar posição, escala e giro, e a regeneração não mexe nele.");
        } else {
            Json now = {{"position",item.at("position")},{"scale",item.at("scale")},{"yaw",item.at("yaw")}};
            if (t.pcgItemSource != now) t.pcgItemDraft = t.pcgItemSource = std::move(now);
            Json &draftItem = t.pcgItemDraft, &at = draftItem.at("position");
            realField("X","##x",at.at(0),"%.10g m",-DBL_MAX,DBL_MAX);
            realField("Altura","##y",at.at(1),"%.10g m",-DBL_MAX,DBL_MAX);
            realField("Z","##z",at.at(2),"%.10g m",-DBL_MAX,DBL_MAX);
            realField("Escala","##escala",draftItem.at("scale"),"%.10g",.01,100);
            realField("Giro","##giro",draftItem.at("yaw"),"%.10g°",-DBL_MAX,DBL_MAX);
            if (act("Ver prévia do objeto",draftItem == t.pcgItemSource ? "Mude uma medida primeiro." : "","Mostra o objeto na cena sem gravar.",-FLT_MIN))
                operation = {{"op","object-set"},{"id",id},{"item",draftItem}};
        }
        if (act(ICON_TRASH_2 "  Excluir objeto",kept ? "Desproteja antes de excluir." : "","O objeto não volta ao regenerar.",-FLT_MIN))
            operation = {{"op","exclude"},{"id",id}};
        ImGui::PopID();
    };

    if (section("Geração por regras",worldScene() && worldTool == WorldTool::Plants)) {
        ImGui::PushID("geracao");
        graphList();
        if (section("Objetos",false)) objectList();
        ImGui::PopID();
    }
    // Esc desiste primeiro da ligação em curso, que o quadro solta; sem ela, fecha a janela e guarda o rascunho.
    const bool leaving = std::exchange(t.pcgEscape,false) && t.pcgPending.empty();
    if (leaving || t.pcgDraft.is_null()) t.leaveGraph();
    if (!t.pcgOpen) return;

    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x*.5f,screen.y*.5f},ImGuiCond_FirstUseEver,{.5f,.5f});
    ImGui::SetNextWindowSize({screen.x*.97f,screen.y*.92f},ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints({std::min(px(340),screen.x),std::min(px(320),screen.y)},screen);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,1);
    const bool shown = ImGui::Begin(std::format("Grafo: {}###regras",t.pcgGraph).c_str(),&t.pcgOpen,
                                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleVar();
    if (shown) {
        Json &graphDraft = t.pcgDraft, &nodes = graphDraft.at("nodes");
        // Numa janela estreita o quadro fica por cima e os campos ocupam a largura toda.
        const bool stacked = room() < px(600);
        const ImVec2 board = stacked ? ImVec2{0,std::floor(ImGui::GetContentRegionAvail().y*.45f)} :
                                       ImVec2{room()-std::min(px(340),room()*.5f)-ImGui::GetStyle().ItemSpacing.x,0};
        // Um quadro por grafo: trocar de grafo com a janela aberta também lhe dá o foco.
        if (ImGui::BeginChild(("##quadro/"+t.pcgGraph).c_str(),board,ImGuiChildFlags_NavFlattened,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
            graphCanvas(t,catalogue);
        ImGui::EndChild();
        if (!stacked) ImGui::SameLine();
        ImGui::BeginChild("##inspetor",{0,0},ImGuiChildFlags_NavFlattened);
        const std::string missing = graphBlocked(graphDraft,catalogue);
        const std::string why = !missing.empty() ? missing : unchanged ? "O rascunho está igual ao grafo do mundo." : "";
        const float spacing = ImGui::GetStyle().ItemSpacing.y;
        const float foot = ImGui::GetFrameHeight()+2*spacing+
                           (why.empty() ? 0 : ImGui::CalcTextSize(why.c_str(),nullptr,false,room()).y+spacing);
        if (ImGui::BeginChild("##campos",{0,-foot},ImGuiChildFlags_NavFlattened)) {
            if (!nodes.contains(t.pcgSelection)) t.pcgSelection.clear();
            caption("Editar");
            if (beginCombo("##escolhido",t.pcgSelection.empty() ? "Grafo inteiro" : nodeTitle(nodes,t.pcgSelection).c_str())) {
                if (ImGui::Selectable("Grafo inteiro",t.pcgSelection.empty())) t.pcgSelection.clear();
                for (const auto& [name,node] : nodes.items()) {
                    ImGui::PushID(name.c_str());
                    if (ImGui::Selectable(nodeTitle(nodes,name).c_str(),name == t.pcgSelection)) t.pcgSelection = name;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            if (t.pcgSelection.empty()) graphFields(graphDraft,catalogue,t.paramId);
            else {
                const RuleSources from{graphs,part(district,"lots"),part(part(t.info,"surface"),"palette"),catalog,t.pcgGraph};
                ImGui::PushID(t.pcgSelection.c_str());
                nodeFields(graphDraft,catalogue,t.pcgSelection,t.pcgMessage,t.pcgDisplay,from);
                ImGui::PopID();
            }
            if (section("Novo nó")) {
                ImGui::PushID("novo");
                caption("Tipo");
                if (beginCombo("##tipo",t.pcgKind.empty() ? "Escolha o tipo" : named(ruleKinds,t.pcgKind))) {
                    for (const auto& [kind,spec] : catalogue.items()) {
                        const std::string line = std::format("{}  ·  {}",named(ruleKinds,kind),named(rulePins,word(spec.at("output"))));
                        ImGui::PushID(kind.c_str());
                        if (ImGui::Selectable(line.c_str(),kind == t.pcgKind)) {
                            t.pcgKind = kind;
                            std::snprintf(t.nodeId,sizeof(t.nodeId),"%s",freeName(nodes,kind).c_str());
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                hint("O nome depois do ponto é o que o nó produz.");
                caption("Nome");
                ImGui::InputTextWithHint("##nome","Nome do nó",t.nodeId,sizeof(t.nodeId));
                const char* blocked = !catalogue.contains(t.pcgKind) ? "Escolha o tipo do nó." : nameBlocked(t.nodeId,nodes);
                if (act(ICON_PLUS "  Adicionar nó",blocked,"Entra no quadro com ajustes de exemplo.",-FLT_MIN)) {
                    const Json& spec = catalogue.at(t.pcgKind);
                    const std::string name = t.nodeId;
                    const double shift = double(nodes.size()%6)*28;
                    nodes[name] = {{"kind",t.pcgKind},{"x",40-double(t.pcgPan.x)+shift},{"y",64-double(t.pcgPan.y)+shift},
                                   {"args",spec.at("defaults")}};
                    t.pcgDisplay.erase(name);
                    if (word(spec.at("output")) == "objects" && word(graphDraft.at("output")).empty()) graphDraft["output"] = name;
                    t.pcgSelection = name;
                    std::snprintf(t.nodeId,sizeof(t.nodeId),"%s",freeName(nodes,t.pcgKind).c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::Dummy({0,0});
        if (!why.empty()) wrapped(why,missing.empty() ? skin::soft : skin::notice);
        if (act("Ver prévia da geração",why.c_str(),"Mostra os objetos na cena sem gravar.",-FLT_MIN))
            operation = {{"op","graph-set"},{"id",t.pcgGraph},{"graph",graphDraft}};
        ImGui::EndChild();
    }
    t.pcgActive = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    t.pcgBusy = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup);
    ImGui::End();
    if (!t.pcgOpen) t.leaveGraph();
}

// Começa a prévia transitória do gesto; posicionar o início e proteger não mudam a malha.
void Editor::brushBegin() {
    const auto& t = terrainTool;
    if (t.tool == BrushStroke::Spawn || t.tool == BrushStroke::Mask || t.path.empty()) return;
    const std::shared_ptr<const HeightGrid> grid = mesh.room->heightGrid;
    BrushStroke::Setup setup{.tool = t.tool, .radius = t.radius, .strength = t.strength, .softness = t.softness,
                             .amount = t.amount, .level = t.heights[0], .ramp = {t.heights[0],t.heights[1]},
                             .frequency = t.frequency, .amplitude = t.amplitude, .seed = t.seed};
    if (t.tool == BrushStroke::Level && t.capture)
        if (const auto ground = grid->sample(glm::dvec2(t.path.front()))) setup.level = ground->height;
    if (t.tool == BrushStroke::Paint) {
        const std::string id = t.info.at("surface").at("palette").at(size_t(t.paintIndex)).at("id");
        for (size_t k = 0; k < grid->palette.size(); ++k) if (grid->palette[k].id == id) setup.channel = int(k);
    }
    BrushStroke::Protection protection;
    const Json& layer = t.info.at("layer_info").at(size_t(t.layer));
    if (const auto mask = layer.find("mask"); mask != layer.end())
        for (const auto& [name,value] : mask->items()) { // Chaves "i,j" da grade.
            uint32_t i = 0, j = 0;
            const char* end = name.data()+name.size();
            const char* comma = std::from_chars(name.data(),end,i).ptr;
            std::from_chars(comma+1,end,j);
            protection.emplace(size_t(j)*(size_t(grid->nx)+1)+i,value.get<float>());
        }
    brush.begin(grid,setup,std::move(protection));
}

void Editor::brushRevert() {
    terrainTool.gesture = false;
    if (!brush.active()) return;
    brush.clear();
    renderer->revertPreview(); // Grade e setores voltam exatamente ao que eram antes da primeira prévia.
}

const char* Editor::paintBlocked() const {
    const auto& t = terrainTool;
    if (worldProject && worldTool == WorldTool::Plants) {
        if (t.plantModel.empty()) return "Escolha um modelo de vegetação antes de pintar.";
        if (!t.plantDensity) return "A densidade está em 0%. Aumente para plantar.";
        return "";
    }
    if (t.tool == BrushStroke::Spawn) return "";
    const bool material = t.tool == BrushStroke::Paint, sculpting = t.tool <= BrushStroke::Noise;
    const auto listed = t.info.find("layer_info");
    if (listed == t.info.end()) return "";
    const Json& layers = *listed;
    if (t.layer < 0 || t.layer >= int(layers.size()))
        return sculpting ? "Escolha uma camada antes de esculpir." : "Escolha uma camada antes de pintar.";
    const Json& layer = layers[size_t(t.layer)];
    if (sculpting) {
        if (layer.at("stage") != "sculpt") return "Escolha uma camada de escultura para mexer no relevo.";
        return layer.at("enabled").get<bool>() ? "" : "Ative a camada escolhida antes de esculpir.";
    }
    if (material) {
        const auto surface = t.info.find("surface");
        if (surface == t.info.end()) return "Este mundo ainda não tem bioma. Escolha um antes de pintar.";
        if (t.paintIndex < 0 || t.paintIndex >= int(surface->at("palette").size())) return "Escolha um material da paleta.";
        if (layer.at("stage") != "finish") return "Escolha uma camada de acabamento para pintar material.";
    }
    if (!layer.at("enabled").get<bool>()) return "Ative a camada escolhida antes de pintar.";
    const Json& atlas = t.info.at("atlas");
    if (atlas.at("total").get<int64_t>() > atlas.at("limit").get<int64_t>()) return "O atlas passou do limite. Reduza materiais ou modelos.";
    return "";
}

void Editor::filterPlants() {
    auto& t = terrainTool;
    const auto query = search::fold(t.plantFilter);
    t.plantFound.clear();
    t.plantCursor = query.empty() ? -1 : 0;
    for (int i = 0; i < int(t.plants.size()); ++i) {
        const auto& plant = t.plants[size_t(i)];
        if (!search::matches(plant.name+' '+plant.id,query)) continue;
        if (query.empty() && plant.id == t.plantModel) t.plantCursor = int(t.plantFound.size());
        t.plantFound.push_back(i);
    }
}

void Editor::plantPicker() {
    auto& t = terrainTool;
    const auto current = std::ranges::find(t.plants,t.plantModel,&TerrainTool::Plant::id);
    // Dica do último item: nome e recurso inteiros e, se houver, por que falta a miniatura.
    const auto describe = [](const TerrainTool::Plant& plant, const Json* missing = nullptr) {
        if (!ImGui::BeginItemTooltip()) return;
        ImGui::PushTextWrapPos(px(420));
        ImGui::TextUnformatted(plant.name.c_str());
        ImGui::TextColored(skin::soft,"%s",plant.id.c_str());
        if (missing) ImGui::TextColored(skin::notice,"Sem miniatura. %s",missing->is_string() ? word(*missing).c_str() : "");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    };
    // O nome do campo fica em linha própria: no inspetor estreito a escolha precisa da largura toda.
    ImGui::TextColored(skin::soft,"Modelo");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (!beginCombo("##planta",current == t.plants.end() ? "Escolher modelo" : current->name.c_str(),ImGuiComboFlags_HeightLargest)) {
        if (current != t.plants.end()) describe(*current);
        return;
    }
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float width = std::min(px(352),screen.x*.9f), view = std::min(px(330),screen.y*.5f);
    bool reveal = ImGui::IsWindowAppearing();
    if (reveal) {
        t.plantFilter.clear();
        filterPlants();
        ImGui::SetKeyboardFocusHere();
    }
    if (inputText("##filtroPlanta","Buscar por nome ou pasta",t.plantFilter,width)) {
        filterPlants();
        reveal = true;
    }
    const bool typing = ImGui::IsItemActive();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape,false)) ImGui::CloseCurrentPopup();

    int picked = -1; // Posição em `plantFound`.
    if (ImGui::BeginChild("##modelos",{width,view})) {
        const int count = int(t.plantFound.size());
        if (!count) wrapped(t.plants.empty() ? "Nenhum modelo neste projeto." : "Nenhum modelo corresponde à busca.");
        const float gap = px(6), inset = px(6), side = px(72), line = ImGui::GetTextLineHeight(), avail = room();
        const int columns = std::max(1,int((avail+gap)/(px(104)+gap)));
        const float wide = std::floor((avail-gap*float(columns-1))/float(columns)), high = std::round(side+2*line+px(16)), step = high+gap;
        const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key); };
        if (count) {
            int next = t.plantCursor;
            if (pressed(ImGuiKey_DownArrow)) next = next < 0 ? 0 : std::min(next+columns,count-1);
            if (pressed(ImGuiKey_UpArrow) && next >= columns) next -= columns;
            if (!typing && pressed(ImGuiKey_RightArrow)) next = std::min(next+1,count-1);
            if (!typing && pressed(ImGuiKey_LeftArrow) && next > 0) --next;
            reveal |= next != t.plantCursor;
            t.plantCursor = next;
            if (next >= 0 && next < count && (ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false)))
                picked = next;
        }
        if (reveal) {
            const float top = float(std::max(0,t.plantCursor)/columns)*step, scroll = ImGui::GetScrollY();
            if (top < scroll) ImGui::SetScrollY(top);
            else if (top+high > scroll+view) ImGui::SetScrollY(top+high-view);
        }
        bool asked = false; // Uma miniatura nova por quadro: a primeira de um modelo é calculada na hora.
        const auto picture = [&](const std::string& id) -> const Json* {
            // Os recursos usados na cena e os importados já vieram com o catálogo da Biblioteca.
            if (const auto known = catalog.find(id); known != catalog.end())
                if (const auto* tiles = modelThumbnail(*known)) return tiles;
            if (const auto found = t.plantPictures.find(id); found != t.plantPictures.end()) return &found->second;
            if (asked || terrainStep != TerrainStep::Idle || t.preview) return nullptr;
            asked = true;
            // Entra antes do pedido: uma falha do canal não vira um pedido por quadro.
            const Json& slot = t.plantPictures.emplace(id,"Sem resposta da sessão.").first->second;
            request("thumbnail",house,{{"resource",id}});
            return &slot;
        };
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{gap,gap});
        ImGuiListClipper clipper;
        clipper.Begin((count+columns-1)/columns,step);
        while (clipper.Step()) for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            for (int i = row*columns; i < std::min(count,(row+1)*columns); ++i) {
                const auto& plant = t.plants[size_t(t.plantFound[size_t(i)])];
                const bool on = plant.id == t.plantModel;
                if (i%columns) ImGui::SameLine();
                ImGui::PushID(plant.id.c_str());
                if (ImGui::InvisibleButton("##modelo",{wide,high})) picked = i;
                ImGui::PopID();
                if (!ImGui::IsItemVisible()) continue;
                const ImVec2 low = ImGui::GetItemRectMin(), far = ImGui::GetItemRectMax();
                auto& draw = *ImGui::GetWindowDrawList();
                draw.AddRectFilled(low,far,ImGui::GetColorU32(on ? skin::selection : ImGui::IsItemHovered() ? skin::hover : skin::strip),3);
                const Json* tiles = picture(plant.id);
                const bool ready = tiles && tiles->is_array();
                const ImVec2 corner{low.x+std::floor((wide-side)*.5f),low.y+px(6)};
                drawThumbnail(draw,corner,side,ready ? tiles : nullptr);
                if (!ready) {
                    // Nunca uma imagem de outro modelo: a falta aparece escrita.
                    const char* text = tiles ? "Sem\nminiatura" : ICON_LOADER_CIRCLE;
                    const ImVec2 size = ImGui::CalcTextSize(text);
                    draw.AddText({corner.x+(side-size.x)*.5f,corner.y+(side-size.y)*.5f},ImGui::GetColorU32(skin::dim),text);
                }
                const ImVec4 clip{low.x+inset,corner.y+side+px(3),far.x-inset,far.y-px(3)};
                draw.AddText(nullptr,0,{clip.x,clip.y},ImGui::GetColorU32(on ? skin::chosen : skin::text),plant.name.c_str(),
                             plant.name.c_str()+plant.name.size(),clip.z-clip.x,&clip);
                // Escolhido: borda grossa e marca. Posição do teclado: borda clara e fina.
                if (on) {
                    draw.AddRect(low,far,ImGui::GetColorU32(accent),3,0,px(2));
                    draw.AddText({far.x-px(21),low.y+px(4)},ImGui::GetColorU32(accent),ICON_CHECK);
                } else draw.AddRect(low,far,ImGui::GetColorU32(i == t.plantCursor ? skin::text : skin::outline),3);
                describe(plant,ready ? nullptr : tiles);
            }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    if (picked >= 0) {
        t.plantModel = t.plants[size_t(t.plantFound[size_t(picked)])].id;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndCombo();
}

// Mundo e relevo do bairro. Toda mudança vira uma prévia, que o autor salva ou cancela.
// `embedded`: dentro da janela atual (inspetor da aba Mundo), só com o que `scope` mostra.
void Editor::terrainPanel(bool embedded, Ground scope) {
    auto& t = terrainTool;
    auto& f = terrainForm;
    const bool all = scope == Ground::All, terrain = all || scope == Ground::Terrain, paint = all || scope == Ground::Paint;
    bool shown = true;
    if (!embedded) {
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        const float inset = px(12);
        ImGui::SetNextWindowPos({canvas.at.x+inset,canvas.at.y+inset},ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize({std::min(px(380),screen.x*.9f),std::clamp(canvas.size.y-2*inset,px(220),px(600))},ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints({std::min(px(320),screen.x),std::min(px(160),screen.y)},screen);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,1);
        // Com uma prévia aberta não há botão de fechar: primeiro salvar ou cancelar.
        shown = ImGui::Begin("Terreno",t.preview ? nullptr : &t.open,ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
        ImGui::PopStyleVar();
    }

    // O pedido sai depois do painel: a resposta troca `t.info` e `t.report`, lidos aqui por referência.
    enum class Ask { None, Preview, Save, Cancel, Export } ask = Ask::None;
    Json operation;
    const auto propose = [&](Json wanted) {
        operation = std::move(wanted);
        ask = Ask::Preview;
    };
    const auto baseFields = [&] {
        ImGui::PushID("base");
        int kind = f.noise;
        label("Base");
        if (ui::combo("##tipo",&kind,baseNames)) f.noise = kind == 1;
        measure("Altura","##altura",f.height,"%.6g m");
        if (f.noise) {
            seedField(t.seed);
            measure("Frequência","##frequencia",t.frequency,"%.6g /m",1e-6f,.001f);
            measure("Amplitude","##amplitude",t.amplitude,"%.6g m",0);
        }
        ImGui::PopID();
    };
    const auto base = [&]() -> Json {
        if (!f.noise) return {{"kind","flat"},{"height",decimal(f.height)}};
        return {{"kind","noise"},{"version",1},{"height",decimal(f.height)},{"seed",t.seed},
                {"frequency",decimal(t.frequency)},{"amplitude",decimal(t.amplitude)}};
    };
    const auto review = [&] {
        // O relatório rola sozinho; as duas ações ficam no rodapé, seja qual for o tamanho dele.
        const auto& style = ImGui::GetStyle();
        const float actions = type.bold->FontSize+2*style.FramePadding.y+ImGui::GetFrameHeight()+2*style.ItemSpacing.y;
        if (ImGui::BeginChild("##relatorio",{0,-actions})) {
            if (scope == Ground::Plants) headline(ICON_TREES,"Prévia da vegetação","Nada foi gravado ainda.");
            else headline(ICON_MOUNTAIN,"Prévia do relevo","Nada foi gravado ainda.");
            const Json none = Json::array();
            const auto listOf = [&](const char* key) -> const Json& {
                const auto found = t.report.find(key);
                return found != t.report.end() && found->is_array() ? *found : none;
            };
            for (const auto& warning : listOf("warnings")) wrapped(ICON_TRIANGLE_ALERT "  "+warning.get<std::string>(),skin::notice);
            showGeneration(part(t.report,"pcg"));
            const Json &regions = listOf("regions"), &buildings = listOf("buildings");
            group(std::format("Regiões refeitas: {}",regions.size()).c_str());
            readList("##regioes",regions,[](const Json& at) {
                return std::format("X {}  ·  Z {}",at.at(0).get<int64_t>(),at.at(1).get<int64_t>());
            });
            group(std::format("Construções, ruas e lotes na área: {}",buildings.size()).c_str());
            readList("##construcoes",buildings,[](const Json& id) { return id.get<std::string>(); });
            if (const auto estimate = t.report.find("estimate"); estimate != t.report.end() && estimate->is_object()) {
                group("Estimativa do mundo inteiro");
                showEstimate(*estimate);
            }
            if (const auto atlas = t.report.find("atlas"); atlas != t.report.end() && atlas->is_object()) {
                group("Atlas do bairro com esta mudança");
                showAtlas(*atlas);
            }
        }
        ImGui::EndChild();
        if (primary(scope == Ground::Plants ? ICON_SAVE "  Salvar vegetação" : ICON_SAVE "  Salvar relevo",{-FLT_MIN,0}))
            ask = Ask::Save;
        if (ImGui::Button("Cancelar",{-FLT_MIN,0})) ask = Ask::Cancel;
        hint("Volta ao estado salvo.");
    };
    const auto creation = [&] {
        headline(ICON_MOUNTAIN,"Criar mundo","Este bairro ainda não tem relevo.");
        ImGui::PushID("criar");
        measures("Origem X, Z","##origem",f.origin);
        measures("Tamanho X, Z","##tamanho",f.size,0);
        measure("Espaçamento","##espacamento",f.spacing,"%.6g m",0);
        hint("Distância entre duas amostras de altura. O tamanho precisa ser múltiplo dela.");
        label("Região");
        if (ImGui::InputInt("##regiao",&f.region,0,0)) f.region = std::max(1,f.region);
        hint("Células por lado de cada região. Um gesto refaz só as regiões que toca.");
        measures("Início X, Z","##inicio",f.spawn);
        hint("Onde o jogador começa no mundo.");
        ImGui::PopID();
        baseFields();

        const double spacing = decimal(f.spacing);
        const auto cells = [&](float size) { return spacing > 0 ? std::round(decimal(size)/spacing) : 0.; };
        const double x = cells(f.size[0]), z = cells(f.size[1]);
        const bool valid = std::isfinite(x) && std::isfinite(z) && x >= 1 && z >= 1;
        group("Estimativa");
        if (valid) {
            fact("Amostras",std::format("{:.0f} ({:.0f} × {:.0f})",(x+1)*(z+1),x+1,z+1));
            fact("Regiões X × Z",std::format("{:.0f} × {:.0f}",std::ceil(x/f.region),std::ceil(z/f.region)));
        } else wrapped("O tamanho precisa ter ao menos um espaçamento, e o espaçamento ser maior que zero.",skin::notice);
        ImGui::Dummy({0,px(4)});
        if (!act("Ver prévia do mundo",valid ? "" : "Corrija o tamanho ou o espaçamento.","Mostra o mundo na cena sem gravar.",-FLT_MIN)) return;
        Json layer = {{"id","escultura"},{"enabled",true},{"stage","sculpt"},{"delta",Json::object()}};
        Json grid = {{"origin",Json::array({decimal(f.origin[0]),decimal(f.origin[1])})},
                     {"size",Json::array({decimal(f.size[0]),decimal(f.size[1])})},
                     {"spacing",spacing},{"region",f.region}};
        Json world = {{"format",1},{"id","mundo"},{"enabled",true},{"grid",std::move(grid)},{"material","grounds_earth"},
                      {"spawn",Json::array({decimal(f.spawn[0]),decimal(f.spawn[1])})},{"base",base()}};
        world["layers"] = Json::array();
        world["layers"].push_back(std::move(layer));
        propose({{"op","create"},{"world",std::move(world)}});
    };
    const auto presetOf = [&]() -> const Json* {
        const auto found = t.info.find("preset");
        return found != t.info.end() && !found->is_null() ? &*found : nullptr;
    };
    const auto materials = [&](bool enabled) {
        if (!section("Materiais do solo")) return;
        const Json& atlas = t.info.at("atlas");
        showAtlas(atlas);
        if (const auto error = t.info.find("preset_error"); error != t.info.end() && error->is_string())
            wrapped(ICON_TRIANGLE_ALERT "  Bioma do projeto: "+word(*error),skin::notice);
        const Json* preset = presetOf();
        if (!preset) return;
        const auto palette = preset->find("palette");
        if (palette == preset->end() || !palette->is_array()) {
            wrapped(ICON_TRIANGLE_ALERT "  O bioma do projeto não tem paleta.",skin::notice);
            return;
        }
        const int64_t limit = atlas.at("limit").get<int64_t>(), total = atlas.at("models").get<int64_t>()+int64_t(palette->size());
        fact("Bioma do projeto",std::format("{} materiais  ·  total {} de {}",palette->size(),total,limit));
        const auto surface = t.info.find("surface");
        const std::string why = !enabled ? "Ative o mundo antes de escolher o bioma." :
                                total > limit ? std::format("O atlas teria {} camadas e o limite é {}. Reduza materiais ou modelos.",total,limit) :
                                !t.biomeDraft.is_null() ? "Envie ou cancele a edição do bioma primeiro." :
                                surface != t.info.end() && *surface == *preset ? "Este mundo já usa o bioma do projeto." : "";
        if (!why.empty()) wrapped(why,total > limit ? skin::notice : skin::soft);
        if (act("Usar bioma do projeto",why.c_str(),"Mostra uma prévia antes de gravar.",-FLT_MIN)) propose({{"op","biome-set"},{"surface",*preset}});
    };
    const auto biome = [&] {
        // O ID do mundo pode repetir em outro bairro; a origem distingue os dois.
        const std::string owner = source+'\n'+word(t.info.at("id"));
        if (!t.biomeDraft.is_null() && t.biomeOwner != owner) t.biomeDraft = nullptr;
        if (!section("Regras do bioma")) return;
        ImGui::PushID("bioma");
        if (t.biomeDraft.is_null()) {
            const auto surface = t.info.find("surface");
            const Json* from = surface != t.info.end() ? &*surface : presetOf();
            const bool usable = from && editable(*from);
            if (from && !usable) wrapped("O bioma do projeto tem campos ausentes ou inválidos; a edição começa vazia.",skin::notice);
            if (ImGui::Button(ICON_PENCIL "  Editar bioma",{-FLT_MIN,0})) {
                if (usable) t.biomeDraft = *from;
                else t.biomeDraft = {{"base",""},{"palette",Json::array()},{"rules",Json::array()},{"water",Json::array()}};
                t.biomeOwner = owner;
            }
            hint("Muda materiais, regras e margens num rascunho. Nada vale até a prévia.");
        } else {
            Json& draft = t.biomeDraft;
            paletteFields(draft);
            ruleFields(draft);
            waterFields(draft.at("water"),t.info.at("spawn"));
            const Json& atlas = t.info.at("atlas");
            const int64_t limit = atlas.at("limit").get<int64_t>(), total = atlas.at("models").get<int64_t>()+int64_t(draft.at("palette").size());
            ImGui::Dummy({0,px(4)});
            fact("Atlas previsto",std::format("{} de {} camadas",total,limit));
            const std::string why = biomeBlocked(draft,total,limit);
            if (!why.empty()) wrapped(why,skin::notice);
            if (act("Ver prévia do bioma",why.c_str(),"Mostra o bioma na cena sem gravar.",-FLT_MIN)) propose({{"op","biome-set"},{"surface",draft}});
            if (ImGui::Button("Cancelar edição",{-FLT_MIN,0})) t.biomeDraft = nullptr;
            hint("Descarta o rascunho do bioma.");
        }
        ImGui::PopID();
    };
    const auto infrastructure = [&] {
        const std::string owner = source+'\n'+word(t.info.at("id"));
        if (!t.infraDraft.is_null() && t.infraOwner != owner) t.infraDraft = nullptr;
        const bool roads = all || scope == Ground::Streets, waters = all || scope == Ground::Water;
        if (!section(all ? "Infraestrutura" : roads ? "Perfil no relevo" : "Rios e lagos")) return;
        const auto relevant = [&](const Json& spec) {
            const std::string_view kind = familyOf(spec).kind;
            return kind == "river" || kind == "lake" ? waters : roads;
        };
        ImGui::PushID("infraestrutura");
        if (t.infraDraft.is_null() || !relevant(t.infraDraft)) {
            const auto edit = [&](const std::string& id, Json spec) {
                t.infraDraft = std::move(spec);
                t.infraId = id;
                t.infraOwner = owner;
            };
            const Json &existing = t.info.at("infrastructure"), &proposals = t.info.at("proposals");
            const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
            group(std::format("No relevo: {}",std::ranges::count_if(existing,relevant)).c_str());
            ImGui::PushID("existentes");
            for (const auto& [id,spec] : existing.items()) {
                if (!relevant(spec)) continue;
                const Family& family = familyOf(spec);
                ImGui::PushID(id.c_str());
                fact(family.name,id);
                if (ImGui::Button(ICON_PENCIL "  Editar",{half,0})) edit(id,spec);
                ImGui::SameLine();
                if (ImGui::Button(ICON_TRASH_2 "  Remover",{half,0})) propose({{"op",std::string(family.op)+"-remove"},{"id",id}});
                hint("Mostra uma prévia do solo sem esta intervenção.");
                ImGui::PopID();
            }
            ImGui::PopID();
            if (roads) group(std::format("Ruas e lotes da planta: {}",proposals.size()).c_str());
            ImGui::PushID("sugestoes");
            if (roads) for (const auto& [id,spec] : proposals.items()) {
                const Family& family = familyOf(spec);
                ImGui::PushID(id.c_str());
                if (row(id.c_str(),false,{.icon = family.icon,.note = existing.contains(id) ? "refazer" : family.name})) edit(id,spec);
                hint("Abre um rascunho com as medidas da planta.");
                ImGui::PopID();
            }
            ImGui::PopID();
            if (waters) {
            group("Água");
            label("Novo ID");
            ImGui::InputTextWithHint("##agua","ID do rio ou lago",t.waterId,sizeof(t.waterId));
            const std::string wanted = t.waterId;
            const char* why = wanted.empty() ? "Informe o ID do rio ou lago." :
                              wanted.contains('/') || wanted.front() == ' ' || wanted.back() == ' ' ? "O ID não aceita barras nem espaços nas pontas." :
                              existing.contains(wanted) || proposals.contains(wanted) ? "Esse ID já está em uso." : "";
            const auto create = [&](const char* kind) {
                edit(wanted,{{"kind",kind},{"path",Json::array()},{"levels",Json::array()},{"width",4.},{"blend",2.},{"depth",1.}});
                t.waterId[0] = '\0';
            };
            if (act(ICON_PLUS "  Rio",why,"Desenha o eixo do rio por pontos.",half)) create("river");
            ImGui::SameLine();
            if (act(ICON_PLUS "  Lago",why,"Desenha a margem do lago por pontos.",half)) create("lake");
            }
        } else {
            Json& draft = t.infraDraft;
            const Family& family = familyOf(draft);
            fact(family.name,t.infraId);
            ImGui::PushID(t.infraId.c_str());
            infraFields(draft,t.info.at("spawn"));
            ImGui::PopID();
            const std::string_view kind = family.kind;
            const char* why = kind == "river" && draft.at("path").size() < 2 ? "O rio precisa de pelo menos dois pontos." :
                              kind == "lake" && (draft.at("path").size() < 4 || !closedShore(draft.at("path"))) ?
                                  "Feche a margem do lago com pelo menos três pontos." : "";
            ImGui::Dummy({0,px(4)});
            if (*why) wrapped(why,skin::notice);
            if (act("Ver prévia da intervenção",why,"Mostra o relevo na cena sem gravar.",-FLT_MIN))
                propose({{"op",std::string(family.op)+"-set"},{"id",t.infraId},{"spec",draft}});
            if (ImGui::Button("Cancelar edição",{-FLT_MIN,0})) t.infraDraft = nullptr;
            hint("Descarta o rascunho da intervenção.");
        }
        ImGui::PopID();
    };
    const auto summary = [&](bool enabled) {
        const Json &grid = t.info.at("grid"), &origin = grid.at("origin"), &size = grid.at("size"), &spawn = t.info.at("spawn");
        const auto pair = [](const Json& at) { return std::format("{:.6g}, {:.6g} m",at.at(0).get<double>(),at.at(1).get<double>()); };
        headline(ICON_MOUNTAIN,t.info.at("id").get_ref<const std::string&>().c_str(),enabled ? "Mundo ativo" : "Mundo desativado");
        if (terrain) {
            if (ImGui::Button(enabled ? "Desativar mundo" : "Ativar mundo",{-FLT_MIN,0})) propose({{"op","enable"},{"enabled",!enabled}});
            hint("Mostra uma prévia antes de gravar. O relevo continua guardado quando o mundo está desativado.");
        }
        if (paint) materials(enabled);
        if (enabled) {
            if (paint) biome();
            if (all || scope == Ground::Streets || scope == Ground::Water) infrastructure();
        }
        if (terrain && section("Grade")) {
            fact("Origem X, Z",pair(origin));
            fact("Tamanho X, Z",pair(size));
            fact("Espaçamento",std::format("{:.6g} m",grid.at("spacing").get<double>()));
            fact("Região",std::format("{} células",grid.at("region").get<int64_t>()));
            fact("Início X, Z",pair(spawn));
            fact("Material",t.info.at("material").get<std::string>());
            showEstimate(t.info.at("estimate"));
        }
        if (terrain && enabled && section("Expandir mapa",false)) {
            const double span = grid.at("spacing").get<double>()*grid.at("region").get<int>();
            wrapped(std::format("Regiões a acrescentar em cada direção. Cada região mede {:.6g} m.",span));
            constexpr const char* sides[]{"Oeste (−X)", "Leste (+X)", "Norte (−Z)", "Sul (+Z)"};
            for (int i = 0; i < 4; ++i) {
                label(sides[i]);
                ImGui::PushID(i);
                ImGui::InputInt("##regioes",&t.expand[i]);
                t.expand[i] = std::max(0,t.expand[i]);
                ImGui::PopID();
            }
            const auto& [left,right,up,down] = t.expand;
            const double width = size[0].get<double>()+span*(double(left)+right);
            const double depth = size[1].get<double>()+span*(double(up)+down);
            fact("Novo tamanho",std::format("{:.6g} × {:.6g} m",width,depth));
            const char* why = left || right || up || down ? "" : "Acrescente pelo menos uma região.";
            if (act("Ver prévia da expansão",why,"Preserva o terreno atual e acrescenta as faixas escolhidas.",-FLT_MIN)) {
                Json next = grid;
                next["origin"] = {origin[0].get<double>()-span*left,origin[1].get<double>()-span*up};
                next["size"] = {width,depth};
                propose({{"op","resize"},{"grid",std::move(next)}});
            }
        }
        if (terrain && section("Trocar base",false)) {
            wrapped("As camadas de escultura ficam por cima da base nova.");
            baseFields();
            if (ImGui::Button("Ver prévia da base",{-FLT_MIN,0})) propose({{"op","base"},{"base",base()}});
        }
        if ((terrain || paint) && section("Camadas")) {
            const Json& ids = t.info.at("layer_info");
            t.layer = std::clamp(t.layer,0,std::max(0,int(ids.size())-1));
            if (ids.empty()) wrapped("Este mundo não tem camadas; só o início do jogador pode mudar.",skin::notice);
            else if (enabled) wrapped("O pincel escreve na camada escolhida.");
            ImGui::PushID("camadas");
            ImGui::BeginDisabled(!enabled);
            for (int i = 0; i < int(ids.size()); ++i) {
                const Json& layer = ids[size_t(i)];
                const std::string& id = word(layer.at("id"));
                const bool on = enabled && t.layer == i;
                ImGui::PushID(i);
                if (row(id.c_str(),on,{.icon = ICON_LAYERS,.note = on ? "escolhida" : ""})) t.layer = i;
                label(stageName(word(layer.at("stage"))));
                bool active = layer.at("enabled").get<bool>();
                if (ui::checkbox("Ativa",&active)) propose({{"op","layer-set"},{"layer",id},{"enabled",active}});
                hint("Mostra uma prévia. A camada guarda o que tem enquanto está desativada.");
                ImGui::PopID();
            }
            ImGui::EndDisabled();
            label("Nova camada");
            ImGui::InputTextWithHint("##acabamento","ID do acabamento",t.finishId,sizeof(t.finishId));
            const std::string_view wanted = t.finishId;
            const char* why = !enabled ? "Ative o mundo antes de adicionar camadas." :
                              wanted.empty() ? "Informe o ID da camada." :
                              std::ranges::any_of(ids,[&](const Json& layer) { return word(layer.at("id")) == wanted; }) ? "Já existe uma camada com esse ID." : "";
            if (act(ICON_PLUS "  Adicionar acabamento",why,"Camada para pintar material sobre o relevo.",-FLT_MIN))
                propose({{"op","finish-add"},{"layer",std::string(wanted)}});
            ImGui::PopID();
        }
    };
    const auto brush = [&] {
        enum { Raise, Lower, Smooth, Level, Ramp, Noise, Spawn, Paint, Mask };
        if (!section("Pincel")) return;
        ImGui::PushID("pincel");
        const auto offered = [&](std::span<const char* const> every) {
            return scope == Ground::Terrain ? every.first(Paint) : scope == Ground::Paint ? every.subspan(Paint) : every;
        };
        const int first = scope == Ground::Paint ? int(Paint) : 0;
        int chosen = t.tool-first;
        if (toolGrid("ferramentas",&chosen,offered(brushIcons),offered(brushNames))) t.tool = chosen+first;
        if (t.tool != Spawn) {
            measure("Raio","##raio",t.radius,"%.6g m",.01f);
            slide("Força","##forca",t.strength,"%.2f",0,1);
            slide("Suavidade","##suavidade",t.softness,"%.2f",0,1);
            hint("Quanto da borda do pincel perde força aos poucos.");
        }
        if (t.tool == Raise || t.tool == Lower) measure("Altura","##quantia",t.amount,"%.6g m",0);
        else if (t.tool == Level) {
            ui::checkbox("Usar a altura do início do traço",&t.capture);
            if (!t.capture) measure("Altura final","##nivel",t.heights[0],"%.6g m");
        } else if (t.tool == Ramp) {
            measure("Altura inicial","##de",t.heights[0],"%.6g m");
            measure("Altura final","##ate",t.heights[1],"%.6g m");
        } else if (t.tool == Noise) {
            seedField(t.seed);
            measure("Frequência","##frequencia",t.frequency,"%.6g /m",1e-6f,.001f);
            measure("Amplitude","##amplitude",t.amplitude,"%.6g m",0);
        } else if (t.tool == Paint) {
            if (const auto surface = t.info.find("surface"); surface != t.info.end()) {
                const Json& palette = surface->at("palette");
                t.paintIndex = std::clamp(t.paintIndex,0,std::max(0,int(palette.size())-1));
                group("Material");
                for (int i = 0; i < int(palette.size()); ++i) {
                    const bool on = t.paintIndex == i;
                    ImGui::PushID(i);
                    if (row(word(palette[size_t(i)].at("id")).c_str(),on,{.icon = ICON_DROPLET,.note = on ? "escolhido" : ""})) t.paintIndex = i;
                    ImGui::PopID();
                }
            }
        } else if (t.tool == Mask) {
            slide("Valor","##protecao",t.maskValue,"%.2f",0,1);
            wrapped("0 protege a camada escolhida dos pincéis; 1 deixa livre.");
        }
        if (const char* why = paintBlocked(); *why) wrapped(std::string(ICON_TRIANGLE_ALERT "  ")+why,skin::notice);
        wrapped(t.tool == Spawn ? "Clique no terreno para escolher onde o jogador começa." :
                t.tool == Ramp ? "Arraste do começo ao fim da rampa; solte para validar a prévia. Esc cancela o gesto." :
                                 "Arraste para ver o traço; solte para validar a prévia. Esc cancela o gesto.");
        ImGui::PopID();
    };
    const auto heightmap = [&] {
        if (!section("Mapa de alturas",false)) return;
        ImGui::PushID("mapa");
        const Json &grid = t.info.at("grid"), &size = grid.at("size");
        const double spacing = grid.at("spacing").get<double>();
        const auto samples = [&](size_t axis) { return int64_t(std::llround(size.at(axis).get<double>()/spacing))+1; };
        const int64_t width = samples(0), height = samples(1);
        bool changed = false; // Uma perda aceita vale só para o arquivo e a conversão em que foi aceita.
        label("Arquivo");
        changed |= ImGui::InputTextWithHint("##arquivo","Caminho do arquivo",f.file,sizeof(f.file));
        int format = f.integer, turn = f.reverse;
        label("Formato");
        if (ui::combo("##formato",&format,mapFormats)) {
            f.integer = format == 1;
            changed = true;
        }
        hint("f32le guarda alturas em ponto flutuante; u16le, em 65536 níveis.");
        label("Orientação");
        if (ui::combo("##orientacao",&turn,mapTurns)) {
            f.reverse = turn == 1;
            changed = true;
        }
        hint("Para onde Z cresce de uma linha do arquivo para a seguinte.");
        label("Mín. e máx.");
        double limits[2] = {f.limits[0],f.limits[1]};
        if (ImGui::InputScalarN("##intervalo",ImGuiDataType_Double,limits,2,nullptr,nullptr,"%.6g m") &&
            std::isfinite(limits[0]) && std::isfinite(limits[1])) {
            std::ranges::copy(limits,f.limits);
            changed = true;
        }
        const double step = (f.limits[1]-f.limits[0])/65535.0;
        if (f.integer) fact("Escala vertical",std::format("{:.6g} m por nível",step));
        else {
            label("Escala vertical");
            double scale = f.scale;
            if (ImGui::InputDouble("##escala",&scale,0,0,"%.9g") && std::isfinite(scale)) {
                f.scale = scale;
                changed = true;
            }
            hint("Metros que cada unidade do arquivo vale.");
        }
        fact("Resolução",std::format("{} × {} amostras",width,height));
        if (changed) f.loss = false;

        const double scale = f.integer ? step : f.scale;
        const bool lossy = f.integer || scale != 1;
        if (lossy) {
            wrapped(f.integer ? std::format(ICON_TRIANGLE_ALERT "  A conversão perde precisão: as alturas ficam em passos de {:.6g} m.",step) :
                                std::string(ICON_TRIANGLE_ALERT "  A conversão perde precisão: a escala diferente de 1 arredonda as alturas."),skin::notice);
            ui::checkbox("Aceito a perda de precisão",&f.loss);
        }
        const char* why = !*f.file ? "Informe o caminho do arquivo." :
                          !(f.limits[0] < f.limits[1]) ? "O mínimo precisa ser menor que o máximo." :
                          !(scale > 0) ? "A escala precisa ser maior que zero." :
                          lossy && !f.loss ? "Aceite a perda de precisão antes de converter." : "";
        if (*why) wrapped(why);
        const auto spec = [&]() -> Json {
            return {{"width",width},{"height",height},{"format",mapFormats[f.integer]},{"orientation",mapTurns[f.reverse]},
                    {"range",Json::array({f.limits[0],f.limits[1]})},{"scale",scale}};
        };
        if (act("Importar",why,"Troca a base pelo mapa, com prévia. As camadas de escultura ficam.",-FLT_MIN))
            propose({{"op","import"},{"input",std::string(f.file)},{"spec",spec()},{"confirm_loss",f.loss}});
        if (act("Exportar",why,"Grava num arquivo novo as alturas do relevo salvo.",-FLT_MIN)) {
            operation = {{"output",std::string(f.file)},{"spec",spec()},{"confirm_loss",f.loss}};
            ask = Ask::Export;
        }
        ImGui::PopID();
    };

    if (shown) {
        if (t.preview) review();
        else {
            const char* blocked = dirty() ? "Salve as alterações da cena (Ctrl+S) antes de mexer no relevo." :
                                  pending ? "Espere a luz da cena ficar pronta para mexer no relevo." : "";
            if (*blocked) wrapped(blocked,skin::notice);
            ImGui::BeginDisabled(*blocked);
            if (t.info.empty()) creation();
            else {
                const bool enabled = t.info.at("enabled").get<bool>();
                if (scope == Ground::Plants) headline(ICON_TREES,"Vegetação e PCG",enabled ? "" : "Mundo desativado");
                else summary(enabled);
                if (scope == Ground::Plants && enabled) {
                    group("Pincel de vegetação");
                    plantPicker();
                    slide("Densidade","##densidade",t.plantDensity,"%.0f%%",0,100);
                    measure("Raio","##raioPlantas",t.plantRadius,"%.6g m",.01f);
                    measure("Espaçamento mínimo","##distPlantas",t.plantSpacing,"%.6g m",.01f);
                    if (const char* why = paintBlocked(); *why) wrapped(why,skin::notice);
                    else wrapped("Clique ou arraste no terreno. Solte para ver a prévia. Esc cancela o traço.");
                }
                if ((all || scope == Ground::Plants) && t.info.contains("pcg_catalog")) {
                    Json wanted;
                    graphPanel(wanted);
                    if (!wanted.is_null()) propose(std::move(wanted));
                }
                if (terrain || paint) {
                    if (enabled) {
                        brush();
                        if (terrain) heightmap();
                    } else wrapped("Ative o mundo para usar o pincel e os mapas de alturas.");
                }
            }
            ImGui::EndDisabled();
        }
    }
    if (!embedded) {
        ImGui::End();
        if (!t.open && !t.preview) {
            t.path.clear();
            t.gesture = false;
        }
    }
    switch (ask) {
    case Ask::None: break;
    case Ask::Preview: terrainPreview(operation); break;
    case Ask::Save: save(); break;
    case Ask::Cancel: request("world-cancel",house); break;
    case Ask::Export: request("world-export",house,operation); break;
    }
}

void Editor::sceneTools(View& view) {
    // No mundo único o relevo mora na aba Mundo, no inspetor.
    if (!worldProject && area() && workspace.space == Space::Scene && (terrainTool.open || terrainTool.preview)) terrainPanel();
    const Area& area = workspace.tools;
    if (area.size.x <= 0 || area.size.y <= 0) return;
    panel(area,"##ferramentas",centered(area));
    const float gap = px(2), bottom = area.at.y+area.size.y;
    const bool scene = workspace.space == Space::Scene, occurring = workspace.space == Space::Occurrences;
    const std::string shownAs = std::string("Perspectiva  ·  ")+debugViews[view.debug];

    // O que não couber passa para dentro de Vista, nesta ordem.
    enum { Doors, Lights, Sky, Period, Third, Second, First, Items };
    const char* const lead[] = {occurring ? aimText : scene ? shownAs.c_str() : "Prévia da partida",
                                occurring ? prepareText : scene ? magnetText : nullptr,
                                occurring ? testText : scene ? settleText : nullptr};
    std::array<float,Items> widths{buttonWidth(doorsText),buttonWidth(lightsText),pickWidth(skies),pickWidth(periods),
                                   lead[2] ? buttonWidth(lead[2]) : 0,lead[1] ? buttonWidth(lead[1]) : 0,
                                   scene ? menuWidth(lead[0]) : buttonWidth(lead[0])};
    std::array<bool,Items> shown;
    shown.fill(true);
    auto needed = [&](int from, int to) { // Largura do trecho [from,to), com o espaço depois de cada item.
        float w = 0;
        for (int i = from; i < to; ++i) if (shown[i]) w += widths[i]+gap;
        return w;
    };
    const float room = area.size.x-2*px(8)-px(12), last = menuWidth(viewText);
    for (bool& item : shown) {
        if (needed(0,Items)+last <= room) break;
        item = false;
    }

    const char* fixedPiece = "";
    if (selected < 0) fixedPiece = "Escolha uma peça.";
    else if (selection.size() > 1) fixedPiece = "Escolha uma peça só.";
    else if (objects[selected].isSwitch) fixedPiece = "O interruptor acompanha a parede.";
    else if (locked.contains(objects[selected].id)) fixedPiece = "A peça está travada na lista.";
    bool settle = false;
    auto magnetControl = [&] {
        if (choice(magnetText,snap)) snap = !snap;
        hint("Prende o arraste a 10 cm, 15° e 0,1×. Alt ignora.");
    };
    auto settleControl = [&] {
        ImGui::BeginDisabled(*fixedPiece);
        settle |= choice(settleText);
        ImGui::EndDisabled();
        hint(*fixedPiece ? fixedPiece : "Põe a base da peça no piso do cômodo ou no que houver logo abaixo.");
    };
    auto periodControl = [&] {
        pick("##hora",preview.period,periodIcons,periods,bottom);
        if (!ImGui::IsPopupOpen("##hora")) hint("Hora da cena e do começo do teste");
    };
    auto skyControl = [&] {
        pick("##clima",preview.sky,skyIcons,skies,bottom);
        if (!ImGui::IsPopupOpen("##clima")) hint("Clima da cena e do começo do teste");
    };
    auto lightsControl = [&] {
        if (choice(lightsText,preview.lights)) preview.lights = !preview.lights;
        hint("Só para olhar a cena. Desligado, mostra as luzes como o jogo começa.");
    };
    auto doorsControl = [&] {
        if (choice(doorsText,preview.doors)) preview.doors = !preview.doors;
        hint("Só para olhar a cena e a luz que passa. O jogo começa com as portas fechadas.");
    };

    ImGui::BeginDisabled(dragging || occurrences.interacting());
    if (scene) {
        if (shown[First]) {
            // Numa vista de diagnóstico a cena não mostra as cores do jogo: o botão avisa.
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0);
            ImGui::PushStyleColor(ImGuiCol_Button,{});
            ImGui::PushStyleColor(ImGuiCol_Text,view.debug ? accent : skin::soft);
            if (menuArrow(shownAs.c_str(),0,true)) ImGui::OpenPopup("##imagem");
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar();
            if (ImGui::IsPopupOpen("##imagem")) {
                ImGui::SetNextWindowPos({ImGui::GetItemRectMin().x,bottom});
                if (ImGui::BeginPopup("##imagem")) {
                    for (int i = 0; i < int(std::size(debugViews)); ++i)
                        if (ImGui::MenuItem(debugViews[i],nullptr,view.debug == i)) view.debug = i;
                    ImGui::EndPopup();
                }
            } else hint("O que a vista mostra; só no editor");
            ImGui::SameLine(0,gap);
        }
        if (shown[Second]) {
            magnetControl();
            ImGui::SameLine(0,gap);
        }
        if (shown[Third]) {
            settleControl();
            ImGui::SameLine(0,gap);
        }
    } else if (occurring) {
        if (shown[First]) {
            ImGui::BeginDisabled(!occurrences.canAim());
            if (choice(aimText)) occurrences.aim(camera(view));
            ImGui::EndDisabled();
            hint(occurrences.canAim() ? "Põe o ponto escolhido na superfície do centro da vista." : "Escolha na lista um item que tem lugar na cena.");
            ImGui::SameLine(0,gap);
        }
        const auto operate = [&](const char* text, const char* operation, const char* what) {
            const auto why = occurrences.blocked(operation,dirty());
            ImGui::BeginDisabled(!why.empty());
            if (choice(text)) perform(occurrences.operate(operation));
            ImGui::EndDisabled();
            hint(why.empty() ? what : why.c_str());
            ImGui::SameLine(0,gap);
        };
        if (shown[Second]) operate(prepareText,"prepare","Gera a cena da ocorrência, com a luz dela");
        if (shown[Third]) operate(testText,"play","Joga a ocorrência em outra janela");
    } else if (shown[First]) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(skin::soft,"%s",lead[0]);
        ImGui::SameLine(0,gap);
    }

    ImGui::SameLine(area.size.x-px(8)-last-needed(0,Third));
    if (shown[Period]) {
        periodControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Sky]) {
        skyControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Lights]) {
        lightsControl();
        ImGui::SameLine(0,gap);
    }
    if (shown[Doors]) {
        doorsControl();
        ImGui::SameLine(0,gap);
    }
    if (menuArrow(viewText,0,true)) ImGui::OpenPopup("##vista");
    hint("Imagem, símbolos e diagnóstico, só na vista do editor");
    ImGui::EndDisabled();

    if (ImGui::IsPopupOpen("##vista")) {
        const ImVec2 window = ImGui::GetIO().DisplaySize;
        const float wide = std::min(px(340),window.x), top = area.at.y+area.size.y;
        ImGui::SetNextWindowPos({std::max(ImGui::GetItemRectMax().x,wide),top},ImGuiCond_Always,{1,0});
        ImGui::SetNextWindowSizeConstraints({wide,0},{wide,std::max(px(120),window.y-top-px(8))});
    }
    if (ImGui::BeginPopup("##vista")) {
        const float column = px(172);
        if (scene && worldProject) {
            // O terreno está na lista do Mundo.
        } else if (scene && this->area()) {
            if (ImGui::MenuItem(ICON_MOUNTAIN "  Terreno",nullptr,terrainTool.open)) terrainTool.open = true;
            hint("Cria o mundo do bairro, esculpe o relevo e troca mapas de alturas.");
            ImGui::Separator();
        } else if (scene && !district.empty()) { // Casa de um bairro: a planta isolada não tem terreno.
            ImGui::MenuItem(ICON_MOUNTAIN "  Terreno",nullptr,false,false);
            wrapped("Escolha Bairro inteiro para editar o terreno.");
            ImGui::Separator();
        }
        if (!shown[Period]) {
            label("Hora");
            ui::combo("##hora",&preview.period,periods);
        }
        if (!shown[Sky]) {
            label("Clima");
            ui::combo("##clima",&preview.sky,skies);
        }
        if (!shown[Lights]) {
            lightsControl();
            if (!shown[Doors]) ImGui::SameLine(column);
        }
        if (!shown[Doors]) doorsControl();
        if (scene && !shown[Second]) {
            magnetControl();
            ImGui::SameLine(column);
        }
        if (scene && !shown[Third]) settleControl();
        if (!shown[Doors]) ImGui::Separator(); // Portas é o primeiro a sair da barra.

        const auto& unavailable = renderer->upscaleUnavailable();
        const bool rebuilt = unavailable.empty() && preview.upscale;
        int upscale = rebuilt ? preview.upscale : 0;
        label("DLSS");
        ImGui::BeginDisabled(!unavailable.empty());
        if (ui::combo("##dlss",&upscale,upscaleNames)) preview.upscale = upscale;
        ImGui::EndDisabled();
        if (unavailable.empty()) hint(upscaleCredit);
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",unavailable.c_str());
            ImGui::PopTextWrapPos();
        }
        label("Diagnóstico");
        ui::combo("##diagnostico",&view.debug,debugViews);
        ui::checkbox("Símbolos",&symbols);
        hint("Luzes, sons, NPCs e objetos vazios sobre a cena");

        ImGui::Separator();
        ui::checkbox("Adaptação ocular",&view.autoExposure);
        label(view.autoExposure ? "Compensação" : "Exposição");
        ImGui::SliderFloat("##exposicao",&view.exposure,.15f,3.f,"%.2fx",ImGuiSliderFlags_AlwaysClamp);
        const bool lamp = mesh.room->mainLight >= 0;
        label("Lâmpada");
        ImGui::BeginDisabled(!lamp || !view.lamp);
        ImGui::SliderFloat("##lampada",&view.bulbOffset,-.10f,.14f,"%+.2f m",ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        hint(!lamp ? "Este lugar não tem lâmpada principal." :
             !view.lamp ? "A lâmpada principal está apagada. Marque Luzes para acendê-la." : "Altura da lâmpada principal");

        ImGui::Separator();
        ui::checkbox("Sombras",&view.shadows);
        ImGui::SameLine(column);
        ui::checkbox("Luz indireta",&view.indirect);
        ui::checkbox("Reflexos",&view.reflections);
        ImGui::SameLine(column);
        ui::checkbox("Oclusão",&view.ao);
        const auto& flat = renderer->raysUnavailable();
        bool rays = view.rays && flat.empty();
        ImGui::BeginDisabled(!flat.empty() || !view.reflections);
        if (ui::checkbox("Reflexos por raios",&rays)) view.rays = rays;
        ImGui::EndDisabled();
        if (flat.empty()) hint("O reflexo mostra o que está fora da tela: gente, portas e móveis. Usa mais a placa de vídeo.");
        else {
            ImGui::PushTextWrapPos(0);
            ImGui::TextDisabled("%s",flat.c_str());
            ImGui::PopTextWrapPos();
        }
        ui::checkbox("Atmosfera",&view.atmosphere);
        ImGui::SameLine(column);
        ui::checkbox("Bloom",&view.bloom);
        ImGui::BeginDisabled(rebuilt);
        ui::checkbox("TAA",&view.temporal);
        ImGui::EndDisabled();
        if (rebuilt) hint("O DLSS já suaviza a imagem.");
        bool focusing = preview.aperture > 0;
        if (ui::checkbox("Profundidade de campo",&focusing)) preview.aperture = focusing ? Lens::talk : 0;
        if (focusing) {
            label("Abertura");
            float width = preview.aperture*1000;
            if (ImGui::SliderFloat("##abertura",&width,5,60,"%.0f mm",ImGuiSliderFlags_AlwaysClamp)) preview.aperture = width*.001f;
        }
        static const auto lenses = std::format("Foca o centro da vista. No jogo, a conversa usa {:.0f} mm e a foto, {:.0f} mm.",
                                               Lens::talk*1000,Lens::photo*1000);
        hint(lenses.c_str());

        ImGui::Separator();
        if (ImGui::Button("Restaurar vista")) {
            const View plain{};
            view.debug = plain.debug;
            view.autoExposure = plain.autoExposure;
            view.exposure = plain.exposure;
            view.bulbOffset = plain.bulbOffset;
            view.shadows = plain.shadows;
            view.indirect = plain.indirect;
            view.reflections = plain.reflections;
            view.rays = plain.rays;
            view.ao = plain.ao;
            view.atmosphere = plain.atmosphere;
            view.bloom = plain.bloom;
            view.temporal = plain.temporal;
            preview.upscale = 0;
            preview.aperture = 0;
            symbols = true;
        }
        hint("Volta a imagem, o diagnóstico e os símbolos ao padrão. Hora, clima, luzes e portas ficam.");
        ImGui::EndPopup();
    }
    ImGui::End();
    if (!settle) return;

    auto& o = objects[selected];
    const auto box = extent(o);
    const vec3 rise(0,box.half.y,0);
    const auto* zone = mesh.room->zone(box.center);
    if (!zone) zone = mesh.room->zone(box.center+rise); // Quase toda enterrada no piso.
    float level = 0;
    if (zone) level = zone->floor;
    else {
        // A própria peça sai da procura; a escolhida pode estar oculta e continua assim.
        const bool own = o.instance < 0 && !o.loose() && !hidden.contains(o.id);
        const auto batches = own ? mesh.batches.subspan(o.range.batch,o.range.count) : std::span<Batch>{};
        for (auto& batch : batches) batch.flags |= Batch::Hidden;
        float depth = 80.f;
        const bool found = pick(mesh,box.center,vec3(0,-1,0),depth) >= 0;
        for (auto& batch : batches) batch.flags &= ~uint32_t(Batch::Hidden);
        if (!found) return notify("Não há piso embaixo desta peça.");
        level = box.center.y-depth;
    }
    const float move = level-(box.center.y-box.half.y);
    if (std::abs(move) < 1e-3f) return notify("A peça já está apoiada.");
    start = o.pose;
    auto pose = o.pose;
    pose[1] += move;
    transform(o,pose);
    finishEdit();
}

// O texto já cita o objeto; o alvo leva ao nó, ou ao grafo quando o nó não é conhecido.
void Editor::halted(std::string_view graph, std::string_view node, std::string_view, std::string_view text) {
    constexpr std::string_view origin = "teste";
    std::string target = "blueprint:"+std::string(graph);
    if (!node.empty()) (target += '/') += node;
    // "causa. Correção."; sem a segunda frase, o que resta é olhar o nó.
    const auto cut = text.find(". ");
    const auto cause = withNames(std::string(text.substr(0,cut == text.npos ? cut : cut+1)));
    std::vector<Problem> found;
    for (const auto& entry : problems.all()) {
        if (entry.source != origin) continue;
        if (entry.target == target && entry.text == cause) return;
        found.push_back(entry);
    }
    found.push_back({Problem::Level::Error,std::move(target),cause,
                     cut == text.npos ? "Clique aqui para abrir o nó em que o blueprint parou e confira as entradas dele." :
                                        withNames(std::string(text.substr(cut+2)))});
    problems.report(origin,std::move(found));
}
} // namespace venn
