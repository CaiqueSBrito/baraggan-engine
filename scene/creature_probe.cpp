// Banco de prova de criaturas: roda um roteiro JSON numa sala sintética e devolve o que cada uma fez.
// Compilado e conferido por test_creature.py.
#include <cstddef>

// Ligado com --wrap=_Znwm, como o perfil do jogo.
static size_t allocations = 0;
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) {
    ++allocations;
    return __real__Znwm(size);
}

#ifdef ONLY_FLOOR
// Só as rotas de chão, com a navigation.hpp que vier no caminho de inclusão: compara duas versões dela.
#include <navigation.hpp>
#include <renderer.hpp>
#include <cstdio>
#include <random>

int main() {
    using namespace venn;
    Room room;
    room.doors = 1;
    room.hasNavigation = true;
    const auto box = [&](float x0, float z0, float x1, float z1, float bottom, float top) {
        room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},bottom,top});
    };
    box(-.05f,1,.05f,1.9f,.015f,2.1f); // Porta.
    box(2,-2.6f,3,-2,0,.8f);
    box(-4.6f,-2.6f,-4.2f,-2.2f,0,.5f);
    box(-1,-1,1,1,0,.01f);
    box(4.4f,2.4f,4.8f,2.8f,0,.9f);
    box(-.1f,-3,.1f,1,0,2.84f);
    box(-.1f,1.9f,.1f,3,0,2.84f);
    box(-5.2f,-3.2f,-5,7.2f,0,2.84f);
    box(5,-3.2f,5.2f,7.2f,0,2.84f);
    room.bodies.push_back({{-2.5f,.5f},{.8f,.3f},{.8f,.6f},0,.7f});
    room.removed.assign(room.bodies.size(),0);
    room.zones = {{{-5,-3},{5,7},0,"embaixo"},{{-5,-3},{5,7},3,"em cima"}};
    room.flights = {{{3.6f,5,3,6.5f},0}};
    room.slabs = {{{-5,-3},{5,7},-.12f,0},{{-5,-3},{3.6f,7},2.84f,3},{{3.6f,-3},{5,3},2.84f,3},{{3.6f,6.5f},{5,7},2.84f,3},
                  {{-4,3.5f},{-3,4.5f},5.84f,5.94f}};
    View view{{0,1.6f,0},{0,0,1}};
    const Terrain terrain = surroundings(room,{});
    Navigator navigation(terrain,terrain.low,terrain.high);
    navigation.rebuild(room);
    std::mt19937 random(3);
    const auto pick = [&](float low, float high) { return low+(high-low)*float(random()>>8)*0x1p-24f; };
    for (int i = 0; i < 240; ++i) {
        if (i%40 == 0) view.motion[0] = room.swung(0,i%80 ? 1.4f : 0);
        navigation.updateGeometry(view);
        const Traveler traveler = i%2 ? Traveler{.052f,.095f,.012f,true} : Traveler{.2f,1.6f};
        glm::vec3 feet{pick(-5,5),random()%2*3.f,pick(-3,7)};
        const glm::vec3 goal{pick(-5,5),random()%2*3.f,pick(-3,7)};
        Route route;
        float yaw = 0;
        for (int k = 0; k < 150; ++k) {
            const auto step = navigation.follow(route,feet,yaw,goal,1/15.f,1.36f,traveler,.05f);
            std::printf("%a %a %a %a %a %d %zu\n",feet.x,feet.y,feet.z,yaw,step.traveled,step.arrived,route.points.size());
        }
        for (const auto& p : route.points) std::printf("%a %a %a %d\n",p.p.x,p.p.y,p.p.z,p.climb);
    }
}
#else
#include "../venn/creature.hpp"
#include "../venn/renderer.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <map>
#include <memory>

namespace {
using namespace venn;
using Json = nlohmann::json;

glm::vec3 vector(const Json& j) { return {j[0].get<float>(),j[1].get<float>(),j[2].get<float>()}; }
Json array(glm::vec3 v) { return {v.x,v.y,v.z}; }

// Dois ambientes de 5 x 6 m; a parede entre eles só abre em z > 1.
Room hall() {
    Room room;
    const auto box = [&](float x0, float z0, float x1, float z1, float top) {
        room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},0,top});
    };
    box(3,-2.6f,4,-2,.8f);            // Mesa.
    box(-4.6f,-2.6f,-4.2f,-2.2f,.5f); // Cadeira.
    box(-1,-1,1,1,.01f);              // Tapete.
    box(4.4f,2.4f,4.8f,2.8f,.9f);     // Rádio.
    box(-.1f,-3,.1f,1,3);
    box(-5.2f,-3.2f,-5,3.2f,3);
    box(5,-3.2f,5.2f,3.2f,3);
    box(-5.2f,-3.2f,5.2f,-3,3);
    box(-5.2f,3,5.2f,3.2f,3);
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-5,-3},{5,3},0,"sala"});
    return room;
}

