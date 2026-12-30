#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace venn {
class Driving;
class Exploration;
class Fallen;
class Incident;
struct CampaignSpec;
struct GlobalPoint;
struct RestorePose;
struct View;

enum class ContractState : std::uint8_t { Unknown, Offered, Accepted, Running, Suspended, Concluded, Abandoned };

// Um mundo vivo. `incident` nulo no mundo livre; `occurrence` é o id dele (vazio no livre).
struct JourneyScene {
    Exploration& player;
    View& view;
    Fallen* fallen;
    Incident* incident;
    std::string_view occurrence;
    Driving* car = nullptr; // O veículo é do mundo: uma só identidade em todas as ocorrências.
};

// A campanha de um projeto: um mundo físico, o que o jogador sabe e o andamento de cada contrato, num arquivo só.
class Journey {
public:
    // Começa uma partida limpa. `file` vazio: só memória. Arquivo existente e recusado: std::runtime_error com a causa,
    // sem tocá-lo. Quem o lê é `reload`.
    Journey(std::filesystem::path file, std::shared_ptr<const CampaignSpec> campaign);

    const std::filesystem::path& file() const { return file_; }
    bool stored() const; // Há o arquivo, ou saves de antes da campanha para importar.
    ContractState state(std::string_view id) const; // Fora da campanha: Unknown.
    std::string_view running() const;               // Vazio: mundo livre.
    // "" feito; senão o motivo, e nada muda. Permitidas: Unknown→Offered; Offered→Accepted;
    // Accepted|Suspended→Running (a Running anterior vira Suspended); Running→Suspended|Concluded;
    // Accepted|Running|Suspended→Abandoned. Quem confere o desfecho antes de Concluded é o chamador.
    std::string move(std::string_view id, ContractState next);
    // Guarda em memória o mundo físico de `now` e, com incidente, o caso de `now.occurrence`. Na falha nada muda.
    std::string capture(const JourneyScene& now);
    // Aplica em `next`, candidata ainda não publicada, o mundo guardado e o caso guardado dessa ocorrência; sem caso
    // guardado, o caso novo fica como `arrive` o deixou, sobre o mundo guardado. `pose` como em loadSession.
    std::string restore(const JourneyScene& next, RestorePose* pose) const;
    // Troca de contrato, antes de publicar a candidata. Só a primeira entrada aplica a vaga do manifesto.
    std::string transfer(const JourneyScene& next, RestorePose* pose, GlobalPoint feet) const;
    std::string save() const; // Atômico. `file` vazio: "".
    // Relê o arquivo para a memória; sem ele, importa os saves antigos da mesma pasta, que ficam como estão.
    // Nada a ler ou recusado: motivo, memória intacta.
    std::string reload();
    // Grava já e não volta com `reload` desta partida. `id`: a ocorrência, ou qualquer outro para o mundo livre. Um
    // recibo já dado não muda. Falso: não deu para gravar, e nada mudou.
    bool receipt(std::string_view id, std::string_view receipt, double value);
    // {"running":id|"", "contracts":[{"id","state","outcome","paid"}]}
    nlohmann::json describe() const;

private:
    std::filesystem::path file_;
    std::shared_ptr<const CampaignSpec> campaign_;
    nlohmann::json data_;
};
} // namespace venn
