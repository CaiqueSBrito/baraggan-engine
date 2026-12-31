#include "journey_world.hpp"
#include "../actors/fallen.hpp"
#include "../intelligence/help_save.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace venn::journey {
namespace {
// Os valores de um rombo que `caso.rombos` não anota: os de um tiro. Ver Case::Impact.
constexpr unsigned shotForce = 5, shotRadius = 46;
constexpr std::array houseKeys{"trancadas", "vedadas", "golpes", "escombros"}; // `assento`, `arrasto` e `exame` são de quem estava lá.
constexpr std::array placeKeys{"energia", "ceu", "inicio", "segundos", "periodo", "clima"}; // `dicas` são das regras do contexto.
constexpr std::array machineKeys{"alvos", "prazos", "npcs", "relogio"};

bool caseVariable(std::string_view name) {
    return std::ranges::any_of(caseVariables, [&](const char* one) { return name == one; });
}

const Json* find(const Json& object, std::string_view key) {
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

const Json* transport(const Json& scene) {
    const auto* systems = find(scene,"mundo");
    const auto* beasts = systems ? find(*systems,"criaturas") : nullptr;
    return beasts ? find(*beasts,"transportadas") : nullptr;
}

std::string_view originOf(const Json& entry, std::string_view context) {
    const auto& from = entry.at("origem");
    return from.is_null() ? context : std::string_view(from.get_ref<const std::string&>());
}

[[noreturn]] void cargoMismatch() {
    throw std::invalid_argument("a carga do veículo não corresponde à criatura transportada");
}

std::string canonicalKey(std::string_view origin, std::string_view author) {
    std::string key;
    key.reserve(origin.size()+1+author.size());
    key.append(origin).push_back('/');
    key.append(author);
    return key;
}

std::string keyOf(const Json& entry, std::string_view origin) {
    const auto& author = entry.at("autor").get_ref<const std::string&>();
    if (author.empty() || author.contains('/') || origin.contains('/')) cargoMismatch();
    return canonicalKey(origin,author);
}

std::pair<std::string_view,const Json*> loadedCargo(const Json& scene) {
    std::pair<std::string_view,const Json*> found{};
    if (const Json* all = transport(scene)) {
        if (!all->is_object()) cargoMismatch();
        for (const auto& [id,entry] : all->items()) if (entry.at("carregada").get<bool>()) {
            if (found.second) cargoMismatch();
            found = {id,&entry};
        }
    }
    return found;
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

// Uma peça arrancada segue o destino do corpo de onde saiu.
std::string_view bodyOf(std::string_view id) { return id.substr(0, id.find(Fallen::pieceMark)); }

// Os corpos de `falls` para os quais `keep` vale.
Json bodies(const Json& falls, const std::function<bool(std::string_view)>& keep) {
    Json out = Json::array();
    if (const Json* all = find(falls, "corpos"))
        for (const Json& one : *all)
            if (keep(bodyOf(one.at("id").get_ref<const std::string&>()))) out.push_back(one);
    return out;
}
} // namespace

void captureCargo(Json& vehicle, const Json& scene, std::string_view context) {
    const auto [id,entry] = loadedCargo(scene);
    if (!entry) return;
    const auto cargo = vehicle.find("carga");
    if (cargo == vehicle.end() || cargo->at("id") != id) cargoMismatch();
    (*cargo)["origem"] = originOf(*entry,context);
    (*cargo)["autor"] = entry->at("autor");
}

void restoreCargo(Json& vehicle, const Json& scene) {
    const auto [id,entry] = loadedCargo(scene);
    const auto cargo = vehicle.find("carga");
    const bool marked = cargo != vehicle.end() && (cargo->contains("origem") || cargo->contains("autor"));
    if (!marked && !entry) return;
    if (!entry || !marked || !cargo->contains("origem") || !cargo->contains("autor") ||
        cargo->at("origem") != entry->at("origem") || cargo->at("autor") != entry->at("autor")) cargoMismatch();
    (*cargo)["id"] = id;
}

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
    } else if (auto old = world.find("blueprints"); old != world.end() && old->is_object()) {
        old->erase(intelligence::transientHelpKey);
    }

    const Json mundo = part(scene, "mundo");
    Json& shared = world["mundo"];
    // Presentes mesmo vazios: aplicar um vazio é voltar ao estado da planta.
    for (const char* key : {"itens", "alvos", "pessoas"}) shared[key] = part(mundo, key);
    shared["pessoas"].erase("socorro");
    if (shared["itens"].is_object() && shared["itens"].value("deposito_configurado", false)) world["estoque_iniciado"] = true;
    // Um vazio explícito impede ressuscitar a cópia local de uma ocorrência antiga.
    const Json* intelligence = find(mundo, "inteligencia");
    shared["inteligencia"] = intelligence ? *intelligence : Json();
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

