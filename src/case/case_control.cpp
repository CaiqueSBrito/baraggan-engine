#include "case_control.hpp"
#include "../blueprint/blueprint.hpp"
#include "case.hpp"
#include "../gameplay/driving.hpp"
#include "../gameplay/case_actions.hpp"
#include "../blueprint/domains/criaturas.hpp"
#include "../world/navigation.hpp"
#include "../gameplay/player_actions.hpp"
#include "../diagnostics/replay.hpp"
#include "../render/renderer.hpp"
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keyboard.h>
#include <imgui.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <set>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
using nlohmann::json;

constexpr const char* difficulties[]{"easy","normal","hard","extreme"};
constexpr const char* outcomes[]{"open","success","partial","failure"};
constexpr const char* sections[]{"residents","inventory","contract","evidence","player","dialogue","doors","npcs","creatures",
                                 "hint","message","clock","power","interface","vehicle"};
constexpr float arrival = .071f;     // raio de chegada a cada ponto da rota
constexpr float level = .5f;         // desnível até o ponto em que os pés ainda estão no andar dele
constexpr float advance = .01f;      // menos que isto não conta como avanço
constexpr unsigned stalled = 60;     // quadros sem avanço até declarar bloqueio

// Teclas que `Case::key` atende mesmo com um painel aberto.
constexpr bool anytime(SDL_Scancode key) {
    switch (key) {
    case SDL_SCANCODE_N: case SDL_SCANCODE_TAB: case SDL_SCANCODE_I: case SDL_SCANCODE_F1: case SDL_SCANCODE_F6:
    case SDL_SCANCODE_F7: case SDL_SCANCODE_F5: case SDL_SCANCODE_F9: case SDL_SCANCODE_F: return true;
    default: return false;
    }
}

json xyz(const OriginFrame& origin, vec3 local) {
    const auto p = origin.toGlobal(LocalPoint{local}).value;
    auto round = [](double x) { return std::round(x*1000)/1000; };
    return {round(p.x),round(p.y),round(p.z)};
}

const char* roomAt(const Room& room, vec3 at) {
    const auto* zone = room.zone(at);
    return zone ? zone->name : "Exterior";
}

GlobalPoint destination(const json& value, double floor) {
    const bool flat = value.size() == 2;
    return {{value.at(0).get<double>(), flat ? floor : value.at(1).get<double>(), value.at(flat ? 1 : 2).get<double>()}};
}

const json* find(const json& root, std::string_view path) {
    const json* at = &root;
    while (!path.empty()) {
        const auto dot = path.find('.');
        const std::string key(path.substr(0,dot));
        path = dot == path.npos ? std::string_view{} : path.substr(dot+1);
        if (at->is_array()) {
            size_t index = 0;
            const auto [end,error] = std::from_chars(key.data(),key.data()+key.size(),index);
            if (error != std::errc{} || end != key.data()+key.size() || index >= at->size()) return nullptr;
            at = &(*at)[index];
        } else {
            const auto it = at->is_object() ? at->find(key) : at->end();
            if (!at->is_object() || it == at->end()) return nullptr;
            at = &*it;
        }
    }
    return at;
}

// Campos que mudaram, sem índice de lista: "/player/position/0" vira "player.position".
json changes(const json& before, const json& after) {
    const json a = before.flatten(), b = after.flatten();
    std::set<std::string> paths;
    auto add = [&](std::string_view pointer) {
        std::string path;
        for (size_t at = 1; at <= pointer.size();) {
            const auto end = std::min(pointer.find('/',at),pointer.size());
            const auto key = pointer.substr(at,end-at);
            if (!key.empty() && std::ranges::all_of(key,[](char c) { return c >= '0' && c <= '9'; })) break;
            if (!path.empty()) path += '.';
            for (size_t i = 0; i < key.size(); ++i) // desfaz ~1 e ~0 do JSON Pointer
                path += key[i] != '~' ? key[i] : key[++i] == '1' ? '/' : '~';
            at = end+1;
        }
        if (path != "clock" && path != "message") paths.insert(std::move(path));
    };
    for (const auto& [key,value] : b.items()) if (!a.contains(key) || a[key] != value) add(key);
    for (const auto& [key,value] : a.items()) if (!b.contains(key)) add(key);
    return paths;
}
}

CaseControl::CaseControl(Case* game, Exploration& player, const Room& room, View& view,
                         std::function<vec3(std::string_view)> locate, std::function<void()> startGamepad, PlayPort port)
    : game(game), player(&player), room(&room), view(&view), locate(std::move(locate)), startGamepad(std::move(startGamepad)),
      port(std::move(port)) {}

void CaseControl::rebind(Case* next, Exploration& body, const Room& scene, View& camera) noexcept {
    cancelDrive();
    game = next;
    player = &body;
    room = &scene;
    view = &camera;
    if ((job == Job::Press || job == Job::Hold) && pressed != typed.get())
        pressed = port.action(pressed->id);
    navigator.reset();

    route.reset();
}

CaseControl::~CaseControl() { unplug(); }

SDL_Scancode CaseControl::holding() const { return job == Job::Hold ? pressed->key : SDL_SCANCODE_UNKNOWN; }

