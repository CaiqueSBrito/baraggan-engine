#include "journey.hpp"
#include "case.hpp"
#include "occurrence_spec.hpp"
#include "../gameplay/session.hpp"
#include "../platform/atomic_file.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>

namespace venn {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr int version = 1;
constexpr std::uintmax_t maxFileSize = 32 * 1024 * 1024; // O mundo, com os quadros das câmeras, e um documento por caso.
// Na ordem de ContractState.
constexpr std::array<std::string_view, 7> stateNames{"unknown", "offered", "accepted", "running", "suspended", "concluded", "abandoned"};
constexpr std::array<std::string_view, 7> spokenStates{"não oferecido", "oferecido", "aceito", "em andamento", "suspenso", "concluído", "abandonado"};

void expect(bool condition) {
    if (!condition) throw std::runtime_error("o arquivo está incompleto ou foi alterado");
}

Json blank() {
    std::random_device source;
    // `partida` separa este percurso do que está no arquivo: ver Journey::receipt.
    return {{"formato", "campanha"}, {"versao", version}, {"partida", std::format("{:08x}{:08x}", source(), source())}, {"atual", ""}, {"planta", nullptr}, {"mundo", Json::object()},
            {"conhecimento", Json::object()}, {"livre", nullptr}, {"recibos", Json::object()}, {"contratos", Json::object()}};
}

Json blankContract() {
    return {{"estado", stateNames[0]}, {"recibos", Json::object()}, {"desfecho", ""}, {"caso", nullptr}, {"legado", nullptr}};
}

ContractState stateNamed(const Json& name) {
    const auto found = std::ranges::find(stateNames, name.get_ref<const std::string&>());
    expect(found != stateNames.end());
    return ContractState(found - stateNames.begin());
}

Json parse(const fs::path& path, std::uintmax_t limit) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("não foi possível abrir o arquivo");
    const std::streamoff size = file.tellg();
    expect(size > 0 && std::uintmax_t(size) <= limit);
    file.seekg(0);
    std::string data(std::size_t(size), '\0');
    expect(bool(file.read(data.data(), std::streamsize(size))));
    return Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
        expect(depth <= 32);
        return true;
    });
}

Json readCampaign(const fs::path& path) {
    try {
        Json data = parse(path, maxFileSize);
        if (!data.is_object() || data.value("formato", "") != "campanha") throw std::runtime_error("o arquivo não é de uma campanha");
        if (data.at("versao") != version) throw std::runtime_error("a versão do arquivo não serve para esta versão do jogo");
        expect(data.at("partida").is_string());
        for (const char* name : {"mundo", "conhecimento", "recibos", "contratos"}) expect(data.at(name).is_object());
        expect(data.at("livre").is_null() || data.at("livre").is_object());
        expect(data.at("planta").is_null() || data.at("planta").is_object());
        expect(!data.contains("veiculo") || data.at("veiculo").is_object());
        const auto& running = data.at("atual").get_ref<const std::string&>();
        bool listed = running.empty();
        for (const auto& [id, contract] : data.at("contratos").items()) {
            const ContractState state = stateNamed(contract.at("estado"));
            expect((state == ContractState::Running) == (id == running));
            listed |= id == running;
            expect(contract.at("recibos").is_object() && contract.at("desfecho").is_string());
            for (const char* name : {"caso", "legado"}) expect(contract.at(name).is_null() || contract.at(name).is_object());
        }
        expect(listed);
        return data;
    } catch (const nlohmann::json::exception&) {
        throw std::runtime_error("Campanha salva recusada: o arquivo está incompleto ou foi alterado.");
    } catch (const std::runtime_error& cause) {
        throw std::runtime_error(std::string("Campanha salva recusada: ") + cause.what() + ".");
    }
}

bool write(const fs::path& path, const Json& data) {
    auto text = data.dump();
    text.push_back('\n');
    return text.size() <= maxFileSize && writeAtomic(path, text);
}

// O estoque de um save por ocorrência no formato do sistema de itens. Ver toScene em case_save.cpp.
Json legacyItems(const Json& document) {
    const Json& caso = document.at("caso");
    const Json residual = document.value("mundo", Json::object()).value("itens", Json::object());
    Json out{{"itens", residual.value("itens", Json::object())}};
    Json& stock = out["itens"];
    const auto put = [&](const std::string& item, std::string_view place, const Json& many) {
        expect(many.is_number_integer() && many >= 0);
        if (many > 0) stock[item][std::string(place)] = many;
    };
    const Json& bag = caso.at("inventario");
    for (const auto& [item, many] : bag.at("itens").items()) {
        put(item, Items::hand, many.at("mao"));
        put(item, Items::depot, many.at("cacamba"));
    }
    put("armadilha", Items::hand, bag.at("armadilha"));
    put("municao", Items::hand, caso.at("municao_reserva"));
    put("municao", Items::chamber, caso.at("municao_carregada"));
    if (const Json& held = bag.at("equipado"); !held.is_null()) out["equipado"] = held;
    return out;
}

