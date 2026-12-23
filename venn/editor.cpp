#include "editor.hpp"
#include "editor_ui.hpp"
#include "actors.hpp"
#include "blueprint.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;
namespace {
// Mesma convenção de studio.py: graus em torno de Y.
vec3 turn(vec3 v, float degrees) {
    const float a = glm::radians(degrees), c = std::cos(a), s = std::sin(a);
    return {v.x*c+v.z*s,v.y,v.z*c-v.x*s};
}

vec3 vector(const nlohmann::json& v) {
    return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()};
}
} // namespace

Editor::Editor(int fd) : input(fdopen(fd,"rb")), output(fdopen(dup(fd),"w")) {
    if (!input || !output) throw std::runtime_error("Falha ao conectar o editor");
}

void Editor::read(void* data, size_t size) {
    if (std::fread(data,1,size,input.get()) != size) throw std::runtime_error("Conexão de autoria interrompida");
}
uint32_t Editor::integer() {
    uint32_t n;
    read(&n,sizeof(n));
    return n;
}
std::string Editor::text() {
    std::string s(integer(),'\0');
    read(s.data(),s.size());
    return s;
}

void Editor::setActors(Actors* target) { actors = target; }

void Editor::poseActors(vec3 viewer, float dt) {
    if (!actors) return;
    std::vector<PlacedActor> placed;
    for (const auto& o : objects)
        if (o.isNpc && !o.npcModel.empty())
            placed.push_back({o.id,o.npcModel,{o.pose[0],o.pose[1],o.pose[2]},glm::radians(o.pose[3]),false,0,o.npcPose});
    actors->animate(viewer,dt,{},placed);
}

void Editor::open(Renderer& target) {
    renderer = &target;
    source = text();
    fields.resize(integer());
    uint32_t offset = 0;
    for (auto& field : fields) {
        field.name = text();
        field.unit = text();
        field.offset = offset;
        field.count = integer();
        offset += field.count;
        read(&field.low,sizeof(float));
        read(&field.high,sizeof(float));
    }
    if (offset != Pose{}.size()) throw std::runtime_error("Catálogo de transformação incompatível");
    clues = mesh.room->clues;
    bakedBodies = mesh.room->bodies;
    bakedLamp = mesh.lamp;
    owners.resize(mesh.batches.size(),-1);
    objects.resize(integer());
    for (size_t i = 0; i < objects.size(); ++i) {
        auto& o = objects[i];
        o.path = text();
        o.room = text();
        o.resource = text();
        o.body = integer();
        o.bodies = integer();
        o.lamp = integer() != 0;
        auto& r = o.range;
        r.batch = integer();
        r.count = integer();
        r.vertex = integer();
        r.vertices = integer();
        read(o.baked.data(),sizeof(Pose));
        o.pose = o.baked;
        if (!r.count || size_t(r.batch)+r.count > mesh.batches.size() || !r.vertices ||
            size_t(r.vertex)+r.vertices > mesh.vertices.size() || size_t(o.body)+o.bodies > bakedBodies.size())
            throw std::runtime_error("Índice de edição incompatível. Execute ./engine/run build");
        std::fill_n(owners.begin()+r.batch,r.count,int(i));
    }
    bakedCount = objects.size();
    types = Json::parse(text());
    snapshot();
}

void Editor::snapshot() {
    house = integer();
    undos = integer();
    redos = integer();
    houses.resize(integer());
    for (auto& h : houses) h = text();
    if (house >= houses.size()) throw std::runtime_error("Casa inválida");
    edits.clear();
    cursor = 0;
    occurrences.expire();
    // resources recupera a seleção por ID antes de substituir as instâncias.
    for (auto& o : std::span(objects).first(bakedCount)) {
        o.id = houses[house]+"/"+o.path;
        read(o.saved.data(),sizeof(Pose));
        transform(o,o.saved);
    }
    resources(true);
}

