#include "case.hpp"
#include "devices.hpp"
#include "exploration.hpp"
#include "incident.hpp"
#include "packages.hpp"
#include "renderer.hpp"
#include "snapshot.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using namespace snapshot;
namespace fs = std::filesystem;
constexpr int version = 4;
// O nome do arquivo é montado por savePath(occurrence): "case-" + código + ".json".
constexpr std::size_t occurrenceIdSize = 32;
constexpr char hexDigits[] = "0123456789abcdef";

fs::path savePath(const std::string& occurrence) {
    const auto name = "case-" + occurrence + ".json";
    const auto dir = dataDir();
    if (dir.empty()) throw std::runtime_error("diretório de salvamento indisponível");
    return dir / name;
}

bool validOccurrenceId(std::string_view id) {
    return id.size() == occurrenceIdSize && id.find_first_not_of(hexDigits) == std::string_view::npos;
}

constexpr auto actor = [](auto& ar, auto& v) {
    ar.field("pes", v.feet);
    ar.field("direcao", v.yaw);
    ar.field("velocidade", v.speed);
    ar.field("fala", v.talk);
    ar.field("piscar", v.blink);
    ar.field("dor", v.hurt);
    ar.field("visivel", v.visible);
    ar.field("vivo", v.alive);
};
constexpr auto game = [](auto& ar, auto& v) {
    ar.field("moradores", v.actors, arrayOf(ActorCount, actor));
    ar.field("tempo", v.elapsed);
    ar.field("ruido", v.noise);
    ar.field("reacao", v.feedback);
    ar.field("evacuada", v.evacuated);
    ar.field("expulso", v.expelled);
    ar.field("resgatado", v.rescued);
    ar.field("estado_critico", v.critical);
    ar.field("dano_material", v.damaged);
    ar.field("falante", v.speaking);
};
constexpr auto debris = [](auto& ar, auto& v) {
    ar.field("gerados", v.generated);
    ar.field("tempo_residual", v.remainder);
    ar.field("fragmentos", v.poses, arrayOf(Rubble::maxFragments, [](auto& item, auto& pose) {
        item.field("indice", pose.index);
        item.field("posicao", pose.position);
        item.field("rotacao", pose.rotation);
        item.field("velocidade", pose.linear);
        item.field("giro", pose.angular);
        item.field("ativo", pose.active);
    }));
};

// Variáveis de partida do pronto `vigilia`.
constexpr const char* watchHour = "hora_da_vigilia";
constexpr const char* watchPace = "velocidade_da_vigilia";
constexpr const char* watchOn = "vigiando";
constexpr const char* leaving = "evacuando"; // Do pronto `evacuacao`.
constexpr const char* visitStage = "recepcao"; // Do pronto `bater-e-ser-recebido`.
constexpr const char* routeOn = "rota_pendente"; // Do pronto `rota-guiada`.
constexpr const char* routeStep = "passo_rota";
constexpr std::array paces{1.,12.,60.,240.}; // `velocidade_vigilia` é a posição aqui.
constexpr std::array stocked{"camera","sensor","gravador","microfone","uv","termica","kit_amostras"}; // Os de `caso.inventario.itens`.

// Sessão sem `inventario`: `ferramenta` numérica (0 kit, 1 espingarda, 2 câmera, 3 sensor, 4 armadilha), `estoque` (câmera,
// sensor e armadilha ainda não gastos, de 2, 2 e 1) e `equipado`, se o kit já tinha saído da caçamba.
Json legacyStock(const Json& document, const Playable& who) {
    const Json& caso = document.at("caso");
    Json out{{"itens",Json::object()},{"armadilha",int(who.can(Gear::Trap))},{"equipado",nullptr}};
    for (const char* item : stocked) {
        const bool knows = who.can(*gearNamed(item)), kit = item == std::string_view("kit_amostras");
        const int all = item == std::string_view("camera") ? 3 : item == std::string_view("sensor") ? 2 : 1;
        out["itens"][item] = {{"mao",knows && kit ? all : 0},{"cacamba",knows && !kit ? all : 0}};
    }
    const Json& tool = caso.at("ferramenta");
    const Json& stock = caso.at("estoque");
    expect(tool.is_number_integer() && tool >= 0 && tool <= 4 && stock.is_array() && stock.size() == 3);
    constexpr int capacity[]{2,2,1};
    for (std::size_t i = 0; i < 3; ++i) expect(stock[i].is_number_integer() && stock[i] >= 0 && stock[i] <= capacity[i]);
    if (caso.at("equipado").get<bool>()) {
        for (std::size_t i = 0; i < 2; ++i) {
            Json& item = out["itens"][stocked[i]];
            const int left = item["cacamba"].get<int>() - capacity[i];
            expect(left >= 0);
            item = {{"mao",stock[i]},{"cacamba",left}};
        }
        out["armadilha"] = stock[2];
    }
    // O gravador portátil em mãos sai da caçamba para a mão; apoiado na casa, sai da carga.
    if (const auto devices = document.find("aparelhos"); devices != document.end()) {
        const bool single = !devices->contains("itens"); // Versão 1: um aparelho de cada tipo, sem lista.
        for (const Json& one : single ? Json::array({devices->at("gravador")}) : devices->at("itens"))
            if (single || one.at("id") == "__gravador_portatil__") {
                out["itens"]["gravador"] = {{"mao",int(one.at("emMaos").get<bool>())},{"cacamba",0}};
                break;
            }
    }
    // Sem unidade na mão, a sessão abre sem nada empunhado.
    const int held = tool.get<int>();
    const char* item = held == 1 ? "espingarda" : held == 2 ? "camera" : held == 3 ? "sensor" : "kit_amostras";
    if (held == 1 ? who.can(Gear::Shotgun) : out["itens"][item]["mao"] > 0) out["equipado"] = item;
    return out;
}

