#pragma once

#include "workspace.hpp"

namespace venn::ui {
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr ImGuiWindowFlags fixed = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
} // namespace venn::ui