bool CaseControl::command(const std::string& name, const json& args) {
    if (name != "state" && name != "act" && name != "wait" && name != "why" && name != "drive") return false;
    reply = nullptr;
    action = name;
    if (name == "drive") startDrive(args);
    else if (name == "state") {
        json full = state();
        if (args.contains("section")) {
            const auto section = args["section"].get<std::string>();
            if (std::ranges::find(sections,section) == std::end(sections)) {
                fail("state","section","seção desconhecida: "+section,
                     "Use residents, inventory, contract, evidence, player, dialogue, doors, npcs, creatures, hint, message, clock, power, interface ou vehicle");
                return true;
            }
            if (!full.contains(section)) {
                fail("state","section",section+" não existe nesta partida","Consulte live state sem --section");
                return true;
            }
            full = json{{section,std::move(full[section])}};
        }
        finish({{"ok",true},{"state",std::move(full)}});
    } else if (name == "why") finish(why(args.at("target")));
    else {
        before = state();
        if (name == "act") act(args); else expect(args);
    }
    return true;
}

json CaseControl::creature(const Creature& c) const {
    const auto& species = c.species();
    const auto id = [](const auto& list, int i) { return i < 0 ? json() : json(list[size_t(i)].id); };
    json lost = json::array(), percepts = json::array(), wounds = json::object();
    for (size_t i = 0; i < species.parts.size(); ++i) {
        if (c.wounds().lost(int(i))) lost.push_back(species.parts[i].id);
        wounds[species.parts[i].id] = c.wounds().share(int(i));
    }
    for (const auto& p : c.percepts()) {
        const auto who = beastsPresence(*player->systems->beasts,p.presence);
        percepts.push_back({{"sense",idOf(p.sense)},{"presence",who.empty() ? json() : json(who)},{"strength",p.strength},
                            {"distance",p.distance},{"position",xyz(view->origin,p.point)}});
    }
    return {{"species",species.id},{"name",species.name},{"position",xyz(view->origin,c.feet())},{"yaw",glm::degrees(c.yaw())},
            {"room",roomAt(*room,c.center())},{"alive",c.alive()},{"visible",c.manifested()},{"life",c.wounds().life()},{"speed",c.speed()},
            {"decision",label(c.decision())},{"reason",reason(c.decision())},{"clip",idOf(c.pose())},
            {"stage",id(species.stages,c.stage())},{"form",id(species.forms,c.form())},
            {"mutation",id(species.mutations,c.mutation())},{"mutationProgress",c.mutationProgress()},
            {"lost",std::move(lost)},{"wounds",std::move(wounds)},{"percepts",std::move(percepts)}};
}

json CaseControl::state() const {
    const int minutes = int(port.daySecond())/60;
    json s{{"power",port.power()},{"clock",std::format("{:02}:{:02}",minutes/60,minutes%60)},{"message",port.message()},
           {"hint",game ? game->prompt_ : port.hint()},{"npcs",json::object()},{"doors",json::array()}};
    s["player"] = {{"position",xyz(view->origin,player->feet())},{"room",roomAt(*room,view->eye)},{"seated",(game && game->seated()) || player->seated()},
        {"target",player->target >= 0 && player->target < room->doors ? json("door/"+std::to_string(player->target)) : json()}};
    const Driving* car = port.vehicle ? port.vehicle() : nullptr;
    if (car || (game && !room->vehicle.empty())) {
        s["vehicle"] = {{"steering",car ? car->steering() : game->steering()},{"parts",json::object()}};
        for (size_t i = 0; i < std::min(room->vehicle.size(),maxRig); ++i)
            s["vehicle"]["parts"][room->vehicle[i].id] = glm::degrees(partAngle(room->vehicle[i],view->vehicle));
    }
    if (car) {
        json& one = s["vehicle"];
        constexpr const char* seats[]{nullptr,"driver","passenger"};
        constexpr const char* cameras[]{"cabin","chase","shoulder"};
        one["seat"] = car->riding() ? json(seats[size_t(car->seat())]) : json();
        one["camera"] = cameras[size_t(car->camera())];
        one["transition"] = car->transitioning();
        one["engine"] = car->engine();
        one["speed"] = car->speed();
        one["rpm"] = car->rpm();
        one["gear"] = car->gear();
        one["direction"] = car->direction();
        one["position"] = xyz(view->origin,car->position());
        one["yaw"] = glm::degrees(car->yaw());
        one["upright"] = car->upright();
        one["handbrake"] = car->handbrake();
        one["resting"] = car->resting();
        one["headlights"] = car->headlights();
        one["wipers"] = car->wipers();
        one["hazard"] = car->hazard();
        one["radio"] = car->radio();
        one["horn"] = car->horn();
        one["cargo"] = car->cargo().empty() ? json() : json(car->cargo());
        one["wheels"] = json::array();
        for (const auto& wheel : car->wheels())
            one["wheels"].push_back({{"contact",wheel.contact},{"grip",wheel.grip},{"travel",wheel.travel},{"slip",wheel.slip}});
    }
    const auto* machine = player->blueprintMachine();
    if (player->trigger >= 0) s["player"]["target"] = room->triggers[player->trigger].object;
    // Personagens criados no editor e controlados por blueprint.
    if (machine) for (const auto& npc : machine->npcs()) {
        if (player->claimed(npc.id)) continue; // Quem a ocorrência encena está em residents.
        s["npcs"][npc.id] = {{"position",xyz(view->origin,npc.feet)},{"room",roomAt(*room,npc.feet+vec3(0,1,0))},{"walking",npc.walking},
                             {"speech",npc.speechRemaining > 0.f && npc.speech ? json(*npc.speech) : json()}};
    }
    for (int i = 0; i < room->doors; ++i) {
        const auto& door = player->doors[i];
        const float goal = door.open ? std::numbers::pi_v<float>*.5f : 0.f;
        s["doors"].push_back({{"state",door.blocked ? "blocked" : std::abs(door.angle-goal) > .01f ? "moving" : door.open ? "open" : "closed"},
                              {"locked",player->locked(i)}});
    }
    for (const auto& thing : room->things) if (thing.kind == Target::Kind::Door) s["doors"][size_t(thing.body)]["id"] = thing.id;
    if (const auto* wild = port.creatures()) for (size_t i = 0; i < wild->size(); ++i) {
        const auto& id = wild->id(i);
        auto& one = s["creatures"][id] = creature(wild->creature(i));
        if (game && game->fallen_) if (const auto hips = game->fallen_->hips(id))
            one["fallen"] = {{"hips",xyz(view->origin,*hips)},{"settled",game->fallen_->settled(id)}};
    }
    s["load_revision"] = game ? game->loadRevision : 0;
    s["on_ground"] = player->onGround();
    if (game) occurrence(s);
    return s;
}

