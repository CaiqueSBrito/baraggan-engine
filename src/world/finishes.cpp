#include "finishes.hpp"
#include "atlas.hpp"
#include "../audio/acoustics.hpp"
#include "../ui/editor_ui.hpp"
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
constexpr int firstLayer = 6, targetLimit = 80, layerLimit = atlasLayerLimit;
constexpr std::string_view unityPrefix = "Unity: ";
constexpr double positionLimit = 1000, powerLimit = 1000, minRadius = .02, maxRadius = 3, minScale = .1, maxScale = 10;
constexpr double minRange = .5, maxRange = 12, minLampRadius = .05, minAngle = 5, maxAngle = 170, maxBounce = 4;
constexpr glm::vec3 defaultDecalNormal(0,1,0), defaultDecalColor(.12f,.09f,.07f);
constexpr double defaultDecalRadius = .25, defaultDecalOpacity = .65;
// Sujeira, água e sangue, nesta ordem; slip 0 não grava o campo.
constexpr struct { double radius, opacity, slip; glm::vec3 color; } stains[] = {
    {defaultDecalRadius,defaultDecalOpacity,0,defaultDecalColor},
    {.45,.35,.55,glm::vec3(.05f,.06f,.065f)},
    {.35,.88,.8,glm::vec3(.17f,.010f,.007f)},
};

const Json& field(const Json& object, std::string_view key) {
    static const Json absent;
    if (object.is_object()) {
        const auto it = object.find(key);
        if (it != object.end()) return *it;
    }
    return absent;
}

std::optional<double> number(const Json& value, double low, double high) {
    if (!value.is_number()) return {};
    const double n = value.get<double>();
    if (!(n >= low && n <= high)) return {};
    return n;
}

template<class Vec = glm::vec3>
std::optional<Vec> xyz(const Json& value, double low, double high) {
    if (!value.is_array() || value.size() != 3) return {};
    const auto x = number(value[0],low,high), y = number(value[1],low,high), z = number(value[2],low,high);
    if (!x || !y || !z) return {};
    return Vec(*x,*y,*z);
}

// O matiz de uma cor, sem mudar a luminância do que ela multiplica.
glm::vec3 tone(const Json& value) {
    const auto color = xyz(value,0,1).value_or(glm::vec3(1));
    return color/std::max(glm::dot(color,glm::vec3(.2126f,.7152f,.0722f)),.05f);
}

Json array(glm::vec3 v) { return Json::array({v.x,v.y,v.z}); }

const std::string* layerName(const Json& layers, int i) {
    if (!layers.is_array() || i < firstLayer || i >= layerLimit || std::size_t(i) >= layers.size()) return nullptr;
    return layers[i].get_ptr<const std::string*>();
}

int layerCount(const Json& layers) {
    return layers.is_array() ? int(std::min(layers.size(),std::size_t(layerLimit))) : 0;
}

bool unitySource(const std::string& name) {
    return name.starts_with(unityPrefix);
}

// Alvos editáveis: camadas nativas 6..79. Fontes Unity ficam depois delas.
const std::string* targetName(const Json& layers, int i) {
    if (i < firstLayer || i >= targetLimit) return nullptr;
    const auto* name = layerName(layers,i);
    return name && !unitySource(*name) ? name : nullptr;
}

int textureIndex(const Json& layers, const Json& texture) {
    const auto* name = texture.get_ptr<const std::string*>();
    if (name) for (int i = firstLayer, end = layerCount(layers); i < end; ++i)
        if (const auto* candidate = Finishes::source(layers,i); candidate && *candidate == *name) return i;
    return -1;
}

const Json& decalList(const Json& draft, const std::string& root) {
    return field(field(field(draft,"finishes"),root),"decals");
}

bool localId(std::string_view id, std::string_view root) {
    return id.size() > root.size() && id.starts_with(root) && id[root.size()] == '/';
}

struct DraftEdit {
    Json& draft;
    const std::string& root;
    bool changed = false;

