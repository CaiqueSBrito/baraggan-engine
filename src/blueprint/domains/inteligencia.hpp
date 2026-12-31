#pragma once

#include "../domain.hpp"
#include "../systems.hpp"
#include "../../intelligence/memory.hpp"

#include <memory>
#include <utility>

namespace venn {

struct SceneStage;
class Exploration;
class SceneTargets;
class IntelligenceDomain final : public Domain {
public:
    using Present = bool (*)(const Exploration&, const SceneTargets&, const Target&, std::string_view);
    static constexpr std::string_view domainKey = "inteligencia";
    explicit IntelligenceDomain(std::shared_ptr<const intelligence::Package> package, const Exploration& player,
                                const SceneTargets& targets, Present present)
        : package_(std::move(package)), memory_(package_.get()), player_(player), targets_(targets), present_(present) {}
    std::string_view key() const override { return domainKey; }
    bool present(const Target& target, std::string_view id) const { return present_(player_, targets_, target, id); }
    void advance(float seconds) override { memory_.advance(seconds); }
    void save(nlohmann::json& out) const override;
    void check(const nlohmann::json& in) const override;
    void load(const nlohmann::json& in) override;
    intelligence::Memory& memory() { return memory_; }
    const intelligence::Memory& memory() const { return memory_; }
private:
    std::shared_ptr<const intelligence::Package> package_;
    intelligence::Memory memory_;
    const Exploration& player_;
    const SceneTargets& targets_;
    Present present_;
};

inline IntelligenceDomain* intelligenceDomain(const Systems& systems) {
    for (auto* domain : systems.domains)
        if (domain->key() == IntelligenceDomain::domainKey) return static_cast<IntelligenceDomain*>(domain);
    return nullptr;
}
std::unique_ptr<Domain> openIntelligence(const SceneStage& stage);
std::unique_ptr<Domain> openIntelligence(const Exploration&, const SceneTargets&);

} // namespace venn
