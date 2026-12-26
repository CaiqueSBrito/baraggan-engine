#include "blueprint.hpp"
#include "case.hpp"
#include "devices.hpp"
#include "exploration.hpp"
#include "incident.hpp"
#include "packages.hpp"
#include "renderer.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unistd.h>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr int version = 4;
constexpr std::uintmax_t maxFileSize = 8 * 1024 * 1024;
// O nome do arquivo é montado por savePath(occurrence): "case-" + código + ".json".
constexpr std::size_t occurrenceIdSize = 32;
constexpr char hexDigits[] = "0123456789abcdef";

void expect(bool condition) {
    if (!condition) throw std::runtime_error("dados fora do formato da ocorrência");
}

fs::path savePath(const std::string& occurrence) {
    const auto name = "case-" + occurrence + ".json";
    const auto dir = dataDir();
    if (dir.empty()) throw std::runtime_error("diretório de salvamento indisponível");
    return dir / name;
}

bool replaceFile(const fs::path& path, const std::string& data) {
    // O temporário é exclusivo e fica no mesmo diretório; o slot antigo só muda no rename.
    auto temporary = path.string() + ".XXXXXX";
    const int fd = mkstemp(temporary.data());
    if (fd < 0) return false;
    bool written = false;
    if (auto* file = fdopen(fd, "wb")) {
        written = std::fwrite(data.data(), 1, data.size(), file) == data.size() &&
                  std::fflush(file) == 0 && fsync(fd) == 0;
        if (std::fclose(file) != 0) written = false;
    } else close(fd);
    if (written && std::rename(temporary.c_str(), path.c_str()) == 0) return true;
    std::remove(temporary.c_str());
    return false;
}

bool writeDocument(const fs::path& path, const Json& document) {
    auto data = document.dump();
    data.push_back('\n');
    return data.size() <= maxFileSize && replaceFile(path, data);
}

Json readDocument(std::ifstream& file) {
    const std::streamoff size = file.tellg();
    expect(size > 0 && std::uintmax_t(size) <= maxFileSize);
    file.seekg(0);
    // Ler um tamanho fixo também limita o custo se o arquivo for alterado durante a leitura.
    std::string data(std::size_t(size), '\0');
    expect(bool(file.read(data.data(), std::streamsize(size))) && file.peek() == std::char_traits<char>::eof());
    return Json::parse(data, [](int depth, Json::parse_event_t, Json&) {
        expect(depth <= 16);
        return true;
    });
}

bool validOccurrenceId(std::string_view id) {
    return id.size() == occurrenceIdSize && id.find_first_not_of(hexDigits) == std::string_view::npos;
}

// Um esquema para escrever e ler: nenhum campo de sessão depende do layout binário de um tipo.
template<bool Reading>
struct Archive {
    static constexpr bool reading = Reading;
    Json& data;

    Json& child(const char* name) {
        if constexpr (Reading) {
            expect(data.is_object());
            return data.at(name);
        } else return data[name];
    }

    template<class Value>
    static void value(Json& node, Value& result) {
        using T = std::remove_const_t<Value>;
        if constexpr (std::is_enum_v<T>) {
            using Storage = std::underlying_type_t<T>;
            auto raw = static_cast<Storage>(result);
            value(node, raw);
            if constexpr (Reading) result = static_cast<T>(raw);
        } else if constexpr (std::is_same_v<T, std::string>) {
            if constexpr (Reading) {
                const auto& text = node.get_ref<const std::string&>();
                expect(text.size() <= 1024 && text.find('\0') == std::string::npos);
                result = text;
            } else node = result;
        } else if constexpr (std::is_same_v<T, bool>) {
            if constexpr (Reading) result = node.get<bool>();
            else node = result;
        } else if constexpr (std::is_integral_v<T>) {
            if constexpr (Reading) {
                expect(node.is_number_integer());
                if (node.is_number_unsigned()) {
                    const auto raw = node.get<std::uint64_t>();
                    expect(std::in_range<T>(raw));
                    result = static_cast<T>(raw);
                } else {
                    const auto raw = node.get<std::int64_t>();
                    expect(std::in_range<T>(raw));
                    result = static_cast<T>(raw);
                }
            } else node = result;
        } else if constexpr (std::is_floating_point_v<T>) {
            if constexpr (Reading) {
                expect(node.is_number());
                const double raw = node.get<double>();
                expect(std::isfinite(raw) && std::abs(raw) <= std::numeric_limits<T>::max());
                result = static_cast<T>(raw);
            } else {
                expect(std::isfinite(result));
                node = result;
            }
        } else {
            constexpr auto n = T::length();
            if constexpr (Reading) expect(node.is_array() && node.size() == std::size_t(n));
            else node = Json::array();
            for (glm::length_t i = 0; i < n; ++i) value(node[std::size_t(i)], result[i]);
        }
    }