void Editor::resources(bool reset) {
    auto data = Json::parse(text());
    if (data.contains("package")) {
        renderer->loadPackage(data.at("package").get_ref<const std::string&>().c_str());
        clues = mesh.room->clues;
        bakedBodies = mesh.room->bodies;
        bakedLamp = mesh.lamp;
        owners.assign(mesh.batches.size(),-1);
        const auto& ranges = data.at("ranges");
        for (size_t i = 0; i < bakedCount; ++i) {
            auto& o = objects[i];
            const auto& item = ranges.at(i);
            o.body = item.at("body");
            o.bodies = item.at("bodies");
            o.range = {item.at("vertex"),item.at("vertices"),item.at("batch"),item.at("count")};
            if (item.at("path") != o.path || !o.range.count ||
                size_t(o.range.batch)+o.range.count > owners.size() ||
                size_t(o.range.vertex)+o.range.vertices > mesh.vertices.size() ||
                size_t(o.body)+o.bodies > bakedBodies.size())
                throw std::runtime_error("Intervalo de modelo inválido na nova planta");
            std::fill_n(owners.begin()+o.range.batch,o.range.count,int(i));
            o.original.clear();
            const auto pose = o.pose;
            o.pose = o.baked = item.at("pose").get<Pose>();
            transform(o,pose);
        }
    }
    pending = data.at("pending");
    sheet = std::move(data.at("sheet"));
    layers = data.at("layers");
    clips = data.at("clips");
    district = data.contains("district") ? std::move(data.at("district")) : Json{};
    auto& studio = *mesh.studio;
    studio.payload.resize(integer());
    if (!studio.payload.empty()) read(studio.payload.data(),studio.payload.size());
    studio.update(*mesh.room,mesh.batches,data);
    if (data.contains("catalog")) catalog = std::move(data.at("catalog"));
    entities = std::move(data.at("entities"));
    draft = std::move(data.at("studio"));
    if (reset) {
        checkpoint = saved = draft;
        studioDirty = false;
    }
    std::string current = selected < 0 ? "" : objects[selected].id;
    // Troca de categoria entre objeto e NPC muda o id: a seleção segue o objeto de mesmo nome e posição.
    const bool wasNpc = selected >= 0 && objects[selected].isNpc;
    const bool wasEmpty = selected >= 0 && objects[selected].isEmpty;
    const std::string currentName = selected < 0 ? std::string{} : objects[selected].resource;
    const vec3 currentPos = selected < 0 ? vec3(0.f) : vec3(objects[selected].pose[0],objects[selected].pose[1],objects[selected].pose[2]);
    objects.resize(bakedCount);
    const auto prefix = houses[house].size()+1;
    auto xyz = [](const Json& p) { return vec3(p.at(0).get<float>(),p.at(1).get<float>(),p.at(2).get<float>()); };
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") != "switch") continue;
        auto& o = objects.emplace_back();
        o.id = id;
        o.path = id.substr(prefix);
        o.room = "Interruptores";
        o.resource = "Interruptor";
        o.isSwitch = true;
        o.switchBox = {xyz(item.at("position")),glm::max(xyz(item.at("half")),vec3(.045f))};
    }
    auto pose = [&](const Json& item) {
        auto p = xyz(item.at("position"));
        return Pose{p.x,p.y,p.z,item.at("yaw").get<float>(),item.at("scale").get<float>()};
    };
    for (size_t i = 0; i < studio.instances.size(); ++i) {
        const auto& id = studio.instances[i].id;
        const auto& item = entities.at(id);
        auto& o = objects.emplace_back();
        o.id = id;
        o.instance = int(i);
        o.path = id.substr(prefix);
        o.room = "Instâncias";
        o.resource = item.at("resource").get<std::string>();
        o.pose = pose(item);
        const auto& originals = saved.at("instances");
        o.saved = originals.contains(id) ? pose(originals.at(id)) : o.pose;
    }
    if (draft.contains("npcs") && draft.at("npcs").is_object()) {
        const std::string npcPrefix = houses[house] + "/npc/";
        const bool hasSavedNpcs = saved.contains("npcs") && saved.at("npcs").is_object();
        auto npcPose = [&](const Json& item) {
            auto p = xyz(item.at("position"));
            return Pose{p.x,p.y,p.z,item.at("yaw").get<float>(),1.f};
        };
        for (const auto& [id,item] : draft.at("npcs").items()) {
            if (!id.starts_with(npcPrefix) || !item.is_object()) continue;
            auto& o = objects.emplace_back();
            o.id = id;
            o.isNpc = true;
            o.path = id.substr(prefix);
            o.room = "NPCs";
            o.resource = item.value("name",o.path);
            o.npcHeight = item.value("height",1.7f);
            o.npcRadius = item.value("radius",.25f);
            o.npcModel = item.value("model",std::string{});
            o.npcPose = residentMotion(item.value("pose",std::string{})).value_or(ResidentMotion::Auto);
            o.pose = npcPose(item);
            o.saved = hasSavedNpcs && saved.at("npcs").contains(id) ? npcPose(saved.at("npcs").at(id)) : o.pose;
        }
    }
    if (draft.contains("objects") && draft.at("objects").is_object()) {
        const std::string objPrefix = houses[house] + "/object/";
        const bool hasSavedObjects = saved.contains("objects") && saved.at("objects").is_object();
        auto objPose = [&](const Json& item) {
            auto p = xyz(item.at("position"));
            return Pose{p.x,p.y,p.z,item.value("yaw",0.f),1.f};
        };
        for (const auto& [id,item] : draft.at("objects").items()) {
            if (!id.starts_with(objPrefix) || !item.is_object()) continue;
            auto& o = objects.emplace_back();
            o.id = id;
            o.isEmpty = true;
            o.path = id.substr(prefix);
            o.room = "Objetos";
            o.resource = item.value("name",o.path);
            o.pose = objPose(item);
            o.saved = hasSavedObjects && saved.at("objects").contains(id) ? objPose(saved.at("objects").at(id)) : o.pose;
        }
    }
    const auto& room = *mesh.room;
    for (size_t i = 0; i < room.lightIds.size(); ++i) {
        const auto& id = room.lightIds[i];
        if (!id.starts_with(houses[house]+"/")) continue;
        auto& o = objects.emplace_back();
        o.id = id;
        o.isLight = true;
        o.light = int(i);
        o.path = id.substr(prefix);
        o.room = "Luzes";
        o.resource = o.path;
        o.pose = {room.lights[i].x,room.lights[i].y,room.lights[i].z,0.f,1.f};
        o.saved = o.pose;
        auto original = [&](const Json& item) {
            const auto p = xyz(item.at("position"));
            o.saved = {p.x,p.y,p.z,0.f,1.f};
        };
        const auto stored = Json::json_pointer("/finishes")/houses[house]/"lights"/id/"position";
        const auto free = Json::json_pointer("/lights")/id;
        if (const auto* own = ownLight(id)) {
            o.resource = own->value("name",o.path);
            if (saved.contains(free)) original(saved.at(free));
        } else if (saved.contains(stored)) original(saved.at(stored.parent_pointer()));
        else original(entities.at(id));
    }
    // Mesma ordem de Studio::update, que preenche Room::sounds.
    int sound = 0;
    for (const auto& [id,item] : entities.items()) {
        if (item.at("kind") != "sound") continue;
        const int index = sound++;
        if (!id.starts_with(houses[house]+"/")) continue;
        auto& o = objects.emplace_back();
        o.id = id;
        o.isSound = true;
        o.sound = index;
        o.path = id.substr(prefix);
        o.room = "Sons";
        o.resource = item.at("name").get<std::string>();
        const auto place = [&](const Json& source) {
            const auto p = xyz(source.at("position"));
            return Pose{p.x,p.y,p.z,0.f,1.f};
        };
        o.pose = o.saved = place(item);
        const auto stored = Json::json_pointer("/sounds")/id;
        if (saved.contains(stored)) o.saved = place(saved.at(stored));
    }
    auto find = [&](const std::string& id) {
        auto it = std::ranges::find(objects,id,&Object::id);
        return it == objects.end() ? -1 : int(it-objects.begin());
    };
    selected = find(current);
    if (selected < 0 && (wasNpc || wasEmpty)) {
        for (size_t i = 0; i < objects.size(); ++i) {
            const auto& o = objects[i];
            const vec3 p(o.pose[0],o.pose[1],o.pose[2]);
            if ((wasNpc ? o.isEmpty : o.isNpc) && o.resource == currentName && glm::distance(p,currentPos) < 1e-3f) {
                selected = int(i);
                break;
            }
        }
    }
    auto nonGroupable = [&](const std::string& id) {
        const int idx = find(id);
        return idx < 0 || objects[idx].isSwitch || objects[idx].loose();
    };
    std::erase_if(selection,nonGroupable);
    if (!data.at("created").empty()) {
        selection = data.at("created").get<std::vector<std::string>>();
        selected = find(selection.front());
        std::erase_if(selection,nonGroupable);
        reveal = true;
        filter[0] = 0;
    }
}

