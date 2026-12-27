#include "all.hpp"

#include "../actors.hpp"
#include "../audio.hpp"
#include "../avatar.hpp"
#include "../devices.hpp"
#include "../devices_camera.hpp"
#include "../nodes/criaturas.hpp"
#include "../nodes/energia.hpp"
#include "../nodes/itens.hpp"
#include "../nodes/som.hpp"
#include "../overlay.hpp"
#include "../player_actions.hpp"
#include "../renderer.hpp"
#include "../scene_targets.hpp"
#include "../theme.hpp"

#include <SDL3/SDL_scancode.h>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace venn {
namespace {
using glm::vec3;
using Json = nlohmann::json;
using Kind = Target::Kind;

constexpr vec3 up{0, 1, 0};
constexpr std::string_view hand = "mao", depot = "deposito";
constexpr std::string_view filming = "camera", flat = "armadilha", gun = "espingarda"; // Modelos: o que filma, o que se deita na superfície e a arma do corpo.
constexpr int most = 9999;            // De um item num recipiente que não é a mão.
constexpr float beat = .1f;           // Segundos entre duas olhadas dos aparelhos que vigiam.
constexpr float firmFor = 6, restFor = 4; // Segundos de fôlego com a mira firme, e para o ter de volta.
constexpr float firmShake = .1f;      // Quanto do tremor fica com a mira firme.
constexpr float placeReach = 2.6f;    // Metros até a superfície da prévia da câmera.

// Unidades por item e recipiente. Quem tem zero não aparece.
using Stock = std::map<std::string, std::map<std::string, int, std::less<>>, std::less<>>;

struct Left {
    std::string item, id, group; // `id` no save e em `alvos`; `group`, "item:<item>".
    std::uint32_t serial{};
    std::string_view name;       // O do item, em Room::items.
    vec3 at{}, normal{};         // Na superfície.
    vec3 facing{};               // Horizontal.
    Items::Watch watch;
    float rest{};                // Até poder registrar de novo.
};
struct State {
    Stock stock;
    std::string wielded;
    std::vector<Left> left;
    std::uint32_t serial = 0;
};

vec3 horizontal(vec3 way) {
    way.y = 0;
    return glm::length(way) > .001f ? glm::normalize(way) : vec3(0, 0, 1);
}
// Onde fica a lente: à frente do modelo, que por isso não aparece no próprio quadro.
vec3 lens(const Left& one) { return one.at + one.normal * .03f + one.facing * .08f + up * .04f; }

// A parte do corpo de gente em pé onde este ponto pega. `yaw`: para onde ela olha.
std::string_view partAt(vec3 offset, float yaw, float height) {
    const float tall = offset.y / height;
    const float side = offset.x * std::cos(yaw) - offset.z * std::sin(yaw); // Positivo: a esquerda dela.
    if (tall > .86f) return "Cabeça";
    if (tall > .48f) {
        if (std::abs(side) < .17f) return "Tronco";
        if (tall > .66f) return side > 0 ? "Braço esquerdo" : "Braço direito";
        return side > 0 ? "Antebraço esquerdo" : "Antebraço direito";
    }
    if (tall > .27f) return side > 0 ? "Coxa esquerda" : "Coxa direita";
    return side > 0 ? "Canela esquerda" : "Canela direita";
}

[[noreturn]] void wrong() { throw std::invalid_argument("a parte \"itens\" do arquivo está errada"); }
void need(bool right) { if (!right) wrong(); }
vec3 spot(const Json& in, const char* name) {
    need(in.contains(name));
    const Json& at = in[name];
    need(at.is_array() && at.size() == 3 && std::ranges::all_of(at, [](const Json& metres) {
        return metres.is_number() && std::abs(metres.get<double>()) <= 10000;
    }));
    return {at[0], at[1], at[2]};
}
float amount(const Json& in, const char* name, float low, float high) {
    need(in.contains(name) && in[name].is_number() && in[name] >= low && in[name] <= high);
    return in[name];
}
Json list(vec3 p) { return {p.x, p.y, p.z}; }

class SceneItems final : public Items, public Domain {
public:
    explicit SceneItems(const SceneStage& stage)
        : systems_(stage.systems), player_(stage.player), renderer_(stage.renderer), acoustics_(stage.acoustics),
          audio_(stage.audio), view_(stage.view), targets_(stage.targets), actors_(stage.actors),
          opening_(first()), now_(opening_), hit_(eventNamed("golpe.acertou")), saw_(eventNamed("sensor.registrou")),
          tape_(eventNamed("fita.mudou")), shot_(eventNamed("foto.tirada")) {
        gadgets_.setContext(false, false, false);
        for (const DevicePlacement& one : player_.house().devices)
            devices_.push_back({one.id, one.kind, *targets_.named(one.id), {}, 0});
        plug({});
        targets_.add([this](std::vector<Being>& out) {
            for (const Left& one : now_.left)
                out.push_back({.id = one.id, .name = one.name, .kind = Kind::Placed, .index = one.serial, .serial = one.serial,
                               .feet = lens(one) - up * .1f, .yaw = std::atan2(one.facing.x, one.facing.z), .height = .2f,
                               .radius = .12f, .group = one.group});
        });
        systems_.items = this;
    }
    ~SceneItems() override {
        gadgets_.stopAudio(audio_);
        view_.televisions.clear();
        if (cameras_.photoMode()) view_.zoom = 1;
        if (actors_) actors_->setProps({});
    }