    void field(const char* name, auto& result) { value(child(name), result); }
    void field(const char* name, auto& result, auto codec) {
        Archive nested{child(name)};
        codec(nested, result);
    }
    void member(const char* name, auto& object, auto fieldPtr, auto... codec) {
        field(name, object.*fieldPtr, codec...);
    }
    void optionalMember(const char* name, auto& object, auto fieldPtr, auto... codec) {
        if constexpr (Reading) {
            expect(data.is_object());
            if (!data.contains(name)) return;
        }
        member(name, object, fieldPtr, codec...);
    }

    void sequence(auto& values, std::size_t limit, auto... codec) {
        if constexpr (Reading) {
            expect(data.is_array() && data.size() <= limit);
            if constexpr (requires { values.resize(data.size()); }) values.resize(data.size());
            else expect(data.size() == values.size());
        } else {
            expect(values.size() <= limit);
            data = Json::array();
        }
        std::size_t index = 0;
        for (auto& item : values) {
            if constexpr (sizeof...(codec) == 0) value(data[index++], item);
            else {
                Archive nested{data[index++]};
                (codec(nested, item), ...);
            }
        }
    }
};

template<class T>
struct Commit {
    T& source;
    void member(const char*, T& destination, auto field, auto...) const noexcept {
        destination.*field = std::move(source.*field);
    }
    void optionalMember(const char* name, T& destination, auto field, auto... codec) const noexcept {
        member(name, destination, field, codec...);
    }
};

auto arrayOf(std::size_t limit, auto... codec) {
    return [=](auto& ar, auto& values) { ar.sequence(values, limit, codec...); };
}

constexpr auto actor = [](auto& ar, auto& v) {
    ar.field("pes", v.feet);
    ar.field("direcao", v.yaw);
    ar.field("velocidade", v.speed);
    ar.field("fala", v.talk);
    ar.field("piscar", v.blink);
    ar.field("dor", v.hurt);
    ar.field("visivel", v.visible);
    ar.field("vivo", v.alive);
};
constexpr auto game = [](auto& ar, auto& v) {
    ar.field("moradores", v.actors, arrayOf(ActorCount, actor));
    ar.field("tempo", v.elapsed);
    ar.field("ruido", v.noise);
    ar.field("reacao", v.feedback);
    ar.field("evacuada", v.evacuated);
    ar.field("expulso", v.expelled);
    ar.field("resgatado", v.rescued);
    ar.field("estado_critico", v.critical);
    ar.field("dano_material", v.damaged);
    ar.field("falante", v.speaking);
};
constexpr auto body = [](auto& ar, auto& v) {
    ar.field("centro", v.center);
    ar.field("meia_extensao", v.half);
    ar.field("eixo", v.axis);
    ar.field("base", v.bottom);
    ar.field("topo", v.top);
};
constexpr auto door = [](auto& ar, auto& v) {
    ar.field("angulo", v.angle);
    ar.field("abrindo", v.open);
    ar.field("obstruida", v.blocked);
};
// Índices das luzes acesas. Sessões anteriores guardavam um número com um bit por luz.
constexpr auto circuits = [](auto& ar, auto& mask) {
    if constexpr (ar.reading) {
        mask.reset();
        if (ar.data.is_number_unsigned()) {
            for (auto bits = ar.data.template get<std::uint64_t>(); bits; bits &= bits - 1) mask.set(std::countr_zero(bits));
            return;
        }
        expect(ar.data.is_array() && ar.data.size() <= maxLights);
        for (const auto& item : ar.data) {
            expect(item.is_number_unsigned() && item.template get<std::uint64_t>() < maxLights);
            mask.set(item.template get<std::size_t>());
        }
    } else {
        ar.data = Json::array();
        for (std::size_t i = 0; i < maxLights; ++i) if (mask[i]) ar.data.push_back(i);
    }
};
constexpr auto viewFields = [](auto& ar, auto& v) {
    ar.field("olho", v.eye);
    ar.field("frente", v.forward);
    ar.field("exposicao", v.exposure);
    ar.field("luminaria", v.lamp);
    ar.field("lanterna", v.flashlight);
    ar.field("deslocamento_lampada", v.bulbOffset);
    ar.field("luz_do_dia", v.daylight);
    ar.field("tempo_visual", v.time);
    ar.field("chuva", v.rain);
    ar.field("umidade", v.wetness);
    ar.field("relampago", v.lightning);
    ar.field("autoexposicao", v.autoExposure);
    ar.optionalMember("profundidade_de_campo", v, &View::depthOfField); // Partidas antigas não o têm.
    ar.field("zoom", v.zoom);
    ar.field("circuitos", v.circuits, circuits);
    ar.field("movimento", v.motion, arrayOf(v.motion.size()));
};

