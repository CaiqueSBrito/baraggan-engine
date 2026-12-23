#include "editor.hpp"
#include "actors.hpp"
#include "blueprint.hpp"
#include "renderer.hpp"
#include <imgui.h>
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
namespace {
using glm::vec2;
using glm::vec3;
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr ImGuiWindowFlags fixed = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;

// Mesma convenção de studio.py: graus em torno de Y.
vec3 turn(vec3 v, float degrees) {
    const float a = glm::radians(degrees), c = std::cos(a), s = std::sin(a);
    return {v.x*c+v.z*s,v.y,v.z*c-v.x*s};
}

vec3 vector(const nlohmann::json& v) {
    return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()};
}

// Inclui os lotes da arquitetura. A parede mais próxima também ganha o teste,
// mas não tem dono editável: não selecionar móveis através dela.
int pick(const EditMesh& mesh, vec3 eye, vec3 ray, float& depth) {
    int closest = -1;
    uint32_t begin = 0;
    for (size_t i = 0; i < mesh.batches.size(); ++i) {
        const Batch& box = mesh.batches[i];
        uint32_t first = begin;
        begin = box.end;
        if (box.removed()) continue;
        float near = .025f, far = depth;
        for (int a = 0; a < 3; ++a) {
            float distance = box.center[a]-eye[a];
            if (std::abs(ray[a]) < 1e-7f) {
                if (std::abs(distance) > box.half[a]) { far = -1; break; }
                continue;
            }
            float t = distance/ray[a], r = box.half[a]/std::abs(ray[a]);
            near = std::max(near,t-r);
            far = std::min(far,t+r);
        }
        if (near > far) continue;
        auto point = [&](uint32_t k) { return mesh.vertices[mesh.indices[k]].position; };
        for (uint32_t k = first; k < box.end; k += 3) {
            vec3 a = point(k), u = point(k+1)-a, v = point(k+2)-a;
            vec3 p = cross(ray,v), d = eye-a;
            float det = dot(u,p);
            if (std::abs(det) < 1e-10f) continue;
            float s = dot(d,p)/det;
            if (s < 0 || s > 1) continue;
            vec3 q = cross(d,u);
            float t = dot(ray,q)/det;
            if (t < 0 || s+t > 1) continue;
            float hit = dot(v,q)/det;
            if (hit >= .025f && hit < depth) {
                depth = hit;
                closest = int(i);
            }
        }
    }
    return closest;
}

