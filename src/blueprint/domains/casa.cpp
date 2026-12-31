#include "all.hpp"
#include "../../audio/audio.hpp"
#include "../../animation/avatar.hpp"
#include "../../gameplay/devices.hpp"
#include "../../render/dust.hpp"
#include "../../render/view.hpp"
#include "../../world/navigation.hpp"
#include "../nodes/casa.hpp"
#include "../nodes/itens.hpp"
#include "../../render/renderer.hpp"
#include "../../physics/ruins.hpp"
#include "../../gameplay/snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace venn {
namespace {
using glm::vec3;
using snapshot::Json;

constexpr float shutAngle = .03f, sealAngle = .05f; // Radianos: até onde a folha encosta, e até onde a vedação aguenta.
constexpr float clearance = .75f;                    // Metros da porta a partir dos quais o jogador já passou por ela.
constexpr float collapseHole = 1;                   // Rombo a partir do qual a poeira é a de um desabamento.
constexpr std::string_view unset = "a parte \"casa\" do arquivo está errada";

void need(bool right, std::string_view cause = unset) {
    if (!right) throw std::invalid_argument(std::string(cause));
}

bool isNumber(const Json& in, const char* name, double low, double high) {
    return in.contains(name) && in[name].is_number() && in[name].get<double>() >= low && in[name].get<double>() <= high;
}

constexpr auto debris = [](auto& ar, auto& v) {
    ar.field("gerados", v.generated);
    ar.field("tempo_residual", v.remainder);
    ar.field("fragmentos", v.poses, snapshot::arrayOf(Rubble::maxFragments, [](auto& item, auto& pose) {
        item.field("indice", pose.index);
        item.field("posicao", pose.position, snapshot::point);
        item.field("rotacao", pose.rotation);
        item.field("velocidade", pose.linear);
        item.field("giro", pose.angular);
        item.field("ativo", pose.active);
    }));
};

// O que a chave "casa" guarda dos golpes.
struct Damage {
    std::vector<Ruins::Blow> blows;
    std::optional<Rubble::Snapshot> rubble;
};
Damage damageOf(const Json& in, const HeightGrid* grid, const OriginFrame& origin) {
    Damage out;
    if (in.is_null() || !in.contains("golpes")) return out;
    for (const Json& blow : in["golpes"]) {
        need(blow.is_object() && blow.contains("ponto") && snapshot::savedPoint(blow["ponto"], grid) && isNumber(blow, "forca", 1, 5) &&
             isNumber(blow, "centimetros", 1, 150) && (!blow.contains("criatura") || blow["criatura"].is_boolean()));
        // Sem a marca, o golpe é das regras e cede ao orçamento de escombros; um tiro do jogador nunca é recusado.
        out.blows.push_back({snapshot::readPoint(origin,blow["ponto"]), blow["forca"].get<std::uint32_t>(), blow["centimetros"].get<std::uint32_t>(),
                             std::uint32_t(blow.value("criatura", true))});
    }
    need(!out.blows.empty() && in.contains("escombros"));
    Json stones = in["escombros"];
    snapshot::Archive<true> archive{stones,origin};
    debris(archive, out.rubble.emplace());
    return out;
}

class SceneHouse final : public House, public Domain {
public:
    explicit SceneHouse(const SceneStage& stage)
        : systems_(stage.systems), player_(stage.player), renderer_(stage.renderer), audio_(stage.audio), view_(stage.view),
          dust_(stage.dust), package_(stage.package), room_(stage.renderer.world()) {
        begin();
    }
    ~SceneHouse() override {
        if (!systems_.published) return;
        if (room_.revision != revision_) {
            if (ruins_) ruins_->abandon();
            return;
        }
        release();
        if (ruins_) ruins_->rebuild({}, false);
    }

    Target leaf(int door) const override {
        return rows_[door] < 0 ? Target{} : Target{.kind = Target::Kind::Door, .index = std::uint32_t(rows_[door])};
    }
    Door door(const Target& door) const override {
        const int i = leafOf(door);
        const auto leaf = player_.leaf(i);
        return {leaf.open, shut(leaf), bolts_[i] != 0, seals_[i] != 0};
    }
    void open(const Target& door, bool open) override {
        if (open) player_.open(leafOf(door));
        else player_.shut(leafOf(door));
    }
    void lock(const Target& door, bool locked) override {
        bolts_[leafOf(door)] = locked;
        player_.bar(bolts_);
    }
    void seal(const Target& door, bool sealed) override { seals_[leafOf(door)] = sealed; }
    std::span<const std::uint8_t> seals() const override { return seals_; }

