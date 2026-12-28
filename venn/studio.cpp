#include "studio.hpp"
#include "acoustics.hpp"
#include "blueprint.hpp"
#include "city.hpp"
#include "../scene/vertex.hpp"
#include <cstring>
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
        for (const auto& [id,rule] : table->items()) if (bindings.contains(id)) rules[id] = {{"auto",rule.at("auto")}};
    // Uma regra escolhe a pessoa durante a partida: qualquer uma pode ter de andar, falar ou cair.
    if (const auto table = studio.find("npcs"); !rules.empty() && table != studio.end())
        for (const auto& [id,npc] : table->items()) if (entities.contains(id)) npcIds.insert(id);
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

void Studio::load(Room& room, std::span<Batch> batches, const std::filesystem::path& path) {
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
    baseBodies = room.bodies.size();
    update(room,batches,Json::parse(metadata));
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
        if (layers > 128 || payload.size() != offset+meshBytes+2*layers*tileBytes ||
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
        if (!scoped.at("bindings").empty()) room.blueprints = std::make_shared<const Json>(std::move(scoped));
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
            room.sounds.push_back({item.at("clip").get<std::string>(),p,item.at("volume").get<float>(),item.at("range").get<float>()});
            continue;
        }
        thing.yaw = item.value("yaw",0.f);
        thing.scale = item.value("scale",1.f);
        const bool bound = machine.playable(id);
        int body = -1;
        std::optional<vec3> grip;
        if (d.at("instances").contains(id)) {
            auto model = data.at("names").at(item.at("resource").get_ref<const std::string&>()).get<uint32_t>();
            auto& instance = instances.emplace_back(id,model);
            thing.placed = true;
            thing.box = instance.place(p,thing.yaw,thing.scale,models.at(model));
            if (const auto mark = item.find("grip"); mark != item.end()) {
                grip = gripAt(p,thing.yaw,thing.scale,xyz(*mark));
                room.grips[id] = *grip;
            }
            if (item.at("solid")) {
                thing.body = int(room.bodies.size());
                thing.bodies = 1;
                room.bodies.push_back(*thing.box);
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
            if (role != item.end() && *role == "table") body = room.table();
            if (role != item.end() && *role == "chair") body = room.chair();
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
            } else if (thing.body == room.rug()) thing.box = room.bodies[room.rug()];
        }
        if (bound) room.triggers.push_back({*thing.box,body,id,grip});
        if (thing.body >= 0 && thing.body != room.rug()) thing.box.reset();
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
    if (const auto it = data.find("exterior"); it != data.end() && it->is_object()) {
        exterior.view = std::clamp(it->value("view",exterior.view),40.f,600.f);
        exterior.detail = std::clamp(it->value("detail",exterior.detail),.25f,4.f);
        exterior.budget = uint32_t(std::clamp(it->value("budget",int(exterior.budget)),32,1024));
    }
    room.start.reset();
    if (const auto start = data.find("start"); start != data.end()) {
        const auto& feet = start->at("position");
        const float turn = glm::radians(start->at("yaw").get<float>());
        room.start = Room::Start{{feet[0].get<float>(),feet[1].get<float>()+Exploration::standing,feet[2].get<float>()},
                                 {std::sin(turn),0,std::cos(turn)}};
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