    // Itens.
    bool known(std::string_view item) const override { return def(item); }
    int count(std::string_view item, std::string_view where) const override {
        const auto all = now_.stock.find(item);
        if (all == now_.stock.end()) return 0;
        const auto here = all->second.find(where);
        return here == all->second.end() ? 0 : here->second;
    }
    bool change(std::string_view item, std::string_view where, int amount) override {
        const int total = count(item, where) + amount;
        if (total < 0 || (amount > 0 && total > room(item, where))) return false;
        put(item, where, total);
        return true;
    }
    bool pass(std::string_view item, std::string_view from, std::string_view to, int amount) override {
        if (from == to) return count(item, from) >= amount;
        if (count(item, from) < amount || count(item, to) + amount > room(item, to)) return false;
        put(item, to, count(item, to) + amount);
        put(item, from, count(item, from) - amount);
        return true;
    }
    bool wield(std::string_view item) override {
        if (!item.empty() && !(count(item, hand) > 0 && allowed(item))) return false;
        now_.wielded = item;
        firm_ = false;
        return true;
    }
    std::string_view wielded() const override { return now_.wielded; }
    bool allowed(std::string_view item) const override {
        const auto gear = gearNamed(item);
        return !gear || player_.who().can(*gear);
    }
    void openBag(bool depot) override {
        close();
        bag_ = true;
        atDepot_ = depot;
        row_ = 0;
    }

    // Itens na cena.
    std::string_view placeable(std::string_view item) const override {
        const ItemDef* what = def(item);
        if (!what->model.empty()) return {};
        cause_ = "o item \"" + what->name + "\" não tem modelo para aparecer na cena. Escolha um em Itens do jogo";
        return cause_;
    }
    std::optional<Target> place(std::string_view item, const Target& at) override {
        if (!change(item, hand, -1)) return std::nullopt;
        const vec3 normal = glm::length(at.normal) > .5f ? glm::normalize(at.normal) : up;
        const bool wall = std::abs(normal.y) < .5f;
        now_.left.push_back(set({.item = std::string(item), .serial = ++now_.serial, .at = at.point, .normal = normal,
                                 .facing = horizontal(wall ? normal : view_.forward)}));
        arrange();
        return Target{Kind::Placed, now_.serial, now_.serial};
    }
    bool collect(const Target& placed) override {
        const auto one = std::ranges::find(now_.left, placed.serial, &Left::serial);
        if (!change(one->item, hand, 1)) return false;
        std::erase_if(marks_, [&](const Target& marked) { return same(marked, placed); });
        now_.left.erase(one);
        arrange();
        return true;
    }
    void watch(const Target& placed, Watch watch) override {
        const auto one = std::ranges::find(now_.left, placed.serial, &Left::serial);
        one->watch = std::move(watch);
        one->rest = 0;
    }

    void torch(bool on) override { view_.flashlight = on && player_.who().can(Gear::Flashlight); }
    bool torch() const override { return view_.flashlight; }

    // Golpe.
    void strike(const Blow& blow) override {
        const vec3 forward = glm::normalize(view_.forward), right = glm::normalize(glm::cross(forward, up));
        const vec3 above = glm::cross(right, forward);
        const float phase = 10 * float(view_.time), shake = blow.shake * (firm_ ? firmShake : 1);
        const vec3 aim = forward + shake * (right * std::sin(phase) + above * std::cos(.79f * phase));
        struct Hit { Target who; vec3 at, normal, way; int shots; };
        std::vector<Hit> hits;
        for (int i = 0; i < blow.shots; ++i) {
            // Um no meio e os outros em volta; em carga grande, em dois anéis.
            const float turn = 2 * std::numbers::pi_v<float> * float(i - 1) / float(std::max(1, blow.shots - 1));
            const float wide = i == 0 ? 0 : blow.shots > 9 && i % 2 ? blow.spread * .5f : blow.spread;
            const vec3 way = glm::normalize(aim + wide * (right * std::cos(turn) + above * std::sin(turn)));
            const Aim met = targets_.cast(view_.eye, way, blow.reach);
            if (!met.surface) continue;
            const auto known = std::ranges::find_if(hits, [&](const Hit& one) {
                return met.target ? same(one.who, met.target) : one.who.kind == Kind::Point;
            });
            if (known != hits.end()) ++known->shots;
            else hits.push_back({met.target ? met.target : Target{.kind = Kind::Point, .point = met.point, .normal = met.normal},
                                 met.point, met.normal, way, 1});
        }
        for (const Hit& one : hits) {
            Signal signal{.event = hit_, .about = one.who};
            signal.out[0].target = one.who;
            signal.out[1].target = {.kind = Kind::Point, .point = one.at, .normal = one.normal};
            signal.out[2].text = one.who.kind == Kind::Creature && systems_.beasts ? systems_.beasts->part(one.who, view_.eye, one.way)
                                                                                    : part(one.who, one.at);
            signal.out[3].number = one.shots;
            systems_.signals.push(signal);
        }
        ++shots_;
    }
    void brace(bool firm) override { firm_ = firm && breath_ > .15f; }
    bool braced() const override { return firm_; }
    float breath() const override { return breath_; }
    void reload(float seconds, const Ticket& ticket) override {
        if (waiting_.empty()) {
            reload_ = 0;
            reloadFor_ = seconds;
        }
        waiting_.push_back(ticket);
        firm_ = false;
    }