    std::string_view drag(const Target& piece, float speed) override {
        const Thing* owner = thing(piece);
        if (!owner || owner->kind != Target::Kind::Object || owner->body < 0 || !(owner->placed || owner->body < room_.movingEnd()))
            return "só uma peça da Biblioteca com colisão se arrasta. Marque a colisão no inspetor dela ou escolha outra.";
        if (!player_.hidden(owner->id) && player_.drag(owner->body, speed)) {
            pulled_ = piece;
            rest_ = room_.bodies[owner->body];
            shown_ = *systems_.targets->at(piece);
        }
        return {};
    }
    void drop() override {
        player_.drop();
        settle();
    }

    void examine(const Target& piece, std::string_view note) override {
        player_.examine(Exploration::Study{middle(piece), std::string(note)});
    }

    std::string strike(const Target& at, int force, float radius, const Target& by) override {
        const vec3 asked = at.kind == Target::Kind::Point ? at.point : middle(at);
        vec3 point = asked;
        bool open = false;
        try {
            if (shared_) {
                const auto struck = shared_->strike(point, at.kind == Target::Kind::Point ? at.normal : vec3(0), force, radius, by);
                if (!struck) return {};
                open = *struck;
            } else {
                if (!ruins().embed(point, Structure::reach)) return {};
                auto blows = blows_;
                blows.push_back({point, std::uint32_t(force), std::uint32_t(std::lround(100 * radius)), 1});
                open = ruins().rebuild(blows, false).kind == Ruins::Outcome::Kind::Broken;
                if (open) blows_ = std::move(blows);
            }
        } catch (const std::runtime_error& cause) { // A estrutura não acompanha o pacote.
            return cause.what();
        }
        const vec3 way = at.kind == Target::Kind::Point && at.normal != vec3(0) ? at.normal : asked - point;
        const vec3 normal = glm::length(way) > 1e-3f ? glm::normalize(way) : vec3(0, 1, 0);
        if (!shared_) { // Numa ocorrência, a poeira e o som são da estrutura dela.
            dust_.breach(point, normal, true, open && radius >= collapseHole, view_.time);
            if (open) audio_.effect(2, point);
        }
        static const EventId struck = eventNamed("casa.golpeada");
        Signal fact{struck, {}, {}, {}};
        fact.out[0].target = {.kind = Target::Kind::Point, .point = point, .normal = normal};
        fact.out[1].target = by;
        fact.out[2].number = force;
        fact.out[3].boolean = open;
        systems_.signals.push(fact);
        return {};
    }

    void share(Structure& structure) override { shared_ = &structure; }
    bool clear(float reach) override {
        const vec3 ahead = glm::normalize(view_.forward);
        Ruins* const all = shared_ ? &shared_->ruins() : ruins_ ? &*ruins_ : nullptr;
        if (!all || !all->clear(view_.eye, ahead, reach)) return false;
        const float behind = reach + .4f; // A mão vai até o que estava atrás do escombro.
        player_.used(Handling::Take, {view_.eye + ahead * player_.gaze(view_, behind), -ahead});
        return true;
    }

    std::string_view sit(const Target& seat, float eyes) override {
        const auto at = systems_.targets->at(seat);
        if (!at) return "o assento não tem lugar na cena. Escolha um objeto ou um ponto.";
        player_.sit(view_, *at, eyes);
        if (systems_.items) systems_.items->lower();
        seat_ = seat;
        eyes_ = eyes;
        return {};
    }
    Target seat() const override {
        if (player_.riding()) return systems_.targets->named("colocado/cabine").value_or(Target{});
        return player_.seated() ? seat_ : Target{};
    }
    void touch(const Target& at, Handling how, float lift) override {
        if (at.kind == Target::Kind::Door) {
            const int i = leafOf(at);
            auto grip = player_.knob(i, view_.eye);
            grip->point.y += lift;
            player_.used(how, *grip, i);
        } else if (const auto grip = systems_.targets->grip(at)) player_.used(how, {*grip, {0, 1, 0}});
        else player_.used(how, player_.contact(view_, middle(at)));
    }
    bool can(Gear gear) const override { return player_.who().can(gear); }
    void torch(bool on) override { view_.flashlight = on && can(Gear::Flashlight); }
    bool torch() const override { return view_.flashlight; }
    void stance(Stance& pose) const override {
        if (player_.seated()) pose.firstPerson = pose.hidden = true;
    }