    const Json& read(const char* section) const {
        return field(root.empty() ? draft : field(field(draft,"finishes"),root),section);
    }
    Json& write(const char* section) {
        changed = true;
        return root.empty() ? draft[section] : draft["finishes"][root][section];
    }
    void prune(const char* section) {
        if (root.empty()) {
            if (draft.at(section).empty()) draft.erase(section);
            return;
        }
        auto& homes = draft.at("finishes");
        auto& home = homes.at(root);
        if (home.at(section).empty()) home.erase(section);
        if (home.empty()) homes.erase(root);
    }
};

struct Fields {
    DraftEdit& edit;
    const char* section;
    const std::string* id = nullptr;

    const Json& data() const {
        const auto& group = edit.read(section);
        return id ? field(group,*id) : group;
    }
    template<class T>
    void set(const char* key, T&& value) const {
        auto& group = edit.write(section);
        (id ? group[*id] : group)[key] = std::forward<T>(value);
    }
    void reset(const char* key) const {
        if (!data().contains(key)) return;
        auto& group = edit.write(section);
        auto& item = id ? group.at(*id) : group;
        item.erase(key);
        if (id && item.empty()) group.erase(*id);
        edit.prune(section);
    }
    void restore() const {
        if (data().is_null()) return;
        auto& group = edit.write(section);
        if (id) group.erase(*id);
        else group.clear();
        edit.prune(section);
    }
};

void restoreButton(const Fields& fields, const char* label) {
    ImGui::BeginDisabled(fields.data().is_null());
    if (ImGui::Button(label)) fields.restore();
    ImGui::EndDisabled();
}

void fieldLabel(const Fields& fields, const char* key, const char* label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (fields.data().contains(key)) {
        ImGui::SameLine();
        ImGui::PushID(key);
        if (ImGui::SmallButton("Restaurar")) fields.reset(key);
        ImGui::PopID();
    }
}

std::optional<double> drag(const char* id, double old, float step, double low, double high) {
    float value = float(old);
    ImGui::SetNextItemWidth(-1);
    if (!ImGui::DragFloat(id,&value,step,float(low),float(high),"%.3f",ImGuiSliderFlags_AlwaysClamp) ||
        !std::isfinite(value) || value == float(old)) return {};
    // Os limites no JSON são decimais, mesmo quando o controle os arredonda em float.
    return value <= float(low) ? low : value >= float(high) ? high : double(value);
}

void scalar(const Fields& fields, const char* key, const char* label, double original,
            float step, double low, double high) {
    fieldLabel(fields,key,label);
    const double old = number(field(fields.data(),key),low,high).value_or(original);
    ImGui::PushID(key);
    if (const auto value = drag("##valor",old,step,low,high)) fields.set(key,*value);
    ImGui::PopID();
}

void inheritedScalar(const Fields& fields, const char* key, const char* label, double start) {
    const auto current = number(field(fields.data(),key),0,1);
    bool enabled = current.has_value();
    ImGui::PushID(key);
    if (ui::checkbox(label,&enabled)) {
        if (enabled) fields.set(key,start);
        else fields.reset(key);
    }
    if (enabled) if (const auto value = drag("##valor",current.value_or(start),.01f,0,1)) fields.set(key,*value);
    ImGui::PopID();
}

bool dragVector(const char* id, glm::vec3& value, float step, float low, float high) {
    const glm::vec3 old = value;
    ImGui::SetNextItemWidth(-1);
    if (!ImGui::DragFloat3(id,&value.x,step,low,high,"%.3f",ImGuiSliderFlags_AlwaysClamp) ||
        !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) return false;
    value = glm::clamp(value,glm::vec3(low),glm::vec3(high));
    return value != old;
}

bool editColor(const char* id, glm::vec3& value) {
    const glm::vec3 old = value;
    ImGui::SetNextItemWidth(-1);
    if (!ImGui::ColorEdit3(id,&value.x,ImGuiColorEditFlags_Float | ImGuiColorEditFlags_DisplayRGB |
                          ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_NoOptions) ||
        !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) return false;
    value = glm::clamp(value,glm::vec3(0),glm::vec3(1));
    return value != old;
}