bool Editor::recordStudio() {
    if (draft == checkpoint) return false;
    edits.resize(cursor);
    edits.push_back({-1,{},{},std::move(checkpoint)});
    ++cursor;
    checkpoint = draft;
    studioDirty = draft != saved;
    error = false;
    message.clear();
    return true;
}

void Editor::arrange(Json action, vec3 p) {
    const auto& op = action.at("op").get_ref<const std::string&>();
    if (op == "place" || op == "instantiate")
        action["position"] = {p.x,p.y,p.z};
    if (request("arrange",house,action)) {
        const bool changed = recordStudio();
        if (op == "reimport") {
            const auto& name = action.at("name").get_ref<const std::string&>();
            message = name + (changed ? ": reimportado. Ctrl+Z desfaz; Ctrl+S publica." :
                                        ": a origem não mudou.");
        } else if (op == "duplicate") {
            message = "Objeto duplicado. Ctrl+Z para desfazer; Ctrl+S publica.";
        } else if (op == "create_object") {
            message = "Objeto vazio criado. Escolha uma categoria no inspetor.";
        } else if (op == "create_light") {
            message = "Luz criada. Ajuste potência, cor e facho no inspetor.";
        } else if (op == "create_sound") {
            message = "Som criado. Escolha o som, o volume e o alcance no inspetor.";
        } else if (op == "category") {
            message = "Categoria atualizada. Ctrl+Z para desfazer; Ctrl+S publica.";
        } else {
            message = op == "remove" ? "Objeto apagado do mapa. Ctrl+Z para desfazer." :
                                       "Biblioteca atualizada. Salve para publicar na cena.";
        }
    }
}

