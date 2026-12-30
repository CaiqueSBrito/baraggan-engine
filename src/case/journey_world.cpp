#include "journey_world.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace venn::journey {
namespace {
// Os valores de um rombo que `caso.rombos` não anota: os de um tiro. Ver Case::Impact.
constexpr unsigned shotForce = 5, shotRadius = 46;
constexpr std::array houseKeys{"trancadas", "vedadas", "golpes", "escombros"}; // `assento`, `arrasto` e `exame` são de quem estava lá.
constexpr std::array placeKeys{"energia", "ceu", "inicio", "segundos", "periodo"}; // `dicas` são das regras do contexto.
constexpr std::array machineKeys{"alvos", "prazos", "npcs", "relogio"};

bool caseVariable(std::string_view name) {
    return std::ranges::any_of(caseVariables, [&](const char* one) { return name == one; });
}

const Json* find(const Json& object, const char* key) {
    if (!object.is_object()) return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

Json part(const Json& object, const char* key) {
    const Json* found = find(object, key);
    return found ? *found : Json::object();
}

void set(Json& object, const char* key, const Json* value) {
    if (value && !value->empty()) object[key] = *value;
    else object.erase(key);
}

// Une listas de textos ou de registros com `id`, sem repetir.
void unite(Json& into, const Json& from) {
    if (into.is_null()) into = Json::array();
    const auto name = [](const Json& one) -> const Json& { return one.is_object() ? one.at("id") : one; };
    for (const Json& one : from)
        if (std::ranges::none_of(into, [&](const Json& other) { return name(other) == name(one); })) into.push_back(one);
}

void heard(Json& into, const Json& from) {
    for (const auto& [npc, topics] : from.items()) unite(into[npc], topics);
}

bool samePlace(const Json& a, const Json& b) {
    constexpr double tolerance = .002; // Metros: a mesma posição passando por `float`.
    for (std::size_t i = 0; i < 3; ++i)
        if (std::abs(a.at(i).get<double>() - b.at(i).get<double>()) > tolerance) return false;
    return true;
}

void anonymousPhotos(Json& items) {
    if (!items.contains("cameras") || !items["cameras"].contains("cameras")) return;
    for (Json& camera : items["cameras"]["cameras"])
        if (camera.contains("quadros")) for (Json& frame : camera["quadros"]) frame["sujeito"] = -1;
}

// Os corpos de `falls` para os quais `keep` vale.
Json bodies(const Json& falls, const std::function<bool(std::string_view)>& keep) {
    Json out = Json::array();
    if (const Json* all = find(falls, "corpos"))
        for (const Json& one : *all)
            if (keep(one.at("id").get_ref<const std::string&>())) out.push_back(one);
    return out;
}
} // namespace

void harvest(Json& world, Json& knowledge, const Json& scene, const Context& context) {
    const bool inCase = !context.id.empty();
    const auto owned = [&](std::string_view id) { return context.body && context.body(id); };
    for (const char* key : {"exploracao", "camera"}) if (const Json* found = find(scene, key)) world[key] = *found;

    if (const Json* machine = find(scene, "blueprints")) {
        const Json old = part(world, "blueprints");
        Json next = *machine;
        // As regras de outro contexto não estão nesta máquina; o que elas já fizeram continua.
        if (const auto* objects = find(old, "objetos"))
            for (const auto& [id, object] : objects->items())
                if (!next["objetos"].contains(id)) next["objetos"][id] = object;
        Json shared = part(old, "partida");
        if (const auto* variables = find(*machine, "partida"))
            for (const auto& [name, value] : variables->items())
                if (!inCase || !caseVariable(name)) shared[name] = value;
        set(next, "partida", &shared);
        world["blueprints"] = std::move(next);
    }

    const Json mundo = part(scene, "mundo");
    Json& shared = world["mundo"];
    // Presentes mesmo vazios: aplicar um vazio é voltar ao estado da planta.
    for (const char* key : {"itens", "alvos", "pessoas"}) shared[key] = part(mundo, key);
    shared["pessoas"].erase("socorro");
    // O veículo é um só: sem a amostra, o contrato seguinte repetiria o que ele já contou. Cena sem ele não a apaga.
    if (const Json* found = find(mundo, "eventos_veiculo")) shared["eventos_veiculo"] = *found;

    const Json house = part(mundo, "casa"), before = part(shared, "casa");
    Json kept = Json::object();
    for (const char* key : houseKeys) if (const Json* found = find(house, key)) kept[key] = *found;
    if (kept.contains("golpes")) {
        const Json old = before.value("golpes", Json::array());
        Json& blows = kept["golpes"];
        for (std::size_t i = 0; i < blows.size(); ++i) {
            // O livre regrava sem a marca e o caso herda tudo como tiro: vale a de quem abriu.
            if (i < old.size() && samePlace(old[i].at("ponto"), blows[i].at("ponto"))) blows[i]["criatura"] = old[i].value("criatura", true);
            else if (!blows[i].contains("criatura")) blows[i]["criatura"] = true;
        }
    }
    shared["casa"] = std::move(kept);

    const Json place = part(mundo, "lugar");
    for (const char* key : placeKeys) if (const Json* found = find(place, key)) shared["lugar"][key] = *found;

    if (const Json* falls = find(scene, "quedas")) {
        Json next = *falls;
        next["corpos"] = bodies(*falls, [&](std::string_view id) { return !owned(id); });
        world["quedas"] = std::move(next);
    } else world.erase("quedas");
    world["cameras_de"] = context.id;

    if (const Json* story = find(mundo, "caso")) {
        if (const Json* found = find(*story, "ouvidos")) heard(knowledge["ouvidos"], *found);
        if (const Json* found = find(*story, "aprendidas")) unite(knowledge["aprendidas"], *found);
        if (const Json* found = find(*story, "registros"); found && !inCase) unite(knowledge["registros"], *found);
        for (const char* key : {"caderno", "dificuldade"}) if (const Json* found = find(*story, key)) knowledge[key] = *found;
    }
    if (const Json* lessons = find(scene, "tutorial")) knowledge["tutorial"] = *lessons;
}

void overlay(Json& scene, const Json& world, const Json& knowledge, const Context& context, bool sameLayout) {
    const bool inCase = !context.id.empty();
    const auto owned = [&](std::string_view id) { return context.body && context.body(id); };

    if (const Json* found = find(world, "exploracao"); found && sameLayout) scene["exploracao"] = *found;
    if (const Json* found = find(world, "camera")) {
        for (const auto& [key, value] : found->items())
            if (sameLayout || (key != "movimento" && key != "circuitos")) scene["camera"][key] = value;
    }

    if (const Json* machine = find(world, "blueprints")) {
        const bool fresh = !scene.contains("blueprints");
        Json& mine = scene["blueprints"];
        if (fresh) mine = *machine;
        const Json objects = part(*machine, "objetos"), variables = part(*machine, "partida");
        for (const auto& [id, object] : objects.items()) mine["objetos"][id] = object;
        if (fresh && inCase) for (const char* name : caseVariables) if (mine.contains("partida")) mine["partida"].erase(name);
        for (const auto& [name, value] : variables.items())
            if (!inCase || !caseVariable(name)) mine["partida"][name] = value;
        for (const char* key : machineKeys) set(mine, key, find(*machine, key));
    }

    if (const Json* shared = find(world, "mundo")) {
        Json& mundo = scene["mundo"];
        if (mundo.is_null()) mundo = Json::object();
        if (const Json* items = find(*shared, "itens")) {
            Json next = *items;
            if (context.firstCase && mundo.contains("itens")) {
                const Json* initial = find(mundo.at("itens"), "itens");
                if (initial) for (const auto& [item, stock] : initial->items())
                    if (!next["itens"].contains(item)) next["itens"][item] = stock;
            }
            const Json* from = find(world, "cameras_de");
            if (from && from->get_ref<const std::string&>() != context.id) anonymousPhotos(next);
            set(mundo, "itens", &next);
        }
        if (const Json* found = find(*shared, "alvos")) set(mundo, "alvos", found);
        if (const Json* found = find(*shared, "eventos_veiculo")) set(mundo, "eventos_veiculo", found);
        if (const Json* people = find(*shared, "pessoas")) {
            Json next = *people;
            if (const Json aid = part(mundo, "pessoas"); aid.contains("socorro")) next["socorro"] = aid["socorro"];
            if (next.contains("gente") && context.npc) {
                Json& gente = next["gente"];
                for (auto one = gente.begin(); one != gente.end();)
                    one = context.npc(one.key()) ? gente.erase(one) : std::next(one);
                if (gente.empty()) next.erase("gente");
            }
            set(mundo, "pessoas", &next);
        }
        if (const Json* house = find(*shared, "casa")) {
            Json next = part(mundo, "casa");
            for (const char* key : houseKeys) set(next, key, find(*house, key));
            set(mundo, "casa", &next);
        }
        if (const Json* place = find(*shared, "lugar"))
            for (const auto& [key, value] : place->items()) mundo["lugar"][key] = value;
    }

    if (scene.contains("mundo") && scene["mundo"].contains("caso")) {
        Json& story = scene["mundo"]["caso"];
        if (const Json* found = find(knowledge, "ouvidos")) heard(story["ouvidos"], *found);
        if (const Json* found = find(knowledge, "aprendidas")) unite(story["aprendidas"], *found);
        for (const char* key : {"caderno", "dificuldade"}) if (const Json* found = find(knowledge, key)) story[key] = *found;
        if (const Json* found = find(knowledge, "registros"); found && inCase) {
            Json relevant = Json::array();
            for (const Json& one : *found)
                if (std::ranges::contains(context.traces, one.at("id").get_ref<const std::string&>())) relevant.push_back(one);
            if (!relevant.empty()) unite(story["registros"], relevant);
        }
    }

    // Os corpos do mundo, e com eles os que o caso encena, que só o documento dele tem.
    if (world.contains("exploracao")) {
        const Json mine = part(scene, "quedas");
        const Json* theirs = find(world, "quedas");
        Json all = theirs ? bodies(*theirs, [&](std::string_view id) { return !owned(id); }) : Json::array();
        for (const Json& one : bodies(mine, owned)) all.push_back(one);
        if (all.empty()) scene.erase("quedas");
        else scene["quedas"] = {{"resto", (theirs ? *theirs : mine).value("resto", 0.)}, {"corpos", std::move(all)}};
    }
    if (const Json* lessons = find(knowledge, "tutorial"); lessons && inCase) scene["tutorial"] = *lessons;
}

void golpesFromImpacts(const Json& document, Json& scene) {
    const Json& points = document.at("caso").at("impactos");
    Json blows = Json::array();
    for (const Json& point : points) blows.push_back({{"ponto", point}, {"forca", shotForce}, {"centimetros", shotRadius}, {"criatura", false}});
    if (const Json* others = find(document, "criaturas"))
        if (const Json* breaches = find(*others, "rombos"))
            for (const Json& one : *breaches) {
                Json& blow = blows.at(one.at("impacto").get<std::size_t>());
                blow["forca"] = one.at("pd");
                blow["centimetros"] = one.at("centimetros");
                blow["criatura"] = !one.value("jogador", false);
            }
    Json& house = scene["mundo"]["casa"];
    if (house.is_null()) house = Json::object();
    if (blows.empty()) {
        house.erase("golpes");
        house.erase("escombros");
        return;
    }
    house["golpes"] = std::move(blows);
    house["escombros"] = document.at("escombros");
}

void impactsFromGolpes(Json& document) {
    Json& mundo = document["mundo"];
    Json house = part(mundo, "casa");
    Json points = Json::array(), breaches = Json::array();
    if (const Json* blows = find(house, "golpes"))
        for (const Json& one : *blows) {
            // Herdados contam como tiros: a casa já os aceitou e o orçamento de escombros não os recusa de novo.
            breaches.push_back({{"impacto", points.size()}, {"pd", one.at("forca")}, {"centimetros", one.at("centimetros")}, {"jogador", true}});
            points.push_back(one.at("ponto"));
        }
    if (points.empty()) document.erase("escombros");
    else document["escombros"] = house.at("escombros");
    document["caso"]["herdados"] = points.size();
    document["caso"]["impactos"] = std::move(points);
    if (breaches.empty()) document.erase("criaturas");
    else document["criaturas"] = {{"rombos", std::move(breaches)}};
    house.erase("golpes");
    house.erase("escombros");
    set(mundo, "casa", &house);
}
} // namespace venn::journey