fs::path legacyFile(const fs::path& folder, const OccurrenceSpec& spec) { return folder / ("case-" + spec.id + ".json"); }

// Saves de antes da campanha: por ocorrência, passam o andamento, o recibo e os vestígios; o livre de um jogo publicado,
// os recibos e os registros; de qualquer um, o caderno, a saúde e o estoque. Portas, móveis, posição e rombos eram de
// outra planta e ficam para trás.
bool importLegacy(const fs::path& folder, const CampaignSpec& campaign, Json& data) {
    bool found = false;
    std::optional<fs::file_time_type> newest; // O relógio dos arquivos não começa em zero.
    // A saúde, o estoque e o caderno são um só: vale o jogado por último.
    const auto keep = [&](const fs::path& path, Json items, const Json* health, const Json* notebook) {
        std::error_code error;
        const auto time = fs::last_write_time(path, error);
        if (error || (newest && time < *newest)) return;
        newest = time;
        Json& shared = data["mundo"]["mundo"];
        if (!items.is_null()) shared["itens"] = std::move(items);
        if (health && health->contains("vida")) shared["pessoas"]["saude"] = *health;
        if (notebook) data["conhecimento"]["caderno"] = *notebook;
    };
    const auto member = [](const Json& object, const char* name) {
        const auto one = object.find(name);
        return one == object.end() ? nullptr : &*one;
    };
    const auto skipped = [](const fs::path& path, const std::exception& cause) {
        std::fprintf(stderr, "Save antigo ignorado e mantido (%s): %s\n", path.string().c_str(), cause.what());
    };
    for (const auto& spec : campaign.occurrences) {
        const auto path = legacyFile(folder, spec);
        std::error_code error;
        if (!fs::is_regular_file(path, error)) continue;
        try {
            const Json document = parse(path, 8 * 1024 * 1024);
            const Json& format = document.at("versao");
            expect(format.is_number_integer() && format >= 2 && format <= 5 && document.at("ocorrencia") == spec.upperId());
            const Json& caso = document.at("caso");
            const int outcome = caso.value("desfecho", 0);
            expect(outcome >= 0 && outcome <= int(Case::outcomeNames.size()));
            const Json& paid = document.at("valor_recebido");
            expect(paid.is_number_integer() && paid >= 0);
            Json legacy{{"ocorrencia_id", document.at("ocorrencia_id").get<std::string>()}, {"desfecho", outcome},
                        {"valor_recebido", paid}};
            if (const auto traces = caso.find("vestigios"); traces != caso.end() && traces->size() == spec.traces.size())
                legacy["vestigios"] = *traces;
            Json items;
            if (caso.contains("inventario")) items = legacyItems(document);

            Json& contract = data["contratos"][spec.id] = blankContract();
            contract["estado"] = stateNames[std::size_t(outcome ? ContractState::Concluded : ContractState::Suspended)];
            if (outcome) contract["desfecho"] = Case::outcomeNames[std::size_t(outcome - 1)];
            if (paid > 0) contract["recibos"]["pagamento"] = paid;
            contract["legado"] = std::move(legacy);
            found = true;
            keep(path, std::move(items), member(document, "clinica"), member(document, "caderno"));
        } catch (const std::exception& cause) {
            skipped(path, cause);
        }
    }
    const auto path = folder / publishedSession;
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return found;
    try {
        const Json document = parse(path, 8 * 1024 * 1024);
        expect(document.at("versao") == 1 || document.at("versao") == sessionVersion);
        const Json mundo = document.value("mundo", Json::object()), story = mundo.value("caso", Json::object()),
                   items = mundo.value("itens", Json::object()), people = mundo.value("pessoas", Json::object());
        // Os aparelhos deixados na casa tinham posições da planta antiga: passa o que se leva.
        Json stock;
        if (items.contains("itens")) stock["itens"] = items["itens"];
        if (items.contains("equipado")) stock["equipado"] = items["equipado"];
        if (const auto* receipts = member(story, "recibos")) data["recibos"] = *receipts;
        if (const auto* records = member(story, "registros")) data["conhecimento"]["registros"] = *records;
        keep(path, std::move(stock), member(people, "saude"), member(story, "caderno"));
        found = true;
    } catch (const std::exception& cause) {
        skipped(path, cause);
    }
    return found;
}
} // namespace

