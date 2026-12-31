#include "studio.hpp"
#include "atlas.hpp"
#include "region_packet.hpp"
#include "../animation/movement.hpp"
#include "room.hpp"
#include "../audio/acoustics.hpp"
#include "../blueprint/blueprint.hpp"
#include "city.hpp"
#include "../../scene/vertex.hpp"
#include "../render/view.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <fstream>
#include <map>
#include <optional>
#include <set>

namespace venn {

glm::vec3 pushOf(float yaw, const nlohmann::json& npc) {
    // Frente = {sin yaw, 0, cos yaw}, girada pelo `push_yaw` do plano.
    const float a = yaw + glm::radians(npc.value("push_yaw",0.f));
    const float force = npc.value("push_force",0.f);
    return {std::sin(a) * force, 0.f, std::cos(a) * force};
}
namespace {
using Json = nlohmann::json;
using glm::vec3;
vec3 xyz(const Json& v) { return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()}; }
Body volume(vec3 p, vec3 half, glm::vec2 axis = {1,0}) {
    return {{p.x,p.z},{half.x,half.z},axis,p.y-half.y,p.y+half.y};
}
// Ponto de pega no mundo: o `grip` do plano gira e escala junto com o modelo, como em `Instance::place`.
vec3 gripAt(vec3 p, float yaw, float scale, vec3 local) {
    const float a = glm::radians(yaw), c = std::cos(a), s = std::sin(a);
    return p+scale*vec3(c*local.x+s*local.z,local.y,c*local.z-s*local.x);
}
// Abajur sem pega: a luz ligada a ele, se estiver dentro da caixa, dá o ponto .40 m abaixo dela (no mínimo .10 m acima da base).
std::optional<vec3> lampGrip(const std::vector<glm::vec4>& lights, const std::vector<std::string>& ids, const Json& binding, const Body& box) {
    const auto refs = binding.find("refs");
    if (refs == binding.end() || !refs->is_object()) return std::nullopt;
    const glm::vec2 across{-box.axis.y,box.axis.x};
    for (const auto& ref : *refs)
        for (size_t i = 0; i < ids.size(); ++i) {
            if (ref != ids[i]) continue;
            const vec3 light = lights[i];
            const glm::vec2 offset = glm::vec2(light.x,light.z)-box.center;
            if (std::abs(glm::dot(offset,box.axis)) > box.half.x || std::abs(glm::dot(offset,across)) > box.half.y ||
                light.y < box.bottom || light.y > box.top) continue;
            return vec3(light.x,std::max(light.y-.40f,box.bottom+.1f),light.z);
        }
    return std::nullopt;
}
PlacedActor standing(const std::string& id, const Json& npc, const MarkList& marks) {
    const float yaw = glm::radians(npc.value("yaw",0.f));
    const auto motion = residentMotion(npc.value("pose",std::string{})).value_or(ResidentMotion::Auto);
    const glm::vec3 push = motion == ResidentMotion::Fall ? pushOf(yaw, npc) : glm::vec3{};
    PlacedActor placed{id,npc.at("model"),xyz(npc.at("position")),yaw,false,0,motion,-1.f,Posture::Normal,faceOf(npc),marks,push};
    placed.gesture = gestureNamed(npc.value("gesture",std::string{})).value_or(Gesture::Auto);
    return placed;
}

// O editor envia a autoria do bairro inteiro; a máquina recebe só os objetos desta casa.
Json blueprints(const Json& studio, const Json& entities, const Json* movements = nullptr) {
    Json graphs = Json::object(), bindings = Json::object();
    std::set<std::string> npcIds, placeIds;
    auto hasNpc = [&](const std::string& id) {
        const auto table = studio.find("npcs");
        return table != studio.end() && table->is_object() && table->contains(id);
    };
    for (const auto& [id,binding] : studio.at("bindings").items()) {
        if (!entities.contains(id)) continue;
        const auto& graphId = binding.at("graph").get_ref<const std::string&>();
        if (!graphs.contains(graphId)) graphs[graphId] = studio.at("graphs").at(graphId);
        bindings[id] = binding;
        if (hasNpc(id)) npcIds.insert(id);
        const auto& graph = graphs.at(graphId);
        const auto parameters = graph.find("parameters");
        const auto refs = binding.find("refs");
        if (parameters == graph.end() || !parameters->is_object() ||
            refs == binding.end() || !refs->is_object()) continue;
        for (const auto& [parameter,ref] : refs->items()) {
            if (!ref.is_string()) continue;
            const auto type = parameters->find(parameter);
            if (type == parameters->end() || !type->is_string()) continue;
            const auto& name = type->get_ref<const std::string&>();
            if (name == "npc" || (name == "alvo" && hasNpc(ref.get<std::string>()))) npcIds.insert(ref.get<std::string>());
            else if (name == "lugar") placeIds.insert(ref.get<std::string>());
        }
    }
    Json rules = Json::object(), properties = Json::object();
    if (const auto table = studio.find("rules"); table != studio.end())
        for (const auto& [id,rule] : table->items()) if (bindings.contains(id)) {
            rules[id] = {{"auto",rule.at("auto")}};
            if (rule.contains("free")) rules[id]["free"] = rule.at("free");
        }
    // O banco de corpos inclui os modelos da sala, com ou sem regra, para raiz no circuito de jogo.
    if (const auto table = studio.find("npcs"); table != studio.end())
        for (const auto& [id,npc] : table->items())
            if (entities.contains(id) && (!rules.empty() ||
                (npc.contains("model") && npc.at("model").is_string() &&
                 !npc.at("model").get_ref<const std::string&>().empty())))
                npcIds.insert(id);
    if (const auto table = studio.find("properties"); table != studio.end())
        for (const auto& [id,values] : table->items()) if (entities.contains(id)) properties[id] = values;
    Json out = {{"graphs",std::move(graphs)},{"bindings",std::move(bindings)}};
    if (!rules.empty()) out["rules"] = std::move(rules);
    if (!properties.empty()) out["properties"] = std::move(properties);
    if (const auto table = studio.find("actions"); table != studio.end()) out["actions"] = *table; // Para PlayerActions.
    const auto table = studio.find("npcs");
    if (table != studio.end() && table->is_object() && !npcIds.empty()) {
        Json npcs = Json::object(), topics = Json::object(); // `assuntos`: as falas com título, para a tela de conversa.
        for (const auto& id : npcIds) {
            const auto source = table->find(id);
            if (source == table->end() || !source->is_object() || !source->contains("position")) continue;
            Json item = {{"position",source->at("position")}};
            for (const char* key : {"yaw","height","radius","voice_actor","pose","speed","push_yaw","push_force","marks"})
                if (source->contains(key)) item[key] = source->at(key);
            if (source->contains("name") && source->at("name").is_string())
                item["name"] = source->at("name");
            if (const auto motionIt = studio.find("motion"); motionIt != studio.end() && motionIt->is_object()) {
                const std::string model = source->contains("model") && source->at("model").is_string()
                    ? source->at("model").get<std::string>() : std::string{};
                const auto movIdOf = [&](const std::string& key) -> std::string {
                    if (key.empty()) return {};
                    const auto it = motionIt->find(key);
                    if (it == motionIt->end() || !it->is_object()) return {};
                    const auto m = it->find("movement");
                    return (m != it->end() && m->is_string()) ? m->get<std::string>() : std::string{};
                };
                std::string movId = movIdOf(id);
                if (movId.empty()) movId = movIdOf(model);
                if (!movId.empty()) {
                    const Json* mov = nullptr;
                    if (const auto bundled = motionIt->find("@" + movId); bundled != motionIt->end() && bundled->is_object())
                        mov = &*bundled;
                    else if (movements)
                        if (const auto ext = movements->find(movId); ext != movements->end() && ext->is_object())
                            mov = &*ext;
                    if (mov && mov->contains("states") && mov->at("states").is_array()) {
                        Json names = Json::array();
                        for (const auto& state : mov->at("states"))
                            if (state.is_object() && state.contains("name") && state.at("name").is_string())
                                names.push_back(state.at("name"));
                        if (!names.empty()) item["movimentos"] = std::move(names);
                    }
                }
            }
            Json falas = Json::array();
            const auto addLines = [&](const Json& lines, const std::string& category = {}) {
                if (!lines.is_array()) return;
                for (const auto& line : lines) {
                    if (!line.is_object() || !line.contains("text") || !line["text"].is_string()) continue;
                    Json entry = {{"text",line.at("text")}};
                    if (line.contains("id") && line["id"].is_string()) entry["id"] = line.at("id");
                    if (line.contains("title") && line["title"].is_string() &&
                        !line["title"].get_ref<const std::string&>().empty()) {
                        entry["title"] = line.at("title");
                        topics[id].push_back(entry);
                        Json& topic = topics[id].back();
                        topic["category"] = category;
                        if (line.contains("grants") && line["grants"].is_string()) topic["grants"] = line.at("grants");
                        if (line.contains("when") && line["when"].is_object()) topic["when"] = line.at("when");
                    }
                    falas.push_back(std::move(entry));
                }
            };
            if (source->contains("categories") && source->at("categories").is_array())
                for (const auto& category : source->at("categories"))
                    if (category.is_object() && category.contains("lines")) addLines(category.at("lines"),category.value("name",std::string()));
            if (source->contains("uncategorized")) addLines(source->at("uncategorized"));
            if (!falas.empty()) item["falas"] = std::move(falas);
            npcs[id] = std::move(item);
        }
        if (!npcs.empty()) out["npcs"] = std::move(npcs);
        if (!topics.empty()) out["assuntos"] = std::move(topics);
    }
    if (!placeIds.empty()) {
        Json places = Json::object();
        for (const auto& id : placeIds) {
            const auto entity = entities.find(id);
            if (entity == entities.end() || !entity->is_object() || !entity->contains("position")) continue;
            const auto kind = entity->contains("kind") && entity->at("kind").is_string()
                ? entity->at("kind").get<std::string>() : std::string{};
            if (kind != "asset" && kind != "object" && kind != "npc" && kind != "switch") continue;
            places[id] = entity->at("position");
        }
        if (!places.empty()) out["lugares"] = std::move(places);
    }
    return out;
}
}