    // Aparelhos da casa.
    std::optional<Gadget> gadget(const Target& target) const override {
        const House* one = device(target);
        if (!one) return std::nullopt;
        const bool powered = one->kind == DeviceKind::Recorder || (systems_.power->on() && gadgets_.plugged(one->id));
        return Gadget{gadgets_.on(one->id) && powered, powered, gadgets_.carried(one->kind) == one->id};
    }
    std::string_view power(const Target& target, bool on) override {
        return gadgets_.setOn(device(target)->id, on) ? std::string_view{} :
               "o gravador se comanda pela fita. Use Comandar gravador.";
    }
    bool take(const Target& target) override {
        const House& one = *device(target);
        if (gadgets_.carried(one.kind) == one.id) return true;
        const Thing* piece = player_.house().thing(one.id);
        if (!piece->placed || !gadgets_.take(one.id)) return false;
        targets_.show(target, false);
        return true;
    }
    bool rest(const Target& at) override {
        const Target what = held();
        if (!what || !targets_.move(what, at).empty()) return false;
        targets_.show(what, true);
        gadgets_.put(device(what)->id, *targets_.at(what));
        return true;
    }
    Target held() const override {
        for (const House& one : devices_)
            if (gadgets_.carried(one.kind) == one.id) return one.target;
        return {};
    }
    void openControls(const Target& target) override {
        close();
        gadgets_.openPanelFor(device(target)->id, true);
    }
    void openMonitor() override {
        close();
        cameras_.openMonitor();
    }
    bool recorder(const Target& target) const override {
        const House* one = device(target);
        return one && one->kind == DeviceKind::Recorder;
    }
    bool tape(const Target& target, std::string_view command) override {
        gadgets_.select(device(target)->id);
        if (command == "gravar") return gadgets_.startRecording();
        if (command == "tocar") return gadgets_.startPlayback(false);
        if (command == "repetir") return gadgets_.toggleRepeat();
        if (command == "arquivar") return gadgets_.archiveCurrentTape();
        gadgets_.stopTransport();
        return true;
    }

    void viewfinder(bool open) override {
        if (open == cameras_.photoMode()) return;
        if (open) close();
        cameras_.togglePhoto();
    }
    const Photo* photo() const override { return photo_ ? &*photo_ : nullptr; }

    float heat(const Target& target) const override {
        const Machine* machine = player_.blueprintMachine();
        if (machine && target.kind != Kind::Point && machine->in(target, "temperatura", targets_))
            return float(machine->property(targets_.saved(target), "temperatura"));
        if (target.kind == Kind::Player || target.kind == Kind::Npc) return 33;
        if (target.kind == Kind::Creature) return 28;
        const Room& house = player_.house();
        const float air = 20.4f - .12f * targets_.at(target).value_or(vec3(0)).y;
        if (target.kind == Kind::Light) {
            const auto lamp = std::ranges::find(house.lightIds, targets_.saved(target));
            return air + 40 * house.lit(view_, int(lamp - house.lightIds.begin()));
        }
        const auto plugged = gadget(target);
        return plugged && plugged->on ? air + 14 : air;
    }
    void mark(const Target& target, bool on) override {
        recall();
        const auto found = std::ranges::find_if(marks_, [&](const Target& one) { return same(one, target); });
        if (on && found == marks_.end()) marks_.push_back(target);
        else if (!on && found != marks_.end()) marks_.erase(found);
    }

