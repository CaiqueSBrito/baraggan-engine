#include "intelligence_stage.hpp"

#include "../actors/actors.hpp"
#include "../audio/acoustics.hpp"
#include "../audio/audio.hpp"
#include "../blueprint/domains/inteligencia.hpp"
#include "../blueprint/domains/pessoas.hpp"
#include "../blueprint/domains/som.hpp"
#include "../blueprint/nodes/pessoas.hpp"
#include "../gameplay/exploration.hpp"
#include "../gameplay/player_actions.hpp"
#include "../gameplay/scene_targets.hpp"
#include "../render/view.hpp"
#include "../world/scene.hpp"
#include "../world/studio.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace venn::diagnostics {
namespace {
constexpr float kStep = 1.f / 60.f;
constexpr std::size_t maxNotes = 16;

struct StageClock final : Clock {
    double first{}, seconds{}, elapsed{};
    double now() const override { return seconds; }
    double start() const override { return first; }
    double played() const override { return seconds; }
    double step() const override { return elapsed; }
    void advance() { elapsed = double(kStep) * 12.; seconds += elapsed; }
};

glm::vec3 point(const nlohmann::json& value) {
    glm::vec3 result;
    for (int i = 0; i < 3; ++i) {
        const double component = value.at(i).get<double>();
        if (!std::isfinite(component) || std::abs(component) > double(std::numeric_limits<float>::max()))
            throw IntelligenceStartError("O início pedido fica fora da cena.");
        result[i] = float(component);
    }
    return result;
}

glm::vec3 direction(const nlohmann::json& value) {
    glm::dvec3 v;
    for (int i = 0; i < 3; ++i) v[i] = value.at(i).get<double>();
    const double scale = std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    if (!std::isfinite(scale) || scale == 0.) throw std::runtime_error("Direção inválida no palco");
    v /= scale;
    v /= glm::length(v);
    const glm::vec3 out(v);
    if (!std::isfinite(out.x) || !std::isfinite(out.y) || !std::isfinite(out.z) ||
        (out.x == 0.f && out.z == 0.f))
        throw std::runtime_error("Direção vertical inválida no palco");
    return glm::normalize(out);
}

Playable choosePlayer(const Room& room, const std::filesystem::path& folder) {
    if (std::ranges::any_of(room.players, [](const Playable& who) { return who.plays; }))
        return *playableFrom(room.players);
    const auto cast = folder / "elenco.vig";
    if (!std::filesystem::is_regular_file(cast)) throw std::runtime_error("Elenco ausente no palco");
    return Actors(cast, {}).usual();
}

SDL_Scancode stageKey(const nlohmann::json& row, const PlayerActions& keys) {
    if (row.contains("interact")) return SDL_SCANCODE_E;
    if (!row.contains("key")) return SDL_SCANCODE_UNKNOWN;
    const auto& name = row.at("key").get_ref<const std::string&>();
    if (!std::ranges::any_of(PlayerActions::keys, [&](const char* key) { return name == key; }))
        throw std::runtime_error("Tecla desconhecida no palco");
    const auto key = PlayerActions::keyNamed(name);
    if (key != SDL_SCANCODE_E && !keys.at(key, false))
        throw std::runtime_error("Tecla sem ação no palco");
    return key;
}
} // namespace

struct IntelligenceStage::Impl {
    const nlohmann::json& scenario;
    std::filesystem::path package, folder;
    Room room;
    View view{};
    StageClock clock;
    Systems systems;
    PlayerActions keys;
    std::unique_ptr<Acoustics> acoustics;
    std::unique_ptr<Audio> audio;
    std::unique_ptr<Exploration> player;
    SceneTargets targets;
    std::unique_ptr<Domain> sounds, intelligence, people;
    Movement movement{};
    std::size_t nextInput{};
    std::uint32_t nextTick{};
    std::vector<std::string> notes;

