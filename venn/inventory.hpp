#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <nlohmann/json_fwd.hpp>

namespace venn {

// Ferramentas da caçamba. Os sete primeiros são itens com quantidade na mão e na caçamba;
// espingarda e martelo são equipamentos à parte: só se equipam, sem quantidade.
// A ordem é interna: o save grava os ids textuais de `toolSpec`, nunca estes números.
enum class Tool : std::uint8_t { Camera, Sensor, Recorder, ContactMic, Ultraviolet, Thermal, SampleKit, Shotgun, Hammer, Count };
constexpr std::size_t kToolCount = std::size_t(Tool::Count);
constexpr std::size_t kStockableCount = std::size_t(Tool::Shotgun);

// Carga de um caso: o que começa na caçamba e na mão, as armadilhas e se o martelo faz parte do caso.
// O total de cada item (mão + caçamba) é o teto dele no caso; nada além disso entra no inventário.
struct Loadout {
    std::array<int, kStockableCount> depot{}, hand{};
    int traps = 0;
    bool hammer = false;
    bool shotgun = true; // Sem ela, o personagem não equipa a espingarda.
};

// Dados de uma ferramenta, da tabela em inventory.cpp.
struct ToolSpec {
    std::string_view id;    // id textual estável, gravado no save
    std::string_view name;  // nome na interface, em português
    bool standalone;        // equipamento à parte: não tem quantidade
};
const ToolSpec& toolSpec(Tool tool);

// Motivo de uma operação recusada. `refusalText` dá o texto em português para a interface.
enum class Refusal : std::uint8_t { None, NotStockable, NotInDepot, NotInHand, NoTrap, NoHammer, NotNearCargo, NoKit, NoShotgun };
std::string_view refusalText(Refusal refusal);

// Inventário do caso: quantidades de cada item na mão e na caçamba, a ferramenta equipada e o estoque de armadilhas.
class Inventory {
public:
    // Começa com a carga inteira na caçamba e na mão, sem nada equipado. Lança std::logic_error se a carga for negativa.
    explicit Inventory(const Loadout& load);

    // Converte o save antigo: `ferramenta` numérica (0 a 4), `estoque` (câmera, sensor, armadilha) e `equipado` (se o caso foi abastecido).
    // Abastecido: na mão de câmera e sensor fica o estoque antigo; na caçamba, total − gastos − mão, com gastos = capacidade − estoque. Armadilha: o estoque antigo.
    // Não abastecido: vale a carga inicial. Devolve a ferramenta equipada, ou nada se o save abre sem equipamento.
    // Lança std::runtime_error com o motivo se a ferramenta ou o estoque estiverem fora da faixa antiga; em erro, `out` fica como estava.
    static std::optional<Tool> fromLegacy(int oldTool, const std::array<int, 3>& oldStock, bool supplied, const Loadout& load, Inventory& out);

    int inHand(Tool tool) const;
    int inDepot(Tool tool) const;
    int total(Tool tool) const; // Mão mais caçamba da carga inicial; zero para equipamento à parte.
    std::optional<Tool> equipped() const;
    int trapStock() const;

    Refusal withdraw(Tool tool);  // caçamba -> mão
    Refusal store(Tool tool);     // mão -> caçamba; se zerar a mão do equipado, desequipa
    Refusal equip(Tool tool);     // só com a unidade na mão, ou equipamento à parte
    void unequip();               // solta a ferramenta equipada; a unidade continua na mão

    Refusal consume(Tool tool);   // instalar: tira uma unidade da mão
    bool recover(Tool tool);      // recolher: volta à mão; com a mão no total, vai à caçamba. true se foi à mão
    Refusal consumeTrap();        // instalar armadilha
    void returnTrap();            // recolher armadilha

    nlohmann::json toJson() const;
    // Lê o estado gravado por toJson, validado contra a carga. Lança std::runtime_error com o motivo; em erro, o inventário fica como estava.
    void fromJson(const nlohmann::json& json);

private:
    Loadout load_;
    std::array<int, kStockableCount> hand_{}, depot_{};
    std::optional<Tool> equipped_;
    int trap_ = 0;
};

} // namespace venn
