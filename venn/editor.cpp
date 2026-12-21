#include "editor.hpp"
#include "renderer.hpp"
#include <imgui.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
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

void Editor::open(Renderer& target) {
    renderer = &target;
    source = text();
    houses.resize(integer());
    for (auto& h : houses) h = text();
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
    if (house != 0 && houses.size() == 1) throw std::runtime_error("Casa inválida");
    house = integer();
    undos = integer();
    redos = integer();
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
            o.pose = npcPose(item);
            o.saved = hasSavedNpcs && saved.at("npcs").contains(id) ? npcPose(saved.at("npcs").at(id)) : o.pose;
        }
    }
    auto find = [&](const std::string& id) {
        if (!entities.contains(id)) return -1;
        auto it = std::ranges::find(objects,id,&Object::id);
        return it == objects.end() ? -1 : int(it-objects.begin());
    };
    selected = find(current);
    std::erase_if(selection,[&](const auto& id) { return find(id) < 0; });
    if (!data.at("created").empty()) {
        selection = data.at("created").get<std::vector<std::string>>();
        selected = find(selection.front());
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
            message = "Modelo duplicado. Ctrl+Z para desfazer; Ctrl+S publica.";
        } else {
            message = op == "remove" ? "Modelo apagado do mapa. Ctrl+Z para desfazer." :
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
              action == "undo" ? "Gravação desfeita." : action == "redo" ? "Gravação refeita." : "Cena recarregada.";
    return true;
}

