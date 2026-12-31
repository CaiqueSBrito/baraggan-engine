#include "all.hpp"
#include "../../gameplay/snapshot.hpp"

#include "../../actors/actors.hpp"
#include "../../audio/audio.hpp"
#include "../../animation/avatar.hpp"
#include "../../gameplay/devices.hpp"
#include "../../gameplay/devices_camera.hpp"
#include "../../ui/dossier.hpp"
#include "../../platform/gamepad.hpp"
#include "../nodes/caso.hpp"
#include "../nodes/criaturas.hpp"
#include "../nodes/energia.hpp"
#include "../nodes/itens.hpp"
#include "../nodes/som.hpp"
#include "../nodes/tela.hpp"
#include "../../ui/overlay.hpp"
#include "../../gameplay/player_actions.hpp"
#include "../../render/renderer.hpp"
#include "../../gameplay/scene_targets.hpp"
#include "../../ui/field_sheet.hpp"
#include "../../ui/game_art.hpp"

#include <SDL3/SDL_scancode.h>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <list>
#include <map>
#include <numbers>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace venn {
namespace {
using glm::vec3;
using Json = nlohmann::json;
using Kind = Target::Kind;

constexpr vec3 up{0, 1, 0};
constexpr std::string_view tapeItem = "gravador"; // Quem tem uma unidade dele leva o gravador portátil.
constexpr std::string_view filming = "camera", flat = "armadilha", gun = "espingarda"; // Modelos: o que filma, o que se deita na superfície e a arma do corpo.
constexpr int most = 9999;            // De um item num recipiente que não é a mão.
constexpr float beat = .1f;           // Segundos entre duas olhadas dos aparelhos que vigiam.
constexpr float wallDepth = .015f;    // Metros da superfície até o ponto do golpe, já dentro da parede.
constexpr float placeReach = 2.6f;    // Metros até a superfície da prévia da câmera.
constexpr float wallGap = .24f, dropLimit = 3; // Metros entre a parede e o aparelho apoiado diante dela, e até o piso dele.
constexpr float noticeFor = 6;        // Segundos dos avisos do inventário na tela.

// Unidades por item e recipiente. Quem tem zero não aparece.
using Stock = std::map<std::string, std::map<std::string, int, std::less<>>, std::less<>>;

struct Left {
    std::string item, id, group; // `id` no save e em `alvos`; `group`, "item:<item>".
    std::uint32_t serial{};
    std::string_view name;       // O do item, em Room::items.
    bool visible = true;         // O do item.
    vec3 at{}, normal{};         // Na superfície; o invisível, já afastado dela, onde fica a lente.
    vec3 facing{};               // Horizontal.
    Items::Watch watch;
    float rest{};                // Até poder registrar de novo.
};
struct State {
    Stock stock;
    std::string wielded;
    std::list<Left> left;
    std::uint32_t serial = 0;
};

vec3 unit(vec3 v) {
    const float squared = glm::dot(v, v);
    return squared > 1e-8f ? v / std::sqrt(squared) : vec3(0, 0, 1);
}
vec3 horizontal(vec3 way) {
    way.y = 0;
    return unit(way);
}
// Onde fica a lente: à frente do modelo, que por isso não aparece no próprio quadro.
vec3 lens(const Left& one) { return !one.visible ? one.at : one.at + one.normal * .03f + one.facing * .08f + up * .04f; }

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
vec3 directionOf(const Json& in, const char* name) {
    need(in.contains(name));
    const Json& at = in[name];
    need(snapshot::savedPoint(at, nullptr));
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
        for (const DevicePlacement& one : player_.house().devices)
            devices_.push_back({one.id, one.kind, *targets_.named(one.id), {}, 0});
        devices_.push_back({Devices::portable, DeviceKind::Recorder, {.kind = Kind::Placed}, {}, 0});
        plug({});
        settle();
        targets_.add([this](std::vector<Being>& out) {
            for (const Left& one : now_.left)
                out.push_back({.id = one.id, .name = one.name, .kind = Kind::Placed, .index = one.serial, .serial = one.serial,
                               .feet = lens(one) - up * .1f, .yaw = std::atan2(one.facing.x, one.facing.z), .height = .2f,
                               .radius = .12f, .group = one.group});
            const House& tape = devices_.back();
            if (const bool held = carries(tape); held || taped_)
                out.push_back({.id = tape.id, .name = title(tapeItem), .kind = Kind::Placed,
                               .feet = held ? player_.feet() : gadgets_.base(tape.id), .height = .06f, .radius = .1f,
                               .visible = !held, .group = "aparelho:gravador"});
        });
        systems_.items = this;
    }
    ~SceneItems() override {
        gadgets_.stopAudio(audio_);
        view_.televisions.clear();
        if (cameras_.photoMode()) view_.zoom = 1;
        if (systems_.published && actors_) actors_->setProps({});
    }
    void publishProps() noexcept override {
        if (actors_) actors_->setProps(props_);
    }

    // Itens.
    bool known(std::string_view item) const override { return def(item); }
    int count(std::string_view item, std::string_view where) const override {
        if (const int* kept = supply(item, where)) return *kept;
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
        if (now_.wielded == item) return true;
        lower();
        now_.wielded = item;
        return true;
    }
    std::string_view wielded() const override { return now_.wielded; }
    bool allowed(std::string_view item) const {
        const auto gear = gearNamed(item);
        return !gear || player_.who().can(*gear);
    }
    std::string_view title(std::string_view item) const override {
        const ItemDef* what = def(item);
        return what ? std::string_view(what->name) : std::string_view{};
    }

