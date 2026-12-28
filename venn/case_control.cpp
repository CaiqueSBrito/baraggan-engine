#include "case_control.hpp"
#include "blueprint.hpp"
#include "case.hpp"
#include "case_actions.hpp"
#include "domains/criaturas.hpp"
#include "navigation.hpp"
#include "player_actions.hpp"
#include "replay.hpp"
#include "renderer.hpp"
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keyboard.h>
#include <imgui.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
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
                                 "hint","message","clock","power","interface"};
constexpr const char* evidence[]{"denial","appetite","fever","television","party","clock","laundry","bed",
                                 "seal","trail","work","darenRecovered","body","meal"};
constexpr float arrival = .071f;     // raio de chegada a cada ponto da rota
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

json xyz(vec3 p) {
    auto round = [](float x) { return std::round(double(x)*1000)/1000; };
    return {round(p.x),round(p.y),round(p.z)};
}

const char* roomAt(const Room& room, vec3 at) {
    const auto* zone = room.zone(at);
    return zone ? zone->name : "Exterior";
}

vec3 vector(const json& value) { return {value.at(0).get<float>(),value.at(1).get<float>(),value.at(2).get<float>()}; }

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
    : game(game), player(player), room(room), view(view), locate(std::move(locate)), startGamepad(std::move(startGamepad)),
      port(std::move(port)) {}

CaseControl::~CaseControl() { unplug(); }

SDL_Scancode CaseControl::holding() const { return job == Job::Hold ? pressed->key : SDL_SCANCODE_UNKNOWN; }

