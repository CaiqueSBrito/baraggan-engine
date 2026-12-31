#include "occurrence_spec.hpp"
#include "content.hpp"

#include <glm/geometric.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::uintmax_t maxManifestBytes = 1024 * 1024;
constexpr std::uintmax_t maxCampaignBytes = 8 * 1024 * 1024;
constexpr int maxJsonDepth = 16;

[[noreturn]] void fail(std::string_view context, std::string_view reason) {
    throw std::runtime_error(std::string(context) + ": " + std::string(reason));
}

bool trimmedNonEmpty(std::string_view text) {
    return std::ranges::any_of(text, [](unsigned char ch) { return !std::isspace(ch); });
}

bool validOccurrenceId(std::string_view id) {
    if (id.empty() || id.size() > 32) return false;
    auto isLowerAlnum = [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
    };
    if (!isLowerAlnum(static_cast<unsigned char>(id.front()))) return false;
    return std::ranges::all_of(id, [&](unsigned char ch) { return isLowerAlnum(ch) || ch == '-'; });
}

bool validTraceId(std::string_view id) {
    if (id.empty() || id.size() > 32) return false;
    return std::ranges::all_of(id, [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    });
}

// `<casa>/regra/<chave>`, sem barra nem espaço nas pontas de cada nome.
bool validRuleId(std::string_view id) {
    constexpr std::string_view middle = "/regra/";
    const auto cut = id.find(middle);
    if (cut == id.npos) return false;
    const auto named = [](std::string_view part) {
        return !part.empty() && part.find('/') == part.npos &&
               !std::isspace(static_cast<unsigned char>(part.front())) &&
               !std::isspace(static_cast<unsigned char>(part.back()));
    };
    return named(id.substr(0, cut)) && named(id.substr(cut + middle.size()));
}

bool containsKey(std::initializer_list<const char*> list, std::string_view key) {
    for (const char* item : list) {
        if (key == item) return true;
    }
    return false;
}

void requireKeys(const Json& obj, std::string_view context,
                 std::initializer_list<const char*> required,
                 std::initializer_list<const char*> optional = {}) {
    if (!obj.is_object()) fail(context, "esperado um objeto JSON");
    for (const char* key : required) {
        if (!obj.contains(key)) {
            fail(context, std::string("campo obrigatório ausente \"") + key + "\"");
        }
    }
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!containsKey(required, it.key()) && !containsKey(optional, it.key())) {
            fail(context, "campo desconhecido \"" + it.key() + "\"");
        }
    }
}

std::string requireText(const Json& value, std::string_view context, bool nonEmpty = true) {
    if (!value.is_string()) fail(context, "esperado um texto");
    const auto text = value.get<std::string>();
    if (nonEmpty && !trimmedNonEmpty(text)) fail(context, "texto não pode estar vazio");
    return text;
}

void checkRelativePath(const std::string& value, std::string_view context) {
    const fs::path path(value);
    if (!path.is_absolute()) {
        for (const auto& part : path) {
            if (part == "..") fail(context, "caminho relativo não pode conter \"..\"");
        }
    }
}

int requireInt(const Json& value, std::string_view context,
               std::optional<int> minimum = std::nullopt,
               std::optional<int> maximum = std::nullopt) {
    if (!value.is_number_integer() || value.is_boolean()) fail(context, "esperado um número inteiro");
    int parsed = 0;
    if (value.is_number_unsigned()) {
        const auto raw = value.get<std::uint64_t>();
        if (!std::in_range<int>(raw)) fail(context, "inteiro fora do intervalo suportado");
        parsed = static_cast<int>(raw);
    } else {
        const auto raw = value.get<std::int64_t>();
        if (!std::in_range<int>(raw)) fail(context, "inteiro fora do intervalo suportado");
        parsed = static_cast<int>(raw);
    }
    if (minimum && parsed < *minimum) {
        fail(context, "valor deve ser >= " + std::to_string(*minimum));
    }
    if (maximum && parsed > *maximum) {
        fail(context, "valor deve ser <= " + std::to_string(*maximum));
    }
    return parsed;
}

float requireFloat(const Json& value, std::string_view context, bool positive = false) {
    if (!value.is_number() || value.is_boolean()) fail(context, "esperado um número finito");
    const double raw = value.get<double>();
    if (!std::isfinite(raw) || std::abs(raw) > std::numeric_limits<float>::max()) {
        fail(context, "número inválido ou fora do intervalo finito");
    }
    const float result = static_cast<float>(raw);
    if (positive && result <= 0.f) fail(context, "valor deve ser maior que zero");
    return result;
}

