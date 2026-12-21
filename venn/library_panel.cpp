#include "library_panel.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using Text = std::string_view;
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr float thumbnailSize = 50;

const Json& field(const Json& object, const auto& key) {
    static const Json absent;
    if (object.is_object()) {
        const auto it = object.find(key);
        if (it != object.end()) return *it;
    }
    return absent;
}

const std::string& text(const Json& value) {
    static const std::string empty;
    return value.is_string() ? value.get_ref<const std::string&>() : empty;
}

const std::string& text(const Json& object, const char* key) {
    return text(field(object,key));
}

void pushKey(Text key) {
    // A autoria pode conter "###"; a chave nunca é interpretada como rótulo ImGui.
    ImGui::PushID(static_cast<int>(std::hash<Text>{}(key)));
}

char32_t character(Text& input) {
    const auto first = static_cast<unsigned char>(input.front());
    input.remove_prefix(1);
    if (first < 0xc0) return first;
    const unsigned extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (input.size() < extra) return first;
    char32_t result = first & (0x7f >> (extra+1));
    for (unsigned i = 0; i < extra; ++i) {
        const auto byte = static_cast<unsigned char>(input[i]);
        if ((byte & 0xc0) != 0x80) return first;
        result = (result << 6) | (byte & 0x3f);
    }
    input.remove_prefix(extra);
    return result;
}