bool Editor::dirty() const {
    return studioDirty || std::ranges::any_of(std::span(objects).first(bakedCount),
                                             [](const Object& o) { return o.pose != o.saved; });
}

bool Editor::save() {
    // A cena primeiro: uma ocorrência nova guarda a revisão dela.
    return (!dirty() || request("apply",house)) &&
           (!occurrences.dirty() || request("occurrence",house,occurrences.save()));
}

bool Editor::request(const char* command, uint32_t active, const Json& operation) {
    std::string_view action(command);
    auto out = output.get();
    std::ptrdiff_t count = 0;
    bool send = action == "preview" || action == "apply" || action == "arrange" || action == "restore" ||
                action == "construct" || action == "show";
    if (send) count = 1+std::ranges::count_if(std::span(objects).first(bakedCount),
        [&](const Object& o) { return o.pose != o.saved && !mesh.batches[o.range.batch].removed(); });
    else if (action == "district" || action == "occurrence") count = 1;
    std::fprintf(out,"%s %u %td\n",command,active,count);
    if (send) for (size_t i = 0; i < bakedCount; ++i) {
        const auto& o = objects[i];
        if (o.pose == o.saved || mesh.batches[o.range.batch].removed()) continue;
        std::fprintf(out,"%zu",i);
        for (size_t k = 0; k < o.pose.size(); ++k) {
            if (o.pose[k] == o.saved[k]) std::fputs(" -",out);
            else {
                // Decimal mínimo reversível: o limite 0,01f deve chegar como 0.01, não 0.00999999978.
                char number[32];
                auto end = std::to_chars(number,number+sizeof(number),o.pose[k]).ptr;
                std::fputc(' ',out);
                std::fwrite(number,1,end-number,out);
            }
        }
        std::fputc('\n',out);
    }
    if (send) {
        std::fputs("{\"studio\":",out);
        std::fputs(draft.dump().c_str(),out);
        if (!operation.is_null()) {
            std::fputs(",\"action\":",out);
            std::fputs(operation.dump().c_str(),out);
        }
        std::fputs("}\n",out);
    } else if (count) {
        std::fputs(operation.dump().c_str(),out);
        std::fputc('\n',out);
    }
    std::fflush(out);
    if (auto status = text(); !status.empty()) {
        error = true;
        message = std::move(status);
        if (action != "shaders" && action != "ready" && action != "show" && action != "occurrence" &&
            !(action == "arrange" && operation.at("op") == "reimport")) {
            for (size_t i = 0; i < objects.size(); ++i)
                if (entities.contains(objects[i].id) && message.find(objects[i].path) != std::string::npos) {
                    select(int(i));
                    break;
                }
        }
        return false;
    }
    if (action == "ready") return integer() != 0;
    if (action == "occurrence") {
        occurrences.receive(Json::parse(text()));
        // As consultas automáticas não apagam o diagnóstico do autor.
        if (const auto& op = operation.at("op"); op != "list" && op != "status") {
            error = false;
            message = op == "save" ? "Ocorrência salva." : "";
        }
        return true;
    }
#ifdef VIGILIA_DEVELOPMENT
    if (action == "shaders") {
        try {
            renderer->reloadShaders();
        } catch (const std::exception& failure) {
            error = true;
            message = std::string("Vulkan: não foi possível recarregar os shaders. Versão anterior mantida.\n") +
                      failure.what();
            return false;
        }
        error = false;
        message = "Shaders recompilados e recarregados.";
        return true;
    }
#endif
    if (send && action != "apply") resources(false);
    else snapshot();
    if (action == "show") {
        // O poll de luz não deve apagar o diagnóstico do autor.
        if (message.empty() && !pending) message = "Cena 3D atualizada.";
        return true;
    }
    error = false;
    if (action == "construct" || (action == "arrange" && pending)) {
        message = pending ? "" : "Cena 3D atualizada.";
        return true;
    }
    message = action == "preview" ? "Prévia válida. Nada foi gravado." : action == "apply" ? "Alterações salvas." :
              action == "undo" ? "Gravação desfeita." : action == "redo" ? "Gravação refeita." :
              action == "district" ? "Bairro gravado." : "Cena recarregada.";
    return true;
}

