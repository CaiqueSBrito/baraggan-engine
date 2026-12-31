#include "all.hpp"
#include "../nodes/veiculo.hpp"
#include "../../gameplay/scene_targets.hpp"
#include "../../render/view.hpp"

#include <nlohmann/json.hpp>
#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>

namespace venn {
namespace {
using Json = nlohmann::json;

bool inside(glm::dvec2 point, const glm::vec4& bounds) {
    return point.x >= bounds.x && point.x <= bounds.z && point.y >= bounds.y && point.y <= bounds.w;
}

// A direção é dona do veículo; o domínio só conserva a última amostra entregue às regras.
class VehicleEvents final : public Domain {
public:
    explicit VehicleEvents(const SceneStage& stage)
        : systems_(stage.systems), view_(stage.view), regions_(stage.regions) {
        systems_.vehicle = stage.driving;
        if (stage.driving) {
            stage.targets.add([car = stage.driving](std::vector<Being>& out) {
                // Índice máximo com serial zero separa o alvo fixo dos itens com serial e dos alvos da planta.
                out.push_back({.id = "cabine", .name = "Cabine", .kind = Target::Kind::Placed, .index = UINT32_MAX, .feet = car->seatPosition(), .radius = 0.f, .visible = false, .group = "veiculo"});
            });
            sample();
        }
    }
    ~VehicleEvents() override { systems_.vehicle = nullptr; }
    std::string_view key() const override { return "eventos_veiculo"; }

    void advance(float) override {
        if (!systems_.vehicle) return;
        const auto before = counts_;
        const auto from = previous_;
        sample();
        if (!from) return; // Primeira amostra de uma sessão anterior ao domínio.
        static const std::array events{eventNamed("veiculo.embarcou"), eventNamed("veiculo.saiu"),
                                       eventNamed("veiculo.estacionou"), eventNamed("veiculo.colidiu")};
        for (size_t i = 0; i < events.size(); ++i) {
            if (before[i] == counts_[i]) continue;
            Signal event{.event = events[i]};
            if (i == 3) event.out[0].number = systems_.vehicle->lastImpact();
            systems_.signals.push(event);
        }
        if (*from == *previous_) return;
        static const auto entered = eventNamed("veiculo.entrou_regiao");
        for (const auto& region : regions_) {
            if (inside(*previous_,region.bounds) && !inside(*from,region.bounds))
                systems_.signals.push({.event = entered, .out = {Value{.text = region.name}}, .filter = region.name});
        }
    }

    void save(Json& out) const override {
        if (previous_) out = {{"contadores",counts_},{"xz",{previous_->x,previous_->y}}};
    }
    void check(const Json& in) const override {
        const auto invalid = [] { throw std::invalid_argument("Amostra de eventos do veículo inválida."); };
        if (!in.contains("contadores") || !in.contains("xz")) invalid();
        const auto& counts = in.at("contadores");
        const auto& point = in.at("xz");
        if (!counts.is_array() || counts.size() != counts_.size() || !point.is_array() || point.size() != 2) invalid();
        for (const auto& v : counts)
            if (!v.is_number_unsigned() || v.get<uint64_t>() > UINT32_MAX) invalid();
        for (const auto& v : point) if (!v.is_number() || !std::isfinite(v.get<double>())) invalid();
    }
    void load(const Json& in) override {
        previous_.reset();
        if (!systems_.vehicle || in.is_null()) return;
        counts_ = in.at("contadores").get<decltype(counts_)>();
        previous_.emplace(in.at("xz")[0].get<double>(),in.at("xz")[1].get<double>());
    }

private:
    void sample() {
        const auto& car = *systems_.vehicle;
        counts_ = {car.boardings(), car.exits(), car.parkings(), car.impacts()};
        const auto at = view_.origin.toGlobal(LocalPoint{car.position()}).value;
        previous_.emplace(at.x,at.z);
    }
    Systems& systems_;
    const View& view_;
    std::span<const WorldRegion> regions_;
    std::array<unsigned,4> counts_{};
    std::optional<glm::dvec2> previous_;
};
} // namespace

std::unique_ptr<Domain> openVehicle(const SceneStage& stage) { return std::make_unique<VehicleEvents>(stage); }

} // namespace venn