Body Studio::Instance::place(vec3 p, float yaw, float scale, const Model& mesh) {
    float a = glm::radians(yaw), c = std::cos(a), s = std::sin(a);
    transform = {{p,scale},{c,-s,0,0}};
    auto local = (mesh.low+mesh.high)*(.5f*scale), half = (mesh.high-mesh.low)*(.5f*scale);
    auto center = p+vec3(c*local.x+s*local.z,local.y,c*local.z-s*local.x);
    bounds = {center,glm::abs(vec3(c,1,c))*half+glm::abs(vec3(s*half.z,0,s*half.x))};
    return volume(center,half,{c,-s});
}

std::shared_ptr<HeightGrid> Studio::decodeHeightGrid(const Json& meta, std::span<const std::byte> bytes, glm::vec2& spawn) {
    const auto fail = [](const std::string& why) { return std::runtime_error("Grade de terreno inválida: " + why); };
    const auto field = [&](const char* key) -> const Json& {
        const auto it = meta.find(key);
        if (it == meta.end()) throw fail(std::string("falta ") + key);
        return *it;
    };
    const auto& formatField = field("format");
    if (!formatField.is_number_integer() || (formatField.get<int64_t>() != 1 && formatField.get<int64_t>() != 3)) throw fail("formato desconhecido");
    const bool painted = formatField.get<int64_t>() == 3;
    const auto positive = [&](const char* key) -> uint32_t {
        const auto& v = field(key);
        if (!v.is_number_integer() || v.get<int64_t>() <= 0 || v.get<int64_t>() > std::numeric_limits<uint32_t>::max())
            throw fail(std::string(key) + " precisa ser inteiro positivo de 32 bits");
        return static_cast<uint32_t>(v.get<int64_t>());
    };
    const auto pairOf = [&](const char* key) -> glm::dvec2 {
        const auto& v = field(key);
        if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number())
            throw fail(std::string(key) + " precisa de dois números");
        const glm::dvec2 p{v[0].get<double>(), v[1].get<double>()};
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) throw fail(std::string(key) + " não finito");
        return p;
    };
    const auto& spacingField = field("spacing");
    if (!spacingField.is_number()) throw fail("spacing precisa ser número");
    const double spacing = spacingField.get<double>();
    if (!std::isfinite(spacing) || spacing <= 0) throw fail("spacing precisa ser positivo e finito");
    const auto& materialField = field("material");
    if (!materialField.is_string() || materialField.get_ref<const std::string&>().empty()) throw fail("material vazio");
    const uint32_t nx = positive("nx"), nz = positive("nz");
    const uint32_t region = positive("region");
    const glm::dvec2 origin = pairOf("origin");
    const double endX = origin.x + double(nx) * spacing;
    const double endZ = origin.y + double(nz) * spacing;
    const auto representable = [](double v) { return std::isfinite(v) && std::fabs(v) <= double(std::numeric_limits<float>::max()); };
    for (const double v : {origin.x, origin.y, endX, endZ}) if (!representable(v)) throw fail("extremos fora de float32");
    if (static_cast<float>(endX) <= static_cast<float>(origin.x) || static_cast<float>(endZ) <= static_cast<float>(origin.y))
        throw fail("grade sem extensão");
    const glm::dvec2 point = pairOf("spawn");
    if (point.x < origin.x || point.x > endX || point.y < origin.y || point.y > endZ) throw fail("spawn fora da grade");
    const size_t row = size_t(nx) + 1;
    const size_t stride = painted ? sizeof(float) + sizeof(HeightGrid::Paint) : sizeof(float);
    if (bytes.size() % stride != 0) throw fail(painted ? "amostras fora de múltiplo de 16 bytes" : "vértices fora de múltiplo de 4 bytes");
    const size_t values = bytes.size() / stride;
    if (values % row != 0 || values / row != size_t(nz) + 1) throw fail("quantidade de alturas diferente de (nx+1)*(nz+1)");
    std::vector<float> heights(values);
    std::memcpy(heights.data(), bytes.data(), values * sizeof(float));
    if constexpr (std::endian::native == std::endian::big)
        for (auto& h : heights) h = std::bit_cast<float>(std::byteswap(std::bit_cast<uint32_t>(h)));
    if (std::ranges::any_of(heights, [](float h) { return !std::isfinite(h); })) throw fail("altura não finita");
    std::vector<TerrainMaterial> palette;
    std::vector<HeightGrid::Paint> paint;
    if (painted) {
        palette = RegionPacket::decodePalette(field("palette"));
        if (palette.empty()) throw fail("palette vazia");
        paint.resize(values);
        std::memcpy(paint.data(), bytes.data() + values * sizeof(float), values * sizeof(HeightGrid::Paint));
        for (const auto& sample : paint) {
            unsigned total = 0;
            for (size_t k = 0; k < sample.ids.size(); ++k) {
                total += sample.weights[k];
                if (sample.weights[k] && sample.ids[k] >= palette.size()) throw fail("peso em material ausente");
            }
            if (total != 255) throw fail("pesos da amostra diferentes de 255");
        }
    }
    auto grid = std::make_shared<HeightGrid>(HeightGrid{origin, spacing, nx, nz, std::move(heights), materialField.get<std::string>(), std::move(palette), std::move(paint)});
    grid->region = region;
    if (!grid->reslot()) throw fail("região com mais de seis materiais");
    RegionPacket::decodeStrips(meta,grid->roads,grid->waters);
    spawn = glm::vec2(point);
    return grid;
}