    // O sistema na partida.
    std::string_view key() const override { return "itens"; }
    void advance(float dt) override {
        if (firm_) {
            breath_ -= dt / firmFor;
            if (breath_ <= 0) {
                breath_ = 0;
                firm_ = false;
            }
        } else breath_ = std::min(1.f, breath_ + dt / restFor);
        if (!waiting_.empty() && (reload_ += dt) >= reloadFor_)
            for (const Ticket& one : std::exchange(waiting_, {})) player_.resume(one, 0);
        operate(dt);
        if ((sinceBeat_ += dt) >= beat) {
            look(sinceBeat_);
            sinceBeat_ = 0;
        }
        for (auto clip = cameras_.takeSound(); !clip.empty(); clip = cameras_.takeSound()) audio_.ui(clip, .4f);
    }
    void render(View& view) override {
        if (!devices_.empty()) gadgets_.televisionScreens(view.televisions);
        // A imagem é desenhada depois da névoa; uma tela preta de TV desligada apareceria na frente dela.
        // O vidro do modelo já é escuro, então ela some sem perda.
        std::erase_if(view.televisions, [](const auto& one) { return !one.powered; });
        const Aim* aim = previewing() ? &targets_.aim() : nullptr;
        if (aim && aim->surface && aim->metres < placeReach) {
            const Left there = set({.item = now_.wielded, .at = aim->point, .normal = aim->normal,
                                    .facing = horizontal(aim->wall ? aim->normal : view.forward)});
            cameras_.setPreview(true, {lens(there), there.facing});
        } else cameras_.setPreview(false, {});
        cameras_.capture(renderer_, view, elapsed(), systems_.clock->start() + systems_.clock->now(), !bag_,
                         [this](const CameraSurveillance::Placement& at) { return framed(at); });
        if (auto taken = cameras_.takePhoto()) {
            photo_ = {taken->width, taken->height, std::move(taken->rgba), std::move(taken->caption)};
            Signal signal{.event = shot_, .about = targets_.aim().target};
            signal.out[0].target = targets_.aim().target;
            systems_.signals.push(signal);
        }
    }
    Cover cover() const override {
        if (bag_) return Cover::Pause;
        if (gadgets_.windowOpen() || cameras_.monitorOpen()) return Cover::Panel;
        if (cameras_.photoMode()) return Cover::Finder;
        return !marks_.empty() || previewing() ? Cover::Mark : Cover::None;
    }
    bool key(int code) override {
        if (bag_) return bagKey(code);
        if (gadgets_.windowOpen()) return gadgets_.key(code);
        if (cameras_.monitorOpen()) {
            if (!asks(code, "monitor")) return cameras_.key(code);
            cameras_.closeMonitor();
            return true;
        }
        if (code == SDL_SCANCODE_ESCAPE || asks(code, "photo")) {
            cameras_.cancelPhoto();
            return true;
        }
        if (!asks(code, "fire")) return false;
        cameras_.requestPhoto();
        return true;
    }
    bool panel(std::string_view name, bool open) override {
        if (open || !shows(name)) return false;
        close();
        return true;
    }
    bool shows(std::string_view name) const override {
        return name == "inventario" ? bag_ : name == "aparelho" ? gadgets_.windowOpen() : name == "monitor" && cameras_.monitorOpen();
    }
    void draw(const View& seen) override {
        if (!marks_.empty() && !cameras_.monitorOpen()) drawMarks(seen);
        if (bag_) drawBag();
        gadgets_.draw();
        cameras_.draw();
    }
    void stance(Stance& pose) const override {
        if (const ItemDef* what = def(now_.wielded)) {
            pose.tool = what->model;
            pose.pointing = what->model == "martelo";
        }
        // Entre os itens do jogador, a arma do corpo só aparece empunhada.
        const auto shoots = [&](const ItemDef& one) { return one.model == gun && count(one.id, hand) > 0; };
        if (std::ranges::any_of(player_.house().items, shoots)) pose.armed = pose.tool == gun;
        pose.firstPerson |= cameras_.photoMode() || cameras_.monitorOpen();
        pose.placing |= previewing();
        pose.aiming |= firm_;
        pose.shots = shots_;
        if (!waiting_.empty()) pose.reload = std::min(1.f, reload_ / reloadFor_);
    }

    void save(Json& out) const override {
        if (now_.stock != opening_.stock)
            for (const ItemDef& one : player_.house().items) {
                Json counts = Json::object();
                if (const auto all = now_.stock.find(one.id); all != now_.stock.end())
                    for (const auto& [where, many] : all->second) counts[where] = many;
                if (!counts.empty()) out["itens"][one.id] = std::move(counts);
            }
        if (now_.stock != opening_.stock && !out.contains("itens")) out["itens"] = Json::object();
        if (!now_.wielded.empty()) out["equipado"] = now_.wielded;
        for (const Left& one : now_.left) {
            Json saved{{"id", one.serial}, {"item", one.item}, {"posicao", list(one.at)}, {"normal", list(one.normal)},
                       {"frente", list(one.facing)}};
            if (one.watch.reach > 0)
                saved["vigia"] = {{"grupo", one.watch.group}, {"alcance", one.watch.reach}, {"intervalo", one.watch.every},
                                  {"angulo", one.watch.degrees}, {"movimento", one.watch.motion}, {"espera", one.rest}};
            out["colocados"].push_back(std::move(saved));
        }
        if (now_.serial) out["proximo"] = now_.serial;
        for (const auto& id : restored_) out["destaques"].push_back(id);
        for (const Target& one : marks_)
            if (auto id = targets_.saved(one); !id.empty()) out["destaques"].push_back(std::move(id));
        if (!devices_.empty()) out["aparelhos"] = gadgets_.save();
        if (!cameras_.empty()) out["cameras"] = cameras_.save();
    }
    void check(const Json& in) const override {
        read(in);
        try {
            if (in.contains("aparelhos")) {
                Devices trial;
                trial.setDevices(player_.house().devices);
                trial.load(in["aparelhos"]);
            }
            if (in.contains("cameras")) CameraSurveillance(false).load(in["cameras"]);
        } catch (const std::runtime_error& cause) {
            throw std::invalid_argument(cause.what());
        }
    }
    void load(const Json& in) override {
        gadgets_.stopAudio(audio_);
        close();
        now_ = in.is_null() ? opening_ : read(in);
        waiting_.clear();
        firm_ = false;
        breath_ = 1;
        photo_.reset();
        paces_.clear();
        marks_.clear();
        restored_ = in.is_object() ? in.value("destaques", std::vector<std::string>{}) : std::vector<std::string>{};
        plug(in.is_object() ? in.value("aparelhos", Json()) : Json());
        CameraSurveillance cameras(false);
        if (in.is_object() && in.contains("cameras")) cameras.load(in["cameras"]);
        cameras_.adopt(std::move(cameras));
        arrange();
    }

private:
    struct House {
        std::string id;
        DeviceKind kind{};
        Target target;
        std::string_view tape; // A situação da fita já contada em fita.mudou.
        std::size_t archived{};
    };
    struct Pace { Target who; vec3 at; float speed; unsigned beat; };