Journey::Journey(fs::path file, std::shared_ptr<const CampaignSpec> campaign)
    : file_(std::move(file)), campaign_(std::move(campaign)), data_(blank()) {
    if (!campaign_) throw std::logic_error("campanha sem manifesto");
    if (file_.empty()) return;
    std::error_code error;
    const auto status = fs::status(file_, error);
    // Só confere: a partida nova começa limpa, e `reload` é quem adota o arquivo.
    if (fs::is_regular_file(status)) readCampaign(file_);
    else if (status.type() != fs::file_type::not_found)
        throw std::runtime_error("Campanha salva recusada: não foi possível abrir o arquivo.");
}

bool Journey::stored() const {
    std::error_code error;
    if (file_.empty()) return false;
    return fs::exists(file_, error) || fs::is_regular_file(file_.parent_path() / publishedSession, error) ||
           std::ranges::any_of(campaign_->occurrences, [&](const OccurrenceSpec& spec) {
        return fs::is_regular_file(legacyFile(file_.parent_path(), spec), error);
    });
}

ContractState Journey::state(std::string_view id) const {
    if (!campaign_->find(id)) return ContractState::Unknown;
    const Json& contracts = data_["contratos"];
    const auto found = contracts.find(id);
    return found == contracts.end() ? ContractState::Unknown : stateNamed((*found)["estado"]);
}

std::string_view Journey::running() const {
    const auto& id = data_["atual"].get_ref<const std::string&>();
    return campaign_->find(id) ? std::string_view(id) : std::string_view{};
}

std::string Journey::move(std::string_view id, ContractState next) {
    const OccurrenceSpec* spec = campaign_->find(id);
    if (!spec) return "O contrato \"" + std::string(id) + "\" não faz parte desta campanha.";
    using enum ContractState;
    const ContractState now = state(id);
    const bool allowed = next == Offered ? now == Unknown
                       : next == Accepted ? now == Offered
                       : next == Running ? now == Accepted || now == Suspended
                       : next == Suspended || next == Concluded ? now == Running
                       : next == Abandoned ? now == Accepted || now == Running || now == Suspended
                       : false;
    if (!allowed)
        return "O contrato " + spec->upperId() + " está " + std::string(spokenStates[std::size_t(now)]) +
               " e não pode passar a " + std::string(spokenStates[std::size_t(next)]) + ".";
    Json& contracts = data_["contratos"];
    auto& current = data_["atual"].get_ref<std::string&>();
    if (next == Running && !current.empty() && current != id) contracts[current]["estado"] = stateNames[std::size_t(Suspended)];
    Json& contract = contracts[spec->id];
    if (contract.is_null()) contract = blankContract();
    contract["estado"] = stateNames[std::size_t(next)];
    if (next == Running) current = spec->id;
    else if (current == id) current.clear();
    return {};
}

std::string Journey::save() const {
    if (file_.empty() || write(file_, data_)) return {};
    return "Não foi possível salvar. O salvamento anterior não foi substituído.";
}

std::string Journey::reload() {
    if (file_.empty()) return "Ainda não existe uma sessão salva.";
    try {
        std::error_code error;
        if (fs::exists(file_, error)) data_ = readCampaign(file_);
        else {
            Json imported = blank();
            if (!importLegacy(file_.parent_path(), *campaign_, imported)) return "Ainda não existe uma sessão salva.";
            data_ = std::move(imported);
        }
        return {};
    } catch (const std::exception& cause) {
        return std::string(cause.what()) + " A partida atual foi mantida.";
    }
}

bool Journey::receipt(std::string_view id, std::string_view receipt, double value) {
    const OccurrenceSpec* spec = campaign_->find(id);
    const std::string name(receipt);
    const auto add = [&](Json& data) {
        Json* list = &data["recibos"];
        if (spec) {
            Json& contract = data["contratos"][spec->id];
            if (contract.is_null()) contract = blankContract();
            list = &contract["recibos"];
        }
        if (!list->contains(name)) (*list)[name] = value;
    };
    try {
        std::error_code error;
        if (!file_.empty() && fs::exists(file_, error)) {
            // Só o recibo: o resto do arquivo fica no ponto do último salvamento. O de outra partida não muda.
            Json saved = readCampaign(file_);
            if (saved["partida"] == data_["partida"]) {
                add(saved);
                if (!write(file_, saved)) return false;
            }
        }
        add(data_);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

nlohmann::json Journey::describe() const {
    Json contracts = Json::array();
    for (const auto& spec : campaign_->occurrences) {
        const Json& all = data_["contratos"];
        const auto found = all.find(spec.id);
        const Json contract = found == all.end() ? blankContract() : Json{{"estado", (*found)["estado"]},
            {"desfecho", (*found)["desfecho"]}, {"recibos", (*found)["recibos"]}};
        contracts.push_back({{"id", spec.id}, {"state", contract["estado"]}, {"outcome", contract["desfecho"]},
                             {"paid", contract["recibos"].value("pagamento", 0.)}});
    }
    return {{"running", running()}, {"contracts", std::move(contracts)}};
}
} // namespace venn
