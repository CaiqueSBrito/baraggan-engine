#include "live.hpp"
#include "../audio/audio.hpp"
#include "../gameplay/exploration.hpp"
#include "../world/sectors.hpp"
#include <SDL3/SDL.h>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

namespace venn {
using json = nlohmann::json;
namespace {
json xyz(auto v) { return {v.x,v.y,v.z}; }
glm::dvec3 readWorldPoint(const json& value, const char* name) {
    if (!value.is_array() || value.size() != 3)
        throw std::runtime_error(std::string(name) + " requer três coordenadas X Y Z em metros");
    glm::dvec3 result{};
    for (size_t axis = 0; axis < 3; ++axis) {
        if (!value[axis].is_number())
            throw std::runtime_error(std::string(name) + " requer três coordenadas numéricas finitas");
        const double number = value[axis].get<double>();
        if (!std::isfinite(number))
            throw std::runtime_error(std::string(name) + " requer três coordenadas numéricas finitas");
        result[int(axis)] = number;
    }
    return result;
}
json readIndex(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) return json::array();
    std::ifstream file(path);
    if (!file) return json::array();
    return json::parse(file).at("objects");
}
glm::vec2 placed(const Room& room, const View& view, uint32_t i) {
    const auto m = i < uint32_t(room.movingEnd()) ? view.motion[i] : glm::vec4(1,0,0,0);
    return glm::mat2(m.x,m.y,-m.y,m.x)*room.bodies[i].center + glm::vec2(m.z,m.w);
}
}

Live::Live(int channel, std::filesystem::path path)
    : transport(channel), indexPath(std::move(path)), index(readIndex(indexPath)) {}
void Live::setIndex(std::filesystem::path path) {
    indexPath = std::move(path);
    index = readIndex(indexPath);
}

void Live::event(std::string_view name) {
    if (events.size() == 64) events.erase(events.begin());
    events.push_back({{"tick",ticks},{"event",name}});
}

void Live::send(const json& data) {
    auto packet = data.dump();
    if (packet.size() > ipc::liveReplyLimit)
        packet = R"({"ok":false,"error":"Resposta do canal de desenvolvimento excede 128 KiB"})";
    transport.respond(std::move(packet));
    pending = false;
    path.clear();
    stop = stopping && !transport.busy();
}

void Live::failed(const char* message) {
    std::fprintf(stderr,"Controle: %s\n",message);
    event(message);
    send({{"ok",false},{"error",message}});
}

Live::Span Live::bodies(const Room& room, std::string_view id) const {
    if (id.starts_with("A/")) id.remove_prefix(2);
    uint32_t first{}, count = 1;
    const json* object = nullptr;
    auto [ptr,ec] = std::from_chars(id.data(),id.data()+id.size(),first);
    if (ec != std::errc{} || ptr != id.data()+id.size()) {
        auto it = std::ranges::find_if(index, [id](const auto& o) { return o.at("path") == id; });
        if (it == index.end()) throw std::runtime_error("Objeto ausente no pacote");
        object = &*it;
        first = it->at("body");
        count = it->at("bodies");
    }
    if (first > room.bodies.size() || count > room.bodies.size()-first)
        throw std::runtime_error("Colisor inexistente");
    for (uint32_t i = first; i < first+count; ++i)
        if (room.removed[i]) throw std::runtime_error("Modelo apagado do mapa");
    return {first,count,object};
}

bool Live::packaged(std::string_view id) const {
    if (id.starts_with("A/")) id.remove_prefix(2);
    return std::ranges::any_of(index,[id](const auto& o) { return o.at("path") == id; });
}

glm::vec3 Live::locate(const View& view, const Room& room, std::string_view id) const {
    const auto [first,count,object] = bodies(room,id);
    if (!count) throw std::runtime_error("Objeto sem colisor: " + std::string(id));
    glm::vec3 sum{};
    for (uint32_t i = first; i < first+count; ++i) {
        const auto center = placed(room,view,i);
        sum += glm::vec3(center.x,(room.bodies[i].bottom+room.bodies[i].top)*.5f,center.y);
    }
    return sum/float(count);
}