void Editor::transform(Object& o, const Pose& pose) {
    if (pose == o.pose) return;
    // O Play usa a posição arrastada mesmo antes de salvar.
    if (auto dev = std::ranges::find(mesh.room->devices,o.id,&DevicePlacement::id); dev != mesh.room->devices.end()) {
        dev->position = {pose[0],pose[1],pose[2]};
        dev->yaw = pose[3];
        dev->scale = vec3(o.isEmpty ? 1.f : pose[4]);
    }
    if (o.isNpc) {
        o.pose = pose;
        return;
    }
    if (o.isEmpty) {
        o.pose = pose;
        o.pose[4] = 1.f;
        return;
    }
    if (o.isSound) {
        o.pose = {pose[0],pose[1],pose[2],0.f,1.f};
        mesh.room->sounds[o.sound].position = {pose[0],pose[1],pose[2]};
        return;
    }
    if (o.isLight) {
        o.pose = {pose[0],pose[1],pose[2],0.f,1.f};
        auto& light = mesh.room->lights[o.light];
        light = {pose[0],pose[1],pose[2],light.w};
        if (o.light == mesh.room->mainLight) {
            auto& finish = mesh.studio->finish;
            finish.lamp = {pose[0],pose[1],pose[2],finish.flags.z ? finish.lamp.w : 1.f};
            finish.flags.z = 3;
        }
        return;
    }
    if (o.instance >= 0) {
        auto& studio = *mesh.studio;
        auto& instance = studio.instances[o.instance];
        instance.place({pose[0],pose[1],pose[2]},pose[3],pose[4],studio.models[instance.model]);
        studio.changed = true;
        o.pose = pose;
        carryLight(o);
        return;
    }
    const auto r = o.range;
    auto points = std::span(mesh.vertices).subspan(r.vertex,r.vertices);
    // Sempre transformar a partir da malha original: arrastar e desfazer não acumulam erro.
    if (o.original.empty()) {
        o.original.reserve(r.vertices);
        for (const auto& v : points) o.original.push_back({v.position,v.normal});
    }
    o.pose = pose;
    float angle = glm::radians(pose[3]-o.baked[3]), scale = pose[4]/o.baked[4];
    float c = std::cos(angle), s = std::sin(angle);
    glm::mat2 rotate{{c,-s},{s,c}};
    auto direction = [&](vec3 v) { return vec3(c*v.x+s*v.z,v.y,c*v.z-s*v.x); };
    vec3 origin(o.baked[0],o.baked[1],o.baked[2]), target(pose[0],pose[1],pose[2]);
    auto place = [&](vec3 p) { return pose == o.baked ? p : target+scale*direction(p-origin); };
    for (size_t i = 0; i < points.size(); ++i) {
        points[i].position = place(o.original[i].position);
        points[i].normal = direction(o.original[i].normal);
    }
    for (uint32_t i = r.batch; i < r.batch+r.count; ++i) {
        auto& b = mesh.batches[i];
        vec3 lo(INFINITY), hi(-INFINITY);
        for (uint32_t j = i ? mesh.batches[i-1].end : 0; j < b.end; ++j) {
            auto p = mesh.vertices[mesh.indices[j]].position;
            lo = glm::min(lo,p);
            hi = glm::max(hi,p);
        }
        b.center = (lo+hi)*.5f;
        b.half = (hi-lo)*.5f+.0001f;
    }
    if (std::ranges::find(mesh.uploads,r.vertex,&EditMesh::Range::vertex) == mesh.uploads.end())
        mesh.uploads.push_back(r);
    if (o.lamp) {
        mesh.lamp = place(bakedLamp);
        const auto light = std::ranges::find(objects,mesh.room->mainLight,&Object::light);
        if (mesh.room->mainLight >= 0 && light != objects.end() && !(mesh.studio->finish.flags.z & 2)) {
            light->pose = light->saved = {mesh.lamp.x,mesh.lamp.y,mesh.lamp.z,0.f,1.f};
            mesh.room->lights[light->light] = {mesh.lamp,mesh.room->lights[light->light].w};
        }
    }
    if (!o.bodies) return;
    auto& room = *mesh.room;
    for (uint32_t i = o.body; i < o.body+o.bodies; ++i) {
        auto& b = room.bodies[i];
        b = bakedBodies[i];
        if (pose == o.baked) continue;
        b.axis = rotate*b.axis;
        b.half *= scale;
        b.center = vec2(target.x,target.z)+scale*(rotate*(b.center-vec2(origin.x,origin.z)));
        b.bottom = target.y+scale*(b.bottom-origin.y);
        b.top = target.y+scale*(b.top-origin.y);
    }
    if (o.body == uint32_t(room.table())) {
        room.clues[0] = place(clues[0]);
        room.clues[1] = place(clues[1]);
    } else if (o.body == uint32_t(room.radiogram())) room.clues[2] = place(clues[2]);
}