constexpr const char* receipt = "pagamento"; // O do pronto Pagamento.
constexpr const char* cabin = "colocado/cabine"; // O assento que Case::beings põe na cena.

// O arquivo da ocorrência guarda em `caso` o que os sistemas da cena guardam em `mundo`; estas duas trocam um pelo outro.
void toOccurrence(Json& document, const Room& room, const OccurrenceSpec& spec) {
    Json world = Json::object();
    if (const auto found = document.find("mundo"); found != document.end()) world = std::move(*found);
    document.erase("mundo");
    const auto drop = [&](const char* part, std::initializer_list<const char*> names) {
        const auto found = world.find(part);
        if (found == world.end()) return;
        for (const char* name : names) found->erase(name);
        if (found->empty()) world.erase(found);
    };
    const Json house = world.value("casa", Json::object());
    const auto leaves = [&](const char* name) {
        std::vector<int> out(std::size_t(room.doors));
        for (const Json& id : house.value(name, Json::array())) out[std::size_t(room.thing(id.get_ref<const std::string&>())->body)] = 1;
        return out;
    };
    document["caso"]["trancas"] = leaves("trancadas");
    document["caso"]["vedacoes"] = leaves("vedadas");
    int outcome = 0;
    std::vector<int> collected(spec.traces.size());
    if (const auto story = world.find("caso"); story != world.end()) {
        document["caderno"] = std::move(story->at("caderno"));
        if (const auto result = story->find("resultado"); result != story->end())
            outcome = int(std::ranges::find(Case::outcomeNames, result->at("tipo").get_ref<const std::string&>()) - Case::outcomeNames.begin()) + 1;
        if (const auto records = story->find("registros"); records != story->end()) {
            Json others = Json::array();
            for (Json& one : *records) {
                const auto trace = std::ranges::find(spec.traces, one.at("id").get_ref<const std::string&>(), &OccurrenceTrace::id);
                if (trace == spec.traces.end()) others.push_back(std::move(one));
                else collected[std::size_t(trace - spec.traces.begin())] = 1;
            }
            if (others.empty()) story->erase("registros");
            else *records = std::move(others);
        }
        if (const auto receipts = story->find("recibos"); receipts != story->end()) {
            receipts->erase(receipt); // É o `valor_recebido`.
            if (receipts->empty()) story->erase("recibos");
        }
    }
    const auto seat = house.find("assento");
    const bool aboard = seat != house.end() && seat->at("em") == cabin;
    document["caso"]["na_cabine"] = aboard;
    // A regra da vigília guarda a hora de parar em horas.
    Json& rules = document["blueprints"];
    const auto shared = rules.find("partida");
    const auto kept = [&](const char* name, double otherwise) {
        if (shared == rules.end() || !shared->contains(name)) return otherwise;
        const double value = shared->at(name);
        shared->erase(name);
        return value;
    };
    const double until = kept(watchHour,-1), pace = kept(watchPace,1);
    if (shared != rules.end()) for (const char* name : {watchOn,leaving}) shared->erase(name);
    document["caso"]["vigiar_ate"] = until < 0 ? 2*3600 : int(std::lround(until*3600));
    document["caso"]["velocidade_vigilia"] = document["caso"]["vigiando"].get<bool>() ? int(std::ranges::find(paces,pace)-paces.begin())%int(paces.size()) : 0;
    const int visit = int(kept(visitStage,0));
    document["caso"]["recepcao"] = visit;
    bool routePending = false;
    if (shared != rules.end() && shared->contains(routeOn)) {
        routePending = shared->at(routeOn).get<bool>();
        shared->erase(routeOn);
    }
    document["caso"]["rota_pendente"] = routePending;
    document["caso"]["passo_rota"] = int(std::lround(kept(routeStep, 0)));
    if (!visit) document["caso"]["espera_porta"] = 0.f;
    document["caso"]["alerta"] = 0.f; // Só versões anteriores do jogo leem.
    if (aboard) drop("casa", {"assento"});
    Json& people = document["consequencias"];
    people.update({{"fonte_campo",-1},{"acao_campo",0},{"progresso_campo",0.f}});
    if (const auto body = world.find("pessoas"); body != world.end() && body->contains("socorro")) {
        const Json& aid = body->at("socorro");
        const auto who = aid.at("quem").get<std::string>();
        for (std::size_t i = 0; spec.embodies(who) && i < Consequences::kResidentCount; ++i) if (who.ends_with(Case::residentIds[i])) {
            people.update({{"fonte_campo",int(i)},{"acao_campo",people.at("moradores").at(i).at("soterrado").get<bool>() ? 2 : 1},
                           {"progresso_campo",aid.at("feito")}});
            drop("pessoas",{"socorro"});
            break;
        }
    }
    document["caso"]["desfecho"] = outcome;
    document["caso"]["vestigios"] = collected;
    drop("caso", {"caderno","dificuldade","objetivo","partida","resultado"}); // A dificuldade está em `tutorial`.
    drop("casa", {"trancadas","vedadas"});
    drop("pessoas", {"saude"}); // É a `clinica`.
    drop("lugar", {"energia"});
    Json& items = world.at("itens");
    for (const char* part : {"aparelhos","cameras"})
        if (const auto found = items.find(part); found != items.end()) document[part] = std::move(*found);
    document["caso"]["mira_firme"] = items.value("firme",false);
    document["caso"]["recarga"] = items.value("recarga",0.f);
    drop("itens", {"aparelhos","cameras","equipado","firme","recarga"});
    // Lista que versões anteriores do jogo leem; o que cada aparelho vigia só está em `colocados`.
    Json& placed = document["caso"]["dispositivos"];
    placed = Json::array();
    if (const auto left = items.find("colocados"); left != items.end()) for (const Json& one : *left) {
        const auto kind = std::ranges::find(Case::watchers, one.at("item").get_ref<const std::string&>()) - Case::watchers.begin();
        if (kind == std::ssize(Case::watchers)) continue;
        const auto watch = one.find("vigia");
        const float rest = watch == one.end() ? 0.f : watch->at("espera").get<float>();
        placed.push_back({{"tipo",kind},{"posicao",one.at("posicao")},{"frente",one.at("frente")},
                          {"proxima_amostra",rest > 0.f ? document["caso"]["estado"]["tempo"].get<float>()+rest : 0.f},{"usado",watch == one.end()}});
    }
    // O que `inventario` e a munição contam; o resto do estoque não tem chave em `caso`.
    Json& stock = world["itens"]["itens"];
    const auto forget = [&](const char* item, std::initializer_list<std::string_view> places) {
        const auto found = stock.find(item);
        if (found == stock.end()) return;
        for (const std::string_view place : places) found->erase(std::string(place));
        if (found->empty()) stock.erase(found);
    };
    for (const char* item : stocked) forget(item, {Items::hand,Items::depot});
    forget("armadilha", {Items::hand});
    forget("municao", {Items::hand,Items::chamber});
    if (!world.empty()) document["mundo"] = std::move(world);
}
// Sessão anterior à lista de aparelhos: uma caixa só, com a posição 12 cm acima do apoio.
Json legacyDevices(Json& caso, const Room& room) {
    Devices devices;
    devices.setDevices(room.devices, true);
    devices.setMains(caso.at("disjuntor").get<bool>());
    const std::string box(devices.find(DeviceKind::Amplifier, [](glm::vec3) { return true; }));
    if (!box.empty()) {
        Archive<true> legacy{caso};
        glm::vec3 position{};
        bool on{}, carried{};
        legacy.field("posicao_amplificador", position);
        legacy.field("amplificador", on);
        legacy.field("amplificador_em_maos", carried);
        expect(worldPoint(position));
        if (glm::distance(position, devices.center(box)) > .35f) devices.placeAmplifier(box, position - glm::vec3(0, .12f, 0));
        devices.setAmpCarried(box, carried);
        devices.setAmpOn(box, on);
    }
    return devices.save();
}