    const ItemDef* def(std::string_view item) const {
        const auto& all = player_.house().items;
        const auto found = std::ranges::find(all, item, &ItemDef::id);
        return found == all.end() ? nullptr : &*found;
    }
    // Quantos cabem ali. A mão não leva o que o personagem não sabe carregar.
    int room(std::string_view item, std::string_view where) const {
        return where != hand ? most : allowed(item) ? def(item)->limit : 0;
    }
    void put(std::string_view item, std::string_view where, int total) {
        auto all = now_.stock.find(item);
        if (total == 0) {
            if (all != now_.stock.end())
                if (const auto here = all->second.find(where); here != all->second.end()) all->second.erase(here);
            if (all != now_.stock.end() && all->second.empty()) now_.stock.erase(all);
            if (where == hand && now_.wielded == item) wield({});
            return;
        }
        if (all == now_.stock.end()) all = now_.stock.try_emplace(std::string(item)).first;
        all->second.insert_or_assign(std::string(where), total);
    }
    State first() const {
        State out;
        for (const ItemDef& one : player_.house().items)
            if (const auto gear = gearNamed(one.id); gear && player_.who().starts[size_t(*gear)] && player_.who().can(*gear))
                out.stock[one.id][std::string(hand)] = 1;
        return out;
    }
    // Preenche o que se deduz do item e do número.
    Left set(Left one) const {
        one.id = std::to_string(one.serial);
        one.group = "item:" + one.item;
        one.name = def(one.item)->name;
        return one;
    }
    // Depois de mudar os itens da cena: o que aparece, o que se mira e o que filma.
    void arrange() {
        props_.clear();
        std::vector<CameraSurveillance::Placement> installed;
        for (const Left& one : now_.left) {
            const std::string_view model = def(one.item)->model;
            if (model == filming) installed.push_back({lens(one), one.facing});
            const bool lying = model == flat, wall = std::abs(one.normal.y) < .5f;
            const vec3 top = lying ? one.normal : up;
            const vec3 front = !lying ? one.facing : wall ? up : one.facing;
            const float out = lying ? .003f : wall ? .03f : one.normal.y > 0 ? .035f : .08f;
            props_.push_back({model, one.at + one.normal * out, glm::quat_cast(glm::mat3(glm::cross(top, front), top, front))});
        }
        cameras_.reconcile(installed);
        targets_.changed();
        if (actors_) actors_->setProps(props_);
    }

    std::string_view part(const Target& who, vec3 at) const {
        if (who.kind != Kind::Npc) return {};
        const auto npc = std::ranges::find(player_.npcs(), targets_.saved(who), &PlacedActor::id);
        if (npc == player_.npcs().end() || npc->motion == ResidentMotion::Fall) return "Tronco";
        const Body box = player_.volume(*player_.house().thing(npc->id));
        return partAt(at - npc->feet, npc->yaw, box.top - box.bottom);
    }