// Ficha publicada em `folder`; exemplares da mesma espécie dividem uma só.
std::shared_ptr<const Species> publishedSpecies(const fs::path& folder, const std::string& id, std::string_view context,
                                                const std::vector<Habitat::Member>& loaded) {
    for (const auto& member : loaded) if (member.species->id == id) return member.species;
    if (!validOccurrenceId(id)) fail(context, "identificador de espécie inválido \"" + id + "\"");
    const auto path = folder / (id + ".json");
    std::error_code error;
    if (!fs::is_regular_file(path, error)) fail(context, "a espécie \"" + id + "\" não existe em " + folder.string());
    auto species = std::make_shared<const Species>(Species::load(path.string()));
    if (species->id != id) fail(context, "o arquivo " + path.string() + " é da espécie \"" + species->id + "\"");
    if (species->published.empty())
        fail(context, "a espécie \"" + id + "\" ainda não foi publicada; publique-a na aba Criaturas da Biblioteca");
    return species;
}

glm::vec3 requireVec3(const Json& value, std::string_view context, bool normalize = false) {
    if (!value.is_array() || value.size() != 3) {
        fail(context, "esperado vetor [x, y, z] com três números finitos");
    }
    glm::vec3 result{
        requireFloat(value[0], context),
        requireFloat(value[1], context),
        requireFloat(value[2], context),
    };
    if (normalize) {
        const float len = glm::length(result);
        if (len <= 1e-6f) fail(context, "vetor de direção não pode ser nulo");
        result /= len;
    }
    return result;
}
glm::vec4 requireArea(const Json& value, std::string_view context) {
    if (!value.is_array() || value.size() != 4) fail(context, "esperado [x0, z0, x1, z1]");
    const glm::vec4 area{requireFloat(value[0], context), requireFloat(value[1], context),
                         requireFloat(value[2], context), requireFloat(value[3], context)};
    if (!(area.x < area.z && area.y < area.w)) fail(context, "use x0 < x1 e z0 < z1");
    return area;
}

Json readJson(const fs::path& path, std::uintmax_t limit, const char* missing) {
    std::error_code error;
    const auto status = fs::status(path, error);
    if (error || !fs::is_regular_file(status)) fail(path.string(), missing);
    const auto fileSize = fs::file_size(path, error);
    if (error || fileSize == 0 || fileSize > limit) fail(path.string(), "tamanho de arquivo inválido");
    std::ifstream file(path, std::ios::binary);
    if (!file) fail(path.string(), "não foi possível abrir o arquivo");
    std::string raw(static_cast<std::size_t>(fileSize), '\0');
    if (!file.read(raw.data(), static_cast<std::streamsize>(fileSize))) fail(path.string(), "falha ao ler o arquivo");
    try {
        return Json::parse(raw, [](int depth, Json::parse_event_t, Json&) {
            if (depth > maxJsonDepth) fail("arquivo", "profundidade JSON excedida");
            return true;
        });
    } catch (const Json::exception& exc) {
        fail(path.string(), std::string("JSON inválido: ") + exc.what());
    }
}

OccurrenceSpec parseOccurrence(const Json& data, const fs::path& shelf);
} // namespace

bool OccurrenceSpec::embodies(std::string_view npc) const {
    // Num mundo, cada casa tem o seu `<casa>/npc/...`: o elenco só ocupa os da casa da ocorrência.
    const auto at = npc.find("/npc/");
    if (!house.empty() && at != std::string_view::npos && npc.substr(0, at) != house) return false;
    return hasCast() && caseContent && std::ranges::any_of(caseContent->members, [&](const CastMember& member) {
        return !member.npc.empty() && npc.ends_with(member.npc);
    });
}

std::string OccurrenceSpec::upperId() const {
    std::string result = id;
    for (char& ch : result) {
        const auto uch = static_cast<unsigned char>(ch);
        if (uch >= 'a' && uch <= 'z') ch = static_cast<char>(std::toupper(uch));
    }
    return result;
}

OccurrenceSpec OccurrenceSpec::load(const fs::path& path) {
    return parseOccurrence(readJson(path, maxManifestBytes, "manifesto de ocorrência não encontrado"),
                           path.parent_path() / ".." / "criaturas");
}

bool OccurrenceSpec::covers(glm::vec3 at, float reach) const {
    if (area) return at.x >= area->x && at.z >= area->y && at.x <= area->z && at.z <= area->w;
    const float x = at.x - eye.x, z = at.z - eye.z;
    return x * x + z * z <= reach * reach;
}