// Os pontos estão em `impactos`; aqui fica o que distingue um rombo do tiro padrão.
void saveBreaches(Json& document, std::span<const Case::Impact> impacts) {
    for (size_t i = 0; i < impacts.size(); ++i) {
        const auto& hit = impacts[i];
        if (!hit.creature && hit.destruction == Case::Impact{}.destruction && hit.centimeters == Case::Impact{}.centimeters) continue;
        auto& saved = document["criaturas"]["rombos"].emplace_back(Json{{"impacto",i},{"pd",hit.destruction},{"centimetros",hit.centimeters}});
        if (!hit.creature) saved["jogador"] = true;
    }
}

void loadBreaches(const Json& legacy, std::span<Case::Impact> impacts) {
    const auto breaches = legacy.find("rombos");
    if (breaches == legacy.end()) return;
    expect(breaches->is_array());
    std::vector<bool> seen(impacts.size());
    for (const auto& item : *breaches) {
        const auto& index = item.at("impacto");
        const auto& destruction = item.at("pd");
        const auto& centimeters = item.at("centimetros");
        expect(index.is_number_integer() && index >= 0 && index < impacts.size() &&
               destruction.is_number_integer() && destruction >= 1 && destruction <= 5 &&
               centimeters.is_number_integer() && centimeters >= 20 && centimeters <= 150);
        const size_t i = index;
        expect(!seen[i]);
        seen[i] = true;
        impacts[i] = {impacts[i].point,destruction.get<uint32_t>(),centimeters.get<uint32_t>(),!item.value("jogador",false)};
    }
}

