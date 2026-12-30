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
    std::cout << "ok: árvores 1D e 2D, emenda, continuidade dos pesos, fase comum, sync, interrupção e recusas\n";
    std::cout << "ok: dois NPCs independentes, prioridade e empate, 24 interrupções, subgrafo, vínculos, cópia, ciclo com espera, Automático sem amostras e 10 recusas\n";
}