const OccurrenceSpec* CampaignSpec::find(std::string_view id) const {
    const auto found = std::ranges::find(occurrences, id, &OccurrenceSpec::id);
    return found == occurrences.end() ? nullptr : &*found;
}

CampaignSpec CampaignSpec::load(const fs::path& path) {
    const Json data = readJson(path, maxCampaignBytes, "arquivo de campanha não encontrado");
    requireKeys(data, "campanha", {"formato", "mundo", "ocorrencias"}, {"regioes"});
    if (requireInt(data.at("formato"), "formato") != 1) fail("formato", "apenas formato 1 é suportado");
    (void)requireText(data.at("mundo"), "mundo");
    const auto& list = data.at("ocorrencias");
    if (!list.is_array()) fail("ocorrencias", "esperada uma lista de ocorrências");

    CampaignSpec campaign{.file = path};
    std::error_code error;
    auto shelf = path.parent_path() / "criaturas"; // Exportado; no projeto, ao lado de `.umbra`.
    if (!fs::is_directory(shelf, error)) shelf = path.parent_path() / ".." / "criaturas";
    campaign.occurrences.reserve(list.size());
    for (const auto& item : list) {
        auto spec = parseOccurrence(item, shelf);
        if (campaign.find(spec.id)) fail("ocorrencias", "identificador repetido: \"" + spec.id + "\"");
        campaign.occurrences.push_back(std::move(spec));
    }
    if (const auto regions = data.find("regioes"); regions != data.end()) {
        if (!regions->is_object()) fail("regioes", "esperado um objeto nome → área");
        for (const auto& [name, bounds] : regions->items())
            campaign.regions.push_back({name, requireArea(bounds, "regioes." + name)});
    }
    return campaign;
}

std::shared_ptr<CampaignSpec> CampaignSpec::beside(const fs::path& package) {
    const auto path = package.parent_path() / "campanha.json";
    std::error_code error;
    if (!fs::exists(path, error)) return nullptr;
    return std::make_shared<CampaignSpec>(load(path));
}