constexpr auto debris = [](auto& ar, auto& v) {
    ar.field("gerados", v.generated);
    ar.field("tempo_residual", v.remainder);
    ar.field("fragmentos", v.poses, arrayOf(Rubble::maxFragments, [](auto& item, auto& pose) {
        item.field("indice", pose.index);
        item.field("posicao", pose.position);
        item.field("rotacao", pose.rotation);
        item.field("velocidade", pose.linear);
        item.field("giro", pose.angular);
        item.field("ativo", pose.active);
    }));
};

bool between(auto value, auto low, auto high) { return value >= low && value <= high; }

bool worldPoint(glm::vec3 point) {
    return glm::all(glm::lessThanEqual(glm::abs(point), glm::vec3(10000.f)));
}

bool unit(auto value) { return std::abs(glm::dot(value, value) - 1.f) <= .02f; }

// Save antigo: o gravador portátil vem em `aparelhos.itens` com "emMaos". Em mãos, a unidade sai da caçamba para a mão;
// apoiado no mundo, sai da carga, para não existirem dois gravadores (um no mundo e outro na caçamba).
void settleLegacyRecorder(const Json& document, Inventory& inventory) {
    if (!document.contains("aparelhos")) return;
    const auto& devices = document.at("aparelhos");
    const bool single = !devices.contains("itens"); // Versão 1: um aparelho de cada tipo, sem lista.
    for (const auto& item : single ? Json::array({devices.at("gravador")}) : devices.at("itens")) {
        if (!single && item.at("id") != "__gravador_portatil__") continue;
        expect(item.at("emMaos").is_boolean());
        if (item.at("emMaos").get<bool>()) {
            if (inventory.inHand(Tool::Recorder) == 0 && inventory.withdraw(Tool::Recorder) != Refusal::None)
                throw std::runtime_error("gravador em mãos sem unidade na carga");
        } else {
            while (inventory.withdraw(Tool::Recorder) == Refusal::None) inventory.consume(Tool::Recorder);
            while (inventory.consume(Tool::Recorder) == Refusal::None) {}
        }
        return;
    }
}

} // namespace