// Sala do roteiro. Corpos: x0, y0, z0, x1, y1, z1, com as portas primeiro; lajes: x0, z0, x1, z1, base, topo.
Room build(const Json& plan) {
    Room room;
    room.hasNavigation = true;
    room.doors = plan.value("portas",0);
    const Json bodies = plan.at("corpos");
    const auto add = [&](const Json& b) {
        const glm::vec3 low = vector(b), high{b[3],b[4],b[5]};
        room.bodies.push_back({{(low.x+high.x)/2,(low.z+high.z)/2},{(high.x-low.x)/2,(high.z-low.z)/2},{1,0},low.y,high.y});
    };
    for (int i = 0; i < room.doors; ++i) add(bodies[i]);
    // Mesa, cadeira, tapete e rádio têm lugar fixo na lista; aqui ficam sob o piso.
    for (int i = 0; i < 4; ++i) room.bodies.push_back({{0,0},{.01f,.01f},{1,0},-.1f,-.05f});
    for (size_t i = size_t(room.doors); i < bodies.size(); ++i) add(bodies[i]);
    for (const auto& s : plan.at("lajes")) room.slabs.push_back({{s[0],s[1]},{s[2],s[3]},s[4],s[5]});
    for (const auto& z : plan.at("zonas")) room.zones.push_back({{z[0],z[1]},{z[2],z[3]},z[4],"sala"});
    // Manchas: x, y, z, raio e slip; sem elas a sala é seca.
    for (const auto& m : plan.value("manchas",Json::array())) room.slicks.push_back({vector(m),m[3].get<float>(),m[4].get<float>()});
    room.removed.assign(room.bodies.size(),0);
    return room;
}

struct Even : Ambient {
    float lamp = 0, day = 0;
    bool shade = false; // Sombra no segundo ambiente.
    float light(glm::vec3 p) const override { return shade && p.x > 0 ? 0 : lamp; }
    float sun(glm::vec3) const override { return day; }
};

struct Actor { std::shared_ptr<Species> species; Individual who; std::unique_ptr<Creature> creature; };

void act(Creature& c, const Json& a) {
    const std::string op = a.at("op");
    const auto agent = [&] { return *fromId<Agent>(a.at("agente").get<std::string>()); };
    if (op == "ferir") {
        const auto& parts = c.species().parts;
        const auto part = std::ranges::find(parts,a.at("parte").get<std::string>(),&Species::Part::id);
        c.hit(part == parts.end() ? -1 : int(part-parts.begin()),a.at("dano"),agent());
    } else if (op == "expor") c.expose(agent(),a.at("segundos"));
    else if (op == "alimentar") c.feed(a.at("alimento").get<std::string>(),a.at("quantidade"));
    else if (op == "hospedeiro") c.hostDied();
    else if (op == "retirar") c.mute(*fromId<Sense>(a.at("sentido").get<std::string>()),true);
    else throw std::runtime_error("ação desconhecida: "+op);
}

Json report(const Creature& c) {
    const auto& s = c.species();
    const auto& d = c.decision();
    const glm::quat turn = c.orientation();
    Json out{{"pes",array(c.feet())},{"apoio",array(c.up())},{"giro",{turn.x,turn.y,turn.z,turn.w}},{"yaw",c.yaw()},
             {"centro",array(c.center())},{"decisao",d.act == Decision::Act::Conduct ? idOf(d.conduct) : label(d)},
             {"motivo",reason(d)},{"pose",idOf(c.pose())},{"viva",c.alive()},{"vida",c.wounds().life()},
             {"estagio",c.stage() < 0 ? "" : s.stages[c.stage()].id},{"forma",c.form() < 0 ? "" : s.forms[c.form()].id},
             {"mutacao",c.mutation() < 0 ? "" : s.mutations[c.mutation()].id},
             {"eventos",Json::array()},{"percebe",Json::array()},{"memoria",Json::array()},{"usaveis",Json::array()},
             {"sentidos",Json::object()},{"poderes",Json::object()}};
    for (const auto& e : c.events()) {
        static constexpr std::array kinds{"anuncio","contato","vestigio","estagio","mutacao","perda","ruido","alimento","morte"};
        out["eventos"].push_back({{"tipo",kinds[size_t(e.kind)]},{"presenca",e.presence},{"valor",e.amount},{"pd",e.destruction},
            {"apoio",array(e.up)},
            {"habilidade",e.skill < 0 ? "" : s.skills[e.skill].id},{"parte",e.part < 0 ? "" : s.parts[e.part].id},
            {"estagio",e.stage < 0 ? "" : s.stages[e.stage].id},{"mutacao",e.mutation < 0 ? "" : s.mutations[e.mutation].id}});
    }
    for (const auto& p : c.percepts()) out["percebe"].push_back({{"sentido",idOf(p.sense)},{"presenca",p.presence},{"forca",p.strength}});
    for (const auto& m : c.memory()) out["memoria"].push_back({{"guarda",idOf(m.keep)},{"ponto",array(m.point)}});
    for (size_t i = 0; i < s.parts.size(); ++i) if (c.wounds().usable(int(i))) out["usaveis"].push_back(s.parts[i].id);
    for (const auto& o : s.senses) out["sentidos"][idOf(o.sense)] = c.acuity(o.sense);
    for (size_t i = 0; i < s.skills.size(); ++i) out["poderes"][s.skills[i].id] = c.power(int(i));
    return out;
}

