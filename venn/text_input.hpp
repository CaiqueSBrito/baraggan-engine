#pragma once

#include <imgui.h>
#include <cfloat>
#include <cstddef>
#include <string>

// Campos de texto que editam a própria std::string, sem limite de tamanho.
namespace venn {
inline int resizeText(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto& buffer = *static_cast<std::string*>(data->UserData);
        buffer.resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = buffer.data();
    }
    return 0;
}

inline bool inputText(const char* label, const char* hint, std::string& value, float width = -FLT_MIN,
                      ImGuiInputTextFlags flags = 0) {
    ImGui::SetNextItemWidth(width);
    return ImGui::InputTextWithHint(label, hint, value.data(), value.capacity() + 1,
                                    flags | ImGuiInputTextFlags_CallbackResize, resizeText, &value);
}

inline bool inputMultiline(const char* label, std::string& value, ImVec2 size, ImGuiInputTextFlags flags = 0) {
    return ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, size,
                                     flags | ImGuiInputTextFlags_CallbackResize, resizeText, &value);
}
} // namespace venn