    std::string_view key() const override { return "casa"; }

    void translate(glm::vec3 d) override {
        if (pulled_) {
            shown_ += d;
            rest_.center += glm::vec2(d.x, d.z);
        }
        for (Ruins::Blow& blow : blows_) blow.point += d;
        if (ruins_) ruins_->rebase(room_.frame);
    }

    void advance(float dt) override {
        if (room_.revision != revision_) {
            if (ruins_) ruins_->abandon();
            blows_.clear();
            player_.settle();
            player_.rise();
            begin();
        }
        if (ruins_ && ruins_->rubble) {
            ruins_->rubble->follow(room_);
            ruins_->advance(dt);
        }
        settle();
        static const EventId changed = eventNamed("porta.mudou"), bolted = eventNamed("porta.travada");
        for (int i = 0; i < room_.doors; ++i) {
            const auto leaf = player_.leaf(i);
            if (leaf.angle > sealAngle) seals_[i] = 0;
            if (shut(leaf) == bool(closed_[i])) continue;
            closed_[i] = shut(leaf);
            tell(changed, i, !closed_[i]);
        }
        if (const int tried = player_.refused(); tried >= 0) tell(bolted, tried, false);
        cross();
    }

    void save(Json& out) const override {
        for (int i = 0; i < room_.doors; ++i) {
            if (rows_[i] < 0) continue;
            if (bolts_[i]) out["trancadas"].push_back(room_.things[rows_[i]].id);
            if (seals_[i]) out["vedadas"].push_back(room_.things[rows_[i]].id);
        }
        if (!blows_.empty()) {
            for (const auto& blow : blows_)
                out["golpes"].push_back({{"ponto", snapshot::writePoint(view_.origin,blow.point)}, {"forca", blow.pd}, {"centimetros", blow.centimeters}});
            const auto stones = ruins_->rubble->snapshot();
            snapshot::Archive<false>{out,view_.origin}.field("escombros", stones, debris);
        }
        if (const auto& tow = player_.towed()) {
            Json& held = out["arrasto"];
            held = {{"movel", systems_.targets->saved(pulled_)}, {"lugar", snapshot::writePoint(view_.origin,*systems_.targets->at(pulled_))}};
            if (tow->pulled) held["velocidade"] = tow->speed;
        }
        if (const auto& study = player_.studying())
            out["exame"] = {{"lugar", snapshot::writePoint(view_.origin,study->point)}, {"nota", study->note}, {"foco", study->focus}, {"aberto", study->open}};
        if (player_.seated() && !player_.riding())
            out["assento"] = {{"em", seat_.kind == Target::Kind::Point ? snapshot::writePoint(view_.origin,seat_.point) : Json(systems_.targets->saved(seat_))},
                              {"olhos", eyes_}};
    }

    void check(const Json& in) const override {
        need(in.is_object());
        for (const char* name : {"trancadas", "vedadas"}) {
            if (!in.contains(name)) continue;
            need(in[name].is_array());
            for (const Json& id : in[name]) {
                need(id.is_string());
                known(id, Target::Kind::Door, "a porta");
            }
        }
        if (in.contains("arrasto")) {
            const Json& held = in["arrasto"];
            need(held.is_object() && held.contains("movel") && held["movel"].is_string() && held.contains("lugar") && snapshot::savedPoint(held["lugar"], room_.heightGrid.get()) &&
                 (!held.contains("velocidade") || isNumber(held, "velocidade", 0, 100)));
            known(held["movel"], Target::Kind::Object, "o móvel");
        }
        if (in.contains("exame")) {
            const Json& study = in["exame"];
            need(study.is_object() && study.contains("lugar") && snapshot::savedPoint(study["lugar"], room_.heightGrid.get()) && study.contains("nota") && study["nota"].is_string() &&
                 study["nota"].get_ref<const std::string&>().size() <= 1024 && isNumber(study, "foco", 0, 1) &&
                 study.contains("aberto") && study["aberto"].is_boolean());
        }
        if (in.contains("assento")) {
            const Json& seat = in["assento"];
            need(seat.is_object() && isNumber(seat, "olhos", 0, 10) && seat.contains("em") && (seat["em"].is_string() || snapshot::savedPoint(seat["em"], room_.heightGrid.get())));
            if (seat["em"].is_string()) need(bool(systems_.targets->named(seat["em"].get_ref<const std::string&>())),
                                             "o assento do jogador não existe mais neste lugar");
        }
        if (!in.contains("golpes")) return;
        need(in["golpes"].is_array());
        try {
            const auto [blows, stones] = damageOf(in, room_.heightGrid.get(),view_.origin);
            ruins().check(blows, &*stones);
        } catch (const std::exception&) {
            throw std::invalid_argument("os rombos salvos não servem para esta casa");
        }
    }

