// Banco de prova dos sistemas de itens e de som: domains/itens.cpp e domains/som.cpp de verdade, com os aparelhos, as
// câmeras e a máquina de blueprints, na sala sintética de targets_probe.cpp, sem GPU nem som. Roteiro JSON pela entrada
// padrão, com os passos de lá e os daqui. Compilado e conferido por test_itens.py.
#include "../../src/actors/actors.hpp"
#include "../../src/audio/acoustics.hpp"
#include "../../src/gameplay/case_actions.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/blueprint/nodes/energia.hpp"
#include "../../src/blueprint/nodes/itens.hpp"
#include "../../src/blueprint/nodes/som.hpp"
#include "../../src/gameplay/player_actions.hpp"
#include "fake_renderer.hpp"
#include "../../src/world/studio.hpp"
#include <cstdlib>
#include <new>

// De targets_probe.cpp servem a sala e os passos. A tabela de aparelhos, aqui, é a de devices.cpp.
#define VENN_BENCH_ONLY
#define deviceKind anyDevice
#include "targets_probe.cpp"
#undef deviceKind

// Toda memória pedida com `new`, também a de dentro da biblioteca padrão.
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // Os três vão sempre juntos, por malloc e free.
void* operator new(std::size_t size) {
    ++allocations;
    if (void* memory = std::malloc(size)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

static Json heardClips = Json::array();
static std::map<int, std::pair<std::string, float>> loops; // Laço que toca: som e volume.

namespace venn {
void Audio::effect(int kind, glm::vec3, float) { heardClips.push_back(std::string(effectNames[std::size_t(kind)])); }
bool Audio::has(std::string_view) const { return true; }
bool Audio::play(std::string_view clip, glm::vec3, float, float) { return heardClips.push_back(clip), true; }
bool Audio::ui(std::string_view clip, float) { return heardClips.push_back(clip), true; }
int Audio::loop(std::string_view clip, glm::vec3, bool) {
    static int last = 0;
    loops[++last] = {std::string(clip),0};
    return last;
}
bool Audio::setLoop(int id, float level, float, glm::vec3) {
    const auto found = loops.find(id);
    if (found == loops.end()) return false;
    found->second.second = level;
    return true;
}
void Audio::stopLoop(int id) { loops.erase(id); }

// O texto das telas, que ninguém desenha.
const char* padHint(const char* text) { return text; }
const char* padHint(const char* text, const char*) { return text; }
const char* padKeys(const char* text) { return text; }
} // namespace venn

namespace {
struct Mains final : Power {
    bool on() const override { return live; }
    void set(bool on) override { live = on; }
    bool live = true;
};

// Ouve os sinais no lugar das regras, no quadro em que saem.
struct Ears final : Domain {
    explicit Ears(Bench& all) : bench(all) {}
    std::string_view key() const override { return "ouvidos"; }
    void save(Json&) const override {}
    void check(const Json&) const override {}
    void load(const Json&) override {}
    void advance(float passed) override {
        seconds += passed;
        while (const Signal* one = bench.scene.signals.next()) {
            const auto who = [&](int pin) {
                const Target& target = one->out[std::size_t(pin)].target;
                return target.kind == Target::Kind::Point ? list(target.point) : Json(bench.targets.saved(target));
            };
            if (one->event == hit)
                heard.push_back({{"alvo",who(0)},{"ponto",who(1)},{"parte",one->out[2].text},{"projeteis",one->out[3].number}});
            else if (one->event == saw)
                heard.push_back({{"aparelho",who(0)},{"quem",who(1)},{"metros",one->out[2].number},{"item",one->filter},{"quando",seconds}});
            else throw std::runtime_error("sinal inesperado");
        }
        bench.scene.signals.clear();
    }
    Bench& bench;
    const EventId hit = eventNamed("golpe.acertou"), saw = eventNamed("sensor.registrou");
    double seconds = 0;
    Json heard = Json::array();
};

// `ouvir`: os sinais ficam em "sinais", e nenhuma regra os recebe. `leva`: o que o personagem sabe carregar.
struct ItemsBench : Bench {
    explicit ItemsBench(const Json& plan) : Bench(plan) {
        scene.power = &mains;
        scene.actions = &keys;
        if (plan.contains("elenco")) actors.emplace(plan.at("elenco").get<std::string>());
        if (const auto carries = plan.find("leva"); carries != plan.end() || plan.contains("primeira")) {
            Playable who = player->who();
            who.firstPerson = plan.value("primeira", false);
            if (carries != plan.end()) {
                who.carries.reset();
                for (const Json& one : *carries) who.carries.set(std::size_t(*gearNamed(one.get_ref<const std::string&>())));
            }
            player->become(who);
        }
        listens = plan.value("ouvir",false);
    }
    virtual ~ItemsBench() { while (!opened.empty()) opened.pop_back(); }

    void open(std::initializer_list<OpenDomain> openers, DustEffects* dust = nullptr, const std::filesystem::path* package = nullptr) {
        for (const OpenDomain make : openers) {
            auto context = stage(&renderer,&acoustics,dust,package);
            if (actors) context.actors = &*actors;
            opened.push_back(make(context));
            scene.domains.push_back(opened.back().get());
            if (opened.back()->key() == "itens") desk = opened.back().get();
        }
        if (listens) scene.domains.push_back(&ears);
    }
    virtual void pass(int count) {
        for (int i = 0; i < count; ++i) {
            frames(1);
            desk->render(view);
        }
    }
    // Como main.cpp: o painel aberto, as regras acima de 100, o uso da casa e as outras regras.
    std::string press(const CaseAction& one) {
        Domain& items = *desk;
        const Cover cover = items.cover();
        if (cover >= Cover::Finder && (items.key(one.key) || cover >= Cover::Panel)) return "painel";
        if (cover >= Cover::Finder) return "";
        const ActionId action = PlayerActions::idOf(one.key,one.shift);
        if (player->request(action,true)) return "regra";
        if (one.key == SDL_SCANCODE_E && !one.shift && player->usable()) return player->interact(), "casa";
        return player->request(action,false) ? "regra" : "";
    }
    virtual Json play(const std::string& verb, const Json& with) {
        Items& items = *scene.items;
        const auto text = [&](std::size_t i) -> const std::string& { return with[i].get_ref<const std::string&>(); };
        if (verb == "quadros") return pass(with), Json();
        if (verb == "ir") { // Põe o jogador em pé num ponto e o faz olhar para outro.
            if (const auto cause = targets.move(targets.player(),the(with[0])); !cause.empty()) throw std::runtime_error(std::string(cause));
            pass(1);
            look(with[1]);
            pass(1);
            return {};
        }
        if (verb == "apertar") {
            Json out = press(*findAction(with.get_ref<const std::string&>()));
            pass(1);
            return out;
        }
        if (verb == "tecla") return desk->key(with); // Do painel aberto, pelo número da SDL.
        if (verb == "painel") {
            for (const char* name : {"inventario","aparelho","monitor"}) if (desk->shows(name)) return name;
            return desk->cover() == Cover::Finder ? "visor" : "";
        }
        if (verb == "energia") return mains.live = with, Json();
        if (verb == "avisos") return std::exchange(place.shown,Json::array());
        if (verb == "sons") return std::exchange(heardClips,Json::array());
        if (verb == "lacos") {
            Json out = Json::array();
            for (const auto& [id,one] : loops) out.push_back({one.first,one.second});
            return out;
        }
        if (verb == "ruido") return scene.sounds->noise(the(with[0]),with[1]), Json();
        if (verb == "lanterna") return view.flashlight;
        if (verb == "firme") return items.braced();
        if (verb == "clipes-arma") {
            const bool first = player->who().firstPerson;
            return {actors->weaponDuration(BaneMotion::Recoil, first), actors->weaponDuration(BaneMotion::Pump, first),
                    actors->weaponDuration(BaneMotion::Reload1, first)};
        }
        if (verb == "gesto-arma") {
            const WeaponGesture gesture = items.weaponGesture();
            switch (gesture.action) {
            case BaneMotion::Recoil: return "recuo";
            case BaneMotion::Pump: return "bombeada";
            case BaneMotion::Reload1: return "recarga";
            default: return "livre";
            }
        }
        if (verb == "destaques") {
            Json state;
            desk->save(state);
            return state.is_null() ? Json::array() : state.value("destaques",Json::array());
        }
        if (verb == "foto") return items.photo() ? Json{items.photo()->width,items.photo()->height,items.photo()->rgba.size()} : Json();
        if (verb == "aparelho") {
            const auto now = *items.gadget(the(with));
            return {{"ligado",now.on},{"energia",now.powered},{"nas_maos",now.held}};
        }
        if (verb == "ligar") return items.power(the(with[0]),with[1]), Json();
        if (verb == "dar") return items.change(text(0),text(1),with[2]);
        if (verb == "passar") return items.pass(text(0),text(1),text(2),with[3]);
        if (verb == "empunhar") return items.wield(with.get_ref<const std::string&>());
        if (verb == "colocar") { // Vazio: faltou unidade.
            const auto placed = items.place(text(0),{.kind = Target::Kind::Point,.point = spot(with[1]),.normal = spot(with[2])});
            return placed ? targets.saved(*placed) : "";
        }
        if (verb == "recolher") return items.collect(the(with));
        if (verb == "vigiar") {
            const Json& how = with[1];
            return items.watch(the(with[0]),{how.at("grupo"),how.at("alcance"),how.at("intervalo"),how.at("angulo"),how.at("movimento")}), Json();
        }
        if (verb == "golpe") return items.strike({with.at("alcance"),with.at("projeteis"),with.at("abertura")}), pass(1), Json();
        if (verb == "itens") {
            Json out{{"empunhado",items.wielded()},{"quantos",Json::object()},{"colocados",Json::object()}};
            for (const ItemDef& one : room.items) {
                for (const char* where : {"mao","deposito","arma"})
                    if (const int many = items.count(one.id,where)) out["quantos"][one.id][where] = many;
                targets.each("item:"+one.id,[&](const Target& placed) {
                    out["colocados"][targets.saved(placed)] = {{"item",one.id},{"lugar",list(*targets.at(placed))}};
                });
            }
            return out;
        }
        if (verb == "sinais") return std::exchange(ears.heard,Json::array());
        if (verb == "contar") return std::exchange(ears.heard,Json::array()).size();
        if (verb == "andar") { // Em linha reta, um passo por quadro.
            const Target who = the(with[0]);
            const glm::vec3 from = *targets.at(who), way = spot(with[1])-from;
            const int steps = int(std::lround(with[2].get<float>()/dt));
            for (int i = 1; i <= steps; ++i) {
                if (const auto cause = targets.move(who,{.kind = Target::Kind::Point,.point = from+way*(float(i)/float(steps))}); !cause.empty())
                    throw std::runtime_error(std::string(cause));
                pass(1);
            }
            return {};
        }
        if (verb == "alocacoes") { // O que os dois sistemas pedem de memória nestes quadros.
            std::size_t made = 0;
            for (int i = 0; i < with.get<int>(); ++i) {
                targets.frame(view);
                const std::size_t before = allocations;
                for (const auto& one : opened) one->advance(dt);
                desk->render(view);
                made += allocations-before;
            }
            return made;
        }
        return Bench::play(verb,with);
    }

    Mains mains;
    PlayerActions keys;
    Renderer renderer{nullptr,nullptr,false};
    Acoustics acoustics{room};
    Ears ears{*this};
    std::optional<Actors> actors;
    std::vector<std::unique_ptr<Domain>> opened;
    Domain* desk{}; // O sistema de itens, entre os abertos.
    bool listens{};
};
} // namespace

#ifndef VENN_ITEMS_BENCH_ONLY
int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    ItemsBench bench(plan);
    bench.open({openItems,openSounds});
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
#endif