bool CaseControl::command(const std::string& name, const json& args) {
    if (name != "state" && name != "act" && name != "wait" && name != "why") return false;
    reply = nullptr;
    action = name;
    if (name == "state") {
        json full = state();
        if (args.contains("section")) {
            const auto section = args["section"].get<std::string>();
            if (std::ranges::find(sections,section) == std::end(sections)) {
                fail("state","section","seção desconhecida: "+section,
                     "Use residents, inventory, contract, evidence, player, dialogue, doors, npcs, creatures, hint, message, clock, power ou interface");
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
    json lost = json::array(), percepts = json::array();
    for (size_t i = 0; i < species.parts.size(); ++i) if (c.wounds().lost(int(i))) lost.push_back(species.parts[i].id);
    for (const auto& p : c.percepts()) {
        const auto who = beastsPresence(*player.systems->beasts,p.presence);
        percepts.push_back({{"sense",idOf(p.sense)},{"presence",who.empty() ? json() : json(who)},{"strength",p.strength},
                            {"distance",p.distance},{"position",xyz(p.point)}});
    }
    return {{"species",species.id},{"name",species.name},{"position",xyz(c.feet())},{"room",roomAt(room,c.center())},
            {"alive",c.alive()},{"visible",c.manifested()},{"life",c.wounds().life()},{"speed",c.speed()},
            {"decision",label(c.decision())},{"reason",reason(c.decision())},{"clip",idOf(c.pose())},
            {"stage",id(species.stages,c.stage())},{"form",id(species.forms,c.form())},
            {"mutation",id(species.mutations,c.mutation())},{"mutationProgress",c.mutationProgress()},
            {"lost",std::move(lost)},{"percepts",std::move(percepts)}};
}

json CaseControl::state() const {
    const int minutes = int(port.daySecond())/60;
    json s{{"power",port.power()},{"clock",std::format("{:02}:{:02}",minutes/60,minutes%60)},{"message",port.message()},
           {"hint",port.hint()},{"npcs",json::object()},{"doors",json::array()}};
    s["player"] = {{"position",xyz(player.feet())},{"room",roomAt(room,view.eye)},{"seated",(game && game->seated()) || player.seated()},
        {"target",player.target >= 0 && player.target < room.doors ? json("door/"+std::to_string(player.target)) : json()}};
    const auto* machine = player.blueprintMachine();
    if (player.trigger >= 0) s["player"]["target"] = room.triggers[player.trigger].object;
    // Personagens criados no editor e controlados por blueprint.
    if (machine) for (const auto& npc : machine->npcs()) {
        if (player.claimed(npc.id)) continue; // Quem a ocorrência encena está em residents.
        s["npcs"][npc.id] = {{"position",xyz(npc.feet)},{"room",roomAt(room,npc.feet+vec3(0,1,0))},{"walking",npc.walking},
                             {"speech",npc.speechRemaining > 0.f && npc.speech ? json(*npc.speech) : json()}};
    }
    for (int i = 0; i < room.doors; ++i) {
        const auto& door = player.doors[i];
        const float goal = door.open ? std::numbers::pi_v<float>*.5f : 0.f;
        s["doors"].push_back({{"state",door.blocked ? "blocked" : std::abs(door.angle-goal) > .01f ? "moving" : door.open ? "open" : "closed"},
                              {"locked",player.locked(i)}});
    }
    for (const auto& thing : room.things) if (thing.kind == Target::Kind::Door) s["doors"][size_t(thing.body)]["id"] = thing.id;
    if (const auto* wild = port.creatures()) for (size_t i = 0; i < wild->size(); ++i) {
        const auto& id = wild->id(i);
        auto& one = s["creatures"][id] = creature(wild->creature(i));
        if (game && game->fallen_) if (const auto hips = game->fallen_->hips(id))
            one["fallen"] = {{"hips",xyz(*hips)},{"settled",game->fallen_->settled(id)}};
    }
    if (game) occurrence(s);
    return s;
}

void CaseControl::occurrence(json& s) const {
    const auto fallen = [&](std::string_view id, json& one) {
        if (const auto hips = game->fallen_ ? game->fallen_->hips(id) : std::nullopt)
            one["fallen"] = {{"hips",xyz(*hips)},{"settled",game->fallen_->settled(id)}};
    };
    for (const auto& npc : room.npcs) if (game->fallen_ && game->fallen_->hips(npc.id)) fallen(npc.id,s["npcs"][npc.id]);
    if (game->vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = game->state.actors[i];
        json one{{"alive",actor.alive},{"visible",actor.visible},{"position",xyz(actor.feet)},
                 {"room",roomAt(room,actor.feet+vec3(0,1,0))}};
        if (i < Parasite) one.update({{"speaking",game->state.speaking == i},{"interviews",game->interviews_[i]}});
        fallen(game->bodyId(i),one);
        s["residents"][Case::residentIds[i]] = std::move(one);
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
    const int payout = !game->finished() ? 0 : game->vennCast()
        ? game->agreedPayment*game->consequences_.evaluateOutcome().paidPercent/100 : game->spec_.payout(game->state.damaged);
    s["contract"] = {{"outcome",outcomes[int(game->outcome())]},{"payment",game->agreedPayment},
                     {"payout",payout},{"received",game->received()}};
    s["evidence"] = json::array();
    if (game->vennCast()) {
        static_assert(std::size(evidence) == size_t(Case::Evidence::Count));
        for (size_t i = 0; i < std::size(evidence); ++i)
            if (game->evidence_ & (1u << i)) s["evidence"].push_back(evidence[i]);
        const bool open = game->talking();
        const int who = open ? game->resident(game->story().talking()) : -1;
        const std::string_view section = open ? game->story().talkSection() : std::string_view{};
        json topics = json::array();
        if (open) for (const auto& t : game->story().sectionTopics())
            topics.push_back({{"id", t.id}, {"title", t.title}});
        s["dialogue"] = {{"open", open},
            {"resident", who >= 0 ? json(Case::residentIds[size_t(who)]) : json()},
            {"section", open && !section.empty() ? json(section) : json()},
            {"topics", std::move(topics)}};
    } else for (size_t i = 0; i < game->spec_.traces.size(); ++i)
        if (game->collected(i)) s["evidence"].push_back(game->spec_.traces[i].id);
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
    const auto slash = target.find('/');
    const auto kind = target.substr(0,slash), id = slash == target.npos ? std::string() : target.substr(slash+1);
    if (!game && (kind == "line" || kind == "outcome"))
        return refuse(kind == "line" ? "não há falas sem ocorrência" : "não há desfecho sem ocorrência",
                      "Abra uma ocorrência com live connect --case ID");
    if (kind == "line") {
        const auto found = game->vennCast() ? game->story().findTopic(id) : std::nullopt;
        if (!found) return refuse("fala inexistente nesta ocorrência: "+id,"Consulte os IDs em live state --section dialogue");
        const int r = game->resident(found->npcId);
        if (r >= 0) gates(game->talkGates(r));
        const auto gate = game->topicGate(found->topic.when);
        if (std::string_view(gate.id) == "terms") {
            std::vector<std::string> terms;
            for (const auto& term : found->topic.when.at("terms"))
                if (term.is_string()) terms.push_back(term.get<std::string>());
            json actual = json::array();
            for (int i = 0; i < int(Case::Evidence::Count); ++i)
                if (game->evidence_ & (1u << i) && std::ranges::any_of(terms,[&](const std::string& term) {
                        return std::string_view(Case::evidenceTitles[i]).find(term) != std::string_view::npos ||
                               std::string_view(Case::evidenceNotes[i]).find(term) != std::string_view::npos; }))
                    actual.push_back(Case::evidenceTitles[i]);
            add(gate.id,gate.met,json(terms),std::move(actual),gate.fix);
        } else if (*gate.fix) add(gate.id,gate.met,true,gate.met,gate.fix);
    } else if (kind == "action") {
        const auto* found = port.action(id);
        if (!found) return refuse("ação inexistente: "+id,"Consulte os IDs em venn/case_actions.hpp");
        if (!game) {
            // As outras teclas chegam sempre ao jogo e às regras.
            if (found->key == SDL_SCANCODE_E) {
                const bool heard = player.usable() || player.awaits(PlayerActions::idOf(found->key,found->shift));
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
        if (game->vennCast()) {
            const auto now = game->consequences_.evaluateOutcome();
            const bool host = game->state.actors[Daren].alive;
            add("host",host,true,host,"Mantenha o hospedeiro vivo.");
            add("escaped",!now.escaped,false,now.escaped,"Impeça a fuga da criatura.");
            add("killed",now.killed,true,now.killed,"Mate a criatura fora do hospedeiro.");
            add("living",now.living == Parasite,int(Parasite),now.living,"Mantenha os quatro moradores vivos.");
        } else {
            const auto found = game->tracesCollected(), total = game->spec_.traces.size();
            add("traces",found == total,total,found,"Colete os vestígios que faltam. [O]");
        }
    } else return refuse("alvo desconhecido","Use line/ID, action/AÇÃO ou outcome/success");
    const bool available = std::ranges::all_of(conditions,[](const json& c) { return c["met"].get<bool>(); });
    return {{"ok",true},{"target",target},{"available",available},{"conditions",std::move(conditions)}};
}

void CaseControl::begin(Job next, float seconds) {
    job = next;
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
    if (!pressed) return fail(action,"action","ação inexistente: "+id,"Consulte os IDs em venn/case_actions.hpp");
    if (action == "press") {
        if (pressed->hold) return fail(id,"action","a ação precisa ficar segurada","Use act hold "+id+" --seconds S");
        return begin(Job::Press,0);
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
    Items& items = *player.systems->items;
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
    if (player.seated()) return fail("walk","to","o jogador está sentado","Saia do assento primeiro com press cab");
    if (game && (game->pointerOpen() || game->paused())) return fail("walk","to","há um painel aberto","Feche o painel antes de andar");
    const auto& to = args.at("to");
    const vec3 feet = player.feet();
    vec3 goal = to.size() == 3 ? vector(to) : vec3(to.at(0).get<float>(),feet.y,to.at(1).get<float>());
    const vec3 points[]{feet,goal};
    const auto terrain = surroundings(room,points);
    // Com dois números, o destino assenta no piso alcançável a partir de onde o jogador está.
    if (to.size() == 2) goal.y = support(room,xz(goal),feet.y+.5f,terrain);
    navigator = std::make_unique<Navigator>(terrain,terrain.low,terrain.high);
    navigator->rebuild(room);
    route = std::make_unique<Route>();
    route->goal = goal;
    if (!search(feet))
        return fail("walk","to",std::format("sem caminho até [{:.2f}, {:.2f}]",goal.x,goal.z),
                    "Abra as portas do caminho ou escolha um ponto livre");
    last = feet;
    begin(Job::Walk,args.value("timeout",20.f));
}

bool CaseControl::search(vec3 feet) {
    navigator->updateGeometry(view);
    return navigator->seek(*route,feet,route->goal,onFoot);
}

void CaseControl::step(ReplayInput& controls) {
    const vec3 feet = player.feet();
    while (route->next < route->points.size() &&
           norm2(xz(route->points[route->next].p)-xz(feet)) <= arrival*arrival) ++route->next;
    if (route->next >= route->points.size()) return;
    const vec2 delta = xz(route->points[route->next].p)-xz(feet);
    view.forward = glm::normalize(vec3(delta.x,0,delta.y));
    controls.movement = {.direction = {0,1}};
}

vec3 CaseControl::target(const std::string& id) const {
    if (game) {
        if (game->vennCast()) for (int i = 0; i < ActorCount; ++i)
            if (id == Case::residentIds[i]) return game->state.actors[i].feet+vec3(0,i == Parasite ? .12f : 1.1f,0);
        for (const auto& trace : game->spec_.traces) if (id == trace.id) return trace.position;
    }
    if (const auto* wild = port.creatures())
        for (size_t i = 0; i < wild->size(); ++i) if (id == wild->id(i)) return wild->creature(i).center();
    if (id.starts_with("door/")) {
        int door = -1;
        const auto [end,error] = std::from_chars(id.data()+5,id.data()+id.size(),door);
        if (error != std::errc{} || end != id.data()+id.size() || door < 0 || door >= room.doors)
            throw std::runtime_error("Porta inexistente: "+id);
        const auto& body = player.body(door);
        return point(body.center,(body.bottom+body.top)*.5f);
    }
    constexpr vec3 chest{0,1.1f,0};
    if (const auto* machine = player.blueprintMachine())
        for (const auto& npc : machine->npcs()) if (id == npc.id) return npc.feet+chest;
    for (const auto& npc : room.npcs) if (id == npc.id) return npc.feet+chest;
    return locate(id);
}

void CaseControl::look(const json& args) {
    vec3 at;
    try {
        at = args.at("at").is_string() ? target(args["at"]) : vector(args["at"]);
    } catch (const std::runtime_error& error) {
        return fail("look","at",error.what(),"Use um morador, uma criatura, um vestígio, door/N, um personagem ou objeto do editor ou X Y Z");
    }
    vec3 delta = at-view.eye;
    if (norm2(delta) < 1e-6f) return fail("look","at","o ponto coincide com o olho","Escolha um ponto à frente");
    if (norm2(xz(delta)) < 1e-6f) delta.z = .002f;
    view.forward = glm::normalize(delta);
    begin(Job::Look,0);
}

void CaseControl::say(const json& args) {
    if (!game) return fail("say","line","não há falas sem ocorrência","Abra uma ocorrência com live connect --case ID");
    const auto id = args.at("line").get<std::string>();
    const auto found = game->vennCast() ? game->story().findTopic(id) : std::nullopt;
    if (!found) return fail("say","line","fala inexistente nesta ocorrência: "+id,"Consulte live state --section dialogue");
    const int r = game->resident(found->npcId);
    const char* resident = r >= 0 ? Case::residentIds[size_t(r)] : found->npcId.c_str();
    if (!game->talking() || game->story().talking() != found->npcId)
        return fail(id,"line",std::string("a conversa com ")+resident+" não está aberta",
                    std::string("Aproxime-se, use look --at ")+resident+" e press talk");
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
    case Job::Press:
        if (!first) break;
        if (pressed->shift) SDL_SetModState(SDL_KMOD_LSHIFT);
        port.press(*pressed,controls);
        break;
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
    case Job::Walk: step(controls); break;
    case Job::Say: if (!spoken) speak(controls); break;
    case Job::None: case Job::Look: case Job::Wait: case Job::Pad: break;
    }
}

bool CaseControl::settle(json& result) {
    if (job != Job::None && ticks) {
        const auto done = [&] {
            const json after = state();
            finish({{"ok",true},{"action",action},{"ticks",ticks},{"message",after["message"]},{"changed",changes(before,after)}});
        };
        switch (job) {
        case Job::Press:
            port.release(pressed->key);
            if (pressed->shift) SDL_SetModState(SDL_KMOD_NONE);
            done();
            break;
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
            const char* prompt = game ? game->prompt_.c_str() : player.action();
            reply["pad"] = {{"connected",device != 0},{"prompt",padHint(prompt ? prompt : "")},
                            {"message",padHint(port.message().c_str())},{"guide",padGuide() ? json(padGuide()) : json()},
                            {"rumble",{{"count",rumble.count},{"low",rumble.low},{"high",rumble.high},{"strongest",rumble.strongest}}}};
            if (game) reply["pad"].update({{"aiming",game->items().braced()},{"photo",game->photoMode()},
                                           {"panel",game->pointerOpen() || game->paused()},{"holding",game->holdingE_}});
            rumble.strongest = 0;
            break;
        }
        case Job::Say:
            if (spoken && sayTopic_ && game->story().talkAnswer() == sayTopic_->text) done();
            else if (!game->talking()) fail(sayTopic_ ? sayTopic_->id : "", "line", "a conversa foi encerrada", "Abra a conversa outra vez");
            else if (ticks >= limit) fail(sayTopic_ ? sayTopic_->id : "", "timeout", "a fala não começou a tempo", "Aumente --timeout");
            break;
        case Job::Walk: {
            const vec3 feet = player.feet();
            const auto at = std::format("[{:.2f}, {:.2f}]",feet.x,feet.z);
            if (norm2(feet-last) > advance*advance) { last = feet; moved = ticks; }
            // Uma rota parcial para perto do destino, talvez no andar errado: dali procura o resto.
            const bool ended = norm2(xz(route->points.back().p)-xz(feet)) <= arrival*arrival;
            if (ended && !route->partial) done();
            else if (ticks-moved >= stalled && port.covered()) fail("walk","to","há um painel aberto","Escolha uma opção ou feche o painel com live act key");
            else if (ticks-moved >= stalled) fail("walk","to","bloqueado em "+at,"Abra a porta ou contorne o obstáculo");
            else if (ticks >= limit) fail("walk","timeout","o tempo acabou em "+at,"Aumente --timeout");
            else if (ended && !search(feet)) fail("walk","to","sem caminho a partir de "+at,"Abra as portas do caminho ou escolha um ponto livre");
            break;
        }
        case Job::Wait: met(); break;
        case Job::None: break;
        }
    }
    if (job != Job::None) return false;
    result = std::move(reply);
    return true;
}
} // namespace venn