bool intersects(const Bounds& box, vec3 eye, vec3 ray, float& depth) {
    float enter = .025f, leave = depth;
    for (int i = 0; i < 3; ++i) {
        float d = box.center[i]-eye[i];
        if (std::abs(ray[i]) < 1e-7f) {
            if (std::abs(d) > box.half[i]) return false;
        } else {
            float t = d/ray[i], r = box.half[i]/std::abs(ray[i]);
            enter = std::max(enter,t-r);
            leave = std::min(leave,t+r);
        }
    }
    if (enter > leave) return false;
    depth = enter;
    return true;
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

bool Editor::request(const char* command, uint32_t active, const Json& operation) {
    std::string_view action(command);
    auto out = output.get();
    std::ptrdiff_t count = 0;
    bool send = action == "preview" || action == "apply" || action == "arrange" || action == "restore" ||
                action == "construct" || action == "show";
    if (send) count = 1+std::ranges::count_if(std::span(objects).first(bakedCount),
        [&](const Object& o) { return o.pose != o.saved && !mesh.batches[o.range.batch].removed(); });
    else if (action == "district") count = 1;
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
    } else if (action == "district") {
        std::fputs(operation.dump().c_str(),out);
        std::fputc('\n',out);
    }
    std::fflush(out);
    if (auto status = text(); !status.empty()) {
        error = true;
        message = std::move(status);
        if (action != "shaders" && action != "ready" && action != "show" &&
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
    if (action == "construct") {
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

Bounds Editor::extent(const Object& o) const {
    if (o.point()) return {{o.pose[0],o.pose[1],o.pose[2]},vec3(.12f)};
    if (o.isEmpty) return {{o.pose[0],o.pose[1]+.35f,o.pose[2]},{.25f,.35f,.25f}};
    if (o.isNpc) return {{o.pose[0],o.pose[1]+o.npcHeight*.5f,o.pose[2]},{o.npcRadius,o.npcHeight*.5f,o.npcRadius}};
    if (o.instance >= 0) return mesh.studio->instances[o.instance].bounds;
    if (o.isSwitch) return o.switchBox;
    vec3 lo(INFINITY), hi(-INFINITY);
    for (auto& b : mesh.batches.subspan(o.range.batch,o.range.count)) {
        lo = glm::min(lo,b.center-b.half);
        hi = glm::max(hi,b.center+b.half);
    }
    return {(lo+hi)*.5f,(hi-lo)*.5f};
}

void Editor::focus(View& view) const {
    auto box = extent(objects[selected]);
    view.eye = box.center-view.forward*std::max(.6f,glm::length(box.half)*2.3f);
}

// Ponto de criação: o raio central da câmera cruza o piso do cômodo; se a câmera olha para o
// horizonte, testa distâncias horizontais de 2,2 a 6 m. Aceita o primeiro ponto que está num
// cômodo e cai na faixa visível da tela, com a mesma projeção de `project`.
bool Editor::spawnPoint(const View& view, vec3& out) const {
    const auto& io = ImGui::GetIO();
    const vec3 right = normalize(cross(view.forward,vec3(0,1,0))), up = cross(right,view.forward);
    const float focal = io.DisplaySize.y*.5f/std::tan(glm::radians(mesh.fov)*.5f);
    auto onScreen = [&](const vec3& p) {
        const vec3 q = p-view.eye;
        const float z = dot(q,view.forward);
        if (z < .5f) return false;
        const float x = io.DisplaySize.x*.5f+dot(q,right)*focal/z;
        const float y = io.DisplaySize.y*.5f-dot(q,up)*focal/z;
        // Área livre da cena: fora da lista à esquerda, do inspetor à direita e da barra de status embaixo.
        return x >= .25f*io.DisplaySize.x && x <= .75f*io.DisplaySize.x &&
               y >= .2f*io.DisplaySize.y && y <= .8f*io.DisplaySize.y;
    };
    auto tryPoint = [&](vec3 p) {
        const auto* zone = mesh.room->zone(vec3(p.x,view.eye.y,p.z));
        if (!zone) return false;
        p.y = zone->floor;
        if (!onScreen(p)) return false;
        out = p;
        return true;
    };
    const vec3 fwd = normalize(view.forward);
    if (fwd.y < -.05f) {
        if (const auto* eyeZone = mesh.room->zone(view.eye))
            if (tryPoint(view.eye+fwd*((view.eye.y-eyeZone->floor)/-fwd.y))) return true;
    }
    vec3 horiz(fwd.x,0.f,fwd.z);
    const float len = glm::length(horiz);
    horiz = len > 1e-4f ? horiz/len : vec3(0.f,0.f,1.f);
    for (float t = 2.2f; t <= 6.f; t += .4f)
        if (tryPoint(view.eye+horiz*t)) return true;
    return false;
}

void Editor::viewport(View& view) {
    auto& io = ImGui::GetIO();
    vec3 right = normalize(cross(view.forward,vec3(0,1,0))), up = cross(right,view.forward);
    if (!io.WantCaptureKeyboard && !io.KeyCtrl && !dragging) {
        auto axis = [](ImGuiKey a, ImGuiKey b) { return float(ImGui::IsKeyDown(a)-ImGui::IsKeyDown(b)); };
        auto delta = right*axis(ImGuiKey_D,ImGuiKey_A) + view.forward*axis(ImGuiKey_W,ImGuiKey_S);
        delta.y += axis(ImGuiKey_E,ImGuiKey_Q);
        view.eye += delta*((io.KeyShift ? 6.f : 2.f)*std::min(io.DeltaTime,.1f)/std::max(1.f,length(delta)));
        if (selected >= 0 && ImGui::IsKeyPressed(ImGuiKey_F,false)) focus(view);
    }
    ImVec2 center(io.DisplaySize.x*.5f,io.DisplaySize.y*.5f);
    float focal = center.y/std::tan(glm::radians(mesh.fov)*.5f);
    vec3 ray = view.forward + (right*(io.MousePos.x-center.x)-up*(io.MousePos.y-center.y))/focal;
    if (const auto* drop = ImGui::GetDragDropPayload(); drop && ImGui::IsMouseReleased(0) &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) &&
        (drop->IsDataType("VENN_MODEL") || drop->IsDataType("VENN_PREFAB"))) {
        float depth = 80.f;
        if (pick(mesh,view.eye,ray,depth) < 0) depth = 2.f;
        arrange({{"op",drop->IsDataType("VENN_MODEL") ? "place" : "instantiate"},
                 {"name",static_cast<const char*>(drop->Data)}},view.eye+ray*depth);
    } else if (!io.WantCaptureMouse && ImGui::IsMouseClicked(0)) {
        float depth = 80.f;
        int batch = pick(mesh,view.eye,ray,depth);
        int hit = batch < 0 ? -1 : owners[batch];
        for (size_t i = bakedCount; i < objects.size(); ++i) {
            // Lâmpada e som ficam dentro do objeto que os emite: vale o clique até 30 cm atrás da superfície.
            float reach = depth+(objects[i].point() ? .3f : 0.f);
            if (!intersects(extent(objects[i]),view.eye,ray,reach)) continue;
            hit = int(i);
            depth = reach;
        }
        select(hit,io.KeyCtrl);
        if (selected >= 0 && !objects[selected].isSwitch && !io.KeyCtrl) {
            dragging = true;
            anchor = view.eye+ray*depth;
            start = objects[selected].pose;
        }
    }
    auto* draw = ImGui::GetBackgroundDrawList();
    auto project = [&](vec3 world, ImVec2& out) {
        vec3 p = world-view.eye;
        float z = dot(p,view.forward);
        if (z <= .025f) return false;
        out = {center.x+dot(p,right)*focal/z,center.y-dot(p,up)*focal/z};
        return true;
    };
    auto drawWireBox = [&](const Bounds& box, ImU32 color, float thickness) {
        ImVec2 corners[8];
        for (int k = 0; k < 8; ++k) {
            vec3 corner = box.center+box.half*vec3(k&1 ? 1:-1,k&2 ? 1:-1,k&4 ? 1:-1);
            if (!project(corner,corners[k])) return;
        }
        for (int k = 0; k < 8; ++k) for (int bit : {1,2,4}) if (!(k&bit)) {
            draw->AddLine(corners[k],corners[k|bit],IM_COL32(8,16,23,145),thickness+1.6f);
            draw->AddLine(corners[k],corners[k|bit],color,thickness);
        }
    };
    auto stroke = [&](vec3 from, vec3 to, ImU32 color) {
        ImVec2 a,b;
        if (!project(from,a) || !project(to,b)) return;
        draw->AddLine(a,b,IM_COL32(8,16,23,150),3.f);
        draw->AddLine(a,b,color,1.6f);
    };
    auto ring = [&](vec3 middle, vec3 u, vec3 v, ImU32 color) {
        constexpr int segments = 40;
        auto rim = [&](int k) {
            const float a = 6.2831853f*float(k)/float(segments);
            return middle+std::cos(a)*u+std::sin(a)*v;
        };
        for (int k = 0; k < segments; ++k) stroke(rim(k),rim(k+1),color);
    };
    for (size_t i = bakedCount; i < objects.size(); ++i) {
        const auto& obj = objects[i];
        const bool isSelected = int(i) == selected;
        if (obj.isSound) {
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const ImU32 line = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(150,200,240,220);
            ImVec2 at;
            if (project(p,at)) {
                draw->AddCircleFilled(at,isSelected ? 11.f : 9.f,IM_COL32(8,16,23,190));
                draw->AddCircle(at,isSelected ? 11.f : 9.f,line,0,isSelected ? 2.f : 1.2f);
                // Alto-falante com uma onda.
                draw->AddRectFilled({at.x-5,at.y-2},{at.x-2,at.y+2},line);
                draw->AddTriangleFilled({at.x-4,at.y},{at.x+1,at.y-5},{at.x+1,at.y+5},line);
                draw->PathArcTo(at,5.f,-.8f,.8f,6);
                draw->PathStroke(line,0,1.4f);
            }
            const float range = mesh.room->sounds[obj.sound].range;
            if (isSelected) ring(p,vec3(range,0,0),vec3(0,0,range),line);
            continue;
        }
        if (obj.isLight) {
            const auto& room = *mesh.room;
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const auto tone = room.lightColors[obj.light];
            const auto cone = room.lightCones[obj.light];
            const ImU32 line = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(235,225,200,200);
            ImVec2 at;
            if (project(p,at)) {
                const auto shine = glm::pow(vec3(tone),vec3(1.f/2.2f));
                draw->AddCircleFilled(at,isSelected ? 8.f : 6.f,IM_COL32(8,16,23,190));
                draw->AddCircleFilled(at,isSelected ? 5.f : 3.5f,ImGui::GetColorU32({shine.r,shine.g,shine.b,
                                      room.lights[obj.light].w > 0 ? 1.f : .25f}));
                draw->AddCircle(at,isSelected ? 8.f : 6.f,line,0,isSelected ? 2.f : 1.2f);
            }
            // O abajur principal não usa alcance nem facho.
            if (!isSelected || obj.light == room.mainLight) continue;
            const bool spot = cone.w > -1.f;
            const vec3 axis = spot ? vec3(cone) : vec3(0,1,0);
            const vec3 u = normalize(cross(axis,std::abs(axis.y) > .9f ? vec3(1,0,0) : vec3(0,1,0))), v = cross(axis,u);
            const vec3 middle = spot ? p+axis*tone.w*cone.w : p;
            const float radius = spot ? tone.w*std::sqrt(std::max(0.f,1.f-cone.w*cone.w)) : tone.w;
            ring(middle,radius*u,radius*v,line);
            if (spot) for (vec3 side : {u,v,-u,-v}) stroke(p,middle+radius*side,line);
            continue;
        }
        if (!obj.isNpc && !obj.isEmpty) continue;
        const float angle = glm::radians(obj.pose[3]);
        const vec3 facing(std::sin(angle),0.f,std::cos(angle));
        const vec3 side(std::cos(angle),0.f,-std::sin(angle));
        auto drawArrow = [&](vec3 origin, float length, ImU32 color) {
            const vec3 tip = origin+facing*length;
            const vec3 leftWing = tip-facing*.16f+side*.1f;
            const vec3 rightWing = tip-facing*.16f-side*.1f;
            ImVec2 a,b,c,d;
            if (project(origin,a) && project(tip,b)) {
                draw->AddLine(a,b,IM_COL32(8,16,23,155),3.2f);
                draw->AddLine(a,b,color,1.8f);
                if (project(leftWing,c)) draw->AddLine(b,c,color,1.6f);
                if (project(rightWing,d)) draw->AddLine(b,d,color,1.6f);
            }
        };
        if (obj.isEmpty) {
            const ImU32 color = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(150,210,165,220);
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const vec3 center(p.x,p.y+.35f,p.z);
            const vec3 axes[3] = {{.22f,0,0},{0,.22f,0},{0,0,.22f}};
            for (const auto& ax : axes) {
                ImVec2 a,b;
                if (project(center-ax,a) && project(center+ax,b)) {
                    draw->AddLine(a,b,IM_COL32(8,16,23,150),3.2f);
                    draw->AddLine(a,b,color,isSelected ? 2.0f : 1.5f);
                }
            }
            const vec3 base[4] = {p+vec3(-.22f,.02f,-.22f),p+vec3(.22f,.02f,-.22f),
                                  p+vec3(.22f,.02f,.22f),p+vec3(-.22f,.02f,.22f)};
            for (int k = 0; k < 4; ++k) {
                ImVec2 a,b;
                if (project(base[k],a) && project(base[(k+1)%4],b))
                    draw->AddLine(a,b,color,isSelected ? 1.8f : 1.2f);
            }
            drawArrow(p+vec3(0,.02f,0),.55f,color);
            continue;
        }
        const bool hasModel = actors && !obj.npcModel.empty() && actors->findCharacter(obj.npcModel) != nullptr;
        const ImU32 color = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(115,212,218,220);
        if (!hasModel) {
            drawWireBox(extent(obj),color,isSelected ? 1.8f : 1.2f);
            drawArrow({obj.pose[0],obj.pose[1]+obj.npcHeight*.65f,obj.pose[2]},obj.npcRadius+.45f,color);
        } else if (isSelected) {
            constexpr int segments = 20;
            const vec3 base(obj.pose[0],obj.pose[1]+.02f,obj.pose[2]);
            const float r = obj.npcRadius+.08f;
            for (int k = 0; k < segments; ++k) {
                const float a0 = 6.2831853f*float(k)/float(segments);
                const float a1 = 6.2831853f*float(k+1)/float(segments);
                ImVec2 p0,p1;
                if (project(base+vec3(std::cos(a0)*r,0.f,std::sin(a0)*r),p0) &&
                    project(base+vec3(std::cos(a1)*r,0.f,std::sin(a1)*r),p1)) {
                    draw->AddLine(p0,p1,IM_COL32(8,16,23,150),3.f);
                    draw->AddLine(p0,p1,color,1.8f);
                }
            }
            drawArrow(base,r+.40f,color);
        }
    }
    if (selected < 0) return;
    auto& o = objects[selected];
    if (dragging) {
        if (!ImGui::IsMouseDown(0)) {
            dragging = false;
            finishEdit();
        } else if (ImGui::IsMouseDragging(0) && (o.point() || std::abs(ray.y) > .02f)) {
            // Móvel anda no piso. Luz e som ficam no ar, perto da altura do olho, onde o plano do
            // piso foge para longe: andam no plano da tela e acompanham o cursor.
            float t = o.point() ? dot(anchor-view.eye,view.forward) : (anchor.y-view.eye.y)/ray.y;
            if (t > 0 && t < 80) {
                auto d = view.eye+ray*t-anchor;
                auto pose = start;
                for (int axis : {0,1,2}) {
                    if (axis == 1 && !o.point()) continue;
                    pose[axis] += d[axis];
                    if (snap) pose[axis] = std::round(pose[axis]*10.f)*.1f;
                }
                transform(o,pose);
            }
        }
    }
    if (!o.loose()) drawWireBox(extent(o),ImGui::GetColorU32(error ? warning : amber),1.4f);
}

void Editor::inspector(View& view) {
    const auto size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x-12,64},ImGuiCond_Always,{1,0});
    ImGui::SetNextWindowSize({284,0});
    ImGui::SetNextWindowSizeConstraints({284,0},{284,size.y-142});
    ImGui::Begin("##inspector",nullptr,(fixed & ~ImGuiWindowFlags_NoScrollbar) | ImGuiWindowFlags_AlwaysAutoResize);
    auto& o = objects[selected];
    ImGui::TextColored(amber,"INSPETOR   /   %s",o.isSwitch ? "Interruptor" : o.loose() ? o.resource.c_str() : o.name());
    ImGui::TextWrapped("%s",o.id.c_str());
    ImGui::TextDisabled("%s",o.room.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",o.resource.c_str());
    if (!o.isSwitch) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const auto* ownedLight = o.isLight ? ownLight(o.id) : nullptr;
    const bool freeLight = ownedLight && ownedLight->contains("name");
    if (o.isNpc || o.isEmpty || o.isSound || freeLight) {
        if (renameTargetId != o.id || renameSyncedName != o.resource) {
            renameTargetId = o.id;
            renameSyncedName = o.resource;
            std::strncpy(renameBuf,o.resource.c_str(),sizeof(renameBuf)-1);
            renameBuf[sizeof(renameBuf)-1] = '\0';
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Nome");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        const bool enterRename = ImGui::InputText("##nome_objeto",renameBuf,sizeof(renameBuf),
                                                  ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemDeactivatedAfterEdit() || enterRename) {
            std::string trimmed = renameBuf;
            auto first = trimmed.find_first_not_of(" \t\r\n");
            auto last = trimmed.find_last_not_of(" \t\r\n");
            if (first == std::string::npos) {
                error = true;
                message = "O nome do objeto não pode ficar vazio.";
                std::strncpy(renameBuf,o.resource.c_str(),sizeof(renameBuf)-1);
                renameBuf[sizeof(renameBuf)-1] = '\0';
            } else {
                trimmed = trimmed.substr(first,last-first+1);
                if (trimmed != o.resource) {
                    const char* section = o.isNpc ? "npcs" : o.isLight ? "lights" : o.isSound ? "sounds" : "objects";
                    draft.at(section).at(o.id)["name"] = trimmed;
                    o.resource = trimmed;
                    renameSyncedName = trimmed;
                    recordStudio();
                }
            }
        }
        ImGui::Spacing();
    }
    if (!o.point()) {
    constexpr struct { const char* key; const char* label; } categoryOptions[] = {
        {"", "Nenhuma"},
        {"npc", "NPC"},
        {"tv", "TV"},
        {"amplificador", "Amplificador"},
        {"gravador", "Gravador"},
    };
    std::string currentCategory;
    if (o.isNpc) {
        currentCategory = "npc";
    } else if (auto devs = draft.find("devices"); devs != draft.end() && devs->is_object()) {
        if (auto it = devs->find(o.id); it != devs->end() && it->is_string())
            currentCategory = it->get<std::string>();
    }
    const char* currentLabel = "Nenhuma";
    for (const auto& opt : categoryOptions) {
        if (currentCategory == opt.key) { currentLabel = opt.label; break; }
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Categoria");
    ImGui::SameLine(96);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##categoria",currentLabel)) {
        for (const auto& opt : categoryOptions) {
            const bool chosen = currentCategory == opt.key;
            if (ImGui::Selectable(opt.label,chosen) && !chosen) {
                const std::string target = opt.key;
                if (currentCategory == "npc" && DialoguePanel::hasDialogues(draft,o.id)) {
                    pendingCatId = o.id;
                    pendingCatTarget = target;
                    openCategoryConfirm = true;
                } else if (!o.isNpc && !o.isEmpty && target == "npc") {
                    error = true;
                    message = "Objetos com malha de cenário não podem receber a categoria NPC. Use 'Criar objeto'.";
                } else {
                    arrange({{"op","category"},{"id",o.id},{"category",target}},{});
                    ImGui::EndCombo();
                    ImGui::End();
                    return;
                }
            }
        }
        ImGui::EndCombo();
    }
    }
    if (o.isNpc) {
        ImGui::Spacing();
        const char* modelLabel = "Nenhum";
        if (actors && !o.npcModel.empty()) {
            if (const auto* info = actors->findCharacter(o.npcModel)) modelLabel = info->name.c_str();
            else modelLabel = o.npcModel.c_str();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Modelo 3D");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##modelo_3d",modelLabel)) {
            const bool noneSelected = o.npcModel.empty();
            if (ImGui::Selectable("Nenhum",noneSelected) && !noneSelected) {
                o.npcModel.clear();
                draft.at("npcs").at(o.id)["model"] = "";
                recordStudio();
            }
            if (actors) {
                for (const auto& info : actors->characters()) {
                    const bool chosen = o.npcModel == info.id;
                    if (ImGui::Selectable(info.name.c_str(),chosen) && !chosen) {
                        o.npcModel = info.id;
                        o.npcHeight = info.height;
                        o.npcRadius = info.radius;
                        auto& npc = draft.at("npcs").at(o.id);
                        npc["model"] = info.id;
                        npc["height"] = info.height;
                        npc["radius"] = info.radius;
                        recordStudio();
                    }
                }
            }
            ImGui::EndCombo();
        }
        auto& npc = draft.at("npcs").at(o.id);
        auto row = [](const char* label) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
        };
        static constexpr const char* poseNames[] = {
#define VENN_POSE(label, motion) label,
#include "poses.inc"
#undef VENN_POSE
        };
        const auto pose = npc.value("pose",std::string{});
        row("Pose");
        if (ImGui::BeginCombo("##pose_inicial",pose.empty() ? "Automática" : pose.c_str(),ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable("Automática",pose.empty()) && !pose.empty()) {
                npc.erase("pose");
                o.npcPose = ResidentMotion::Auto;
                recordStudio();
            }
            for (const char* name : poseNames) {
                if (!ImGui::Selectable(name,pose == name) || pose == name) continue;
                npc["pose"] = name;
                o.npcPose = *residentMotion(name);
                recordStudio();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Como ele está quando a casa abre. Um blueprint pode mudar depois.");
        float speed = npc.value("speed",NpcState::defaultSpeed);
        row("Ao andar");
        if (ImGui::DragFloat("##velocidade",&speed,.01f,.4f,2.5f,"%.2f m/s",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(speed)) {
            if (std::abs(speed-NpcState::defaultSpeed) < .005f) npc.erase("speed");
            else npc["speed"] = std::round(double(speed)*100)/100;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) recordStudio();
        std::map<int,std::string> voices; // Quem já usa cada voz.
        for (const auto& [id,other] : draft.at("npcs").items())
            if (const auto voice = other.find("voice_actor"); voice != other.end()) {
                auto& users = voices[voice->get<int>()];
                users += (users.empty() ? "" : ", ")+other.value("name",id);
            }
        const int voice = npc.value("voice_actor",-1);
        auto voiceLabel = [&](int index) {
            return "Voz "+std::to_string(index+1)+(voices.contains(index) ? " · "+voices.at(index) : std::string{});
        };
        row("Voz");
        if (ImGui::BeginCombo("##voz",voice < 0 ? "Sem voz" : voiceLabel(voice).c_str())) {
            auto choose = [&](int index) {
                if (index < 0) npc.erase("voice_actor");
                else npc["voice_actor"] = index;
                recordStudio();
            };
            if (ImGui::Selectable("Sem voz",voice < 0) && voice >= 0) choose(-1);
            int unused = 0;
            for (const auto& [index,users] : voices) {
                if (ImGui::Selectable(voiceLabel(index).c_str(),voice == index) && voice != index) choose(index);
                if (index == unused) ++unused;
            }
            if (unused < 255 && ImGui::Selectable("Nova voz")) choose(unused);
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("As gravações são achadas pela voz e pelo texto da fala. Sem voz, a fala sai só na legenda.");
        ImGui::Spacing();
        if (dialoguePanel.draw(draft,o.id)) recordStudio();
    } else if (o.isEmpty) {
        ImGui::TextWrapped("A categoria define o que o objeto é. NPC abre o modelo 3D e as falas.");
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::PushID(selected);
    for (const auto& f : fields) {
        if ((o.isNpc || o.isEmpty) && f.unit != "deg" && f.count != 3) continue;
        if (o.point() && f.count != 3) continue;
        ImGui::PushID(f.name.c_str());
        bool angle = f.unit == "deg";
        if (f.count == 3) ImGui::TextUnformatted("Posição na casa");
        for (uint32_t axis = 0; axis < f.count; ++axis) {
            ImGui::PushID(int(axis));
            ImGui::AlignTextToFramePadding();
            if (f.count == 3) ImGui::Text("  %c","XYZ"[axis]);
            else ImGui::TextUnformatted(angle ? "Giro Y" : "Escala");
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
            auto pose = o.pose;
            auto& value = pose[f.offset+axis];
            bool changed = ImGui::DragFloat("##valor",&value,angle ? .5f : .005f,f.low,f.high,
                angle ? "%.2f°" : f.unit == "m" ? "%.4f m" : "%.3f x",ImGuiSliderFlags_ClampOnInput);
            if (ImGui::IsItemActivated()) start = o.pose;
            if (changed && std::isfinite(value)) transform(o,pose);
            if (ImGui::IsItemDeactivatedAfterEdit()) finishEdit();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s  /  Ctrl + clique para digitar",f.name.c_str());
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    ImGui::Spacing();
    ImGui::Checkbox("Grade ao arrastar: 10 cm",&snap);
    ImGui::Separator();
    ImGui::TextDisabled("Arraste na cena para mover.");
    ImGui::TextDisabled("Ctrl + clique para digitar.");
    ImGui::Spacing();
    if (ImGui::Button("Focar  [F]",{110,28})) focus(view);
    ImGui::SameLine();
    ImGui::BeginDisabled(o.pose == o.saved);
    if (ImGui::Button("Restaurar",{-1,28})) {
        start = o.pose;
        transform(o,o.saved);
        finishEdit();
    }
    ImGui::EndDisabled();
    if (ImGui::Button("Duplicar",{-1,28})) {
        arrange({{"op","duplicate"},{"id",o.id},{"offset",{0.35,0.0,0.0}}},{});
        ImGui::End();
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Button,{.36f,.17f,.14f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.50f,.21f,.16f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.29f,.12f,.10f,1});
    const char* removeLabel = o.loose() ? "Apagar" : "Apagar do mapa";
    const bool planted = o.isLight && !ownedLight;
    ImGui::BeginDisabled(planted);
    bool remove = ImGui::Button(removeLabel,{-1,28});
    ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",planted ? "Esta luz pertence à planta. Para apagá-la, use potência 0." :
                               o.loose() ? "Remove este objeto da cena." :
                               "Remove só este modelo da cena. A biblioteca mantém o recurso.");
    }
    if (remove) {
        arrange({{"op","remove"},{"id",o.id}},{});
        ImGui::End();
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    }
    if (o.isEmpty) {
        ImGui::End();
        return;
    }
    if (o.isSound) {
        auto& item = draft.at("sounds").at(o.id);
        bool changed = false;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Som");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        const auto current = item.at("clip").get<std::string>();
        if (ImGui::BeginCombo("##clipe",clips.value(current,current).c_str())) {
            for (const auto& [clip,label] : clips.items())
                if (ImGui::Selectable(label.get_ref<const std::string&>().c_str(),clip == current) && clip != current) {
                    item["clip"] = clip;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        auto drag = [&](const char* key, const char* label, const char* format, float step, float low, float high) {
            ImGui::PushID(key);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(96);
            ImGui::SetNextItemWidth(-1);
            float value = item.at(key);
            if (ImGui::DragFloat("##valor",&value,step,low,high,format,ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
                item[key] = value;
                changed = true;
            }
            ImGui::PopID();
        };
        drag("volume","Volume","%.2f",.005f,0,1);
        drag("range","Alcance","%.1f m",.05f,.5f,32);
        ImGui::TextWrapped("Paredes e portas fechadas abafam o som. O círculo mostra até onde ele chega sem obstáculo.");
        if (changed) request("show",house);
        ImGui::End();
        return;
    }
    if (o.isLight) {
        auto* own = ownLight(o.id);
        const auto* fixed = lightOverride(o.id);
        const bool direct = own && !fixed;
        Json settings = direct ? *own : fixed ? *fixed : Json::object();
        // Potência é obrigatória no registro próprio: restaurar volta ao valor de criação.
        const Json created{{"power",1.0}};
        if (Finishes::light(settings,direct ? created : entities.at(o.id),o.light != mesh.room->mainLight)) {
            if (direct) {
                if (!settings.contains("power")) settings["power"] = created.at("power");
                *own = std::move(settings);
            } else overrideLight(o.id,std::move(settings));
            request("show",house);
            ImGui::End();
            return;
        }
        ImGui::Spacing();
        ImGui::Separator();
    }
    if (o.isNpc) {
        graph.inspector(draft,entities,o.id);
        ImGui::End();
        return;
    }
    if (o.instance >= 0) {
        auto& item = draft.at("instances").at(o.id);
        bool solid = item.at("solid");
        if (ImGui::Checkbox("Colisão",&solid)) item["solid"] = solid;
        ImGui::SameLine();
        bool light = item.contains("light");
        if (ImGui::Checkbox("Emitir luz",&light)) {
            if (light) item["light"] = {{"offset",{0,1,0}},{"power",1.2}};
            else item.erase("light");
            if (!request("restore",house)) draft = checkpoint;
            ImGui::End();
            return;
        }
    }
    if (!o.isSwitch && !o.isLight) {
        const auto chosen = Json::json_pointer("/acoustics")/o.id;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Som");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("De que o objeto é feito para o som: o quanto ele abafa.");
        ImGui::SameLine(96);
        if (const auto material = Finishes::soundMaterial(draft.contains(chosen) ? draft.at(chosen) : Json{})) {
            if (!material->empty()) draft[chosen] = *material;
            else {
                draft.at("acoustics").erase(o.id);
                if (draft.at("acoustics").empty()) draft.erase("acoustics");
            }
            request("show",house);
            ImGui::End();
            return;
        }
    }
    graph.inspector(draft,entities,o.id);
    ImGui::End();
}

void Editor::draw(View& view) {
    auto& io = ImGui::GetIO();
    auto size = io.DisplaySize;
    auto pressed = [&](ImGuiKey key) {
        return !io.WantCaptureKeyboard && !dragging && ImGui::IsKeyPressed(key,false);
    };
    const bool escape = pressed(ImGuiKey_Escape);
    if (pending && ImGui::GetTime() >= nextCheck && !dragging && !ImGui::IsAnyItemActive()) {
        nextCheck = ImGui::GetTime()+.25;
        if (request("ready",house)) {
            pending = false;
            request("show",house);
        }
    }
#ifdef VIGILIA_DEVELOPMENT
    if (mode == Editing && pressed(ImGuiKey_F8)) request("shaders",house);
    constexpr auto shaderHint = "F8 recarregar shaders    ";
#else
    constexpr auto shaderHint = "";
#endif
    const bool modified = dirty();
    bool reload = false;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{9,6});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{14,12});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{8,6});
    ImGui::PushStyleColor(ImGuiCol_Button,{.16f,.24f,.26f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.29f,.38f,.39f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.42f,.31f,.21f,1});
    ImGui::PushStyleColor(ImGuiCol_Header,{.35f,.25f,.17f,1});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered,{.24f,.32f,.33f,1});
    ImGui::PushStyleColor(ImGuiCol_HeaderActive,{.39f,.29f,.2f,1});
    ImGui::SetNextWindowPos({0,0});
    ImGui::SetNextWindowSize({size.x,52});
    ImGui::Begin("##toolbar",nullptr,fixed);
    ImGui::AlignTextToFramePadding();
    // O título cede lugar aos botões quando a janela é estreita.
    const float titled = district.empty() ? 1130.f : 1210.f;
    if (size.x >= titled || mode != Editing)
        ImGui::TextColored(amber,"UmbraCore  /  %s",mode == Editing ? "EDITOR 3D" : mode == Paused ? "PAUSA" : "EM JOGO");
    if (mode == Editing) {
        if (size.x >= titled) ImGui::SameLine(232);
        ImGui::BeginDisabled(dragging);
        bool undo = cursor || (!modified && undos);
        bool redo = cursor < edits.size() || (!modified && redos);
        ImGui::BeginDisabled(!undo);
        if (ImGui::Button("Desfazer") || (undo && io.KeyCtrl && pressed(ImGuiKey_Z))) history(false);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!redo);
        if (ImGui::Button("Refazer") || (redo && io.KeyCtrl && pressed(ImGuiKey_Y))) history(true);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reabrir")) reload = true;
        ImGui::SameLine();
        if (ImGui::Button(panel == Library || panel == Blueprints ? "Cena 3D" : "Biblioteca"))
            panel = panel == Library || panel == Blueprints ? SceneList : Library;
        ImGui::SameLine();
        if (ImGui::Button(panel == Plan ? "Cena 3D" : "Planta")) panel = panel == Plan ? SceneList : Plan;
        ImGui::SameLine();
        if (ImGui::Button(panel == Surface ? "Cena 3D" : "Materiais")) panel = panel == Surface ? SceneList : Surface;
        if (!district.empty()) {
            ImGui::SameLine();
            if (ImGui::Button(panel == Lots ? "Cena 3D" : "Bairro")) panel = panel == Lots ? SceneList : Lots;
        }
        ImGui::SameLine();
        if (ImGui::Button("Criar objeto")) {
            vec3 p;
            if (spawnPoint(view,p)) {
                vec3 dir(view.forward.x,0.f,view.forward.z);
                const float len = glm::length(dir);
                dir = len > 1e-4f ? dir/len : vec3(0.f,0.f,1.f);
                const float yaw = glm::degrees(std::atan2(-dir.x,-dir.z));
                arrange({{"op","create_object"},{"position",{p.x,p.y,p.z}},{"yaw",yaw}},p);
                panel = SceneList;
            } else message = "Nenhum piso visível dentro de um cômodo à frente da câmera; gire ou aproxime a câmera.";
        }
        ImGui::SameLine(size.x-345);
        ImGui::BeginDisabled(!modified);
        if (ImGui::Button("Validar")) request("preview",house);
        ImGui::SameLine();
        if (ImGui::Button("Salvar  Ctrl+S") || (modified && io.KeyCtrl && pressed(ImGuiKey_S))) request("apply",house);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,amber);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{1,.83f,.57f,1});
        ImGui::PushStyleColor(ImGuiCol_Text,{.06f,.09f,.1f,1});
        if ((ImGui::Button("Jogar  F5",{-1,0}) || pressed(ImGuiKey_F5)) &&
            request("preview",house)) mode = Playing;
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        if (escape && !(panel == Blueprints && graph.cancelConnection()) &&
            !(panel == Plan && plan.cancelInteraction()) && !(panel == Lots && lots.cancelInteraction())) {
            if (panel != SceneList) panel = SceneList;
            else closing = true;
        }
    } else {
        ImGui::SameLine(234);
        ImGui::Text("Casa %s   /   Teste sem gravação",houses[house].c_str());
        ImGui::SameLine(size.x-330);
        if (ImGui::Button(mode == Paused ? "Retomar  F6" : "Pausar  F6",{150,0}) || pressed(ImGuiKey_F6))
            mode = mode == Paused ? Playing : Paused;
        ImGui::SameLine();
        if (ImGui::Button("Parar  Esc",{-1,0}) || escape || closing) {
            mode = Editing;
            if (!sheet.at("damage").at("hits").empty())
                request("construct",house,{{"op","resetDamage"}});
        }
    }
    ImGui::End();

    if (mode == Editing) {
        ImGui::SetNextWindowPos({12,64});
        float width = panel == SceneList ? 248.f : panel == Library ? 360.f : panel == Surface ? 400.f : size.x-24;
        ImGui::SetNextWindowSize({width,size.y-142});
        ImGui::Begin("##hierarchy",nullptr,fixed);
        if (panel == Plan) {
            auto action = plan.draw(sheet,view);
            if (!action.is_null() && request("construct",house,action)) recordStudio();
        } else if (panel == Surface) {
            if (Finishes::draw(draft,layers,houses[house])) request("show",house);
        } else if (panel == Lots) {
            const auto action = lots.draw(district,!modified);
            if (!action.is_null()) {
                if (action.at("op") == "open") {
                    const auto at = std::ranges::find(houses,action.at("id").get_ref<const std::string&>());
                    if (request("reload",uint32_t(at-houses.begin()))) panel = SceneList;
                } else request("district",house,action);
            }
        } else if (panel != SceneList) {
            ImGui::TextColored(amber,"BIBLIOTECA");
            ImGui::SameLine();
            if (ImGui::Button(panel == Blueprints ? "Recursos" : "Blueprints"))
                panel = panel == Blueprints ? Library : Blueprints;
            ImGui::Separator();
            if (panel == Blueprints) graph.draw(draft,types);
            else {
                auto action = library.draw(catalog,draft,selection);
                if (!action.is_null()) {
                    vec3 p = view.eye+view.forward*2.f;
                    if (auto* zone = mesh.room->zone(view.eye)) p.y = zone->floor;
                    arrange(std::move(action),p);
                }
            }
        } else {
        ImGui::TextColored(amber,"CENA  /  %s",source.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Casa");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        ImGui::BeginDisabled(modified || houses.size() < 2);
        if (ImGui::BeginCombo("##casa",houses[house].c_str())) {
            for (uint32_t i = 0; i < houses.size(); ++i)
                if (ImGui::Selectable(houses[i].c_str(),house == i) && i != house) request("reload",i);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (modified && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Salve ou descarte as alterações antes de trocar de casa.");
        auto choose = [](const char* text, const char* id, int& value, std::span<const char* const> options) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(text);
            ImGui::SameLine(64);
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo(id,&value,options.data(),int(options.size()));
        };
        choose("Hora","##hora",preview.period,periods);
        choose("Clima","##clima",preview.sky,skies);
        ImGui::Checkbox("Acender todas",&preview.lights);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Só para olhar a cena. Desligado, mostra as luzes como o jogo começa.");
        ImGui::Checkbox("Abrir portas",&preview.doors);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Só para olhar a cena e a luz que passa. O jogo começa com as portas fechadas.");
        const auto& unavailable = renderer->upscaleUnavailable();
        if (!unavailable.empty()) preview.upscale = 0;
        ImGui::BeginDisabled(!unavailable.empty());
        choose("DLSS","##dlss",preview.upscale,upscaleNames);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s",unavailable.empty() ? upscaleCredit : unavailable.c_str());
        auto create = [&](const char* label, const char* op, float height, float width) {
            if (!ImGui::Button(label,{width,0})) return;
            vec3 p;
            if (spawnPoint(view,p)) arrange({{"op",op},{"position",{p.x,p.y+height,p.z}}},p);
            else message = "Nenhum piso visível dentro de um cômodo à frente da câmera; gire ou aproxime a câmera.";
        };
        create("Criar luz","create_light",2.2f,(ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
        ImGui::SameLine();
        create("Criar som","create_sound",1.f,-1);
        // Dica curta: a versão longa só entra se couber na largura disponível do campo.
        constexpr const char* longHint = "Objeto, modelo ou NPC";
        const float fieldWidth = ImGui::GetContentRegionAvail().x-2*ImGui::GetStyle().FramePadding.x;
        const char* hint = ImGui::CalcTextSize(longHint).x <= fieldWidth ? longHint : "Buscar";
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##buscar",hint,filter,sizeof(filter));
        ImGui::TextDisabled("Ctrl + clique: agrupar (%zu)",selection.size());
        ImGui::Spacing();
        ImGui::BeginChild("##objects");
        std::string_view room;
        for (size_t i = 0; i < objects.size(); ++i) {
            const auto& o = objects[i];
            if (i < bakedCount && mesh.batches[o.range.batch].removed()) continue;
            if (*filter && !strcasestr(o.path.c_str(),filter) && !strcasestr(o.room.c_str(),filter) &&
                !strcasestr(o.resource.c_str(),filter)) continue;
            if (o.room != room) {
                room = o.room;
                ImGui::Spacing();
                ImGui::PushTextWrapPos();
                ImGui::TextDisabled("%s",o.room.c_str());
                ImGui::PopTextWrapPos();
                ImGui::Separator();
            }
            ImGui::PushID(int(i));
            bool chosen = o.isSwitch || o.loose() ? int(i) == selected : std::ranges::find(selection,o.id) != selection.end();
            const char* label = o.isSwitch ? o.path.c_str() : o.loose() ? o.resource.c_str() : o.name();
            if (ImGui::Selectable(label,chosen,ImGuiSelectableFlags_AllowDoubleClick)) {
                select(int(i),io.KeyCtrl);
                reveal = false;
                if (ImGui::IsMouseDoubleClicked(0)) focus(view);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s/%s\n%s",houses[house].c_str(),o.path.c_str(),o.resource.c_str());
            if (reveal && selected == int(i)) ImGui::SetScrollHereY();
            if (o.pose != o.saved) {
                ImGui::SameLine(168);
                ImGui::TextColored(amber,"*");
            }
            ImGui::PopID();
        }
        reveal = false;
        ImGui::EndChild();
        }
        ImGui::End();
        if (panel == SceneList || panel == Library) {
            viewport(view);
            if (selected >= 0) inspector(view);
        }
        if (ImGui::IsMouseReleased(0) || ImGui::IsKeyPressed(ImGuiKey_Enter,false)) recordStudio();

        ImGui::SetNextWindowPos({0,size.y-66});
        ImGui::SetNextWindowSize({size.x,66});
        ImGui::Begin("##status",nullptr,fixed);
        ImGui::TextColored(error ? warning : amber,"%s",dirty() ? "Não salvo" : "Em disco");
        ImGui::SameLine(132);
        if (error) {
            ImGui::PushStyleColor(ImGuiCol_Text,warning);
            if (ImGui::BeginChild("##diagnostico")) ImGui::TextWrapped("%s",message.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else {
            if (!message.empty()) ImGui::TextUnformatted(message.c_str());
            else if (pending) ImGui::TextUnformatted("Preparando geometria e luz indireta. A vista 3D ainda mostra a versão anterior.");
            else if (panel == Plan) ImGui::TextUnformatted("Planta em metros. O teste de dano não é salvo.");
            else if (panel == Surface) ImGui::TextUnformatted("O acabamento não altera a resistência estrutural.");
            else if (panel == Lots) ImGui::TextUnformatted("Lotes em metros, vistos de cima.");
            else if (selected < 0) ImGui::TextUnformatted("Selecione um modelo na lista ou na cena.");
            else ImGui::TextUnformatted("Arraste o modelo na cena ou ajuste as medidas no inspetor.");
            if (pending && !message.empty()) ImGui::TextDisabled("Preparando geometria e luz indireta...");
            else if (panel == Blueprints) ImGui::TextDisabled("%sCtrl+Z/Y histórico    Esc cancelar ligação ou voltar à cena",shaderHint);
            else if (panel == Plan || panel == Lots) ImGui::TextDisabled("%sRoda: zoom    Botão central: deslocar    Ctrl+Z/Y: histórico    Esc: cancelar ou voltar",shaderHint);
            else ImGui::TextDisabled("%sWASD voar    Q/E altura    Mouse direito olhar    F focar    Esc voltar ou sair",shaderHint);
        }
        ImGui::End();
    }
    constexpr const char* leave = "Sair do editor?";
    constexpr const char* discard = "Reabrir a cena?";
    constexpr const char* confirmCategory = "Confirmar troca de categoria";
    if (openCategoryConfirm) {
        ImGui::OpenPopup(confirmCategory);
        openCategoryConfirm = false;
    }
    ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
    if (ImGui::BeginPopupModal(confirmCategory,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Este NPC possui falas cadastradas.");
        ImGui::TextUnformatted("Trocar de categoria vai apagar as falas deste objeto.");
        ImGui::Spacing();
        if (ImGui::Button("Cancelar")) {
            pendingCatId.clear();
            pendingCatTarget.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,{.45f,.18f,.14f,1});
        if (ImGui::Button("Trocar e apagar falas")) {
            const std::string id = std::move(pendingCatId);
            const std::string target = std::move(pendingCatTarget);
            pendingCatId.clear();
            pendingCatTarget.clear();
            arrange({{"op","category"},{"id",id},{"category",target}},{});
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::EndPopup();
    }
    if (closing || reload) {
        if (dirty()) ImGui::OpenPopup(closing ? leave : discard);
        else if (closing) quit = true;
        else request("reload",house);
        closing = false;
    }
    for (auto title : {leave,discard}) {
        ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
        if (ImGui::BeginPopupModal(title,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Há alterações não salvas nesta casa.");
            ImGui::Spacing();
            if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (ImGui::Button("Descartar")) {
                ImGui::CloseCurrentPopup();
                if (title == leave) quit = true;
                else request("reload",house);
            }
            if (title == leave) {
                ImGui::SameLine();
                if (ImGui::Button("Salvar e sair")) {
                    ImGui::CloseCurrentPopup();
                    quit = request("apply",house);
                }
            }
            ImGui::EndPopup();
        }
    }
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(3);
}
} // namespace venn