    Impl(const nlohmann::json& source, std::shared_ptr<const intelligence::Package> candidate)
        : scenario(source), package(source.at("scene").at("package").get<std::string>()), folder(package.parent_path()) {
        if (!package.is_absolute() || package.filename() != "casa.vig")
            throw std::runtime_error("Pacote de cena inválido no palco");
        std::ifstream file(package, std::ios::binary | std::ios::ate);
        const std::streamoff bytes = file.tellg();
        if (!file || bytes < 0) throw std::runtime_error("Pacote de cena indisponível no palco");
        file.seekg(0);
        Header header{};
        std::vector<Batch> batches;
        std::vector<LightVolume> volumes;
        readRoomPackagePrefix(file, bytes, header, room, batches, volumes);
        Sectors sectors;
        auto sectorPath = package;
        sectors.open(sectorPath.replace_extension(".sectors"), std::uint64_t(bytes));
        Studio studio;
        auto studioPath = package;
        studio.load(room, batches, sectors, studioPath.replace_extension(".studio"));
        // Os domínios de criatura e de veículo pedem o jogo inteiro; o ensaio segue sem eles.
        if (room.creatures && !room.creatures->at("creatures").empty()) note("O ensaio não simula as criaturas desta cena.");
        if (room.drive) note("O ensaio não simula o veículo desta cena.");
        room.creatures.reset();
        room.drive.reset();

        view.motion.fill({1, 0, 0, 0});
        view.origin = room.frame;
        view.eye = point(source.at("start").at("eye"));
        view.forward = direction(source.at("start").at("forward"));
        if (room.heightGrid) {
            if (!room.heightGrid->sample(room.terrainXZ({view.eye.x, view.eye.z})))
                throw IntelligenceStartError("O início pedido fica fora da cena.");
        } else {
            glm::vec2 low(std::numeric_limits<float>::infinity());
            glm::vec2 high(-std::numeric_limits<float>::infinity());
            for (const auto& batch : batches) {
                low = glm::min(low, glm::vec2(batch.center.x - batch.half.x, batch.center.z - batch.half.z));
                high = glm::max(high, glm::vec2(batch.center.x + batch.half.x, batch.center.z + batch.half.z));
            }
            if (view.eye.x < low.x || view.eye.x > high.x || view.eye.z < low.y || view.eye.z > high.y)
                throw IntelligenceStartError("O início pedido fica fora da cena.");
        }
        acoustics = std::make_unique<Acoustics>(room);
        for (std::size_t i = 0; i < studio.ambients.size(); ++i)
            acoustics->setReverb(int(i), studio.ambients[i].reverb);
        acoustics->setReverb(Acoustics::outside, studio.echo);
        audio = std::make_unique<Audio>(Audio::WithoutDevice{}, folder / "audio.pack");
        audio->setRoom(room, *acoustics);
        player = std::make_unique<Exploration>(room, view, choosePlayer(room, folder));
        const glm::vec3 feet = view.eye - glm::vec3(0.f, player->who().eye, 0.f);
        const auto ground = player->ground(feet);
        if (!ground || std::abs(*ground - feet.y) > .5f)
            throw IntelligenceStartError("Não há piso a até meio metro dos pés no início pedido.");
        if (!player->canStand({feet.x, *ground, feet.z}))
            throw IntelligenceStartError("O corpo não cabe em pé no início pedido: há uma parede ou um móvel no lugar.");
        const float eye = view.eye.y = *ground + player->who().eye;
        player->stand(view);
        if (std::abs(view.eye.y - eye) > .001f || !player->canStand(player->feet()))
            throw IntelligenceStartError("O piso do início pedido não sustenta o corpo.");
        view.eye.y = eye;
        player->bindAnimations(folder, std::move(candidate));
        player->attach(audio.get());
        systems.published = false;
        systems.actions = &keys;
        systems.clock = &clock;
        systems.targets = &targets;
        systems.teleport = [](NodeCall& call, const Target&, std::string_view node) {
            call.stop(std::string(node) + ": o ensaio não teleporta o jogador");
        };
        keys.adopt(room.blueprints.get());
        clock.first = 3600. * source.at("start").value("hour", double(room.hour.value_or(10.5f)));
        player->join(&systems);
        if (const auto* machine = player->blueprintMachine()) room.controlled = machine->controlled();
        else room.controlled.reset();
        targets.open(*player, room, view);
        sounds = openSounds(systems, targets, *acoustics, *audio, view);
        systems.domains.push_back(sounds.get());
        intelligence = openIntelligence(*player, targets);
        systems.domains.push_back(intelligence.get());
        people = openPeople(systems, *player, *audio, view);
        systems.domains.push_back(people.get());
        targets.add([this](std::vector<Being>& out) { systems.people->beings(out); });
        acoustics->update(view);
        checkFailure();
    }

