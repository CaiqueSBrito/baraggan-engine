#pragma once

#include "../domain.hpp"

#include <glm/vec3.hpp>

#include <memory>
#include <string_view>
#include <vector>

namespace venn {

struct SceneStage;
struct Beasts;
struct Being;
struct Downed;
class Habitat;

std::unique_ptr<Domain> openBeasts(const SceneStage& stage);
void beastsBeings(const Beasts& beasts, std::vector<Being>& out);
Habitat* beastsHabitat(Beasts& beasts);
const Habitat* beastsHabitat(const Beasts& beasts);
std::string_view beastsPresence(const Beasts& beasts, int presence);
void beastsDowned(const Beasts& beasts, std::vector<Downed>& out);
bool beastsLay(Beasts& beasts, std::string_view id, glm::vec3 feet);

} // namespace venn