struct CaseSnapshot {
    template<class C, class A>
    static void fields(C& c, A& ar) {
        constexpr auto device = [](auto& a, auto& v) {
            a.field("tipo", v.kind);
            a.field("posicao", v.position);
            a.field("frente", v.forward);
            a.field("proxima_amostra", v.nextSample);
            a.field("usado", v.spent);
        };
        constexpr auto sample = [](auto& a, auto& v) {
            a.field("tipo", v.kind);
            a.field("origem", v.origin);
            a.field("posicao", v.position);
            a.field("tempo", v.elapsed);
            a.field("alvo", v.actor);
        };
        auto field = [&](const char* name, auto ptr, auto... codec) { ar.member(name, c, ptr, codec...); };
        field("estado", &Case::state, game);
        // Tiros, o colapso retardado e os rombos de criatura, que `criaturas` distingue.
        field("impactos", &Case::impacts, [](auto& a, auto& v) {
            a.sequence(v, Case::shotLimit + Case::breachLimit, [](auto& item, auto& hit) { item.value(item.data, hit.point); });
        });
        field("ponto_colapso", &Case::collapsePoint_);
        field("ponto_armadilha", &Case::trapHold_);
        field("trancas", &Case::locked_, arrayOf(32));
        field("vedacoes", &Case::sealed_, arrayOf(32));
        field("dispositivos", &Case::devices_, arrayOf(5, device));
        field("gravacoes", &Case::samples_, arrayOf(Case::maximumSamples, sample));
        field("album", &Case::album_, arrayOf(Case::maximumSamples, sample));
        field("entrevistas", &Case::interviews_, arrayOf(Parasite));
        field("pistas", &Case::evidence_);
        field("desfecho", &Case::outcome_);
        field("recepcao", &Case::visit_);
        field("municao_carregada", &Case::loaded_);
        field("municao_reserva", &Case::reserve_);
        field("acertos", &Case::parasiteHits_);
        field("velocidade_vigilia", &Case::speed_);
        field("vigiar_ate", &Case::watchTarget_);
        field("revisao", &Case::sampleCursor_);
        field("fala_restante", &Case::talkRemaining_);
        field("espera_porta", &Case::doorWait_);
        field("vulnerabilidade", &Case::vulnerable_);
        field("recarga", &Case::reloading_);
        field("aviso_colapso", &Case::collapseGrace_);
        field("tempo_contido", &Case::trapped_);
        field("alerta", &Case::alertTime_);
        field("pulso_sonoro", &Case::soundBeat_);
        field("na_cabine", &Case::inCab_);
        field("rota_pendente", &Case::routePending_);
        field("passo_rota", &Case::routeStep_);
        field("equipado", &Case::supplied_);
        field("vigiando", &Case::watch_);
        field("mira_firme", &Case::braced_);
        field("disjuntor", &Case::breakerOn_);
        field("aviso_estrutura", &Case::weakWarned_);
        field("estrutura_comprometida", &Case::structureFailed_);
        field("legenda", &Case::subtitle_);
        // Campo opcional: saves anteriores aos vestígios por dados começam sem nenhum registrado.
        ar.optionalMember("vestigios", c, &Case::traceCollected_, arrayOf(c.spec_.traces.size()));
    }

    static void validate(Case& c) {
        const auto& s = c.state;
        expect(s.elapsed >= 0.f && s.elapsed <= 1e8f && between(s.speaking, -1, int(Parasite) - 1));
        expect(c.talkRemaining_ >= 0.f && (s.speaking >= 0) == (c.talkRemaining_ > 0.f));
        for (const auto& a : s.actors) expect(worldPoint(a.feet));
        for (const auto& hit : c.impacts) expect(worldPoint(hit.point));
        expect(worldPoint(c.collapsePoint_) && worldPoint(c.trapHold_));
        expect(c.locked_.size() == std::size_t(c.room_.doors) && c.sealed_.size() == c.locked_.size());
        for (const auto value : c.locked_) expect(value <= 1);
        for (const auto value : c.sealed_) expect(value <= 1);
        expect(c.traceCollected_.size() == c.spec_.traces.size());
        for (const auto value : c.traceCollected_) expect(value <= 1);
        expect(c.outcome_ <= Case::Outcome::Failure && c.visit_ <= Case::DoorVisit::Received);
        // Cada tiro consome um dos doze cartuchos.
        const auto breaches = std::size_t(std::ranges::count(c.impacts, true, &Case::Impact::creature));
        expect(breaches <= Case::breachLimit);
        expect(between(c.loaded_, 0, 4) && between(c.reserve_, 0, 12) &&
               c.loaded_ + c.reserve_ + c.impacts.size() - breaches <= Case::shotLimit && c.parasiteHits_ >= 0);
        expect(between(c.speed_, 0, 3) && between(c.watchTarget_, 0, 86399));
        const auto validPayment = [&c](int amount) {
            return amount == 0 || amount == c.agreedPayment || amount == c.agreedPayment * (100 - c.spec_.damageDiscount) / 100;
        };
        expect(validPayment(c.received_));
        constexpr int count = int(Case::Evidence::Count);
        expect(c.evidence_ < (1u << count));
        for (const auto& v : c.devices_)
            expect(v.kind <= Case::DeviceKind::Trap && worldPoint(v.position) && unit(v.forward) && v.nextSample >= 0.f);
        const auto checkSample = [&](const Case::Sample& v) {
            expect(v.kind <= Case::DeviceKind::Trap && between(v.elapsed, 0.f, s.elapsed) &&
                   between(v.actor, -1, int(ActorCount + c.creatures.size()) - 1) && worldPoint(v.origin) && worldPoint(v.position));
        };
        for (const auto& v : c.samples_) checkSample(v);
        for (const auto& v : c.album_) {
            checkSample(v);
            expect(v.kind == Case::DeviceKind::Camera);
        }
        c.sampleCursor_ = std::clamp(c.sampleCursor_, 0, std::max(0, int(c.samples_.size()) - 1));
    }
};

