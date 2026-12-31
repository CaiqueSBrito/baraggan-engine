#include "editor.hpp"
#include "../world/region_packet.hpp"
#include "../ui/editor_ui.hpp"
#include "../actors/actors.hpp"
#include "../blueprint/blueprint.hpp"
#include "../animation/motion.hpp"
#include "../render/renderer.hpp"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>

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

// Corpos e lajes a até 2,5 m do ponto do piso: quem move um móvel ou uma porta ali muda este número.
uint64_t sceneAround(const Room& room, vec3 feet) {
    constexpr float reach = 2.5f;
    const vec2 at{feet.x, feet.z};
    std::vector<int> bodies, slabs;
    room.bodiesNear(at, at, reach, bodies); // Cada corpo uma vez, em ordem.
    room.slabsAlong(at, at, reach, [&](int i) { slabs.push_back(i); return false; });
    std::ranges::sort(slabs);
    slabs.erase(std::unique(slabs.begin(), slabs.end()), slabs.end());
    size_t hash = 0;
    const auto mix = [&](const void* bytes, size_t size) {
        hash = hash*1000003u ^ std::hash<std::string_view>{}(std::string_view(static_cast<const char*>(bytes), size));
    };
    for (const int i : bodies) {
        mix(&room.bodies[size_t(i)], sizeof(Body));
        const uint8_t gone = size_t(i) < room.removed.size() ? room.removed[size_t(i)] : 0;
        mix(&gone, 1);
    }
    for (const int i : slabs) mix(&room.slabs[size_t(i)], sizeof(NavSlab));
    return hash;
}

// Origem de um comando em Problemas: o próximo do mesmo tipo que der certo resolve o erro anterior.
std::string origin(std::string_view command, const nlohmann::json& operation) {
    if (command == "apply" || command == "preview") return "cena/salvar";
    if (command == "arrange") return "cena/"+operation.at("op").get_ref<const std::string&>();
    if (command == "construct") return "cena/planta";
    if (command == "district") return "cena/bairro";
    if (command == "restore" || command == "undo" || command == "redo") return "cena/histórico";
    if (command == "show") return "vista";
    if (command == "occurrence") return "ocorrência/"+operation.at("op").get_ref<const std::string&>();
    if (command == "species")
        return operation.contains("consulta") ? "criatura/consulta/"+operation.at("id").get_ref<const std::string&>() :
                                                "criatura/"+operation.at("op").get_ref<const std::string&>();
    if (command == "cast") return "elenco/"+operation.at("op").get_ref<const std::string&>();
    if (command == "animation") return "animação/"+operation.at("op").get_ref<const std::string&>();
    if (command == "intelligence") return "inteligencia/"+operation.at("op").get_ref<const std::string&>();
    if (command.starts_with("world-")) return "cena/relevo";
    return std::string(command);
}
// A resposta pode demorar durante a validação de outro bairro. Atenda ao
// sistema sem consumir entradas nem reentrar no editor no meio da troca.
size_t transferEditor(ipc::Socket& channel, void* input, const char* output, size_t size) {
    for (;;) {
        const auto result = input ? channel.receive(input, size) : channel.send(output, size);
        if (result.state == ipc::State::Data) return result.bytes;
        if (result.state == ipc::State::Interrupted) continue;
        if (result.state != ipc::State::WouldBlock)
            throw std::runtime_error("Conexão de autoria interrompida");
        bool readable{}, writable{};
        const int ready = channel.wait(input != nullptr, output != nullptr, 50, readable, writable);
        if (ready < 0) throw std::runtime_error("Falha ao aguardar o canal de autoria");
        if (!ready) SDL_PumpEvents();
    }
}
} // namespace

Editor::Editor(ipc::Socket connection) : channel(std::move(connection)) {
    workspace.load();
}