    void setDepot(std::string_view name, float reach, std::string_view hint) override {
        depotName_ = name;
        depotReach_ = reach;
        depotHint_ = hint;
    }
    bool atDepot() const override {
        bool near = false;
        each(depot, [&](const Target& one) { near |= targets_.sees(targets_.player(), one, depotReach_, 360); });
        return near;
    }
    std::string withdraw(std::string_view item) override { return carry(item, depot, hand, ": retirado d" + depotName_ + "."); }
    std::string store(std::string_view item) override { return carry(item, hand, depot, ": posto n" + depotName_ + "."); }
    std::string equip(std::string_view item) override {
        std::string cause;
        if (!allowed(item)) cause = "Este personagem não usa: " + std::string(title(item)) + ".";
        else if (!wield(item)) cause = "Não há unidade na mão.";
        return say(item, ": na mão.", std::move(cause));
    }
    void unequip() override {
        wield({});
        systems_.screen->notice("Ferramenta desequipada.", noticeFor);
    }
    void openBag() override {
        gadgets_.closePanel();
        cameras_.closeMonitor();
        bag_ = true;
        chosen_.clear();
    }
    void closeBag() override { bag_ = false; }
    bool bagOpen() const override { return bag_; }
    void dress(const BagSheet& sheet) override { sheet_ = &sheet; }

    // Itens na cena.
    std::string_view placeable(std::string_view item) const override {
        const ItemDef* what = def(item);
        if (!what->visible || !what->model.empty()) return {};
        cause_ = "o item \"" + what->name + "\" não tem modelo para aparecer na cena. Escolha um em Itens do jogo";
        return cause_;
    }
    std::optional<Target> place(std::string_view item, const Target& at) override {
        if (now_.serial == 1'000'000'000u) {
            cause_ = "Não há mais identificadores para itens colocados nesta sessão.";
            return std::nullopt;
        }
        if (!change(item, hand, -1)) return std::nullopt;
        const vec3 normal = glm::length(at.normal) > .5f ? at.normal : up;
        const bool wall = std::abs(normal.y) < .5f;
        if (vacant_.empty()) now_.left.emplace_back();
        else now_.left.splice(now_.left.end(), vacant_, vacant_.begin());
        Left& slot = now_.left.back();
        slot.item.assign(item);
        slot.serial = ++now_.serial;
        slot.at = def(item)->visible ? at.point : at.point + normal * .08f;
        slot.normal = normal;
        slot.facing = facing(item, wall ? normal : view_.forward, wall);
        slot.watch = {};
        slot.rest = 0;
        describe(slot);
        if (def(item)->model == filming) cameraYaw_ = 0;
        arrange();
        return Target{Kind::Placed, now_.serial, now_.serial};
    }
    bool collect(const Target& placed) override {
        const auto one = std::ranges::find(now_.left, placed.serial, &Left::serial);
        if (one == now_.left.end() || !change(one->item, hand, 1)) return false;
        std::erase_if(marks_, [&](const Target& marked) { return same(marked, placed); });
        vacant_.splice(vacant_.end(), now_.left, one);
        arrange();
        return true;
    }
    void watch(const Target& placed, Watch watch) override {
        const auto one = std::ranges::find(now_.left, placed.serial, &Left::serial);
        if (one == now_.left.end()) return;
        one->watch = std::move(watch);
        one->rest = 0;
    }
    std::span<const Record> records() const override { return records_; }

