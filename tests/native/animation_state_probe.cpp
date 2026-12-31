// Sonda da máquina de estados de animação: dois NPCs com a mesma definição, sem GPU.
#include "../../src/actors/actors.hpp"
#include "../../src/animation/state_machine.hpp"
#include "../../src/animation/state_poses.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace venn::animation;
using nlohmann::json;
using venn::PlacedActor;

namespace {
void check(bool ok, const std::string& message) {
    if (ok) return;
    std::cerr << "FALHOU: " << message << '\n';
    std::exit(1);
}

const json Clips = json::parse(R"({"sentar":{"duration":2,"loop":true},
 "aceno":{"duration":1,"loop":false},"espanto":{"duration":1,"loop":false},
 "repouso":{"duration":4,"loop":true},"marcha":{"duration":1,"loop":true},"corrida":{"duration":0.6,"loop":true},
 "lado":{"duration":1.2,"loop":true},"tras":{"duration":1.4,"loop":true}})");

const json Graphs = json::parse(R"({
 "morador":{"entry":"auto",
  "parameters":{"sentar":{"type":"trigger"},"acenar":{"type":"trigger"},"assustar":{"type":"trigger"},
                "voltar":{"type":"trigger"},"pressa":{"type":"float"}},
  "states":{"auto":{"type":"auto"},"sentado":{"type":"clip","clip":"sentar"},
            "aceno":{"type":"clip","clip":"aceno"},"espanto":{"type":"clip","clip":"espanto"}},
  "transitions":[
   {"from":"auto","to":"sentado","when":[{"param":"sentar"}],"duration":0.5},
   {"from":"auto","to":"aceno","when":[{"param":"acenar"}],"duration":0.5},
   {"from":"auto","to":"espanto","when":[{"param":"assustar"}],"priority":5,"duration":0.5},
   {"from":"sentado","to":"espanto","when":[{"param":"assustar"}],"priority":5,"duration":0.5},
   {"from":"sentado","to":"auto","when":[{"param":"voltar"}],"duration":0.5},
   {"from":"sentado","to":"auto","when":[{"param":"pressa","op":">","value":0.5}],"priority":1,"duration":0.5},
   {"from":"aceno","to":"auto","wait_end":true,"duration":0.25},
   {"from":"espanto","to":"auto","wait_end":true,"duration":0.25}]},
 "laco":{"entry":"a","parameters":{"sair":{"type":"trigger"},"voltar":{"type":"trigger"}},
  "states":{"a":{"type":"clip","clip":"sentar"},"b":{"type":"auto"}},
  "transitions":[
   {"from":"a","to":"b","when":[{"param":"sair"}],"wait_end":true,"duration":1,"interruptible":false},
   {"from":"b","to":"a","when":[{"param":"voltar"}],"duration":1}]},
 "vaivem":{"entry":"a","parameters":{"ir":{"type":"trigger"},"voltar":{"type":"trigger"}},
  "states":{"a":{"type":"clip","clip":"sentar"},"b":{"type":"clip","clip":"espanto"}},
  "transitions":[
   {"from":"a","to":"b","when":[{"param":"ir"}],"duration":1},
   {"from":"b","to":"a","when":[{"param":"voltar"}],"duration":1}]},
 "externo":{"entry":"fora","parameters":{"entrar":{"type":"trigger"},"sair":{"type":"trigger"}},
  "states":{"fora":{"type":"auto"},"gestos":{"type":"graph","graph":"gesto"}},
  "transitions":[
   {"from":"fora","to":"gestos","when":[{"param":"entrar"}]},
   {"from":"gestos","to":"fora","when":[{"param":"sair"}]}]},
 "gesto":{"entry":"um",
  "states":{"um":{"type":"clip","clip":"aceno"},"dois":{"type":"clip","clip":"espanto"}},
  "transitions":[{"from":"um","to":"dois","wait_end":true}]}
})");

// Pose de um número só, para medir a mistura: cada clipe vale uma constante; o automático, zero.
float pose(const Instance& instance) {
    return fold(instance.sources(),
                [](const Source& source) {
                    return source.clip == "sentar" ? 100.f : source.clip == "espanto" ? -60.f
                         : source.clip == "aceno" ? 40.f : 0.f;
                },
                [](float a, float b, float weight) { return a + (b - a) * weight; });
}
bool near(float a, float b) { return std::abs(a - b) < .01f; }

void doisNpcs() {
    const auto definition = compile(Graphs, Clips, "morador");
    const PlacedActor ana{.id = "ana", .modelId = "mara"}, bia{.id = "bia", .modelId = "mara"};
    Controllers controllers;
    controllers.bind(ana.id, definition);
    controllers.bind(bia.id, definition);
    Instance& a = *controllers.find(ana.id);
    Instance& b = *controllers.find(bia.id);
    check(a.definition() == b.definition(), "a definição é compartilhada");

    check(a.fire("sentar"), "gatilho aceito");
    check(!a.set("sentar", 1.f) && !a.set("nada", 1.f) && !a.fire("pressa"), "entrada errada é recusada");
    controllers.step(.1f);
    check(a.state() == "sentado" && b.state() == "auto", "só quem recebeu muda");
    check(a.value("sentar") == 0.f, "o gatilho usado é consumido");

    controllers.step(.25f);
    const float middle = pose(a);
    check(near(middle, 50.f), "meio da mistura");
    a.fire("assustar");
    controllers.step(0.f);
    check(a.state() == "espanto" && a.sources().size() == 3, "a mistura foi interrompida");
    check(near(pose(a), middle), "a interrupção parte da pose corrente");
    controllers.step(.25f);
    check(a.sources().size() == 2 && near(pose(a), 20.f), "as camadas seguem e a coberta sai");
    check(b.state() == "auto" && b.sources().size() == 1 && b.sources()[0].clip.empty(), "o outro não mudou");

    controllers.step(.7f);
    check(a.state() == "espanto", "espera o fim do clipe");
    controllers.step(.1f);
    check(a.state() == "auto", "no fim volta ao automático");
    controllers.step(.25f);
    check(a.sources().size() == 1 && a.sources()[0].clip.empty(), "automático sem resíduo");

    b.fire("acenar"); // Disparado antes de sentar: a ordem dos disparos não desempata.
    b.fire("sentar");
    b.fire("assustar");
    b.step(0.f);
    check(b.state() == "espanto", "a maior prioridade vence");
    check(b.value("acenar") == 1.f && b.value("sentar") == 1.f && b.value("assustar") == 0.f,
          "só o gatilho usado é consumido");
    b.step(1.f);
    b.step(0.f);
    check(b.state() == "sentado" && b.value("acenar") == 1.f, "o empate segue a ordem de autoria");
    b.fire("voltar");
    b.step(0.f);
    b.step(0.f);
    check(b.state() == "aceno" && b.value("acenar") == 0.f, "o gatilho pendente é usado depois");
    b.step(1.f);
    for (int i = 0; i < 4; ++i) b.step(.5f);
    check(b.state() == "auto", "o gatilho consumido não repete");
    check(a.state() == "auto", "A não ouve as entradas de B");

    a.fire("sentar");
    b.fire("sentar");
    controllers.step(0.f);
    check(a.set("pressa", 1.f), "parâmetro numérico aceito");
    controllers.step(0.f);
    check(a.state() == "auto" && b.state() == "sentado", "o parâmetro vale só para quem o recebeu");
}