void CaseControl::occurrence(json& s) const {
    const auto fallen = [&](std::string_view id, json& one) {
        if (const auto hips = game->fallen_ ? game->fallen_->hips(id) : std::nullopt)
            one["fallen"] = {{"hips",xyz(view->origin,*hips)},{"settled",game->fallen_->settled(id)}};
    };
    for (const auto& npc : room->npcs) if (game->fallen_ && game->fallen_->hips(npc.id)) fallen(npc.id,s["npcs"][npc.id]);
    for (int i = 0; i < int(game->state.members.size()); ++i) {
        const auto& actor = game->state.actors[i];
        json one{{"alive",actor.alive},{"visible",actor.visible},{"position",xyz(view->origin,actor.feet)},
                 {"room",roomAt(*room,actor.feet+vec3(0,1,0))}};
        if (game->person(i)) one.update({{"speaking",game->state.speaking == i},{"interviews",game->interviews(i)}});
        fallen(game->bodyId(i),one);
        s["residents"][std::string(game->state.members[size_t(i)].id)] = std::move(one);
    }
    s["inventory"] = game->inventory();
    s["inventory"].update({{"loaded",game->loaded()},{"reserve",game->reserve()},
                           {"medical",game->clinic().bandages()+game->clinic().antiseptic()}});
    const std::pair<const char*,bool> panels[]{
        {"inventory",game->items().bagOpen()},{"notebook",game->page() == "caderno"},{"guide",game->page() == "guia"},
        {"report",game->page() == "relatorio"},{"clinic",game->careOpen()},{"monitor",game->cameras().monitorOpen()},
        {"photo",game->cameras().photoMode()},{"gadgets",game->gadgets().windowOpen()}};
    json open = json::array();
    for (const auto& [id,shown] : panels) if (shown) open.push_back(id);
    const auto box = game->gadgets().carried(DeviceKind::Amplifier);
    s["interface"] = {{"panels",std::move(open)},{"difficulty",difficulties[game->story().difficulty()]},
                      {"photos",game->story().notebook().photoCount()},{"carried",box.empty() ? json() : json(box)}};
    const int payout = game->finished() ? game->payout() : 0;
    s["contract"] = {{"outcome",outcomes[int(game->outcome())]},{"payment",game->agreedPayment},
                     {"payout",payout},{"received",game->received()}};
    s["evidence"] = game->evidence();
    if (!game->spec_.hasCast()) return;
    const bool talking = game->talking();
    const int who = talking ? game->resident(game->story().talking()) : -1;
    const std::string_view section = talking ? game->story().talkSection() : std::string_view{};
    json topics = json::array();
    if (talking) for (const auto& t : game->story().sectionTopics())
        topics.push_back({{"id", t.id}, {"title", t.title}});
    s["dialogue"] = {{"open", talking},
        {"resident", who >= 0 ? json(game->state.members[size_t(who)].id) : json()},
        {"section", talking && !section.empty() ? json(section) : json()},
        {"topics", std::move(topics)}};
}

