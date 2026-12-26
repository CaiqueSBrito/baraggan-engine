#include "inventory.hpp"

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <utility>

namespace venn {
namespace {

// Tabela de dados: ids gravados no save, nomes da interface e o que é equipamento à parte.
// As quantidades vêm da carga do caso (`Loadout`), não desta tabela.
constexpr std::array<ToolSpec, kToolCount> kTools{{
    {"camera", "Câmera de vigilância", false},
    {"sensor", "Sensor de movimento", false},
    {"gravador", "Gravador", false},
    {"microfone", "Microfone de contato", false},
    {"uv", "Lanterna UV", false},
    {"termica", "Câmera térmica", false},
    {"kit_amostras", "Kit de amostras", false},
    {"espingarda", "Espingarda calibre 12", true},
    {"martelo", "Martelo", true},
}};

// Nomes do `estoque` antigo, na ordem câmera, sensor, armadilha (só para as mensagens de erro).
constexpr std::array<const char*, 3> kLegacyNames{"câmera", "sensor", "armadilha"};

std::size_t index(Tool tool) { return std::size_t(tool); }

std::optional<Tool> toolFromId(const std::string& id) {
    for (std::size_t i = 0; i < kToolCount; ++i)
        if (kTools[i].id == std::string_view(id)) return Tool(i);
    return std::nullopt;
}

// Lê um inteiro do save entre 0 e `max`; qualquer outro valor é erro com o nome do campo.
int readCount(const nlohmann::json& object, const char* key, int max, const std::string& owner) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number_integer())
        throw std::runtime_error("inventário: \"" + owner + "\" sem \"" + key + "\" inteiro");
    const auto value = found->get<long long>();
    if (value < 0 || value > max)
        throw std::runtime_error("inventário: \"" + owner + "\" " + key + " fora de 0 a " + std::to_string(max) + ": " + std::to_string(value));
    return int(value);
}

} // namespace

const ToolSpec& toolSpec(Tool tool) { return kTools[index(tool)]; }

std::string_view refusalText(Refusal refusal) {
    switch (refusal) {
    case Refusal::None: return "";
    case Refusal::NotStockable: return "Equipamento à parte: não tem quantidade para retirar ou guardar.";
    case Refusal::NotInDepot: return "Não há unidade na caçamba.";
    case Refusal::NotInHand: return "Não há unidade na mão.";
    case Refusal::NoTrap: return "Não há armadilha na caçamba.";
    case Refusal::NoHammer: return "O martelo não faz parte da carga deste caso.";
    case Refusal::NotNearCargo: return "Fique junto à caçamba para mexer no estoque.";
    case Refusal::NoKit: return "Retire o equipamento na caçamba antes de equipar a espingarda.";
    case Refusal::NoShotgun: return "Este personagem não usa espingarda.";
    }
    throw std::logic_error("motivo de recusa desconhecido");
}

Inventory::Inventory(const Loadout& load) : load_(load), hand_{}, depot_(load.depot), trap_(load.traps) {
    for (std::size_t i = 0; i < kStockableCount; ++i)
        if (load.hand[i] < 0 || load.depot[i] < 0) throw std::logic_error("carga com quantidade negativa");
    if (load.traps < 0) throw std::logic_error("carga com armadilhas negativas");
    hand_ = load.hand;
}