void fimDeCicloSemInterromper() {
    Instance one{compile(Graphs, Clips, "laco")};
    one.fire("sair");
    one.step(1.9f);
    check(one.state() == "a" && one.value("sair") == 1.f, "o gatilho aguarda o fim");
    one.step(.2f);
    check(one.state() == "b" && one.value("sair") == 0.f, "a transição sai no fim do ciclo");
    one.fire("voltar");
    one.step(.5f);
    check(one.state() == "b", "mistura que não se interrompe");
    one.step(.5f);
    check(one.state() == "a", "liberada ao terminar");
}

void interrupcoesSeguidas() {
    Instance one{compile(Graphs, Clips, "vaivem")};
    std::vector<std::pair<float, float>> expected; // Valor de cada camada nova e o tempo dela.
    const auto reference = [&] {
        float value = 100.f;
        for (const auto& [target, elapsed] : expected)
            value += (target - value) * elapsed * elapsed * (3.f - 2.f * elapsed);
        return value;
    };
    for (int i = 0; i < 24; ++i) {
        const float before = pose(one);
        one.fire(i % 2 ? "voltar" : "ir");
        one.step(0.f);
        check(near(pose(one), before), "interrupção " + std::to_string(i + 1) + " sem salto");
        expected.emplace_back(i % 2 ? 100.f : -60.f, 0.f);
        one.step(.02f);
        for (auto& [target, elapsed] : expected) elapsed += .02f;
        check(near(pose(one), reference()), "pose exata após a interrupção " + std::to_string(i + 1));
    }
    check(one.sources().size() == 25, "nenhuma camada em mistura é descartada");
    one.step(1.f);
    check(one.sources().size() == 1, "completa, a última cobre as demais");
}

void vinculos() {
    json document{{"format", 1}, {"clips", Clips}, {"controllers", Graphs},
                  {"models", {{"mara", "morador"}}}, {"instances", {{"bia", "vaivem"}, {"caio", ""}}}};
    const Catalog catalog = load(document);
    check(catalog.of("ana", "mara")->id == "morador", "o modelo vale para quem não tem vínculo próprio");
    check(catalog.of("bia", "mara")->id == "vaivem", "a instância vence o modelo");
    check(!catalog.of("caio", "mara") && !catalog.of("ana", "nilo"), "desligado ou sem vínculo");
    check(catalog.of("ana", "mara") == catalog.of("lia", "mara"), "a definição compilada é uma só");

    Controllers now;
    now.bind("ana", catalog.of("ana", "mara"));
    Controllers saved = now; // A cópia da partida guarda o próprio estado.
    now.find("ana")->fire("sentar");
    now.step(0.f);
    check(now.find("ana")->state() == "sentado" && saved.find("ana")->state() == "auto", "cópias independentes");

    document["instances"]["bia"] = "nada";
    try {
        load(document);
    } catch (const std::runtime_error& error) {
        check(std::string{error.what()}.find("'nada'") != std::string::npos, error.what());
        return;
    }
    check(false, "aceitou vínculo com controlador ausente");
}

void subgrafo() {
    Instance one{compile(Graphs, Clips, "externo")};
    one.fire("entrar");
    one.step(0.f);
    check(one.state() == "gestos/um", "entra pela entrada do subgrafo");
    one.step(1.f);
    check(one.state() == "gestos/dois", "o subgrafo anda por dentro");
    one.fire("sair");
    one.step(0.f);
    check(one.state() == "fora", "a saída vale em qualquer estado dele");
}

// Ciclo sem condição é válido quando uma mistura que não se interrompe lhe dá tempo.
void cicloComEspera() {
    const json graphs = json::parse(R"({"x":{"entry":"a",
        "states":{"a":{"type":"auto"},"b":{"type":"clip","clip":"sentar"}},
        "transitions":[{"from":"a","to":"b","duration":0.5,"interruptible":false},
                       {"from":"b","to":"a","duration":0.5}]}})");
    Instance one{compile(graphs, Clips, "x")};
    one.step(0.f);
    one.step(.25f);
    check(one.state() == "b", "a mistura segura o destino");
    one.step(.25f);
    check(one.state() == "a", "completa, o retorno sai");
    for (int i = 0; i < 200; ++i) one.step(.05f);
    check(one.sources().size() <= 3, "o ciclo com espera não acumula camadas");
}

// Controlador só de Automático não tem o que amostrar; com clipe, faltar amostras é recusa.
void semAmostras() {
    Bank bank;
    bank.catalog = load(json::parse(R"({"format":1,"clips":{"c":{"duration":1,"loop":true}},
        "controllers":{"vigia":{"entry":"a","states":{"a":{"type":"auto"}}},
                       "gesto":{"entry":"a","states":{"a":{"type":"clip","clip":"c"}}}},
        "models":{"mara":"vigia","nilo":"gesto"}})"));
    const Bank::Use quiet = bank.use("ana", "mara");
    check(quiet.definition && !quiet.poses, "só de Automático dispensa amostras");
    try {
        static_cast<void>(bank.use("bia", "nilo"));
    } catch (const std::runtime_error& error) {
        check(std::string{error.what()}.find("nilo") != std::string::npos, error.what());
        return;
    }
    check(false, "aceitou clipe sem amostras");
}