// Registro da própria luz: criada no editor ou presa a uma instância. A luz da planta não tem.
Editor::Json* Editor::ownLight(const std::string& id) {
    if (auto lights = draft.find("lights"); lights != draft.end())
        if (auto it = lights->find(id); it != lights->end()) return &*it;
    constexpr std::string_view suffix = "/light";
    if (!id.ends_with(suffix)) return nullptr;
    auto& instances = draft.at("instances");
    const auto owner = instances.find(id.substr(0,id.size()-suffix.size()));
    return owner != instances.end() && owner->contains("light") ? &owner->at("light") : nullptr;
}

// O ajuste da casa prevalece sobre o registro da luz.
const Editor::Json* Editor::lightOverride(const std::string& id) const {
    const auto path = Json::json_pointer("/finishes")/houses[house]/"lights"/id;
    return draft.contains(path) ? &draft.at(path) : nullptr;
}

void Editor::overrideLight(const std::string& id, Json settings) {
    auto& homes = draft["finishes"];
    auto& home = homes[houses[house]];
    auto& lights = home["lights"];
    if (settings.empty()) lights.erase(id);
    else lights[id] = std::move(settings);
    if (lights.empty()) home.erase("lights");
    if (home.empty()) homes.erase(houses[house]);
}

// A luz presa a uma instância acompanha o modelo enquanto ele é arrastado.
void Editor::carryLight(const Object& o) {
    const auto light = std::ranges::find(objects,o.id+"/light",&Object::id);
    const auto* own = light == objects.end() ? nullptr : ownLight(light->id);
    if (!own) return;
    const auto* fixed = lightOverride(light->id);
    if (!fixed || !fixed->contains("position")) {
        const auto p = vec3(o.pose[0],o.pose[1],o.pose[2])+o.pose[4]*turn(vector(own->at("offset")),o.pose[3]);
        transform(*light,{p.x,p.y,p.z,0.f,1.f});
        light->saved = light->pose;
    }
    if (own->contains("direction") && (!fixed || !fixed->contains("direction"))) {
        auto& cone = mesh.room->lightCones[light->light];
        cone = {glm::normalize(turn(vector(own->at("direction")),o.pose[3])),cone.w};
    }
}