    const House* device(const Target& target) const {
        const auto found = std::ranges::find_if(devices_, [&](const House& one) { return same(one.target, target); });
        return found == devices_.end() ? nullptr : &*found;
    }
    // Os aparelhos da planta, com o que o arquivo guardou deles.
    void plug(const Json& saved) {
        if (devices_.empty()) return;
        gadgets_ = Devices();
        gadgets_.setContext(false, false, false);
        gadgets_.setDevices(player_.house().devices);
        for (const House& one : devices_)
            if (one.kind == DeviceKind::Television) gadgets_.setOn(one.id, false);
        if (!saved.is_null()) gadgets_.load(saved);
        for (House& one : devices_) {
            one.tape = gadgets_.tape(one.id);
            one.archived = gadgets_.archived(one.id);
        }
    }
    void operate(float dt) {
        if (devices_.empty()) return;
        for (const House& one : devices_)
            if (gadgets_.carried(one.kind) != one.id)
                if (const auto at = targets_.at(one.target); at && *at != gadgets_.base(one.id)) gadgets_.put(one.id, *at);
        const bool recording = std::ranges::any_of(devices_, [&](const House& one) { return gadgets_.tape(one.id) == "gravando"; });
        if (recording && systems_.sounds)
            for (const auto& noise : systems_.sounds->noises())
                gadgets_.recordEvent(Devices::CueKind::Impact, noise.at, noise.strength, "Ruído");
        const Machine* machine = player_.blueprintMachine();
        const auto people = machine ? machine->npcs() : std::span<const NpcState>{};
        talking_.resize(people.size());
        for (std::size_t i = 0; i < people.size(); ++i) {
            const bool speaks = recording && people[i].speechRemaining > 0 && people[i].speech;
            if (speaks && !talking_[i])
                gadgets_.recordEvent(Devices::CueKind::Voice, people[i].feet + up * 1.5f, .65f, "Voz");
            talking_[i] = speaks;
        }
        gadgets_.advance(acoustics_, view_, elapsed(), audio_, dt, systems_.power->on());
        for (House& one : devices_) {
            if (one.kind != DeviceKind::Recorder) continue;
            const auto tape = gadgets_.tape(one.id);
            const auto archived = gadgets_.archived(one.id);
            if (std::exchange(one.archived, archived) < archived) told(one, "arquivada");
            if (std::exchange(one.tape, tape) != tape) told(one, tape);
        }
    }
    void told(const House& one, std::string_view what) {
        Signal signal{.event = tape_, .about = one.target};
        signal.out[0].target = one.target;
        signal.out[1].text = what;
        systems_.signals.push(signal);
    }

    // Os itens que vigiam olham em volta. `passed`: segundos desde a última vez.
    void look(float passed) {
        recall();
        std::erase_if(marks_, [&](const Target& one) { return !targets_.at(one); });
        ++beat_;
        for (Left& one : now_.left) {
            if (one.watch.reach <= 0) continue;
            one.rest -= passed;
            const Target self{Kind::Placed, one.serial, one.serial};
            bool any = false;
            each(one.watch.group, [&](const Target& who) {
                if (same(who, self)) return;
                const float speed = one.watch.motion > 0 ? pace(who, passed) : 0;
                if (one.rest > 0 || speed < one.watch.motion) return;
                // Até o corpo, e não até o peito: o que está no chão pega quem pisa ao lado.
                const auto foot = targets_.at(who), chest = targets_.middle(who);
                if (!foot || !chest) return;
                const vec3 eye = lens(one);
                const float away = glm::distance(eye, {chest->x, std::clamp(eye.y, std::min(foot->y, chest->y), std::max(foot->y, chest->y)), chest->z});
                if (away > one.watch.reach || !targets_.sees(self, who, std::numeric_limits<float>::max(), one.watch.degrees)) return;
                Signal signal{.event = saw_, .filter = one.item, .about = who};
                signal.out[0].target = self;
                signal.out[1].target = who;
                signal.out[2].number = away;
                systems_.signals.push(signal);
                any = true;
            });
            if (any) one.rest = one.watch.every;
        }
        std::erase_if(paces_, [&](const Pace& one) { return one.beat != beat_; });
    }
    // Os destaques do arquivo, na primeira vez em que alguém precisa deles: a cena toda já voltou.
    void recall() {
        if (restored_.empty()) return;
        for (const auto& id : std::exchange(restored_, {}))
            if (const auto target = targets_.named(id)) marks_.push_back(*target);
    }
    // Quem pertence ao grupo, do sistema ou de uma propriedade do autor.
    void each(std::string_view group, const std::function<void(const Target&)>& visit) const {
        targets_.each(group, visit);
        const Machine* machine = player_.blueprintMachine();
        for (const Thing& one : player_.house().things)
            if (const auto target = targets_.named(one.id); !targets_.in(*target, group) && machine->in(*target, group, targets_))
                visit(*target);
    }
    float pace(const Target& who, float passed) {
        const vec3 at = targets_.at(who).value_or(vec3(0));
        const auto found = std::ranges::find_if(paces_, [&](const Pace& one) { return same(one.who, who); });
        if (found == paces_.end()) {
            paces_.push_back({who, at, 0, beat_});
            return 0;
        }
        if (found->beat != beat_) *found = {who, at, glm::distance(at, found->at) / passed, beat_};
        return found->speed;
    }