// Faixa antiga do `ferramenta`, gravada como número:
//   0 Kit    -> kit de amostras.
//   1 Gun    -> espingarda, equipamento à parte.
//   2 Camera -> câmera de vigilância.
//   3 Sensor -> sensor de movimento.
//   4 Trap   -> kit de amostras; a armadilha segue na contagem de armadilhas.
// Capacidade antiga do estoque: câmera 2, sensor 2, armadilha 1. O gasto é capacidade − estoque (instalado ou perdido).
// Abastecido: na mão de câmera e sensor fica o estoque; na caçamba, total − gastos − mão, nunca negativa. Armadilha: a contagem é o estoque.
// Não abastecido: vale a carga inicial e o estoque é ignorado.
std::optional<Tool> Inventory::fromLegacy(int oldTool, const std::array<int, 3>& oldStock, bool supplied, const Loadout& load, Inventory& out) {
    constexpr std::array<int, 3> capacity{2, 2, 1};
    if (oldTool < 0 || oldTool > 4)
        throw std::runtime_error("ferramenta antiga fora da faixa 0 a 4: " + std::to_string(oldTool));
    for (std::size_t i = 0; i < capacity.size(); ++i)
        if (oldStock[i] < 0 || oldStock[i] > capacity[i])
            throw std::runtime_error(std::string("estoque antigo de ") + kLegacyNames[i] + " fora da capacidade " +
                                     std::to_string(capacity[i]) + ": " + std::to_string(oldStock[i]));

    Inventory result(load);
    if (supplied) {
        for (std::size_t i = 0; i < 2; ++i) {  // câmera e sensor
            const int total = load.hand[i] + load.depot[i];
            const int spent = capacity[i] - oldStock[i];
            const int depot = total - spent - oldStock[i];
            if (depot < 0) throw std::runtime_error(std::string("estoque antigo de ") + kLegacyNames[i] + " passa do total da carga");
            result.hand_[i] = oldStock[i];
            result.depot_[i] = depot;
        }
        if (oldStock[2] > load.traps) throw std::runtime_error("estoque antigo de armadilha passa do total da carga");
        result.trap_ = oldStock[2];
    }

    Tool tool = Tool::SampleKit;
    switch (oldTool) {
    case 1: tool = Tool::Shotgun; break;
    case 2: tool = Tool::Camera; break;
    case 3: tool = Tool::Sensor; break;
    default: break;  // 0 Kit e 4 Trap
    }
    std::optional<Tool> equipped;
    if (result.equip(tool) == Refusal::None) equipped = tool;  // sem unidade na mão, o save abre sem nada equipado
    out = std::move(result);
    return equipped;
}

int Inventory::inHand(Tool tool) const { return toolSpec(tool).standalone ? 0 : hand_[index(tool)]; }
int Inventory::inDepot(Tool tool) const { return toolSpec(tool).standalone ? 0 : depot_[index(tool)]; }
int Inventory::total(Tool tool) const {
    return toolSpec(tool).standalone ? 0 : load_.hand[index(tool)] + load_.depot[index(tool)];
}
std::optional<Tool> Inventory::equipped() const { return equipped_; }
int Inventory::trapStock() const { return trap_; }

Refusal Inventory::withdraw(Tool tool) {
    if (toolSpec(tool).standalone) return Refusal::NotStockable;
    const auto i = index(tool);
    if (depot_[i] == 0) return Refusal::NotInDepot;
    depot_[i]--;
    hand_[i]++;
    return Refusal::None;
}

Refusal Inventory::store(Tool tool) {
    if (toolSpec(tool).standalone) return Refusal::NotStockable;
    const auto i = index(tool);
    if (hand_[i] == 0) return Refusal::NotInHand;
    hand_[i]--;
    depot_[i]++;
    if (hand_[i] == 0 && equipped_ == tool) equipped_.reset();
    return Refusal::None;
}

Refusal Inventory::equip(Tool tool) {
    if (toolSpec(tool).standalone) {
        if (tool == Tool::Hammer && !load_.hammer) return Refusal::NoHammer;
        if (tool == Tool::Shotgun && !load_.shotgun) return Refusal::NoShotgun;
    } else if (hand_[index(tool)] == 0) {
        return Refusal::NotInHand;
    }
    equipped_ = tool;
    return Refusal::None;
}

void Inventory::unequip() { equipped_.reset(); }

Refusal Inventory::consume(Tool tool) {
    if (toolSpec(tool).standalone) return Refusal::NotStockable;
    const auto i = index(tool);
    if (hand_[i] == 0) return Refusal::NotInHand;
    hand_[i]--;
    if (hand_[i] == 0 && equipped_ == tool) equipped_.reset();
    return Refusal::None;
}

