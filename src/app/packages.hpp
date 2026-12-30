#pragma once

#include <SDL3/SDL.h>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace venn {
inline constexpr const char* publishedJourney = "jornada.json"; // A campanha de um jogo publicado.
namespace detail {
inline std::filesystem::path& packagesOverride() {
    static std::filesystem::path dir;
    return dir;
}
inline std::filesystem::path& dataOverride() {
    static std::filesystem::path dir;
    return dir;
}
inline std::string& gameName() {
    static std::string name;
    return name;
}
} // namespace detail

inline void setPackagesDir(std::filesystem::path dir) {
    detail::packagesOverride() = std::move(dir);
}

inline std::filesystem::path packagesDir() {
    if (!detail::packagesOverride().empty()) return detail::packagesOverride();
    const char* base = SDL_GetBasePath();
    if (!base) throw std::runtime_error("Não foi possível localizar o diretório do executável");
    return std::filesystem::path(base);
}

// Partidas e preferências de um jogo publicado ficam numa pasta com o nome dele.
inline void setGameName(std::string name) {
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 32 || std::string_view("/\\:*?\"<>|").contains(c)) c = '-';
    if (name == "." || name == "..") name = "jogo";
    detail::gameName() = std::move(name);
}

// Partidas e preferências noutra pasta: um teste isolado nunca toca as do jogador.
inline void setDataDir(std::filesystem::path dir) {
    detail::dataOverride() = std::move(dir);
}

// Vazio quando o sistema não oferece pasta de dados.
inline std::filesystem::path dataDir() {
    if (!detail::dataOverride().empty()) return detail::dataOverride();
    const auto& game = detail::gameName();
    char* found = game.empty() ? SDL_GetPrefPath("Vigilia", "Vigilia") : SDL_GetPrefPath(nullptr, game.c_str());
    if (!found) return {};
    std::filesystem::path dir = found;
    SDL_free(found);
    return dir;
}
} // namespace venn
