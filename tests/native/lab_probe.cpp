// Banco de prova da sala de teste: executa controles vindos de um roteiro JSON e devolve o estado depois de cada
// um, ou roda a prova de coerência. Compilado e conferido por test_lab.py.
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <deque>
#include <iostream>
// A trapaça da prova mexe no exemplar entre dois passos, sem que o motor tenha porta para isso.
#define private public
#include "../../src/editor/creature_lab.hpp"
#undef private

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace {
using namespace venn;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

glm::vec3 vector(const Json& j) { return {j[0].get<float>(),j[1].get<float>(),j[2].get<float>()}; }
Json array(glm::vec3 v) { return {v.x,v.y,v.z}; }
double since(Clock::time_point start) { return std::chrono::duration<double,std::milli>(Clock::now()-start).count(); }

Json report(const CreatureLab& lab) {
    const auto& c = lab.creature();
    const auto& s = lab.species();
    const auto& d = c.decision();
    const auto inner = lab.inner();
    Json out{{"tempo",lab.time()},{"pes",array(c.feet())},{"visitante",array(lab.visitorFeet())},{"viva",c.alive()},
             {"vida",c.wounds().life()},{"decisao",d.act == Decision::Act::Conduct ? idOf(d.conduct) : label(d)},
             {"estagio",c.stage() < 0 ? "" : s.stages[size_t(c.stage())].id},{"mutacoes",inner.mutations},
             {"dano_estagio",inner.stageWound},{"pendente",lab.pending()},{"luz",lab.brightness({-2,1,0})},
             {"sol",lab.sunlight({-2,1,0})},{"sombra",lab.sunlight({3,1,0})},{"chao",lab.morsels().size()},
             {"percebe",Json::object()},{"perdidas",Json::array()},{"danos",Json::object()},{"linha",Json::array()}};
    for (const auto& p : c.percepts()) out["percebe"][idOf(p.sense)] = p.strength;
    for (size_t i = 0; i < s.parts.size(); ++i) {
        out["danos"][s.parts[i].id] = c.wounds().wound(int(i));
        if (c.wounds().lost(int(i))) out["perdidas"].push_back(s.parts[i].id);
    }
    for (const auto& e : lab.timeline()) out["linha"].push_back(e.text);
    return out;
}

void act(CreatureLab& lab, const Json& a) {
    const std::string op = a.at("op");
    const auto text = [&](const char* key) { return a.at(key).get<std::string>(); };
    const auto pick = [&](std::initializer_list<const char*> names) {
        const auto found = std::ranges::find(names,text("como"),[](const char* n) { return std::string(n); });
        if (found == names.end()) throw std::runtime_error("escolha desconhecida: "+text("como"));
        return found-names.begin();
    };
    if (op == "passar") for (int i = 0; i < a.at("passos"); ++i) lab.advance();
    else if (op == "correr") lab.update(a.at("segundos"),1);
    else if (op == "pular") {
        lab.skip(a.at("segundos"));
        while (lab.pending() > 0) lab.update(0,a.value("fatia",1e9));
    }
    else if (op == "tocar") lab.playing = a.at("sim");
    else if (op == "reiniciar") lab.restart();
    else if (op == "visitante") lab.visit(CreatureLab::Visit(pick({"ausente","parado","andando"})));
    else if (op == "levar") { if (lab.moveVisitor(vector(a.at("ponto"))) != a.value("cabe",true)) throw std::runtime_error("o lugar não era o esperado"); }
    else if (op == "luz") lab.light(CreatureLab::Light(pick({"apagada","acesa","sol"})));
    else if (op == "porta") lab.door(a.at("aberta"));
    else if (op == "ruido") lab.noise();
    else if (op == "ruido_alto") lab.noiseAbove();
    else if (op == "ferir" || op == "destruir") {
        const auto part = std::ranges::find(lab.species().parts,text("parte"),&Species::Part::id);
        lab.wound(int(part-lab.species().parts.begin()),op == "destruir");
    }
    else if (op == "encerrar") lab.endStage();
    else if (op == "expor") lab.expose(*fromId<Agent>(text("agente")));
    else if (op == "dar") lab.feed(text("alimento"));
    else if (op == "servir") lab.serve(text("alimento"));
    else if (op == "retirar") lab.mute(*fromId<Sense>(text("sentido")),a.value("sim",true));
    else if (op == "hospedeiro") lab.hostDies();
    else throw std::runtime_error("ação desconhecida: "+op);
}

// Entrega à criatura, por fora dos sentidos, onde está o visitante.
void whisper(CreatureLab& lab, const std::string& sense) {
    if (lab.visiting() == CreatureLab::Visit::Absent) return;
    auto& c = lab.habitat_.creature(0);
    Json state;
    const auto& frame = lab.view().origin;
    c.save(state,frame);
    const auto point = frame.toGlobal(LocalPoint{lab.visitorFeet()+glm::vec3(0,.85f,0)}).value;
    state["memoria"].push_back({{"guarda","posicao"},{"sentido",sense},{"presenca",CreatureLab::visitor},
        {"ponto",Json::array({point.x,point.y,point.z})},{"resta",3},{"examinada",false}});
    c.restore(state,frame);
}

Json prove(const Json& sheet, const Json& options) {
    const auto start = Clock::now();
    CoherenceProof proof(sheet);
    const std::string cheat = options.value("trapaca","");
    const double budget = cheat.empty() ? options.value("fatia",1e9) : 0; // Zero: um passo por chamada.
    double longest = 0;
    int slices = 0;
    for (bool done = false; !done; ++slices) {
        const auto slice = Clock::now();
        done = proof.advance(budget);
        longest = std::max(longest,since(slice));
        if (proof.lab_ && !cheat.empty()) whisper(*proof.lab_,cheat);
    }
    Json out{{"ms",since(start)},{"maior",longest},{"fatias",slices},{"provas",Json::object()},{"detalhes",Json::object()}};
    for (const auto& r : proof.results()) {
        out["provas"][idOf(r.sense)] = idOf(r.outcome);
        out["detalhes"][idOf(r.sense)] = r.detail;
    }
    return out;
}

Json run(const Json& script) {
    const Json& sheet = script.at("especie");
    if (script.contains("prova")) return prove(sheet,script["prova"]);
    const auto start = Clock::now();
    CreatureLab lab(sheet);
    Json out{{"criar_ms",since(start)},{"agentes",Json::array()},{"alimentos",lab.foods()},{"estados",Json::array()}};
    for (const auto agent : lab.agents()) out["agentes"].push_back(idOf(agent));
    for (const auto& a : script.at("acoes")) {
        const auto before = Clock::now();
        act(lab,a);
        const double spent = since(before);
        out["estados"].push_back(report(lab));
        out["estados"].back()["ms"] = spent;
    }
    return out;
}
} // namespace

int main() try {
    std::cout << run(Json::parse(std::cin)).dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