void refused(const char* graphs, const char* expected) {
    try {
        compile(json::parse(graphs), Clips, "x");
    } catch (const std::runtime_error& error) {
        check(std::string{error.what()}.find(expected) != std::string::npos,
              std::string{"motivo inesperado: "} + error.what());
        return;
    }
    check(false, std::string{"aceitou: "} + graphs);
}

// Camadas autorais: peso por parâmetro com rampa, relógio próprio e as recusas.
void camadas() {
    const json graphs = json::parse(R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},
      "parameters":{"carga":{"type":"bool"},"dor":{"type":"float"}},
      "layers":[
       {"id":"fixa","clip":"sentar","mode":"override","weight":0.5,"mask":{"tronco":1,"cabeca":0}},
       {"id":"carga","clip":"espanto","mode":"override","param":"carga","fade":0.5,"mask":{"bracos":1}},
       {"id":"dor","clip":"sentar","mode":"additive","weight":0.8,"param":"dor","fade":0,
        "mask":{"tronco":1},"reference":{"clip":"sentar","seconds":1}}]}})");
    const auto definition = compile(graphs, Clips, "x");
    const auto& mask = definition->boneLayers[0].mask;
    check(mask[size_t(Region::Torso)] == 1.f && mask[size_t(Region::Head)] == 0.f && mask[size_t(Region::Arms)] < 0.f,
          "máscara por região");
    Instance instance{definition};
    const auto layer = [&](size_t i) { return instance.boneLayers()[i]; };
    check(layer(0).weight == .5f && layer(1).weight == 0.f && layer(2).weight == 0.f, "pesos iniciais");
    instance.set("carga", 1.f);
    instance.set("dor", 2.f);
    instance.step(.25f);
    check(near(layer(1).weight, .5f) && layer(1).seconds == 0.f, "entra em rampa, do começo do clipe");
    check(near(layer(2).weight, .8f), "sem rampa, o peso segue o parâmetro limitado a 1");
    instance.step(2.f);
    check(near(layer(1).weight, 1.f) && near(layer(1).seconds, 1.f), "o clipe que não repete para no fim");
    instance.set("carga", 0.f);
    instance.step(.25f);
    check(near(layer(1).weight, .5f), "sai em rampa");
    instance.step(.25f);
    instance.step(.25f);
    check(layer(1).weight == 0.f, "apagada");
    instance.set("carga", 1.f);
    instance.step(.1f);
    check(layer(1).seconds == 0.f, "recomeça ao reacender");

    const auto one = [](const std::string& layer) {
        return R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},"parameters":{"t":{"type":"trigger"}},"layers":[)" +
               layer + "]}}";
    };
    const std::string base = R"("id":"c","clip":"sentar","mode":"override","mask":{"tronco":1})";
    const std::pair<std::string, const char*> wrong[]{
        {one(R"({"id":"c","clip":"nada","mode":"override","mask":{"tronco":1}})"), "clipe 'nada'"},
        {one(R"({"id":"c","clip":"sentar","mode":"override","mask":{"pernas":1}})"), "região desconhecida 'pernas'"},
        {one(R"({"id":"c","clip":"sentar","mode":"override","mask":{"tronco":0}})"), "não alcança"},
        {one(R"({"id":"c","clip":"sentar","mode":"additive","mask":{"tronco":1}})"), "precisa de uma pose"},
        {one("{" + base + R"(,"reference":{"clip":"sentar"}})"), "só a camada aditiva"},
        {one(R"({"id":"c","clip":"sentar","mode":"additive","mask":{"tronco":1},
                 "reference":{"clip":"sentar","seconds":3}})"), "fora do clipe"},
        {one("{" + base + R"(,"param":"t"})"), "float ou bool"},
        {one("{" + base + R"(,"weight":2})"), "entre 0 e 1"},
        {one("{" + base + "},{" + base + "}"), "ID repetido"},
        {R"({"x":{"entry":"a","states":{"a":{"type":"graph","graph":"y"}}},
             "y":{"entry":"b","states":{"b":{"type":"auto"}},"layers":[{)" + base + "}]}}", "como subgrafo"}};
    for (const auto& [graph, why] : wrong) refused(graph.c_str(), why);
}

