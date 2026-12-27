#include "live.hpp"
#include "exploration.hpp"
#include <SDL3/SDL.h>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sys/socket.h>
#include <unistd.h>

namespace venn {
using json = nlohmann::json;
namespace {
json xyz(glm::vec3 v) { return {v.x,v.y,v.z}; }
glm::vec3 readVec3(const json& value, const char* name) {
    if (!value.is_array() || value.size() != 3)
        throw std::runtime_error(std::string(name) + " requer três coordenadas X Y Z em metros");
    glm::vec3 result{};
    for (size_t axis = 0; axis < 3; ++axis) {
        if (!value[axis].is_number())
            throw std::runtime_error(std::string(name) + " requer três coordenadas numéricas finitas");
        const double number = value[axis].get<double>();
        const float single = float(number);
        if (!std::isfinite(number) || !std::isfinite(single))
            throw std::runtime_error(std::string(name) + " requer três coordenadas numéricas finitas");
        result[int(axis)] = single;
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
    const auto m = i < uint32_t(room.rug()) ? view.motion[i] : glm::vec4(1,0,0,0);
    return glm::mat2(m.x,m.y,-m.y,m.x)*room.bodies[i].center + glm::vec2(m.z,m.w);
}
}

Live::Live(int socket, std::filesystem::path path)
    : listener(socket), indexPath(std::move(path)), index(readIndex(indexPath)) {}
void Live::setIndex(std::filesystem::path path) {
    indexPath = std::move(path);
    index = readIndex(indexPath);
}
Live::~Live() {
    if (client >= 0) close(client);
    close(listener);
}

void Live::event(std::string_view name) {
    if (events.size() == 64) events.erase(events.begin());
    events.push_back({{"tick",ticks},{"event",name}});
}

void Live::send(const json& data) {
    auto packet = data.dump();
    ::send(client,packet.data(),packet.size(),MSG_NOSIGNAL | MSG_DONTWAIT);
    close(client);
    client = -1;
    pending = false;
    path.clear();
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
    for (uint32_t i = first; i < first+count; ++i) {
        const auto& b = room.bodies[i];
        const auto m = i < uint32_t(room.rug()) ? view.motion[i] : glm::vec4(1,0,0,0);
        const auto center = placed(room,view,i);
        result["bodies"].push_back({{"index",i},{"xz",{center.x,center.y}},{"half",{b.half.x,b.half.y}},
                                    {"bottom",b.bottom},{"top",b.top},{"motion",{m.x,m.y,m.z,m.w}}});
    }
}

void Live::poll(Renderer& renderer, View& v, int& period, int& sky) {
    if (pending) return;
    if (client < 0) {
        client = accept4(listener,nullptr,nullptr,SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0) return;
        ucred peer{};
        socklen_t size = sizeof(peer);
        if (getsockopt(client,SOL_SOCKET,SO_PEERCRED,&peer,&size) != 0 || peer.uid != getuid()) {
            close(client);
            client = -1;
            return;
        }
    }
    char packet[8192];
    auto bytes = recv(client,packet,sizeof(packet),MSG_DONTWAIT | MSG_TRUNC);
    if (bytes < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (bytes <= 0 || size_t(bytes) > sizeof(packet)) { failed("Pacote local inválido"); return; }
    try {
        const auto args = json::parse(packet,packet+bytes);
        command = args.at("command").get<std::string>();
        result = {{"ok",true},{"command",command}};
        extended = false;
        if (!incident.empty() && command == "status") result["case"] = incident;
        if (!incident.empty() && (command == "reset" || command == "time" || command == "reload"))
            throw std::runtime_error(command + ": indisponível com a ocorrência aberta. Use live stop e live connect --case");
        if (command == "pause") paused = true;
        else if (command == "resume") paused = false;
        else if (command == "step") paused = step = true;
        else if (command == "stop") stop = true;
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
                observer = lookPose(readVec3(args.at("eye"), "eye"), readVec3(args.at("look"), "look"));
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
            period = h < 6 || h >= 19 ? 2 : h < 17 ? 0 : 1;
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
    detached.eye = observer->eye;
    detached.forward = observer->forward;
    detached.zoom = 1;
    detached.focus.aperture = 0;
    return detached;
}

void Live::presented(const Renderer& renderer, const View& view, const Exploration* player) {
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
        for (size_t i = 0; i < std::min<size_t>(player->doors.size(),32); ++i) {
            const auto mask = uint32_t(1) << i;
            if (bool(openDoors & mask) == player->doors[i].open) continue;
            openDoors ^= mask;
            event(player->doors[i].open ? "opening" : "closing");
            events.back()["door"] = i;
        }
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
    result.update({{"pid",getpid()},{"tick",ticks},{"paused",paused},{"seconds",view.time},
        {"camera",xyz(camera.eye)},{"room",zone ? zone->name : "Exterior"},{"player",xyz(view.eye)},
        {"forward",xyz(camera.forward)},{"player_forward",xyz(view.forward)},{"examined",player ? examined : 0u},
        {"held",player ? held : -1},{"open_doors",player ? openDoors : 0u},{"action",player && player->action() ? player->action() : ""},
        {"daylight",xyz(view.daylight)},{"rain",view.rain},{"lamp",view.lamp},{"flashlight",view.flashlight},
        {"graphics",{{"ao",view.ao},{"shadows",view.shadows},{"reflections",view.reflections},{"rays",view.rays},
        {"temporal",view.temporal},{"indirect",view.indirect},{"atmosphere",view.atmosphere},
        {"autoExposure",view.autoExposure},{"depthOfField",view.depthOfField},{"upscale",upscaleKeys[size_t(view.upscale)]}}},
        {"focus",{{"distance",view.focus.distance},{"aperture",view.focus.aperture}}},{"debug",view.debug},{"gpu_ms",m.gpuMs},{"visible",m.visibleTriangles}});
    send(result);
}
}
