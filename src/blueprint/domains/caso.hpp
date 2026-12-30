#pragma once

#include "../domain.hpp"

#include <memory>

namespace venn {

struct SceneStage;

// Caderno, conversa, perguntas, objetivo, lições, guia e relatório.
std::unique_ptr<Domain> openStory(const SceneStage& stage);

}  // namespace venn