const json Trees = json::parse(R"({
 "reta":{"entry":"a","parameters":{"v":{"type":"float"}},"states":{"a":{"type":"blend1d","speed":"v","samples":[
   {"speed":3,"clip":"corrida"},{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"}]}}},
 "plana":{"entry":"a","parameters":{"v":{"type":"float"},"d":{"type":"float"}},
  "states":{"a":{"type":"blend2d","speed":"v","direction":"d","samples":[
   {"speed":1,"direction":180,"clip":"tras"},{"speed":0,"clip":"repouso"},{"speed":3,"direction":0,"clip":"corrida"},
   {"speed":1,"direction":0,"clip":"marcha"},{"speed":1,"direction":90,"clip":"lado"}]}}},
 "fases":{"entry":"a","parameters":{"v":{"type":"float","default":1},"correr":{"type":"trigger"},
                                    "solto":{"type":"trigger"},"parar":{"type":"trigger"}},
  "states":{"a":{"type":"blend1d","speed":"v","samples":[{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"}]},
            "b":{"type":"clip","clip":"corrida"}},
  "transitions":[
   {"from":"a","to":"b","when":[{"param":"correr"}],"duration":1,"curve":"linear","sync":true},
   {"from":"a","to":"b","when":[{"param":"solto"}],"duration":1,"curve":"linear"},
   {"from":"b","to":"a","when":[{"param":"parar"}],"duration":0.5,"curve":"linear","sync":true}]}
})");

using Weights = std::map<std::string, float>;
Weights weights(const Instance& instance) {
    return fold(instance.sources(), [](const Source& s) { return Weights{{std::string{s.clip}, 1.f}}; },
                [](Weights a, const Weights& b, float w) {
                    for (auto& [clip, value] : a) value *= 1.f - w;
                    for (const auto& [clip, value] : b) a[clip] += w * value;
                    return a;
                });
}
float gap(Weights a, const Weights& b) {
    for (const auto& [clip, value] : b) a[clip] -= value;
    float worst = 0.f;
    for (const auto& [clip, value] : a) worst = std::max(worst, std::abs(value));
    return worst;
}

void arvoreReta() {
    Instance one{compile(Trees, Clips, "reta")};
    const auto at = [&](float speed, const Weights& wanted) {
        check(one.set("v", speed), "v");
        one.step(0.f);
        check(gap(weights(one), wanted) < .001f, "1D em v=" + std::to_string(speed));
    };
    at(0.f, {{"repouso", 1.f}});
    at(1.f, {{"marcha", 1.f}});
    at(3.f, {{"corrida", 1.f}});
    at(.25f, {{"repouso", .75f}, {"marcha", .25f}});
    at(2.f, {{"marcha", .5f}, {"corrida", .5f}});
    at(9.f, {{"corrida", 1.f}});
    at(-2.f, {{"repouso", 1.f}});

    Instance walk{compile(Trees, Clips, "reta")};
    walk.set("v", 1.f);
    walk.step(.25f);
    check(near(walk.sources().front().phase, .25f), "fase da marcha");
    walk.set("v", 2.f); // Passada média de 1 s e 0,6 s: 0,8 s.
    walk.step(.2f);
    check(near(walk.sources().front().phase, .5f), "mudar a velocidade não reinicia a fase");
    for (const Source& s : walk.sources())
        check(near(s.seconds, .5f * (s.clip == "marcha" ? 1.f : .6f)), "fase comum às amostras");
    walk.set("v", 0.f);
    walk.step(.3f);
    check(near(walk.sources().front().phase, .5f) && near(walk.sources().front().seconds, .75f),
          "parado, a passada espera e o repouso corre no próprio relógio");
}

void arvorePlana() {
    Instance one{compile(Trees, Clips, "plana")};
    const auto at = [&](float speed, float degrees, const Weights& wanted) {
        check(one.set("v", speed) && one.set("d", degrees), "v e d");
        one.step(0.f);
        check(gap(weights(one), wanted) < .001f,
              "2D em v=" + std::to_string(speed) + " d=" + std::to_string(degrees));
    };
    at(1, 0, {{"marcha", 1.f}});
    at(1, 90, {{"lado", 1.f}});
    at(1, 180, {{"tras", 1.f}});
    at(3, 0, {{"corrida", 1.f}});
    at(1, 45, {{"marcha", .5f}, {"lado", .5f}});
    at(2, 0, {{"marcha", .5f}, {"corrida", .5f}});
    at(.5f, 90, {{"repouso", .5f}, {"lado", .5f}});
    at(3, 90, {{"lado", 1.f}});
    at(1, 270, {{"tras", .5f}, {"marcha", .5f}}); // O setor que passa pela emenda.
    at(1, 360, {{"marcha", 1.f}});
    at(1, -270, {{"lado", 1.f}});
    at(1, -90, {{"tras", .5f}, {"marcha", .5f}});
    at(0, 137, {{"repouso", 1.f}});

    one.set("v", 1.f);
    one.set("d", 0.f);
    one.step(0.f);
    Weights previous = weights(one);
    const auto smooth = [&](const std::string& what) {
        one.step(0.f);
        const Weights now = weights(one);
        check(gap(now, previous) < .012f, "salto de peso em " + what);
        previous = now;
    };
    for (int degrees = 1; degrees <= 720; ++degrees) {
        one.set("d", float(degrees));
        smooth("d=" + std::to_string(degrees));
    }
    for (int i = 100; i <= 350; ++i) {
        one.set("v", float(i) * .01f);
        smooth("v=" + std::to_string(i));
    }
}

void sincronia() {
    const auto definition = compile(Trees, Clips, "fases");
    Instance one{definition};
    one.step(.3f);
    one.fire("correr");
    one.step(0.f);
    check(one.state() == "b" && one.sources().size() == 2, "a troca começou");
    check(near(one.sources().back().seconds, .3f * .6f), "sync parte da fase da origem");
    one.step(.25f); // Ciclo comum: 1 s e 0,6 s a 25% = 0,9 s.
    const float phase = one.sources().front().phase;
    check(near(phase, .3f + .25f / .9f) && near(one.sources().back().seconds, phase * .6f),
          "fase comum durante a mistura");
    const Weights before = weights(one);
    one.fire("parar");
    one.step(0.f);
    check(one.state() == "a" && gap(weights(one), before) < .001f, "interrupção sem salto");
    check(near(one.sources().back().phase, phase), "a volta entra na mesma fase");
    one.step(1.f);
    check(one.sources().size() == 1, "completa, a última camada cobre as demais");

    Instance loose{definition};
    loose.step(.3f);
    loose.fire("solto");
    loose.step(0.f);
    check(near(loose.sources().back().seconds, 0.f), "sem sync o clipe começa do início");
    loose.step(.25f);
    check(near(loose.sources().front().phase, .55f) && near(loose.sources().back().seconds, .25f),
          "sem sync cada um anda no seu passo");
}

void amostrasDaArvore() {
    Bank bank;
    bank.catalog = load(json{{"format", 1}, {"clips", Clips}, {"controllers", Trees}, {"models", {{"mara", "reta"}}}});
    bank.models["mara"].clips["repouso"];
    bank.models["mara"].clips["marcha"];
    bool refusedUse = false;
    try {
        static_cast<void>(bank.use("ana", "mara"));
    } catch (const std::runtime_error& error) {
        refusedUse = std::string{error.what()}.find("corrida") != std::string::npos;
    }
    check(refusedUse, "faltando uma amostra da árvore, o vínculo é recusado");
    bank.models["mara"].clips["corrida"];
    check(bank.use("ana", "mara").poses, "com todas as amostras o vínculo vale");
}

void recusasDaArvore() {
    const auto line = [](const char* speed, const char* samples) {
        return std::string{R"({"x":{"entry":"a","parameters":{"v":{"type":"float"},"n":{"type":"int"}},)"} +
               R"("states":{"a":{"type":"blend1d","speed":")" + speed + R"(","samples":)" + samples + "}}}}";
    };
    const auto one = [&](const char* samples, const char* expected) {
        refused(line("v", samples).c_str(), expected);
    };
    one(R"([{"speed":0,"clip":"repouso"},{"speed":0,"clip":"marcha"}])", "ponto repetido");
    one(R"([{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"},{"speed":1,"clip":"corrida"}])", "ponto repetido");
    one(R"([{"speed":1,"clip":"marcha"}])", "precisa de um repouso");
    one(R"([{"speed":0,"clip":"repouso"},{"speed":-1,"clip":"marcha"}])", "negativa");
    one(R"([{"speed":0,"clip":"repouso"},{"speed":1e39,"clip":"marcha"}])", "finito");
    one(R"([{"speed":0,"clip":"nada"}])", "clipe 'nada'");
    one(R"([{"speed":0,"clip":"aceno"}])", "precisa repetir");
    one(R"([{"speed":0,"clip":"repouso","direction":0}])", "campo desconhecido 'direction'");
    one("[]", "lista de amostras");
    refused(line("n", R"([{"speed":0,"clip":"repouso"}])").c_str(), "parâmetro float");

    const auto plane = [](const char* samples, const char* expected) {
        const std::string graph =
            std::string{R"({"x":{"entry":"a","parameters":{"v":{"type":"float"},"d":{"type":"float"}},)"} +
            R"("states":{"a":{"type":"blend2d","speed":"v","direction":"d","samples":)" + samples + "}}}}";
        refused(graph.c_str(), expected);
    };
    plane(R"([{"speed":0,"clip":"repouso"},{"speed":1,"direction":0,"clip":"marcha"},
              {"speed":1,"direction":360,"clip":"lado"}])", "ponto repetido");
    plane(R"([{"speed":0,"direction":0,"clip":"repouso"}])", "não tem direção");
    // A tolerância de velocidade vale em qualquer ordem de autoria.
    one(R"([{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"},{"speed":1.0008,"clip":"corrida"}])",
        "ponto repetido");
    one(R"([{"speed":1.0008,"clip":"corrida"},{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"}])",
        "ponto repetido");
    // Direções diferentes, por pouco que seja, são anéis diferentes em qualquer ordem.
    const auto near_ = [](const json& samples) {
        json graphs = json::parse(R"({"x":{"entry":"a","parameters":{"v":{"type":"float"},"d":{"type":"float"}},
            "states":{"a":{"type":"blend2d","speed":"v","direction":"d"}}}})");
        graphs["x"]["states"]["a"]["samples"] = samples;
        std::string order;
        for (const Sample& s : compile(graphs, Clips, "x")->states.front().samples) order += s.clip + " ";
        return order;
    };
    json close = json::parse(R"([{"speed":0,"clip":"repouso"},{"speed":1,"direction":0,"clip":"marcha"},
        {"speed":1,"direction":0.0008,"clip":"lado"},{"speed":1,"direction":0.0016,"clip":"tras"}])");
    const std::string forward = near_(close);
    std::ranges::reverse(close);
    check(forward == "repouso marcha lado tras " && near_(close) == forward, "a ordem das amostras não decide nada");
    refused(R"({"x":{"entry":"a","parameters":{"v":{"type":"float"}},"states":{"a":{"type":"blend2d","speed":"v",
        "direction":"v","samples":[{"speed":0,"clip":"repouso"}]}}}})", "parâmetros diferentes");
    json crowd = json::array();
    for (int i = 0; i <= 65535; ++i) crowd.push_back({{"speed", i}, {"clip", "marcha"}});
    refused(line("v", crowd.dump().c_str()).c_str(), "amostras demais");
    plane(R"([{"speed":0,"clip":"repouso"},{"speed":1,"clip":"marcha"}])", "falta a direção");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"blend1d","clip":"marcha"}}}})", "campo desconhecido 'clip'");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"},"b":{"type":"clip","clip":"marcha"}},
        "transitions":[{"from":"a","to":"b","sync":true,"duration":1}]}})", "sync exige");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"clip","clip":"marcha"},"b":{"type":"clip","clip":"aceno"}},
        "transitions":[{"from":"a","to":"b","sync":true,"duration":1}]}})", "sync exige");
    refused(R"({"x":{"entry":"a","parameters":{"v":{"type":"float"}},
        "states":{"a":{"type":"blend1d","speed":"v","samples":[{"speed":0,"clip":"repouso"}]},"b":{"type":"auto"}},
        "transitions":[{"from":"a","to":"b","wait_end":true}]}})", "tem fim para esperar");
}