json CaseControl::why(const std::string& target) const {
    const auto refuse = [&](std::string cause, std::string_view fix) {
        return json{{"ok",false},{"error",{{"entity",target},{"field","target"},{"cause",std::move(cause)},{"fix",fix}}}};
    };
    json conditions = json::array();
    const auto add = [&](std::string_view id, bool met, json expected, json actual, std::string_view fix) {
        conditions.push_back({{"id",id},{"met",met},{"expected",std::move(expected)},{"actual",std::move(actual)},{"fix",fix}});
    };
    const auto gates = [&](const Case::Gates& list) {
        for (size_t i = 0; i < list.count; ++i) add(list.items[i].id,list.items[i].met,true,list.items[i].met,list.items[i].fix);
    };
    const auto require = [&](const std::vector<Requirement>& list) {
        for (const auto& one : list) add(one.id,one.met,one.expected,one.actual,one.fix);
    };
    const auto slash = target.find('/');
    const auto kind = target.substr(0,slash), id = slash == target.npos ? std::string() : target.substr(slash+1);
    if (!game && (kind == "line" || kind == "outcome"))
        return refuse(kind == "line" ? "não há falas sem ocorrência" : "não há desfecho sem ocorrência",
                      "Abra uma ocorrência com live connect --case ID");
    if (kind == "line") {
        const auto found = game->spec_.hasCast() ? game->story().findTopic(id) : std::nullopt;
        if (!found) return refuse("fala inexistente nesta ocorrência: "+id,"Consulte os IDs em live state --section dialogue");
        require(game->lineRequirements(found->npcId,found->topic.when));
    } else if (kind == "action") {
        const auto* found = port.action(id);
        if (!found) return refuse("ação inexistente: "+id,"Consulte os IDs em src/gameplay/case_actions.hpp");
        if (!game) {
            // As outras teclas chegam sempre ao jogo e às regras.
            if (found->key == SDL_SCANCODE_E) {
                const bool heard = player->usable() || player->awaits(PlayerActions::idOf(found->key,found->shift));
                add("aim",heard,true,heard,"Mire numa porta, num personagem ou num objeto com uso.");
            }
        } else {
            if (!anytime(found->key)) {
                const bool free = !game->paused() && !game->pointerOpen();
                add("free",free,true,free,"Feche o painel ou o inventário aberto.");
            }
            gates(game->actionGates(found->key));
        }
    } else if (kind == "outcome" && id == "success") {
        require(game->successRequirements());
    } else return refuse("alvo desconhecido","Use line/ID, action/AÇÃO ou outcome/success");
    const bool available = std::ranges::all_of(conditions,[](const json& c) { return c["met"].get<bool>(); });
    return {{"ok",true},{"target",target},{"available",available},{"conditions",std::move(conditions)}};
}

void CaseControl::begin(Job next, float seconds) {
    job = next;
    cabPassage_ = false;
    ticks = moved = 0;
    limit = unsigned(std::ceil(std::max(seconds,0.f)/float(Replay::step)));
}

void CaseControl::finish(json value) {
    job = Job::None;
    reply = std::move(value);
}

void CaseControl::fail(std::string_view entity, std::string_view field, std::string cause, std::string_view fix) {
    finish({{"ok",false},{"error",{{"entity",entity},{"field",field},{"cause",std::move(cause)},{"fix",fix}}}});
}

bool CaseControl::validateDrive() {
    if (!driving() || (port.canDrive && port.canDrive())) return true;
    fail("drive","vehicle","a condução não está disponível","Feche o painel, assuma o volante e pare o piloto automático");
    return false;
}

void CaseControl::cancelDrive() {
    if (driving()) fail("drive","connection","a conexão foi encerrada","Conecte novamente e peça uma nova condução");
}

void CaseControl::startDrive(const json& args) {
    double seconds = 0, throttle = 0, brake = 0, steer = 0;
    const auto number = [&](const char* field, double& value, double low, double high, bool required) {
        const auto it = args.find(field);
        if (it == args.end()) {
            if (!required) return true;
        } else if (it->is_number()) {
            value = it->get<double>();
            if (std::isfinite(value) && value >= low && value <= high && (!required || value > 0)) return true;
        }
        fail("drive",field,"valor numérico fora do intervalo permitido","Informe um número finito no intervalo permitido");
        return false;
    };
    if (!args.is_object()) return fail("drive","seconds","argumentos inválidos","Informe seconds e os controles de condução");
    if (!number("seconds",seconds,0,30,true) || !number("throttle",throttle,0,1,false) ||
        !number("brake",brake,0,1,false) || !number("steer",steer,-1,1,false)) return;
    const auto handbrake = args.find("handbrake");
    if (handbrake != args.end() && !handbrake->is_boolean())
        return fail("drive","handbrake","o freio de mão precisa ser booleano","Informe true ou false");
    if (!port.canDrive || !port.canDrive())
        return fail("drive","vehicle","a condução não está disponível","Feche o painel, assuma o volante e pare o piloto automático");
    drive_ = {.throttle = float(throttle), .brake = float(brake), .steer = float(steer),
              .handbrake = handbrake != args.end() && handbrake->get<bool>()};
    driveTicks_ = 0;
    drivenVehicle_ = nullptr;
    begin(Job::Drive,std::max(float(seconds),std::numeric_limits<float>::min()));
}

