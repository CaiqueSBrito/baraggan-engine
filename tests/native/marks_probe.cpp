// Banco de prova das marcas do corpo: ferimentos da clínica, moradores soterrados e partes da espécie.
// Compilado e conferido por test_marks.py.
#include "../../src/gameplay/clinic.hpp"
#include "consequences.hpp"
#include "../../src/actors/creature.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/gameplay/mark.hpp"
#include "../../src/gameplay/occurrence.hpp"
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
// Ligado com --wrap=_Znwm, como o perfil do jogo.
static size_t allocations = 0;
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) {
++allocations;
return __real__Znwm(size);
}
namespace {
using namespace venn;
using Json = nlohmann::json;

Json marksJson(const MarkList& list) {
auto out = Json::array();
for (const Mark& mark : list)
out.push_back({{"tipo",int(mark.kind)},{"parte",int(mark.part)},{"lado",int(mark.side)},{"especie",std::string(mark.species)},
{"along",mark.along},{"radius",mark.radius},{"amount",mark.amount},{"age",mark.age}});
return out;
}

// Ferimentos pelo impacto de Bane e, sobre cada um, os campos que o teste fixa.
Json clinica(const Json& script) {
Clinic first(Clinic::usualCare());
for (const Json& f : script.at("ferimentos")) {
const int tier = f.value("perfurante",false)+f.value("forte",false);
Clinic::Injury& injury = *first.wound(static_cast<Clinic::Region>(f.at("regiao").get<int>()), Clinic::Severity(tier), tier, 1);
injury.bleeding = f.value("sangramento",injury.bleeding);
injury.dirty = f.value("sujo",injury.dirty);
injury.dressed = f.value("curativo",injury.dressed);
injury.healed = f.value("curado",injury.healed);
injury.scar = f.value("cicatriz",injury.scar);
}
Json saved;
first.save(saved);
Clinic second(Clinic::usualCare());
second.load(Json::parse(saved.dump()));
return {{"marcas",marksJson(first.marks())},{"recarregadas",marksJson(second.marks())}};
}

// Morador soterrado: salva, aplica o patch no JSON do morador, carrega em outra sessão e avança o tempo.
Json morador(const Json& script) {
const int who = script.at("morador").get<int>();
const float seconds = script.value("avancar",0.f);
GameState game{caseCast};
Consequences first;
first.attach(game);
first.collapseArea({},{who},Cause::PlayerCollapse);
Json out{{"antes",marksJson(first.marks(who))}};
Json saved;
first.save(saved);
if (script.contains("alterar")) saved.at("consequencias").at("moradores").at(who).merge_patch(script.at("alterar"));
GameState next{caseCast};
Consequences second;
second.attach(next);
second.load(Json::parse(saved.dump()));
out["recarregadas"] = marksJson(second.marks(who));
if (seconds > 0.f) {
const Room room{};
const View view{{0,1.6f,0},{0,0,1}};
second.advance(next,room,view,0.f,seconds);
}
out["depois"] = marksJson(second.marks(who));
return out;
}

// Golpes numa espécie: [índice da parte, dano]; índice -1 é o corpo sem parte.
Json partes(const Json& script) {
const Species species = Species::load(script.at("ficha").get<std::string>());
Wounds wounds(species);
for (const Json& golpe : script.at("golpes")) wounds.hit(golpe.at(0).get<int>(), golpe.at(1).get<float>());
return marksJson(wounds.marks());
}

Json run(const Json& script) {
const std::string request = script.at("pedido").get<std::string>();
if (request == "clinica") return clinica(script);
if (request == "morador") return morador(script);
if (request == "partes") return partes(script);
throw std::invalid_argument("pedido desconhecido: " + request);
}
} // namespace

int main() try {
std::cout << run(Json::parse(std::cin)).dump() << '\n';
return 0;
} catch (const std::exception& e) {
std::cerr << e.what() << '\n';
return 1;
}