void recusas() {
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"},"b":{"type":"auto"}},
        "transitions":[{"from":"a","to":"b","duration":1},{"from":"b","to":"a","duration":1}]}})", "ciclo");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},"transitions":[{"from":"a","to":"a"}]}})", "ciclo");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},"transitions":[{"from":"a","to":"nada"}]}})",
            "estado 'nada'");
    refused(R"({"x":{"entry":"nada","states":{"a":{"type":"auto"}}}})", "estado 'nada'");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"clip","clip":"nada"}}}})", "clipe 'nada'");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},
        "transitions":[{"from":"a","to":"a","when":[{"param":"nada"}]}]}})", "parâmetro 'nada'");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"auto"}},"transitions":[{"from":"a","to":"a","wen":[]}]}})",
            "campo desconhecido 'wen'");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"graph","graph":"nada"}}}})", "não existe");
    refused(R"({"x":{"entry":"a","states":{"a":{"type":"graph","graph":"y"}}},
        "y":{"entry":"b","states":{"b":{"type":"graph","graph":"x"}}}})", "subgrafo circular");
}

// Marcadores saem do relógio lógico: uma vez por execução e ciclo, e a retomada não perde nem repete.
const json Timed = json::parse(R"({
 "beber":{"duration":2,"loop":false,"markers":[{"id":"gole","time":1}]},
 "passo":{"duration":1,"loop":true,"markers":[{"id":"pe","time":0.5},{"id":"virada","time":1}]},
 "longo":{"duration":2,"loop":true,"markers":[{"id":"cedo","time":0.2},{"id":"tarde","time":1.5}]}})");
