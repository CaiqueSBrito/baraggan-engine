#pragma once

#include "../domain.hpp"

#include <memory>

namespace venn {

struct SceneStage;
struct Systems;
struct View;
class SceneTargets;
class Acoustics;
class Audio;

std::unique_ptr<Domain> openSounds(const SceneStage& stage);
std::unique_ptr<Domain> openSounds(Systems& systems, SceneTargets& targets, Acoustics& acoustics, Audio& audio, const View& view);

} // namespace venn