    const Json* local = transport(scene);
    if (const Json* falls = find(scene, "quedas")) {
        Json next = {{"resto", falls->at("resto")}, {"corpos", bodies(*falls, [&](std::string_view id) {
            return !owned(id) && !(local && find(*local,id));
        })}};
        world["quedas"] = std::move(next);
    } else world.erase("quedas");
    if (local) {
        if (!local->is_object()) cargoMismatch();
        for (const auto& [id,entry] : local->items()) {
            const auto source = originOf(entry,context.id);
            const auto key = keyOf(entry,source);
            if (id != key && !(source == context.id && entry.at("autor") == id)) cargoMismatch();
            if (entry.value("ausente",false)) continue;
            Json& kept = world["criaturas_transportadas"][key];
            kept = entry;
            kept["origem"] = source;
            kept.erase("ausente");
            if (kept.at("carregada").get<bool>()) kept.erase("pouso");
            else kept["pouso"] = context.id;
        }
    }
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

    const auto* global = find(world,"criaturas_transportadas");
    if (global && !global->is_object()) cargoMismatch();
    if (world.contains("exploracao")) {
        const auto* mine = find(scene,"quedas");
        const auto* theirs = find(world,"quedas");
        const auto* local = transport(scene);
        // A pose inteira fica no save do pouso. O registro canônico decide se ainda vale.
        Json all = theirs ? bodies(*theirs,[&](std::string_view id) {
            if (owned(id)) return false;
            if (!global) return true;
            // Também descarta cópias na seção compartilhada de saves anteriores.
            return !find(*global,id) && (id.contains('/') || !find(*global,canonicalKey({},id)));
        }) : Json::array();
        if (mine) for (const Json& body : mine->at("corpos")) {
            const auto id = bodyOf(body.at("id").get_ref<const std::string&>());
            if (const auto* record = local ? find(*local,id) : nullptr) {
                const auto source = originOf(*record,context.id);
                const auto key = keyOf(*record,source);
                if (id != (source == context.id ? record->at("autor").get_ref<const std::string&>() : key)) cargoMismatch();
                const auto* current = global ? find(*global,key) : nullptr;
                if (current && !record->at("carregada").get<bool>() && !record->value("ausente",false) &&
                    !current->at("carregada").get<bool>() && current->at("pouso").get_ref<const std::string&>() == context.id) all.push_back(body);
            } else if (owned(id) && (!global || id.contains('/') || !find(*global,canonicalKey(context.id,id)))) {
                all.push_back(body);
            }
        }
        if (all.empty()) scene.erase("quedas");
        else scene["quedas"] = {{"resto", (theirs ? *theirs : *mine).value("resto", 0.)}, {"corpos", std::move(all)}};
    }

    if (global) {
        Json local = Json::object();
        for (const auto& [key,entry] : global->items()) {
            if (!entry.at("origem").is_string()) cargoMismatch();
            const auto source = originOf(entry,context.id);
            if (keyOf(entry,source) != key) cargoMismatch();
            const bool native = source == context.id;
            const bool carried = entry.at("carregada").get<bool>();
            const bool placed = !carried && entry.at("pouso").get_ref<const std::string&>() == context.id;
            if (!carried && !placed && !native) continue;
            const auto& id = native ? entry.at("autor").get_ref<const std::string&>() : key;
            const auto [it,inserted] = local.emplace(id,entry);
            if (!inserted) cargoMismatch();
            if (!carried && !placed) (*it)["ausente"] = true;
        }
        if (!local.empty()) scene["mundo"]["criaturas"]["transportadas"] = std::move(local);
        else if (auto worldIt = scene.find("mundo"); worldIt != scene.end()) {
            if (auto beasts = worldIt->find("criaturas"); beasts != worldIt->end()) beasts->erase("transportadas");
        }
    }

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
        using namespace intelligence;
        if (const auto* pending = find(*machine, transientHelpKey)) {
            const auto* version = find(*machine, "versao");
            if (!version || !version->is_number_integer() || *version != transientHelpVersion || !pending->is_object())
                throw std::invalid_argument("Percepções transitórias: versão ou mapa inválido");
            Json projected = Json::object();
            const auto* controlled = find(*machine, "npcs");
            if (controlled && !controlled->is_object()) throw std::invalid_argument("NPCs compartilhados inválidos");
            for (const auto& [id, help] : pending->items()) {
                if (controlled && find(*controlled, id))
                    throw std::invalid_argument("Percepção transitória conflita com NPC controlado: " + id);
                if (context.npcResident && !context.npcResident(id)) {
                    if (!context.npcRecognizesVoice)
                        throw std::invalid_argument("Percepção transitória sem catálogo: " + id);
                    (void)readHelpSnapshot(help, "Percepção transitória " + id,
                        [&](std::string_view source) { return context.npcRecognizesVoice(id, source); }, true);
                } else projected[id] = help;
            }
            set(mine, transientHelpKey, &projected);
            if (!projected.empty()) {
                const auto* destination = find(mine, "versao");
                if (!destination || !destination->is_number_integer() || *destination < 1 || *destination > transientHelpVersion)
                    throw std::invalid_argument("Versão incompatível dos Blueprints no destino");
                mine["versao"] = transientHelpVersion;
            }
        } else mine.erase(transientHelpKey);
    }

    if (const Json* shared = find(world, "mundo")) {
        Json& mundo = scene["mundo"];
        if (mundo.is_null()) mundo = Json::object();
        if (const Json* intelligence = find(*shared, "inteligencia")) {
            if (intelligence->is_null()) mundo.erase("inteligencia");
            else mundo["inteligencia"] = *intelligence;
        }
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