const json Actions = json::parse(R"({
 "sede":{"entry":"parado","parameters":{"beber":{"type":"trigger"},"parar":{"type":"trigger"},"mao":{"type":"bool"}},
  "states":{"parado":{"type":"auto"},"bebendo":{"type":"clip","clip":"beber"}},
  "transitions":[{"from":"parado","to":"bebendo","when":[{"param":"beber"}]},
                 {"from":"bebendo","to":"parado","when":[{"param":"parar"}],"duration":1}],
  "layers":[{"id":"gesto","clip":"beber","mode":"override","param":"mao","fade":0.5,"mask":{"bracos":1}}]},
 "ronda":{"entry":"a","states":{"a":{"type":"clip","clip":"passo"}}},
 "preso":{"entry":"a","parameters":{"ir":{"type":"trigger"}},
  "states":{"a":{"type":"auto"},"b":{"type":"clip","clip":"beber"}},
  "transitions":[{"from":"a","to":"b","when":[{"param":"ir"}],"duration":1,"interruptible":false}]},
 "troca":{"entry":"a","parameters":{"ir":{"type":"trigger"}},
  "states":{"a":{"type":"clip","clip":"passo"},"b":{"type":"clip","clip":"longo"}},
  "transitions":[{"from":"a","to":"b","when":[{"param":"ir"}],"sync":true,"duration":1}]}
})");

// Os fatos em uma linha: o ID do marcador, "fim" ou "corte"; '*' se veio de camada.
std::string told(const std::vector<Event>& events) {
    std::string out;
    for (const Event& event : events) {
        out += event.kind == EventKind::Marker ? event.marker : event.kind == EventKind::End ? "fim" : "corte";
        out += event.layer ? "* " : " ";
    }
    return out;
}
void heard(Instance& instance, const std::string& expected, const std::string& what) {
    const std::string got = told(instance.take());
    check(got == expected, what + ": esperado '" + expected + "', veio '" + got + "'");
}

void marcadores() {
    const auto sede = compile(Actions, Timed, "sede");
    const auto drinking = [&] {
        Instance one{sede};
        one.fire("beber");
        one.step(0.f);
        return one;
    };

    Instance exact = drinking();
    const uint32_t first = exact.execution();
    exact.step(.9f);
    heard(exact, "", "antes do marcador");
    check(exact.outcome(first) == Outcome::Running, "em curso");
    exact.step(.1f);
    heard(exact, "gole ", "no quadro do marcador");
    exact.step(0.f);
    heard(exact, "", "o mesmo instante não repete");
    exact.step(1.f);
    heard(exact, "fim ", "fim do clipe");
    exact.step(5.f);
    heard(exact, "", "parado no fim");
    check(exact.outcome(first) == Outcome::Ended, "terminou");

    Instance before = drinking();
    const uint32_t cut = before.execution();
    before.step(.9f);
    before.fire("parar");
    before.step(0.f);
    heard(before, "corte ", "interrompido antes do marcador");
    check(before.outcome(cut) == Outcome::Interrupted && before.sources().size() == 2, "a pose ainda sai em fade");
    before.step(.5f);
    heard(before, "", "a pose que sai não entrega");
    before = Instance::restore(sede, json::parse(before.save().dump()));
    before.step(100.f);
    heard(before, "", "interrompido antes continua sem efeito depois de retomar");
    check(before.outcome(cut) == Outcome::Interrupted, "o resultado sobrevive à retomada");

    Instance after = drinking();
    after.step(1.f);
    heard(after, "gole ", "marcador antes da interrupção");
    after.fire("parar");
    after.step(0.f);
    heard(after, "corte ", "interrompido depois");
    for (int i = 0; i < 2; ++i) {
        after = Instance::restore(sede, json::parse(after.save().dump()));
        after.step(3.f);
        heard(after, "", "retomar não repete");
    }

    Instance tie = drinking();
    tie.step(.9f);
    tie.fire("parar");
    tie.step(.1f);
    heard(tie, "gole corte ", "o marcador alcançado no passo sai antes do corte");

    Instance half = drinking();
    half.step(.5f);
    Instance resumed = Instance::restore(sede, json::parse(half.save().dump()));
    check(resumed.state() == "bebendo" && resumed.execution() == half.execution(), "mesma execução");
    resumed.step(.5f);
    heard(resumed, "gole ", "salvo antes do marcador, passa por ele uma vez");

    Instance pending = drinking();
    pending.step(1.f);
    Instance kept = Instance::restore(sede, json::parse(pending.save().dump()));
    heard(kept, "gole ", "o pendente volta junto");
    heard(kept, "", "retirado uma vez");
    kept.fire("parar");
    kept.step(0.f);
    kept.fire("beber");
    kept.step(0.f);
    heard(kept, "corte ", "nova execução");
    check(kept.execution() > pending.execution(), "a execução é outra");
    kept.step(1.f);
    heard(kept, "gole ", "executado de novo, entrega de novo");

    json moved = Timed;
    moved["beber"]["markers"][0]["time"] = 1.8;
    Instance eaten = drinking();
    eaten.step(1.f);
    heard(eaten, "gole ", "consumido");
    Instance edited = Instance::restore(compile(Actions, moved, "sede"), eaten.save());
    edited.step(.9f);
    heard(edited, "", "o consumido vale pelo ID, mesmo movido para depois");

    Instance late = drinking();
    late.step(.5f);
    moved["beber"]["markers"][0]["time"] = .2;
    Instance advanced = Instance::restore(compile(Actions, moved, "sede"), late.save());
    advanced.step(.9f);
    heard(advanced, "", "adiantado para trás do progresso salvo não dispara atrasado");

    Instance walk{compile(Actions, Timed, "ronda")};
    walk.step(3.6f);
    const auto long_ = walk.take();
    check(told(long_) == "pe virada pe virada pe virada pe " && long_.back().cycle == 3,
          "um passo longo entrega cada ciclo: " + told(long_));
    Instance again = Instance::restore(walk.definition(), walk.save());
    again.step(.4f);
    heard(again, "virada ", "retomada no meio do ciclo");
    Instance fine{compile(Actions, Timed, "ronda")};
    for (int i = 0; i < 90; ++i) fine.step(1.f / 30.f);
    heard(fine, "pe virada pe virada pe virada ", "soma de passos curtos");

    Instance sync{compile(Actions, Timed, "troca")};
    sync.step(.5f);
    heard(sync, "pe ", "antes da troca");
    sync.fire("ir");
    sync.step(0.f);
    heard(sync, "corte ", "entrada em fase não entrega o que já ficou para trás");
    sync.step(.5f);
    heard(sync, "tarde ", "o que está à frente sai");

    Instance hand{sede};
    hand.set("mao", 1.f);
    hand.step(0.f);
    hand.step(.9f);
    heard(hand, "", "camada antes do marcador");
    hand.set("mao", 0.f);
    hand.step(0.f);
    heard(hand, "corte* ", "camada interrompida");
    hand.step(.2f);
    heard(hand, "", "a camada que sai é muda");
    hand.set("mao", 1.f);
    hand.step(0.f);
    check(hand.boneLayers()[0].seconds == 0.f, "um pedido novo recomeça a ação");
    hand.step(1.f);
    heard(hand, "gole* ", "camada pedida de novo");
    Instance held = Instance::restore(sede, hand.save());
    held.step(.5f);
    heard(held, "", "camada retomada não repete");
    held.step(1.f);
    heard(held, "fim* ", "e termina");
}

