#pragma once

#include <filesystem>
#include <string>

namespace venn {
class Exploration;
class Fallen;
struct View;

// Partida sem ocorrência: o jogador, a casa, os blueprints e os sistemas da cena num arquivo só.
struct SessionScene {
    Exploration& player;
    View& view;
    Fallen* fallen; // Nulo sem elenco.
};
// O arquivo deste lugar; vazio se o sistema não oferece pasta de dados. Um jogo publicado tem pasta e lugar próprios;
// os projetos dividem a pasta, e o caminho do pacote os separa.
inline constexpr const char* publishedSession = "livre.json";
std::filesystem::path sessionPath(const std::filesystem::path& package, bool published);
// Vazio: salvou. Senão, a mensagem para o jogador, e o arquivo anterior continua lá.
std::string saveSession(const std::filesystem::path& path, const SessionScene& scene);
// Vazio: carregou. Senão, a mensagem para o jogador, e a partida continua como estava.
std::string loadSession(const std::filesystem::path& path, const SessionScene& scene);
} // namespace venn
