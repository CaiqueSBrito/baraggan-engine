#pragma once

#include "../gameplay/target.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace venn {

class NodeCall;
struct Power;
struct VehicleControl;
struct Screen;
struct Domain; // domain.hpp
struct Session; // nodes/caso.hpp
class Weather;
// Um por domínio de nós. A interface é de quem faz o domínio, em nodes/<domínio>.hpp.
struct House;
struct Items;
struct Sounds;
struct People;
struct Beasts;
struct Story;

enum class ActionId : std::uint16_t {};
// Ações do jogador, pelos IDs que a autoria usa.
struct Actions {
    virtual ~Actions() = default;
    virtual std::optional<ActionId> find(std::string_view id) const = 0;
    virtual bool held(ActionId) const = 0;
    // A ação como a tela a escreve, com a tecla na frente: "N Caderno". Vazio: não há texto para ela.
    virtual std::string_view label(std::string_view) const { return {}; }
    // Só a tecla, como uma dica a escreve entre colchetes: "N". Vazio: a ação não existe.
    virtual std::string key(std::string_view) const { return {}; }
    // Tudo o que o jogador pode pedir nesta partida, uma linha por assunto.
    virtual std::string guide() const { return {}; }
};

struct Clock {
    virtual ~Clock() = default;
    virtual double now() const = 0; // Segundos do jogo desde o começo da partida; o jogo os guarda no save.
    // Segundos desde a meia-noite quando `now()` era zero; a hora do dia é a soma dos dois. Quem acerta a hora durante a
    // partida muda este, e nunca `now()`: assim nenhuma espera nem prazo vence por isso.
    virtual double start() const = 0;
    // Segundos jogados, sem a marcha do relógio quando ela é de uma ocorrência: datam as fitas e os quadros das câmeras.
    virtual double played() const { return now(); }
    virtual double step() const = 0; // Segundos do relógio que passaram neste quadro, com os que uma regra pulou.
    virtual double pace() const { return 1; } // Quantas vezes corre mais que o normal agora, como numa vigília.
};

// Valor que corre num fio. O texto aponta para um lugar que vale até o fim da chamada.
struct Value {
    double number{};
    std::string_view text;
    bool boolean{};
    Target target;
};

using EventId = std::uint16_t;
// Evento do catálogo pelo ID do nó; falha se não existe. Guarde o resultado: a busca percorre o catálogo.
EventId eventNamed(std::string_view node);

// O corpo do jogador, e o que os ferimentos e o cansaço fazem com as mãos dele.
struct Health {
    struct State { float life, breath; int bleeding, wounds; bool tending; }; // Vida de 0 a 100 e fôlego de 0 a 1.
    virtual ~Health() = default;
    virtual State state() const = 0;
    virtual float aimShake(bool aiming) const = 0; // Quanto a mira balança além do normal.
    virtual float reloadDivisor() const = 0;       // Quantas vezes a recarga demora mais.
    // Quantos há do material de socorro com este ID, para ler e mudar; nulo: não é um. São os itens que o jogador tem na mão.
    virtual int* supply(std::string_view item) = 0;
    const int* supply(std::string_view item) const { return const_cast<Health*>(this)->supply(item); }
};

// Um fato para os grafos: `out` na ordem das saídas de valor do evento.
struct Signal {
    EventId event{};
    std::array<Value, 5> out;
    std::string_view filter; // Comparado com o primeiro pino de texto do evento, fora `grupo`.
    Target about;            // Conferido com o pino `grupo` do evento.
};

// Fatos deste quadro, na ordem em que aconteceram. Copia os textos; não aloca depois de criada.
class SignalQueue {
public:
    static constexpr std::size_t kPlaces = 256, kText = 65536;

    SignalQueue();
    SignalQueue(const SignalQueue&) = delete; // Os fatos apontam para o texto daqui.
    SignalQueue& operator=(const SignalQueue&) = delete;
    // Falso: não coube, e a máquina para a primeira regra que ouve o evento.
    bool push(const Signal&);
    bool fits(const Signal&) const;
    bool pending() const noexcept { return read_ < places_.size() || lost_.has_value(); } // Não consome sinal.
    const Signal* next(); // O próximo por entregar; vale até `clear`.
    std::optional<EventId> takeLost();
    // Soma `d` aos pontos de quem ainda não foi entregue; os fatos já entregues e a ordem ficam como estão.
    void translate(glm::vec3 d) {
        for (std::size_t i = read_; i < places_.size(); ++i) {
            Signal& signal = places_[i];
            if (signal.about.kind == Target::Kind::Point) signal.about.point += d;
            for (Value& value : signal.out)
                if (value.target.kind == Target::Kind::Point) value.target.point += d;
        }
    }
    void clear(); // Quem troca de partida também chama: o que sobrou é da anterior.

private:
    std::vector<Signal> places_;
    std::vector<char> text_;
    std::size_t read_{};
    std::optional<EventId> lost_;
};

// Sistemas que a cena oferece aos nós. Ponteiro nulo = este jogo não tem o sistema.
struct Systems {
    Power* power{};
    VehicleControl* vehicle{};
    Screen* screen{};
    Targets* targets{};
    // A partida com barreira de simulação recebe o pedido; bancadas síncronas usam Targets::move.
    std::function<void(NodeCall&, const Target&, std::string_view)> teleport;
    Actions* actions{};
    Clock* clock{};
    House* house{};
    Items* items{};
    Sounds* sounds{};
    People* people{};
    Health* health{};
    Beasts* beasts{};
    Story* story{};
    Session* session{};
    const Weather* weather{}; // Leitura da simulação mundial da cena; nula na prévia ou sem Weather.
    std::vector<Domain*> domains; // Os que têm estado no save, na ordem em que a cena os abriu.
    SignalQueue signals;
    bool published = true; // Só a partida visível escreve nas poses e restaura a sala ao sair.
};

} // namespace venn