using LegacyBodies = std::vector<std::pair<std::string_view, glm::vec3>>;
void migrateCreatures(Json& document, Json& world, const Room& room, const OccurrenceSpec& spec, LegacyBodies& corpses) {
    const auto legacy = document.find("criaturas");
    if (legacy == document.end()) return;
    expect(legacy->is_object());
    if (const auto state = legacy->find("estado"); state != legacy->end()) {
        Json& beasts = world["criaturas"];
        expect(beasts.is_null() || beasts.is_object());
        if (!beasts.contains("habitat")) {
            beasts["habitat"] = *state;
            if (!beasts.contains("hospedeiros")) {
                if (const auto hosts = legacy->find("hospedeiros"); hosts != legacy->end()) beasts["hospedeiros"] = *hosts;
                else if (const auto embedded = state->find("hospedeiros"); embedded != state->end()) beasts["hospedeiros"] = *embedded;
                else for (const auto& member : spec.creatures)
                    if (!member.who.host.empty()) beasts["hospedeiros"][member.who.id] = member.who.host;
            }
        }
    }
    const auto injured = legacy->find("feridos");
    if (injured == legacy->end()) return;
    expect(injured->is_array());
    Json& people = world["pessoas"]["gente"];
    if (people.is_null()) people = Json::object();
    expect(people.is_object());
    std::set<std::string_view> seen;
    const auto number = [](const Json& value) {
        expect(value.is_number() && std::isfinite(value.get<float>()));
        return value.get<float>();
    };
    for (const auto& item : *injured) {
        const auto& id = item.at("id").get_ref<const std::string&>();
        const auto npc = std::ranges::find(room.npcs,id,&PlacedActor::id);
        expect(npc != room.npcs.end() && seen.insert(id).second);
        const float wound = number(item.at("ferida")), yaw = number(item.at("direcao"));
        expect(wound >= 0 && number(item.at("dor")) >= 0 && number(item.at("tempo")) >= 0);
        const auto& feet = item.at("pes");
        expect(feet.is_array() && feet.size() == 3 && worldPoint({number(feet[0]),number(feet[1]),number(feet[2])}));
        if (people.contains(id)) continue;
        const bool dead = wound >= 1.f;
        people[id] = {{"estado",dead ? "morta" : "ferida"},{"causa","criatura"},{"corpo",dead ? "caido" : "solto"},
                      {"desde",0},{"lugar",feet},{"giro",yaw},{"de_pe",feet}};
        if (dead) corpses.emplace_back(id, glm::vec3(feet[0],feet[1],feet[2]));
    }
}