    void load(const Json& in) override {
        release();
        player_.examine(std::nullopt);
        player_.rise();
        begin();
        const auto mark = [&](const char* name, std::vector<std::uint8_t>& doors) {
            if (!in.is_null() && in.contains(name))
                for (const Json& id : in[name]) doors[room_.thing(id.get_ref<const std::string&>())->body] = 1;
        };
        mark("trancadas", bolts_);
        mark("vedadas", seals_);
        player_.bar(bolts_);
        auto [blows, stones] = damageOf(in, room_.heightGrid.get(),view_.origin);
        blows_ = std::move(blows);
        if (!blows_.empty() || ruins_) {
            ruins().rebuild(blows_, true, stones ? &*stones : nullptr);
            ++room_.shifted; // Outra casa pode ter o mesmo número de corpos.
        }
        if (in.is_null()) return;
        if (const auto held = in.find("arrasto"); held != in.end()) {
            const Target piece = *systems_.targets->named((*held)["movel"].get_ref<const std::string&>());
            if (thing(piece)->placed) systems_.targets->move(piece, {.kind = Target::Kind::Point, .point = snapshot::readPoint(view_.origin,(*held)["lugar"])});
            if (held->contains("velocidade")) drag(piece, (*held)["velocidade"].get<float>());
        }
        if (const auto study = in.find("exame"); study != in.end())
            player_.examine(Exploration::Study{snapshot::readPoint(view_.origin,(*study)["lugar"]), (*study)["nota"].get<std::string>(), (*study)["foco"].get<float>(),
                                               (*study)["aberto"].get<bool>()});
        if (const auto seat = in.find("assento"); seat != in.end()) {
            const Json& at = (*seat)["em"];
            sit(at.is_string() ? *systems_.targets->named(at.get_ref<const std::string&>())
                               : Target{.kind = Target::Kind::Point, .point = snapshot::readPoint(view_.origin,at)},
                (*seat)["olhos"].get<float>());
        }
    }

private:
    static bool shut(const Exploration::Leaf& leaf) { return !leaf.open && leaf.angle <= shutAngle; }

    // As portas como estão agora, sem tranca nem vedação.
    void begin() {
        revision_ = room_.revision;
        rows_.assign(room_.doors, -1);
        for (int i = 0; i < int(room_.things.size()); ++i)
            if (room_.things[i].kind == Target::Kind::Door) rows_[room_.things[i].body] = i;
        bolts_.assign(room_.doors, 0);
        seals_.assign(room_.doors, 0);
        closed_.resize(room_.doors);
        sides_.assign(room_.doors, 0);
        passage_ = -1;
        for (int i = 0; i < room_.doors; ++i) closed_[i] = shut(player_.leaf(i));
        player_.bar(bolts_);
    }

    // Quem passa pelo vão só atravessou quando se afasta da folha: até lá pode voltar.
    void cross() {
        static const EventId crossed = eventNamed("porta.atravessou");
        const glm::vec2 eye{view_.eye.x, view_.eye.z};
        for (int i = 0; i < room_.doors; ++i) {
            const Body& door = room_.bodies[i];
            const glm::vec2 offset = eye - door.center, side{-door.axis.y, door.axis.x};
            const bool wide = door.half.x > door.half.y;
            const float along = glm::dot(offset, wide ? door.axis : side), depth = glm::dot(offset, wide ? side : door.axis);
            const bool story = view_.eye.y > door.bottom && view_.eye.y < door.top + .5f;
            const auto now = std::int8_t(depth < 0 ? -1 : 1);
            const auto before = std::exchange(sides_[i], now);
            // Sem lado conhecido, a partida acaba de abrir com ele no vão.
            if (story && std::abs(along) <= (wide ? door.half.x : door.half.y) && (before ? before != now : std::abs(depth) <= clearance))
                passage_ = i;
            if (passage_ != i || std::abs(depth) <= clearance) continue;
            passage_ = -1;
            tell(crossed, i, room_.zone(view_.eye) != nullptr);
        }
    }