    // Golpe.
    void strike(const Blow& blow) override {
        const vec3 forward = unit(view_.forward), right = unit(glm::cross(forward, up));
        const vec3 above = glm::cross(right, forward);
        const float phase = 10 * float(view_.time);
        const float sway = .0025f + .019f * (systems_.health ? systems_.health->aimShake(true) : 0) + .022f * player_.exertion();
        const auto drift = firm_ ? aimDrift() : blow.shake * sway * glm::vec2(std::sin(phase), std::cos(.79f * phase));
        const vec3 aim = forward + right * drift.x + above * drift.y;
        const auto thousandths = [](float v) { return std::round(v * 1000) / 1000; }; // O mesmo desenho em qualquer biblioteca de seno.
        VolleyUse reuse(volley_);
        auto& hits = reuse.current.hits;
        const auto count = [&](const Target& who, const Aim& met, vec3 way) {
            const auto known = std::ranges::find_if(hits, [&](const Hit& one) { return same(one.who, who); });
            if (known != hits.end()) ++known->shots;
            else hits.push_back({who, met.point, met.normal, way, 1});
        };
        auto& pellets = reuse.current.pellets;
        std::optional<Hit> wall;
        int astray = 0;
        for (int i = 0; i < blow.shots; ++i) {
            // Um no meio e os outros em volta; em carga grande, em dois anéis.
            const float turn = 2 * std::numbers::pi_v<float> * float(i - 1) / float(std::max(1, blow.shots - 1));
            const float wide = i == 0 ? 0 : blow.shots > 9 && i % 2 ? blow.spread * .5f : blow.spread;
            const vec3 way = unit(aim + wide * (right * thousandths(std::cos(turn)) + above * thousandths(std::sin(turn))));
            const auto [met, solid, part, structure] = targets_.shoot(view_.eye, way, blow.reach,
                                                           [&](const Target& who, const Aim& crossed) { count(who, crossed, way); });
            if (witness_) pellets.push_back({met.target, view_.eye, way, met.metres, solid, part});
            if (!met.surface) continue;
            if (!structure) count(met.target, met, way);
            else {
                ++astray;
                if (i == 0) {
                    const vec3 inside = met.point + way * wallDepth;
                    wall = Hit{met.target ? met.target : Target{.kind = Kind::Point, .point = inside, .normal = met.normal}, inside, met.normal, way, 0};
                }
            }
        }
        if (wall && std::ranges::none_of(hits, [](const Hit& one) { return one.who.kind == Kind::Npc || one.who.kind == Kind::Creature; })) {
            wall->shots = astray;
            hits.push_back(*wall);
        }
        if (witness_) witness_(pellets);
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
        if (holdingGun()) {
            recoil_ = clipSeconds(BaneMotion::Recoil);
            pump_ = clipSeconds(BaneMotion::Pump);
            shotTime_ = recoil_ + pump_ > 0.f ? 0.f : -1.f;
        }
    }
    void witness(std::function<void(std::span<const Pellet>)> struck) override { witness_ = std::move(struck); }
    unsigned strikes() const override { return shots_; }
    WeaponGesture weaponGesture() const override {
        if (reload_.left > 0.f && reload_.total > 0.f)
            return {BaneMotion::Reload1, std::clamp(1.f - reload_.left / reload_.total, 0.f, 1.f)};
        if (shotTime_ < 0.f || !holdingGun()) return {};
        if (shotTime_ < recoil_) return {BaneMotion::Recoil, shotTime_ / recoil_};
        return {BaneMotion::Pump, (shotTime_ - recoil_) / pump_};
    }
    bool blocksWeaponAction(ActionId action) const override {
        if ((shotTime_ < 0.f && reload_.left <= 0.f) || !holdingGun()) return false;
        return systems_.actions->find("fire") == action || systems_.actions->find("reload") == action;
    }
    void brace(bool firm) override { firm_ = firm; }
    glm::vec2 aimDrift() const override {
        if (holdingBreath) return {};
        const float phase = float(view_.time) * 2.3f;
        const float amount = .011f + .012f * player_.exertion() + .019f * (systems_.health ? systems_.health->aimShake(true) : 0);
        return amount * glm::vec2(std::sin(phase), .72f * std::cos(.79f * phase));
    }
    void turnCamera(float steps) override {
        if (!previewing()) return;
        const float next = cameraYaw_ + glm::radians(15.f * steps);
        cameraYaw_ = targets_.surface().wall ? std::clamp(next, -1.31f, 1.31f)
                                            : std::remainder(next, 2.f * std::numbers::pi_v<float>);
    }
    bool braced() const override { return firm_; }
    float breath() const override { return systems_.health ? systems_.health->state().breath : 1; }
    void reload(float seconds, const Ticket& ticket) override {
        if (waiting_.empty()) {
            const float clip = holdingGun() ? clipSeconds(BaneMotion::Reload1) : 0.f;
            reload_.total = (clip > 0.f ? clip : seconds) * (systems_.health ? systems_.health->reloadDivisor() : 1);
            if (reload_.left <= 0) reload_.left = reload_.total; // A que veio do arquivo segue de onde estava.
        }
        waiting_.push_back(ticket);
        firm_ = false;
    }
    Reload reloading() const override { return reload_; }
    void lower() override {
        firm_ = false;
        reload_.left = 0;
    }