// Comandos diretos: valem no step, pela mesma mistura e pelos mesmos fatos das transições, e sobrevivem à retomada.
void comandos() {
    const auto sede = compile(Actions, Timed, "sede");
    Instance one{sede};
    const json idle = one.save();
    check(!one.request("sumiu") && !one.request("bebendo", -1.f) && !one.request("bebendo", NAN) &&
              !one.setWeight("sumiu", 1.f) && !one.setWeight("gesto", 1.5f) && !one.setWeight("gesto", NAN) &&
              one.save() == idle,
          "comando recusado não muda nada");
    check(one.request("bebendo") && one.state() == "parado", "o pedido só vale no step");
    one.step(0.f);
    check(one.state() == "bebendo", "estado pedido sem condição");
    one.step(1.f);
    heard(one, "gole ", "estado pedido entrega marcador");
    const uint32_t first = one.execution();
    one.request("bebendo");
    one.step(0.f);
    heard(one, "corte ", "pedir o corrente recomeça");
    check(one.execution() > first && one.outcome(first) == Outcome::Interrupted, "outra execução");
    one.step(1.f);
    heard(one, "gole ", "a nova execução entrega de novo");
    check(one.request("parado", 1.f, Curve::Linear), "volta ao automático");
    one = Instance::restore(sede, json::parse(one.save().dump()));
    one.step(0.f);
    check(one.state() == "parado" && one.sources().size() == 2, "o pedido salvo vale depois da retomada");
    heard(one, "corte ", "voltar ao automático corta o clipe");
    one.step(.5f);
    check(std::abs(one.sources()[1].alpha - .5f) < 1e-5f, "rampa pedida");
    const uint32_t automatic = one.execution();
    one.request("parado");
    one.step(0.f);
    check(one.execution() == automatic && !one.save().contains("request"), "pedir o automático corrente não recomeça");
    heard(one, "", "nem gera fato");

    Instance stuck{compile(Actions, Timed, "preso")};
    stuck.fire("ir");
    stuck.step(0.f);
    stuck.request("a");
    stuck.step(.5f);
    check(stuck.state() == "b", "o pedido espera a mistura que não se interrompe");
    stuck = Instance::restore(stuck.definition(), stuck.save());
    stuck.step(.5f);
    stuck.step(0.f);
    check(stuck.state() == "a", "e vale quando ela termina");

    Instance hand{sede};
    check(hand.setWeight("gesto", .5f) && hand.boneLayers()[0].weight == 0.f, "o peso só anda no step");
    hand.step(.125f);
    check(std::abs(hand.boneLayers()[0].weight - .25f) < 1e-5f, "rampa autoral");
    hand.step(1.f);
    check(hand.boneLayers()[0].weight == .5f, "para no peso pedido");
    heard(hand, "gole* ", "camada acesa pelo peso entrega");
    hand = Instance::restore(sede, json::parse(hand.save().dump()));
    hand.set("mao", 1.f);
    hand.step(0.f);
    check(hand.boneLayers()[0].weight == .5f, "o peso trocado volta e vence o parâmetro");
    heard(hand, "", "sem repetir");
    hand.setWeight("gesto", 0.f);
    hand.step(0.f);
    heard(hand, "corte* ", "peso zero interrompe com o parâmetro ligado");
    hand.setWeight("gesto", std::nullopt);
    hand.step(.25f);
    check(hand.boneLayers()[0].weight == 1.f && !hand.save().contains("weights"), "o parâmetro volta a mandar");
}