    void known(const Json& id, Target::Kind kind, const char* what) const {
        const auto& name = id.get_ref<const std::string&>();
        const Thing* owner = room_.thing(name);
        need(owner && owner->kind == kind && owner->body >= 0,
             std::string(what) + " \"" + name + "\" da partida salva não existe mais neste lugar");
    }

    // Avisa os blueprints do que houve com a porta `i`.
    void tell(EventId event, int i, bool open) {
        if (rows_[i] < 0) return;
        const Target door{Target::Kind::Door, std::uint32_t(rows_[i]), 0};
        Signal fact{event, {}, {}, door};
        fact.out[0].target = door;
        fact.out[1].boolean = open;
        systems_.signals.push(fact);
    }

    // A estrutura só se lê do disco no primeiro golpe.
    Ruins& ruins() const {
        if (!ruins_)
            ruins_.emplace(renderer_, Demolition::load(std::filesystem::path(package_).replace_extension(".estrutura"), package_), 0);
        return *ruins_;
    }

    const Thing* thing(const Target& target) const {
        return target.index < room_.things.size() && room_.things[target.index].kind == target.kind ? &room_.things[target.index] : nullptr;
    }
    int leafOf(const Target& door) const { return room_.things[door.index].body; }

    // O meio de uma coisa, para onde se olha.
    vec3 middle(const Target& target) const {
        const auto at = systems_.targets->at(target);
        const Thing* owner = thing(target);
        if (owner && !owner->device.empty())
            if (const auto center = centerOf(room_.devices, owner->id, *at)) return *center;
        if (owner && owner->body >= 0) {
            const Body& box = player_.solid(owner->body);
            return point(box.center, (box.bottom + box.top) * .5f);
        }
        if (owner && owner->box) return point(owner->box->center, (owner->box->bottom + owner->box->top) * .5f) + *at - owner->at;
        return at.value_or(player_.feet());
    }

    // Desenha a peça arrastada onde ela está; largada, grava o lugar dela na cena.
    void settle() {
        const auto& tow = player_.towed();
        if (!tow) return;
        const Thing& piece = *thing(pulled_);
        // Uma regra a moveu ou escondeu: vale o que a cena já mostra.
        if (room_.bodies[piece.body] != rest_ || player_.hidden(piece.id)) return player_.settle();
        if (tow->pulled) {
            if (!piece.placed) return;
            const vec3 now = *systems_.targets->at(pulled_);
            if (now != std::exchange(shown_, now)) renderer_.slideModel(piece.id, now, piece.yaw, piece.scale);
            return;
        }
        const Target here{.kind = Target::Kind::Point, .point = *systems_.targets->at(pulled_)};
        player_.settle();
        if (piece.placed && !systems_.targets->move(pulled_, here).empty()) redraw(piece); // Sem piso embaixo, ela volta.
    }
    // Larga a peça onde a cena a tem, sem o arrasto.
    void release() {
        if (!player_.towed()) return;
        player_.settle();
        if (const Thing& piece = *thing(pulled_); piece.placed && !player_.hidden(piece.id)) redraw(piece);
    }
    void redraw(const Thing& piece) { renderer_.placeModel(piece.id, *systems_.targets->at(pulled_), piece.yaw, piece.scale); }

    Systems& systems_;
    Exploration& player_;
    Renderer& renderer_;
    Audio& audio_;
    View& view_;
    DustEffects& dust_;
    const std::filesystem::path& package_;
    Room& room_;
    std::uint32_t revision_{};
    // Por porta: a linha em Room::things (-1: a planta não diz qual é), tranca, vedação e se estava encostada no último quadro.
    std::vector<int> rows_;
    std::vector<std::int8_t> sides_; // De que lado de cada porta o jogador está; zero: ainda não se sabe.
    int passage_ = -1;               // Porta que ele cruza agora.
    std::vector<std::uint8_t> bolts_, seals_, closed_;
    Target pulled_, seat_; // O móvel arrastado e o assento; valem enquanto o jogador está neles.
    vec3 shown_{};         // Onde a peça arrastada foi desenhada.
    Body rest_;            // Onde a cena a tem enquanto isso.
    float eyes_ = 0;
    std::vector<Ruins::Blow> blows_;
    mutable std::optional<Ruins> ruins_;
    Structure* shared_ = nullptr; // A da ocorrência, que a grava e avança.
};

} // namespace

std::unique_ptr<Domain> openHouse(const SceneStage& stage) {
    auto house = std::make_unique<SceneHouse>(stage);
    stage.systems.house = house.get();
    return house;
}

} // namespace venn
