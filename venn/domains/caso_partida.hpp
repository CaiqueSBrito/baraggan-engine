#pragma once

#include "../nodes/caso.hpp"
#include "../notebook.hpp"

#include <nlohmann/json.hpp>

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace venn {

class Exploration;

// O estado que os blueprints de caso.inc leem e mudam, sem a tela: registros, conversa, objetivo, lições, relatório,
// resultado, recibos e a espera pelo relógio.
class StoryState final : public Story {
public:
    struct Record { std::string kind, id, text; };
    struct Topic { std::string id, title, text, category; }; // `id`: como os nós o chamam.
    struct Lesson { std::string id, text, action; };
    struct Line { std::string title, text; };
    struct Question { std::string title; std::vector<std::string> options; Ticket ticket; };

    StoryState(Systems& systems, Exploration& player);

    void hurry(double times, std::optional<double> until, const std::optional<Ticket>& ticket) override;
    void steer(double times, std::optional<double> until) override;
    void arrive() override;
    double times() const override { return times_; }
    std::optional<double> until() const override { return until_; }
    void skip(double seconds) override;
    void sky(std::string_view name) override;
    bool record(std::string_view kind, std::string_view id, std::string_view text) override;
    bool recorded(std::string_view id) const override;
    int records(std::string_view kind) const override;
    void album(Photo photo) override {
        notebook_.addPhoto(std::move(photo));
        notebook_.takeNotice(); // Quem avisa é o blueprint.
    }
    std::string talk(const Target& npc) override;
    std::string release(const Target& npc, std::string_view topic, bool free) override;
    bool speaking(const Target& npc) const override;
    void ask(std::string_view title, std::span<const std::string_view> options, const Ticket& ticket) override;
    void objective(std::string_view text, std::string_view action) override;
    void lesson(std::string_view id, std::string_view text, std::string_view action) override;
    void learned(std::string_view id) override;
    void report(std::string_view title, std::string_view text) override;
    std::string_view page() const override { return page_; }
    void turn(std::string_view page) override;
    Notebook& notebook() override { return notebook_; }
    const Notebook& notebook() const { return notebook_; }
    void dress(Dossier& dossier) override { dossier_ = &dossier; }
    int difficulty() const override { return difficulty_.value_or(1); }
    void difficulty(int level) override { difficulty_ = level; }
    void finish(std::string_view result, std::string_view reason) override;
    std::string_view result() const override { return result_; }
    Receipt receive(std::string_view receipt, double value) override;
    bool resuming() const override { return resuming_; }
    void store(const Ticket& ticket, bool saving) override;

    // Depois dos blueprints deste quadro. Pode rodar nós, que chamam as funções acima.
    void advance();
    void save(nlohmann::json& out) const;
    void check(const nlohmann::json& in) const; // std::invalid_argument
    void load(const nlohmann::json& in);

    // Para a tela.
    static constexpr std::string_view pages[]{"caderno", "guia", "relatorio"};
    Dossier* dossier() const { return dossier_; } // Nulo: as folhas são as da partida.
    const std::vector<Record>& notes() const { return records_; }
    const std::string& objective() const { return objective_; }
    const std::string& objectiveAction() const { return objectiveAction_; }
    const Lesson* lesson() const; // A que se mostra agora.
    const std::vector<Line>& report() const { return report_; }
    const std::string& reason() const { return reason_; }
    double received() const override;
    bool chosenDifficulty() const { return difficulty_.has_value(); }
    const std::string& talking() const { return talking_; } // NPC da conversa aberta; vazio: nenhuma.
    void hangUp() { talking_.clear(); }
    std::vector<Topic> topics() const; // Os liberados do NPC da conversa.
    bool heard(std::string_view topic) const;
    bool answering() const { return started_; } // O NPC da conversa ainda responde.
    void choose(const Topic& topic);
    const Question* question() const { return questions_.empty() ? nullptr : &questions_.front(); }
    void answer(int option); // Zero fecha sem escolher.

private:
    using Topics = std::map<std::string, std::set<std::string, std::less<>>, std::less<>>;
    struct Answer { Ticket ticket; std::size_t exit; double option; };

    std::vector<Topic> allTopics(std::string_view npc) const;
    void emit(std::string_view event, bool said);
    void clear();
    void pace(double times, std::optional<double> until);

    Systems& systems_;
    Exploration& player_;
    std::string id_; // Desta partida: o recibo só entra no arquivo dela.
    std::vector<Record> records_;
    Topics hidden_, heard_;
    std::string talking_;
    std::string speaker_, topic_, speech_; // O último assunto escolhido, até o fim da fala.
    bool started_ = false;
    std::string objective_, objectiveAction_;
    std::vector<Lesson> lessons_;
    std::set<std::string, std::less<>> learned_;
    std::vector<Line> report_;
    std::optional<int> difficulty_;
    std::string result_, reason_;
    std::map<std::string, double, std::less<>> receipts_;

    Notebook notebook_;
    std::string_view page_;
    Dossier* dossier_ = nullptr;

    // Fora do save: o nó que esperava roda outra vez e as refaz.
    double times_ = 1, arrival_ = Session::never;
    std::optional<double> until_;
    std::optional<Ticket> running_;
    std::vector<Question> questions_;
    std::vector<Answer> answers_, delivering_;
    bool resuming_ = false;
};

}  // namespace venn
