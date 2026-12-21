#pragma once

#include "occurrence_spec.hpp"
#include <nlohmann/json_fwd.hpp>
#include <vector>

namespace venn {
struct View;

class OccurrenceContract {
public:
    explicit OccurrenceContract(const OccurrenceSpec& spec);
    int aimed(const View& view) const;
    bool collect(const View& view);
    bool complete() const;
    void save(nlohmann::json& out) const;
    void load(const nlohmann::json& in);
    void drawEvidence() const;

private:
    const OccurrenceSpec& spec_;
    std::vector<bool> collected_;
};

} // namespace venn