void toScene(Json& document, const Room& room, const OccurrenceSpec& spec, const Playable& who, LegacyBodies& corpses) {
    if (const auto world = document.find("mundo"); world != document.end() && !world->is_object()) return; // Snapshot recusa com a causa.
    Json& caso = document.at("caso");
    const Json bag = caso.contains("inventario") ? caso.at("inventario") : legacyStock(document, who); // Lê os aparelhos antes de eles mudarem de lugar.
    Json& world = document["mundo"];
    migrateCreatures(document,world,room,spec,corpses);
    Json& items = world["itens"];
    if (const auto devices = document.find("aparelhos"); devices != document.end()) {
        expect(devices->is_object());
        items["aparelhos"] = std::move(*devices);
    } else items["aparelhos"] = legacyDevices(caso, room);
    if (const auto cameras = document.find("cameras"); cameras != document.end() && !cameras->is_null()) {
        expect(cameras->is_object());
        items["cameras"] = std::move(*cameras);
    }
    const bool taken = caso.at("equipado").get<bool>();
    const bool early = !items.contains("itens"); // Sessão anterior aos itens da cena: a espingarda e o martelo não tinham conta.
    Json& stock = items["itens"];
    const auto put = [&](const std::string& item, std::string_view place, const Json& many) {
        expect(many.is_number_integer() && many >= 0);
        if (many > 0) stock[item][std::string(place)] = many;
    };
    if (early) {
        stock = Json::object();
        if (who.can(Gear::Shotgun)) put("espingarda", taken ? Items::hand : Items::depot, 1);
        if (who.can(Gear::Hammer)) put("martelo", Items::hand, 1);
        if (!taken) put("municao", Items::depot, Case::shotLimit);
    }
    for (const auto& [item, many] : bag.at("itens").items()) {
        put(item, Items::hand, many.at("mao"));
        put(item, Items::depot, many.at("cacamba"));
    }
    put("armadilha", Items::hand, bag.at("armadilha"));
    put("municao", Items::hand, caso.at("municao_reserva"));
    put("municao", Items::chamber, caso.at("municao_carregada"));
    if (const Json& held = bag.at("equipado"); !held.is_null()) items["equipado"] = held;
    if (caso.at("mira_firme").get<bool>()) items["firme"] = true;
    if (const float left = caso.at("recarga"); left > 0.f) items["recarga"] = left;
    if (!items.contains("colocados")) { // Sessão anterior aos aparelhos do domínio, com os alcances de então.
        const Json watches[]{
            {{"grupo","criatura,npc"},{"alcance",10},{"angulo",106.26},{"intervalo",2},{"movimento",0}},
            {{"grupo","criatura,npc"},{"alcance",3.4},{"angulo",360},{"intervalo",1.2},{"movimento",.08}},
            {{"grupo","criatura"},{"alcance",.65},{"angulo",360},{"intervalo",1.2},{"movimento",.08}},
        };
        const Json& placed = caso.at("dispositivos");
        expect(placed.is_array() && placed.size() <= 5);
        unsigned number = items.value("proximo",0u);
        for (const Json& one : placed) {
            const auto kind = one.at("tipo").get<std::size_t>();
            const float next = one.at("proxima_amostra");
            expect(kind < Case::watchers.size() && next >= 0.f);
            Json made{{"id",++number},{"item",Case::watchers[kind]},{"posicao",one.at("posicao")},{"normal",{0,1,0}},{"frente",one.at("frente")}};
            if (!one.at("usado").get<bool>()) {
                made["vigia"] = watches[kind];
                made["vigia"].update({{"de",21*3600},{"ate",6*3600},{"espera",std::max(0.f,next-caso.at("estado").at("tempo").get<float>())}});
            }
            items["colocados"].push_back(std::move(made));
        }
        if (number) items["proximo"] = number;
    }
    world["lugar"]["energia"] = caso.at("disjuntor");
    const int until = caso.at("vigiar_ate"), gear = caso.at("velocidade_vigilia");
    const int visit = caso.at("recepcao");
    const bool pending = caso.at("rota_pendente").get<bool>();
    const int step = caso.at("passo_rota");
    expect(until >= 0 && until < 86400 && gear >= 0 && gear <= 3 && visit >= 0 && visit <= int(Case::DoorVisit::Received) &&
           step >= 0 && step <= 6);
    if (const auto rules = document.find("blueprints"); rules != document.end() && rules->is_object())
        (*rules)["partida"].update({{watchHour,until/3600.},{watchPace,paces[std::size_t(gear)]},{watchOn,caso.at("vigiando").get<bool>()},{visitStage,visit},
                                      {leaving,caso.at("estado").at("evacuada").get<bool>()},{routeOn,pending},{routeStep,double(step)}});
    if (const auto health = document.find("clinica"); health != document.end() && health->is_object()) {
        // De antes das regras da saúde: quem estava preso ou em casa continua.
        if (health->value("soterrado",false) && (!world.contains("pessoas") || !world["pessoas"].contains("cava")))
            world["pessoas"]["cava"] = {{"acao","rescue"},{"segundos",Clinic::selfRescueSeconds}};
        if (const auto rules = document.find("blueprints"); health->value("em_casa",false) && rules != document.end() && rules->is_object())
            (*rules)["alvos"]["jogador"]["em_casa"] = 1.;
    }
    if (caso.at("na_cabine").get<bool>()) world["casa"]["assento"] = {{"em",cabin},{"olhos",Case::cabEyes}};
    const auto doors = [&](const char* from, const char* to) {
        const Json& leaves = caso.at(from);
        expect(leaves.is_array() && leaves.size() == std::size_t(room.doors));
        Json& ids = world["casa"][to];
        ids = Json::array();
        for (int i = 0; i < room.doors; ++i) {
            const Json& leaf = leaves[std::size_t(i)];
            expect(leaf.is_number_integer() && leaf >= 0 && leaf <= 1);
            if (leaf == 0) continue;
            const auto door = std::ranges::find_if(room.things, [i](const Thing& one) { return one.kind == Target::Kind::Door && one.body == i; });
            expect(door != room.things.end());
            ids.push_back(door->id);
        }
    };
    doors("trancas","trancadas");
    doors("vedacoes","vedadas");
    const bool old = document.at("versao") < 4; // Sem caderno, clínica nem tutorial próprios.
    if (!old) world["pessoas"]["saude"] = document.at("clinica");
    if (const auto people = document.find("consequencias"); people != document.end()) {
        const int who = people->value("fonte_campo",-1);
        if (who >= 0 && who < Consequences::kResidentCount && people->value("acao_campo",0) != 0)
            for (const Thing& one : room.things)
                if (one.kind == Target::Kind::Npc && spec.embodies(one.id) && one.id.ends_with(Case::residentIds[std::size_t(who)]))
                    world["pessoas"]["socorro"] = {{"quem",one.id},{"feito",people->at("progresso_campo")},{"total",0}};
    }
    Json& story = world["caso"];
    story["partida"] = document.at("ocorrencia_id");
    story["caderno"] = old ? Json::object() : document.at("caderno");
    story["dificuldade"] = old ? 1 : document.at("tutorial").value("dificuldade",1);
    const Json& outcome = caso.at("desfecho");
    expect(outcome.is_number_integer() && outcome >= 0 && outcome <= int(Case::outcomeNames.size()));
    if (outcome != 0) story["resultado"] = {{"tipo",Case::outcomeNames[outcome.get<std::size_t>() - 1]},{"motivo",""}};
    if (const auto collected = caso.find("vestigios"); collected != caso.end()) {
        expect(collected->is_array() && collected->size() == spec.traces.size());
        for (std::size_t i = 0; i < spec.traces.size(); ++i) {
            const Json& one = (*collected)[i];
            expect(one.is_number_integer() && one >= 0 && one <= 1);
            const auto& trace = spec.traces[i];
            if (one == 1) story["registros"].push_back({{"tipo","prova"},{"id",trace.id},{"texto",trace.title + " - " + trace.note}});
        }
    }
    const Json& paid = document.at("valor_recebido");
    expect(paid.is_number_integer());
    const int amount = paid.get<int>();
    expect(amount == 0 || amount == spec.payment || amount == spec.payout(true));
    if (amount != 0) story["recibos"][receipt] = amount;
}

} // namespace