template<class A, class P>
void Case::explorationSnapshot(A& ar, P& p) {
    auto field = [&](const char* name, auto ptr, auto... codec) { ar.member(name, p, ptr, codec...); };
    field("examinado", &Exploration::examined);
    field("pose_dos_objetos", &Exploration::moving, arrayOf(32, body));
    field("portas", &Exploration::doors, arrayOf(32, door));
    field("posicao_xz", &Exploration::position);
    field("direcao_anterior", &Exploration::oldDirection);
    field("piso", &Exploration::floor);
    field("agachamento", &Exploration::lowered);
    field("passada", &Exploration::gait);
    field("esforco", &Exploration::effort);
    field("foco", &Exploration::focus);
    field("velocidade_de_queda", &Exploration::fallSpeed);
    field("no_chao", &Exploration::grounded);
    field("alvo", &Exploration::target);
    field("vestigio", &Exploration::evidence);
    field("objeto_seguro", &Exploration::held);
    field("inspecao", &Exploration::inspection);
    field("interruptor", &Exploration::trigger);
    field("estados_dos_circuitos", &Exploration::states, arrayOf(maxLights));
}

std::string Case::newOccurrenceId() {
    std::random_device source;
    std::uniform_int_distribution<std::uint32_t> nextWord;
    std::string id(occurrenceIdSize, '0');
    for (std::size_t i = 0; i < id.size();) {
        auto word = nextWord(source);
        for (int digit = 0; digit < 8; ++digit, word >>= 4)
            id[i++] = hexDigits[word & 15u];
    }
    return id;
}

bool Case::recordPayment(int amount) const {
    try {
        expect(amount == 0 || amount == agreedPayment ||
               amount == agreedPayment * (100 - spec_.damageDiscount) / 100);
        expect(validOccurrenceId(occurrenceId_));
        const auto path = savePath(spec_.id);
        std::error_code error;
        const auto status = fs::status(path, error);
        if (status.type() == fs::file_type::not_found) return true;
        expect(fs::is_regular_file(status));
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        expect(bool(file));
        auto document = readDocument(file);
        // O formato anterior não tinha identidade e não pode pertencer a esta ocorrência.
        if (document.at("versao") == 1 && !document.contains("ocorrencia_id")) return true;
        const auto& savedId = document.at("ocorrencia_id").get_ref<const std::string&>();
        expect(validOccurrenceId(savedId));
        if (savedId != occurrenceId_) return true;
        expect((document.at("versao") == version || document.at("versao") == 3 ||
                document.at("versao") == 2) &&
               document.at("ocorrencia") == spec_.upperId());
        auto& receipt = document.at("valor_recebido");
        expect(receipt.is_number_integer() && receipt == 0);
        // Atualiza só o recibo. O mundo permanece no ponto do último salvamento.
        receipt = amount;
        return writeDocument(path, document);
    } catch (const std::exception&) {
        return false;
    }
}