#ifdef VIGILIA_DEVELOPMENT
void inspecaoSemConsumo() {
    const Catalog catalog = load(json{{"format", 1}, {"clips", Timed}, {"controllers", Actions}});
    Controllers live;
    live.bind("ana", catalog.controllers.at("sede"));
    const Controllers& readonly = live;
    check(readonly.find("ausente") == nullptr, "inspeção const de NPC ausente");
    check(live.find("ana")->fire("beber") && live.find("ana")->set("mao", 1.f), "ação e camada aceitas");
    live.step(0.f);
    live.step(1.f);
    const json before = live.save();
    const json snapshot = readonly.find("ana")->inspect();
    check(readonly.find("ana")->inspect() == snapshot && live.save() == before,
          "inspeções repetidas não mudam o salvo");
    check(snapshot["controller"] == "sede" && snapshot["transition"].is_null(), "controlador sem transição");
    check(snapshot["parameters"]["mao"] == json{{"type", "bool"}, {"value", true}} &&
              snapshot["parameters"]["beber"] == json{{"type", "trigger"}, {"value", false}},
          "parâmetros e gatilho consumido");
    bool drinking = false;
    for (const auto& state : snapshot["states"])
        if (state["id"] == "bebendo" && state["active"] == true) drinking = true;
    check(drinking, "estado bebendo ativo");
    check(snapshot["layers"].size() == 1 && snapshot["layers"][0]["id"] == "gesto" &&
              snapshot["layers"][0]["weight"] == 1.f,
          "camada gesto ligada");

    const auto facts = live.take();
    check(facts.size() == 2 && facts[0].first == "ana" && facts[1].first == "ana" &&
              facts[0].second.kind == EventKind::Marker && facts[0].second.marker == "gole" &&
              !facts[0].second.layer && facts[1].second.kind == EventKind::Marker &&
              facts[1].second.marker == "gole" && facts[1].second.layer,
          "marcadores do estado e da camada entregues em ordem");
    check(live.take().empty(), "entrega retirada uma vez");
    const json afterTake = live.save();
    const json history = readonly.find("ana")->inspect();
    check(history["events"] == json::array({describe(facts[0].second), describe(facts[1].second)}) &&
              readonly.find("ana")->inspect() == history && live.save() == afterTake,
          "histórico conserva a ordem sem alterar o salvo");

    Controllers restored;
    restored.bind("ana", catalog.controllers.at("sede"));
    restored.restore(afterTake, catalog);
    check(static_cast<const Controllers&>(restored).find("ana")->inspect()["events"].empty() &&
              restored.take().empty(),
          "retomada não repete entrega nem histórico");

    check(live.find("ana")->fire("parar"), "parada aceita");
    live.step(0.f);
    const auto cut = live.take();
    check(cut.size() == 1 && cut[0].first == "ana" && cut[0].second.kind == EventKind::Interrupted &&
              !cut[0].second.layer,
          "corte real entregue");
    live.step(.25f);
    const json blending = readonly.find("ana")->inspect();
    const json& transition = blending["transition"];
    check(transition["from"] == "bebendo" && transition["to"] == "parado" &&
              transition["curve"] == "smooth" &&
              std::abs(transition["progress"].get<float>() - .25f) < 1e-6f &&
              std::abs(transition["weight"].get<float>() - .15625f) < 1e-6f,
          "progresso e peso da transição suave");
    float fromWeight = -1.f, toWeight = -1.f;
    for (const auto& state : blending["states"]) {
        if (state["id"] == "bebendo") fromWeight = state["weight"].get<float>();
        if (state["id"] == "parado") toWeight = state["weight"].get<float>();
    }
    check(std::abs(fromWeight - .84375f) < 1e-6f && std::abs(toWeight - .15625f) < 1e-6f,
          "pesos dos estados são complementares");

    Controllers patrol;
    patrol.bind("ana", catalog.controllers.at("ronda"));
    std::vector<json> delivered;
    for (int i = 0; i < 20; ++i) {
        patrol.step(1.f);
        for (const auto& [npc, event] : patrol.take()) {
            check(npc == "ana", "marcador pertence à ronda");
            delivered.push_back(describe(event));
        }
    }
    check(delivered.size() == 40, "ronda entrega todos os quarenta fatos");
    const json tail = std::vector<json>(delivered.end() - 32, delivered.end());
    check(static_cast<const Controllers&>(patrol).find("ana")->inspect()["events"] == tail &&
              patrol.take().empty(),
          "histórico limitado aos últimos 32 fatos em ordem");
    std::cout << "ok: inspeção sem consumo, transição e histórico limitado\n";
}
#endif

void retomada() {
    const Catalog catalog = load(json{{"format", 1}, {"clips", Timed}, {"controllers", Actions}});
    Controllers live;
    live.bind("ana", catalog.controllers.at("sede"));
    live.find("ana")->fire("beber");
    live.step(0.f);
    live.step(.5f);
    const json good = live.save();

    live.step(.1f);
    const json current = live.save();
    const auto rejected = [&](const json& broken, const std::string& why) {
        try {
            live.restore(broken, catalog);
        } catch (const std::invalid_argument& error) {
            check(std::string{error.what()}.find(why) != std::string::npos, error.what());
            check(live.save() == current, "a recusa não muda nada: " + why);
            return;
        }
        check(false, "aceitou salvo sem " + why);
    };
    const auto broken = [&](const char* pointer, const json& value) {
        json out = good;
        out[json::json_pointer{pointer}] = value;
        return out;
    };
    rejected(broken("/entities/ana/controller", "nada"), "'nada' não existe");
    rejected(broken("/entities/ana/layers/0/state", "sumiu"), "'sumiu' não existe");
    rejected(broken("/entities/ana/layers/0/clip", "outro"), "trocou de clipe");
    rejected(broken("/format", 2), "formato");
    rejected(broken("/entities/ana/request", json{{"state", "sumiu"}, {"duration", 0}, {"smooth", true}}),
             "'sumiu' não existe");
    rejected(broken("/entities/ana/weights", json{{"sumiu", 1}}), "'sumiu' não existe");
    rejected(broken("/entities/ana/weights", json{{"gesto", 2}}), "fora da faixa");
    rejected(broken("/entities/bia", json{{"controller", "nada"}}), "'nada'");

    live.restore(nullptr, catalog);
    check(live.find("ana")->state() == "parado", "save sem animação recomeça");
    live.restore(good, catalog);
    live.step(.5f);
    const auto facts = live.take();
    check(facts.size() == 1 && facts[0].first == "ana" && facts[0].second.marker == "gole", "retoma e entrega");

    const uint32_t old = live.find("ana")->execution();
    live.step(.1f);
    live.bind("ana", catalog.controllers.at("ronda"));
    const auto swapped = live.take();
    check(swapped.size() == 1 && swapped[0].second.kind == EventKind::Interrupted &&
              swapped[0].second.execution == old && live.find("ana")->execution() > old,
          "trocar de controlador interrompe e segue a numeração");
    const uint32_t changed = live.find("ana")->execution();
    const json elsewhere = live.save();
    live.bind("ana", catalog.controllers.at("sede"));
    live.restore(json::parse(elsewhere.dump()), catalog);
    check(live.find("ana")->definition()->id == "ronda" && live.find("ana")->execution() == changed,
          "o controlador trocado volta pelo salvo");
    live.bind("ana", catalog.controllers.at("sede"));
    check(live.find("ana")->execution() == changed + 1, "e a numeração continua de onde estava");

    Controllers unheard;
    unheard.bind("bia", catalog.controllers.at("ronda"));
    for (int i = 0; i < 10; ++i) unheard.step(1.f);
    check(unheard.take().size() == 2, "sem quem retire, os fatos não acumulam");
}
} // namespace

int main() {
    doisNpcs();
    fimDeCicloSemInterromper();
    interrupcoesSeguidas();
    subgrafo();
    vinculos();
    cicloComEspera();
    semAmostras();
    recusas();
    arvoreReta();
    arvorePlana();
    sincronia();
    amostrasDaArvore();
    recusasDaArvore();
    camadas();
    marcadores();
    comandos();
    retomada();
#ifdef VIGILIA_DEVELOPMENT
    inspecaoSemConsumo();
#endif
    std::cout << "ok: árvores 1D e 2D, emenda, continuidade dos pesos, fase comum, sync, interrupção e recusas\n";
    std::cout << "ok: dois NPCs independentes, prioridade e empate, 24 interrupções, subgrafo, vínculos, cópia, ciclo com espera, Automático sem amostras e 10 recusas\n";
}