struct CaseSnapshot {
    template<class C, class A>
    static void fields(C& c, A& ar) {
        constexpr auto sample = [](auto& a, auto& v) {
            a.field("tipo", v.kind);
            a.field("origem", v.origin);
            a.field("posicao", v.position);
            a.field("tempo", v.elapsed);
            a.field("alvo", v.actor);
        };
        auto field = [&](const char* name, auto ptr, auto... codec) { ar.member(name, c, ptr, codec...); };
        field("estado", &Case::state, game);
        // Tiros, o colapso retardado e os rombos de criatura, que `criaturas` distingue.
        field("impactos", &Case::impacts, [](auto& a, auto& v) {
            a.sequence(v, Case::shotLimit + Case::breachLimit, [](auto& item, auto& hit) { item.value(item.data, hit.point); });
        });
        field("ponto_colapso", &Case::collapsePoint_);
        field("ponto_armadilha", &Case::trapHold_);
        field("gravacoes", &Case::samples_, arrayOf(Case::maximumSamples, sample));
        field("album", &Case::album_, arrayOf(Case::maximumSamples, sample));
        field("entrevistas", &Case::interviews_, arrayOf(Parasite));
        field("pistas", &Case::evidence_);
        field("acertos", &Case::parasiteHits_);
        field("revisao", &Case::sampleCursor_);
        field("fala_restante", &Case::talkRemaining_);
        field("espera_porta", &Case::doorWait_);
        field("vulnerabilidade", &Case::vulnerable_);
        field("aviso_colapso", &Case::collapseGrace_);
        field("tempo_contido", &Case::trapped_);
        field("pulso_sonoro", &Case::soundBeat_);
        field("aviso_estrutura", &Case::weakWarned_);
        field("estrutura_comprometida", &Case::structureFailed_);
        field("legenda", &Case::subtitle_);
        // Campo opcional: saves anteriores aos vestígios por dados começam sem nenhum registrado.
    }

    static void validate(Case& c, const Json& caso) {
        const auto& s = c.state;
        expect(s.elapsed >= 0.f && s.elapsed <= 1e8f && between(s.speaking, -1, int(Parasite) - 1));
        expect(c.talkRemaining_ >= 0.f && (s.speaking >= 0) == (c.talkRemaining_ > 0.f));
        for (const auto& a : s.actors) expect(worldPoint(a.feet));
        for (const auto& hit : c.impacts) expect(worldPoint(hit.point));
        expect(worldPoint(c.collapsePoint_) && worldPoint(c.trapHold_));
        const auto breaches = std::size_t(std::ranges::count(c.impacts, true, &Case::Impact::creature));
        expect(breaches <= Case::breachLimit && c.impacts.size() - breaches <= Case::shotLimit);
        const int loaded = caso.at("municao_carregada"), reserve = caso.at("municao_reserva");
        expect(between(loaded, 0, 4) && between(reserve, 0, 12) && c.parasiteHits_ >= 0);
        constexpr int count = int(Case::Evidence::Count);
        expect(c.evidence_ < (1u << count));
        const auto checkSample = [&](const Case::Sample& v) {
            expect(v.kind < Case::watchers.size() && between(v.elapsed, 0.f, s.elapsed) &&
                   between(v.actor, -1, int(ActorCount + c.spec_.creatures.size()) - 1) && worldPoint(v.origin) && worldPoint(v.position));
        };
        for (const auto& v : c.samples_) checkSample(v);
        for (const auto& v : c.album_) {
            checkSample(v);
            expect(v.kind == 0); // Só as câmeras têm quadros.
        }
        c.sampleCursor_ = std::clamp(c.sampleCursor_, 0, std::max(0, int(c.samples_.size()) - 1));
    }
};