void Case::save(const Exploration& player, const View& view, const Rubble* rubble) {
    try {
        expect(validOccurrenceId(occurrenceId_));
        Json document{{"versao", version}, {"ocorrencia", spec_.upperId()},
                      {"ocorrencia_id", occurrenceId_}, {"valor_recebido", received_}};
        Archive<false> occurrence{document["caso"]};
        CaseSnapshot::fields(std::as_const(*this), occurrence);
        document["caso"]["inventario"] = inventory_.toJson();
        document["caso"]["jogador"] = who_.id;
        // Módulos da ocorrência: consequências, clínica, tutorial e caderno de papel.
        consequences_.save(document);
        clinic_.save(document["clinica"]);
        tutorial_.save(document["tutorial"]);
        notebook_.save(document["caderno"], savePath(spec_.id).parent_path().string());
        Archive<false> exploration{document["exploracao"]};
        explorationSnapshot(exploration, player);
        Archive<false> camera{document["camera"]};
        viewFields(camera, view);
        document["aparelhos"] = electronics_.save();
        if (!creatures.empty()) saveCreatures(document["criaturas"]);
        if (fallen_ && !fallen_->empty()) document["quedas"] = fallen_->save();
        if (player.machine) player.machine->save(document["blueprints"],player.targets());
        if (auto surveillance = cameras_.save(); !surveillance.is_null())
            document["cameras"] = std::move(surveillance);
        if (rubble) {
            const auto saved = rubble->snapshot();
            Archive<false>{document}.field("escombros", saved, debris);
        }
        if (!writeDocument(savePath(spec_.id), document))
            throw std::runtime_error("falha de escrita");
        feedback_ = "Sessão salva.";
    } catch (const std::exception&) {
        feedback_ = "Não foi possível salvar. O salvamento anterior não foi substituído.";
    }
    feedbackHold_ = 5.f;
}