namespace {
OccurrenceSpec parseOccurrence(const Json& data, const fs::path& shelf) {
    requireKeys(data, "manifesto", {
        "formato", "id", "rotulo", "titulo", "contrato", "relogio", "local",
        "elenco", "abertura", "kit", "deposito", "disjuntor", "vigilia", "vestigios"
    }, {"criaturas", "jogador", "regras"});

    const int format = requireInt(data.at("formato"), "formato");
    if (format != 1) fail("formato", "apenas formato 1 é suportado");

    OccurrenceSpec spec;
    spec.id = requireText(data.at("id"), "id");
    if (!validOccurrenceId(spec.id)) {
        fail("id", "use de 1 a 32 caracteres: a-z, 0-9 ou hífen, iniciando por letra ou dígito");
    }
    spec.label = requireText(data.at("rotulo"), "rotulo");
    spec.title = requireText(data.at("titulo"), "titulo");

    const auto& contract = data.at("contrato");
    requireKeys(contract, "contrato", {
        "contratante", "cliente", "endereco", "pedido", "valor", "desconto_dano"
    }, {"moeda"});
    spec.contractor = requireText(contract.at("contratante"), "contrato.contratante");
    spec.client = requireText(contract.at("cliente"), "contrato.cliente");
    spec.address = requireText(contract.at("endereco"), "contrato.endereco");
    spec.request = requireText(contract.at("pedido"), "contrato.pedido");
    spec.payment = requireInt(contract.at("valor"), "contrato.valor", 1);
    spec.damageDiscount = requireInt(contract.at("desconto_dano"), "contrato.desconto_dano", 0, 100);
    if (const auto currency = contract.find("moeda"); currency != contract.end())
        spec.currency = requireText(*currency, "contrato.moeda");

    spec.clock = requireInt(data.at("relogio"), "relogio", 0, 86399);

    const auto& place = data.at("local");
    if (!place.is_object()) fail("local", "esperado um objeto JSON");
    bool area = false;
    if (place.size() == 1 && place.contains("planta")) {
        checkRelativePath(requireText(place.at("planta"), "local.planta"), "local.planta");
    } else {
        requireKeys(place, "local", {"bairro", "casa", "revisao"}, {"area", "casas"});
        checkRelativePath(requireText(place.at("bairro"), "local.bairro"), "local.bairro");
        area = place.at("casa").is_null();
        if (!area) spec.house = requireText(place.at("casa"), "local.casa");
        (void)requireText(place.at("revisao"), "local.revisao", false);
        if (const auto bounds = place.find("area"); bounds != place.end()) spec.area = requireArea(*bounds, "local.area");
        if (const auto houses = place.find("casas"); houses != place.end()) {
            if (!houses->is_array()) fail("local.casas", "esperada uma lista de casas");
            for (const auto& item : *houses) {
                auto name = requireText(item, "local.casas");
                if (name == spec.house || std::ranges::contains(spec.houses, name))
                    fail("local.casas", "casa repetida: \"" + name + "\"");
                spec.houses.push_back(std::move(name));
            }
        }
    }

    if (data.contains("jogador")) spec.player = requireText(data.at("jogador"), "jogador");
    if (const auto rules = data.find("regras"); rules != data.end()) {
        if (!rules->is_array()) fail("regras", "esperada uma lista de regras");
        if (rules->empty()) fail("regras", "lista vazia; cite ao menos uma regra ou apague a chave");
        spec.rules.reserve(rules->size());
        for (std::size_t i = 0; i < rules->size(); ++i) {
            const std::string context = "regras[" + std::to_string(i) + "]";
            std::string rule = requireText((*rules)[i], context);
            if (!validRuleId(rule)) fail(context, "use <casa>/regra/<chave>");
            if (std::ranges::contains(spec.rules, rule)) fail(context, "regra repetida: \"" + rule + "\"");
            spec.rules.push_back(std::move(rule));
        }
    }
    spec.cast = requireText(data.at("elenco"), "elenco", false);
    if (spec.hasCast() && !caseContent)
        fail("elenco", "o elenco \"" + spec.cast + "\" vem do módulo nativo do projeto; compile-o e abra com --modulo CAMINHO");
    if (spec.hasCast() && spec.cast != caseContent->cast)
        fail("elenco", "o módulo aberto não oferece \"" + spec.cast + "\"; use \"" + std::string(caseContent->cast) + "\" ou \"\"");

    const auto& opening = data.at("abertura");
    requireKeys(opening, "abertura", {"olho", "frente", "cabine", "aviso"}, {"degrau", "estacionamento"});
    spec.eye = requireVec3(opening.at("olho"), "abertura.olho");
    spec.forward = requireVec3(opening.at("frente"), "abertura.frente", true);
    if (!opening.at("cabine").is_boolean()) fail("abertura.cabine", "esperado true ou false");
    spec.cab = opening.at("cabine").get<bool>();
    if (spec.cab && !spec.hasCast()) {
        fail("abertura.cabine", "cabine só é válida com elenco");
    }
    const bool hasStep = opening.contains("degrau") && !opening.at("degrau").is_null();
    if (spec.cab && !hasStep) {
        fail("abertura.degrau", "degrau é obrigatório quando cabine é true");
    }
    if (hasStep) {
        spec.step = requireVec3(opening.at("degrau"), "abertura.degrau");
    }
    if (opening.contains("estacionamento") && !opening.at("estacionamento").is_null()) {
        const auto& parking = opening.at("estacionamento");
        requireKeys(parking, "abertura.estacionamento", {"posicao", "graus"});
        const auto& degrees = parking.at("graus");
        if (!degrees.is_number()) fail("abertura.estacionamento.graus", "esperado um número");
        spec.parking = OccurrenceParking{requireVec3(parking.at("posicao"), "abertura.estacionamento.posicao"), degrees.get<float>()};
    }
    spec.notice = requireText(opening.at("aviso"), "abertura.aviso");

    const auto& kit = data.at("kit");
    requireKeys(kit, "kit", {"socorro"});
    spec.medical = requireInt(kit.at("socorro"), "kit.socorro", 0);

    const auto& deposit = data.at("deposito");
    if (!deposit.is_null()) {
        requireKeys(deposit, "deposito", {
            "posicao", "alcance", "cartuchos", "socorro", "cameras", "sensores", "armadilhas", "aviso"
        });
        spec.deposit = OccurrenceDeposit{
            .position = requireVec3(deposit.at("posicao"), "deposito.posicao"),
            .reach = requireFloat(deposit.at("alcance"), "deposito.alcance", true),
            .shells = requireInt(deposit.at("cartuchos"), "deposito.cartuchos", 0),
            .medical = requireInt(deposit.at("socorro"), "deposito.socorro", 0),
            .cameras = requireInt(deposit.at("cameras"), "deposito.cameras", 0),
            .sensors = requireInt(deposit.at("sensores"), "deposito.sensores", 0),
            .traps = requireInt(deposit.at("armadilhas"), "deposito.armadilhas", 0),
            .notice = requireText(deposit.at("aviso"), "deposito.aviso"),
        };
    }

    const auto& breaker = data.at("disjuntor");
    if (!breaker.is_null()) {
        if (area) fail("disjuntor", "quadro de luz exige uma casa em local.casa");
        spec.breaker = requireVec3(breaker, "disjuntor");
    }

    const auto& watch = data.at("vigilia");
    if (!watch.is_array()) fail("vigilia", "esperada uma lista de posições");
    spec.watch.reserve(watch.size());
    for (std::size_t i = 0; i < watch.size(); ++i) {
        spec.watch.push_back(requireVec3(watch[i], "vigilia[" + std::to_string(i) + "]"));
    }

    const auto& traces = data.at("vestigios");
    if (!traces.is_array()) fail("vestigios", "esperada uma lista de vestígios");
    spec.traces.reserve(traces.size());
    std::unordered_set<std::string> seen;
    for (std::size_t i = 0; i < traces.size(); ++i) {
        const std::string context = "vestigios[" + std::to_string(i) + "]";
        const auto& item = traces[i];
        requireKeys(item, context, {"id", "titulo", "nota", "posicao", "alcance"}, {"grupo", "lavagem"});
        std::string traceId = requireText(item.at("id"), context + ".id");
        if (!validTraceId(traceId)) {
            fail(context + ".id", "use de 1 a 32 caracteres: a-z, 0-9 ou hífen");
        }
        if (!seen.insert(traceId).second) {
            fail(context + ".id", "identificador de vestígio repetido: \"" + traceId + "\"");
        }
        std::string group;
        if (const auto value = item.find("grupo"); value != item.end()) {
            group = requireText(*value, context + ".grupo");
            if (!validTraceId(group)) {
                fail(context + ".grupo", "use de 1 a 32 caracteres: a-z, 0-9 ou hífen");
            }
        }
        std::optional<double> washMinutes;
        if (const auto value = item.find("lavagem"); value != item.end()) {
            if (!value->is_number()) fail(context + ".lavagem", "esperado um número positivo em minutos; exige grupo");
            const double minutes = value->get<double>();
            if (group.empty() || !std::isfinite(minutes) || minutes <= 0.0 || minutes > 1.e12 / 60.) {
                fail(context + ".lavagem", "valor deve ser positivo em minutos, até 1.e12/60, e exige grupo");
            }
            washMinutes = minutes;
        }
        spec.traces.push_back(OccurrenceTrace{
            .id = std::move(traceId),
            .title = requireText(item.at("titulo"), context + ".titulo"),
            .note = requireText(item.at("nota"), context + ".nota"),
            .position = requireVec3(item.at("posicao"), context + ".posicao"),
            .reach = requireFloat(item.at("alcance"), context + ".alcance", true),
            .group = std::move(group),
            .washMinutes = washMinutes,
        });
    }

    for (std::size_t i = 0; i < spec.traces.size(); ++i) {
        const auto& trace = spec.traces[i];
        if (trace.washMinutes && std::ranges::none_of(spec.traces, [&](const OccurrenceTrace& alternative) {
                return alternative.group == trace.group && !alternative.washMinutes;
            })) {
            fail("vestigios[" + std::to_string(i) + "].lavagem",
                 "o grupo precisa de pelo menos uma alternativa não lavável");
        }
    }

    if (const auto creatures = data.find("criaturas"); creatures != data.end()) {
        if (!creatures->is_array()) fail("criaturas", "esperada uma lista de criaturas");
        for (std::size_t i = 0; i < creatures->size(); ++i) {
            const std::string context = "criaturas[" + std::to_string(i) + "]";
            const auto& item = (*creatures)[i];
            requireKeys(item, context, {"id", "especie", "posicao", "direcao", "ferimentos", "memoria", "traumas",
                                        "adaptacoes", "territorio", "hospedeiro"});
            auto species = publishedSpecies(shelf, requireText(item.at("especie"), context + ".especie"),
                                            context + ".especie", spec.creatures);
            Individual who;
            try {
                who = Individual::parse(item);
            } catch (const std::runtime_error& error) {
                fail(context, error.what());
            }
            if (!validTraceId(who.id)) fail(context + ".id", "use de 1 a 32 caracteres: a-z, 0-9 ou hífen");
            spec.creatures.push_back({std::move(species), std::move(who)});
        }
    }
    if (spec.hasCast()) spec.castSpecies = publishedSpecies(shelf, std::string(caseContent->species), "elenco", spec.creatures);

    if (!spec.hasCast() && spec.traces.empty()) {
        fail("vestigios", "ocorrência sem elenco exige ao menos um vestígio");
    }

    return spec;
}
} // namespace
} // namespace venn