void CaseControl::act(const json& args) {
    action = args.at("verb").get<std::string>();
    if (action == "walk") return walk(args);
    if (action == "look") return look(args);
    if (action == "say") return say(args);
    if (action == "pad") return pad(args);
    if (action == "key") return key(args);
    if (action == "click") return begin(Job::Click,0);
    if (action == "item") return item(args);
    if (action != "press" && action != "hold")
        return fail("act","verb","ação desconhecida: "+action,"Use walk, look, press, hold, key, click, item, say ou pad");
    const auto id = args.at("action").get<std::string>();
    pressed = port.action(id);
    if (!pressed) return fail(action,"action","ação inexistente: "+id,"Consulte os IDs em src/gameplay/case_actions.hpp");
    if (action == "press") {
        if (pressed->hold) return fail(id,"action","a ação precisa ficar segurada","Use act hold "+id+" --seconds S");
        return begin(Job::Press,id == "cab" ? 2.4f : 0.f);
    }
    // Uma regra pode pedir que qualquer ação fique segurada.
    const float seconds = args.at("seconds");
    if (!(seconds > 0)) return fail(id,"seconds","o tempo precisa ser maior que zero","Informe --seconds em segundos");
    begin(Job::Hold,seconds);
}

void CaseControl::key(const json& args) {
    const auto name = args.at("key").get<std::string>();
    const auto code = SDL_GetScancodeFromName(name.c_str());
    if (code == SDL_SCANCODE_UNKNOWN)
        return fail(name,"key","tecla desconhecida: "+name,"Use o nome da SDL, como Right, Space, 1 ou F3");
    typed = std::make_unique<const CaseAction>(CaseAction{"",code,false,false,nullptr,0});
    pressed = typed.get();
    begin(Job::Press,0);
}

void CaseControl::item(const json& args) {
    const auto verb = args.at("do").get<std::string>();
    Items& items = *player->systems->items;
    if (verb == "stow") {
        if (items.wielded().empty()) return fail("item","do","nada está equipado","Equipe antes com act item equip ID");
        items.unequip();
        return begin(Job::Look,0);
    }
    const auto id = args.value("id",std::string());
    if (verb == "carry") {
        if (!items.gadgets().setAmpCarried(id,true))
            return fail(id,"id","o aparelho não existe ou há outro nas mãos","Consulte live state --section interface e apoie a outra caixa");
        return begin(Job::Look,0);
    }
    if (verb != "take" && verb != "store" && verb != "equip")
        return fail("item","do","operação desconhecida: "+verb,"Use take, store, equip, stow ou carry");
    if (!items.known(id)) return fail(id,"id","item inexistente: "+id,"Consulte os IDs em live state --section inventory");
    if (auto refused = verb == "take" ? items.withdraw(id) : verb == "store" ? items.store(id) : items.equip(id); !refused.empty())
        return fail(id,"do",std::move(refused),"Confira live state --section inventory");
    begin(Job::Look,0);
}

void CaseControl::walk(const json& args) {
    if (game && game->seated()) return fail("walk","to","o jogador está na cabine","Desembarque primeiro com press cab");
    if (player->seated()) return fail("walk","to","o jogador está sentado","Saia do assento primeiro com press cab");
    if (game && (game->pointerOpen() || game->paused())) return fail("walk","to","há um painel aberto","Feche o painel antes de andar");
    const auto& to = args.at("to");
    const vec3 feet = player->feet();
    const auto global = destination(to,feet.y);
    vec3 goal = view->origin.toLocal(global).value;
    const vec3 points[]{feet,goal};
    const auto terrain = surroundings(*room,points);
    // Com dois números, o destino assenta no piso alcançável a partir de onde o jogador está.
    if (to.size() == 2) goal.y = support(*room,xz(goal),feet.y+.5f,terrain);
    navigator = std::make_unique<Navigator>(terrain,terrain.low,terrain.high);
    navigator->rebuild(*room);
    route = std::make_unique<Route>();
    route->goal = goal;
    if (!search(feet))
        return fail("walk","to",std::format("sem caminho até [{:.2f}, {:.2f}]",global.value.x,global.value.z),
                    "Abra as portas do caminho ou escolha um ponto livre");
    last = feet;
    begin(Job::Walk,args.value("timeout",20.f));
}

void CaseControl::translate(vec3 d) {
    last += d;
    if (route) {
        route->goal += d;
        for (Waypoint& point : route->points) point.p += d;
    }
    if (navigator) navigator->translate(d);
}

bool CaseControl::search(vec3 feet) {
    const Driving* car = port.vehicle ? port.vehicle() : nullptr;
    navigator->updateGeometry(*view,car ? std::optional{car->footprint()} : std::nullopt);
    return navigator->seek(*route,feet,route->goal,onFoot);
}

void CaseControl::step(ReplayInput& controls) {
    const vec3 feet = player->feet();
    while (route->next < route->points.size() &&
           norm2(xz(route->points[route->next].p)-xz(feet)) <= arrival*arrival) ++route->next;
    if (route->next >= route->points.size()) return;
    const vec2 delta = xz(route->points[route->next].p)-xz(feet);
    view->forward = glm::normalize(vec3(delta.x,0,delta.y));
    controls.movement = {.direction = {0,1}};
}

