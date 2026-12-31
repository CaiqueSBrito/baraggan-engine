#include "all.hpp"

#include "../../audio/acoustics.hpp"
#include "../../audio/audio.hpp"
#include "../nodes/som.hpp"
#include "../../gameplay/scene_targets.hpp"
#include "../../gameplay/snapshot.hpp"
#include "../../render/view.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::vec3;
using Json = nlohmann::json;

constexpr std::size_t maxHeld = 8;

class SceneSounds final : public Sounds, public Domain {
public:
    SceneSounds(Systems& systems, SceneTargets& targets, Acoustics& acoustics, Audio& audio, const View& view)
        : systems_(systems), targets_(targets), acoustics_(acoustics), audio_(audio), view_(view) {
        systems_.sounds = this;
    }
    ~SceneSounds() override { hush(); }

    bool known(std::string_view clip, bool held) const override { return audio_.has(clip) || (!held && Audio::effectNamed(clip) >= 0); }
    void play(std::string_view clip, const Target& at, float volume) override {
        const auto place = at ? source(at) : view_.eye;
        if (const int effect = Audio::effectNamed(clip); effect >= 0) {
            if (place) audio_.effect(effect, *place, volume);
        } else if (!at) audio_.ui(clip, volume);
        else if (place) audio_.play(clip, *place, volume);
    }
    bool hold(std::string_view name, std::string_view clip, float volume, const Target& at) override {
        const auto found = std::ranges::find(held_, name, &Held::name);
        if (found != held_.end() && (volume <= 0 || found->clip != clip || bool(found->at) != bool(at))) {
            audio_.stopLoop(found->loop);
            held_.erase(found);
            return volume <= 0 || hold(name, clip, volume, at);
        }
        if (volume <= 0) return true;
        if (found != held_.end()) {
            found->volume = volume;
            found->at = at;
            return true;
        }
        if (held_.size() == maxHeld) return false;
        held_.push_back({std::string(name), std::string(clip), volume, at, {}, 0});
        return true;
    }
    void noise(const Target& at, float strength) override {
        if (const auto place = source(at); place && strength > 0) next_.push_back({*place, strength, at});
    }
    bool help(const Target& from, float strength) override {
        if (from.kind != Target::Kind::Player && from.kind != Target::Kind::Npc) return false;
        const auto point = targets_.at(from);
        if (!point) return false;
        if (strength > 0) next_.push_back({*point + vec3(0, 1, 0), strength, from, true});
        return true;
    }
    float received(const Target& source, const Target& ear, float reach) const override {
        const auto from = targets_.middle(source), to = targets_.middle(ear);
        if (!from || !to) return 0;
        const float away = glm::distance(*from, *to);
        if (away >= reach) return 0;
        return acoustics_.hear(field(*to, reach), *to, *from).gain * (1 - away / reach);
    }
    std::span<const Noise> noises() const override { return now_; }

    std::string_view key() const override { return "som"; }
    void translate(glm::vec3 d) override {
        for (auto& one : now_) {
            one.at += d;
            if (one.from.kind == Target::Kind::Point) one.from.point += d;
        }
        for (auto& one : next_) {
            one.at += d;
            if (one.from.kind == Target::Kind::Point) one.from.point += d;
        }
        for (Held& one : held_)
            if (one.at.kind == Target::Kind::Point) one.at.point += d;
    }
    void advance(float) override {
        now_.swap(next_);
        next_.clear();
        for (auto one = held_.begin(); one != held_.end();) {
            if (!one->saved.empty()) one->at = targets_.named(std::exchange(one->saved, {})).value_or(Target{});
            const auto place = one->at ? targets_.middle(one->at) : std::optional(vec3(0));
            if (!place) { // O alvo saiu da cena, e o som dele também.
                audio_.stopLoop(one->loop);
                one = held_.erase(one);
                continue;
            }
            if (!one->loop || !audio_.setLoop(one->loop, one->volume, 1, *place)) {
                one->loop = audio_.loop(one->clip, *place, bool(one->at));
                if (one->loop) audio_.setLoop(one->loop, one->volume, 1, *place);
            }
            ++one;
        }
    }
    void save(Json& out) const override {
        for (const Held& one : held_) {
            Json saved{{"som", one.clip}, {"volume", one.volume}};
            if (one.at.kind == Target::Kind::Point) saved["ponto"] = snapshot::writePoint(view_.origin,one.at.point);
            else if (one.at) {
                auto id = targets_.saved(one.at);
                if (id.empty()) continue;
                saved["alvo"] = std::move(id);
            }
            out["continuos"][one.name] = std::move(saved);
        }
    }
    void check(const Json& in) const override { read(in); }
    void load(const Json& in) override {
        hush();
        now_.clear();
        next_.clear();
        if (!in.is_null()) held_ = read(in);
    }

private:
    // De onde o som sai. O do jogador, da altura dos olhos: é o que ele tem nas mãos ou na frente do rosto.
    std::optional<vec3> source(const Target& at) const { return at.kind == Target::Kind::Player ? view_.eye : targets_.middle(at); }