void Live::inspect(const View& view, const Room& room, std::string_view id) {
    if (id == "player") return;
    const auto [first,count,object] = bodies(room,id);
    if (object) result["object"] = *object;
    const glm::dvec2 base(room.frame.global().x,room.frame.global().z);
    for (uint32_t i = first; i < first+count; ++i) {
        const auto& b = room.bodies[i];
        auto m = i < uint32_t(room.movingEnd()) ? view.motion[i] : glm::vec4(1,0,0,0);
        const auto center = room.frame.toGlobal(LocalXZ{placed(room,view,i)}).value;
        const glm::dmat2 rot(double(m.x),double(m.y),double(-m.y),double(m.x));
        const glm::dvec2 offset = base - rot*base;
        m.z += float(offset.x);
        m.w += float(offset.y);
        result["bodies"].push_back({{"index",i},{"xz",{center.x,center.y}},{"half",{b.half.x,b.half.y}},
                                    {"bottom",b.bottom},{"top",b.top},{"motion",{m.x,m.y,m.z,m.w}}});
    }
}

void Live::poll(Renderer& renderer, View& v, int& period, int& sky) {
    frameStart = SDL_GetTicksNS();
    auto packet = transport.poll(pending, stopping);
    if (pending && !stopping && !transport.busy()) {
        // Uma ação de jogo já iniciada precisa assentar (por exemplo, para soltar uma tecla).
        // Ela não conserva o canal do cliente desaparecido nem impede novas consultas ou stop.
        if (extended) {
            abandoned = true;
            abandonedResult = std::move(result);
        }
        pending = false;
        path.clear();
        packet = transport.poll(false, false);
    }
    if (stopping && !pending && !transport.busy()) stop = true;
    if (packet.kind == ipc::LivePacket::None) return;
    if (packet.kind == ipc::LivePacket::Invalid) { failed("Pacote local inválido"); return; }
    try {
        const auto args = json::parse(packet.text);
        command = args.at("command").get<std::string>();
        result = {{"ok",true},{"command",command}};
        extended = false;
        if (abandoned && command != "status" && command != "events" && command != "inspect" &&
            command != "region-residency" && command != "stop")
            throw std::runtime_error("A ação anterior ainda está terminando.");
        if (!incident.empty() && command == "status") result["case"] = incident;
        if (!incident.empty() && (command == "reset" || command == "time" || command == "reload"))
            throw std::runtime_error(command + ": indisponível com a ocorrência aberta. Use live stop e live connect --case");
        if (command == "pause") paused = true;
        else if (command == "resume") paused = false;
        else if (command == "step") paused = step = true;
        else if (command == "stop") stopping = true;
        else if (command == "reset") {
            reset = true;
            ticks = 0;
            examined = openDoors = 0;
            held = -1;
            events.clear();
            observer.reset();
        } else if (command == "camera") {
            const bool hasRoom = args.contains("room");
            const bool hasEye = args.contains("eye");
            const bool hasLook = args.contains("look");
            if (hasRoom && (hasEye || hasLook))
                throw std::runtime_error("Use room ou eye/look, não ambos");
            if (hasEye != hasLook)
                throw std::runtime_error("eye e look devem ser informados juntos");
            if (hasEye) {
                observer = lookPose(readWorldPoint(args.at("eye"), "eye"), readWorldPoint(args.at("look"), "look"));
            } else {
                auto room = args.at("room").get<std::string>();
                if (room == "player") observer.reset();
                else observer = cameraIn(renderer,room);
            }
        } else if (command == "lamp") v.lamp = args.at("enabled");
        else if (command == "flashlight") v.flashlight = args.at("enabled");
        else if (command == "time") {
            const auto& time = args.at("value").get_ref<const std::string&>();
            const std::string_view text(time);
            if (text.size()!=5 || text[2]!=':' || text.substr(0,2).find_first_not_of("0123456789")!=text.npos ||
                text.substr(3).find_first_not_of("0123456789")!=text.npos)
                throw std::runtime_error("Horário inválido. Use HH:MM");
            const int h = (text[0]-'0')*10 + text[1]-'0', m = (text[3]-'0')*10 + text[4]-'0';
            if (h>=24 || m>=60)
                throw std::runtime_error("Horário inválido. Use HH:MM");
            v.time = h*3600+m*60;
            clockSet = true;
            period = periodAt(h);
            v.daylight = glm::vec3(0);
            v.daylight[period] = 1;
            v.lightning = 0;
        } else if (command == "weather") {
            const auto& value = args.at("value");
            if (value != "dry" && value != "rain" && value != "storm") throw std::runtime_error("Clima inválido");
            sky = value == "dry" ? 0 : value == "rain" ? 1 : 2;
            v.rain = v.wetness = sky == 0 ? 0.f : sky == 1 ? .62f : 1.f;
            v.lightning = 0;
        } else if (command == "graphics") {
            auto& key = args.at("setting");
            const bool enabled = args.value("enabled",false);
            if (key == "upscale") {
                const auto found = std::ranges::find(upscaleKeys,args.at("value").get<std::string>());
                if (found == upscaleKeys.end()) throw std::runtime_error("Modo de reconstrução inválido");
                const auto mode = Upscale(found-upscaleKeys.begin());
                if (mode != Upscale::Off && !renderer.upscaleUnavailable().empty())
                    throw std::runtime_error(renderer.upscaleUnavailable());
                v.upscale = mode;
            } else if (key == "shadows") v.shadows = enabled;
            else if (key == "indirect") v.indirect = enabled;
            else if (key == "reflections") v.reflections = enabled;
            else if (key == "rays") {
                if (enabled && !renderer.raysUnavailable().empty()) throw std::runtime_error(renderer.raysUnavailable());
                v.rays = enabled;
            }
            else if (key == "ao") v.ao = enabled;
            else if (key == "atmosphere") v.atmosphere = enabled;
            else if (key == "temporal") v.temporal = enabled;
            else if (key == "autoExposure") v.autoExposure = enabled;
            else if (key == "depthOfField") v.depthOfField = enabled;
            else throw std::runtime_error("Opção gráfica inválida");
        } else if (command == "debug") {
            int mode = args.at("mode");
            if (mode < 0 || mode > 12) throw std::runtime_error("Modo de inspeção inválido");
            overlay = mode == 12 ? args.at("overlay").get<std::string>() : "";
            v.overlay = overlay.empty() ? nullptr : overlay.c_str();
            v.debug = mode;
        } else if (command == "capture") {
            auto target = args.at("path").get<std::string>();
            if (!target.ends_with(".png")) throw std::runtime_error("Informe uma saída .png");
            path = std::move(target);
            result["path"] = path;
        } else if (command == "inspect") inspect(v,renderer.room(),args.at("value").get<std::string>());
        else if (command == "events") result["events"] = events;
        else if (command == "region-residency") {
            const auto& chunk = args.at("chunk");
            if (!chunk.is_array() || chunk.size() != 3)
                throw std::runtime_error("Chave de região inválida");
            std::array<int64_t,3> key{};
            for (size_t i = 0; i < key.size(); ++i) {
                const auto& value = chunk[i];
                if (value.is_number_unsigned()) {
                    const auto n = value.get<uint64_t>();
                    if (n > uint64_t(std::numeric_limits<int32_t>::max()))
                        throw std::runtime_error("Chave de região inválida");
                    key[i] = int64_t(n);
                } else if (value.is_number_integer()) {
                    key[i] = value.get<int64_t>();
                    if (key[i] < std::numeric_limits<int32_t>::min() ||
                        key[i] > std::numeric_limits<int32_t>::max())
                        throw std::runtime_error("Chave de região inválida");
                } else throw std::runtime_error("Chave de região inválida");
            }
            if (key[2] < 0 || key[2] > 3) throw std::runtime_error("Chave de região inválida");
            const auto levels = renderer.sectors().residency(
                SectorKey{int32_t(key[0]), int32_t(key[1]), uint32_t(key[2])});
            result["levels"] = json::array();
            for (size_t kind = 0; kind < levels.size(); ++kind) {
                if (levels[kind] < 0) continue;
                const char* state = levels[kind] == 0 ? "absent" : levels[kind] == 1 ? "loading" : "resident";
                result["levels"].push_back({{"kind",kind},{"state",state}});
            }
        }
        else if (command == "reload") {
            const auto& resource = args.at("resource");
            if (resource == "shaders") renderer.reloadShaders();
            else {
                auto updated = readIndex(indexPath);
                reset = renderer.reloadScene();
                index.swap(updated);
                result["reset"] = reset;
                if (reset) observer.reset();
            }
            result["resource"] = resource;
        } else if (command != "status" && !(extended = extension && extension(command,args)))
            throw std::runtime_error("Comando local desconhecido");
        if (command != "status" && command != "events" && command != "inspect" && !extended) event(command);
        pending = true;
    } catch (const std::exception& error) { failed(error.what()); }
}

