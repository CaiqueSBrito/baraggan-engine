#pragma once

#include "../domain.hpp"

#include <memory>

namespace venn {

struct SceneStage;
struct Systems;
struct View;
class Exploration;
class Audio;
std::unique_ptr<Domain> openPeople(const SceneStage& stage);
std::unique_ptr<Domain> openPeople(Systems& systems, Exploration& player, Audio& audio, View& view);

} // namespace venn