int chooseTexture(const char* id, const Json& layers, int selected) {
    const auto* name = Finishes::source(layers,selected);
    constexpr auto original = "Original da camada";
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo(id,name ? name->c_str() : original,ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable(original,selected < 0)) selected = -1;
        bool nativeHeader = false, unityHeader = false;
        for (int i = firstLayer, end = layerCount(layers); i < end; ++i) {
            const auto* option = Finishes::source(layers,i);
            if (!option) continue;
            const bool unity = i >= targetLimit;
            if (unity ? !unityHeader : !nativeHeader) {
                ImGui::SeparatorText(unity ? "Unity (PBR)" : "Nativas");
                (unity ? unityHeader : nativeHeader) = true;
            }
            ImGui::PushID(i);
            if (ImGui::Selectable(option->c_str(),selected == i)) selected = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",option->c_str());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (name && ImGui::IsItemHovered()) ImGui::SetTooltip("%s",name->c_str());
    return selected;
}

void drawMaterial(DraftEdit& edit, const Json& layers, int layer) {
    const Fields material{edit,"materials",targetName(layers,layer)};
    restoreButton(material,"Restaurar material");
    fieldLabel(material,"color","Cor linear");
    auto color = xyz(field(material.data(),"color"),0,1).value_or(glm::vec3(1));
    if (editColor("##cor",color)) material.set("color",array(color));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Branco preserva a cor original.");

    ImGui::TextUnformatted("Textura");
    const int texture = textureIndex(layers,field(material.data(),"texture"));
    const int replacement = chooseTexture("##textura",layers,texture);
    if (replacement != texture) {
        if (replacement < 0) material.reset("texture");
        else material.set("texture",*Finishes::source(layers,replacement));
    }
    scalar(material,"relief","Relevo",1,.01f,0,2);
    inheritedScalar(material,"roughness","Sobrescrever rugosidade",.5);
    inheritedScalar(material,"metallic","Sobrescrever metalicidade",0);
    scalar(material,"scale","Escala UV",1,.01f,minScale,maxScale);
    fieldLabel(material,"slip","Escorregamento");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 é firme; 1, sabão. Só vale no piso e para quem corre.");
    ImGui::PushID("slip");
    if (const auto value = drag("##valor",number(field(material.data(),"slip"),0,1).value_or(0),.01f,0,1)) material.set("slip",*value);
    ImGui::PopID();
    fieldLabel(material,"sound","Som");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("De que a superfície é feita para o som: o quanto ela abafa e como soam os passos.");
    if (const auto value = Finishes::soundMaterial(field(material.data(),"sound"))) {
        if (value->empty()) material.reset("sound");
        else material.set("sound",*value);
    }
}

} // namespace

// Fontes de substituição: nativas 6..79 sem prefixo; Unity 80..191 com prefixo.
const std::string* Finishes::source(const Json& layers, int index) {
    const auto* name = layerName(layers,index);
    if (!name) return nullptr;
    const bool unity = unitySource(*name);
    return (index >= targetLimit) == unity ? name : nullptr;
}

bool Finishes::editable(const Json& layers, int layer) {
    return targetName(layers,layer) != nullptr;
}

bool Finishes::material(Json& draft, const Json& layers, const std::string& root, int layer) {
    if (!editable(layers,layer)) return false;
    DraftEdit edit{draft,root};
    ImGui::PushID("Material");
    ImGui::PushID(layer);
    drawMaterial(edit,layers,layer);
    ImGui::PopID();
    ImGui::PopID();
    return edit.changed;
}

bool Finishes::texture(Json& draft, const Json& layers, const std::string& root, int layer, const std::string& source) {
    const auto* target = targetName(layers,layer);
    if (!target || textureIndex(layers,Json(source)) < 0) return false;
    DraftEdit edit{draft,root};
    const Fields material{edit,"materials",target};
    if (field(material.data(),"texture") == Json(source)) return false;
    material.set("texture",source);
    return true;
}

std::size_t Finishes::decalCount(const Json& draft, const std::string& root) {
    const auto& decals = decalList(draft,root);
    return decals.is_array() ? decals.size() : 0;
}