void Editor::finishEdit() {
    const auto& o = objects[selected];
    if (start == o.pose) return;
    if (o.isSound) {
        draft.at("sounds").at(o.id)["position"] = {o.pose[0],o.pose[1],o.pose[2]};
        recordStudio();
        return;
    }
    if (o.isLight) {
        const vec3 p(o.pose[0],o.pose[1],o.pose[2]);
        auto* own = ownLight(o.id);
        const auto* fixed = lightOverride(o.id);
        if (own && !(fixed && fixed->contains("position"))) {
            if (own->contains("offset")) {
                const auto& owner = draft.at("instances").at(o.id.substr(0,o.id.rfind('/')));
                const auto offset = turn(p-vector(owner.at("position")),-owner.at("yaw").get<float>())/
                                    owner.at("scale").get<float>();
                (*own)["offset"] = {offset.x,offset.y,offset.z};
            } else (*own)["position"] = {p.x,p.y,p.z};
        } else {
            Json settings = fixed ? *fixed : Json::object();
            if (p == vector(entities.at(o.id).at("position"))) settings.erase("position");
            else settings["position"] = {p.x,p.y,p.z};
            overrideLight(o.id,std::move(settings));
        }
        recordStudio();
        return;
    }
    if (o.isNpc) {
        auto& item = draft.at("npcs").at(o.id);
        item["position"] = {o.pose[0],o.pose[1],o.pose[2]};
        item["yaw"] = o.pose[3];
        recordStudio();
        return;
    }
    if (o.isEmpty) {
        auto& item = draft.at("objects").at(o.id);
        item["position"] = {o.pose[0],o.pose[1],o.pose[2]};
        item["yaw"] = o.pose[3];
        recordStudio();
        return;
    }
    if (o.instance >= 0) {
        auto& item = draft.at("instances").at(o.id);
        item["position"] = {o.pose[0],o.pose[1],o.pose[2]};
        item["yaw"] = o.pose[3];
        item["scale"] = o.pose[4];
        recordStudio();
        return;
    }
    edits.resize(cursor);
    edits.push_back({selected,start,o.pose});
    ++cursor;
    error = false;
    message.clear();
}

void Editor::history(bool redo) {
    if (redo ? cursor < edits.size() : cursor != 0) {
        auto& step = edits[redo ? cursor++ : --cursor];
        if (step.index < 0) {
            draft.swap(step.alternate);
            if (!request("restore",house)) {
                draft.swap(step.alternate);
                if (redo) --cursor; else ++cursor;
                return;
            }
            checkpoint = draft;
            studioDirty = draft != saved;
            message.clear();
            return;
        }
        select(step.index);
        transform(objects[selected],redo ? step.after : step.before);
        error = false;
        message.clear();
    } else if (!dirty() && (redo ? redos : undos)) request(redo ? "redo" : "undo",house);
}

void Editor::select(int index, bool extend) {
    if (!extend) selection.clear();
    if (index >= 0 && !objects[index].isSwitch && !objects[index].loose()) {
        const auto& id = objects[index].id;
        auto it = std::ranges::find(selection,id);
        if (it == selection.end()) selection.push_back(id);
        else selection.erase(it);
    }
    selected = index;
    reveal = index >= 0;
    if (reveal) filter[0] = 0;
}

} // namespace venn