const View& Live::display(const View& player) {
    if (!observer) return player;
    detached = player;
    detached.eye = detached.origin.toLocal(observer->eye).value;
    detached.forward = observer->forward;
    detached.zoom = 1;
    detached.focus.aperture = 0;
    detached.clearing = {}; // A folhagem só se abre entre o jogador e a câmera dele.
    return detached;
}

void Live::presented(const Renderer& renderer, const View& view, const Exploration* player, const Audio* audio) {
    if (!paused || step) ++ticks;
    step = reset = false;
    if (player) {
        if (examined != player->examined) {
            examined = player->examined;
            event("examined");
            events.back()["mask"] = examined;
        }
        if (const int pulled = player->dragging(); held != pulled) {
            event(pulled < 0 ? "released" : "grabbed");
            events.back()["body"] = pulled < 0 ? held : pulled;
            held = pulled;
        }
        for (size_t i = 0; i < std::min<size_t>(player->doorCount(),32); ++i) {
            const auto mask = uint32_t(1) << i;
            if (bool(openDoors & mask) == player->leaf(int(i)).open) continue;
            openDoors ^= mask;
            event(player->leaf(int(i)).open ? "opening" : "closing");
            events.back()["door"] = i;
        }
    }
    if (abandoned && settle(abandonedResult)) {
        abandoned = false;
        abandonedResult = nullptr;
    }
    if (!pending) return;
    if (extended) {
        if (!settle(result)) return;
        result["tick"] = ticks;
        result["paused"] = paused;
        send(result);
        return;
    }
    const auto& camera = observer ? detached : view;
    const auto* zone = renderer.room().zone(camera.eye);
    const auto& m = renderer.metrics;
    const auto pool = [](const PoolStats& p) -> json {
        return {{"active",p.active},{"capacity",p.capacity},{"limit",p.limit},{"expansions",p.expansions},
                {"resets",p.resets},{"saturated",p.saturated},{"stale",p.stale}};
    };
    const auto sound = audio ? audio->poolStats() : Audio::Pools{};
    result["pools"] = {{"shots",pool(sound.shots)},{"ui",pool(sound.ui)},{"loops",pool(sound.loops)},
                       {"effects",pool(sound.effects)},{"bc7_2k",pool(m.texturePools[0])},{"bc7_4k",pool(m.texturePools[1])}};
    result.update({{"pid",ipc::processId()},{"tick",ticks},{"paused",paused},{"seconds",view.time},
        {"camera",xyz(observer ? observer->eye.value : camera.origin.toGlobal(LocalPoint{camera.eye}).value)},
        {"room",zone ? zone->name : "Exterior"},{"player",xyz(view.origin.toGlobal(LocalPoint{view.eye}).value)},
        {"origin",xyz(view.origin.global())},{"origin_revision",view.origin.revision()},{"camera_cut",view.cameraCut},
        {"forward",xyz(camera.forward)},{"player_forward",xyz(view.forward)},{"examined",player ? examined : 0u},
        {"held",player ? held : -1},{"open_doors",player ? openDoors : 0u},{"action",player && player->action() ? player->action() : ""},
        {"daylight",xyz(view.daylight)},{"rain",view.rain},{"lamp",view.lamp},{"flashlight",view.flashlight},
        {"graphics",{{"ao",view.ao},{"shadows",view.shadows},{"reflections",view.reflections},{"rays",view.rays},
        {"temporal",view.temporal},{"indirect",view.indirect},{"atmosphere",view.atmosphere},
        {"autoExposure",view.autoExposure},{"depthOfField",view.depthOfField},{"upscale",upscaleKeys[size_t(view.upscale)]}}},
        {"focus",{{"distance",view.focus.distance},{"aperture",view.focus.aperture}}},{"debug",view.debug},{"gpu_ms",m.gpuMs},{"visible",m.visibleTriangles},
        {"gpu_passes",m.detailed ? json(m.effects) : json()},{"materials",m.materials},{"shaders",m.shaders},
        {"textures",{{"uploads",m.uploads},{"evictions",m.evictions}}},
        {"high_textures",{{"uploads",m.highTextureUploads},{"evictions",m.highTextureEvictions},{"mib",m.highTextureBytes/1048576.}}},
        {"sectors",{{"uploads",m.sectorUploads},{"evictions",m.sectorEvictions},{"missing",m.sectorMissing},{"mib",m.sectorBytes/1048576.},{"visible_lod",m.sectorVisible}}},
        {"cast",{{"catalog",m.cast.catalog},{"loaded",m.cast.loaded},{"shown",m.cast.shown},{"layers",m.cast.layers},
        {"ram_mib",m.cast.ram/1048576.},{"vram_mib",m.cast.vram/1048576.}}}});
    if (m.climateBytes) {
        result["climate_sky"] = {{"from",m.climateFrom},{"to",m.climateTo},{"weight",m.climateWeight},
            {"resident",m.climateResident},{"image_allocation_bytes",m.climateBytes},
            {"uploads",m.climateUploads},{"last_blob_read_ms",m.climateReadMs}};
    }
    result["selection"] = {{"frustum_batches",m.rejectedFrustum},{"distance_batches",m.rejectedDistance},
        {"frustum_chunks",m.rejectedChunks},{"distance_chunks",m.distantChunks},
        {"fading_batches",m.fading},{"main_lod",m.candidatesLod}};
    // `cpu_ms`: quadro inteiro na CPU, sem a espera pela GPU; `gpu_frame` diz de que quadro é o gpu_ms.
    const double whole = double(SDL_GetTicksNS()-frameStart)*1e-6;
    result["timing"] = {{"frame",m.frame},{"gpu_frame",m.gpuFrame},{"cpu_ms",whole-m.fenceMs-m.acquireMs-m.presentMs},
        {"encode_ms",m.cpuMs},{"fence_ms",m.fenceMs},{"shadows_ms",m.shadowsMs},{"surfaces_ms",m.surfacesMs},
        {"lighting_ms",m.lightingMs},{"resolve_ms",m.resolveMs}};
    result["terrain_occlusion"] = {{"enabled",m.ridgeEnabled},{"cones",m.ridgeCones},{"tested",m.ridgeTested},
        {"hidden",m.ridgeHidden},{"cpu_ms",m.ridgeMs},{"all_hidden",m.occluded}};
    const auto& heightGrid = renderer.room().heightGrid;
    const std::optional<HeightGrid::FileSource::Stats> heightStats = heightGrid && heightGrid->fileSource ? std::optional(heightGrid->fileSource->stats()) : std::nullopt;
    result["height_pages"] = {{"pages",heightStats ? heightStats->pages : 0},{"loads",heightStats ? heightStats->loads : 0},
        {"evictions",heightStats ? heightStats->evictions : 0},{"blocking_misses",heightStats ? heightStats->blockingMisses : 0},
        {"preloads",heightStats ? heightStats->preloads : 0},{"busy",heightStats ? heightStats->busy : false}};
    send(result);
}
}