    ~Impl() {
        people.reset();
        intelligence.reset();
        sounds.reset();
        targets.close();
    }

    void note(std::string_view text) {
        if (notes.size() < maxNotes && !text.empty() && std::ranges::find(notes, text) == notes.end()) notes.emplace_back(text);
    }

    // Um blueprint que para por falta de um sistema não derruba o ensaio: vira nota, e os outros seguem.
    void checkFailure() { note(player->failure()); }

    void step(std::uint32_t tick) {
        if (tick != nextTick || tick >= scenario.at("ticks").get<std::uint32_t>())
            throw std::runtime_error("Sequência de passos inválida no palco");
        const auto& inputs = scenario.at("inputs");
        SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
        if (nextInput < inputs.size() && inputs.at(nextInput).at("tick").get<std::uint32_t>() == tick) {
            const auto& row = inputs.at(nextInput);
            key = stageKey(row, keys);
            if (row.contains("move"))
                movement.direction = {row.at("move").at(0).get<float>(), row.at("move").at(1).get<float>()};
            if (row.contains("look")) view.forward = direction(row.at("look"));
            ++nextInput;
        }
        targets.frame(view);
        if (key != SDL_SCANCODE_UNKNOWN) {
            keys.press(key);
            if (!player->focused() && !systems.people->pinned()) {
                const auto action = keys.at(key, false);
                bool consumed = action && player->request(*action, true);
                checkFailure();
                const bool house = key == SDL_SCANCODE_E && player->usable();
                if (!consumed && !house && action) consumed = player->request(*action, false);
                checkFailure();
                if (!consumed && key == SDL_SCANCODE_E) player->interact();
                checkFailure();
            }
        }
        view.time += kStep;
        clock.advance();
        player->circuits(view, kStep);
        checkFailure();
        player->animate(folder, kStep);
        checkFailure();
        for (Domain* domain : systems.domains) {
            domain->advance(kStep);
            checkFailure();
        }
        Movement controls = movement;
        systems.people->restrain(controls);
        player->advance(view, controls, kStep, *audio);
        checkFailure();
        acoustics->update(view);
        if (key != SDL_SCANCODE_UNKNOWN) keys.release(key);
        ++nextTick;
    }
};

IntelligenceStage::IntelligenceStage(const nlohmann::json& scenario, std::shared_ptr<const intelligence::Package> candidate)
    : impl_(std::make_unique<Impl>(scenario, std::move(candidate))) {}
IntelligenceStage::~IntelligenceStage() = default;
const Machine* IntelligenceStage::machine() const { return impl_->player->blueprintMachine(); }
const std::filesystem::path& IntelligenceStage::scenePackage() const { return impl_->package; }
GlobalPoint IntelligenceStage::global(glm::vec3 local) const { return impl_->room.frame.toGlobal(LocalPoint{local}); }
std::span<const std::string> IntelligenceStage::notes() const { return impl_->notes; }
void IntelligenceStage::step(std::uint32_t tick) { impl_->step(tick); }
} // namespace venn::diagnostics
