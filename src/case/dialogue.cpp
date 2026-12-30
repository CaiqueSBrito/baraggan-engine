#include "dialogue.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

namespace venn::dialogue {
namespace {
using Json = nlohmann::json;

bool isBlank(std::string_view text) {
    return std::ranges::all_of(text, [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
    });
}

bool hasNullByte(std::string_view text) {
    return text.find('\0') != std::string_view::npos;
}

std::string trim(std::string_view text) {
    std::size_t first = 0;
    while (first < text.size() && (text[first] == ' ' || text[first] == '\t' ||
           text[first] == '\r' || text[first] == '\n' || text[first] == '\f' || text[first] == '\v'))
        ++first;
    std::size_t last = text.size();
    while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t' ||
           text[last - 1] == '\r' || text[last - 1] == '\n' || text[last - 1] == '\f' || text[last - 1] == '\v'))
        --last;
    return std::string(text.substr(first, last - first));
}

std::size_t countCodePoints(std::string_view text) {
    std::size_t count = 0;
    for (unsigned char c : text)
        if ((c & 0xC0u) != 0x80u) ++count;
    return count;
}

float requireFiniteFloat(const Json& value, const std::string& owner, const char* field) {
    if (!value.is_number() || value.is_boolean())
        throw std::runtime_error(owner + ": " + field + " inválido (esperado número finito)");
    const double number = value.get<double>();
    if (!std::isfinite(number))
        throw std::runtime_error(owner + ": " + field + " inválido (esperado número finito)");
    return static_cast<float>(number);
}

int requireNonNegativeInt(const Json& value, const std::string& owner, const char* field) {
    if (!value.is_number_integer() || value.is_boolean())
        throw std::runtime_error(owner + ": " + field + " inválido (esperado inteiro >= 0)");
    const auto number = value.get<std::int64_t>();
    if (number < 0 || number > INT32_MAX)
        throw std::runtime_error(owner + ": " + field + " inválido (esperado inteiro >= 0)");
    return static_cast<int>(number);
}

SpeechLine parseLine(const Json& item, const std::string& prefix) {
    if (!item.is_object())
        throw std::runtime_error(prefix + ": fala inválida");
    const auto textIt = item.find("text");
    if (textIt == item.end() || !textIt->is_string())
        throw std::runtime_error(prefix + ": fala sem texto");
    SpeechLine line;
    line.text = textIt->get<std::string>();
    if (hasNullByte(line.text) || isBlank(line.text))
        throw std::runtime_error(prefix + ": fala sem texto válido");

    if (const auto it = item.find("title"); it != item.end() && !it->is_null()) {
        if (!it->is_string())
            throw std::runtime_error(prefix + ": título de fala inválido");
        line.title = it->get<std::string>();
        if (hasNullByte(line.title))
            throw std::runtime_error(prefix + ": título de fala inválido");
    }
    if (const auto it = item.find("id"); it != item.end()) {
        if (!it->is_string())
            throw std::runtime_error(prefix + ": identificador de fala inválido");
        line.id = it->get<std::string>();
        if (hasNullByte(line.id) || isBlank(line.id))
            throw std::runtime_error(prefix + ": identificador de fala inválido");
    }
    if (const auto it = item.find("grants"); it != item.end()) {
        if (!it->is_string())
            throw std::runtime_error(prefix + ": campo grants de fala inválido");
        line.grants = it->get<std::string>();
        if (hasNullByte(line.grants) || isBlank(line.grants))
            throw std::runtime_error(prefix + ": campo grants de fala inválido");
    }
    if (const auto it = item.find("when"); it != item.end()) {
        if (!it->is_object())
            throw std::runtime_error(prefix + ": campo when de fala inválido");
        line.when = *it;
    }
    if (const auto it = item.find("legacy_order"); it != item.end())
        line.legacyOrder = requireNonNegativeInt(*it, prefix, "legacy_order");

    line.estimatedSeconds = estimateDuration(line.text);
    return line;
}

std::string truncateUtf8(std::string_view text, std::size_t maxChars) {
    if (maxChars == 0) return {};
    std::size_t chars = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if ((c & 0xC0u) != 0x80u) {
            if (chars == maxChars) return std::string(text.substr(0, i)) + "...";
            ++chars;
        }
        ++i;
    }
    return std::string(text);
}
} // namespace

float estimateDuration(std::string_view text) {
    return std::max(1.8f, static_cast<float>(countCodePoints(text)) / 14.0f);
}

std::string lineLabel(const SpeechLine& line, std::size_t maxChars) {
    if (!isBlank(line.title)) return line.title;
    std::string collapsed;
    collapsed.reserve(line.text.size());
    bool inSpace = true;
    for (char ch : line.text) {
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!inSpace) {
                collapsed.push_back(' ');
                inSpace = true;
            }
        } else {
            collapsed.push_back(ch);
            inSpace = false;
        }
    }
    if (!collapsed.empty() && collapsed.back() == ' ') collapsed.pop_back();
    return truncateUtf8(collapsed, maxChars);
}

