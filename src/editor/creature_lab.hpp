#pragma once
#include "../audio/acoustics.hpp"
#include "../actors/habitat.hpp"
#include "../render/renderer.hpp"
#include <nlohmann/json_fwd.hpp>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace venn {
class Audio;
const char* label(Agent agent);

// Sala de teste: um exemplar de uma ficha ainda em rascunho vive aqui pelo mesmo Habitat do jogo.
// O tempo anda em passos fixos: a mesma sequência de chamadas dá sempre o mesmo resultado.
class CreatureLab {
public:
    enum class Visit : uint8_t { Absent, Still, Walking };
    enum class Light : uint8_t { Off, On, Sun };
    static constexpr float step = 1/30.f;
    static constexpr float height = 2.8f, visitorHeight = 1.7f, visitorRadius = .25f;
    static constexpr float shout = .9f; // Ruído forte, que encobre os outros.
    static constexpr glm::vec2 low{-5,-3}, high{5,3};
    static constexpr glm::vec2 skyLow{-3.6f,-1.6f}, skyHigh{-.4f,1.6f}; // Claraboia por onde entra o sol.
    // Patamar num canto, a que só chega quem sobe pela parede ou voa.
    static constexpr glm::vec2 ledgeLow{-5,1.7f}, ledgeHigh{-3.6f,3};
    static constexpr float ledge = 1.6f;
    static constexpr glm::vec3 noon{.25f,1,.2f};                       // Direção do sol.
    static constexpr int visitor = 1; // Id de presença.

    struct Entry {
        enum class Kind : uint8_t { Decision, Event, Author } kind;
        double time;
        std::string text;
        int count = 1; // Vezes seguidas.
    };
    struct Morsel { int id; std::string food; glm::vec3 point; };
    struct Noticed { Percept percept; double time; };
    // O que só o estado gravado conta: quanto falta para cada mutação e para o estágio acabar.
    struct Inner { std::vector<float> mutations; float stageSeconds = 0, stageWound = 0; };

    explicit CreatureLab(const nlohmann::json& sheet); // Lança com o caminho do campo que impede simular.
    CreatureLab(const CreatureLab&) = delete;
    CreatureLab& operator=(const CreatureLab&) = delete;

    void restart(); // Outro exemplar, com todos os sentidos; o visitante, a luz e a porta ficam como estão.

    bool playing = true;
    // `elapsed` é o tempo real desde a última chamada; `budget`, os milissegundos que ela pode gastar.
    void update(float elapsed, double budget);
    void advance(); // Um passo.
    void skip(float seconds) { pending_ += int(seconds/step+.5f); }
    void stopSkipping() { pending_ = 0; }
    // Toca os passos desde a última chamada para quem está no lugar do visitante. `audio` serve a esta sala só.
    void sound(Audio& audio, bool muted);
    float pending() const { return float(pending_)*step; }

    void visit(Visit visit);
    bool moveVisitor(glm::vec3 feet); // Falso se não cabe ali.
    void light(Light light);
    void door(bool open);
    void noise(float loudness = shout) { noise(visitor_+glm::vec3(0,1,0),loudness); }
    void noise(glm::vec3 point, float loudness);
    void noiseAbove() { noise({(ledgeLow.x+ledgeHigh.x)*.5f,ledge+.1f,(ledgeLow.y+ledgeHigh.y)*.5f},shout); } // No patamar.
    void wound(int part, bool whole); // Fere um quarto da resistência ou tudo que resta dela.
    void graze(Agent agent);          // Ferimento leve, que não chega a tirar uma parte.
    bool endStage();                  // Falso se não há estágio ou nada o fere.
    void expose(Agent agent);         // Um segundo, ou um tiro.
    void feed(const std::string& food);
    void serve(const std::string& food); // Põe no chão, onde está o visitante.
    void mute(Sense sense, bool muted);
    void hostDies();

    // O que esta espécie usa.
    std::span<const Agent> agents() const { return agents_; }
    std::span<const std::string> foods() const { return foods_; }
    bool forages() const { return forages_; }
    bool climbs() const; // Sai do chão: parede, teto ou voo.