Json run(const Json& script) {
    Room room = script.contains("sala") ? build(script["sala"]) : hall();
    View view{{0,1.6f,0},{0,0,1}};
    std::vector<glm::vec3> points;
    const Terrain terrain = surroundings(room,points);
    Navigator navigation(terrain,terrain.low,terrain.high);
    navigation.rebuild(room);
    navigation.updateGeometry(view);
    Acoustics acoustics(room);
    acoustics.update(view);
    Even ambient;

    std::map<std::string,std::shared_ptr<Species>> library;
    std::vector<Actor> actors;
    for (const auto& item : script.at("criaturas")) {
        const std::string path = item.at("especie");
        if (!library.contains(path)) library[path] = std::make_shared<Species>(Species::load(path));
        Actor actor{library[path],Individual::parse(item),nullptr};
        actor.creature = std::make_unique<Creature>(*actor.species,actor.who);
        actors.push_back(std::move(actor));
    }

    const bool reload = script.value("recarregar",false);
    Json frames = Json::array();
    size_t silent = 0;
    for (const auto& step : script.at("passos")) {
        ambient.lamp = step.value("luz",.3f);
        ambient.day = step.value("sol",0.f);
        ambient.shade = step.value("sombra",false);
        std::vector<Presence> presences;
        std::vector<std::vector<Emission>> emissions;
        const Json none = Json::array(), present = step.value("presencas",none), sounds = step.value("ruidos",none);
        std::vector<std::string> foods;
        emissions.reserve(present.size());
        foods.reserve(present.size());
        for (const auto& p : present) {
            auto& emits = emissions.emplace_back();
            for (const auto& [sense,strength] : p.at("emite").items()) emits.push_back({*fromId<Sense>(sense),strength});
            foods.push_back(p.value("alimento",""));
            presences.push_back({p.at("id"),vector(p.at("ponto")),.35f,emits,foods.back()});
        }
        std::vector<Noise> noises;
        for (const auto& n : sounds) noises.push_back({vector(n.at("ponto")),n.at("forca")});
        // Um rombo tira o corpo sem mudar a contagem; na laje, a lista encolhe.
        for (const int i : step.value("remover",std::vector<int>{})) room.removed[size_t(i+(i < room.doors ? 0 : 4))] = 1;
        if (step.contains("romper")) room.slabs.erase(room.slabs.begin()+step["romper"].get<int>());
        if (step.contains("porta")) view.motion[0] = room.swung(0,step["porta"]);
        navigation.updateGeometry(view);
        for (const auto& a : step.value("acoes",none)) act(*actors[a.at("criatura").get<size_t>()].creature,a);
        const int times = step.value("vezes",1);
        for (int i = 0; i < times; ++i) {
            const World world{room,view,navigation,terrain,&acoustics,ambient,presences,
                              i == 0 ? std::span<const Noise>(noises) : std::span<const Noise>()};
            Json frame = Json::array();
            for (auto& actor : actors) {
                const size_t before = allocations;
                actor.creature->advance(world,step.value("dt",1/30.f));
                silent += allocations-before;
                frame.push_back(report(*actor.creature));
                actor.creature->clearEvents();
                if (!reload) continue;
                Json saved;
                actor.creature->save(saved);
                const Json back = Json::parse(saved.dump());
                actor.creature = std::make_unique<Creature>(*actor.species,actor.who);
                actor.creature->restore(back);
            }
            frames.push_back(std::move(frame));
        }
        if (step.contains("restaurar")) actors[0].creature->restore(step["restaurar"]);
    }
    Json states = Json::array();
    for (const auto& actor : actors) actor.creature->save(states.emplace_back());
    return {{"quadros",frames},{"estados",states},{"alocacoes",silent}};
}
} // namespace

int main() try {
    std::cout << run(Json::parse(std::cin)).dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
#endif
