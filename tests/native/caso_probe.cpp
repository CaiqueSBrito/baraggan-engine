// Banco de prova do domínio caso: caderno, conversa, painéis, relógio, resultado e recibos, na sala de targets_probe.cpp e
// sem GPU. A tela só é desenhada no jogo. Compilado e conferido por test_caso_blueprint.py.
#define VENN_BENCH_ONLY
#include "targets_probe.cpp"
#include "../../src/gameplay/case_actions.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/platform/gamepad.hpp"
#include "../../src/blueprint/nodes/caso.hpp"
#include "../../src/gameplay/player_actions.hpp"
#include "../../src/render/renderer.hpp"
#include <SDL3/SDL_surface.h>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <new>
#include <utility>

// Conta toda alocação, também a que a biblioteca padrão faz por dentro.
void* operator new(std::size_t size) {
    ++allocations;
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

// Sem fotografia, o caderno não abre nem grava imagem.
extern "C" SDL_Surface* SDL_LoadPNG(const char*) { return nullptr; }
extern "C" SDL_Surface* SDL_CreateSurfaceFrom(int, int, SDL_PixelFormat, void*, int) { return nullptr; }
extern "C" SDL_Surface* SDL_ConvertSurface(SDL_Surface*, SDL_PixelFormat) { return nullptr; }
extern "C" bool SDL_SavePNG(SDL_Surface*, const char*) { return false; }
extern "C" void SDL_DestroySurface(SDL_Surface*) {}
extern "C" const char* SDL_GetError() { return ""; }

namespace venn {
bool Audio::ui(std::string_view, float) { return true; }
const char* padHint(const char* keyboard, const char*) { return keyboard; }
const char* padKeys(const char* text) { return text; }
const char* padGuide() { return nullptr; }
std::uint64_t Renderer::uploadFeedTexture(std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*) { return 0; }
float Renderer::baseFov() const { return 60; }

struct StoryBench : Bench, Session {
    explicit StoryBench(const Json& plan) : Bench(plan), path(plan.value("arquivo",std::string())) {
        keys.adopt(room.blueprints.get());
        scene.actions = &keys;
        scene.session = this;
        system = openStory(stage());
        scene.domains.push_back(system.get());
    }
    void hurry(double speed, double target) override { times = speed; until = target; }
    void skip(double seconds) override {
        place.seconds += seconds;
        if (place.seconds >= until) hurry(1,never); // Senão `advance` voltaria o relógio para `until`.
    }
    void sky(int index) override { weather = index; }
    void store(const Ticket& ticket, bool saving) override { asked.emplace_back(ticket,saving); }
    std::filesystem::path file() const override { return path; }
    bool pay(std::string_view id, std::string_view receipt, double value) override { return payReceipt(path,id,receipt,value); }
    double fact(std::string_view) const override { return 0; }

    // Um quadro como o de main.cpp: o relógio corre `times` vezes, e os pedidos de gravar e carregar saem no fim.
    void frame() {
        player->circuits(view,dt);
        for (Domain* one : scene.domains) one->advance(dt);
        player->advance(view,{},dt,audio);
        targets.frame(view);
        place.seconds += 12.*dt*(times-1);
        if (place.seconds >= until) {
            place.seconds = until;
            hurry(1,never);
        }
        for (const auto& [ticket, saving] : std::exchange(asked,{})) {
            const std::string problem = saving ? saveSession(path,{*player,view,nullptr}) : loadSession(path,{*player,view,nullptr});
            if (!saving && problem.empty()) {
                player->returned(view);
                return;
            }
            std::array<Value,2> out;
            out[saving].text = problem;
            player->resume(ticket,saving && !problem.empty(),std::span(out).first(saving ? 2 : 1));
        }
    }
    void run(int count) { while (count--) frame(); }
    Json story() const {
        Json out;
        system->save(out);
        return out;
    }
    Json play(const std::string& verb, const Json& with) {
        if (verb == "quadros") return run(with), Json();
        if (verb == "apertar" || verb == "apertar_ja") { // O que uma tecla faz: painel aberto fica com ela; senão, as regras.
            // `apertar_ja` roda só um quadro depois da tecla, sem a folga de `apertar`: a próxima tecla vem no quadro seguinte.
            const int after = verb == "apertar" ? 2 : 1;
            targets.frame(view);
            const CaseAction* action = keys.named(with.get<std::string>());
            if (system->cover() >= Cover::Panel) return system->key(action->key), run(after), Json("painel");
            const ActionId id = PlayerActions::idOf(action->key,action->shift);
            const bool taken = player->request(id,true) || player->request(id,false);
            return run(after), Json(taken);
        }
        if (verb == "tecla") {
            static const std::map<std::string,SDL_Scancode> codes{{"Esc",SDL_SCANCODE_ESCAPE},{"Enter",SDL_SCANCODE_RETURN},
                {"Baixo",SDL_SCANCODE_DOWN},{"Direita",SDL_SCANCODE_RIGHT},{"1",SDL_SCANCODE_1},{"2",SDL_SCANCODE_2},{"3",SDL_SCANCODE_3}};
            const bool taken = system->key(codes.at(with));
            return run(2), Json(taken);
        }
        if (verb == "ficar") { // Em pé em `with[0]`, com o olhar em `with[1]`.
            if (const auto cause = targets.move(targets.player(),the(with[0])); !cause.empty()) throw std::runtime_error(std::string(cause));
            frame();
            look(with[1]);
            return run(2), Json();
        }
        if (verb == "avisar") { // Um evento com nome, como o de outra regra.
            Signal signal{eventNamed("evento.recebido"),{},with.get_ref<const std::string&>(),{}};
            scene.signals.push(signal);
            return run(3), Json();
        }
        if (verb == "hora") return std::fmod(place.now(),86400)/3600;
        if (verb == "vezes") return scene.story->times();
        if (verb == "ceu") return weather;
        if (verb == "caso") return story();
        if (verb == "campo") return story().value(with.get<std::string>(),Json::object());
        if (verb == "caderno") return story().at("caderno").at(with.get<std::string>());
        if (verb == "aberto") return std::ranges::any_of(scene.domains,[&](const Domain* one) { return one->shows(with.get<std::string>()); });
        if (verb == "guia") return keys.guide();
        if (verb == "controle") { // Botão e nome de cada ação no controle, e o que ficou na roda.
            const PadMap map = keys.pad({});
            Json out{{"botoes",Json::object()},{"roda",Json::array()}};
            for (const auto& one : map.buttons) out["botoes"][one.label] = int(one.button);
            for (const auto& page : map.wheel) for (const auto& one : page.choices) out["roda"].push_back(one.label);
            return out;
        }
        if (verb == "alocacoes") { // Do domínio, em `with` quadros.
            const std::size_t before = allocations;
            for (int i = 0; i < with.get<int>(); ++i) system->advance(dt), (void)system->cover();
            return allocations-before;
        }
        if (verb == "esperar_falha") return run(3), Json(player->failure());
        return Bench::play(verb,with);
    }

    PlayerActions keys;
    std::filesystem::path path;
    double times = 1, until = Session::never;
    int weather = -1;
    std::vector<std::pair<Ticket,bool>> asked;
    std::unique_ptr<Domain> system;
};
} // namespace venn

int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    StoryBench bench(plan);
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