std::vector<TerrainMaterial> RegionPacket::decodePalette(const Json& list) {
    const auto fail = [](const std::string& why) { return std::runtime_error("Grade de terreno inválida: " + why); };
    // Índices de um byte; 64 é o catálogo de scene/terrain_surface.py. Vazio tira a superfície do mundo.
    if (!list.is_array() || list.size() > 64) throw fail("palette precisa de até 64 materiais");
    std::vector<TerrainMaterial> palette;
    std::set<std::string> ids;
    for (const auto& entry : list) {
        if (!entry.is_object()) throw fail("material de palette inválido");
        const auto member = [&](const char* key) -> const Json& {
            const auto it = entry.find(key);
            if (it == entry.end()) throw fail(std::string("material sem ") + key);
            return *it;
        };
        const auto& idField = member("id");
        if (!idField.is_string() || idField.get_ref<const std::string&>().empty()) throw fail("id de material vazio");
        const auto& stepField = member("step");
        if (!stepField.is_string() || stepField.get_ref<const std::string&>().empty()) throw fail("step de material vazio");
        const auto coefficient = [&](const char* key, double limit) -> float {
            const auto& v = member(key);
            if (!v.is_number()) throw fail(std::string(key) + " precisa ser número");
            const double x = v.get<double>();
            if (!std::isfinite(x) || x < 0.0 || x > limit)
                throw fail(std::string(key) + (limit == 1.0 ? " fora de 0..1" : " fora de 0..2"));
            return static_cast<float>(x);
        };
        const std::string id = idField.get<std::string>();
        if (!ids.insert(id).second) throw fail("id de material repetido");
        const bool rolling = entry.contains("rolling_dry") || entry.contains("rolling_wet");
        TerrainMaterial material{id, stepField.get<std::string>(), coefficient("dry", 2.), coefficient("wet", 2.)};
        if (rolling) material.rolling = glm::vec2(coefficient("rolling_dry", 1.), coefficient("rolling_wet", 1.));
        palette.push_back(std::move(material));
    }
    return palette;
}

void RegionPacket::decodeStrips(const Json& meta, std::vector<HeightGrid::Strip>& roads,
                                std::vector<HeightGrid::Strip>& waters) {
    const auto fail = [](const std::string& why) { return std::runtime_error("Grade de terreno inválida: " + why); };
    // Faixas de via e água, opcionais: derivadas da mesma cota do perfil e validadas antes de publicar a grade.
    std::set<std::string> stripIds;
    const auto positiveNumber = [&](const Json& v, const std::string& what) -> double {
        if (!v.is_number()) throw fail(what + " precisa ser número");
        const double x = v.get<double>();
        if (!std::isfinite(x) || x <= 0.0) throw fail(what + " precisa ser positivo e finito");
        return x;
    };
    const auto strips = [&](const char* key, bool water) {
        std::vector<HeightGrid::Strip> out;
        const auto list = meta.find(key);
        if (list == meta.end()) return out;
        if (!list->is_array()) throw fail(std::string(key) + " precisa ser lista");
        for (const auto& entry : *list) {
            if (!entry.is_object()) throw fail(std::string(key) + " com item inválido");
            const auto member = [&](const char* name) -> const Json& {
                const auto it = entry.find(name);
                if (it == entry.end()) throw fail(std::string(key) + " sem " + name);
                return *it;
            };
            const auto& idField = member("id");
            if (!idField.is_string() || idField.get_ref<const std::string&>().empty()) throw fail(std::string(key) + " com id vazio");
            const std::string id = idField.get<std::string>();
            if (!stripIds.insert(id).second) throw fail("id de faixa repetido: " + id);
            const auto& pathField = member("path");
            if (!pathField.is_array() || pathField.size() < 2) throw fail(id + " precisa de pelo menos dois pontos");
            std::vector<glm::dvec2> path;
            for (const auto& p : pathField) {
                if (!p.is_array() || p.size() != 2 || !p[0].is_number() || !p[1].is_number()) throw fail(id + " com ponto XZ inválido");
                const glm::dvec2 q{p[0].get<double>(), p[1].get<double>()};
                if (!std::isfinite(q.x) || !std::isfinite(q.y)) throw fail(id + " com ponto não finito");
                if (!path.empty() && path.back() == q) throw fail(id + " com pontos consecutivos iguais");
                path.push_back(q);
            }
            const auto& levelsField = member("levels");
            if (!levelsField.is_array() || levelsField.size() != path.size()) throw fail(id + " levels precisa ter o comprimento de path");
            std::vector<double> levels;
            for (const auto& l : levelsField) {
                if (!l.is_number() || !std::isfinite(l.get<double>())) throw fail(id + " com cota não finita");
                levels.push_back(l.get<double>());
            }
            bool lake = false;
            double reach;
            if (water) {
                const auto& kindField = member("kind");
                if (!kindField.is_string()) throw fail(id + " kind precisa ser texto");
                const auto& kind = kindField.get_ref<const std::string&>();
                if (kind == "lake") lake = true;
                else if (kind != "river") throw fail(id + " kind precisa ser river ou lake");
                reach = positiveNumber(member("width"), id + " width") / 2.0;
            } else {
                reach = positiveNumber(member("reach"), id + " reach");
            }
            if (lake) {
                if (path.size() < 4 || path.front() != path.back()) throw fail(id + " lago precisa de contorno fechado");
                if (std::ranges::any_of(levels, [&](double l) { return l != levels.front(); })) throw fail(id + " lago com cota variável");
            }
            glm::dvec2 low = path.front(), high = path.front();
            for (const auto& q : path) {
                low.x = std::min(low.x, q.x);
                low.y = std::min(low.y, q.y);
                high.x = std::max(high.x, q.x);
                high.y = std::max(high.y, q.y);
            }
            if (!lake) {
                low -= glm::dvec2(reach);
                high += glm::dvec2(reach);
            }
            out.push_back(HeightGrid::Strip{id, std::move(path), std::move(levels), reach, lake, low, high});
        }
        return out;
    };
    roads = strips("roads", false);
    waters = strips("waters", true);
}

