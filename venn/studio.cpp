#include "studio.hpp"
#include "acoustics.hpp"
#include "blueprint.hpp"
#include "../scene/vertex.hpp"
#include <cstring>
#include <fstream>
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
PlacedActor standing(const std::string& id, const Json& npc, const MarkList& marks) {
    const float yaw = glm::radians(npc.value("yaw",0.f));
    const auto motion = residentMotion(npc.value("pose",std::string{})).value_or(ResidentMotion::Auto);
    const glm::vec3 push = motion == ResidentMotion::Fall ? pushOf(yaw, npc) : glm::vec3{};
    return {id,npc.at("model"),xyz(npc.at("position")),yaw,false,0,motion,-1.f,Posture::Normal,faceOf(npc),marks,push};
}

// O editor envia a autoria do bairro inteiro; a máquina recebe só os objetos desta casa.
Json blueprints(const Json& studio, const Json& entities) {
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
            if (name == "npc") npcIds.insert(ref.get<std::string>());
            else if (name == "lugar") placeIds.insert(ref.get<std::string>());
        }
    }
    Json out = {{"graphs",std::move(graphs)},{"bindings",std::move(bindings)}};
    const auto table = studio.find("npcs");
    if (table != studio.end() && table->is_object() && !npcIds.empty()) {
        Json npcs = Json::object();
        for (const auto& id : npcIds) {
            const auto source = table->find(id);
            if (source == table->end() || !source->is_object() || !source->contains("position")) continue;
            Json item = {{"position",source->at("position")}};
            for (const char* key : {"yaw","height","radius","voice_actor","pose","speed","push_yaw","push_force","marks"})
                if (source->contains(key)) item[key] = source->at(key);
            Json falas = Json::array();
            const auto addLines = [&](const Json& lines) {
                if (!lines.is_array()) return;
                for (const auto& line : lines) {
                    if (!line.is_object() || !line.contains("text") || !line["text"].is_string()) continue;
                    Json entry = {{"text",line.at("text")}};
                    if (line.contains("id") && line["id"].is_string()) entry["id"] = line.at("id");
                    if (line.contains("title") && line["title"].is_string() &&
                        !line["title"].get_ref<const std::string&>().empty()) entry["title"] = line.at("title");
                    falas.push_back(std::move(entry));
                }
            };
            if (source->contains("categories") && source->at("categories").is_array())
                for (const auto& category : source->at("categories"))
                    if (category.is_object() && category.contains("lines")) addLines(category.at("lines"));
            if (source->contains("uncategorized")) addLines(source->at("uncategorized"));
            if (!falas.empty()) item["falas"] = std::move(falas);
            npcs[id] = std::move(item);
        }
        if (!npcs.empty()) out["npcs"] = std::move(npcs);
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
            throw std::runtime_error("Pacote casa.studio inválido. Execute ./engine/run build");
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
    room.sounds.clear();
    room.slicks.clear();
    room.floorSlips.clear();
    room.damp = 1;
    if (const auto slips = data.find("slips"); slips != data.end()) {
        room.floorSlips = slips->get<std::vector<float>>();
        if (room.floorSlips.size() != room.zones.size()) throw std::runtime_error("Escorregamento dos cômodos incompatível com casa.vig");
    }
    room.npcs.clear();
    room.npcMarks.clear();
    room.blueprints.reset();
    room.profiles.reset();
    const auto& d = data.at("studio");
    if (const auto profiles = d.find("motion"); profiles != d.end() && !profiles->empty())
        room.profiles = std::make_shared<const Json>(*profiles);
    const auto& entities = data.at("entities");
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
    Machine machine;
    if (data.value("playable",true)) {
        auto scoped = blueprints(d,entities);
        machine = Machine(scoped,room.lightIds);
        room.controlled = machine.controlled();
        if (!machine.empty()) room.blueprints = std::make_shared<const Json>(std::move(scoped));
    } else for (const auto& [id,binding] : d.at("bindings").items()) {
        // Rascunho em edição pode ter grafo incompleto: basta saber quais luzes algum objeto comanda.
        const auto refs = binding.find("refs");
        if (!entities.contains(id) || refs == binding.end() || !refs->is_object()) continue;
        for (const auto& ref : *refs)
            for (size_t i = 0; i < room.lightIds.size(); ++i)
                if (ref == room.lightIds[i]) room.controlled.set(i);
    }
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") == "light") continue;
        vec3 p = xyz(item.at("position"));
        if (item.at("kind") == "sound") {
            if (room.sounds.size() >= Room::maxSounds) throw std::runtime_error("Limite de sons excedido");
            room.sounds.push_back({item.at("clip").get<std::string>(),p,item.at("volume").get<float>(),item.at("range").get<float>()});
            continue;
        }
        const auto instance = machine.find(id);
        const bool bound = machine.playable(instance);
        Body box{};
        int body = -1;
        if (d.at("instances").contains(id)) {
            auto model = data.at("names").at(item.at("resource").get_ref<const std::string&>()).get<uint32_t>();
            auto& instance = instances.emplace_back(id,model);
            box = instance.place(p,item.at("yaw"),item.at("scale"),models.at(model));
            if (item.at("solid")) {
                room.bodies.push_back(box);
                room.soundMaterials.push_back(item.at("sound").get<uint8_t>());
            }
        } else if (bound) {
            if (item.at("kind") == "switch") {
                box = volume(p,glm::max(xyz(item.at("half")),vec3(.065f)));
            } else if (item.at("kind") == "npc") {
                const float height = item.value("height",1.7f), radius = item.value("radius",.25f);
                const float angle = glm::radians(item.value("yaw",0.f));
                box = volume({p.x,p.y+height*.5f,p.z},{radius,height*.5f,radius},
                             {std::cos(angle),-std::sin(angle)});
            } else {
                vec3 center = xyz(item.at("center")), half = xyz(item.at("half"));
                Instance local{};
                box = local.place(p,item.at("yaw"),item.at("scale"),{0,0,center-half,center+half});
                if (item.at("role") == "table") body = room.table();
                if (item.at("role") == "chair") body = room.chair();
            }
        }
        if (bound) room.triggers.push_back({box,body,instance});
    }
    room.removed.resize(room.bodies.size());
    room.reindex();
    distances = {};
    if (auto it = d.find("finishes"); it != d.end()) {
        Finishes::apply(finish,room,*it,data.at("layers"),root);
        distances = Finishes::distances(*it,root);
    } else finish = {};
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
}
}