std::vector<NpcDialogue> loadDialogues(const Json& data, std::string_view house) {
    if (!data.is_object())
        throw std::runtime_error("Documento de falas inválido (esperado objeto JSON)");
    const Json* studio = &data;
    if (const auto it = data.find("studio"); it != data.end()) {
        if (!it->is_object())
            throw std::runtime_error("Bloco studio inválido");
        studio = &(*it);
    }
    const auto npcsIt = studio->find("npcs");
    if (npcsIt == studio->end()) return {};
    if (!npcsIt->is_object())
        throw std::runtime_error("Bloco de NPCs inválido");

    const std::string prefix = house.empty() ? std::string{} : std::string(house) + "/npc/";
    std::vector<NpcDialogue> result;
    for (const auto& [npcId, npc] : npcsIt->items()) {
        if (!prefix.empty() && !npcId.starts_with(prefix)) continue;
        if (!npc.is_object())
            throw std::runtime_error(npcId + ": dados do NPC inválidos");

        NpcDialogue entry;
        entry.id = npcId;

        const auto nameIt = npc.find("name");
        if (nameIt == npc.end() || !nameIt->is_string())
            throw std::runtime_error(npcId + ": nome de NPC inválido");
        entry.name = nameIt->get<std::string>();
        if (hasNullByte(entry.name) || isBlank(entry.name))
            throw std::runtime_error(npcId + ": nome de NPC inválido");

        const auto posIt = npc.find("position");
        if (posIt == npc.end() || !posIt->is_array() || posIt->size() != 3)
            throw std::runtime_error(npcId + ": posição de NPC inválida");
        entry.position.x = requireFiniteFloat((*posIt)[0], npcId, "posição X");
        entry.position.y = requireFiniteFloat((*posIt)[1], npcId, "posição Y");
        entry.position.z = requireFiniteFloat((*posIt)[2], npcId, "posição Z");

        const auto yawIt = npc.find("yaw");
        if (yawIt == npc.end())
            throw std::runtime_error(npcId + ": rotação de NPC ausente");
        entry.yaw = requireFiniteFloat(*yawIt, npcId, "rotação");

        if (const auto it = npc.find("height"); it != npc.end()) {
            entry.height = requireFiniteFloat(*it, npcId, "altura");
            if (entry.height <= 0.f)
                throw std::runtime_error(npcId + ": altura de NPC inválida");
        }
        if (const auto it = npc.find("radius"); it != npc.end()) {
            entry.radius = requireFiniteFloat(*it, npcId, "raio");
            if (entry.radius <= 0.f)
                throw std::runtime_error(npcId + ": raio de NPC inválido");
        }
        if (const auto it = npc.find("voice_actor"); it != npc.end())
            entry.voiceActor = requireNonNegativeInt(*it, npcId, "voice_actor");

        const auto catsIt = npc.find("categories");
        if (catsIt == npc.end() || !catsIt->is_array())
            throw std::runtime_error(npcId + ": lista de categorias inválida");

        std::unordered_set<std::string> seenCategories;
        entry.categories.reserve(catsIt->size());
        for (const auto& cat : *catsIt) {
            if (!cat.is_object())
                throw std::runtime_error(npcId + ": categoria inválida");
            const auto catNameIt = cat.find("name");
            if (catNameIt == cat.end() || !catNameIt->is_string())
                throw std::runtime_error(npcId + ": categoria sem nome");
            SpeechCategory category;
            category.name = catNameIt->get<std::string>();
            if (hasNullByte(category.name) || isBlank(category.name))
                throw std::runtime_error(npcId + ": categoria sem nome");
            const std::string normalized = trim(category.name);
            if (!seenCategories.insert(normalized).second)
                throw std::runtime_error(npcId + ": categoria duplicada '" + category.name + "'");

            const auto linesIt = cat.find("lines");
            if (linesIt == cat.end() || !linesIt->is_array())
                throw std::runtime_error(npcId + "/" + category.name + ": lista de falas inválida");
            category.lines.reserve(linesIt->size());
            const std::string linePrefix = npcId + "/" + category.name;
            for (const auto& item : *linesIt)
                category.lines.push_back(parseLine(item, linePrefix));
            entry.categories.push_back(std::move(category));
        }

        if (const auto it = npc.find("uncategorized"); it != npc.end()) {
            if (!it->is_array())
                throw std::runtime_error(npcId + ": lista de falas sem categoria inválida");
            entry.uncategorized.reserve(it->size());
            const std::string linePrefix = npcId + "/sem categoria";
            for (const auto& item : *it)
                entry.uncategorized.push_back(parseLine(item, linePrefix));
        }

        result.push_back(std::move(entry));
    }
    return result;
}

std::vector<NpcDialogue> loadDialoguesFile(const std::filesystem::path& path, std::string_view house) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("Não foi possível abrir o arquivo de falas: " + path.string());
    Json parsed;
    try {
        file >> parsed;
    } catch (const Json::parse_error& error) {
        throw std::runtime_error("JSON de falas inválido: " + std::string(error.what()));
    }
    return loadDialogues(parsed, house);
}

std::vector<NpcDialogue> loadDialoguesStudioPack(const std::filesystem::path& path, std::string_view house) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Não foi possível abrir o pacote studio: " + path.string());
    const std::streamoff totalBytes = file.tellg();
    if (totalBytes < 4)
        throw std::runtime_error("Pacote studio truncado: " + path.string());
    file.seekg(0);
    std::uint8_t header[4]{};
    if (!file.read(reinterpret_cast<char*>(header), 4))
        throw std::runtime_error("Falha ao ler cabeçalho do pacote studio: " + path.string());
    const std::uint32_t size = std::uint32_t(header[0]) | (std::uint32_t(header[1]) << 8) |
                               (std::uint32_t(header[2]) << 16) | (std::uint32_t(header[3]) << 24);
    if (size == 0 || std::streamoff(size) > totalBytes - 4)
        throw std::runtime_error("Tamanho de metadados inválido no pacote studio: " + path.string());
    std::string metadata(size, '\0');
    if (!file.read(metadata.data(), size))
        throw std::runtime_error("Falha ao ler metadados do pacote studio: " + path.string());
    Json parsed;
    try {
        parsed = Json::parse(metadata);
    } catch (const Json::parse_error& error) {
        throw std::runtime_error("JSON inválido no pacote studio: " + std::string(error.what()));
    }
    return loadDialogues(parsed, house);
}
} // namespace venn::dialogue