Housing RegionPacket::decodeHousing(const Json& meta, std::span<const std::byte> bytes, size_t sectors) {
    Housing out;
    out.doors = meta.at("doors").get<int>();
    out.tail = meta.value("tail",-1);
    for (const auto& item : meta.at("bodies")) {
        const auto v = item.get<std::array<float,8>>();
        out.bodies.push_back({{v[0],v[1]},{v[2],v[3]},{v[4],v[5]},v[6],v[7]});
    }
    out.latchLeft = meta.at("latch_left").get<std::vector<uint8_t>>();
    out.motion = meta.at("motion").get<std::vector<uint8_t>>();
    for (const auto& item : meta.at("zones")) {
        if (item.size() != 6) throw std::runtime_error("Casas inválidas: ambiente sem seis valores");
        auto& zone = out.zones.emplace_back();
        zone.low = {item[0].get<float>(),item[1].get<float>()};
        zone.high = {item[2].get<float>(),item[3].get<float>()};
        zone.floor = item[4].get<float>();
        const auto& name = item[5].get_ref<const std::string&>();
        if (name.size() >= sizeof(zone.name)) throw std::runtime_error("Casas inválidas: nome de ambiente longo");
        std::memcpy(zone.name,name.data(),name.size());
    }
    for (const auto& item : meta.at("slabs")) {
        const auto v = item.get<std::array<float,6>>();
        out.slabs.push_back({{v[0],v[1]},{v[2],v[3]},v[4],v[5]});
    }
    const auto rect = [](const Json& v) {
        return glm::vec4(v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>(),v.at(3).get<float>());
    };
    for (const auto& item : meta.at("flights")) out.flights.push_back({rect(item),item.at(4).get<float>()});
    if (const auto& stairs = meta.at("stairs"); !stairs.is_null()) out.stairs = rect(stairs);
    if (const auto& clues = meta.at("clues"); !clues.is_null()) {
        auto& points = out.clues.emplace();
        for (size_t i = 0; i < points.size(); ++i) points[i] = xyz(clues.at(i));
    }
    if (const auto pieces = meta.find("static"); pieces != meta.end())
        for (const auto& item : *pieces)
            out.pieces.push_back({item.at(0).get<int32_t>(),item.at(1).get<int32_t>(),item.at(2).get<uint32_t>()});
    if (meta.contains("grid")) {
        const auto [x,y,z] = meta.at("grid").get<std::array<uint32_t,3>>();
        out.grid = {x,y,z};
    }
    for (const auto& item : meta.at("volumes")) {
        const auto& x = item.at(0);
        out.volumes.push_back({{x.get<float>(),item.at(1).get<float>()},item.at(2).get<uint32_t>(),
                               item.at(3).get<uint32_t>(),item.at(4).get<uint32_t>()});
    }
    if (const auto fields = meta.find("fields"); fields != meta.end())
        for (const auto& item : *fields) {
            const auto at = item.at("offset").get<size_t>(), size = item.at("bytes").get<size_t>();
            if (at < sectors || at > bytes.size() || size > bytes.size()-at)
                throw std::runtime_error("Casas inválidas: texels de luz fora do bloco regional");
            out.fields.push_back({item.at("volume").get<uint32_t>(),
                                  {bytes.begin()+std::ptrdiff_t(at),bytes.begin()+std::ptrdiff_t(at+size)}});
        }
    return out;
}