// Com a mão no total do caso, a unidade vai para a caçamba: nenhuma unidade se perde.
bool Inventory::recover(Tool tool) {
    if (toolSpec(tool).standalone) throw std::logic_error("equipamento à parte não é recolhido");
    const auto i = index(tool);
    if (hand_[i] < load_.hand[i] + load_.depot[i]) {
        hand_[i]++;
        return true;
    }
    depot_[i]++;
    return false;
}

Refusal Inventory::consumeTrap() {
    if (trap_ == 0) return Refusal::NoTrap;
    trap_--;
    return Refusal::None;
}

// Devolve só a armadilha que `consumeTrap` tirou; o par mantém o total.
void Inventory::returnTrap() { trap_++; }

// Formato: {"itens": {"<id>": {"mao": n, "cacamba": n}, ...}, "armadilha": n, "equipado": "<id>" | null}.
// Os itens são gravados pelo id textual; equipamentos à parte só aparecem em "equipado".
nlohmann::json Inventory::toJson() const {
    nlohmann::json items = nlohmann::json::object();
    for (std::size_t i = 0; i < kStockableCount; ++i)
        items[std::string(kTools[i].id)] = {{"mao", hand_[i]}, {"cacamba", depot_[i]}};
    nlohmann::json json = nlohmann::json::object();
    json["itens"] = items;
    json["armadilha"] = trap_;
    json["equipado"] = equipped_ ? nlohmann::json(std::string(toolSpec(*equipped_).id)) : nlohmann::json(nullptr);
    return json;
}

void Inventory::fromJson(const nlohmann::json& json) {
    if (!json.is_object()) throw std::runtime_error("inventário: esperado um objeto");
    const auto items = json.find("itens");
    if (items == json.end() || !items->is_object())
        throw std::runtime_error("inventário: \"itens\" ausente ou não é objeto");

    Inventory next(load_);
    std::array<bool, kStockableCount> seen{};
    for (auto it = items->begin(); it != items->end(); ++it) {
        const std::string id = it.key();
        const auto tool = toolFromId(id);
        if (!tool || toolSpec(*tool).standalone) throw std::runtime_error("inventário: item desconhecido \"" + id + "\"");
        const auto i = index(*tool);
        const int total = load_.hand[i] + load_.depot[i];
        next.hand_[i] = readCount(it.value(), "mao", total, id);
        next.depot_[i] = readCount(it.value(), "cacamba", total, id);
        if (next.hand_[i] + next.depot_[i] > total)
            throw std::runtime_error("inventário: \"" + id + "\" tem mais unidades que o total da carga");
        seen[i] = true;
    }
    for (std::size_t i = 0; i < kStockableCount; ++i)
        if (!seen[i]) throw std::runtime_error("inventário: item ausente \"" + std::string(kTools[i].id) + "\"");

    next.trap_ = readCount(json, "armadilha", load_.traps, "inventário");

    const auto equipped = json.find("equipado");
    if (equipped == json.end()) throw std::runtime_error("inventário: \"equipado\" ausente");
    if (!equipped->is_null()) {
        if (!equipped->is_string()) throw std::runtime_error("inventário: \"equipado\" deve ser texto ou null");
        const auto tool = toolFromId(equipped->get<std::string>());
        if (!tool) throw std::runtime_error("inventário: equipado desconhecido \"" + equipped->get<std::string>() + "\"");
        if (*tool == Tool::Hammer && !load_.hammer) throw std::runtime_error("inventário: martelo equipado fora da carga");
        if (!toolSpec(*tool).standalone && next.hand_[index(*tool)] == 0)
            throw std::runtime_error("inventário: equipado \"" + std::string(toolSpec(*tool).id) + "\" sem unidade na mão");
        next.equipped_ = tool;
    }

    *this = std::move(next);
}

} // namespace venn