bool Finishes::decal(Json& draft, const std::string& root, std::size_t index) {
    if (index >= decalCount(draft,root)) return false;
    DraftEdit edit{draft,root};
    const auto& decal = edit.read("decals")[index];
    ImGui::PushID("Decalque");
    ImGui::PushID(int(index));
    ImGui::TextUnformatted("Posição (m)");
    auto pos = xyz(field(decal,"position"),-positionLimit,positionLimit).value_or(glm::vec3(0));
    if (dragVector("##posicao",pos,.01f,-positionLimit,positionLimit)) edit.write("decals")[index]["position"] = array(pos);
    ImGui::TextUnformatted("Direção de projeção");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Escolha uma direção diferente de (0, 0, 0).");
    auto normal = xyz(field(decal,"normal"),-1,1).value_or(defaultDecalNormal);
    if (dragVector("##direcao",normal,.01f,-1,1) && normal != glm::vec3(0)) edit.write("decals")[index]["normal"] = array(normal);
    ImGui::TextUnformatted("Raio (m)");
    if (const auto r = drag("##raio",number(field(decal,"radius"),minRadius,maxRadius).value_or(defaultDecalRadius),
                            .01f,minRadius,maxRadius)) edit.write("decals")[index]["radius"] = *r;
    ImGui::TextUnformatted("Cor linear");
    auto color = xyz(field(decal,"color"),0,1).value_or(defaultDecalColor);
    if (editColor("##cor",color)) edit.write("decals")[index]["color"] = array(color);
    ImGui::TextUnformatted("Opacidade");
    if (const auto opacity = drag("##opacidade",number(field(decal,"opacity"),0,1).value_or(defaultDecalOpacity),
                                  .01f,0,1)) edit.write("decals")[index]["opacity"] = *opacity;
    ImGui::TextUnformatted("Escorregamento");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 é firme; 1, sabão. Só vale no piso e para quem corre.");
    if (const auto slip = drag("##escorregamento",number(field(decal,"slip"),0,1).value_or(0),.01f,0,1)) edit.write("decals")[index]["slip"] = *slip;
    ImGui::PopID();
    ImGui::PopID();
    return edit.changed;
}

std::size_t Finishes::addDecal(Json& draft, const std::string& root, glm::vec3 position, glm::vec3 normal, Stain stain) {
    const std::size_t count = decalCount(draft,root);
    if (count >= decalLimit) return decalLimit;
    const glm::vec3 direction = glm::dot(normal,normal) > 0 ? glm::normalize(normal) : defaultDecalNormal;
    const auto& look = stains[std::size_t(stain)];
    Json decal{{"position",array(glm::clamp(position,-float(positionLimit),float(positionLimit)))},
        {"normal",array(direction)},{"radius",look.radius},{"color",array(look.color)},{"opacity",look.opacity}};
    if (look.slip > 0) decal["slip"] = look.slip;
    DraftEdit edit{draft,root};
    edit.write("decals").push_back(std::move(decal));
    return count;
}

bool Finishes::removeDecal(Json& draft, const std::string& root, std::size_t index) {
    if (index >= decalCount(draft,root)) return false;
    DraftEdit edit{draft,root};
    edit.write("decals").erase(index);
    edit.prune("decals");
    return true;
}