std::string Case::newOccurrenceId() {
    std::random_device source;
    std::uniform_int_distribution<std::uint32_t> nextWord;
    std::string id(occurrenceIdSize, '0');
    for (std::size_t i = 0; i < id.size();) {
        auto word = nextWord(source);
        for (int digit = 0; digit < 8; ++digit, word >>= 4)
            id[i++] = hexDigits[word & 15u];
    }
    return id;
}

bool Case::recordPayment(int amount) const {
    try {
        expect(amount == 0 || amount == agreedPayment ||
               amount == agreedPayment * (100 - spec_.damageDiscount) / 100);
        expect(validOccurrenceId(occurrenceId_));
        const auto path = savePath(spec_.id);
        std::error_code error;
        const auto status = fs::status(path, error);
        if (status.type() == fs::file_type::not_found) return true;
        expect(fs::is_regular_file(status));
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        expect(bool(file));
        auto document = readDocument(file);
        // O formato anterior não tinha identidade e não pode pertencer a esta ocorrência.
        if (document.at("versao") == 1 && !document.contains("ocorrencia_id")) return true;
        const auto& savedId = document.at("ocorrencia_id").get_ref<const std::string&>();
        expect(validOccurrenceId(savedId));
        if (savedId != occurrenceId_) return true;
        expect((document.at("versao") == version || document.at("versao") == 3 ||
                document.at("versao") == 2) &&
               document.at("ocorrencia") == spec_.upperId());
        auto& receipt = document.at("valor_recebido");
        expect(receipt.is_number_integer() && receipt == 0);
        // Atualiza só o recibo. O mundo permanece no ponto do último salvamento.
        receipt = amount;
        return writeDocument(path, document);
    } catch (const std::exception&) {
        return false;
    }
}

Json Case::inventory() const {
    Json tools = Json::object();
    for (const char* item : stocked) tools[item] = {{"mao",items().count(item,Items::hand)},{"cacamba",items().count(item,Items::depot)}};
    const std::string_view held = items().wielded();
    return {{"itens",std::move(tools)},{"armadilha",items().count("armadilha",Items::hand)},{"equipado",held.empty() ? Json() : Json(held)}};
}

fs::path Case::file() const { return savePath(spec_.id); }

std::string Case::save(const Exploration& player, const View& view, const Rubble* rubble) {
    try {
        expect(validOccurrenceId(occurrenceId_));
        Json document{{"versao", version}, {"ocorrencia", spec_.upperId()},
                      {"ocorrencia_id", occurrenceId_}, {"valor_recebido", received()}};
        Archive<false> occurrence{document["caso"]};
        CaseSnapshot::fields(std::as_const(*this), occurrence);
        document["caso"]["inventario"] = inventory();
        document["caso"]["municao_carregada"] = loaded();
        document["caso"]["municao_reserva"] = reserve();
        document["caso"]["equipado"] = supplied();
        document["caso"]["jogador"] = who_.id;
        document["caso"]["disjuntor"] = view.mains;
        document["caso"]["vigiando"] = watching();
        // Módulos da ocorrência e a saúde do jogador, que é do sistema de pessoas.
        consequences_.save(document);
        clinic().save(document["clinica"]);
        tutorial_.save(document["tutorial"]);
        Snapshot::save(document, player, view);
        toOccurrence(document,room_,spec_);
        saveBreaches(document,impacts);
        if (fallen_ && !fallen_->empty()) document["quedas"] = fallen_->save();
        if (rubble) {
            const auto saved = rubble->snapshot();
            Archive<false>{document}.field("escombros", saved, debris);
        }
        if (!writeDocument(savePath(spec_.id), document))
            throw std::runtime_error("falha de escrita");
        return {};
    } catch (const std::exception&) {
        return "Não foi possível salvar. O salvamento anterior não foi substituído.";
    }
}

