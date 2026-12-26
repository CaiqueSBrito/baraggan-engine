#include "case.hpp"
#include "devices.hpp"
#include "exploration.hpp"
#include "incident.hpp"
#include "packages.hpp"
#include "renderer.hpp"
#include "snapshot.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using namespace snapshot;
namespace fs = std::filesystem;
constexpr int version = 4;
// O nome do arquivo é montado por savePath(occurrence): "case-" + código + ".json".
constexpr std::size_t occurrenceIdSize = 32;
constexpr char hexDigits[] = "0123456789abcdef";

fs::path savePath(const std::string& occurrence) {
    const auto name = "case-" + occurrence + ".json";
    const auto dir = dataDir();
    if (dir.empty()) throw std::runtime_error("diretório de salvamento indisponível");
    return dir / name;
}

bool validOccurrenceId(std::string_view id) {
    return id.size() == occurrenceIdSize && id.find_first_not_of(hexDigits) == std::string_view::npos;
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
        field("trancas", &Case::locked_, arrayOf(Room::maxDoors));
        field("vedacoes", &Case::sealed_, arrayOf(Room::maxDoors));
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
        Snapshot::save(document, player, view);
        document["aparelhos"] = electronics_.save();
        if (!creatures.empty()) saveCreatures(document["criaturas"]);
        if (fallen_ && !fallen_->empty()) document["quedas"] = fallen_->save();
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
        Exploration restored = Snapshot::player(document, player);
        try {
            Snapshot::world(document, restored);
        } catch (const std::invalid_argument& error) {
            feedback_ = std::string("Sessão salva recusada: ") + error.what() + ". A partida atual foi mantida.";
            feedbackHold_ = 5.f;
            return;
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
        const View camera = Snapshot::view(document, view);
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

        Snapshot::check(player, restored, camera);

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
        const auto loadModules = [&](Case& game) {
            // Antes da v4, ferimentos e mortes ficavam junto dos campos do caso.
            game.consequences_.load(format >= 4 ? document : document.at("caso"));
            if (format >= 4) {
                game.clinic_.load(document.at("clinica"));
                game.tutorial_.load(document.at("tutorial"));
                // O caderno grava fotos como PNG ao lado do arquivo de sessão.
                game.notebook_.load(document.at("caderno"), path.parent_path().string());
            } else {
                game.clinic_.load(Json::object());
                game.notebook_.reset();
            }
        };
        loadModules(next); // Ensaio: o que falta ou não se lê recusa o arquivo antes de a casa mudar.
        std::string notice = "Sessão carregada.";
        if (id == occurrenceId_ && next.received_ == 0) next.received_ = received_;
        incident.rebuild(next.impacts,true,saved ? &*saved : nullptr);
        // Tudo o que podia recusar o arquivo já passou por ele.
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
        state.breached = std::ranges::any_of(impacts, [](const Impact& hit) { return hit.creature; });
        loadModules(*this);
        state.creatureFled = consequences_.escaped();
        if (spec_.venn()) consequences_.setPayee(Mara);
        state.difficulty = tutorial_.difficulty;
        Snapshot::adopt(document, player, restored, view, camera);
        player.become(who_);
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