// Gera os objetos dos grafos de runtime: a altura vem da grade do terreno, o pacote traz só o apoio de cada slot.
static void generate(Json& data, const HeightGrid& grid) {
    const Json& runtime = data.at("pcg_runtime");
    if (!runtime.is_object() || !runtime.contains("format") || runtime.at("format") != 1 ||
        !runtime.contains("graphs") || !runtime.at("graphs").is_object())
        throw std::runtime_error("Grafos de runtime incompatíveis com casa.vig");
    const Json& graphs = runtime.at("graphs");
    Json& entities = data.at("entities");
    Json& instances = data.at("studio").at("instances");
    const Json& names = data.at("names");
    size_t total = 0;
    for (const auto& [name, graph] : graphs.items()) {
        if (!graph.is_object() || !graph.contains("seed") || !graph.contains("slots") || !graph.at("slots").is_object())
            throw std::runtime_error("Grafo de runtime malformado: " + name);
        const auto& seed = graph.at("seed");
        if (!seed.is_number_unsigned() || seed.get<uint64_t>() > std::numeric_limits<uint32_t>::max())
            throw std::runtime_error("Semente de runtime inválida: " + name);
        for (const auto& [id, slot] : graph.at("slots").items()) {
            if (++total > 100000) throw std::runtime_error("Grafos de runtime excedem o limite de 100000 objetos");
            const std::string prefix = "pcg/";
            const auto end = id.find('/', prefix.size());
            if (id.rfind(prefix, 0) != 0 || end == std::string::npos || id.compare(end+1, name.size(), name) != 0 ||
                end+1+name.size() >= id.size() || id[end+1+name.size()] != '/')
                throw std::runtime_error("Identidade de runtime fora do grafo " + name + ": " + id);
            if (!slot.is_object()) throw std::runtime_error("Slot de runtime malformado: " + id);
            const std::string& resource = slot.at("resource").get_ref<const std::string&>();
            if (!names.contains(resource)) throw std::runtime_error("Recurso de runtime fora do pacote: " + resource);
            const auto xz = slot.at("xz").get<std::array<float,2>>();
            const auto normal = slot.at("normal").get<std::array<float,3>>();
            const float offset = slot.at("offset").get<float>();
            const float yaw = slot.at("yaw").get<float>();
            const float scale = slot.at("scale").get<float>();
            if (!std::isfinite(xz[0]) || !std::isfinite(xz[1]) || !std::isfinite(offset) || !std::isfinite(yaw) ||
                !std::isfinite(normal[0]) || !std::isfinite(normal[1]) || !std::isfinite(normal[2]) ||
                !(std::isfinite(scale) && scale > 0.f))
                throw std::runtime_error("Valor de runtime não finito ou escala inválida: " + id);
            if (!slot.at("solid").is_boolean()) throw std::runtime_error("Colisão de runtime não booleana: " + id);
            if (entities.contains(id) || instances.contains(id))
                throw std::runtime_error("Objeto de runtime colide com o bairro: " + id);
            const auto ground = grid.sample(glm::dvec2(xz[0],xz[1]));
            if (!ground) throw std::runtime_error("Objeto de runtime fora da grade de terreno: " + id);
            const float y = ground->height + offset;
            Json entry{{"resource",resource},{"position",Json::array({xz[0],y,xz[1]})},{"yaw",yaw},{"scale",scale},
                {"solid",slot.at("solid").get<bool>()},{"normal",Json::array({normal[0],normal[1],normal[2]})},
                {"kind","asset"},{"name",id},{"sound",0}};
            if (const auto trunk = slot.find("trunk"); trunk != slot.end()) entry["trunk"] = *trunk;
            entities[id] = entry;
            instances[id] = entry;
        }
    }
}

void Studio::load(Room& room, std::span<Batch> batches, Sectors& sectors, const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    auto block = [&](auto& dest) {
        uint32_t size;
        if (!file.read(reinterpret_cast<char*>(&size),4) || file.tellg()+std::streamoff(size) > bytes)
            throw std::runtime_error("Pacote casa.studio inválido. Execute ./engine/run project build");
        dest.resize(size);
        if (!file.read(reinterpret_cast<char*>(dest.data()),size)) throw std::runtime_error("Falha lendo casa.studio");
    };
    std::string metadata;
    block(metadata);
    block(payload);
    Json data = Json::parse(metadata);
    baseBodies = room.bodies.size();
    if (const auto region = data.find("regional"); region != data.end()) {
        std::vector<std::byte> bytes;
        const auto start = uint64_t(file.tellg()) + sizeof(uint32_t);
        block(bytes);
        RegionPacket packet(*region,bytes);
        const auto& delta = packet.delta;
        size_t used = delta.sectors.size();
        if (packet.housing) for (const auto& field : packet.housing->fields) used += field.texels.size();
        if (!delta.textures.empty()) {
            // As texturas fecham o bloco, alinhadas em 16; ficam no arquivo até a cena pedi-las.
            const auto at = size_t(delta.textures.data()-bytes.data());
            if (at % 16 || at < used || at-used >= 16)
                throw std::runtime_error("Texturas regionais fora do lugar em casa.studio");
            used = at+delta.textures.size();
            std::ifstream pages(path,std::ios::binary);
            textures = std::make_shared<AtlasSource>(std::move(pages),start+at,delta.textures.size());
        }
        if (used != bytes.size() || !delta.heights.empty())
            throw std::runtime_error("Diretório regional inválido em casa.studio");
        sectors.apply(delta.sectors,delta.removed);
        applyRoom(room,baseBodies,delta);
        if (delta.housing) {
            this->grid = packet.housing->grid;
            volumes = std::move(packet.housing->volumes);
            fields = std::move(packet.housing->fields);
        }
    }
    std::shared_ptr<const HeightGrid> grid;
    glm::vec2 spawn{};
    if (const auto meta = data.find("height_grid"); meta != data.end()) {
        std::vector<std::byte> gridBytes;
        const auto offset = std::streamoff(file.tellg()) + std::streamoff(sizeof(uint32_t));
        block(gridBytes);
        if (file.tellg() != bytes) throw std::runtime_error("Pacote casa.studio com bytes após a grade de terreno");
        auto decoded = decodeHeightGrid(*meta, gridBytes, spawn);
        auto source = std::make_shared<HeightGrid::FileSource>();
        source->file = std::move(file);
        source->heightOffset = offset;
        decoded->fileSource = std::move(source);
        decoded->heights = {};
        grid = std::move(decoded);
    }
    if (data.contains("pcg_runtime")) {
        if (!grid) throw std::runtime_error("Grafos de runtime exigem grade de terreno em casa.studio");
        generate(data,*grid);
    }
    update(room,batches,data);
    room.heightGrid = std::move(grid);
    room.terrainSpawn = spawn;
}