void Editor::transform(Object& o, const Pose& pose) {
    if (pose == o.pose) return;
    if (o.isNpc) {
        o.pose = pose;
        return;
    }
    if (o.instance >= 0) {
        auto& studio = *mesh.studio;
        auto& instance = studio.instances[o.instance];
        instance.place({pose[0],pose[1],pose[2]},pose[3],pose[4],studio.models[instance.model]);
        studio.changed = true;
        o.pose = pose;
        for (auto& dev : studio.devices) {
            if (dev.id == o.id) {
                const float half = glm::radians(pose[3]) * .5f;
                dev.position = {pose[0],pose[1],pose[2]};
                dev.yaw = pose[3];
                dev.rotation = {0.f,std::sin(half),0.f,std::cos(half)};
                dev.scale = glm::vec3{pose[4]};
                break;
            }
        }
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
    if (o.lamp) mesh.lamp = place(bakedLamp);
    if (mesh.studio) {
        for (auto& dev : mesh.studio->devices) {
            if (dev.id == o.id) {
                const float half = glm::radians(pose[3]) * .5f;
                dev.position = target;
                dev.yaw = pose[3];
                dev.rotation = {0.f,std::sin(half),0.f,std::cos(half)};
                dev.scale = glm::vec3{pose[4]};
                break;
            }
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

void Editor::finishEdit() {
    const auto& o = objects[selected];
    if (start == o.pose) return;
    if (o.isNpc) {
        auto& item = draft.at("npcs").at(o.id);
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
    if (index >= 0 && !objects[index].isSwitch && !objects[index].isNpc) {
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
        for (size_t i = bakedCount; i < objects.size(); ++i)
            if (intersects(extent(objects[i]),view.eye,ray,depth)) hit = int(i);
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
    for (size_t i = bakedCount; i < objects.size(); ++i) {
        const auto& npc = objects[i];
        if (!npc.isNpc) continue;
        const bool isSelected = int(i) == selected;
        const ImU32 color = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(115,212,218,220);
        drawWireBox(extent(npc),color,isSelected ? 1.8f : 1.2f);
        const float angle = glm::radians(npc.pose[3]);
        const vec3 facing(std::sin(angle),0.f,std::cos(angle));
        const vec3 side(std::cos(angle),0.f,-std::sin(angle));
        const vec3 origin(npc.pose[0],npc.pose[1]+npc.npcHeight*.65f,npc.pose[2]);
        const vec3 tip = origin+facing*(npc.npcRadius+.45f);
        const vec3 leftWing = tip-facing*.16f+side*.1f;
        const vec3 rightWing = tip-facing*.16f-side*.1f;
        ImVec2 a,b,c,d;
        if (project(origin,a) && project(tip,b)) {
            draw->AddLine(a,b,IM_COL32(8,16,23,155),3.2f);
            draw->AddLine(a,b,color,1.8f);
            if (project(leftWing,c)) draw->AddLine(b,c,color,1.6f);
            if (project(rightWing,d)) draw->AddLine(b,d,color,1.6f);
        }
    }
    if (selected < 0) return;
    auto& o = objects[selected];
    if (dragging) {
        if (!ImGui::IsMouseDown(0)) {
            dragging = false;
            finishEdit();
        } else if (ImGui::IsMouseDragging(0) && std::abs(ray.y) > .02f) {
            float t = (anchor.y-view.eye.y)/ray.y;
            if (t > 0 && t < 80) {
                auto d = view.eye+ray*t-anchor;
                auto pose = start;
                pose[0] += d.x;
                pose[2] += d.z;
                if (snap) {
                    pose[0] = std::round(pose[0]*10.f)*.1f;
                    pose[2] = std::round(pose[2]*10.f)*.1f;
                }
                transform(o,pose);
            }
        }
    }
    if (!o.isNpc) drawWireBox(extent(o),ImGui::GetColorU32(error ? warning : amber),1.4f);
}

void Editor::inspector(View& view) {
    const auto size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x-12,64},ImGuiCond_Always,{1,0});
    ImGui::SetNextWindowSize({284,0});
    ImGui::SetNextWindowSizeConstraints({284,0},{284,size.y-142});
    ImGui::Begin("##inspector",nullptr,(fixed & ~ImGuiWindowFlags_NoScrollbar) | ImGuiWindowFlags_AlwaysAutoResize);
    auto& o = objects[selected];
    ImGui::TextColored(amber,"INSPETOR   /   %s",o.isSwitch ? "Interruptor" : o.isNpc ? o.resource.c_str() : o.name());
    ImGui::TextWrapped("%s",o.id.c_str());
    ImGui::TextDisabled("%s",o.room.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",o.resource.c_str());
    if (!o.isSwitch) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::PushID(selected);
    for (const auto& f : fields) {
        if (o.isNpc && f.unit != "deg" && f.count != 3) continue;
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
    if (!o.isNpc) {
        if (ImGui::Button("Duplicar",{-1,28})) {
            arrange({{"op","duplicate"},{"id",o.id},{"offset",{0.35,0.0,0.0}}},{});
            ImGui::End();
            return;
        }
        ImGui::PushStyleColor(ImGuiCol_Button,{.36f,.17f,.14f,1});
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.50f,.21f,.16f,1});
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.29f,.12f,.10f,1});
        bool remove = ImGui::Button("Apagar do mapa",{-1,28});
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove só este modelo da cena. A biblioteca mantém o recurso.");
        if (remove) {
            arrange({{"op","remove"},{"id",o.id}},{});
            ImGui::End();
            return;
        }
        ImGui::Spacing();
        ImGui::Separator();
        constexpr struct { const char* key; const char* label; } deviceOptions[] = {
            {"", "Nenhum"},
            {"tv", "TV"},
            {"amplificador", "Amplificador"},
            {"gravador", "Gravador"},
        };
        std::string currentKind;
        if (auto devs = draft.find("devices"); devs != draft.end() && devs->is_object()) {
            if (auto it = devs->find(o.id); it != devs->end() && it->is_string())
                currentKind = it->get<std::string>();
        }
        const char* currentLabel = "Nenhum";
        for (const auto& opt : deviceOptions) {
            if (currentKind == opt.key) { currentLabel = opt.label; break; }
        }
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("Aparelho",currentLabel)) {
            for (const auto& opt : deviceOptions) {
                const bool chosen = currentKind == opt.key;
                if (ImGui::Selectable(opt.label,chosen) && !chosen) {
                    if (opt.key[0] == '\0') {
                        if (auto devs = draft.find("devices"); devs != draft.end() && devs->is_object()) {
                            devs->erase(o.id);
                            if (devs->empty()) draft.erase("devices");
                        }
                    } else {
                        if (!draft.contains("devices") || !draft.at("devices").is_object())
                            draft["devices"] = Json::object();
                        draft["devices"][o.id] = opt.key;
                    }
                    recordStudio();
                }
            }
            ImGui::EndCombo();
        }
    }
    }
    if (o.isNpc) {
        ImGui::Spacing();
        if (dialoguePanel.draw(draft,o.id)) recordStudio();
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
    if (size.x >= 1130 || mode != Editing)
        ImGui::TextColored(amber,"UmbraCore  /  %s",mode == Editing ? "EDITOR 3D" : mode == Paused ? "PAUSA" : "EM JOGO");
    if (mode == Editing) {
        if (size.x >= 1130) ImGui::SameLine(208);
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
            !(panel == Plan && plan.cancelInteraction())) {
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
            if (Finishes::draw(draft,entities,layers,houses[house])) request("show",house);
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
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##buscar","Modelo, interruptor ou NPC",filter,sizeof(filter));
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
            bool chosen = (o.isSwitch || o.isNpc) ? int(i) == selected : std::ranges::find(selection,o.id) != selection.end();
            const char* label = o.isSwitch ? o.path.c_str() : o.isNpc ? o.resource.c_str() : o.name();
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
            else if (selected < 0) ImGui::TextUnformatted("Selecione um modelo na lista ou na cena.");
            else ImGui::TextUnformatted("Arraste o modelo na cena ou ajuste as medidas no inspetor.");
            if (pending && !message.empty()) ImGui::TextDisabled("Preparando geometria e luz indireta…");
            else if (panel == Blueprints) ImGui::TextDisabled("%sCtrl+Z/Y histórico    Esc cancelar ligação ou voltar à cena",shaderHint);
            else if (panel == Plan) ImGui::TextDisabled("%sRoda: zoom    Botão central: deslocar    Ctrl+Z/Y: histórico    Esc: cancelar ou voltar",shaderHint);
            else ImGui::TextDisabled("%sWASD voar    Q/E altura    Mouse direito olhar    F focar    Esc voltar ou sair",shaderHint);
        }
        ImGui::End();
    }
    constexpr const char* leave = "Sair do editor?";
    constexpr const char* discard = "Reabrir a cena?";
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