void Editor::read(void* data, size_t size) {
    auto* bytes = static_cast<char*>(data);
    while (size) {
        if (firstByte == lastByte) {
            if (size >= input.size()) {
                const auto n = transferEditor(channel, bytes, nullptr, size);
                bytes += n;
                size -= n;
                continue;
            }
            lastByte = transferEditor(channel, input.data(), nullptr, input.size());
            firstByte = 0;
        }
        const size_t n = std::min(size, lastByte - firstByte);
        std::memcpy(bytes, input.data() + firstByte, n);
        firstByte += n;
        bytes += n;
        size -= n;
    }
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

void Editor::setActors(Actors* target) {
    actors = target;
    fallen.reset();
    fallKeys.clear();
    fallWaiting.clear();
    if (target) fallen.emplace(*target);
}
void Editor::setMovements(Json movements) {
    projectMovements = std::move(movements);
    movementsChanged = true;
}

void Editor::poseActors(const View& view, float dt) {
    if (!actors) return;
    // Arrastar, desfazer e recarregar passam todos por aqui.
    static const Json none = Json::object();
    const auto motion = draft.find("motion");
    if (const Json& chosen = motion == draft.end() ? none : *motion; movementsChanged || chosen != profiles) {
        movementsChanged = false;
        profiles = chosen;
        Json table = chosen;
        for (const auto& [id,movement] : projectMovements.items()) {
            auto& definition = table["@"+id] = movement;
            definition.erase("uses");
        }
        try { actors->setMotion(table); }
        catch (const venn::motion::ProfilesError& error) { notify(error.what()); }
    }
    auto& show = rehearsal;
    if (show.running && ImGui::GetFrameCount()-show.frame > 1) {
        show.running = false;
        show.cut = true;
    }
    const bool cut = std::exchange(show.cut,false);
    const bool stepped = show.running && !cut && movementPanel.stepRequested();
    const float actorDt = !show.running || cut ? dt
                        : stepped              ? MovementPanel::StepSeconds
                                               : dt * movementPanel.timeScale();
    if (show.running && !cut) show.seconds += actorDt;
    std::vector<PlacedActor> placed;
    npcMarks.clear();
    npcMarks.reserve(objects.size()); // `placed` aponta para estas listas: não podem realocar no quadro.
    bool present = false; // Quem ensaia está na planta, e não só no elenco.
    for (const auto& o : objects) {
        if (!o.isNpc || o.npcModel.empty()) continue;
        const auto& npc = draft.at("npcs").at(o.id);
        npcMarks.push_back(npc.contains("marks") ? marksOf(npc.at("marks")) : MarkList{});
        const vec3 at{o.pose[0],o.pose[1],o.pose[2]};
        if (o.id == show.id) {
            present = true;
            if (cut) continue;
            if (show.running) {
                placed.push_back(rehearse(o.id,o.npcModel,at,Posture::Normal,show.seconds,show.state));
                placed.back().marks = npcMarks.back();
                continue;
            }
        }
        if (!hidden.count(o.id)) {
            const float yaw = glm::radians(o.pose[3]);
            const vec3 push = o.npcPose == ResidentMotion::Fall ? pushOf(yaw,npc) : vec3{};
            PlacedActor actor{o.id,o.npcModel,at,yaw,false,0,o.npcPose,-1.f,Posture::Normal,faceOf(npc),npcMarks.back(),push};
            actor.gesture = gestureNamed(npc.value("gesture",std::string{})).value_or(Gesture::Auto);
            // O assento do pacote vale só se o NPC está no mesmo ponto; durante o arraste, o corpo fica sem ele.
            const auto& packed = renderer->room().npcs;
            const auto found = std::ranges::find(packed,o.id,&PlacedActor::id);
            if (found != packed.end() && found->seat && glm::distance(found->feet,at) <= .001f) actor.seat = found->seat;
            actor.concealed = found != packed.end() && found->concealed;
            placed.push_back(std::move(actor));
        }
    }
    BanePose player;
    if (show.running && !present && !cut) {
        auto actor = rehearse("ensaio",show.model,show.center,Posture::Normal,show.seconds,show.state);
        const auto bodies = actors->motionBodies();
        const auto body = std::ranges::find(bodies,show.model,&MotionBody::id);
        if (body != bodies.end() && body->player) {
            player.feet = actor.feet;
            player.yaw = actor.yaw;
            player.visible = true;
            player.state = show.state;
            player.wishVelocity = actor.wishVelocity;
        } else placed.push_back(std::move(actor));
    }
    // Quem está na pose Caindo cai na planta; quem mudou espera 0,25 s sem nova mudança, na pose animada.
    std::map<std::string,FallKey,std::less<>> now;
    for (const PlacedActor& a : placed)
        if (a.motion == ResidentMotion::Fall) now.emplace(a.id,FallKey{a.modelId,a.feet,a.yaw,a.push,sceneAround(renderer->room(),a.feet)});
    bool moved = false;
    for (const auto& [id,key] : now) {
        const auto old = fallKeys.find(id);
        if (old == fallKeys.end() || !(old->second == key)) {
            fallWaiting.insert(id);
            moved = true;
        }
    }
    fallKeys = std::move(now);
    fallQuiet = moved ? 0.f : fallQuiet+dt;
    if (fallQuiet >= .25f) fallWaiting.clear();
    if (!fallReplay.empty()) {
        fallen->replay(fallReplay);
        fallReplay.clear();
    }
    std::vector<Downed> downed = downedIn(placed);
    std::erase_if(downed,[&](const Downed& d) { return fallWaiting.contains(d.id); });
    fallen->advance(downed,renderer->room(),view,dt);
    actors->animate(view.eye,actorDt,player,previewCrowd(view,dt,placed));
    if (auto why = actors->takeTrouble(); !why.empty()) notify(std::move(why));
}

// Prévia de movimento: a população corre com a câmera como observador. Desligada, esvazia a rua uma vez.
std::span<const PlacedActor> Editor::previewCrowd(const View& view, float dt, std::span<const PlacedActor> placed) {
    const Room& room = renderer->room();
    if (!motionPreview.on || !room.city || !actors) {
        if (actors) actors->stage({}); // Só entra em cena quem está na planta; o que um teste anunciou já não vale.
        if (motionPreview.crowd) {
            motionPreview.crowd.reset();
            renderer->fleet({});
        }
        return placed;
    }
    Population::Scene scene;
    scene.hour = motionPreview.hour;
    scene.rain = view.rain;
    scene.eye = view.eye;
    scene.forward = view.forward;
    scene.others = placed;
    // Cidade nova ou outra sala: a população é refeita e assenta antes de aparecer.
    const bool rebuilt = !motionPreview.crowd || motionPreview.built != &room || motionPreview.city != room.city;
    if (rebuilt) {
        actors->stage({});
        motionPreview.crowd.emplace(room,actors->crowd());
        motionPreview.built = &room;
        motionPreview.city = room.city;
    }
    // A câmera do editor voa: ao chegar a outro canto do bairro, a rua dali já está cheia.
    const glm::vec2 at{view.eye.x,view.eye.z};
    if (rebuilt || glm::distance(at,motionPreview.settled) > 100.f) {
        motionPreview.crowd->settle(scene,60.f);
        motionPreview.settled = at;
    }
    motionPreview.crowd->advance(dt,scene);
    motionPreview.crowd->present(*renderer);
    return motionPreview.crowd->with(placed);
}

void Editor::open(Renderer& target) {
    renderer = &target;
    enter();
    frameWorld = worldProject && area(); // Um projeto com mundo abre vendo-o inteiro.
}

void Editor::enter() {
    brushRevert();
    select(-1);
    if (const auto package = text(); !package.empty()) renderer->loadPackage(package.c_str());
    // O pacote continua o mesmo: as peças voltam ao lugar dele antes de mudar de dono.
    else for (auto& o : std::span(objects).first(bakedCount)) transform(o,o.baked);
    plan = {};
    lots = {};
    hidden.clear();
    locked.clear();
    filter[0] = 0;
    source = text();
    intelligence.relocate(source);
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
    owners.assign(mesh.batches.size(),-1);
    objects.clear();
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
    ready = Json::parse(text());
    snapshot(true);
}

void Editor::snapshot(bool fresh) {
    house = integer();
    undos = integer();
    redos = integer();
    houses.resize(integer());
    for (auto& h : houses) h = text();
    // As peças vêm no cabeçalho: só abrir um lugar passa de uma casa para o bairro inteiro, que não tem nenhuma.
    if (house > houses.size() || (area() && bakedCount)) throw std::runtime_error("Casa inválida");
    if (fresh) {
        terrainTool.path.clear();
        terrainTool.gesture = false;
        terrainTool.preview = false;
        edits.clear();
        cursor = 0;
        ++revision;
    }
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
    brushRevert();
    listed = false;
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
    if (data.contains("poses")) for (const auto& row : data.at("poses"))
        carried.emplace_back(row.at(0).get<int>(),row.at(1).get<Pose>());
    pending = data.at("pending");
    const auto base = data.value("base",std::string{});
    refining = base == "preparando";
    partial = data.value("partial",false);
    if (refining) {
        if (!tasks.running("base")) tasks.update({Task::State::Running,"base","Cena completa",
            "O restante do mundo está sendo preparado em segundo plano. Já dá para editar."});
    } else if (base.empty() && tasks.running("base")) {
        tasks.update({Task::State::Done,"base","Cena completa","Pronta."});
        notify("Cena completa pronta.");
        std::fprintf(stderr,"[abertura] cena completa em %llu ms\n",static_cast<unsigned long long>(SDL_GetTicks()));
    }
    if (pending) tasks.update({Task::State::Running,"luz","Luz indireta","A cena ainda mostra a luz de antes da mudança."});
    else {
        problems.report("vista",{});
        if (tasks.running("luz")) {
            tasks.update({Task::State::Done,"luz","Luz indireta","Pronta."});
            notify("Cena 3D atualizada.");
        }
    }
    std::vector<Problem> found;
    if (const auto reported = data.find("problems"); reported != data.end())
        for (const auto& item : *reported)
            found.push_back({item.at("level") == "error" ? Problem::Level::Error : Problem::Level::Notice,
                             item.at("target"),item.at("text"),item.at("fix")});
    problems.report("cena",std::move(found));
    moved = false;
    sheet = std::move(data.at("sheet"));
    // O índice segue o nome da camada: um pacote novo pode reordenar a tabela.
    const int oldLayer = surface.layer;
    std::string name;
    if (oldLayer >= 0 && std::size_t(oldLayer) < layers.size() && layers[oldLayer].is_string()) name = layers[oldLayer].get<std::string>();
    layers = data.at("layers");
    if (oldLayer >= 0) {
        int index = -1;
        for (int i = 0; !name.empty() && layers.is_array() && i < int(layers.size()); ++i)
            if (layers[i].is_string() && layers[i].get<std::string>() == name) { index = i; break; }
        if (index < 0) surface = {};
        else surface.layer = index;
    }
    clips = data.at("clips");
    rooms = std::move(data.at("rooms"));
    district = data.contains("district") ? std::move(data.at("district")) : Json{};
    source = data.at("source");
    const auto [x,y,z] = data.at("origin").get<std::array<double,3>>();
    viewOrigin = {float(x),float(y),float(z)};
    worldProject = !district.is_null() && district.value("world",false);
    occurrences.setWorld(worldProject);
    if (district.is_null()) occurrences.locate({{"planta",source}},{x,y,z});
    else {
        district["open"] = area() ? Json() : Json(houses[house]);
        occurrences.locate({{"bairro",source},{"casa",district.at("open")},{"revisao",""}},{x,y,z});
    }
    auto& studio = *mesh.studio;
    // Na primeira vista, modelos, regiões e grade já estão juntos na publicação da partida.
    std::ifstream published;
    std::streamoff end = 0;
    if (const auto source = data.find("published"); source != data.end()) {
        published.open(source->at("path").get<std::string>(),std::ios::binary | std::ios::ate);
        end = published.tellg();
        if (!published.seekg(source->at("offset").get<std::streamoff>()))
            throw std::runtime_error("Não foi possível abrir o estúdio do mundo");
    }
    auto block = [&](auto& bytes) {
        if (!published.is_open()) {
            bytes.resize(integer());
            if (!bytes.empty()) read(bytes.data(),bytes.size());
            return;
        }
        uint32_t size;
        if (!published.read(reinterpret_cast<char*>(&size),sizeof(size)) ||
            std::streamoff(published.tellg()) + size > end)
            throw std::runtime_error("Bloco inválido no estúdio do mundo");
        bytes.resize(size);
        if (size && !published.read(reinterpret_cast<char*>(bytes.data()),size))
            throw std::runtime_error("Bloco truncado no estúdio do mundo");
    };
    block(studio.payload);
    if (!area()) {
        const int brush = terrainTool.tool; // O pincel acompanha a categoria da aba Mundo na volta.
        terrainTool = TerrainTool{};
        terrainTool.tool = brush;
    }
    terrainTool.info = data.value("terrain_info",Json::object());
    terrainTool.report = data.value("terrain_report",Json::object());
    if (const auto region = data.find("regional"); region != data.end()) {
        std::vector<std::byte> bytes;
        block(bytes);
        const RegionPacket packet(*region,bytes);
        renderer->apply(packet.delta);
        if (packet.delta.housing || packet.delta.exterior) {
            clues = mesh.room->clues;
            bakedBodies = mesh.room->bodies;
            bakedLamp = mesh.lamp;
        }
    }
    if (data.contains("height_grid")) {
        glm::vec2 spawn{};
        std::vector<std::byte> bytes;
        block(bytes);
        if (published.is_open() && published.tellg() != end)
            throw std::runtime_error("Dados após a grade do mundo");
        mesh.room->heightGrid = Studio::decodeHeightGrid(data.at("height_grid"),bytes,spawn);
        mesh.room->terrainSpawn = spawn;
        renderer->syncSoil();
    } else if (!data.contains("regional") || !terrainTool.info.contains("spawn")) {
        mesh.room->heightGrid.reset();
        mesh.room->terrainSpawn = {};
    } else {
        const auto& spawn = terrainTool.info.at("spawn");
        mesh.room->terrainSpawn = {spawn.at(0).get<float>(),spawn.at(1).get<float>()};
    }
    studio.update(*mesh.room,mesh.batches,data);
    if (data.contains("catalog")) catalog = std::move(data.at("catalog"));
    if (data.contains("plant_models")) {
        auto& t = terrainTool;
        t.plants.clear();
        for (const auto& row : data.at("plant_models")) t.plants.push_back({row.at(0).get<std::string>(),row.at(1).get<std::string>()});
        t.plantPictures.clear();
        if (std::ranges::find(t.plants,t.plantModel,&TerrainTool::Plant::id) == t.plants.end()) t.plantModel.clear();
        filterPlants();
    }
    entities = std::move(data.at("entities"));
    draft = std::move(data.at("studio"));
    setMovements(std::move(data.at("movements")));
    if (!entry(draft,"rules",rule)) rule.clear();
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
    if (area()) {
        applyHidden();
        checkBlueprints();
        return;
    }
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
    if (area() || decal >= int(Finishes::decalCount(draft,houses[house]))) decal = -1;
    if (!data.at("created").empty()) {
        select(-1); // Solta também superfície, decalque e ponto da ocorrência.
        selection = data.at("created").get<std::vector<std::string>>();
        selected = find(selection.front());
        std::erase_if(selection,nonGroupable);
        reveal = true;
        filter[0] = 0;
        if (selected < 0) choose(data.at("created").front()); // Uma regra não é peça da cena.
    }
    applyHidden();
    checkBlueprints();
}

void Editor::record(Change step) {
    edits.resize(cursor);
    edits.push_back(std::move(step));
    ++cursor;
    ++revision;
}

void Editor::recordOccurrence(bool force) {
    if (occurrences.renewed()) {
        forget(Change::Kind::Occurrence);
        launch = occurrences.active() ? Launch::Occurrence : Launch::Scene;
    }
    Json before;
    if (occurrences.settle(before,force)) record({Change::Kind::Occurrence,std::move(before)});
}

void Editor::recordCreature(bool force) {
    if (creatures.renewed()) forget(Change::Kind::Creature);
    Json before;
    if (creatures.settle(before,force)) record({Change::Kind::Creature,std::move(before)});
}

// Os passos eram de outra ocorrência ou de outra espécie; os demais continuam valendo.
void Editor::forget(Change::Kind kind) {
    auto old = [kind](const Change& step) { return step.kind == kind; };
    cursor -= size_t(std::count_if(edits.begin(),edits.begin()+std::ptrdiff_t(cursor),old));
    std::erase_if(edits,old);
}

bool Editor::recordStudio() {
    if (draft == checkpoint) return false;
    recordOccurrence(true); // O que já estava em curso na ocorrência e na espécie veio antes.
    recordCreature(true);
    record({Change::Kind::Scene,std::move(checkpoint)});
    checkpoint = draft;
    studioDirty = draft != saved;
    checkBlueprints();
    return true;
}

void Editor::construct(const Json& action) {
    if (!request("construct",house,action)) return;
    if (action.at("op") == "remove") select(-1);
    recordStudio();
    for (const auto& [index,pose] : std::exchange(carried,{})) {
        auto& o = objects.at(size_t(index));
        const auto before = o.pose;
        transform(o,pose);
        record({Change::Kind::Pose,{},index,before,o.pose,true});
    }
}

bool Editor::arrange(Json action, vec3 p) {
    const auto& op = action.at("op").get_ref<const std::string&>();
    const bool ruled = op == "remove" && entry(draft,"rules",action.at("id"));
    if (op == "place" || op == "instantiate")
        action["position"] = {p.x,p.y,p.z};
    if (!request("arrange",house,action)) return false;
    const bool changed = recordStudio();
    if (op == "reimport") {
        notify(action.at("name").get_ref<const std::string&>()+
               (changed ? ": reimportado. Ctrl+Z desfaz; Ctrl+S salva." : ": a origem não mudou."));
    } else if (op == "import") {
        notify(action.at("name").get_ref<const std::string&>()+": importado. Arraste da Biblioteca para a cena.");
    } else if (op == "duplicate") {
        notify("Objeto duplicado. Ctrl+Z para desfazer; Ctrl+S salva.");
    } else if (op == "create_object") {
        notify("Objeto vazio criado. Escolha uma categoria no inspetor.");
    } else if (op == "create_light") {
        notify("Luz criada. Ajuste potência, cor e facho no inspetor.");
    } else if (op == "create_sound") {
        notify("Som criado. Escolha o som, o volume e o alcance no inspetor.");
    } else if (op == "category") {
        notify("Categoria atualizada. Ctrl+Z para desfazer; Ctrl+S salva.");
    } else if (op == "create_rule") {
        notify("Regra criada. Escolha o blueprint dela.");
    } else if (op == "rule") {
        notify(action.contains("name") ? "Regra renomeada. Ctrl+Z desfaz; Ctrl+S salva." :
               action.at("auto") == true ? "Regra sempre ligada. Ctrl+Z desfaz; Ctrl+S salva." :
                                           "Regra desligada: só vale na ocorrência que a citar.");
    } else if (op == "property") {
        notify(action.at("value") == 0 ? "Propriedade removida. Ctrl+S salva." : "Propriedade alterada. Ctrl+S salva.");
    } else if (ruled) {
        notify("Regra apagada. Ctrl+Z para desfazer.");
    } else {
        notify(op == "remove" ? "Objeto apagado do mapa. Ctrl+Z para desfazer." :
                                "Biblioteca atualizada. Ctrl+S salva a cena.");
    }
    return true;
}

void Editor::terrainPreview(const Json& operation) {
    if (!area()) {
        notify("O relevo só se edita dentro de um bairro.");
        return;
    }
    if (dirty() || pending || draft != checkpoint || !destination.is_null()) {
        notify("Conclua a edição ou a abertura da cena antes de gerar a prévia do relevo.");
        return;
    }
    request("world-preview",house,operation);
}

bool Editor::dirty() const {
    return terrainTool.preview || studioDirty || std::ranges::any_of(std::span(objects).first(bakedCount),
                                             [](const Object& o) { return o.pose != o.saved; });
}

bool Editor::save() {
    recordStudio();
    recordOccurrence(true);
    recordCreature(true);
    // A espécie não depende do lugar: uma recusa na cena não impede de gravá-la.
    const bool creature = !creatures.dirty() || request("species",house,creatures.save());
    if (terrainTool.preview) {
        if (creature) request("world-apply",house);
        return false; // A gravação e uma eventual saída terminam na resposta de world-poll.
    }
    const bool rest = (!dirty() || request("apply",house)) &&
                      (!occurrences.dirty() || request("occurrence",house,occurrences.save()));
    // O que deu certo depois não pode esconder a recusa.
    if (rest && !creature) notify("A criatura não foi salva. Veja Problemas.");
    return rest && creature;
}

Editor::Progress Editor::progress() {
    Progress result{.stage = text()};
    read(&result.share,sizeof(result.share));
    return result;
}

bool Editor::request(const char* command, uint32_t active, const Json& operation) {
    std::string_view action(command);
    const bool world = action.starts_with("world-");
    if (terrainStep != TerrainStep::Idle && action != "world-poll" &&
        !(action == "world-cancel" && terrainStep == TerrainStep::Preview)) {
        if (action == "intelligence") intelligence.refuse("bridge_unavailable");
        return false;
    }
    std::ptrdiff_t count = 0;
    bool send = action == "preview" || action == "apply" || action == "arrange" || action == "restore" ||
                action == "construct" || action == "show" || action == "district" || action == "world-textures";
    // Com prévia ativa, só os comandos que não trocam o rascunho nem o lugar passam.
    if (terrainTool.preview && !world && action != "ready" && action != "shaders" && action != "species" && action != "cast" && action != "occurrence") {
        if (action == "intelligence") intelligence.refuse("bridge_unavailable");
        notify("Salve ou cancele o relevo antes de trocar o rascunho ou o lugar.");
        return false;
    }
    if (action == "world-export" && terrainTool.preview) {
        notify("Salve ou cancele a prévia antes de exportar o relevo.");
        return false;
    }
    if (send) count = 1+std::ranges::count_if(std::span(objects).first(bakedCount),
        [&](const Object& o) { return o.pose != o.saved && !mesh.batches[o.range.batch].removed(); });
    else if (action == "open" || action == "occurrence" || action == "species" || action == "cast" ||
             action == "vehicle" || action == "animation" || action == "thumbnail" || action == "intelligence") count = 1;
    else if (action == "world-preview" || action == "world-export") count = 1;
    output.assign(action);
    const auto number = [this](auto value) {
        char digits[32];
        const auto end = std::to_chars(digits,digits+sizeof(digits),value).ptr;
        output.append(digits,end);
    };
    output += ' ';
    number(active);
    output += ' ';
    number(count);
    output += '\n';
    if (send) for (size_t i = 0; i < bakedCount; ++i) {
        const auto& o = objects[i];
        if (o.pose == o.saved || mesh.batches[o.range.batch].removed()) continue;
        number(i);
        for (size_t k = 0; k < o.pose.size(); ++k) {
            output += ' ';
            // Decimal mínimo reversível: o limite 0,01f deve chegar como 0.01, não 0.00999999978.
            if (o.pose[k] == o.saved[k]) output += '-';
            else number(o.pose[k]);
        }
        output += '\n';
    }
    if (send) {
        output += "{\"studio\":";
        output += draft.dump();
        if (!operation.is_null()) {
            output += ",\"action\":";
            output += operation.dump();
        }
        output += "}\n";
    } else if (count) {
        output += (world ? Json{{"action",operation}} : operation).dump();
        output += '\n';
    }
    std::string_view remaining(output);
    while (!remaining.empty())
        remaining.remove_prefix(transferEditor(channel, nullptr, remaining.data(), remaining.size()));
    const auto from = origin(action,operation);
    if (auto status = text(); !status.empty()) {
        if (action == "world-poll") {
            terrainStep = TerrainStep::Idle;
            closing = false;
        }
        auto fix = text();
        if (action == "intelligence") {
            intelligence.refuse("bridge_unavailable");
            fail(from,withNames(std::move(status)),{},withNames(std::move(fix)));
            return false;
        }
        std::string target;
        size_t length = 0;
        int object = -1;
        // O caminho mais longo é o mais específico: um cômodo também aparece no nome das peças dele.
        auto cited = [&](const std::string& id) {
            const auto path = std::string_view(id).substr(id.find('/')+1);
            if (path.size() <= length || status.find(path) == std::string::npos) return false;
            target = id;
            length = path.size();
            return true;
        };
        if (action == "vehicle") {
            library.vehicleNote = status+' '+fix;
        } else if (action == "animation") {
            if (operation.contains("graph")) animationGraph.refuse(operation,status+' '+fix);
            else library.animations.refuse(operation,status+' '+fix);
        } else if (action == "cast") {
            castPanel.refuse(operation, status+' '+fix);
        } else if (action == "species") {
            if (operation.contains("consulta")) occurrences.learn(operation.at("id"),nullptr);
            else {
                creatures.refuse(operation);
                // Abrir se refere à espécie pedida; o resto, à que está aberta.
                const auto id = operation.at("op") == "open" ? operation.at("id").get<std::string>() : creatures.opened();
                if (!id.empty()) target = "especie:"+id;
                // A recusa de um campo vem como "/caminho: motivo".
                if (const auto end = status.find(": "); status.starts_with('/') && end != status.npos && id == creatures.opened()) {
                    const auto path = status.substr(0,end);
                    target += path;
                    status = creatures.describe(path)+status.substr(end);
                }
            }
        } else for (size_t i = 0; i < objects.size(); ++i)
            if (entities.contains(objects[i].id) && cited(objects[i].id)) object = int(i);
        if (action != "species" && action != "cast" && draft.contains("rules"))
            for (const auto& [id,item] : draft.at("rules").items()) if (cited(id)) object = -1;
        if (action != "species" && action != "cast" && sheet.is_object()) for (const char* group : {"rooms","walls","members","stairs"})
            for (const auto& item : sheet.at(group)) if (cited(item.at("id"))) object = -1;
        const bool imported = action == "arrange" && (operation.at("op") == "import" || operation.at("op") == "reimport");
        if (object >= 0 && object != selected && action != "shaders" && action != "show" && action != "occurrence" &&
            action != "open" &&
            !imported) select(object);
        if (action == "show" && tasks.running("luz"))
            tasks.update({Task::State::Failed,"luz","Luz indireta","A cena mostra a luz anterior. Veja Problemas."});
        if (action == "show" && tasks.running("base"))
            tasks.update({Task::State::Failed,"base","Cena completa",
                          "A preparação falhou. Arquivo > Reabrir do disco tenta novamente. Veja Problemas."});
        fail(from,withNames(std::move(status)),std::move(target),withNames(std::move(fix)));
        return false;
    }
    if (action == "ready") {
        const bool done = integer() != 0;
        const auto work = progress();
        if (!done && tasks.running("luz")) tasks.update({Task::State::Running,"luz","Luz indireta",
            "A cena ainda mostra a luz de antes da mudança. "+work.stage+", "+std::to_string(work.percent())+"%."});
        else if (!done && tasks.running("base")) tasks.update({Task::State::Running,"base","Cena completa",
            "Já dá para editar. "+work.stage+", "+std::to_string(work.percent())+"%."});
        return done;
    }
    if (action == "textures") return integer() != 0;
    if (action == "stay") return true;
    if (action == "thumbnail") {
        terrainTool.plantPictures[operation.at("resource").get_ref<const std::string&>()] = Json::parse(text());
        return true;
    }
    problems.report(from,{});
    if (action == "intelligence") {
        intelligence.reply(operation,Json::parse(text()));
        return true;
    }
    if (action == "open") {
        opened = integer() != 0;
        if (!opened) {
            arriving = progress();
            return true;
        }
        problems.resolve("cena/");
        problems.report("teste",{}); // Eram do lugar anterior.
        enter();
        return true;
    }
    if (action == "animation") {
        auto reply = Json::parse(text());
        const auto& op = operation.at("op").get_ref<const std::string&>();
        if (op == "controller-prepare" || op == "controller-verify") return true;
        const auto among = [&](std::initializer_list<std::string_view> names) { return std::ranges::find(names,op) != names.end(); };
        if (operation.contains("graph")) {
            // O que o validador aceitou agora responde pelas recusas anteriores.
            if (among({"controller-check","controller-apply","controller-preview"})) problems.resolve("animação/controller-");
            if (among({"controller-apply","controller-bind","undo"})) library.animations.invalidate();
            animationGraph.reply(operation,std::move(reply));
            return true;
        }
        library.animations.reply(operation,std::move(reply));
        if (among({"import","reimport","set","credits","remove","undo","profile-save","profile-remove"})) animationGraph.stale();
        return true;
    }
    if (action == "vehicle") {
        library.vehicleReply(operation.at("op").get_ref<const std::string&>(),Json::parse(text()));
        return true;
    }
    if (action == "cast") {
        receiveCast(operation, Json::parse(text()));
        return true;
    }
    if (action == "species") {
        const auto reply = Json::parse(text());
        const auto& op = operation.at("op");
        if (operation.contains("consulta")) occurrences.learn(operation.at("id"),reply);
        else {
            if (op == "open" || op == "new") problems.resolve("criatura/"); // Eram da espécie anterior.
            creatures.receive(operation,reply);
        }
        if (op == "save") notify("Ficha salva no projeto. Publicar atualiza a espécie no jogo.");
        return true;
    }
    if (action == "occurrence") {
        const auto reply = Json::parse(text());
        auto follow = occurrences.receive(operation,reply);
        if (operation.at("op") != "save") return true;
        const bool written = !reply.at("saved").is_null();
        notify(written ? "Ocorrência salva." : "A ocorrência não foi salva. Veja Problemas.");
        // Salva em outro lugar: a vista vai junto, a menos que o autor já esteja indo a outro.
        if (destination.is_null()) perform(std::move(follow));
        return written;
    }
#ifdef VIGILIA_DEVELOPMENT
    if (action == "shaders") {
        try {
            renderer->reloadShaders();
        } catch (const std::exception& failure) {
            fail(from,std::string("Vulkan: não foi possível recarregar os shaders. Versão anterior mantida.\n") +
                      failure.what(),{},"Corrija no arquivo .slang o erro citado e recompile.");
            return false;
        }
        notify("Shaders recompilados e recarregados.");
        return true;
    }
#endif
    if (action == "world-poll") {
        const auto state = integer();
        if (state == 0) {
            terrainProgress = progress();
            return true;
        }
        const auto step = std::exchange(terrainStep,TerrainStep::Idle);
        if (state == 2) {
            notify("Prévia cancelada. Nada foi gravado.");
            return true;
        }
        if (step == TerrainStep::Save) {
            snapshot(true);
            if (occurrences.dirty() && !request("occurrence",house,occurrences.save())) {
                closing = false;
                return false;
            }
            notify(worldTool == WorldTool::Plants ? "Vegetação salva." : "Relevo salvo.");
        } else if (step == TerrainStep::Textures) {
            resources(false);
            notify("Texturas atualizadas.");
        } else {
            resources(false);
            terrainTool.preview = step == TerrainStep::Preview;
            const auto op = terrainTool.report.value("op","");
            if (op == "biome-set") terrainTool.biomeDraft = nullptr;
            else if (op == "profile-set" || op == "foundation-set" || op == "water-set") terrainTool.infraDraft = nullptr;
            notify(terrainTool.preview ? "Prévia pronta. Nada foi gravado." : "Prévia cancelada.");
        }
        return true;
    }
    if (action == "world-export") {
        resources(false);
        notify("Relevo exportado.");
        return true;
    }
    if (world) {
        if (action == "world-cancel" && terrainStep == TerrainStep::Preview) {
            terrainStep = TerrainStep::Stopping;
            return true;
        }
        terrainStep = action == "world-textures" ? TerrainStep::Textures :
                      action == "world-preview" ? TerrainStep::Preview :
                      action == "world-apply" ? TerrainStep::Save : TerrainStep::Restore;
        terrainProgress = {"Preparando",0};
        nextCheck = 0;
        terrainTool.gesture = false;
        terrainTool.path.clear();
        return true;
    }
    if (send && action != "apply") resources(false);
    else snapshot(action != "apply");
    // Reler o disco descarta o rascunho a que as recusas se referiam.
    if (action == "undo" || action == "redo") problems.resolve("cena/");
    if (action == "show" || action == "arrange" || action == "restore" || action == "district") return true;
    if (action == "construct") {
        if (!pending) notify("Cena 3D atualizada.");
        return true;
    }
    notify(action == "preview" ? "Prévia válida. Nada foi gravado." : action == "apply" ? "Alterações salvas." :
           action == "undo" ? "Gravação desfeita." : "Gravação refeita.");
    return true;
}

void Editor::transform(Object& o, const Pose& pose) {
    if (pose == o.pose) return;
    moved = true;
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
    for (size_t i = 0; i < clues.size(); ++i)
        if (o.body == uint32_t(clues[i].body)) room.clues[i].at = place(clues[i].at);
}

// Registro da própria luz: criada no editor ou presa a uma instância. A luz da planta não tem.
Editor::Json* Editor::ownLight(const std::string& id) { return const_cast<Json*>(lightRecord(draft,id)); }

const Editor::Json* Editor::lightRecord(const Json& d, const std::string& id) {
    if (const auto* own = entry(d,"lights",id)) return own;
    constexpr std::string_view suffix = "/light";
    if (!id.ends_with(suffix)) return nullptr;
    const auto* owner = entry(d,"instances",id.substr(0,id.size()-suffix.size()));
    const auto light = owner ? owner->find("light") : Json::const_iterator{};
    return owner && light != owner->end() ? &*light : nullptr;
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

void Editor::storeInstance(const Object& o) {
    auto& item = draft.at("instances").at(o.id);
    item["position"] = {o.pose[0],o.pose[1],o.pose[2]};
    item["yaw"] = o.pose[3];
    item["scale"] = o.pose[4];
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
        storeInstance(o);
        recordStudio();
        return;
    }
    recordOccurrence(true);
    record({Change::Kind::Pose,{},selected,start,o.pose});
}

bool Editor::canUndo() const {
    if (workspace.space == Space::Intelligence) return intelligence.canUndo();
    if (animationHistory()) return animationGraph.canUndo();
    return !dragging && !occurrences.interacting() && (cursor || rewinds(false));
}

bool Editor::canRedo() const {
    if (workspace.space == Space::Intelligence) return intelligence.canRedo();
    if (animationHistory()) return animationGraph.canRedo();
    return !dragging && !occurrences.interacting() && (cursor < edits.size() || rewinds(true));
}

void Editor::history(bool redo) {
    if (workspace.space == Space::Intelligence) return intelligence.step(redo);
    if (animationHistory()) return animationGraph.history(redo);
    if (terrainTool.preview) {
        request("world-cancel",house);
        return;
    }
    recordStudio();
    recordOccurrence(true);
    recordCreature(true);
    problems.resolve("cena/"); // A recusa era do estado que o desfazer deixa para trás.
    while (step(redo) && cursor < edits.size() && edits[cursor].joined) {}
}

bool Editor::step(bool redo) {
    if (redo ? cursor == edits.size() : cursor == 0) {
        if (rewinds(redo)) request(redo ? "redo" : "undo",house);
        return false;
    }
    auto& change = edits[redo ? cursor++ : --cursor];
    ++revision;
    if (change.kind == Change::Kind::Occurrence) occurrences.swap(change.alternate);
    else if (change.kind == Change::Kind::Creature) {
        creatures.swap(change.alternate);
        if (workspace.space != Space::Creatures) notify(redo ? "Mudança refeita na criatura." : "Mudança desfeita na criatura.");
    }
    else if (change.kind == Change::Kind::Scene) {
        draft.swap(change.alternate);
        if (!request("restore",house)) {
            draft.swap(change.alternate);
            if (redo) --cursor; else ++cursor;
            return false;
        }
        checkpoint = draft;
        studioDirty = draft != saved;
    } else {
        // Um passo levado por outro não toma a seleção.
        if (!change.joined) select(change.index);
        transform(objects[size_t(change.index)],redo ? change.after : change.before);
    }
    return true;
}

void Editor::select(int index, bool extend) {
    library.release();
    castPanel.release();
    rule.clear();
    element.clear();
    surface = {};
    decal = -1;
    if (!extend) selection.clear();
    if (index >= 0 && !objects[index].isSwitch && !objects[index].loose()) {
        const auto& id = objects[index].id;
        auto it = std::ranges::find(selection,id);
        if (it == selection.end()) selection.push_back(id);
        else selection.erase(it);
    }
    selected = index;
    if (index >= 0) lots.release();
    occurrences.select({});
    reveal = index >= 0;
}

bool Editor::goTo(std::string_view target, View& view) {
    constexpr std::string_view graphMark = "blueprint:";
    if (target.empty()) return false;
    workspace.clean = false;
    if (target.starts_with(graphMark)) return openNode(target);
    if (constexpr std::string_view speciesMark = "especie:"; target.starts_with(speciesMark)) {
        target.remove_prefix(speciesMark.size());
        const auto slash = std::min(target.find('/'),target.size());
        const std::string id(target.substr(0,slash)), path(target.substr(slash));
        workspace.space = Space::Creatures;
        if (creatures.opened() == id) creatures.select(path);
        else openSpecies({{"op","open"},{"id",id},{"path",path}});
        return true;
    }
    if (target.front() == '/') {
        select(-1);
        occurrences.select(target);
        if (occurrences.selection().empty()) return false;
        workspace.space = Space::Occurrences;
        workspace.inspectorOpen = true;
        occurrences.look(view.eye,view.forward);
        return true;
    }
    if (const auto at = std::ranges::find(objects,target,&Object::id); at != objects.end()) {
        const int index = int(at-objects.begin());
        if (size_t(index) < bakedCount && mesh.batches[at->range.batch].removed() && !hidden.contains(at->id)) return false;
        workspace.space = Space::Scene;
        select(index);
        focus(view);
        return true;
    }
    const auto slash = target.find('/');
    if (const auto home = target.substr(0,slash); slash != target.npos && (area() || home != houses[house]) &&
        std::ranges::find(houses,home) != houses.end()) {
        notify("Isto está na casa "+std::string(home)+". Abra essa casa para editar.");
        return false;
    }
    if (area()) return false;
    if (const std::string id(target); entry(draft,"rules",id)) {
        workspace.space = Space::Scene;
        workspace.inspectorOpen = true;
        choose(id);
        return true;
    }
    chooseElement(std::string(target));
    if (!elementBounds()) {
        select(-1);
        return false;
    }
    districtMap = false;
    workspace.space = Space::Plan;
    return true;
}

} // namespace venn
