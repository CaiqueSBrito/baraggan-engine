#include "library_panel.hpp"
#include "cast_panel.hpp"
#include "../ui/editor_ui.hpp"
#include "../world/finishes.hpp"
#include "../platform/text_input.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using Text = std::string_view;
using namespace ui;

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

const Json& readyEntry(const Json& ready, const std::string& id) {
    for (const auto& entry : ready) if (text(entry,"id") == id) return entry;
    return field(ready,id);
}
const char* readyOwner(const Json& entry) {
    const auto& kind = text(entry,"dono");
    return kind == "switch" ? "Interruptor" : kind == "npc" ? "NPC" : kind == "regra" ? "Regra da cena" : kind == "conjunto" ? "A casa" : "Objeto";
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

// Categorias existentes no catálogo, em ordem e sem repetir.
void categories(const Json& catalog, std::vector<const std::string*>& names) {
    names.clear();
    if (catalog.is_object()) for (const auto& model : catalog) {
        const auto& name = text(model,"category");
        if (!name.empty()) names.push_back(&name);
    }
    std::sort(names.begin(),names.end(),[](auto a, auto b) { return *a < *b; });
    names.erase(std::unique(names.begin(),names.end(),[](auto a, auto b) { return *a == *b; }),names.end());
}

// Uma opção por categoria; devolve se o autor escolheu outra.
bool categoryOptions(const std::vector<const std::string*>& names, std::string& chosen) {
    bool changed = false;
    for (const auto* name : names) {
        pushKey(*name);
        const bool current = chosen == *name;
        const auto pos = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        if (ImGui::Selectable("##opcao",current,0,{avail,0})) {
            changed = !current;
            chosen = *name;
        }
        if (ImGui::IsItemVisible()) line(*ImGui::GetWindowDrawList(),pos,pos.x+avail,ImGui::GetColorU32(ImGuiCol_Text),*name);
        if (current) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    return changed;
}

const Json* partThumbnail(const Json& prefab, const Json& catalog) {
    const auto& parts = field(prefab,"parts");
    if (parts.is_object() || parts.is_array()) for (const auto& part : parts) {
        if (const auto* tiles = modelThumbnail(field(catalog,text(part,"resource")))) return tiles;
    }
    return nullptr;
}
} // namespace

const Json* modelThumbnail(const Json& model) {
    const auto& tiles = field(model,"thumbnail");
    return tiles.is_array() && !tiles.empty() ? &tiles : nullptr;
}

void drawThumbnail(ImDrawList& draw, ImVec2 origin, float size, const Json* tiles) {
    const ImVec2 end{origin.x+size,origin.y+size};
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
        const ImVec2 a{origin.x+size*values[0].get<float>(),origin.y+size*values[1].get<float>()};
        const ImVec2 b{origin.x+size*values[2].get<float>(),origin.y+size*values[3].get<float>()};
        const ImVec2 c{origin.x+size*values[4].get<float>(),origin.y+size*values[5].get<float>()};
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

namespace {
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
    ui::foot({"Cancelar",button});
    const bool cancel = ui::choice("Cancelar");
    ImGui::SameLine();
    ImGui::BeginDisabled(problem != nullptr);
    const bool submit = ui::primary(button) || (enter && !problem);
    ImGui::EndDisabled();
    if (cancel || submit) ImGui::CloseCurrentPopup();
    return submit;
}
} // namespace

Json LibraryPanel::inspectVehicle(std::string path) const {
    return {{"op","inspect"},{"revision",vehicleData.at("revision")},{"file",std::move(path)}};
}

void LibraryPanel::vehicleReply(const std::string& op, Json result) {
    if (op == "inspect") {
        vehicleFile = result.at("file").get<std::string>();
        vehicleData.erase("trial");
        vehicleData["pivots"] = std::move(result["pivots"]);
        vehicleData["materials"] = std::move(result["materials"]);
        vehicleData["bounds"] = std::move(result["bounds"]);
        vehicleNote = "Modelo em proposta — " + std::to_string(result.at("triangles").get<size_t>()) +
            " triângulos. Escolha os nós em Modelo e peças e clique em Ensaiar.";
        for (const auto& warning : result.at("warnings")) vehicleNote += " "+text(warning);
    } else if (op == "preview") {
        vehicleData["trial"] = std::move(result["trial"]);
        vehicleData["pivots"] = std::move(result["pivots"]);
        vehicleNote = "Vínculos conferidos. Prévia sem gravar.";
    } else {
        vehicleData = std::move(result);
        vehicleFile.clear();
        vehicleNote = op == "show" ? "" : op == "undo" ?
            "Alteração desfeita. Para testar com a ficha do disco, reabra o projeto." :
            "Veículo salvo no projeto. Para testar com a ficha do disco, reabra o projeto.";
    }
}

Json LibraryPanel::vehiclePanel() {
    auto send = [&](const char* op) {
        Json job{{"op",op}};
        if (vehicleData.contains("revision")) job["revision"] = vehicleData.at("revision");
        if (std::string_view(op) == "preview" || std::string_view(op) == "apply") {
            job["definition"] = vehicleData.at("definition");
            if (!vehicleFile.empty()) job["file"] = vehicleFile;
        }
        return Json{{"op","vehicle"},{"request",std::move(job)}};
    };
    if (vehicleData.is_null() && vehicleNote.empty()) {
        vehicleNote = "Aguarde a leitura da ficha ou clique em Reler.";
        return send("show");
    }
    if (ImGui::Button(ICON_REFRESH_CW "  Reler")) return send("show");
    ImGui::SetItemTooltip("Descarta ajustes não salvos e relê a ficha do projeto.");
    if (field(vehicleData,"definition").is_null()) {
        ImGui::TextWrapped("%s",vehicleNote.empty() ? "Este projeto não declara um veículo em projeto.json." : vehicleNote.c_str());
        return {};
    }
    auto& data = vehicleData.at("definition");
    ImGui::SameLine();
    if (ImGui::Button(ICON_FOLDER_OPEN "  Importar modelo")) return {{"op","vehicle_pick"}};
    if (ImGui::GetContentRegionAvail().x >= px(565)) ImGui::SameLine();
    if (ImGui::Button("Ensaiar")) return send("preview");
    ImGui::SameLine();
    ImGui::BeginDisabled(!vehicleData.value("undo",false));
    const bool undo = ImGui::Button(ICON_UNDO_2 "  Desfazer");
    ImGui::EndDisabled();
    if (undo) return send("undo");
    ImGui::SameLine();
    if (ui::primary("Salvar veículo")) return send("apply");
    if (!vehicleNote.empty()) ImGui::TextWrapped("%s",vehicleNote.c_str());
    ImGui::Text("%s",text(data,"nome").c_str());
    ImGui::TextWrapped("Modelo publicado: %s",text(data,"modelo").c_str());
    if (!vehicleFile.empty()) ImGui::TextWrapped("Em proposta: %s",vehicleFile.c_str());
    if (data.contains("conducao")) ImGui::Text("ID persistente: %s",text(data.at("conducao"),"id").c_str());
    bool changed = false;
    Json route;
    auto number = [&](Json& field, const char* name) {
        float value = field.get<float>();
        ImGui::SetNextItemWidth(px(120));
        if (ImGui::DragFloat(name,&value,.01f,0,0,"%.3f")) { field = value; changed = true; }
    };
    auto vector = [&](Json& point, const char* name) {
        float v[3]{};
        const int count = int(point.size());
        for (int i = 0; i < count; ++i) v[i] = point[i].get<float>();
        ImGui::SetNextItemWidth(px(256));
        if (ImGui::DragScalarN(name,ImGuiDataType_Float,v,count,.005f,nullptr,nullptr,"%.3f")) {
            for (int i = 0; i < count; ++i) if (v[i] != point[i].get<float>()) point[i] = v[i];
            changed = true;
        }
    };
    if (!ImGui::BeginTabBar("##veiculo")) return {};
    if (data.contains("conducao")) {
        auto& d = data.at("conducao");
        if (ImGui::BeginTabItem("Direção")) {
            if (const auto& t = field(vehicleData,"trial"); t.is_object()) {
                ImGui::TextWrapped("Do modelo: entre-eixos %.2f m / raio da roda %.3f m",
                            t.at("wheelbase").get<double>(),t.at("radius").get<double>());
                ImGui::Text("Raio de curva teórico %.2f m",t.at("turn").get<double>());
                ImGui::TextDisabled("Limite teórico por marcha (km/h)");
                for (const auto& speed : t.at("kmh")) {
                    ImGui::SameLine();
                    ImGui::Text("%.0f",speed.get<double>());
                }
            } else ImGui::TextDisabled("Clique em Ensaiar para conferir rodas e relações de marcha.");
            bool automatic = d.at("automatic").get<bool>();
            if (ui::checkbox("Automático",&automatic)) { d["automatic"] = automatic; changed = true; }
            ImGui::SameLine();
            constexpr const char* drives[] = {"front","rear","all"};
            int drive = d.at("drive") == "front" ? 0 : d.at("drive") == "rear" ? 1 : 2;
            ImGui::SetNextItemWidth(px(132));
            if (ImGui::Combo("Tração",&drive,"Dianteira\0Traseira\0Integral\0")) { d["drive"] = drives[drive]; changed = true; }
            if (ImGui::BeginTable("##perfil",ImGui::GetContentRegionAvail().x > px(660) ? 2 : 1)) {
                const std::pair<const char*,const char*> fields[] = {
                    {"mass","Massa (kg)"},{"load","Carga útil (kg)"},{"torque","Torque (Nm)"},{"brake","Freio (N)"},
                    {"suspension","Curso (m)"},{"spring","Mola (N/m)"},{"damping","Amortecimento (Ns/m)"},{"response","Resposta (1/s)"},
                    {"idle","Lenta (rpm)"},{"redline","Limite (rpm)"},{"final_drive","Diferencial"},{"reverse","Ré"}};
                for (auto [key,name] : fields) { ImGui::TableNextColumn(); number(d.at(key),name); }
                int gear = 1;
                for (auto& ratio : d.at("gears")) {
                    ImGui::TableNextColumn();
                    number(ratio,("Marcha "+std::to_string(gear++)).c_str());
                }
                ImGui::EndTable();
            }
            auto& ratios = d.at("gears");
            if (ratios.size() > 1 && ImGui::Button("Remover última marcha")) {
                ratios.erase(ratios.end()-1);
                changed = true;
            }
            if (ratios.size() > 1) ImGui::SameLine();
            if (ratios.size() < 8 && ratios.back().get<double>() > .1 && ImGui::Button("Adicionar marcha")) {
                ratios.push_back(std::max(.1,ratios.back().get<double>()*.8));
                changed = true;
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Sons")) {
            ImGui::TextWrapped("Síntese do veículo. O motor acompanha a rotação.");
            number(d.at("motor_hz"),"Motor (Hz na lenta)");
            number(d.at("horn_hz"),"Buzina (Hz)");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Cabine e carga")) {
            if (field(vehicleData,"trial").is_object()) {
                const auto& volume = data.at("volume");
                const auto& center = volume.at("centro");
                const auto& half = volume.at("meias");
                const auto& cargo = d.at("cargo");
                const auto& hold = d.at("hold");
                const float cx = center[0].get<float>(), cz = center[1].get<float>();
                const float hx = half[0].get<float>(), hz = half[1].get<float>();
                const float ax = cargo[0].get<float>(), az = cargo[2].get<float>();
                const float bx = hold[0].get<float>(), bz = hold[2].get<float>();
                const float minX = std::min({cx-hx,ax,bx}), maxX = std::max({cx+hx,ax,bx});
                const float minZ = std::min({cz-hz,az,bz}), maxZ = std::max({cz+hz,az,bz});
                const float width = std::max(px(40),ImGui::GetContentRegionAvail().x);
                const float height = px(180), pad = px(12);
                const float scale = std::min((width-2*pad)/std::max(maxX-minX,.01f),
                                             (height-2*pad)/std::max(maxZ-minZ,.01f));
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                const auto project = [&](float x, float z) {
                    return ImVec2(origin.x+width*.5f+(x-(minX+maxX)*.5f)*scale,
                                  origin.y+height*.5f+(z-(minZ+maxZ)*.5f)*scale);
                };
                auto* draw = ImGui::GetWindowDrawList();
                const ImU32 accessColor = ImGui::GetColorU32(ui::accent);
                const ImU32 holdColor = ImGui::GetColorU32(ui::notice);
                draw->AddRect(project(cx-hx,cz-hz),project(cx+hx,cz+hz),ImGui::GetColorU32(ImGuiCol_Text));
                draw->AddCircleFilled(project(ax,az),px(5),accessColor);
                const auto inside = project(bx,bz);
                draw->AddRectFilled({inside.x-px(5),inside.y-px(5)},{inside.x+px(5),inside.y+px(5)},holdColor);
                ImGui::Dummy({width,height});
                ImGui::TextColored(ui::accent,"Círculo: acesso externo à caçamba");
                ImGui::TextColored(ui::notice,"Quadrado: centro da carga");
                ImGui::TextDisabled("Planta: +X à direita, +Z para baixo.");
            } else ImGui::TextDisabled("Ensaiar para conferir as posições");
            ImGui::TextWrapped("Acesso: interação e descarga. Centro da carga: peso e suspensão.");
            ImGui::TextDisabled("Pontos locais em metros. X para a frente, Y para cima.");
            const std::pair<const char*,const char*> points[] = {
                {"eye","Olhos"},{"seat","Motorista"},{"passenger","Passageiro"},{"exit","Desembarque"},
                {"cargo","Acesso externo à caçamba"},{"hold","Centro da carga"},{"shoulder","Sobre o ombro"},
                {"chase","Câmera externa"},{"com","Centro de massa"},{"shift","Alavanca"}};
            for (auto [key,name] : points) vector(d.at(key),name);
            for (int i = 0; i < 2; ++i) {
                vector(d.at("hands")[i],i ? "Mão 2" : "Mão 1");
                vector(d.at("feet")[i],i ? "Pé 2" : "Pé 1");
                vector(d.at("headlights")[i],i ? "Farol 2" : "Farol 1");
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Chegada e vaga")) {
            ImGui::TextWrapped("A chegada a pé ou embarcada e a vaga pertencem ao manifesto da ocorrência, não ao veículo.");
            if (ImGui::Button("Abrir Ponto de chegada")) route = {{"op","vehicle_arrival"}};
            ImGui::TextWrapped("Terminal: ./bar occurrence parking para a vaga; ./bar occurrence save para o manifesto.");
            ImGui::EndTabItem();
        }
    }
    if (ImGui::BeginTabItem("Modelo e peças")) {
        if (const auto& bounds = field(vehicleData,"bounds"); bounds.is_array()) {
            ImGui::Text("Dimensões do GLB: %.2f × %.2f × %.2f m",
                        bounds[1][0].get<double>()-bounds[0][0].get<double>(),
                        bounds[1][1].get<double>()-bounds[0][1].get<double>(),
                        bounds[1][2].get<double>()-bounds[0][2].get<double>());
            ImGui::TextDisabled("+X frente, +Y acima");
        }
        ImGui::TextWrapped("Do GLB: nós, materiais e pivôs. Ajustes: posição base, volume, eixos e cursos.");
        vector(data.at("posicao"),"Posição de origem");
        auto& volume = data.at("volume");
        vector(volume.at("centro"),"Centro XZ");
        vector(volume.at("meias"),"Meias dimensões XZ");
        number(volume.at("base"),"Base");
        number(volume.at("topo"),"Topo");
        auto& glass = data.at("vidro");
        for (size_t i = 0; i < glass.size(); ++i) {
            ImGui::PushID(int(i));
            const auto& materials = field(vehicleData,"materials");
            auto& material = glass[i].get_ref<std::string&>();
            if (!vehicleFile.empty() && materials.is_array() && !materials.empty()) {
                ImGui::SetNextItemWidth(px(220));
                if (ImGui::BeginCombo(" Vidro",material.empty() ? "Escolher material" : material.c_str())) {
                    for (const auto& option : materials) {
                        const auto& name = option.get_ref<const std::string&>();
                        if (ImGui::Selectable(name.c_str(),name == material)) {
                            material = name;
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            } else changed |= inputText(" Vidro","Material",material,px(220));
            ImGui::SameLine();
            const bool remove = ImGui::Button("Remover vidro");
            ImGui::PopID();
            if (remove) {
                glass.erase(i);
                changed = true;
                break;
            }
        }
        if (ImGui::Button("Adicionar vidro")) {
            glass.push_back("");
            changed = true;
        }
        auto& parts = data.at("partes");
        for (size_t i = 0; i < parts.size(); ++i) {
            auto& part = parts[i];
            ImGui::PushID(int(i));
            ImGui::Separator();
            ImGui::SetNextItemWidth(px(220));
            if (ImGui::BeginCombo("Movimento",text(part,"tipo").c_str())) {
                for (const auto& kind : vehicleData.at("kinds")) {
                    if (ImGui::Selectable(text(kind).c_str(),part.at("tipo") == kind)) {
                        part["tipo"] = kind;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("Remover peça")) {
                ImGui::PopID();
                parts.erase(i);
                changed = true;
                break;
            }
            const auto& pivots = vehicleData.at("pivots");
            auto& node = part.at("no").get_ref<std::string&>();
            ImGui::SetNextItemWidth(px(300));
            if (ImGui::BeginCombo("Nó GLB",node.empty() ? "Escolher nó" : node.c_str())) {
                for (auto it = pivots.begin(); it != pivots.end(); ++it) {
                    if (ImGui::Selectable(it.key().c_str(),it.key() == node)) {
                        node = it.key();
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (const Json& p = field(pivots,node); p.is_array())
                ImGui::TextDisabled("Pivô do modelo: %.3f   %.3f   %.3f",p[0].get<double>(),p[1].get<double>(),p[2].get<double>());
            else ImGui::TextUnformatted("Nó ausente neste modelo.");
            vector(part.at("eixo"),"Eixo");
            number(part.at("graus"),"Curso (graus)");
            ImGui::PopID();
        }
        if (parts.size() < vehicleData.at("maxParts").get<size_t>() && ImGui::Button("Adicionar peça")) {
            parts.push_back(Json{{"no",""},{"tipo",vehicleData.at("kinds").front()},{"eixo",{0,1,0}},{"graus",90}});
            changed = true;
        }
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    if (changed) {
        vehicleData.erase("trial");
        vehicleNote = "Ajustes não salvos.";
    }
    return route;
}

Json LibraryPanel::draw(const Contents& contents) {
    constexpr const char* names[Categories] = {"Modelos","Prefabs","Materiais","Sons","Blueprints","Prontos","Criaturas","Personagens","Veículos","Animações","Inteligência"};
    Json action;
    ImGui::PushID("biblioteca");
    constexpr const char* icons[Categories] = {ICON_BOX,ICON_BOXES,ICON_PALETTE,ICON_AUDIO_LINES,ICON_WORKFLOW,"",ICON_BUG,ICON_USERS,ICON_ROUTE,ICON_PLAY,ICON_BRAIN};
    if (ImGui::BeginChild("##categorias",{px(136),0}))
        for (int i = 0; i < Categories; ++i) {
            if (i == Ready) continue; // É a segunda aba de Blueprints.
            const bool current = open == i || (i == Blueprints && open == Ready);
            if (ui::row(names[i],current,{.icon = icons[i]}) && !current) open = i;
            if (i == Characters && open == Animations && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const auto* payload = ImGui::GetDragDropPayload();
                if (payload && payload->IsDataType("VENN_CLIP") &&
                    ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                         ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay))
                    open = Characters;
            }
        }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##itens")) action = items(contents);
    ImGui::EndChild();
    ImGui::PopID();
    return action;
}

Json LibraryPanel::items(const Contents& contents) {
    if (open == Intelligence) {
        ImGui::TextWrapped("Perfis que dizem como os personagens decidem sozinhos.");
        if (ui::primary("Abrir a área Inteligência")) return {{"op","intelligence"}};
        return {};
    }
    constexpr const char* hints[Categories] = {"Buscar modelo","Buscar prefab","Buscar material","Buscar som","Buscar blueprint","Buscar blueprint pronto","Buscar criatura","Buscar personagem"};
    if (open == Vehicles) return vehiclePanel();
    if (open == Animations) return animations.draw();
    if (open == Characters) {
        Json action = contents.cast ? contents.cast->draw(contents.blocked) : Json{};
        if (!action.is_null() && action.value("op", "") == "animation") open = Animations;
        return action;
    }
    if (open == Blueprints || open == Ready) {
        const auto side = [&](int which, const char* label) {
            ImGui::PushStyleColor(ImGuiCol_Button,ImGui::GetStyleColorVec4(open == which ? ImGuiCol_Header : ImGuiCol_WindowBg));
            const bool pressed = ImGui::Button(label);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            return pressed;
        };
        const bool own = side(Blueprints,"Deste projeto"), stock = side(Ready,"Prontos");
        if (own) open = Blueprints;
        else if (stock) open = Ready;
    }
    auto& tab = tabs[open];
    Json action;
    ImGui::PushID(open);
    bool changed = inputText("##busca",hints[open],tab.query,std::min(px(240),ImGui::GetContentRegionAvail().x*.4f));
    const bool typing = ImGui::IsItemActive();
    if (open == Models) {
        ImGui::SetItemTooltip("Buscar pelo nome, ID ou categoria do modelo.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::min(px(170),ImGui::GetContentRegionAvail().x*.4f));
        if (ui::beginCombo("##categoria",filter.empty() ? "Todas as categorias" : filter.c_str(),ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("Todas as categorias",filter.empty())) {
                changed |= !filter.empty();
                filter.clear();
            }
            categories(contents.catalog,keys);
            changed |= categoryOptions(keys,filter);
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(contents.blocked != nullptr);
        if (ImGui::Button("Importar modelo")) action = {{"op","pick"}};
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s",contents.blocked ? contents.blocked : "Escolher um arquivo .glb ou .gltf.");
    } else if (open == Species) {
        ImGui::SameLine();
        if (ImGui::Button("Nova criatura")) action = {{"op","new_species"}};
    }
    ImGui::SameLine();
    const char* blocked = open == Species ? contents.homeless : contents.blocked;
    const char* help = blocked ? blocked :
        open == Species ? "Duplo clique abre a espécie. Arraste a publicada para a cena." :
        open == Materials ? "Arraste até a superfície, ou Enter para a superfície escolhida." :
        open == Blueprints ? "Arraste até o objeto, ou Enter para o objeto ou a regra em edição." :
        open == Ready ? "Arraste até o objeto, ou Enter para o objeto selecionado. O que é de regra cria a regra." :
                             "Arraste para a cena, ou Enter para pôr na mira.";
    const auto at = ImGui::GetCursorScreenPos();
    const float room = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy({std::max(1.f,room),ImGui::GetFrameHeight()});
    line(*ImGui::GetWindowDrawList(),{at.x,at.y+ImGui::GetStyle().FramePadding.y},at.x+room,
         ImGui::GetColorU32(blocked ? notice : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)),help);
    ImGui::SetItemTooltip("%s",help);

    if (changed) ImGui::SetNextWindowScroll({-1,0});
    if (ImGui::BeginChild("##grade"))
        if (auto used = grid(contents,typing); !used.is_null()) action = std::move(used);
    ImGui::EndChild();
    ImGui::PopID();
    return action;
}

Json LibraryPanel::grid(const Contents& contents, bool typing) {
    auto& tab = tabs[open];
    const auto& entries = open == Models ? contents.catalog : open == Prefabs ? field(contents.draft,"prefabs") :
                          open == Sounds ? contents.clips : field(contents.draft,"graphs");
    keys.clear();
    bool any = false;
    if (open == Materials) {
        for (int i = 0; std::size_t(i) < contents.layers.size(); ++i) if (const auto* name = Finishes::source(contents.layers,i)) {
            any = true;
            if (matches(*name,tab.query)) keys.push_back(name);
        }
    } else if (open == Species) {
        if (contents.species->is_object()) for (const auto& row : contents.species->at("itens")) {
            any = true;
            if (matches(text(row,"nome"),tab.query) || matches(text(row,"id"),tab.query)) keys.push_back(&text(row,"id"));
        }
    } else if (open == Ready) {
        for (const auto& entry : contents.ready) {
            any = true;
            if (matches(text(entry,"titulo"),tab.query) || matches(text(entry,"grupo"),tab.query) ||
                matches(text(entry,"descricao"),tab.query)) keys.push_back(&text(entry,"id"));
        }
    } else if (entries.is_object()) for (auto it = entries.begin(); it != entries.end(); ++it) {
        any = true;
        if (open == Models) {
            const auto& category = text(*it,"category");
            if (!filter.empty() && category != filter) continue;
            if (!matches(text(*it,"name"),tab.query) && !matches(category,tab.query) && !matches(it.key(),tab.query)) continue;
        } else if (!matches(it.key(),tab.query) && !(open == Sounds && matches(text(*it),tab.query))) continue;
        keys.push_back(&it.key());
    }
    if (keys.empty()) {
        constexpr const char* none[Categories] = {
            "Nenhum modelo no catálogo. Use Importar modelo para adicionar um.",
            "Nenhum prefab salvo. Selecione peças na cena para criar um.",
            "Nenhum material nesta cena.",
            "Nenhum som contínuo disponível.",
            "Nenhum blueprint neste projeto. Veja os Prontos ou crie um no espaço Blueprint.",
            "Nenhum blueprint pronto nesta engine.",
            "Nenhuma espécie ainda. Use Nova criatura.",
            ""};
        state(any ? "Nada corresponde à busca." : none[open]);
        reveal = false;
        return {};
    }

    const bool picture = open == Models || open == Prefabs;
    const float gap = px(6), width = px(picture ? 104 : 212);
    const float height = ImGui::GetTextLineHeight()*(open == Species || open == Ready ? 2.f : 1.f)+px(picture ? 82 : 12), step = height+gap;
    const int count = int(keys.size());
    const int columns = std::max(1,int((ImGui::GetContentRegionAvail().x+gap)/(width+gap)));
    const auto found = std::ranges::find_if(keys,[&](const auto* id) { return *id == tab.selected; });
    int current = found == keys.end() ? -1 : int(found-keys.begin());
    int chosen = -1, used = -1;
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && (typing || !ImGui::IsAnyItemActive()) &&
        !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
        const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key); };
        int next = current;
        if (pressed(ImGuiKey_DownArrow)) next = current < 0 ? 0 : std::min(current+columns,count-1);
        if (pressed(ImGuiKey_UpArrow) && current >= columns) next = current-columns;
        if (!typing && pressed(ImGuiKey_RightArrow)) next = std::min(current+1,count-1);
        if (!typing && pressed(ImGuiKey_LeftArrow) && current > 0) next = current-1;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false)) {
            if (current < 0) next = 0;
            else used = current;
        }
        if (next != current) {
            current = chosen = next;
            reveal = true;
        }
    }
    if (reveal && current >= 0) {
        const float top = float(current/columns)*step, scroll = ImGui::GetScrollY(), view = ImGui::GetWindowHeight();
        if (top < scroll) ImGui::SetScrollY(top);
        else if (top+height > scroll+view) ImGui::SetScrollY(top+height-view);
    }
    reveal = false;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{gap,gap});
    ImGuiListClipper clipper;
    clipper.Begin((count+columns-1)/columns,step);
    while (clipper.Step()) for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        for (int i = row*columns; i < std::min(count,(row+1)*columns); ++i) {
            if (i%columns) ImGui::SameLine();
            if (!card(contents,*keys[i],width,height)) continue;
            chosen = i;
            if (ImGui::IsMouseDoubleClicked(0)) used = i;
        }
    ImGui::PopStyleVar();

    if (chosen >= 0) tab.selected = *keys[chosen];
    if (used >= 0 && open == Species) return {{"op","species"},{"name",*keys[used]}};
    if (used >= 0 && !contents.blocked) {
        constexpr const char* ops[Categories] = {"place","instantiate","material","create_sound","blueprint","ready",nullptr,nullptr};
        return {{"op",ops[open]},{open == Sounds ? "clip" : "name",*keys[used]}};
    }
    if (chosen >= 0 && picture) return {{"op","inspect"}};
    return {};
}

bool LibraryPanel::card(const Contents& contents, const std::string& id, float width, float height) {
    constexpr const char* payloads[Categories] = {"VENN_MODEL","VENN_PREFAB","VENN_MATERIAL","VENN_SOUND","VENN_BLUEPRINT","VENN_READY","VENN_SPECIES","VENN_CHARACTER"};
    auto& tab = tabs[open];
    const bool selected = id == tab.selected;
    const auto& entry = open == Models ? field(contents.catalog,id) :
                        open == Prefabs ? field(field(contents.draft,"prefabs"),id) :
                        open == Ready ? readyEntry(contents.ready,id) :
                        open == Species ? *std::ranges::find_if(contents.species->at("itens"),[&](const Json& row) { return text(row,"id") == id; }) :
                                          field(contents.clips,id);
    const auto& label = open == Ready ? text(entry,"titulo") : open == Species ? text(entry,"nome") : open == Models ? text(entry,"name") : open == Sounds ? text(entry) : id;
    const auto& title = label.empty() ? id : label;
    pushKey(id);
    const auto pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Selectable("##item",selected,ImGuiSelectableFlags_AllowDoubleClick,{width,height});
    if (ImGui::IsItemVisible()) {
        auto& draw = *ImGui::GetWindowDrawList();
        const float inset = px(5);
        float y = pos.y+px(6);
        if (open == Models || open == Prefabs) {
            const float side = px(70);
            drawThumbnail(draw,{pos.x+std::floor((width-side)*.5f),y},side,
                          open == Models ? modelThumbnail(entry) : partThumbnail(entry,contents.catalog));
            y += side+px(3);
        }
        line(draw,{pos.x+inset,y},pos.x+width-inset,ImGui::GetColorU32(selected ? accent : ImGui::GetStyleColorVec4(ImGuiCol_Text)),title);
        if (open == Species) line(draw,{pos.x+inset,y+ImGui::GetTextLineHeight()},pos.x+width-inset,ImGui::GetColorU32(ImGuiCol_TextDisabled),text(entry,"estado"));
        if (open == Ready) {
            const std::string owner = text(entry,"grupo")+" · Para: "+readyOwner(entry);
            line(draw,{pos.x+inset,y+ImGui::GetTextLineHeight()},pos.x+width-inset,ImGui::GetColorU32(ImGuiCol_TextDisabled),owner);
        }
        draw.AddRect(pos,{pos.x+width,pos.y+height},selected ? ImGui::GetColorU32(accent) : ImGui::GetColorU32(ImGuiCol_Border),3);
    }
    // Uma criatura pode ser arrastada sempre: ao soltar, o editor diz por que ela não entra.
    if ((open == Species || !contents.blocked) && ImGui::BeginDragDropSource()) {
        tab.selected = id;
        ImGui::SetDragDropPayload(payloads[open],id.c_str(),id.size()+1,ImGuiCond_Once);
        ImGui::TextUnformatted(title.c_str());
        ImGui::EndDragDropSource();
    } else if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize()*24);
        wrapped("",title);
        if (open == Ready) {
            wrapped("",text(entry,"descricao"));
            wrapped("Para: ",readyOwner(entry));
        } else if (title != id) wrapped("ID: ",id);
        if (open == Models) {
            wrapped("Categoria: ",text(entry,"category"));
            wrapped("Duplicata de: ",text(entry,"duplicate"));
            if (!modelThumbnail(entry)) state("Sem miniatura");
        } else if (open == Prefabs) {
            ImGui::Text("Peças: %zu",field(entry,"parts").size());
            state(partThumbnail(entry,contents.catalog) ? "Miniatura de uma das peças" : "Sem miniatura");
        } else if (open == Species) {
            const auto& stage = text(entry,"estado");
            state(contents.homeless ? contents.homeless : stage == "rascunho" ? "Publique na etapa 7 para pôr numa ocorrência." :
                  stage == "alterada" ? "Mudou depois da publicação. Publique de novo antes de jogar." : "Arraste para a cena da ocorrência.");
        }
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PopID();
    return clicked;
}

void LibraryPanel::inspect() {
    shown = tabs[open].selected;
    shownPrefab = open == Prefabs;
}

void LibraryPanel::show(const std::string& name, bool prefab) {
    open = prefab ? Prefabs : Models;
    tabs[open] = {{},name};
    filter.clear();
    reveal = true;
    inspect();
}

bool LibraryPanel::inspector(const Contents& contents, Json& action) {
    if (open == Intelligence || shown.empty()) return false;
    const auto& item = field(shownPrefab ? field(contents.draft,"prefabs") : contents.catalog,shown);
    if (!item.is_object()) return false;
    const auto& name = text(item,"name");
    ImGui::PushID("item_da_biblioteca");
    ImGui::PushStyleColor(ImGuiCol_Text,accent);
    wrapped("",shownPrefab || name.empty() ? shown : name);
    ImGui::PopStyleColor();
    state(shownPrefab ? "Prefab da Biblioteca" : "Modelo da Biblioteca");
    const float side = px(132);
    const auto pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy({side,side});
    if (ImGui::IsItemVisible()) drawThumbnail(*ImGui::GetWindowDrawList(),pos,side,
        shownPrefab ? partThumbnail(item,contents.catalog) : modelThumbnail(item));
    if (shownPrefab) {
        const auto& parts = field(item,"parts");
        ImGui::Text("Peças: %zu  |  Vínculos: %zu",parts.size(),field(item,"bindings").size());
        if (section("Peças") && (parts.is_object() || parts.is_array()))
            for (const auto& part : parts) wrapped("",text(part,"resource"));
        ImGui::PopID();
        return true;
    }
    wrapped("ID: ",shown);
    wrapped("Categoria: ",text(item,"category"));
    if (const auto& duplicate = text(item,"duplicate"); !duplicate.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text,accent);
        wrapped("Duplicata de: ",duplicate);
        ImGui::PopStyleColor();
    }
    const auto& imported = field(field(contents.draft,"imports"),shown);
    if (imported.is_object()) {
        updateMaterials(item);
        ImGui::BeginDisabled(contents.blocked != nullptr);
        if (ImGui::Button("Reimportar")) action = {{"op","reimport"},{"name",shown}};
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s",contents.blocked ? contents.blocked :
            "Ler o export original (.glb/.gltf) e suas dependências. "
            "Mantém o ID do modelo, inclusive nos prefabs. Ctrl+S publica a revisão.");
        if (const auto& warnings = field(imported,"warnings"); warnings.is_array() && !warnings.empty() && section("Avisos"))
            for (const auto& message : warnings) if (message.is_string()) warn(text(message).c_str());
        if (section("Importação")) importDetails(imported);
        if (section("Materiais")) {
            if (!materialsAvailable) state("Materiais indisponíveis: não foi possível ler os dados do GLB.");
            else {
                for (const auto& material : materialNames) wrapped("",material);
                if (usesDefaultMaterial) ImGui::TextUnformatted("Padrão do glTF (sem material atribuído)");
            }
        }
    }
    ImGui::PopID();
    return true;
}

void LibraryPanel::offer(std::string path, const Contents& contents) {
    importPath = std::move(path);
    auto stem = std::filesystem::path(importPath).stem().string();
    while (!stem.empty() && !validKey(stem)) stem.pop_back();
    if (stem.empty()) stem = "modelo";
    const auto& imports = field(contents.draft,"imports");
    importId = stem;
    for (int i = 2; imports.contains(importId) || contents.catalog.contains(importId); ++i)
        importId = stem+"-"+std::to_string(i);
    offered = true;
}

Json LibraryPanel::importForm(const Contents& contents) {
    constexpr const char* title = "Importar modelo";
    if (offered) ImGui::OpenPopup(title);
    offered = false;
    const auto& size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
    ImGui::SetNextWindowSizeConstraints({px(420),0},{px(420),FLT_MAX});
    if (!ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) return {};
    const std::filesystem::path file(importPath);
    ImGui::TextWrapped("%s",file.filename().string().c_str());
    state(file.parent_path().string().c_str());
    ImGui::Spacing();
    label("ID");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    bool enter = inputText("##id","Sem barras ou espaços nas pontas",importId,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
    label("Categoria");
    enter |= inputText("##categoria","Nova ou existente",importCategory,-ImGui::GetFrameHeight()-px(4),ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0,px(4));
    if (ImGui::BeginCombo("##existentes",nullptr,ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLarge)) {
        categories(contents.catalog,keys);
        categoryOptions(keys,importCategory);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Categorias existentes");
    const auto& imports = field(contents.draft,"imports");
    const char* problem = !validKey(importId) ? "Informe um ID sem barras ou espaços nas pontas." :
        imports.contains(importId) ? "Este ID já foi importado. Escolha outro, ou use Reimportar no modelo." :
        !hasText(importCategory) ? "Informe a categoria do modelo." : nullptr;
    ImGui::Spacing();
    const bool submit = confirm("Importar",problem,enter);
    ImGui::EndPopup();
    if (submit) return {{"op","import"},{"name",importId},{"source",importPath},{"category",importCategory}};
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