char32_t folded(char32_t c) {
    if (c >= U'A' && c <= U'Z') return c + (U'a'-U'A');
    if (c >= U'À' && c <= U'Þ' && c != U'×') c += U'à'-U'À';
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

bool matches(Text value, Text query) {
    if (query.empty()) return true;
    const auto first = folded(character(query));
    while (!value.empty()) {
        if (folded(character(value)) != first) continue;
        if (query.empty()) return true;
        auto tail = value;
        auto needle = query;
        while (!needle.empty() && !tail.empty() && folded(character(tail)) == folded(character(needle))) {
            if (needle.empty()) return true;
        }
    }
    return false;
}

bool whitespace(char32_t c) {
    // Conjunto de espaços de str.strip(), usado pela chave de autoria no Python.
    return c == U' ' || (c >= 0x09 && c <= 0x0d) || (c >= 0x1c && c <= 0x1f) ||
           c == 0x85 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) ||
           c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

bool validKey(Text value) {
    if (value.empty() || value.find('/') != Text::npos) return false;
    auto last = character(value);
    if (whitespace(last)) return false;
    while (!value.empty()) last = character(value);
    return !whitespace(last);
}

bool hasText(Text value) {
    while (!value.empty()) if (!whitespace(character(value))) return true;
    return false;
}

bool input(const char* label, const char* hint, std::string& value, float width = -FLT_MIN,
           ImGuiInputTextFlags flags = 0) {
    ImGui::SetNextItemWidth(width);
    return ImGui::InputTextWithHint(label,hint,value.data(),value.capacity()+1,
        flags | ImGuiInputTextFlags_CallbackResize,[](ImGuiInputTextCallbackData* data) {
            auto& buffer = *static_cast<std::string*>(data->UserData);
            buffer.resize(static_cast<std::size_t>(data->BufTextLen));
            data->Buf = buffer.data();
            return 0;
        },&value);
}

void wrapped(const char* label, const std::string& value) {
    if (!value.empty()) ImGui::TextWrapped("%s%s",label,value.c_str());
}

void state(const char* message) {
    ImGui::PushStyleColor(ImGuiCol_Text,ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s",message);
    ImGui::PopStyleColor();
}

void warn(const char* message) {
    ImGui::PushStyleColor(ImGuiCol_Text,warning);
    ImGui::TextWrapped("%s",message);
    ImGui::PopStyleColor();
}

void line(ImDrawList& draw, ImVec2 pos, float right, ImU32 color, Text label) {
    if (label.empty() || right <= pos.x) return;
    auto* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    const float width = right-pos.x;
    const auto* end = label.data()+label.size();
    const char* fit;
    const ImVec4 clip{pos.x,pos.y,right,pos.y+size+1};
    font->CalcTextSizeA(size,width,0,label.data(),end,&fit);
    if (fit == end) {
        draw.AddText(font,size,pos,color,label.data(),end,0,&clip);
        return;
    }
    constexpr char ellipsis[] = "...";
    const float dots = font->CalcTextSizeA(size,FLT_MAX,0,ellipsis).x;
    if (width <= dots) return;
    const float prefix = font->CalcTextSizeA(size,width-dots,0,label.data(),end,&fit).x;
    if (fit != label.data()) draw.AddText(font,size,pos,color,label.data(),fit,0,&clip);
    draw.AddText(font,size,{pos.x+prefix,pos.y},color,ellipsis,nullptr,0,&clip);
}

bool categoryFilter(const Json& catalog, std::string& category, std::vector<const std::string*>& keys,
                    float width) {
    ImGui::SetNextItemWidth(width);
    if (!ImGui::BeginCombo("##categoria",category.empty() ? "Categorias" : category.c_str(),
                           ImGuiComboFlags_HeightLarge)) {
        if (!category.empty() && ImGui::BeginItemTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize()*24);
            wrapped("Categoria: ",category);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        return false;
    }
    bool changed = false;
    if (ImGui::Selectable("Todas as categorias",category.empty())) {
        changed = !category.empty();
        category.clear();
    }
    if (category.empty()) ImGui::SetItemDefaultFocus();
    if (catalog.is_object()) for (const auto& model : catalog) {
        const auto& name = text(model,"category");
        if (!name.empty()) keys.push_back(&name);
    }
    std::sort(keys.begin(),keys.end(),[](auto a, auto b) { return *a < *b; });
    keys.erase(std::unique(keys.begin(),keys.end(),[](auto a, auto b) { return *a == *b; }),keys.end());
    for (const auto* name : keys) {
        pushKey(*name);
        const bool selected = category == *name;
        const auto pos = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        if (ImGui::Selectable("##opcao",selected,0,{avail,0})) {
            changed = !selected;
            category = *name;
        }
        if (ImGui::IsItemVisible()) line(*ImGui::GetWindowDrawList(),pos,pos.x+avail,
            ImGui::GetColorU32(ImGuiCol_Text),*name);
        if (selected) ImGui::SetItemDefaultFocus();
        if (ImGui::BeginItemTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize()*24);
            wrapped("",*name);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }
    keys.clear();
    ImGui::EndCombo();
    return changed;
}

const Json* thumbnail(const Json& model) {
    const auto& tiles = field(model,"thumbnail");
    return tiles.is_array() && !tiles.empty() ? &tiles : nullptr;
}

const Json* partThumbnail(const Json& prefab, const Json& catalog) {
    const auto& parts = field(prefab,"parts");
    if (parts.is_object() || parts.is_array()) for (const auto& part : parts) {
        if (const auto* tiles = thumbnail(field(catalog,text(part,"resource")))) return tiles;
    }
    return nullptr;
}

void drawThumbnail(ImDrawList& draw, ImVec2 origin, const Json* tiles) {
    const ImVec2 end{origin.x+thumbnailSize,origin.y+thumbnailSize};
    const auto low = draw.GetClipRectMin(), high = draw.GetClipRectMax();
    if (origin.x >= high.x || end.x <= low.x || origin.y >= high.y || end.y <= low.y) return;
    draw.AddRectFilled(origin,end,ImGui::GetColorU32(ImGuiCol_FrameBg),2);
    if (!tiles) return;
    const bool partlyVisible = origin.x < low.x || end.x > high.x || origin.y < low.y || end.y > high.y;
    // Os tiles compartilham arestas; o AA de cada face abriria costuras na miniatura.
    const auto flags = draw.Flags;
    draw.Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (const auto& tile : tiles->get_ref<const Json::array_t&>()) {
        if (!tile.is_array() || tile.size() != 7) continue;
        const auto& values = tile.get_ref<const Json::array_t&>();
        if (!std::all_of(values.begin(),values.end(),[](const Json& value) { return value.is_number(); })) continue;
        const ImVec2 a{origin.x+thumbnailSize*values[0].get<float>(),origin.y+thumbnailSize*values[1].get<float>()};
        const ImVec2 b{origin.x+thumbnailSize*values[2].get<float>(),origin.y+thumbnailSize*values[3].get<float>()};
        const ImVec2 c{origin.x+thumbnailSize*values[4].get<float>(),origin.y+thumbnailSize*values[5].get<float>()};
        if (partlyVisible && (std::min({a.x,b.x,c.x}) >= high.x || std::max({a.x,b.x,c.x}) <= low.x ||
                             std::min({a.y,b.y,c.y}) >= high.y || std::max({a.y,b.y,c.y}) <= low.y)) continue;
        auto rgba = values[6].get<ImU32>();
#ifdef IMGUI_USE_BGRA_PACKED_COLOR
        rgba = (rgba & 0xff00ff00u) | ((rgba & 0xffu) << 16) | ((rgba >> 16) & 0xffu);
#endif
        draw.AddTriangleFilled(a,b,c,ImGui::GetColorU32(rgba));
    }
    draw.Flags = flags;
}

bool row(bool prefab, const std::string& id, const Json& entry, const Json& catalog,
         float height, bool selected) {
    pushKey(id);
    const auto pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::Selectable("##item",selected,0,{width,height});
    const auto& name = text(entry,"name");
    const auto& title = prefab || name.empty() ? id : name;
    const auto& duplicate = text(entry,"duplicate");
    const auto& category = text(entry,"category");
    const Json* tiles = nullptr;
    if (ImGui::IsItemVisible()) {
        tiles = prefab ? partThumbnail(entry,catalog) : thumbnail(entry);
        auto& draw = *ImGui::GetWindowDrawList();
        drawThumbnail(draw,{pos.x+2,pos.y+std::floor((height-thumbnailSize)*.5f)},tiles);
        const float x = pos.x+thumbnailSize+10;
        const float right = pos.x+width-4;
        const float step = ImGui::GetTextLineHeight();
        const float y = pos.y+std::floor((height-step*3)*.5f);
        const auto muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        line(draw,{x,y},right,ImGui::GetColorU32(selected || clicked ? amber : ImGui::GetStyleColorVec4(ImGuiCol_Text)),title);
        if (prefab) {
            char count[48];
            std::snprintf(count,sizeof(count),"Peças: %zu",field(entry,"parts").size());
            line(draw,{x,y+step},right,muted,count);
            line(draw,{x,y+2*step},right,muted,tiles ? "Miniatura de uma peça" : "Sem miniatura");
        } else {
            line(draw,{x,y+step},right,muted,category.empty() ? Text{"Sem categoria"} : Text{category});
            if (!duplicate.empty()) {
                const auto color = ImGui::GetColorU32(amber);
                constexpr char prefix[] = "Duplicata de: ";
                line(draw,{x,y+2*step},right,color,prefix);
                line(draw,{x+ImGui::CalcTextSize(prefix).x,y+2*step},right,color,duplicate);
            } else if (!tiles) {
                line(draw,{x,y+2*step},right,muted,"Sem miniatura");
            } else if (title != id) {
                line(draw,{x,y+2*step},right,muted,id);
            }
        }
    }
    const bool dragging = ImGui::BeginDragDropSource();
    if (dragging) {
        ImGui::SetDragDropPayload(prefab ? "VENN_PREFAB" : "VENN_MODEL",id.c_str(),id.size()+1,ImGuiCond_Once);
        ImGui::PushTextWrapPos(ImGui::GetFontSize()*21);
        wrapped(prefab ? "Inserir prefab: " : "Inserir modelo: ",title);
        ImGui::PopTextWrapPos();
        ImGui::EndDragDropSource();
    } else if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize()*24);
        wrapped("",title);
        if (title != id) wrapped("ID: ",id);
        if (!category.empty()) wrapped("Categoria: ",category);
        if (!duplicate.empty()) wrapped("Duplicata de: ",duplicate);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PopID();
    return clicked || dragging;
}

void importDetails(const Json& metadata) {
    wrapped("Origem: ",text(metadata,"source"));
    const auto& units = text(metadata,"units");
    const auto& up = text(metadata,"up");
    const auto& bounds = field(metadata,"bounds");
    if (bounds.is_array() && bounds.size() == 2 && bounds[0].is_array() && bounds[1].is_array() &&
        bounds[0].size() == 3 && bounds[1].size() == 3) {
        const auto& low = bounds[0].get_ref<const Json::array_t&>();
        const auto& high = bounds[1].get_ref<const Json::array_t&>();
        const auto numeric = [](const Json& value) { return value.is_number(); };
        if (std::all_of(low.begin(),low.end(),numeric) && std::all_of(high.begin(),high.end(),numeric)) {
            ImGui::TextWrapped("Dimensões (X × Y × Z): %.4g × %.4g × %.4g%s%s",
                high[0].get<double>()-low[0].get<double>(),high[1].get<double>()-low[1].get<double>(),
                high[2].get<double>()-low[2].get<double>(),units.empty() ? "" : " ",units.c_str());
        }
    }
    if (!up.empty() || !units.empty()) ImGui::TextWrapped("Eixo vertical: %s  |  Unidade: %s",
        up.empty() ? "não informado" : up.c_str(),units.empty() ? "não informada" : units.c_str());
    const auto& triangles = field(metadata,"triangles");
    if (triangles.is_number_integer()) ImGui::Text("Triângulos: %llu",triangles.get<unsigned long long>());
}

std::uint32_t littleEndian(const unsigned char* p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
           (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}

Json readGlbJson(const std::string& path) {
    std::ifstream file;
    // Sem leitura antecipada dos buffers que seguem o chunk JSON.
    file.rdbuf()->pubsetbuf(nullptr,0);
    file.open(path,std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = static_cast<std::streamoff>(file.tellg());
    std::array<unsigned char,20> header;
    if (size < std::streamoff(header.size()) || !file.seekg(0) ||
        !file.read(reinterpret_cast<char*>(header.data()),header.size())) return {};
    const auto length = littleEndian(header.data()+12);
    if (littleEndian(header.data()) != 0x46546c67u || littleEndian(header.data()+4) != 2 ||
        size != std::streamoff(littleEndian(header.data()+8)) || littleEndian(header.data()+16) != 0x4e4f534au ||
        length == 0 || length%4 != 0 || length > size-std::streamoff(header.size())) return {};
    std::string bytes;
    bytes.resize_and_overwrite(length,[&](char* data, std::size_t count) -> std::size_t {
        return file.read(data,static_cast<std::streamsize>(count)) ? count : 0;
    });
    if (bytes.empty()) return {};
    return Json::parse(bytes,nullptr,false);
}

std::size_t index(const Json& value, std::size_t count) {
    if (!value.is_number_integer()) return count;
    const auto number = value.get<std::uint64_t>();
    return number < count ? static_cast<std::size_t>(number) : count;
}

bool readMaterials(const std::string& path, std::vector<std::string>& names, bool& usesDefault) {
    auto gltf = readGlbJson(path);
    if (!gltf.is_object()) return false;
    const auto table = gltf.find("materials");
    if (table != gltf.end() && !table->is_array()) return false;
    if (table == gltf.end() || table->empty()) {
        usesDefault = true;
        return true;
    }
    // A inspeção do importador percorre só os nós da cena padrão do GLB.
    const auto& scenes = field(gltf,"scenes");
    const auto& nodes = field(gltf,"nodes");
    const auto& meshes = field(gltf,"meshes");
    if (!scenes.is_array() || !nodes.is_array() || !meshes.is_array()) return false;
    const auto scene = gltf.find("scene");
    const auto active = scene == gltf.end() ? 0 : index(*scene,scenes.size());
    if (active >= scenes.size()) return false;
    const auto count = table->size();
    std::vector<unsigned char> used(count), seenNodes(nodes.size()), seenMeshes(meshes.size());
    std::vector<std::size_t> pending;
    const auto enqueue = [&](const Json& children) {
        if (children.is_null()) return true;
        if (!children.is_array()) return false;
        for (const auto& child : children) {
            const auto n = index(child,nodes.size());
            if (n >= nodes.size() || seenNodes[n]) return false;
            seenNodes[n] = 1;
            pending.push_back(n);
        }
        return true;
    };
    if (!scenes[active].is_object() || !enqueue(field(scenes[active],"nodes"))) return false;
    while (!pending.empty()) {
        const auto& node = nodes[pending.back()];
        pending.pop_back();
        if (!node.is_object() || !enqueue(field(node,"children"))) return false;
        const auto mesh = node.find("mesh");
        if (mesh == node.end()) continue;
        const auto m = index(*mesh,meshes.size());
        if (m >= meshes.size()) return false;
        if (seenMeshes[m]) continue;
        seenMeshes[m] = 1;
        const auto& primitives = field(meshes[m],"primitives");
        if (!primitives.is_array()) return false;
        for (const auto& primitive : primitives) {
            if (!primitive.is_object()) return false;
            const auto material = primitive.find("material");
            if (material == primitive.end()) {
                usesDefault = true;
            } else {
                const auto id = index(*material,count);
                if (id >= count) return false;
                used[id] = 1;
            }
        }
    }
    if (!usesDefault && std::none_of(used.begin(),used.end(),[](auto seen) { return seen != 0; })) return false;
    for (std::size_t i = 0; i < count; ++i) if (used[i]) {
        auto& material = (*table)[i];
        if (!material.is_object()) return false;
        const auto name = material.find("name");
        if (name != material.end() && name->is_string() && !name->get_ref<const std::string&>().empty())
            names.push_back(std::move(name->get_ref<std::string&>()));
        else names.push_back("Material " + std::to_string(i+1) + " (sem nome)");
    }
    return true;
}

bool confirm(const char* button, const char* problem, bool enter) {
    if (problem) warn(problem);
    ImGui::BeginDisabled(problem != nullptr);
    const bool submit = ImGui::Button(button) || (enter && !problem);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancelar") || submit) ImGui::CloseCurrentPopup();
    return submit;
}

bool beginForm(const char* id) {
    ImGui::SetNextWindowSizeConstraints({280,0},{320,FLT_MAX});
    return ImGui::BeginPopup(id,ImGuiWindowFlags_AlwaysAutoResize);
}
} // namespace

Json LibraryPanel::draw(const Json& catalog, const Json& d, const std::vector<std::string>& selection) {
    const auto& imports = field(d,"imports");
    Json action;
    ImGui::PushID("library_panel");
    if (ImGui::BeginTabBar("##library")) {
        if (ImGui::BeginTabItem("Modelos")) {
            action = drawTab(false,catalog,catalog,imports,selection);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Prefabs")) {
            action = drawTab(true,field(d,"prefabs"),catalog,imports,selection);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopID();
    return action;
}

Json LibraryPanel::drawTab(bool prefab, const Json& entries, const Json& catalog, const Json& imports,
                           const std::vector<std::string>& selection) {
    auto& tab = prefab ? prefabs : models;
    const float width = ImGui::GetContentRegionAvail().x;
    bool resetList;
    if (prefab) {
        resetList = input("##busca","Buscar prefab",tab.query);
    } else {
        const float filter = width*.42f;
        resetList = input("##busca","Buscar modelo",tab.query,std::max(1.f,width-filter-ImGui::GetStyle().ItemSpacing.x));
        ImGui::SetItemTooltip("Buscar pelo nome, ID ou categoria do modelo.");
        ImGui::SameLine();
        resetList |= categoryFilter(catalog,category,keys,filter);
    }
    const char* form = prefab ? "salvar_prefab" : "importar_modelo";
    if (ImGui::Button(prefab ? "Salvar seleção" : "Importar modelo")) ImGui::OpenPopup(form);
    ImGui::SameLine();
    if (prefab) ImGui::TextDisabled("%zu na cena",selection.size());
    else ImGui::TextDisabled(".glb / .gltf");
    Json action = prefab ? prefabForm(entries,selection) : importForm(imports);

    if (resetList) ImGui::SetNextWindowScroll({-1,0});
    bool changed = false;
    const float listHeight = std::max(1.f,std::floor(ImGui::GetContentRegionAvail().y*.47f));
    if (ImGui::BeginChild("##catalogo",{0,listHeight},ImGuiChildFlags_Borders)) {
        if (entries.is_object()) for (auto it = entries.begin(); it != entries.end(); ++it) {
            const auto& id = it.key();
            if (prefab) {
                if (matches(id,tab.query)) keys.push_back(&id);
            } else {
                const auto& modelCategory = text(*it,"category");
                if (!category.empty() && category != modelCategory) continue;
                if (tab.query.empty() || matches(text(*it,"name"),tab.query) || matches(id,tab.query) ||
                    matches(modelCategory,tab.query)) keys.push_back(&id);
            }
        }
        if (keys.empty()) {
            if (!entries.is_object()) state(prefab ? "Prefabs indisponíveis." : "Catálogo de modelos indisponível.");
            else if (entries.empty()) state(prefab ? "Nenhum prefab salvo. Selecione objetos na cena para criar um." :
                                                    "Nenhum modelo no catálogo. Use Importar modelo para adicionar um.");
            else state(prefab ? "Nenhum prefab corresponde à busca." : "Nenhum modelo corresponde aos filtros.");
        } else {
            const float height = std::max(thumbnailSize+6,ImGui::GetTextLineHeight()*3+8);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(keys.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& id = *keys[i];
                const bool selected = id == tab.selected;
                if (row(prefab,id,field(entries,id),catalog,height,selected) && !selected) {
                    tab.selected = id;
                    changed = true;
                }
            }
        }
        keys.clear();
    }
    ImGui::EndChild();

    const auto& item = field(entries,tab.selected);
    if (!item.is_object() && entries.is_object() && !tab.selected.empty()) {
        tab.selected.clear();
        changed = true;
    }
    ImGui::Separator();
    if (!item.is_object()) {
        if (entries.is_object() && !entries.empty())
            state(prefab ? "Selecione um prefab para ver as peças ou inserir na cena." :
                           "Selecione um modelo para ver os detalhes ou inserir na cena.");
        return action;
    }

    const auto& imported = prefab ? field(imports,"") : field(imports,tab.selected);
    const bool isImport = !prefab && imported.is_object();
    if (ImGui::Button(prefab ? "Inserir prefab" : "Inserir modelo") && action.is_null())
        action = {{"op",prefab ? "instantiate" : "place"},{"name",tab.selected}};
    if (isImport) {
        ImGui::SameLine();
        if (ImGui::Button("Reimportar") && action.is_null()) action = {{"op","reimport"},{"name",tab.selected}};
        ImGui::SetItemTooltip("Ler o export original (.glb/.gltf) e suas dependências. "
                              "Mantém o ID do modelo, inclusive nos prefabs. Ctrl+S publica a revisão.");
        updateMaterials(item);
    }
    if (changed) ImGui::SetNextWindowScroll({-1,0});
    if (ImGui::BeginChild("##detalhes")) {
        const auto& name = text(item,"name");
        ImGui::PushStyleColor(ImGuiCol_Text,amber);
        wrapped("",prefab || name.empty() ? tab.selected : name);
        ImGui::PopStyleColor();
        if (prefab) {
            const auto& parts = field(item,"parts");
            ImGui::Text("Peças: %zu  |  Vínculos: %zu",parts.size(),field(item,"bindings").size());
            if (parts.is_object() || parts.is_array()) for (const auto& part : parts)
                wrapped("Peça: ",text(part,"resource"));
        } else {
            wrapped("ID: ",tab.selected);
            wrapped("Categoria: ",text(item,"category"));
            if (const auto& duplicate = text(item,"duplicate"); !duplicate.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text,amber);
                wrapped("Duplicata de: ",duplicate);
                ImGui::PopStyleColor();
            }
            if (isImport) {
                ImGui::SeparatorText("Importação");
                importDetails(imported);
                ImGui::SeparatorText("Materiais");
                if (!materialsAvailable) state("Materiais indisponíveis: não foi possível ler os dados do GLB.");
                else {
                    for (const auto& material : materialNames) wrapped("",material);
                    if (usesDefaultMaterial) ImGui::TextUnformatted("Padrão do glTF (sem material atribuído)");
                }
                const auto& warnings = field(imported,"warnings");
                if (warnings.is_array() && !warnings.empty()) {
                    ImGui::SeparatorText("Avisos");
                    for (const auto& message : warnings) if (message.is_string()) warn(text(message).c_str());
                }
            }
        }
    }
    ImGui::EndChild();
    return action;
}

Json LibraryPanel::importForm(const Json& imports) {
    if (!beginForm("importar_modelo")) return {};
    ImGui::TextUnformatted("Caminho do arquivo (.glb ou .gltf)");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    bool enter = input("##caminho","Digite o caminho",importPath,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::TextUnformatted("ID do modelo");
    enter |= input("##id","Sem barras ou espaços nas pontas",importId,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::TextUnformatted("Categoria");
    enter |= input("##categoria","Digite uma categoria",importCategory,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    const char* problem = !imports.is_object() ? "Importações indisponíveis." :
        !hasText(importPath) ? "Informe o caminho do arquivo." :
        !validKey(importId) ? "Informe um ID sem barras ou espaços nas pontas." :
        imports.contains(importId) ? "Este ID já foi importado. Selecione o modelo e use Reimportar." :
        !hasText(importCategory) ? "Informe a categoria do modelo." : nullptr;
    const bool submit = confirm("Importar",problem,enter);
    ImGui::EndPopup();
    if (submit) return {{"op","import"},{"name",importId},{"source",importPath},{"category",importCategory}};
    return {};
}

Json LibraryPanel::prefabForm(const Json& entries, const std::vector<std::string>& selection) {
    if (!beginForm("salvar_prefab")) return {};
    ImGui::Text("Objetos selecionados na cena: %zu",selection.size());
    ImGui::TextUnformatted("Nome do prefab");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = input("##nome","Sem barras ou espaços nas pontas",prefabName,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    const char* problem = !entries.is_object() ? "Prefabs indisponíveis." :
        selection.empty() ? "Selecione na cena os objetos que deseja guardar." :
        !validKey(prefabName) ? "Informe um nome sem barras ou espaços nas pontas." :
        entries.contains(prefabName) ? "Já existe um prefab com este nome." : nullptr;
    const bool submit = confirm("Salvar prefab",problem,enter);
    ImGui::EndPopup();
    if (submit) return {{"op","prefab"},{"name",prefabName},{"selection",selection}};
    return {};
}

void LibraryPanel::updateMaterials(const Json& model) {
    const auto& path = text(model,"file");
    const auto& digest = text(model,"digest");
    if (materialPath == path && materialDigest == digest) return;
    materialPath = path;
    materialDigest = digest;
    materialNames.clear();
    usesDefaultMaterial = false;
    materialsAvailable = !path.empty() && readMaterials(path,materialNames,usesDefaultMaterial);
}
} // namespace venn