    struct Held {
        std::string name, clip;
        float volume{};
        Target at;         // Vazio: direto para o jogador.
        std::string saved; // O alvo do arquivo, até a cena toda voltar.
        int loop{};
    };
    std::vector<Held> read(const Json& in) const {
        const auto need = [](bool right) {
            if (!right) throw std::invalid_argument("a parte \"som\" do arquivo está errada");
        };
        need(in.is_object() && in.size() == 1 && in.contains("continuos"));
        const Json& all = in["continuos"];
        need(all.is_object() && all.size() <= maxHeld);
        std::vector<Held> out;
        for (const auto& [name, saved] : all.items()) {
            need(saved.is_object() && saved.contains("som") && saved["som"].is_string() && saved.contains("volume") &&
                 saved["volume"].is_number() && saved["volume"] >= 0 && saved["volume"] <= 1);
            Held one{name, saved["som"], saved["volume"], {}, {}, 0};
            if (const auto at = saved.find("ponto"); at != saved.end()) {
                need(snapshot::savedPoint(*at,targets_.heightGrid()));
                one.at = {.kind = Target::Kind::Point, .point = snapshot::readPoint(view_.origin,*at)};
            } else if (const auto id = saved.find("alvo"); id != saved.end()) {
                need(id->is_string() && !id->get_ref<const std::string&>().empty());
                one.saved = *id;
            }
            out.push_back(std::move(one));
        }
        return out;
    }
    void hush() {
        for (const Held& one : held_) audio_.stopLoop(one.loop);
        held_.clear();
    }
    // O caminho do som até este ouvido. Guarda os últimos quatro: quem escuta costuma perguntar de novo do mesmo lugar.
    Acoustics::Field& field(vec3 ear, float reach) const {
        for (Ear& one : ears_)
            if (one.field.complete && one.field.revision == acoustics_.revision() && one.reach >= reach &&
                acoustics_.fits(one.field) && glm::distance(one.field.origin, ear) < .25f) return one.field;
        Ear& one = ears_[oldest_];
        oldest_ = (oldest_ + 1) % ears_.size();
        one.reach = reach;
        acoustics_.start(one.field, ear, reach);
        acoustics_.expand(one.field, std::numeric_limits<int>::max());
        return one.field;
    }

    Systems& systems_;
    SceneTargets& targets_;
    Acoustics& acoustics_;
    Audio& audio_;
    const View& view_;
    std::vector<Held> held_;
    std::vector<Noise> now_, next_;
    struct Ear { Acoustics::Field field; float reach{}; };
    mutable std::array<Ear, 4> ears_;
    mutable std::size_t oldest_{};
};

} // namespace

std::unique_ptr<Domain> openSounds(Systems& systems, SceneTargets& targets, Acoustics& acoustics, Audio& audio, const View& view) {
    return std::make_unique<SceneSounds>(systems, targets, acoustics, audio, view);
}

std::unique_ptr<Domain> openSounds(const SceneStage& stage) {
    return openSounds(stage.systems, stage.targets, stage.acoustics, stage.audio, stage.view);
}

} // namespace venn