std::string Case::load(Exploration& player, View& view, Incident& incident) {
    try {
        const auto path = savePath(spec_.id);
        std::error_code error;
        const auto status = fs::status(path, error);
        if (!fs::is_regular_file(status)) {
            return status.type() == fs::file_type::not_found ? "Ainda não existe uma sessão salva." :
                   "Não foi possível abrir a sessão salva.";
        }
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) {
            return "Não foi possível abrir a sessão salva.";
        }
        auto document = readDocument(file);
        int format{};
        Archive<true> root{document};
        root.field("versao", format);
        expect(document.at("ocorrencia") == spec_.upperId());
        if (format != version && format != 3 && format != 2) {
            return "A versão desta sessão salva não é compatível.";
        }
        auto id = document.at("ocorrencia_id").get<std::string>();
        expect(validOccurrenceId(id));
        // Sessão anterior à rota guiada: a rota volta ao início.
        if (format < 4) {
            auto& caso = document.at("caso");
            caso["rota_pendente"] = spec_.venn();
            caso["passo_rota"] = 0;
        }

        // O recibo é gravado na hora: voltar ao último salvamento não devolve o direito de receber.
        if (auto& paid = document.at("valor_recebido"); id == occurrenceId_ && paid == 0) paid = received();
        const std::string savedWho = document.at("caso").value("jogador", std::string(Playable::usual));
        const auto who = playableFrom(room_.players, savedWho);
        if (!who) {
            return "Sessão salva recusada: o personagem jogável \"" + savedWho + "\" não existe neste lugar. A partida atual foi mantida.";
        }
        LegacyBodies corpses;
        toScene(document,room_,spec_,*who,corpses);
        Case next(room_, spec_, *who);
        Archive<true> occurrence{document.at("caso")};
        CaseSnapshot::fields(next, occurrence);
        Exploration restored = Snapshot::player(document, player);
        try {
            Snapshot::world(document, restored);
        } catch (const std::invalid_argument& error) {
            return std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
        }
        // Antes, `Case` guardava a posição da queda separada da posição em que o blueprint deixou o NPC.
        for (const auto& [npc, feet] : corpses) restored.put(npc, feet);
        if (const auto legacy = document.find("criaturas"); legacy != document.end()) loadBreaches(*legacy,next.impacts);
        const View camera = Snapshot::view(document, view);
        CaseSnapshot::validate(next, document.at("caso"));
        Snapshot::check(player, restored, camera);

        // A v2 gravava apenas os impactos. A v3 distingue queda, repouso e remoção.
        std::optional<Rubble::Snapshot> saved;
        if (format >= 3) {
            expect(document.contains("escombros") == !next.impacts.empty());
            if (!next.impacts.empty()) {
                root.field("escombros", saved.emplace(), debris);
                for (const auto& pose : saved->poses)
                    expect(worldPoint(pose.position) && worldPoint(pose.linear) && worldPoint(pose.angular));
            }
        }
        // Sem o campo, a sessão é anterior à queda ou não havia ninguém no chão.
        const auto falls = document.find("quedas");
        if (fallen_ && falls != document.end()) {
            try {
                fallen_->check(*falls,room_,camera);
            } catch (const std::invalid_argument& error) {
                return std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
            }
        }
        const auto loadModules = [&](Case& game) {
            // Antes da v4, ferimentos e mortes ficavam junto dos campos do caso.
            game.consequences_.load(format >= 4 ? document : document.at("caso"));
            if (format >= 4) game.tutorial_.load(document.at("tutorial"));
        };
        loadModules(next); // Ensaio: o que falta ou não se lê recusa o arquivo antes de a casa mudar.
        incident.rebuild(next.impacts,true,saved ? &*saved : nullptr);
        // Tudo o que podia recusar o arquivo já passou por ele.
        occurrenceId_.swap(id);
        Commit occurrenceCommit{next};
        CaseSnapshot::fields(*this, occurrenceCommit);
        who_ = next.who_;
        clockJumps_ = 0.;
        state.breached = std::ranges::any_of(impacts, [](const Impact& hit) { return hit.creature; });
        loadModules(*this);
        state.creatureFled = consequences_.escaped();
        if (spec_.venn()) consequences_.setPayee(Mara);
        state.difficulty = tutorial_.difficulty;
        Snapshot::adopt(document, player, restored, view, camera);
        player.become(who_);
        // Portas, móveis e escombros já estão no lugar em que os corpos os encontraram.
        if (fallen_) {
            if (falls != document.end()) fallen_->load(*falls,room_,view);
            else fallen_->clear();
        }
        blows_.clear();
        falling_.reset();
        // O apoio estalou numa sessão anterior à regra: ela ouve o golpe agora, e a espera recomeça.
        const Target support{.kind = Target::Kind::Placed,.index = supportPoint()};
        const Machine* const rules = player.blueprintMachine();
        if (collapseGrace_ > 0 && props(support) && rules && rules->property(systems_->targets->saved(support),"abalado") == 0)
            systems_->signals.push({.event = eventNamed("golpe.acertou"),
                                    .out = {Value{.target = support},Value{.target = {.kind = Target::Kind::Point,.point = collapsePoint_}}},.about = support});
        rested_ = true;
        inputCount_ = 0;
        prompt_.clear();
        bankRetry_ = 0.f;
        aboard_ = seated();
        wasBuried_ = clinic().buried();
        wasAway_ = clinic().atHome();
        wasNursing_ = clinic().busy() && !clinic().buried();
        ++loadRevision;
        return {};
    } catch (const std::exception&) {
        return "Sessão salva inválida. A partida atual foi mantida.";
    }
}
} // namespace venn