bool Finishes::exterior(Json& draft, const std::string& root) {
    DraftEdit edit{draft,root};
    ImGui::PushID("Exterior");
    const Fields exterior{edit,root.empty() ? "atmosphere" : "exterior"};
    restoreButton(exterior,"Restaurar exterior");
    scalar(exterior,"sky","Céu",1,.01f,0,2);
    scalar(exterior,"sun","Sol",1,.01f,0,2);
    scalar(exterior,"hour","Hora do dia",10.5,.05f,0,24);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Escolhe dia, entardecer ou noite e de onde vem o sol.");
    fieldLabel(exterior,"precipitation","Chuva da cena");
    {
        constexpr const char* values[] = {"dry","rain","storm"};
        constexpr const char* names[] = {"Seco","Chuva","Tempestade"};
        const auto& own = field(exterior.data(),"precipitation");
        const char* shown = "A da partida";
        for (int i = 0; i < 3; ++i) if (own == values[i]) shown = names[i];
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##chuva da cena",shown)) {
            for (int i = 0; i < 3; ++i)
                if (ImGui::Selectable(names[i],own == values[i])) exterior.set("precipitation",values[i]);
            ImGui::EndCombo();
        }
    }
    scalar(exterior,"wetness","Umidade",1,.01f,0,2);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Multiplica a água que a chuva deixa.");
    scalar(exterior,"damp","Umidade mínima do chão",0,.01f,0,1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mantém poças e asfalto molhado com tempo seco. Não faz escorregar.");
    scalar(exterior,"contrast","Contraste ao ar livre",0,.01f,0,1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Adensa e esfria as sombras quando a câmera está fora de casa.");
    scalar(exterior,"bloom","Halo das altas luzes",0,.01f,0,1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Difunde só as partes mais luminosas ao ar livre, como postes e janelas acesas.");
    const auto color = [&](const char* key, const char* label, const char* help) {
        fieldLabel(exterior,key,label);
        auto value = xyz(field(exterior.data(),key),0,1).value_or(glm::vec3(1));
        ImGui::PushID(key);
        if (editColor("##cor",value)) exterior.set(key,array(value));
        ImGui::PopID();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",help);
    };
    scalar(exterior,"haze","Neblina do bairro",0,.01f,0,1);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Encobre o que está longe e o fundo do vale. A chuva a aumenta. Só aparece no bairro.");
    scalar(exterior,"haze_start","Começo da neblina (m)",12,.5f,0,200);
    color("haze_color","Tom da neblina","Muda o matiz, não o brilho. Vale a qualquer hora.");
    color("dusk","Tom do céu ao entardecer","Muda o matiz do céu visível, não o da luz sobre o bairro.");
    ImGui::PopID();
    return edit.changed;
}

bool Finishes::reach(Json& draft, const std::string& root) {
    DraftEdit edit{draft,root};
    ImGui::PushID("Alcance");
    const Fields distances{edit,"distances"};
    constexpr Distances original;
    restoreButton(distances,"Restaurar distâncias");
    scalar(distances,"facade","Detalhe das fachadas (m)",original.facade,1.f,8,500);
    scalar(distances,"detail","Simplificação dos modelos (px)",original.detail,.05f,.25,8);
    ImGui::PopID();
    return edit.changed;
}

std::optional<std::string> Finishes::soundMaterial(const Json& current) {
    constexpr auto automatic = "Automático";
    // O valor gravado é o nome em minúsculas, como em MATERIALS de scene/acoustics.py.
    const auto key = [](const SoundMaterial& material) {
        std::string value = material.name;
        value[0] = char(value[0]+('a'-'A'));
        return value;
    };
    const char* shown = automatic;
    for (const auto& material : soundMaterials) if (current == key(material)) shown = material.name;
    std::optional<std::string> chosen;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##material do som",shown)) {
        if (ImGui::Selectable(automatic,shown == automatic) && shown != automatic) chosen.emplace();
        for (const auto& material : soundMaterials)
            if (ImGui::Selectable(material.name,shown == material.name) && shown != material.name) chosen = key(material);
        ImGui::EndCombo();
    }
    return chosen;
}

bool Finishes::light(Json& settings, const Json& base, bool shaped) {
    bool changed = false;
    auto label = [&](const char* key, const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        const auto own = settings.find(key);
        if (own == settings.end() || *own == field(base,key)) return;
        ImGui::SameLine();
        ImGui::PushID(key);
        if (ImGui::SmallButton("Restaurar")) {
            settings.erase(own);
            changed = true;
        }
        ImGui::PopID();
    };
    auto set = [&](const char* key, Json value) {
        if (value == field(base,key)) settings.erase(key);
        else settings[key] = std::move(value);
        changed = true;
    };
    auto scalar = [&](const char* key, const char* text, double fallback, float step, double low, double high) {
        label(key,text);
        const double old = number(field(settings,key),low,high)
            .value_or(number(field(base,key),low,high).value_or(fallback));
        ImGui::PushID(key);
        if (const auto value = drag("##valor",old,step,low,high)) set(key,*value);
        ImGui::PopID();
    };
    auto vector = [&](const char* key, glm::vec3 fallback, double low) {
        return xyz(field(settings,key),low,1).value_or(xyz(field(base,key),low,1).value_or(fallback));
    };

    ImGui::PushID("Luz");
    scalar("power","Potência (W)",1,.01f,0,powerLimit);
    label("color","Cor linear");
    auto color = vector("color",tungsten,0);
    if (editColor("##cor",color)) set("color",array(color));
    scalar("bounce","Luz rebatida",1,.01f,0,maxBounce);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Quanto esta luz rebate nas superfícies. A luz direta não muda.");
    if (shaped) {
        scalar("range","Alcance (m)",7,.02f,minRange,maxRange);
        scalar("radius","Raio da luminária (m)",.22,.005f,minLampRadius,1);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Até esta distância, a própria luminária não faz sombra.");
        // Um facho herdado não pode ser desligado aqui: o ajuste só acrescenta campos à luz original.
        const bool inherited = !field(base,"angle").is_null();
        bool spot = inherited || settings.contains("angle");
        ImGui::BeginDisabled(inherited);
        if (ui::checkbox("Facho dirigido",&spot)) {
            if (spot) settings["angle"] = 60.;
            else for (const char* key : {"angle","direction"}) settings.erase(key);
            changed = true;
        }
        ImGui::EndDisabled();
        if (spot) {
            scalar("angle","Abertura (°)",60,.5f,minAngle,maxAngle);
            label("direction","Direção");
            auto direction = vector("direction",{0,-1,0},-1);
            if (dragVector("##direcao",direction,.01f,-1,1) && direction != glm::vec3(0))
                set("direction",array(direction));
        }
    }
    ImGui::PopID();
    return changed;
}

void Finishes::lamp(Room& room, std::size_t i, const Json& item) {
    if (const auto color = xyz(field(item,"color"),0,1)) room.lightColors[i] = {*color,room.lightColors[i].w};
    if (const auto range = number(field(item,"range"),minRange,maxRange)) room.lightColors[i].w = float(*range);
    if (const auto radius = number(field(item,"radius"),minLampRadius,1)) room.lightRadii[i] = float(*radius);
    if (const auto bounce = number(field(item,"bounce"),0,maxBounce)) room.lightBounce[i] = float(*bounce);
    if (const auto direction = xyz(field(item,"direction"),-1,1); direction && *direction != glm::vec3(0))
        room.lightCones[i] = {glm::normalize(*direction),room.lightCones[i].w};
    if (const auto angle = number(field(item,"angle"),minAngle,maxAngle))
        room.lightCones[i].w = float(std::cos(glm::radians(*angle*.5)));
}

void Finishes::apply(FinishData& snapshot, Room& room, const Json& finishes, const Json& layers, const std::string& root) {
    snapshot = FinishData{};
    const auto& house = field(finishes,root);
    const auto& materials = field(house,"materials");
    if (materials.is_object() && !materials.empty()) for (int i = firstLayer; i < targetLimit; ++i) {
        const auto* name = targetName(layers,i);
        if (!name) continue;
        const auto& material = field(materials,*name);
        if (!material.is_object() || material.empty()) continue;
        const auto color = xyz(field(material,"color"),0,1);
        const auto relief = number(field(material,"relief"),0,2);
        const auto roughness = number(field(material,"roughness"),0,1);
        const auto metallic = number(field(material,"metallic"),0,1);
        const auto scale = number(field(material,"scale"),minScale,maxScale);
        const int texture = textureIndex(layers,field(material,"texture"));
        if (!color && !relief && !roughness && !metallic && !scale && texture < 0) continue;
        // W: zero preserva a fonte original; positivo aponta fonte nativa; negativo, fonte Unity.
        const float source = texture < 0 ? 0.f :
            texture < targetLimit ? float(texture+1) : -float(texture+1);
        snapshot.materials[i] = {{color.value_or(glm::vec3(1)),source},
            {float(relief.value_or(1)),float(roughness.value_or(-1)),float(metallic.value_or(-1)),float(scale.value_or(1))}};
        ++snapshot.flags.x;
    }

    const auto& decals = field(house,"decals");
    if (decals.is_array()) for (const auto& decal : decals) {
        if (std::size_t(snapshot.flags.y) == decalLimit) break;
        const auto position = xyz(field(decal,"position"),-positionLimit,positionLimit);
        auto normal = xyz<glm::dvec3>(field(decal,"normal"),-1,1);
        const auto radius = number(field(decal,"radius"),minRadius,maxRadius);
        const auto color = xyz(field(decal,"color"),0,1);
        const auto opacity = number(field(decal,"opacity"),0,1);
        if (!position || !normal || !radius || !color || !opacity) continue;
        const double magnitude = std::max({std::abs(normal->x),std::abs(normal->y),std::abs(normal->z)});
        if (magnitude == 0) continue;
        *normal /= magnitude;
        const glm::vec3 facing = glm::normalize(*normal);
        snapshot.decals[snapshot.flags.y++] = {{*position,float(*radius)},
            {facing,0.f},{*color,float(*opacity)}};
        // Só mancha no chão, virada para cima, faz escorregar.
        if (const double slip = number(field(decal,"slip"),0,1).value_or(0); slip > 0 && facing.y > .7f)
            room.slicks.push_back({*position,float(*radius),float(slip)});
    }

    const auto& lights = field(house,"lights");
    if (lights.is_object() && !lights.empty()) for (std::size_t i = 0, end = std::min(room.lights.size(),room.lightIds.size()); i < end; ++i) {
        const auto& id = room.lightIds[i];
        if (!localId(id,root)) continue;
        const auto& light = field(lights,id);
        if (!light.is_object() || light.empty()) continue;
        const auto position = xyz(field(light,"position"),-positionLimit,positionLimit);
        const auto power = number(field(light,"power"),0,powerLimit);
        lamp(room,i,light);
        if (!position && !power) continue;
        auto& source = room.lights[i];
        const auto p = position.value_or(glm::vec3(source));
        const auto watts = float(power.value_or(source.w));
        if (int(i) == room.mainLight) {
            snapshot.flags.z = position ? 3 : 1;
            const float factor = power && source.w > 0 ? watts/source.w : 1.f;
            snapshot.lamp = {p,factor};
        }
        source = {p,watts};
    }

    climate(snapshot,room,field(house,"exterior"));
}

void Finishes::climate(FinishData& snapshot, Room& room, const Json& exterior) {
    const auto sky = number(field(exterior,"sky"),0,2), sun = number(field(exterior,"sun"),0,2);
    const auto wetness = number(field(exterior,"wetness"),0,2);
    room.damp = float(wetness.value_or(1));
    if (const auto hour = number(field(exterior,"hour"),0,24)) room.hour = float(*hour);
    const auto& fall = field(exterior,"precipitation");
    if (fall == "dry") room.precipitation = 0;
    else if (fall == "rain") room.precipitation = 1;
    else if (fall == "storm") room.precipitation = 2;
    snapshot.haze = {tone(field(exterior,"haze_color")),1+16*float(number(field(exterior,"haze"),0,1).value_or(0))};
    snapshot.dusk = {tone(field(exterior,"dusk")),0.f};
    snapshot.air = {float(number(field(exterior,"haze_start"),0,200).value_or(12)),
                    float(number(field(exterior,"contrast"),0,1).value_or(0)),
                    float(number(field(exterior,"damp"),0,1).value_or(0)),
                    float(number(field(exterior,"bloom"),0,1).value_or(0))};
    snapshot.flags.w = sky || sun || wetness ? 1 : 0;
    snapshot.exterior = {float(sky.value_or(1)),float(sun.value_or(1)),float(wetness.value_or(1)),0.f};
}

Distances Finishes::distances(const Json& finishes, const std::string& root) {
    const auto& chosen = field(field(finishes,root),"distances");
    Distances result;
    result.facade = float(number(field(chosen,"facade"),8,500).value_or(result.facade));
    result.detail = float(number(field(chosen,"detail"),.25,8).value_or(result.detail));
    return result;
}
} // namespace venn