vec3 CaseControl::target(const std::string& id) const {
    if (game) {
        for (size_t i = 0; i < game->state.members.size(); ++i)
            if (id == game->state.members[i].id) return game->state.actors[i].feet+vec3(0,game->state.members[i].creature ? .12f : 1.1f,0);
        for (const auto& trace : game->spec_.traces) if (id == trace.id) return trace.position;
    }
    if (const auto* wild = port.creatures())
        for (size_t i = 0; i < wild->size(); ++i) if (id == wild->id(i)) return wild->creature(i).center();
    if (id.starts_with("door/")) {
        int door = -1;
        const auto [end,error] = std::from_chars(id.data()+5,id.data()+id.size(),door);
        if (error != std::errc{} || end != id.data()+id.size() || door < 0 || door >= room->doors)
            throw std::runtime_error("Porta inexistente: "+id);
        const auto& body = player->body(door);
        return point(body.center,(body.bottom+body.top)*.5f);
    }
    constexpr vec3 chest{0,1.1f,0};
    if (const auto* machine = player->blueprintMachine())
        for (const auto& npc : machine->npcs()) if (id == npc.id) return npc.feet+chest;
    for (const auto& npc : room->npcs) if (id == npc.id) return npc.feet+chest;
    return locate(id);
}

void CaseControl::look(const json& args) {
    vec3 at;
    try {
        at = args.at("at").is_string() ? target(args["at"]) : view->origin.toLocal(destination(args["at"],view->eye.y)).value;
    } catch (const std::runtime_error& error) {
        return fail("look","at",error.what(),"Use um morador, uma criatura, um vestígio, door/N, um personagem ou objeto do editor ou X Y Z");
    }
    vec3 delta = at-view->eye;
    if (norm2(delta) < 1e-6f) return fail("look","at","o ponto coincide com o olho","Escolha um ponto à frente");
    if (norm2(xz(delta)) < 1e-6f) delta.z = .002f;
    view->forward = glm::normalize(delta);
    begin(Job::Look,0);
}

void CaseControl::say(const json& args) {
    if (!game) return fail("say","line","não há falas sem ocorrência","Abra uma ocorrência com live connect --case ID");
    const auto id = args.at("line").get<std::string>();
    const auto found = game->spec_.hasCast() ? game->story().findTopic(id) : std::nullopt;
    if (!found) return fail("say","line","fala inexistente nesta ocorrência: "+id,"Consulte live state --section dialogue");
    const int r = game->resident(found->npcId);
    const std::string resident = r >= 0 ? std::string(game->state.members[size_t(r)].id) : found->npcId;
    if (!game->talking() || game->story().talking() != found->npcId)
        return fail(id,"line","a conversa com "+resident+" não está aberta",
                    "Aproxime-se, use look --at "+resident+" e press talk");
    if (const auto gate = game->topicGate(found->topic.when); !gate.met) return fail(id,"line","assunto indisponível",gate.fix);
    sayTopic_ = SayTopic{found->npcId, found->topic.id, found->topic.category, found->topic.text};
    spoken = false;
    begin(Job::Say,args.value("timeout",10.f));
}

void CaseControl::unplug() {
    if (joystick) SDL_CloseJoystick(joystick);
    if (device) SDL_DetachVirtualJoystick(device);
    joystick = nullptr;
    device = 0;
}

// Liga, desliga e mexe num controle virtual. `buttons` e `axes` descrevem o estado inteiro, que fica até o próximo pedido.
void CaseControl::pad(const json& args) {
    if (!args.value("connected",true)) unplug();
    else {
        if (!device) {
            // Sem tela não há foco; o SDL descartaria as entradas do controle.
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
            startGamepad();
            SDL_VirtualJoystickDesc desc;
            SDL_INIT_INTERFACE(&desc);
            desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
            desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
            if (args.value("kind","xbox") == "ps5") { // Identificação do DualSense.
                desc.vendor_id = 0x054c;
                desc.product_id = 0x0ce6;
            }
            desc.name = "Controle virtual";
            desc.userdata = &rumble;
            desc.Rumble = [](void* data, Uint16 low, Uint16 high) {
                auto& felt = *static_cast<Rumble*>(data);
                felt.count += low || high;
                felt.low = low;
                felt.high = high;
                felt.strongest = std::max({felt.strongest,low,high});
                return true;
            };
            device = SDL_AttachVirtualJoystick(&desc);
            joystick = device ? SDL_OpenJoystick(device) : nullptr;
            if (!joystick) {
                unplug();
                return fail("pad","connected",std::string("controle virtual indisponível: ")+SDL_GetError(),"Confira a compilação do SDL");
            }
        }
        const auto buttons = args.value("buttons",json::array()), axes = args.value("axes",json::object());
        for (const auto& name : buttons)
            if (SDL_GetGamepadButtonFromString(name.get<std::string>().c_str()) == SDL_GAMEPAD_BUTTON_INVALID)
                return fail("pad","buttons","botão desconhecido: "+name.get<std::string>(),"Use os nomes do SDL: a, b, x, y, leftshoulder, dpup");
        for (const auto& [name,value] : axes.items())
            if (SDL_GetGamepadAxisFromString(name.c_str()) == SDL_GAMEPAD_AXIS_INVALID)
                return fail("pad","axes","eixo desconhecido: "+name,"Use leftx, lefty, rightx, righty, lefttrigger ou righttrigger");
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
            SDL_SetJoystickVirtualButton(joystick,i,std::ranges::any_of(buttons,[&](const json& name) {
                return SDL_GetGamepadButtonFromString(name.get<std::string>().c_str()) == i; }));
        for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i) {
            const char* name = SDL_GetGamepadStringForAxis(SDL_GamepadAxis(i));
            const float value = axes.value(name,0.f);
            // O gatilho em repouso fica no fim negativo do eixo.
            const bool trigger = i == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || i == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            SDL_SetJoystickVirtualAxis(joystick,i,Sint16(std::lround(std::clamp(trigger ? 2*value-1 : value,-1.f,1.f)*32767.f)));
        }
    }
    begin(Job::Pad,args.value("seconds",.05f));
}