    double elapsed() const { return systems_.clock->now(); }
    bool previewing() const {
        const ItemDef* what = def(now_.wielded);
        return what && what->model == filming && !bag_ && !cameras_.photoMode() && !cameras_.monitorOpen();
    }
    // Quem a câmera posta em `at` enquadra; vazio: ninguém.
    std::string framed(const CameraSurveillance::Placement& at) const {
        const auto one = std::ranges::find_if(now_.left, [&](const Left& left) { return glm::distance(lens(left), at.position) < .03f; });
        if (one == now_.left.end()) return {};
        const Target self{Kind::Placed, one->serial, one->serial};
        std::string name;
        for (const std::string_view group : {"criatura", "npc", "jogador"})
            targets_.each(group, [&](const Target& who) {
                if (name.empty() && targets_.sees(self, who, 12, 100)) name = targets_.name(who);
            });
        return name;
    }

    // A tecla que abriu também fecha.
    bool asks(int code, std::string_view action) const {
        return systems_.actions->find(action) == PlayerActions::idOf(SDL_Scancode(code), false);
    }
    void close() {
        bag_ = false;
        gadgets_.closePanel();
        cameras_.closeMonitor();
        cameras_.cancelPhoto();
    }

    // Os itens que a tela lista: os que existem em algum dos dois lugares.
    std::vector<const ItemDef*> listed() const {
        std::vector<const ItemDef*> out;
        for (const ItemDef& one : player_.house().items)
            if (count(one.id, hand) > 0 || count(one.id, depot) > 0) out.push_back(&one);
        return out;
    }
    bool bagKey(int code) {
        const auto rows = listed();
        const int last = int(rows.size()) - 1;
        row_ = std::clamp(row_, 0, std::max(0, last));
        if (code == SDL_SCANCODE_ESCAPE || asks(code, "inventory")) bag_ = false;
        else if (code == SDL_SCANCODE_UP) row_ = std::max(0, row_ - 1);
        else if (code == SDL_SCANCODE_DOWN) row_ = std::max(0, std::min(last, row_ + 1));
        else if (last >= 0 && atDepot_ && code == SDL_SCANCODE_RIGHT) pass(rows[size_t(row_)]->id, depot, hand, 1);
        else if (last >= 0 && atDepot_ && code == SDL_SCANCODE_LEFT) pass(rows[size_t(row_)]->id, hand, depot, 1);
        else if (last >= 0 && (code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_KP_ENTER)) toggle(rows[size_t(row_)]->id);
        return true;
    }
    void toggle(std::string_view item) { wield(now_.wielded == item ? std::string_view{} : item); }
    void drawBag() {
        const ImGuiViewport& screen = *ImGui::GetMainViewport();
        const ImVec2 size{std::min(680.f, screen.WorkSize.x - 32), std::min(520.f, screen.WorkSize.y - 32)};
        ImGui::SetNextWindowPos({screen.WorkPos.x + (screen.WorkSize.x - size.x) * .5f, screen.WorkPos.y + (screen.WorkSize.y - size.y) * .5f});
        ImGui::SetNextWindowSize(size);
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNavInputs;
        bool open = true;
        if (ImGui::Begin(atDepot_ ? "Inventário e depósito###venn_bag" : "Inventário###venn_bag", &open, flags)) {
            const ItemDef* held = def(now_.wielded);
            ImGui::Text("Empunhado: %s", held ? held->name.c_str() : "nada");
            ImGui::PushStyleColor(ImGuiCol_Text, theme::textMuted);
            ImGui::TextWrapped("%s", atDepot_ ? "Setas: escolher, retirar e guardar · Enter: empunhar · Esc: fechar"
                                              : "Setas: escolher · Enter: empunhar · Esc: fechar. Para retirar ou guardar, vá até o depósito.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            const auto rows = listed();
            if (rows.empty()) ImGui::TextUnformatted("Você não tem nenhum item.");
            else if (ImGui::BeginTable("itens", atDepot_ ? 4 : 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Na mão", ImGuiTableColumnFlags_WidthFixed);
                if (atDepot_) ImGui::TableSetupColumn("No depósito", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableSetupColumn("##acoes", ImGuiTableColumnFlags_WidthFixed);
                ImGui::TableHeadersRow();
                row_ = std::clamp(row_, 0, int(rows.size()) - 1);
                for (int i = 0; i < int(rows.size()); ++i) {
                    const ItemDef& one = *rows[size_t(i)];
                    const int mine = count(one.id, hand), stored = count(one.id, depot);
                    ImGui::PushID(i);
                    ImGui::TableNextRow();
                    if (i == row_) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(theme::frameActive));
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(one.name.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", mine);
                    if (atDepot_) {
                        ImGui::TableNextColumn();
                        ImGui::Text("%d", stored);
                    }
                    ImGui::TableNextColumn();
                    if (atDepot_) {
                        ImGui::BeginDisabled(stored == 0 || mine >= room(one.id, hand));
                        if (ImGui::Button("Retirar")) pass(one.id, depot, hand, 1);
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                        ImGui::BeginDisabled(mine == 0);
                        if (ImGui::Button("Guardar")) pass(one.id, hand, depot, 1);
                        ImGui::EndDisabled();
                        ImGui::SameLine();
                    }
                    ImGui::BeginDisabled(mine == 0);
                    if (ImGui::Button(now_.wielded == one.id ? "Soltar" : "Empunhar")) toggle(one.id);
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }
        ImGui::End();
        if (!open) bag_ = false;
    }
    void drawMarks(const View& seen) const {
        const ImGuiViewport& screen = *ImGui::GetMainViewport();
        const float fov = 2 * glm::degrees(std::atan(std::tan(glm::radians(renderer_.baseFov()) * .5f) / seen.zoom));
        const Overlay over(seen.eye, seen.forward, fov, {screen.Pos, screen.Size});
        for (const Target& one : marks_) {
            const auto at = targets_.middle(one);
            if (!at) continue;
            const vec3 way = *at - view_.eye;
            const float away = glm::length(way);
            const Aim met = targets_.cast(view_.eye, way / away, away + .05f);
            if (met.surface && !same(met.target, one) && met.metres < away - .1f) continue;
            if (ImVec2 point; over.project(*at, point)) {
                const float size = std::clamp(18 * screen.Size.y / 900, 12.f, 30.f);
                over.list.AddCircle(point, size, IM_COL32(8, 15, 23, 200), 0, 5);
                over.list.AddCircle(point, size, IM_COL32(117, 255, 186, 235), 0, 2);
            }
        }
    }

    State read(const Json& in) const {
        need(in.is_object());
        State out;
        out.stock = opening_.stock;
        const auto exists = [&](const std::string& item) -> const std::string& {
            if (!def(item)) throw std::invalid_argument("o item \"" + item + "\" não existe mais neste jogo");
            return item;
        };
        if (const auto items = in.find("itens"); items != in.end()) {
            need(items->is_object());
            out.stock.clear();
            for (const auto& [item, places] : items->items()) {
                need(places.is_object() && !places.empty());
                for (const auto& [where, many] : places.items()) {
                    need(many.is_number_integer() && many >= 1 && many <= most);
                    out.stock[exists(item)][where] = many;
                }
            }
        }
        if (const auto held = in.find("equipado"); held != in.end()) {
            need(held->is_string());
            out.wielded = exists(*held);
            const auto all = out.stock.find(out.wielded);
            need(all != out.stock.end() && all->second.contains(hand));
        }
        if (const auto next = in.find("proximo"); next != in.end()) {
            need(next->is_number_unsigned() && *next <= 1'000'000'000u);
            out.serial = *next;
        }
        if (const auto left = in.find("colocados"); left != in.end()) {
            need(left->is_array());
            for (const Json& saved : *left) {
                need(saved.is_object() && saved.contains("item") && saved["item"].is_string() && saved.contains("id") &&
                     saved["id"].is_number_unsigned() && saved["id"] >= 1u && saved["id"] <= out.serial);
                Left one{.item = exists(saved["item"]), .serial = saved["id"], .at = spot(saved, "posicao"),
                         .normal = spot(saved, "normal"), .facing = spot(saved, "frente")};
                need(std::abs(glm::length(one.normal) - 1) < .01f && std::abs(glm::length(one.facing) - 1) < .01f &&
                     std::abs(one.facing.y) < .01f);
                need(!std::ranges::contains(out.left, one.serial, &Left::serial));
                if (const auto watch = saved.find("vigia"); watch != saved.end()) {
                    need(watch->is_object() && watch->contains("grupo") && (*watch)["grupo"].is_string());
                    one.watch = {(*watch)["grupo"], amount(*watch, "alcance", 0, 100), amount(*watch, "intervalo", .1f, 3600),
                                 amount(*watch, "angulo", 1, 360), amount(*watch, "movimento", 0, 50)};
                    one.rest = amount(*watch, "espera", -1e6f, 3600);
                }
                out.left.push_back(set(std::move(one)));
            }
        }
        if (const auto marks = in.find("destaques"); marks != in.end())
            need(marks->is_array() && std::ranges::all_of(*marks, &Json::is_string));
        return out;
    }

    Systems& systems_;
    Exploration& player_;
    Renderer& renderer_;
    Acoustics& acoustics_;
    Audio& audio_;
    View& view_;
    SceneTargets& targets_;
    Actors* actors_;
    State opening_, now_; // Como a partida começa, e como está.
    EventId hit_, saw_, tape_, shot_;
    std::vector<PropPose> props_;
    std::vector<Pace> paces_;
    unsigned beat_{};
    float sinceBeat_{};
    std::vector<Target> marks_;
    std::vector<std::string> restored_; // Destaques do arquivo, até a cena toda voltar.
    mutable std::string cause_;

    bool firm_ = false;
    float breath_ = 1;
    unsigned shots_{};
    float reload_{}, reloadFor_{};
    std::vector<Ticket> waiting_;

    Devices gadgets_;
    std::vector<House> devices_;
    std::vector<std::uint8_t> talking_; // Quem falava no último quadro, com alguma fita a gravar.
    CameraSurveillance cameras_{false};
    std::optional<Photo> photo_;

    bool bag_ = false, atDepot_ = false;
    int row_{};
};

} // namespace

std::unique_ptr<Domain> openItems(const SceneStage& stage) { return std::make_unique<SceneItems>(stage); }

} // namespace venn
