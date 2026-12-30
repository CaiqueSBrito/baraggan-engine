#pragma once

#include "../domain.hpp"
#include <memory>

namespace venn {

struct SceneStage;
std::unique_ptr<Domain> openVehicle(const SceneStage& stage);

} // namespace venn
