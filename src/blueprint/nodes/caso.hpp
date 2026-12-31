#pragma once

#include "node.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {

struct Dossier;
class Notebook;
struct Photo;

// O que só o laço do jogo faz por uma partida. A cena implementa e liga em Systems::session.
struct Session {
    static constexpr double never = std::numeric_limits<double>::infinity();

    virtual ~Session() = default;
    // Multiplica a marcha do relógio e a devolve ao normal em `until`, pela conta de Clock::now, sem passar dele.
    virtual void hurry(double times, double until) = 0;
    virtual void skip(double seconds) = 0;
    virtual void sky(int index) = 0; // Na ordem de `skies`.
    // startSecond e endSecond: segundos de 0 a 86399; inside vale em [startSecond, endSecond).
    // Se startSecond > endSecond, atravessa a meia-noite; iguais significam sempre fora.
    // inside e outside: 0 seco, 1 chuva, 2 tempestade, 3 natural.
    // true: a sessão administra a regra recorrente; false: o nó aplica o preset vigente como prévia, sem simular.
    virtual bool dailySky(int, int, int, int) { return false; }
    // Grava ou carrega no fim deste quadro e responde ao bilhete; ver partida.salvar e partida.carregar.
    virtual void store(const Ticket& ticket, bool saving) = 0;
    virtual std::filesystem::path file() const = 0; // Vazio: esta partida não se grava.
    // Põe o recibo já no arquivo, se ele é da partida `id`. Falso: não deu para gravar.
    virtual bool pay(std::string_view id, std::string_view receipt, double value) = 0;
    virtual double fact(std::string_view name) const = 0; // Ver partida.dado.
};

// Caderno, conversa, painéis, lições, relógio e resultado da partida. A cena implementa e liga em Systems::story.
struct Story {
    enum class Receipt { Paid, Repeated, Refused };
    struct Topic {
        std::string id, title, text, category, grants;
        nlohmann::json when;
    };
    struct FoundTopic {
        std::string npcId;
        Topic topic;
    };

    virtual ~Story() = default;

    // O bilhete anterior sai por `parou`. `until`: segundos desde a meia-noite.
    virtual void hurry(double times, std::optional<double> until, const std::optional<Ticket>& ticket) = 0;
    // Troca a marcha e a hora de parar de quem já corre; sem `until`, vale a mesma. Parado, não faz nada.
    virtual void steer(double times, std::optional<double> until) = 0;
    virtual void arrive() = 0; // Quem conta o tempo chegou a `until`.
    virtual double times() const = 0; // Uma vez: a marcha normal.
    virtual std::optional<double> until() const = 0;
    bool hurrying() const { return times() != 1 || until(); }
    virtual void skip(double seconds) = 0;
    virtual void sky(std::string_view name) = 0;

    virtual bool record(std::string_view kind, std::string_view id, std::string_view text) = 0; // Falso: já estava.
    virtual bool recorded(std::string_view id) const = 0;
    virtual int records(std::string_view kind) const = 0;
    virtual void album(Photo photo) = 0;

    // Vazias: fizeram. Senão, a causa.
    virtual std::string talk(const Target& npc, bool sectioned = false, bool autoSpeak = false) = 0;
    virtual std::string release(const Target& npc, std::string_view topic, bool free, bool ifPresent) = 0;
    virtual bool speaking(const Target& npc) const = 0;
    virtual const std::string& talking() const = 0;
    virtual void hangUp() = 0;
    virtual std::string_view talkSection() const = 0;
    virtual std::vector<Topic> sectionTopics() const = 0;
    virtual std::string_view talkAnswer() const = 0;
    virtual int talkFocus() const = 0;
    virtual std::optional<FoundTopic> findTopic(std::string_view id) const = 0;
    virtual bool speak(std::string_view npcId, std::string_view lineId, std::string_view title,
                       std::string_view text, float seconds) = 0;

    virtual void ask(std::string_view title, std::span<const std::string_view> options, const Ticket& ticket) = 0;
    virtual void objective(std::string_view text, std::string_view action) = 0;
    virtual std::string_view objective() const = 0;
    virtual std::string_view objectiveAction() const = 0;
    virtual void lesson(std::string_view id, std::string_view text, std::string_view action) = 0;
    virtual void learned(std::string_view id) = 0;
    virtual void report(std::string_view title, std::string_view text) = 0;

    // As folhas: caderno, guia e relatorio. Uma de cada vez; vazio: nenhuma aberta.
    virtual std::string_view page() const = 0;
    virtual void turn(std::string_view page) = 0;
    virtual Notebook& notebook() = 0;
    virtual void dress(Dossier& dossier) = 0; // Daqui em diante, ele escreve as folhas.

    virtual int difficulty() const = 0;
    virtual void difficulty(int level) = 0;
    virtual void finish(std::string_view result, std::string_view reason) = 0;
    virtual std::string_view result() const = 0; // Vazio: a partida segue sem resultado.
    virtual Receipt receive(std::string_view receipt, double value) = 0;
    virtual double received() const = 0; // A soma dos recibos.

    // A partida acabou de ser carregada, e os nós que esperavam rodam outra vez.
    virtual bool resuming() const = 0;
    virtual void store(const Ticket& ticket, bool saving) = 0;

    struct InterviewSpeech { std::string_view line; std::uint64_t serial; };
    virtual std::optional<InterviewSpeech> interviewSpeech(std::string_view npcId, std::string_view topicId) const = 0;
    virtual bool interviewActive(std::uint64_t serial) const = 0;
    virtual void interviewStarted(std::uint64_t serial, std::string_view text) = 0;
    virtual void interviewEnded(std::uint64_t serial, bool natural) = 0;
    virtual bool speakInterview(std::string_view npcId, std::string_view lineId, std::string_view text,
                                float seconds, std::uint64_t serial) = 0;
};

std::span<const NodeEntry> storyNodes();

}  // namespace venn