    // Aparelhos da casa.
    std::optional<Gadget> gadget(const Target& target) const override {
        const House* one = device(target);
        if (!one) return std::nullopt;
        const bool powered = one->kind == DeviceKind::Recorder || (systems_.power->on() && gadgets_.plugged(one->id));
        return Gadget{gadgets_.on(one->id) && powered, powered, carries(*one), gadgets_.plugged(one->id)};
    }
    std::string_view power(const Target& target, bool on) override {
        return gadgets_.setOn(device(target)->id, on) ? std::string_view{} :
               "o gravador se comanda pela fita. Use Comandar gravador.";
    }
    bool take(const Target& target) override {
        const House& one = *device(target);
        if (carries(one)) return true;
        if ((one.id != Devices::portable && !piece(one)) || !gadgets_.take(one.id)) return false;
        settle();
        return true;
    }
    bool rest(const Target& at) override {
        const Target what = held({});
        const auto spot = targets_.at(at);
        if (!what || !spot) return false;
        vec3 base = *spot;
        if (glm::length(at.normal) < .5f) { // Um lugar, e não uma superfície: o piso embaixo dele.
            const auto floor = player_.ground(base);
            if (!floor) return false;
            base.y = *floor;
        } else if (at.normal.y < .5f) { // Numa parede, desce até o piso em frente a ela.
            base += at.normal * wallGap;
            const float drop = player_.sweep(base, -up, dropLimit).distance;
            if (drop >= dropLimit) return false;
            base -= up * drop;
        }
        gadgets_.put(device(what)->id, base);
        settle();
        return true;
    }
    Target held(std::string_view group) const override {
        for (const House& one : devices_)
            if (carries(one) && (group.empty() || targets_.in(one.target, group))) return one.target;
        return {};
    }
    void openControls(const Target& target, bool all) override {
        close();
        gadgets_.openPanelFor(device(target)->id, !all);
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

    Devices& gadgets() override { return gadgets_; }
    CameraSurveillance& cameras() override { return cameras_; }

    // O sistema na partida.
    std::string_view key() const override { return "itens"; }
    void translate(glm::vec3 d) override {
        for (Left& one : opening_.left) one.at += d;
        for (Left& one : now_.left) one.at += d;
        for (PropPose& one : props_) one.at += d;
        for (Pace& one : paces_) {
            one.at += d;
            if (one.who.kind == Kind::Point) one.who.point += d;
        }
        for (Target& one : marks_)
            if (one.kind == Kind::Point) one.point += d;
        gadgets_.translate(d);
        cameras_.translate(d);
    }
    void advance(float dt) override {
        settle();
        if (shotTime_ >= 0.f && (shotTime_ += dt) >= recoil_ + pump_) shotTime_ = -1.f;
        if (waiting_.empty()) reload_.left = 0;
        else if (const bool dropped = reload_.left <= 0; (reload_.left -= dt) <= 0) {
            reload_.left = 0;
            for (const Ticket& one : std::exchange(waiting_, {})) player_.resume(one, dropped);
        }
        if (dt > 0) operate(dt); // Na volta de uma carga, os aparelhos ficam onde o arquivo os deixou.
        records_.clear();
        // Com o relógio apressado, os aparelhos olham mais vezes.
        sinceLook_ += dt;
        if ((sinceBeat_ += float(dt * systems_.clock->pace())) >= beat) look(std::exchange(sinceLook_, 0.f), std::exchange(sinceBeat_, 0.f));
        for (auto clip = cameras_.takeSound(); !clip.empty(); clip = cameras_.takeSound()) audio_.ui(clip);
    }
    void render(View& view) override {
        gadgets_.televisionScreens(view.televisions);
        // A imagem é desenhada depois da névoa; uma tela preta de TV desligada apareceria na frente dela.
        // O vidro do modelo já é escuro, então ela some sem perda.
        std::erase_if(view.televisions, [](const auto& one) { return !one.powered; });
        preview(view);
        const bool writing = systems_.story && systems_.story->page() == "caderno";
        cameras_.capture(renderer_, view, elapsed(), systems_.clock->start() + systems_.clock->now(), !writing,
                         [this](const CameraSurveillance::Placement& at) { return framed(at); });
        if (auto taken = cameras_.takePhoto()) {
            photo_ = {taken->width, taken->height, std::move(taken->rgba), std::move(taken->caption), ++photos_};
            Signal signal{.event = shot_, .about = targets_.aim().target};
            signal.out[0].target = targets_.aim().target;
            systems_.signals.push(signal);
        }
    }
    Cover cover() const override {
        if (bag_) return Cover::Pause;
        if (gadgets_.windowOpen() || cameras_.monitorOpen()) return Cover::Panel;
        if (cameras_.photoMode()) return Cover::Finder;
        return !marks_.empty() || cameras_.previewing() ? Cover::Mark : Cover::None;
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
        settle(); // O painel do gravador o apoia e o recolhe, e o inventário o retira e o guarda.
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
        pose.weapon = weaponGesture();
    }

    void save(Json& out) const override {
        out["itens"] = now_.stock;
        if (depotReach_ > 0.f) out["deposito_configurado"] = true;
        if (!now_.wielded.empty()) out["equipado"] = now_.wielded;
        for (const Left& one : now_.left) {
            Json saved{{"id", one.serial}, {"item", one.item}, {"posicao", snapshot::writePoint(view_.origin,one.at)}, {"normal", list(one.normal)},
                       {"frente", list(one.facing)}};
            if (one.watch.reach > 0)
                saved["vigia"] = {{"grupo", one.watch.group}, {"alcance", one.watch.reach}, {"intervalo", one.watch.every},
                                  {"angulo", one.watch.degrees}, {"movimento", one.watch.motion}, {"de", one.watch.from},
                                  {"ate", one.watch.until}, {"espera", one.rest}};
            out["colocados"].push_back(std::move(saved));
        }
        if (now_.serial) out["proximo"] = now_.serial;
        if (firm_) out["firme"] = true;
        if (reload_.left > 0) out["recarga"] = reload_.left;
        for (const auto& id : restored_) out["destaques"].push_back(id);
        for (const Target& one : marks_)
            if (auto id = targets_.saved(one); !id.empty()) out["destaques"].push_back(std::move(id));
        out["aparelhos"] = gadgets_.save(view_.origin);
        if (!cameras_.empty()) out["cameras"] = cameras_.save(view_.origin);
    }
    void check(const Json& in) const override {
        read(in);
        try {
            if (in.contains("aparelhos")) {
                Devices trial;
                trial.setDevices(player_.house().devices, true, view_.origin, player_.house().heightGrid.get());
                trial.load(in["aparelhos"], view_.origin, player_.house().heightGrid.get());
            }
            if (in.contains("cameras")) CameraSurveillance().load(in["cameras"], cameras_.castSize(), player_.house().heightGrid.get(), view_.origin);
        } catch (const std::runtime_error& cause) {
            throw std::invalid_argument(cause.what());
        }
    }
    void load(const Json& in) override {
        gadgets_.stopAudio(audio_);
        close();
        State restored = in.is_null() ? opening_ : read(in);
        restored.serial = std::max(restored.serial, now_.serial);
        vacant_.splice(vacant_.end(), now_.left);
        now_ = std::move(restored);
        waiting_.clear();
        firm_ = in.is_object() && in.value("firme", false);
        holdingBreath = false;
        cameraYaw_ = 0;
        shotTime_ = -1.f;
        reload_ = {in.is_object() ? in.value("recarga", 0.f) : 0.f, 0};
        photo_.reset();
        paces_.clear();
        marks_.clear();
        restored_ = in.is_object() ? in.value("destaques", std::vector<std::string>{}) : std::vector<std::string>{};
        plug(in.is_object() ? in.value("aparelhos", Json()) : Json());
        CameraSurveillance cameras;
        if (in.is_object() && in.contains("cameras")) cameras.load(in["cameras"], cameras_.castSize(), player_.house().heightGrid.get(), view_.origin);
        cameras_.adopt(std::move(cameras));
        taped_ = gadgets_.recorderPlaced();
        records_.clear();
        settle();
        arrange();
    }

private:
    bool holdingGun() const {
        const ItemDef* held = def(now_.wielded);
        return held && held->model == gun;
    }
    float clipSeconds(BaneMotion motion) const {
        return actors_ ? actors_->weaponDuration(motion, player_.who().firstPerson) : 0.f;
    }

    float cameraYaw_ = 0;
    bool ghost_ = false;
    vec3 facing(std::string_view item, vec3 direction, bool wall) const {
        const vec3 front = horizontal(direction);
        if (def(item)->model != filming) return front;
        const float angle = wall ? std::clamp(cameraYaw_, -1.31f, 1.31f) : cameraYaw_;
        return glm::angleAxis(angle, up) * front;
    }
    void preview(const View& view) {
        const Aim* aim = previewing() ? &targets_.surface() : nullptr;
        if (aim && aim->surface && aim->metres < placeReach) {
            const Left there = set({.item = now_.wielded, .at = aim->point, .normal = aim->normal,
                                    .facing = facing(now_.wielded, aim->wall ? aim->normal : view.forward, aim->wall)});
            cameras_.setPreview(true, {lens(there), there.facing});
            if (actors_ && cameras_.previewing()) {
                if (ghost_) props_.pop_back();
                addProp(there);
                actors_->setProps(props_);
                ghost_ = true;
                return;
            }
        } else cameras_.setPreview(false, {});
        if (ghost_) {
            props_.pop_back();
            actors_->setProps(props_);
            ghost_ = false;
        }
    }

    struct House {
        std::string id;
        DeviceKind kind{};
        Target target;
        std::string_view tape; // A situação da fita já contada em fita.mudou.
        std::size_t archived{};
        bool held = false; // Nas mãos, e por isso fora da cena.
    };
    struct Pace { Target who; vec3 at; float speed; unsigned beat; };

    const ItemDef* def(std::string_view item) const {
        const auto& all = player_.house().items;
        const auto found = std::ranges::find(all, item, &ItemDef::id);
        return found == all.end() ? nullptr : &*found;
    }
    // Quantos cabem ali. O que o personagem não sabe carregar não entra na partida dele.
    int room(std::string_view item, std::string_view where) const {
        return !allowed(item) ? 0 : where == hand ? def(item)->limit : most;
    }
    // O material de socorro na mão é o da saúde do jogador, que também o gasta.
    int* supply(std::string_view item, std::string_view where) const { return systems_.health && where == hand ? systems_.health->supply(item) : nullptr; }
    void put(std::string_view item, std::string_view where, int total) {
        if (int* kept = supply(item, where)) {
            *kept = total;
            return;
        }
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
    // O gravador portátil acompanha a unidade do item: aparece nas mãos com ela, e apoiado na cena a unidade fica fora da conta.
    void settle() {
        const bool placed = gadgets_.recorderPlaced();
        if (placed != taped_ && change(tapeItem, hand, placed ? -1 : 1)) {
            taped_ = placed;
            targets_.changed();
        }
        if (!taped_) gadgets_.setRecorderCarried(count(tapeItem, hand) > 0);
        for (House& one : devices_) {
            const Thing* owner = piece(one);
            if (!owner || carries(one) == one.held) continue;
            one.held = !one.held;
            if (!one.held) targets_.put(*owner, gadgets_.base(one.id));
            targets_.show(one.target, !one.held);
        }
    }
    bool carries(const House& one) const { return gadgets_.carried(one.kind) == one.id; }
    // O aparelho que é uma peça da Biblioteca, e por isso muda de lugar; nulo se faz parte da casa ou não tem modelo.
    const Thing* piece(const House& one) const {
        const Thing* owner = player_.house().thing(one.id);
        return owner && owner->placed ? owner : nullptr;
    }
    // Um botão do inventário: a causa da recusa ou, feito, o nome do item seguido de `told`.
    std::string say(std::string_view item, std::string_view told, std::string cause) {
        settle();
        systems_.screen->notice(cause.empty() ? std::string(title(item)) + std::string(told) : cause, noticeFor);
        return cause;
    }
    std::string carry(std::string_view item, std::string_view from, std::string_view to, std::string_view told) {
        std::string cause;
        if (!atDepot()) cause = "Fique junto " + (depotName_.starts_with('a') ? "à" + depotName_.substr(1) : "a" + depotName_) + " para mexer no estoque.";
        else if (row(item) == BagSheet::Row::Apart) cause = "Equipamento à parte: não tem quantidade para retirar ou guardar.";
        else if (count(item, from) == 0) cause = from == depot ? "Não há unidade n" + depotName_ + "." : "Não há unidade na mão.";
        else if (!pass(item, from, to, 1)) cause = "Não cabe mais na mão.";
        return say(item, told, std::move(cause));
    }
    State first() const {
        State out;
        for (const ItemDef& one : player_.house().items)
            if (const auto gear = gearNamed(one.id); gear && player_.who().starts[size_t(*gear)] && player_.who().can(*gear))
                out.stock[one.id][std::string(hand)] = 1;
        return out;
    }
    // Preenche o que se deduz do item e do número.
    void describe(Left& one) const {
        one.id = std::to_string(one.serial);
        one.group.assign("item:").append(one.item);
        one.name = def(one.item)->name;
        one.visible = def(one.item)->visible;
    }
    Left set(Left one) const {
        describe(one);
        return one;
    }
    void addProp(const Left& one) {
        const std::string_view model = def(one.item)->model;
        const bool lying = model == flat, wall = std::abs(one.normal.y) < .5f;
        const vec3 top = lying ? one.normal : up;
        const vec3 front = !lying ? one.facing : wall ? up : one.facing;
        const float out = lying ? .003f : wall ? .03f : one.normal.y > 0 ? .035f : .08f;
        props_.push_back({model, one.at + one.normal * out, glm::quat_cast(glm::mat3(glm::cross(top, front), top, front))});
    }
    // Depois de mudar os itens da cena: o que aparece, o que se mira e o que filma.
    void arrange() {
        props_.clear();
        ghost_ = false;
        std::vector<CameraSurveillance::Placement> installed;
        for (const Left& one : now_.left) {
            const std::string_view model = def(one.item)->model;
            if (model == filming) installed.push_back({lens(one), one.facing});
            if (one.visible) addProp(one);
        }
        cameras_.reconcile(installed);
        targets_.changed();
        if (systems_.published) publishProps();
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
        gadgets_ = Devices();
        gadgets_.setContext(false, false, false);
        gadgets_.setDevices(player_.house().devices, true, view_.origin, player_.house().heightGrid.get());
        gadgets_.setRecorderCarried(false);
        for (const House& one : devices_)
            if (one.kind == DeviceKind::Television) gadgets_.setOn(one.id, false);
        if (!saved.is_null()) gadgets_.load(saved, view_.origin, player_.house().heightGrid.get());
        for (House& one : devices_) {
            one.tape = gadgets_.tape(one.id);
            one.archived = gadgets_.archived(one.id);
            one.held = false;
            const Thing* owner = piece(one);
            if (owner && !saved.is_null() && *targets_.at(one.target) != gadgets_.base(one.id)) targets_.put(*owner, gadgets_.base(one.id));
        }
    }
    void operate(float dt) {
        for (const House& one : devices_)
            if (!carries(one))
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

    // Os itens que vigiam olham em volta. Desde a última vez: `passed` segundos de quem anda, `clocked` do relógio apressado.
    void look(float passed, float clocked) {
        recall();
        std::erase_if(marks_, [&](const Target& one) { return !targets_.at(one); });
        ++beat_;
        for (Left& one : now_.left) {
            if (one.watch.reach <= 0) continue;
            one.rest = std::max(0.f, one.rest - clocked);
            if (!during(one.watch)) continue;
            const Target self{Kind::Placed, one.serial, one.serial};
            const bool trap = def(one.item)->model == flat;
            bool any = false;
            const auto check = [&](const Target& who) {
                if (any || same(who, self)) return;
                if (const Being* body = targets_.being(who); body && (!body->alive || (trap && !body->trappable))) return;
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
                records_.push_back({one.item, who, eye, *chest});
                any = true;
            };
            for (const auto group : std::views::split(std::string_view(one.watch.group), ',')) each(std::string_view(group), check);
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

    double elapsed() const { return systems_.clock->played(); }
    bool during(const Watch& watch) const {
        if (watch.from == watch.until) return true;
        const double now = std::fmod(systems_.clock->start() + systems_.clock->now(), 86400.);
        return watch.from < watch.until ? now >= watch.from && now < watch.until : now >= watch.from || now < watch.until;
    }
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

    BagSheet::Row row(std::string_view item) const {
        const int held = count(item, hand) + count(item, depot);
        return sheet_->bagRow(item, held);
    }
    // Os itens que o inventário lista, com o empunhado na frente.
    std::vector<const ItemDef*> listed() const {
        std::vector<const ItemDef*> out;
        for (const ItemDef& one : player_.house().items)
            if (one.id == now_.wielded) out.insert(out.begin(), &one);
            else if (row(one.id) != BagSheet::Row::Hidden) out.push_back(&one);
        return out;
    }
    bool bagKey(int code) {
        if (code == SDL_SCANCODE_ESCAPE || asks(code, "inventory")) return bag_ = false, true;
        const bool enter = code == SDL_SCANCODE_RETURN || code == SDL_SCANCODE_KP_ENTER;
        if (!enter && code != SDL_SCANCODE_UP && code != SDL_SCANCODE_DOWN && code != SDL_SCANCODE_LEFT && code != SDL_SCANCODE_RIGHT) return false;
        const auto rows = listed();
        const auto now = std::ranges::find(rows, chosen_, &ItemDef::id);
        if (now == rows.end()) {
            if (!enter && !rows.empty()) chosen_ = (code == SDL_SCANCODE_UP ? rows.back() : rows.front())->id;
        } else if (code == SDL_SCANCODE_UP) chosen_ = (now == rows.begin() ? *now : now[-1])->id;
        else if (code == SDL_SCANCODE_DOWN) chosen_ = (now + 1 == rows.end() ? *now : now[1])->id;
        else if (code == SDL_SCANCODE_RIGHT) withdraw(chosen_);
        else if (code == SDL_SCANCODE_LEFT) store(chosen_);
        else if (now_.wielded == chosen_) unequip();
        else equip(chosen_);
        return true;
    }
    // O personagem e o preparo à esquerda, os itens no meio; à direita a cena continua à vista, atrás das instruções da ocorrência.
    void drawBag() {
        bool leaving = false, care = false;
        {
            FieldSheet sheet("Inventário###venn_bag");
            using Face = FieldSheet::Face;
            constexpr ImU32 ground = IM_COL32(8, 15, 23, 250);
            const bool portrait = art::available() && art::portrait != 0;
            const float left = portrait ? 140.f : 90.f;
            const float column = portrait ? 640.f : 490.f;
            const float personWidth = portrait ? 435.f : 350.f;
            if (portrait) {
                sheet.fill(sheet.left(), sheet.top(), sheet.right() - sheet.left(), sheet.bottom() - sheet.top(), FieldSheet::graphite);
                sheet.image(static_cast<std::uint64_t>(art::portrait), 42, 47, 646, 649.23f);
                sheet.fade(42, 47, 326, 660, FieldSheet::graphite, FieldSheet::Side::Right);
                sheet.fade(368, 47, 320, 660, FieldSheet::graphite, FieldSheet::Side::Left);
                sheet.fade(42, 47, 646, 124, FieldSheet::graphite, FieldSheet::Side::Down);
                sheet.fade(42, 351, 646, 225, FieldSheet::graphite, FieldSheet::Side::Up);
                sheet.fill(42, 576, 646, 132, FieldSheet::graphite);
                sheet.bar(140, 535, 45, 2, FieldSheet::amber);
                sheet.label(205, 520, 378, 32, "ESTADO FÍSICO", 17, FieldSheet::amber, Face::Mono);
                sheet.label(left, 558, personWidth, 58, player_.who().name, 40);
            } else {
                sheet.fill(sheet.left(), sheet.top(), 1190 - sheet.left(), sheet.bottom() - sheet.top(), ground);
                sheet.fade(1190, sheet.top(), sheet.right() - 1190, sheet.bottom() - sheet.top(), ground, FieldSheet::Side::Right);
                sheet.place(left, 80, "ESTADO FÍSICO", personWidth);
                sheet.label(left, 112, personWidth, 58, player_.who().name, 38);
            }
            if (systems_.health) {
                const auto body = systems_.health->state();
                const std::string wounds = body.wounds == 0 ? "Sem ferimentos." : body.wounds == 1 ? "Um ferimento aberto." :
                                           std::format("{} ferimentos abertos.", body.wounds);
                const char* more = body.tending ? " Cuidado em andamento." : body.bleeding > 0 ? " Há sangramento." : body.breath < .25f ? " Fôlego curto." : "";
                if (!portrait) sheet.text(left, 176, wounds + more, 20, FieldSheet::muted, Face::Serif, personWidth);
                care = sheet.command("##saude", left, portrait ? 618 : 236, personWidth, 46, "Examinar e tratar");
            }
            const float hands = portrait ? 692.f : 306.f;
            sheet.label(left, hands, personWidth, 32, "EM MÃOS", 17, FieldSheet::amber, Face::Mono);
            sheet.label(left, hands + 36, personWidth, 44, now_.wielded.empty() ? std::string_view("Mãos livres") : title(now_.wielded), 25);
            if (sheet.command("##guardar", portrait ? 640 : 90, portrait ? 770 : 388, portrait ? 400 : 350, 44, "Guardar ferramenta", !now_.wielded.empty())) unequip();
            drawPrep(sheet, portrait);

            bool any = false;
            each(depot, [&](const Target&) { any = true; });
            const bool near = any && atDepot();
            const std::string heading = sheet_->bagTitle();
            sheet.place(column, 80, heading, 680);
            sheet.label(column, 112, 680, 74, "Equipamento", portrait ? 66 : 54);
            if (near) sheet.label(column, 192, 680, 30, "Junto " + (depotName_.starts_with('a') ? "à" + depotName_.substr(1) : "a" + depotName_) + ".", 19, FieldSheet::muted);
            else if (any && !depotHint_.empty()) sheet.label(column, 192, 680, 30, depotHint_, 19, FieldSheet::muted);
            drawItems(sheet, near, column);
            if (const std::string told(systems_.screen->shown()); !told.empty())
                sheet.text(column, portrait ? 742 : 768, padHint(told.c_str()), 19, FieldSheet::amber, Face::Serif, 680);

            leaving = sheet.keyButton("##voltar", 90, 822, padHint("Esc", "{B}"), "Voltar");
            sheet.label(column, 822, 680, 40, padHint("Cima/Baixo Escolher · Dir. Retirar · Esq. Devolver · Enter Equipar",
                                                   "D-pad Escolher, retirar e devolver · {A} Equipar"), 16, FieldSheet::muted, Face::Mono);
        }
        if (leaving) bag_ = false;
        if (!care) return;
        for (Domain* one : systems_.domains) if (one->panel("saude", true)) return;
    }
    // O que a ocorrência acrescenta à folha.
    void drawPrep(FieldSheet& sheet, bool portrait) const {
        const auto lines = sheet_->bagLines();
        if (lines.empty()) return;
        const auto size = [](const SheetLine& line) { return line.kind == SheetLine::Kind::Section ? 21.f : 17.f; };
        const auto lead = [](const SheetLine& line) { return line.kind == SheetLine::Kind::Section ? 14.f : 0.f; };
        float content = 0;
        for (const SheetLine& line : lines) content += lead(line) + sheet.measure(line.text, size(line), FieldSheet::Face::Serif, 334).y + 6;
        sheet.openArea("##preparo", portrait ? 140 : 90, portrait ? 180 : 446, 350, portrait ? 320 : 360, content);
        float y = 0;
        for (const SheetLine& line : lines) {
            y += lead(line);
            const ImU32 color = line.kind == SheetLine::Kind::Section ? FieldSheet::amber : line.kind == SheetLine::Kind::Quiet ? FieldSheet::muted : FieldSheet::ivory;
            y += sheet.text(0, y, line.text, size(line), color, FieldSheet::Face::Serif, 334) + 6;
        }
        sheet.closeArea();
    }
    // As ações só aparecem quando valem: retirar e devolver, junto ao depósito; equipar, com uma unidade na mão.
    void drawItems(FieldSheet& sheet, bool near, float column) {
        using Face = FieldSheet::Face;
        using Align = FieldSheet::Align;
        const auto rows = listed();
        if (rows.empty()) {
            sheet.text(column, 264, "Não há equipamento disponível.", 23, FieldSheet::muted);
            return;
        }
        sheet.label(column, 232, 270, 34, "Material de campo", 17, FieldSheet::amber);
        sheet.label(column + 274, 232, 72, 34, "Comigo", 17, FieldSheet::amber, Face::Serif, Align::Center);
        sheet.label(column + 350, 232, 76, 34, "Reserva", 17, FieldSheet::amber, Face::Serif, Align::Center);
        sheet.rule(column, 267, 680);
        constexpr float pitch = 54;
        sheet.openArea("##itens", column, 270, 692, art::available() && art::portrait != 0 ? 458 : 486, float(rows.size()) * pitch);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const std::string item = rows[i]->id; // Os botões abaixo mudam o estoque.
            const float y = float(i) * pitch;
            const bool counted = row(item) != BagSheet::Row::Apart, held = now_.wielded == item, picked = chosen_ == item;
            const int mine = count(item, hand), stored = count(item, depot);
            sheet.row(0, y, 680, pitch, picked);
            sheet.label(14, y, 254, pitch, rows[i]->name, 21, picked ? FieldSheet::amber : FieldSheet::ivory);
            sheet.label(274, y, 72, pitch, counted ? std::format("×{}", mine) : "—", 18, mine > 0 ? FieldSheet::ivory : FieldSheet::muted, Face::Mono, Align::Center);
            sheet.label(350, y, 76, pitch, counted ? std::format("×{}", stored) : "—", 18, stored > 0 ? FieldSheet::ivory : FieldSheet::muted, Face::Mono, Align::Center);
            ImGui::PushID(item.c_str());
            if (counted && near && stored > 0 && sheet.command("##retirar", 432, y + 10, 78, 34, "Retirar")) withdraw(item);
            if (counted && near && mine > 0 && sheet.command("##devolver", 514, y + 10, 84, 34, "Devolver")) store(item);
            if (held) sheet.label(602, y, 78, pitch, "Em mãos", 16, FieldSheet::amber, Face::Serif, Align::Center);
            else if (counted && mine > 0 && sheet.command("##equipar", 602, y + 10, 78, 34, "Equipar")) equip(item);
            ImGui::PopID();
            if (picked && shown_ != chosen_) sheet.reveal(y, pitch);
        }
        shown_ = chosen_;
        sheet.closeArea();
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
        need(!in.contains("firme") || in["firme"].is_boolean());
        if (in.contains("recarga")) amount(in, "recarga", 0, 600);
        if (const auto next = in.find("proximo"); next != in.end()) {
            need(next->is_number_unsigned() && *next <= 1'000'000'000u);
            out.serial = *next;
        }
        if (const auto left = in.find("colocados"); left != in.end()) {
            need(left->is_array());
            for (const Json& saved : *left) {
                need(saved.is_object() && saved.contains("item") && saved["item"].is_string() && saved.contains("id") &&
                     saved["id"].is_number_unsigned() && saved["id"] >= 1u && saved["id"] <= out.serial);
                need(saved.contains("posicao") && snapshot::savedPoint(saved["posicao"],player_.house().heightGrid.get()));
                Left one{.item = exists(saved["item"]), .serial = saved["id"], .at = snapshot::readPoint(view_.origin,saved["posicao"]),
                         .normal = directionOf(saved, "normal"), .facing = directionOf(saved, "frente")};
                need(std::abs(glm::length(one.normal) - 1) < .01f && std::abs(glm::length(one.facing) - 1) < .01f &&
                     std::abs(one.facing.y) < .01f);
                need(!std::ranges::contains(out.left, one.serial, &Left::serial));
                if (const auto watch = saved.find("vigia"); watch != saved.end()) {
                    need(watch->is_object() && watch->contains("grupo") && (*watch)["grupo"].is_string());
                    one.watch = {(*watch)["grupo"], amount(*watch, "alcance", 0, 100), amount(*watch, "intervalo", .1f, 3600),
                                 amount(*watch, "angulo", 1, 360), amount(*watch, "movimento", 0, 50)};
                    if (watch->contains("de")) { // Antes delas, o dia todo.
                        one.watch.from = int(amount(*watch, "de", 0, 86399));
                        one.watch.until = int(amount(*watch, "ate", 0, 86399));
                    }
                    one.rest = std::max(0.f, amount(*watch, "espera", -1e6f, 3600));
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
    std::list<Left> vacant_;
    struct Hit { Target who; vec3 at, normal, way; int shots; };
    struct Volley { std::vector<Hit> hits; std::vector<Pellet> pellets; };
    // O cache contém apenas vetores vazios; a capacidade fica emprestada durante callbacks,
    // de modo que chamadas reentrantes não invalidem os spans da chamada externa.
    struct VolleyUse {
        Volley& cache;
        Volley current;
        explicit VolleyUse(Volley& cache) : cache(cache) {
            current.hits.swap(cache.hits);
            current.pellets.swap(cache.pellets);
        }
        ~VolleyUse() {
            current.hits.clear();
            current.pellets.clear();
            if (current.hits.capacity() > cache.hits.capacity()) current.hits.swap(cache.hits);
            if (current.pellets.capacity() > cache.pellets.capacity()) current.pellets.swap(cache.pellets);
        }
    };
    Volley volley_;
    EventId hit_, saw_, tape_, shot_;
    std::vector<PropPose> props_;
    std::vector<Pace> paces_;
    unsigned beat_{};
    float sinceBeat_{}, sinceLook_{};
    std::vector<Record> records_;
    std::vector<Target> marks_;
    std::vector<std::string> restored_; // Destaques do arquivo, até a cena toda voltar.
    mutable std::string cause_;

    bool firm_ = false;
    unsigned shots_{};
    float shotTime_ = -1.f, recoil_ = 0.f, pump_ = 0.f;
    std::function<void(std::span<const Pellet>)> witness_;
    Reload reload_;
    std::vector<Ticket> waiting_;

    Devices gadgets_;
    std::vector<House> devices_;
    std::vector<std::uint8_t> talking_; // Quem falava no último quadro, com alguma fita a gravar.
    CameraSurveillance cameras_;
    std::optional<Photo> photo_;
    unsigned photos_{};

    bool taped_ = false; // O gravador portátil está apoiado na cena.

    std::string depotName_ = "o depósito", depotHint_;
    float depotReach_{};
    BagSheet plain_;
    const BagSheet* sheet_ = &plain_;
    bool bag_ = false;
    std::string chosen_; // O item que as setas escolheram; vazio: nenhuma foi usada.
    std::string shown_;  // O escolhido que a rolagem já alcançou.
};

} // namespace

std::unique_ptr<Domain> openItems(const SceneStage& stage) { return std::make_unique<SceneItems>(stage); }

} // namespace venn
