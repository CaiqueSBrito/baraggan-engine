#include "studio.hpp"
#include "blueprint.hpp"
#include "../scene/vertex.hpp"
#include <cstring>
#include <fstream>

namespace venn {
namespace {
using Json = nlohmann::json;
using glm::vec3;
vec3 xyz(const Json& v) { return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()}; }
Body volume(vec3 p, vec3 half, glm::vec2 axis = {1,0}) {
    return {{p.x,p.z},{half.x,half.z},axis,p.y-half.y,p.y+half.y};
}
// O editor envia a autoria do bairro inteiro; a máquina recebe só os objetos desta casa.
Json blueprints(const Json& studio, const Json& entities) {
    Json graphs = Json::object(), bindings = Json::object();
    for (const auto& [id,binding] : studio.at("bindings").items()) {
        if (!entities.contains(id)) continue;
        const auto& graph = binding.at("graph").get_ref<const std::string&>();
        if (!graphs.contains(graph)) graphs[graph] = studio.at("graphs").at(graph);
        bindings[id] = binding;
    }
    return {{"graphs",std::move(graphs)},{"bindings",std::move(bindings)}};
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
    devices.clear();
    if (auto it = data.find("devices"); it != data.end() && it->is_array()) {
        devices.reserve(it->size());
        for (const auto& entry : *it) {
            if (!entry.is_object() || !entry.contains("id") || !entry.contains("kind") || !entry.contains("position"))
                continue;
            Device dev;
            dev.id = entry.at("id").get<std::string>();
            dev.kind = entry.at("kind").get<std::string>();
            dev.position = xyz(entry.at("position"));
            dev.yaw = entry.value("yaw", 0.f);
            if (auto rot = entry.find("rotation"); rot != entry.end() && rot->is_array() && rot->size() == 4) {
                dev.rotation = {rot->at(0).get<float>(), rot->at(1).get<float>(),
                                rot->at(2).get<float>(), rot->at(3).get<float>()};
            } else {
                const float half = glm::radians(dev.yaw) * .5f;
                dev.rotation = {0.f, std::sin(half), 0.f, std::cos(half)};
            }
            if (auto sc = entry.find("scale"); sc != entry.end()) {
                if (sc->is_number()) {
                    const float s = sc->get<float>();
                    dev.scale = {s, s, s};
                } else if (sc->is_array() && sc->size() == 3) {
                    dev.scale = xyz(*sc);
                }
            }
            devices.push_back(std::move(dev));
        }
    }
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
    room.lightIds.clear();
    room.mainLight = -1;
    room.controlled = room.fixedLights = 0;
    room.blueprints.reset();
    const auto& d = data.at("studio");
    const auto& entities = data.at("entities");
    const auto& root = data.at("root").get_ref<const std::string&>();
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") != "light") continue;
        if (room.lights.size() >= 32) throw std::runtime_error("Limite de luzes excedido");
        if (id.starts_with(root) && std::string_view(id).substr(root.size()) == "/light/abajur")
            room.mainLight = int(room.lights.size());
        if (id.starts_with(root + "/") && id.find("/instance/") == std::string::npos)
            room.fixedLights |= 1u << room.lights.size();
        room.lightIds.push_back(id);
        room.lights.emplace_back(xyz(item.at("position")),item.at("power").get<float>());
    }
    Machine machine;
    if (data.value("playable",true)) {
        auto scoped = blueprints(d,entities);
        machine = Machine(scoped,room.lightIds);
        room.controlled = machine.controlled();
        if (!machine.empty()) room.blueprints = std::make_shared<const Json>(std::move(scoped));
    }
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") == "light") continue;
        vec3 p = xyz(item.at("position"));
        const auto instance = machine.find(id);
        const bool bound = machine.playable(instance);
        Body box{};
        int body = -1;
        if (d.at("instances").contains(id)) {
            auto model = data.at("names").at(item.at("resource").get_ref<const std::string&>()).get<uint32_t>();
            auto& instance = instances.emplace_back(id,model);
            box = instance.place(p,item.at("yaw"),item.at("scale"),models.at(model));
            if (item.at("solid")) room.bodies.push_back(box);
        } else if (bound) {
            if (item.at("kind") == "switch") {
                box = volume(p,glm::max(xyz(item.at("half")),vec3(.065f)));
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
    if (auto it = d.find("finishes"); it != d.end())
        Finishes::apply(finish,room,*it,data.at("layers"),root);
    else finish = {};
}
}