void Case::load(Exploration& player, View& view, Incident& incident) {
    try {
        const auto path = savePath(spec_.id);
        std::error_code error;
        const auto status = fs::status(path, error);
        if (!fs::is_regular_file(status)) {
            feedback_ = status.type() == fs::file_type::not_found ? "Ainda não existe uma sessão salva." :
                        "Não foi possível abrir a sessão salva.";
            feedbackHold_ = 5.f;
            return;
        }
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) {
            feedback_ = "Não foi possível abrir a sessão salva.";
            feedbackHold_ = 5.f;
            return;
        }
        auto document = readDocument(file);
        int format{};
        Archive<true> root{document};
        root.field("versao", format);
        expect(document.at("ocorrencia") == spec_.upperId());
        if (format != version && format != 3 && format != 2) {
            feedback_ = "A versão desta sessão salva não é compatível.";
            feedbackHold_ = 5.f;
            return;
        }
        auto id = document.at("ocorrencia_id").get<std::string>();
        expect(validOccurrenceId(id));
        // Sessão anterior à rota guiada: a rota volta ao início.
        if (format < 4) {
            auto& caso = document.at("caso");
            caso["rota_pendente"] = spec_.venn();
            caso["passo_rota"] = 0;
        }

        const std::string savedWho = document.at("caso").value("jogador", std::string(Playable::usual));
        const auto who = playableFrom(room_.players, savedWho);
        if (!who) {
            feedback_ = "Sessão salva recusada: o personagem jogável \"" + savedWho + "\" não existe neste lugar. A partida atual foi mantida.";
            feedbackHold_ = 5.f;
            return;
        }
        Case next(room_, spec_, *who);
        root.field("valor_recebido", next.received_);
        Exploration restored(player);
        restored.footing = {}; // a cópia salva não herda o tropeço de quem a carregou
        View camera = view; // Preserva opções de depuração e o overlay emprestado pelo loop.
        Archive<true> occurrence{document.at("caso")};
        CaseSnapshot::fields(next, occurrence);
        // Inventário atual: chave "inventario". Save antigo: `ferramenta` e `estoque` (com `equipado` dizendo se abasteceu) viram inventário.
        if (document.at("caso").contains("inventario")) {
            next.inventory_.fromJson(document.at("caso").at("inventario"));
        } else {
            const auto& caso = document.at("caso");
            expect(caso.at("ferramenta").is_number_integer());
            const int oldTool = caso.at("ferramenta").get<int>();
            const auto& stock = caso.at("estoque");
            std::array<int, 3> oldStock{};
            expect(stock.is_array() && stock.size() == oldStock.size());
            for (std::size_t i = 0; i < oldStock.size(); ++i) {
                expect(stock[i].is_number_integer());
                oldStock[i] = stock[i].get<int>();
            }
            try {
                Inventory::fromLegacy(oldTool, oldStock, caso.at("equipado").get<bool>(), Case::loadoutOf(next.who_), next.inventory_);
                settleLegacyRecorder(document, next.inventory_);
            } catch (const std::runtime_error& error) {
                feedback_ = std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
                feedbackHold_ = 5.f;
                return;
            }
        }
        // Poses acrescentadas depois da gravação ficam em repouso.
        if (auto& motion = document.at("camera").at("movimento"); motion.is_array())
            while (motion.size() < View{}.motion.size()) motion.push_back({1,0,0,0});
        Archive<true> exploration{document.at("exploracao")};
        explorationSnapshot(exploration, restored);
        // Sessões anteriores guardavam um número fixo de circuitos, maior que o de luzes.
        restored.states.resize(player.room.lights.size());
        restored.restart();
        // Sem o campo, a sessão é anterior aos blueprints com estado e eles começam do zero.
        if (const auto blueprints = document.find("blueprints"); blueprints != document.end()) {
            try {
                if (!restored.machine) restored.machine = std::make_shared<Machine>();
                restored.machine->restore(*blueprints);
            } catch (const std::invalid_argument& error) {
                feedback_ = std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
                feedbackHold_ = 5.f;
                return;
            }
        }
        // Sem o campo, a sessão é anterior às criaturas do manifesto e elas começam do início.
        if (const auto wild = document.find("criaturas"); wild != document.end()) {
            try {
                next.loadCreatures(*wild);
            } catch (const std::runtime_error& error) {
                feedback_ = std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
                feedbackHold_ = 5.f;
                return;
            }
        }
        Archive<true> visual{document.at("camera")};
        viewFields(visual, camera);
        CaseSnapshot::validate(next);
        if (document.contains("aparelhos")) {
            expect(document.at("aparelhos").is_object());
            next.electronics_.load(document.at("aparelhos"));
        } else {
            next.electronics_.setMains(next.breakerOn_);
            // Sessão anterior à lista de aparelhos: uma caixa só, com a posição 12 cm acima do apoio.
            const std::string box(next.electronics_.find(venn::DeviceKind::Amplifier, [](glm::vec3) { return true; }));
            if (!box.empty()) {
                Archive<true> legacy{document.at("caso")};
                glm::vec3 position{};
                bool on{}, carried{};
                legacy.field("posicao_amplificador", position);
                legacy.field("amplificador", on);
                legacy.field("amplificador_em_maos", carried);
                expect(worldPoint(position));
                if (glm::distance(position, next.electronics_.center(box)) > .35f)
                    next.electronics_.placeAmplifier(box, position - glm::vec3(0, .12f, 0));
                next.electronics_.setAmpCarried(box, carried);
                next.electronics_.setAmpOn(box, on);
            }
        }
        const bool hasCameras = document.contains("cameras") && !document.at("cameras").is_null();
        if (hasCameras) {
            expect(document.at("cameras").is_object());
            next.cameras_.load(document.at("cameras"));
        }

        expect(restored.doors.size() == player.doors.size() && restored.moving.size() == player.moving.size());
        const int clues = int(player.room.clues.size());
        expect(clues >= 32 || restored.examined < (1u << clues));
        expect(between(restored.evidence, -1, clues - 1) &&
               between(restored.inspection, -1, clues - 1) && (!restored.focused() || restored.evidence >= 0));
        expect(restored.held == -1 || restored.held == player.room.table() || restored.held == player.room.chair());
        expect(restored.target >= -1 && restored.trigger >= -1);
        if (restored.target >= int(player.room.bodies.size())) restored.target = -1;
        if (restored.trigger >= int(player.room.triggers.size())) restored.trigger = -1;
        expect(worldPoint({restored.position.x, restored.floor, restored.position.y}) &&
               between(restored.lowered, 0.f, 1.f) &&
               between(restored.effort, 0.f, 1.f) && between(restored.focus, 0.f, 1.f) &&
               between(restored.gait, 0.f, 3.f) && std::abs(restored.fallSpeed) <= 10000.f);
        expect(unit(restored.oldDirection) && worldPoint(camera.eye) && unit(camera.forward) &&
               glm::dot(glm::vec2(camera.forward.x, camera.forward.z), glm::vec2(camera.forward.x, camera.forward.z)) > 1e-6f);
        for (const auto& v : restored.doors) expect(between(v.angle, 0.f, 1.571f));
        for (const auto& v : restored.moving)
            expect(worldPoint({v.center.x, v.bottom, v.center.y}) && unit(v.axis) &&
                   v.half.x >= 0.f && v.half.y >= 0.f && between(v.top, v.bottom, 10000.f));
        for (const auto& v : camera.motion)
            expect(unit(glm::vec2(v)) && std::abs(v.z) <= 20000.f && std::abs(v.w) <= 20000.f);
        for (const auto value : restored.states) expect(value <= 1);
        expect(camera.time >= 0. && camera.exposure > 0.f && between(camera.zoom, .1f, 10.f) &&
               between(camera.rain, 0.f, 1.f) && between(camera.wetness, 0.f, 1.f) &&
               between(camera.lightning, 0.f, 1.f));

        // A v2 gravava apenas os impactos. A v3 distingue queda, repouso e remoção.
        std::optional<Rubble::Snapshot> saved;
        if (format >= 3) {
            expect(document.contains("escombros") == !next.impacts.empty());
            if (!next.impacts.empty()) {
                root.field("escombros", saved.emplace(), debris);
                for (const auto& pose : saved->poses)
                    expect(worldPoint(pose.position) && worldPoint(pose.linear) && worldPoint(pose.angular));
            }
        }
        // Sem o campo, a sessão é anterior à queda ou não havia ninguém no chão.
        const auto falls = document.find("quedas");
        if (fallen_ && falls != document.end()) {
            try {
                fallen_->check(*falls,room_,camera);
            } catch (const std::invalid_argument& error) {
                feedback_ = std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
                feedbackHold_ = 5.f;
                return;
            }
        }
        std::string notice = "Sessão carregada.";
        if (id == occurrenceId_ && next.received_ == 0) next.received_ = received_;
        incident.rebuild(next.impacts,true,saved ? &*saved : nullptr);
        // A física aceitou o arquivo; a partir daqui não há alocações.
        occurrenceId_.swap(id);
        received_ = next.received_;
        Commit occurrenceCommit{next};
        CaseSnapshot::fields(*this, occurrenceCommit);
        inventory_ = next.inventory_;
        who_ = next.who_;
        electronics_ = std::move(next.electronics_);
        settleRecorder();
        electronics_.setMains(breakerOn_);
        electronics_.closePanel();
        cameras_.adopt(std::move(next.cameras_));
        creatures.adopt(std::move(next.creatures));
        victims_ = std::move(next.victims_);
        noises_.clear();
        // Módulos da ocorrência: consequências, clínica, tutorial e caderno de papel.
        // O caderno grava fotos como PNG ao lado do arquivo de sessão.
        // Antes da v4, ferimentos e mortes ficavam junto dos campos do caso.
        state.breached = std::ranges::any_of(impacts, [](const Impact& hit) { return hit.creature; });
        consequences_.load(format >= 4 ? document : document.at("caso"));
        state.creatureFled = consequences_.escaped();
        if (spec_.venn()) consequences_.setPayee(Mara);
        if (format >= 4) {
            clinic_.load(document.at("clinica"));
            tutorial_.load(document.at("tutorial"));
            notebook_.load(document.at("caderno"), savePath(spec_.id).parent_path().string());
        } else {
            clinic_.load(Json::object());
            notebook_.reset();
        }
        state.difficulty = tutorial_.difficulty;
        Commit explorationCommit{restored};
        explorationSnapshot(explorationCommit, player);
        player.machine = std::move(restored.machine);
        if (player.systems) player.systems->signals.clear();
        player.become(who_);
        player.halted.clear();
        view = camera;
        // Portas, móveis e escombros já estão no lugar em que os corpos os encontraram.
        if (fallen_) {
            if (falls != document.end()) fallen_->load(*falls,room_,view);
            else fallen_->clear();
        }
        blows_.clear();
        rested_ = true;
        request_ = Request::None;
        inputCount_ = 0;
        prompt_.clear();
        feedback_.swap(notice);
        feedbackHold_ = 5.f;
        ++loadRevision;
    } catch (const std::exception&) {
        feedback_ = "Sessão salva inválida. A partida atual foi mantida.";
        feedbackHold_ = 5.f;
    }
}
} // namespace venn