// Uma tecla por quadro, como quem navega pela entrevista: seção pelas setas, assunto pelo número.
void CaseControl::speak(ReplayInput& controls) {
    if (!game || !game->talking() || !sayTopic_) return;
    const auto tap = [&](SDL_Scancode code) {
        const CaseAction one{"", code, false, false, nullptr, 0};
        port.press(one, controls);
    };
    if (game->story().talkSection() != sayTopic_->category)
        return tap(SDL_SCANCODE_RIGHT);
    const auto topics = game->story().sectionTopics();
    int index = -1;
    for (int i = 0; i < int(topics.size()); ++i)
        if (topics[size_t(i)].id == sayTopic_->id) { index = i; break; }
    if (index < 0) return;
    if (index > 8 && game->story().talkFocus() != index) return tap(SDL_SCANCODE_DOWN);
    tap(index > 8 ? SDL_SCANCODE_RETURN : SDL_Scancode(SDL_SCANCODE_1 + index));
    spoken = true;
}

void CaseControl::expect(const json& args) {
    condition = args;
    const auto path = args.at("path").get<std::string>();
    const auto* value = find(before,path);
    if (!value) return fail("wait","path","caminho inexistente: "+path,"Consulte os caminhos com live state");
    if (args.contains("atLeast") && !args["atLeast"].is_number())
        return fail("wait","at-least","o mínimo não é um número","Informe um número em --at-least");
    if (args.contains("atLeast") && !value->is_number())
        return fail("wait","at-least",path+" não é um número","Use --equals ou --contains");
    if (args.contains("contains") && !value->is_array() && !value->is_string())
        return fail("wait","contains",path+" não é uma lista nem um texto","Use --equals ou --at-least");
    begin(Job::Wait,args.value("timeout",10.f));
    met();
}

bool CaseControl::met() {
    const json now = state();
    const auto* value = find(now,condition["path"].get<std::string>());
    const char* kind = condition.contains("atLeast") ? "atLeast" : condition.contains("contains") ? "contains" : "equals";
    const json& wanted = condition.at(kind);
    const auto holds = [&] {
        if (!value) return false;
        if (*kind == 'e') return *value == wanted;
        if (*kind == 'a') return value->is_number() && value->get<double>() >= wanted.get<double>();
        if (value->is_string())
            return wanted.is_string() && value->get_ref<const std::string&>().find(wanted.get<std::string>()) != std::string::npos;
        return value->is_array() && std::ranges::find(*value,wanted) != value->end();
    };
    const double elapsed = std::round(ticks*Replay::step*1000)/1000;
    const json actual = value ? *value : json();
    if (holds()) {
        finish({{"ok",true},{"elapsed",elapsed},{"actual",actual}});
        return true;
    }
    if (ticks >= limit)
        finish({{"ok",false},{"timeout",true},{"elapsed",elapsed},{"path",condition["path"]},
                {"expected",{{kind,wanted}}},{"actual",actual}});
    else if (game && game->paused())
        fail("wait","path","o inventário aberto pausa a simulação","Feche o inventário com press inventory");
    return false;
}

void CaseControl::input(ReplayInput& controls) {
    const bool first = ticks++ == 0;
    if (job == Job::Pad) return;
    controls.movement = {};
    switch (job) {
    case Job::Press: {
        if (!first) break;
        const Driving* car = std::string_view(pressed->id) == "cab" && port.vehicle ? port.vehicle() : nullptr;
        const bool couldStart = car && !car->transitioning();
        if (pressed->shift) SDL_SetModState(SDL_KMOD_LSHIFT);
        port.press(*pressed,controls);
        cabPassage_ = couldStart && port.vehicle() == car && car->transitioning();
        break;
    }
    case Job::Hold:
        if (first) {
            if (pressed->shift) SDL_SetModState(SDL_KMOD_LSHIFT);
            port.press(*pressed,controls);
        }
        controls.movement.grab = pressed->key == SDL_SCANCODE_G;
        break;
    case Job::Click: {
        // Como o gatilho do controle no visor: o clique cai no meio da tela, fora das janelas.
        auto& io = ImGui::GetIO();
        if (first) io.AddMousePosEvent(io.DisplaySize.x*.5f,io.DisplaySize.y*.5f);
        if (ticks <= 2) io.AddMouseButtonEvent(ImGuiMouseButton_Left,first);
        break;
    }
    case Job::Walk: if (route) step(controls); break;
    case Job::Say: if (!spoken) speak(controls); break;
    case Job::None: case Job::Look: case Job::Wait: case Job::Pad: case Job::Drive: break;
    }
}

