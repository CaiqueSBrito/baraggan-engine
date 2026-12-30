#pragma once

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <string>

namespace venn {
class Exploration;
class Fallen;
struct View;
struct RestorePose;

// O que a sessão guarda do veículo, sem conhecer a física dele.
struct VehicleSave {
    virtual ~VehicleSave() = default;
    virtual nlohmann::json save() const = 0;
    virtual void check(const nlohmann::json& in) const = 0; // std::exception com a causa; não muda nada.
    virtual void load(const nlohmann::json& in) = 0;
    virtual void migrateSeat() = 0; // Partida antiga: quem estava sentado na cabine passa ao assento do veículo.
};

// Partida sem ocorrência: o jogador, a casa, os blueprints e os sistemas da cena num arquivo só.
struct SessionScene {
    Exploration& player;
    View& view;
    Fallen* fallen; // Nulo sem elenco.
    struct VehicleSave* car = nullptr; // Nulo: o lugar não tem veículo dirigível.
};
// O arquivo deste lugar; vazio se o sistema não oferece pasta de dados. Um jogo publicado tem pasta e lugar próprios;
// os projetos dividem a pasta, e o caminho do pacote os separa.
inline constexpr const char* publishedSession = "livre.json";
inline constexpr int sessionVersion = 2; // A que se grava; `applySession` ainda lê a 1.
std::filesystem::path sessionPath(const std::filesystem::path& package, bool published);
// Vazio: salvou. Senão, a mensagem para o jogador, e o arquivo anterior continua lá.
std::string saveSession(const std::filesystem::path& path, const SessionScene& scene);
// Põe um recibo já no arquivo da partida `id`, e só nela: voltar ao último salvamento não devolve o direito de receber.
// Sem arquivo, ou com o de outra partida, não há o que emendar. Falso: não deu para gravar.
bool payReceipt(const std::filesystem::path& path, std::string_view id, std::string_view receipt, double value);
// Vazio: carregou. Senão, a mensagem para o jogador, e a partida continua como estava.
std::string loadSession(const std::filesystem::path& path, const SessionScene& scene, RestorePose* pose = nullptr);
// O mesmo, de um documento de sessão já lido.
std::string applySession(nlohmann::json& document, const SessionScene& scene, RestorePose* pose = nullptr);
} // namespace venn