void Studio::update(Room& room, std::span<Batch> batches, const Json& data) {
    static_assert(sizeof(Model) == 32 && sizeof(Transform) == 32);
    fleet.clear();
    room.city.reset();
    if (!payload.empty()) {
        uint32_t header[4];
        if (payload.size() < sizeof(header)) throw std::runtime_error("Pacote de modelos truncado");
        std::memcpy(header,payload.data(),sizeof(header));
        auto [count,vertices,indices,layers] = header;
        offset = sizeof(header)+count*sizeof(Model);
        vertexBytes = vertices*sizeof(Vertex);
        meshBytes = vertexBytes+indices*sizeof(uint32_t);
        materials = layers;
        if (layers > materialLimit || payload.size() != offset+meshBytes+2*layers*tileBytes ||
            (count && (!vertices || !indices || !layers))) throw std::runtime_error("Pacote de modelos incompatível");
        models.resize(count);
        if (count) std::memcpy(models.data(),payload.data()+sizeof(header),count*sizeof(Model));
        for (auto& m : models)
            if (m.first > indices || m.count > indices-m.first) throw std::runtime_error("Índices de modelo inválidos");
    }
    changed = true;
    instances.clear();
    room.devices.clear();
    if (auto it = data.find("devices"); it != data.end())
        for (const auto& entry : *it)
            room.devices.push_back({entry.at("id").get<std::string>(),
                deviceKind(entry.at("kind").get_ref<const std::string&>()),
                xyz(entry.at("position")),entry.at("yaw").get<float>(),xyz(entry.at("scale"))});
    room.bodies.resize(baseBodies);
    // As portas, pistas e transformações usam índices estáveis, inclusive após Ctrl+Z.
    room.removed.assign(baseBodies,0);
    for (auto& batch : batches) batch.flags &= ~Batch::Removed;
    for (const auto& range : data.at("removed")) {
        auto [first,count,body,bodies] = range.get<std::array<uint32_t,4>>();
        if (first > batches.size() || count > batches.size()-first ||
            body > baseBodies || bodies > baseBodies-body)
            throw std::runtime_error("Intervalo de modelo removido incompatível com casa.vig");
        for (auto& batch : batches.subspan(first,count)) batch.flags |= Batch::Removed;
        std::fill_n(room.removed.begin()+body,bodies,1);
    }
    room.triggers.clear();
    room.things.clear();
    static uint32_t updates = 0; // Um só para todas as casas: a que é aberta de novo também tem outro número.
    room.revision = ++updates;
    room.grips.clear();
    room.lights.clear();
    room.lightRadii.clear();
    room.lightBounce.clear();
    room.lightColors.clear();
    room.lightCones.clear();
    room.lightIds.clear();
    room.lightPublic.clear();
    room.mainLight = -1;
    room.controlled.reset();
    room.bakedLamps.clear();
    if (!data.contains("lamps")) throw std::runtime_error("Pacote anterior à luz reativa. Execute ./engine/run build "
        "ou, em outra ocorrência, ./engine/run works occurrence prepare <id>");
    for (const auto& lamp : data.at("lamps")) {
        const auto [x,y,z,power,radius] = lamp.get<std::array<float,5>>();
        room.bakedLamps.push_back({{x,y,z},power,radius});
    }
    if (!data.contains("sound")) throw std::runtime_error("Pacote anterior ao som reativo. Execute ./engine/run build "
        "ou, em outra ocorrência, ./engine/run works occurrence prepare <id>");
    const auto& sound = data.at("sound");
    const auto materialsOf = [&](const char* key, size_t count) {
        auto list = sound.at(key).get<std::vector<uint8_t>>();
        if (list.size() != count || std::ranges::any_of(list,[](uint8_t m) { return m >= std::size(soundMaterials); }))
            throw std::runtime_error(std::string("Materiais do som incompatíveis com casa.vig: ")+key);
        return list;
    };
    room.layerSounds = materialsOf("layers",data.at("layers").size());
    room.soundMaterials = materialsOf("bodies",baseBodies);
    room.floorMaterials = materialsOf("floors",room.zones.size());
    room.panes.clear();
    for (const auto& pane : sound.at("panes")) {
        const auto v = pane.get<std::array<float,8>>();
        room.panes.push_back({{v[0],v[1]},{v[2],v[3]},{v[4],v[5]},v[6],v[7]});
    }
    room.mirrors.clear();
    if (const auto mirrors = data.find("mirrors"); mirrors != data.end())
        for (const auto& m : *mirrors)
            room.mirrors.push_back({xyz(m.at("center")),xyz(m.at("normal")),xyz(m.at("side")),xyz(m.at("up"))});
    room.sounds.clear();
    room.slicks.clear();
    room.floorSlips.clear();
    room.damp = 1;
    if (const auto slips = data.find("slips"); slips != data.end()) {
        room.floorSlips = slips->get<std::vector<float>>();
        if (room.floorSlips.size() != room.zones.size()) throw std::runtime_error("Escorregamento dos cômodos incompatível com casa.vig");
    }
    room.paving.clear();
    if (const auto pavement = data.find("pavement"); pavement != data.end()) {
        for (const auto& piece : *pavement) {
            if (piece.size() != 7) throw std::runtime_error("Calçamento malformado: cada trecho tem sete valores");
            const auto v = piece.get<std::array<float,7>>();
            if (!(v[2] > 0.f && v[3] > 0.f)) throw std::runtime_error("Calçamento malformado: meio-tamanho nulo");
            room.paving.push_back({{v[0],v[1]},{v[2],v[3]},{v[4],v[5]},v[6] < 0.f});
        }
    }
    room.npcs.clear();
    room.npcMarks.clear();
    room.blueprints.reset();
    room.profiles.reset();
    room.players.clear();
    room.treatments.reset();
    const auto& d = data.at("studio");
    const auto movIt = data.find("movements");
    const Json* movements = (movIt != data.end() && movIt->is_object()) ? &*movIt : nullptr;
    if (const auto profiles = d.find("motion"); profiles != d.end() && !profiles->empty()) {
        Json merged = *profiles;
        if (movements) {
            for (const auto& [mid, def] : movements->items()) {
                const std::string key = "@" + mid;
                if (!merged.contains(key)) merged[key] = def;
            }
        }
        room.profiles = std::make_shared<const Json>(std::move(merged));
    }
    if (const auto players = d.find("players"); players != d.end() && !players->empty())
        room.players = playablesOf(*players);
    room.items = itemsOf(d.value("items",Json::object()));
    if (const auto treatments = d.find("treatments"); treatments != d.end())
        room.treatments = std::make_shared<const Json>(*treatments);
    const auto& entities = data.at("entities");
    const auto seats = data.find("seats"); // Ponto de assento de quem fica sentado num móvel perto dele.
    if (const auto npcs = d.find("npcs"); npcs != d.end()) {
        // As listas de marcas não podem realocar: cada PlacedActor guarda um ponteiro para a sua.
        std::size_t placed = 0;
        for (const auto& [id,npc] : npcs->items())
            if (entities.contains(id) && !npc.value("model",std::string{}).empty()) ++placed;
        room.npcMarks.reserve(placed);
        for (const auto& [id,npc] : npcs->items()) {
            if (!entities.contains(id) || npc.value("model",std::string{}).empty()) continue;
            room.npcMarks.push_back(npc.contains("marks") ? marksOf(npc.at("marks")) : MarkList{});
            room.npcs.push_back(standing(id,npc,room.npcMarks.back()));
            room.npcs.back().concealed = entities.at(id).value("concealed",false);
            if (seats != data.end() && seats->contains(id)) {
                const auto s = seats->at(id).get<std::array<float,4>>();
                room.npcs.back().seat = Perch{glm::vec3{s[0],s[1],s[2]}, glm::radians(s[3])};
            }
        }
    }
    const auto& root = data.at("root").get_ref<const std::string&>();
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") != "light") continue;
        if (room.lights.size() >= maxLights) throw std::runtime_error("Limite de luzes excedido");
        if (id.starts_with(root) && std::string_view(id).substr(root.size()) == "/light/abajur")
            room.mainLight = int(room.lights.size());
        room.lightIds.push_back(id);
        room.lightPublic.push_back(item.value("public",false));
        room.lights.emplace_back(xyz(item.at("position")),item.at("power").get<float>());
        room.lightRadii.push_back(.22f);
        room.lightBounce.push_back(1);
        room.lightColors.emplace_back(tungsten,7.f);
        room.lightCones.emplace_back(0,-1,0,-2);
        Finishes::lamp(room,room.lights.size()-1,item);
    }
    room.roaming = int(room.lights.size());
    Machine machine;
    if (data.value("playable",true)) {
        auto scoped = blueprints(d,entities,movements);
        machine = Machine(scoped,room.lightIds);
        room.controlled = machine.controlled();
        if (!scoped.at("bindings").empty() || scoped.contains("npcs"))
            room.blueprints = std::make_shared<const Json>(std::move(scoped));
    } else for (const auto& [id,binding] : d.at("bindings").items()) {
        // Rascunho em edição pode ter grafo incompleto: basta saber quais luzes algum objeto comanda.
        const auto refs = binding.find("refs");
        if (!entities.contains(id) || refs == binding.end() || !refs->is_object()) continue;
        for (const auto& ref : *refs)
            for (size_t i = 0; i < room.lightIds.size(); ++i)
                if (ref == room.lightIds[i]) room.controlled.set(i);
    }
    // Os faróis entram depois da máquina: ela só enxerga as luzes das entidades.
    if (const auto cityData = data.find("city"); cityData != data.end()) {
        const auto city = std::make_shared<const City>(cityOf(*cityData));
        for (const uint32_t model : city->slots) {
            if (model >= models.size()) throw std::runtime_error("Peça móvel fora do pacote de modelos");
            fleet.push_back({model});
        }
        for (size_t vehicle = 0; vehicle < city->vehicles.size(); ++vehicle) {
            if (room.lights.size() >= maxLights) throw std::runtime_error("Limite de luzes excedido");
            room.lightIds.push_back("city/farol-" + std::to_string(vehicle));
            room.lightPublic.push_back(1);
            room.lights.emplace_back(0.f,0.f,0.f,0.f);
            room.lightRadii.push_back(.1f);
            room.lightBounce.push_back(0);
            room.lightColors.emplace_back(1.f,.86f,.62f,18.f);
            room.lightCones.emplace_back(0.f,0.f,1.f,std::cos(glm::radians(34.f)));
        }
        room.city = city;
    }
    room.drive.reset();
    room.vehicleLights = -1;
    if (const auto profile = data.find("vehicle_profile"); profile != data.end() && !profile->empty()) {
        room.drive = parseVehicleProfile(*profile);
        if (room.lights.size()+room.drive->headlights.size() > maxLights) throw std::runtime_error("Limite de luzes excedido");
        room.vehicleLights = int(room.lights.size());
        for (size_t i = 0; i < room.drive->headlights.size(); ++i) {
            room.lightIds.push_back("veiculo/farol-" + std::to_string(i));
            room.lightPublic.push_back(1);
            room.lights.emplace_back(0.f,0.f,0.f,0.f);
            room.lightRadii.push_back(.1f);
            room.lightBounce.push_back(0);
            room.lightColors.emplace_back(1.f,.86f,.62f,30.f);
            room.lightCones.emplace_back(1.f,0.f,0.f,std::cos(glm::radians(30.f)));
        }
    }
    // A porta `i` da lista é o corpo `i`. Sem a lista não se sabe qual é qual, e nenhuma entra.
    std::map<std::string_view,int> doors;
    if (const auto list = data.find("doors"); list != data.end()) {
        if (int(list->size()) != room.doors)
            throw std::runtime_error("A planta tem " + std::to_string(list->size()) + " portas e o pacote, " + std::to_string(room.doors) +
                ". Execute ./engine/run build ou, em outra ocorrência, ./engine/run works occurrence prepare <id>");
        for (const auto& id : *list) doors.emplace(id.get_ref<const std::string&>(),int(doors.size()));
    }
    for (const auto& [id,item] : entities.items()) {
        const auto& kind = item.at("kind").get_ref<const std::string&>();
        const auto door = kind == "door" ? doors.find(id) : doors.end();
        if (kind == "door" && door == doors.end()) continue;
        auto& thing = room.things.emplace_back();
        thing.id = id;
        if (kind == "regra") {
            thing.kind = Target::Kind::Rule;
            thing.name = item.at("name").get<std::string>();
            continue;
        }
        const vec3 p = xyz(item.at("position"));
        thing.at = p;
        if (kind == "door") {
            thing.kind = Target::Kind::Door;
            thing.name = "porta";
            thing.body = door->second;
            thing.bodies = 1;
            const auto& leaf = room.bodies[door->second].center;
            thing.at = {leaf.x,p.y,leaf.y};
            continue;
        }
        if (kind == "light") {
            thing.kind = Target::Kind::Light;
            thing.name = "luz";
            continue;
        }
        thing.kind = kind == "npc" ? Target::Kind::Npc : Target::Kind::Object;
        thing.name = kind == "switch" ? "interruptor" : item.value("name",std::string{});
        if (kind == "sound") {
            if (room.sounds.size() >= Room::maxSounds) throw std::runtime_error("Limite de sons excedido");
            room.sounds.push_back({item.at("clip").get<std::string>(),p,item.at("volume").get<float>(),item.at("range").get<float>(),
                                   item.value("pause",0.f)});
            continue;
        }
        thing.yaw = item.value("yaw",0.f);
        thing.scale = item.value("scale",1.f);
        const bool bound = machine.playable(id);
        int body = -1;
        std::optional<vec3> grip;
        if (item.value("placed",false) || d.at("instances").contains(id)) {
            auto model = data.at("names").at(item.at("resource").get_ref<const std::string&>()).get<uint32_t>();
            auto& instance = instances.emplace_back(id,model);
            instance.hidden = instance.concealed = item.value("concealed",false);
            if (const auto cards = data.find("impostors"); cards != data.end()) {
                if (!cards->is_object()) throw std::runtime_error("Tabela de impostores inválida");
                if (const auto card = cards->find(id); card != cards->end()) {
                    instance.card = card->at(0).get<uint32_t>();
                    instance.cardStart = card->at(1).get<float>();
                    if (!card->is_array() || card->size() != 2 || !card->at(0).is_number_unsigned() ||
                        instance.card <= model || instance.card >= models.size() || models[instance.card].count != 6 ||
                        !(instance.cardStart >= 1 && instance.cardStart <= 100000))
                        throw std::runtime_error("Impostor inválido: " + id);
                }
            }
            thing.placed = true;
            thing.box = instance.place(p,thing.yaw,thing.scale,models.at(model));
            if (const auto mark = item.find("grip"); mark != item.end()) {
                grip = gripAt(p,thing.yaw,thing.scale,xyz(*mark));
                room.grips[id] = *grip;
            }
            if (item.at("solid")) {
                thing.body = int(room.bodies.size());
                thing.bodies = 1;
                Body body = *thing.box;
                instance.core = item.value("trunk",1e6f); // Sem raio próprio, a caixa inteira barra a câmera.
                // A copa fica acima de quem passa: só o tronco barra.
                if (const auto trunk = item.find("trunk"); trunk != item.end()) {
                    const float radius = trunk->get<float>()*thing.scale;
                    if (!(std::isfinite(radius) && radius > 0)) throw std::runtime_error("Raio de tronco inválido: " + id);
                    body.center = {p.x,p.z};
                    body.half = {radius,radius};
                }
                room.bodies.push_back(body);
                room.soundMaterials.push_back(item.at("sound").get<uint8_t>());
            }
        } else if (kind == "switch") {
            thing.box = volume(p,glm::max(xyz(item.at("half")),vec3(.065f)));
            grip = p;
        } else if (kind == "npc") {
            const float height = item.value("height",1.7f), radius = item.value("radius",.25f);
            const float angle = glm::radians(thing.yaw);
            thing.box = volume({p.x,p.y+height*.5f,p.z},{radius,height*.5f,radius},{std::cos(angle),-std::sin(angle)});
        } else {
            if (const auto own = item.find("bodies"); own != item.end()) {
                const auto [first,count] = own->get<std::array<uint32_t,2>>();
                if (first > baseBodies || count > baseBodies-first)
                    throw std::runtime_error("Colisores de " + id + " incompatíveis com casa.vig");
                thing.body = int(first);
                thing.bodies = int(count);
            }
            const auto role = item.find("role");
            if (role != item.end() && role->is_string()) body = room.byRole(role->get_ref<const std::string&>());
            if (body >= 0) {
                thing.body = body;
                thing.bodies = 1;
            }
            if (bound || item.contains("center")) {
                const vec3 center = xyz(item.at("center")), half = xyz(item.at("half"));
                Instance local{};
                thing.box = local.place(p,thing.yaw,thing.scale,{0,0,center-half,center+half});
                if (bound && kind == "asset" && !item.contains("grip"))
                    grip = lampGrip(room.lights,room.lightIds,d.at("bindings").at(id),*thing.box);
            } else if (thing.body >= 0 && thing.body == room.floorLayer()) thing.box = room.bodies[thing.body];
        }
        if (bound) room.triggers.push_back({*thing.box,body,id,grip,kind == "switch"});
        if (thing.body >= 0 && thing.body != room.floorLayer()) thing.box.reset();
    }
    if (const auto rests = data.find("rests"); rests != data.end())
        for (const auto& [id,rest] : rests->items())
            if (const auto* owner = room.thing(id))
                room.things[size_t(owner-room.things.data())].rest =
                    Thing::Rest{{rest[0].get<float>(),rest[1].get<float>(),rest[2].get<float>()},
                                glm::radians(rest[3].get<float>()),rest[4].get<bool>()};
    if (const auto list = data.find("devices"); list != data.end())
        for (const auto& entry : *list)
            if (const auto* owner = room.thing(entry.at("id").get_ref<const std::string&>()))
                room.things[size_t(owner-room.things.data())].device = entry.at("kind").get<std::string>();
    room.removed.resize(room.bodies.size());
    room.reindex();
    distances = {};
    room.hour.reset();
    room.precipitation.reset();
    if (auto it = d.find("finishes"); it != d.end()) {
        Finishes::apply(finish,room,*it,data.at("layers"),root);
        distances = Finishes::distances(*it,root);
    } else finish = FinishData{};
    // O preparo já entrega cada cômodo pelo nome que a zona tem neste pacote.
    ambients.assign(room.zones.size(),{});
    if (const auto it = data.find("ambients"); it != data.end())
        for (size_t i = 0; i < room.zones.size(); ++i)
            if (const auto item = it->find(room.zones[i].name); item != it->end())
                ambients[i] = {item->value("fog",1.f),item->value("low",0.f),item->value("reverb",1.f),
                               item->value("blur",1.f),item->value("window",1.f)};
    exterior = {};
    echo = 1;
    if (const auto it = data.find("exterior"); it != data.end() && it->is_object()) {
        exterior.view = std::clamp(it->value("view",exterior.view),40.f,600.f);
        exterior.detail = std::clamp(it->value("detail",exterior.detail),.25f,4.f);
        exterior.small = std::clamp(it->value("small",exterior.small),0.f,180.f);
        if (const auto budget = it->find("budget"); budget != it->end()) {
            const double mib = budget->is_number() ? budget->get<double>() : 0.;
            if (!(mib >= 64 && mib <= 1024 && std::trunc(mib) == mib))
                throw std::runtime_error("exterior · exterior.budget: orçamento inválido. Use um número inteiro de 64 a 1024 MiB");
            exterior.budget = uint32_t(mib);
        }
        echo = it->value("echo",1.f);
        if (const auto atmosphere = it->find("atmosphere"); atmosphere != it->end())
            Finishes::climate(finish,room,*atmosphere);
    }
    room.start.reset();
    if (const auto start = data.find("start"); start != data.end()) {
        const auto& feet = start->at("position");
        const float turn = glm::radians(start->at("yaw").get<float>());
        room.start = Room::Start{{feet[0].get<float>(),feet[1].get<float>()+playerStandingEye,feet[2].get<float>()},
                                 {std::sin(turn),0,std::cos(turn)}};
    }
    room.vehicle.clear();
    if (const auto parts = data.find("vehicle"); parts != data.end()) {
        if (parts->size() > maxRig) throw std::runtime_error("Veículo com peças articuladas demais");
        constexpr std::array<std::string_view,12> kinds{"porta_motorista","porta_passageiro","tampa","volante",
            "roda_direcao","roda","ponteiro_velocidade","ponteiro_rotacao","limpador",
            "farol","freio","re"};
        for (const auto& item : *parts) {
            const auto kind = std::ranges::find(kinds,std::string_view(item.at("tipo").get_ref<const std::string&>()));
            if (kind == kinds.end()) throw std::runtime_error("Tipo de peça de veículo desconhecido");
            room.vehicle.push_back({item.at("no").get<std::string>(),VehiclePart::Kind(kind-kinds.begin()),
                                    xyz(item.at("pivo")),glm::normalize(xyz(item.at("eixo"))),item.at("angulo").get<float>()});
        }
    }
    // As criaturas já vêm nas coordenadas deste pacote; sem nenhuma, o pacote não traz a chave.
    room.creatures.reset();
    if (data.contains("creatures"))
        room.creatures = std::make_shared<const Json>(Json{
            {"creatures", data.at("creatures")},
            {"species", data.at("species")},
        });
}
}