void CaseControl::driveFrame(const Driving& car) {
    const auto vehicle = [&] {
        return json{{"position",xyz(view->origin,car.position())},{"speed",car.speed()},
                    {"steering",car.steering()},{"handbrake",car.handbrake()}};
    };
    if (driveTicks_ < limit) {
        if (++driveTicks_ == limit) drivenVehicle_ = vehicle();
        return;
    }
    finish({{"ok",true},{"action","drive"},{"ticks",driveTicks_},
            {"controls",{{"throttle",drive_.throttle},{"brake",drive_.brake},{"steer",drive_.steer},{"handbrake",drive_.handbrake}}},
            {"active",drivenVehicle_},{"released",true},{"vehicle",vehicle()}});
}

bool CaseControl::settle(json& result) {
    if (job != Job::None && ticks) {
        const auto done = [&] {
            const json after = state();
            finish({{"ok",true},{"action",action},{"ticks",ticks},{"message",after["message"]},{"changed",changes(before,after)}});
        };
        switch (job) {
        case Job::Press: {
            if (ticks == 1) {
                port.release(pressed->key);
                if (pressed->shift) SDL_SetModState(SDL_KMOD_NONE);
            }
            const Driving* car = cabPassage_ && port.vehicle ? port.vehicle() : nullptr;
            if (car && car->transitioning()) {
                if (ticks >= limit) fail("cab","timeout","a passagem do veículo não terminou","Feche o painel e tente de novo");
                break;
            }
            done();
            break;
        }
        case Job::Hold:
            if (ticks < limit) break;
            port.release(pressed->key);
            if (pressed->shift) SDL_SetModState(SDL_KMOD_NONE);
            done();
            break;
        case Job::Look: done(); break;
        case Job::Click: if (ticks >= 3) done(); break; // Aperta, solta e a tela recebe os dois.
        case Job::Pad: {
            if (ticks < limit) break;
            done();
            const char* prompt = game ? game->prompt_.c_str() : player->action();
            reply["pad"] = {{"connected",device != 0},{"prompt",padHint(prompt ? prompt : "")},
                            {"message",padHint(port.message().c_str())},{"guide",padGuide() ? json(padGuide()) : json()},
                            {"rumble",{{"count",rumble.count},{"low",rumble.low},{"high",rumble.high},{"strongest",rumble.strongest}}}};
            if (game) reply["pad"].update({{"aiming",game->items().braced()},{"photo",game->photoMode()},
                                           {"panel",game->pointerOpen() || game->paused()},{"holding",game->aid() && game->aid()->held}});
            rumble.strongest = 0;
            break;
        }
        case Job::Say:
            if (spoken && sayTopic_ && game->story().talkAnswer() == sayTopic_->text) done();
            else if (!game->talking()) fail(sayTopic_ ? sayTopic_->id : "", "line", "a conversa foi encerrada", "Abra a conversa outra vez");
            else if (ticks >= limit) fail(sayTopic_ ? sayTopic_->id : "", "timeout", "a fala não começou a tempo", "Aumente --timeout");
            break;
        case Job::Walk: {
            if (!route) {
                fail("walk","to","a partida mudou durante o percurso","Peça um novo caminho");
                break;
            }
            const vec3 feet = player->feet();
            const auto global = view->origin.toGlobal(LocalPoint{feet}).value;
            const auto at = std::format("[{:.2f}, {:.2f}]",global.x,global.z);
            if (norm2(feet-last) > advance*advance) { last = feet; moved = ticks; }
            // Uma rota parcial para perto do destino, talvez no andar errado: dali procura o resto.
            // Embaixo ou em cima do destino ainda não é chegar.
            const vec3 end = route->points.back().p;
            const bool ended = norm2(xz(end)-xz(feet)) <= arrival*arrival && std::abs(end.y-feet.y) <= level;
            if (ended && !route->partial) done();
            else if (ticks-moved >= stalled && port.covered()) fail("walk","to","há um painel aberto","Escolha uma opção ou feche o painel com live act key");
            else if (ticks-moved >= stalled) fail("walk","to","bloqueado em "+at,"Abra a porta ou contorne o obstáculo");
            else if (ticks >= limit) fail("walk","timeout","o tempo acabou em "+at,"Aumente --timeout");
            else if (ended && !search(feet)) fail("walk","to","sem caminho a partir de "+at,"Abra as portas do caminho ou escolha um ponto livre");
            break;
        }
        case Job::Wait: met(); break;
        case Job::None: case Job::Drive: break;
        }
    }
    if (job != Job::None) return false;
    result = std::move(reply);
    return true;
}
} // namespace venn