    const Species& species() const { return *species_; }
    const Creature& creature() const { return habitat_.creature(0); }
    const Room& room() const { return room_; }
    const Acoustics& acoustics() const { return acoustics_; }
    const View& view() const { return view_; }
    float brightness(glm::vec3 p) const { return ambient_.light(p); }
    float sunlight(glm::vec3 p) const { return ambient_.sun(p); }
    Visit visiting() const { return visit_; }
    Light lighting() const { return light_; }
    bool doorOpen() const { return open_; }
    bool muted(Sense sense) const { return muted_[size_t(sense)]; }
    glm::vec3 visitorFeet() const { return visitor_; }
    std::span<const Morsel> morsels() const { return morsels_; }
    double time() const { return double(steps_)*step; }
    const std::deque<Entry>& timeline() const { return timeline_; }
    const std::optional<Noticed>& noticed() const { return noticed_; }
    Inner inner() const;

private:
    // Lâmpadas como no jogo; o sol só entra pela claraboia, que não abre passagem.
    class Window final : public Ambient {
    public:
        Window(const Room& room, const View& view) : room(room), view(view), lamps(room,view) {}
        float light(glm::vec3 p) const override { return lamps.light(p); }
        float sun(glm::vec3 p) const override;
    private:
        const Room& room;
        const View& view;
        RoomLight lamps;
    };

    Habitat::Member member() const;
    void stroll();
    void note(Entry::Kind kind, std::string text);
    void report(const CreatureEvent& event);

    std::shared_ptr<const Species> species_;
    std::vector<Agent> agents_;
    std::vector<std::string> foods_;
    bool forages_ = false;

    Room room_;
    View view_;
    Acoustics acoustics_;
    Window ambient_;
    Navigator paths_; // Do visitante.
    Habitat habitat_;

    Visit visit_ = Visit::Still;
    Light light_ = Light::On;
    bool open_ = true;
    glm::vec3 visitor_{2.8f,0,1.4f};
    float heading_ = 0, pace_ = 0, wait_ = 0;
    size_t stop_ = 0;
    Route route_;
    std::vector<CreatureEvent> treads_; // À espera de sound().
    std::vector<Noise> noises_;
    std::vector<Morsel> morsels_;
    std::vector<Inhabitant> people_;
    int served_ = 0;

    int64_t steps_ = 0;
    int pending_ = 0;
    float debt_ = 0;
    std::array<bool,size_t(Sense::Count)> muted_{};
    std::deque<Entry> timeline_;
    Decision last_;
    std::optional<Noticed> noticed_;
};

// Prova de coerência: o mesmo roteiro com todos os sentidos e depois sem cada um. Quem perde um sentido só
// pode continuar agindo igual se outra fonte lhe trouxe o mesmo.
class CoherenceProof {
public:
    enum class Outcome : uint8_t { Changes, Same, Explained, Unheard, Count };
    struct Result {
        Sense sense;
        Outcome outcome;
        std::string detail;
    };

    explicit CoherenceProof(const nlohmann::json& sheet);
    ~CoherenceProof();
    // Trabalha até `budget` milissegundos; verdadeiro quando terminou. O fatiamento não muda o resultado.
    bool advance(double budget);
    float progress() const;
    std::span<const Result> results() const { return results_; }
    static float seconds(); // Duração do roteiro.

private:
    struct Trace;
    void begin();
    void finish();
    Result judge(Sense sense) const;

    std::unique_ptr<nlohmann::json> sheet_;
    std::vector<Sense> senses_;
    std::unique_ptr<CreatureLab> lab_;
    std::unique_ptr<Trace> whole_, trial_;
    std::vector<Result> results_;
    int step_ = 0, run_ = 0; // Corrida 0 tem todos os sentidos.
};

// Só o que se grava na ficha.
template<> struct Catalog<CoherenceProof::Outcome> { static constexpr std::array ids{"muda", "igual", "explicada", ""}; };
} // namespace venn
