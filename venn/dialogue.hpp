#pragma once

#include "occurrence.hpp"
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn::dialogue {
// Ponte legada até a etapa B: dados gerados por scene/voices.py em dialogue.inc,
// incluído só por case.cpp.
struct Line { Resident actor; const char* text; float seconds; };
struct Topic { const char* id; const char* section; const char* title; const Line* line; };

// Estruturas genéricas carregadas em tempo de execução a partir de studio.npcs.
struct SpeechLine {
    std::string text;
    std::string title;
    std::string id;
    std::string grants;
    nlohmann::json when;
    std::optional<int> legacyOrder;
    float estimatedSeconds = 0.f;
};

struct SpeechCategory {
    std::string name;
    std::vector<SpeechLine> lines;
};

struct NpcDialogue {
    std::string id;
    std::string name;
    glm::vec3 position{};
    float yaw = 0.f;
    float height = 1.7f;
    float radius = 0.25f;
    std::optional<int> voiceActor;
    std::vector<SpeechCategory> categories;
    std::vector<SpeechLine> uncategorized;
};

float estimateDuration(std::string_view text);
std::string lineLabel(const SpeechLine& line, std::size_t maxChars = 48);
std::vector<NpcDialogue> loadDialogues(const nlohmann::json& data, std::string_view house = {});
std::vector<NpcDialogue> loadDialoguesFile(const std::filesystem::path& path, std::string_view house = {});
std::vector<NpcDialogue> loadDialoguesStudioPack(const std::filesystem::path& path, std::string_view house = {});
} // namespace venn::dialogue
