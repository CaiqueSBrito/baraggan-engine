#pragma once

#include <glm/vec3.hpp>
#include <memory>

namespace venn {
class Acoustics;
struct GameState;
struct Room;
struct View;

// Testa o segmento contra a geometria viva e as poses fornecidas pela vista.
bool lineOfSight(const Room&, const View&, const glm::vec3& from, const glm::vec3& to);

class Behavior {
public:
    // Os ruídos chegam aos ouvidos por `acoustics`, que deve acompanhar a mesma casa.
    Behavior(const Room&, const Acoustics& acoustics, GameState&);
    ~Behavior();
    // dt não escalado, em segundos; elapsed usa 20h30 como origem e escala 12x.
    // Um delta positivo de elapsed avança a simulação em passos de até .25 s;
    // dt serve de relógio antes disso e de passo local quando elapsed não muda.
    void advance(GameState&, const View&, float dt);
    // P03Damage (VennP03Combat.cs) / VennPlayer.Strike: dano corporal por golpe
    // (.29), acertos em asa esquerda/direita e nódulo exposto (letal imediato).
    // Grava o dano na criatura e atualiza nodeExposed; o Case aplica hurt/expelled
    // e consome hits/nodeExposed. Retorna true se a criatura morreu.
    bool shoot(GameState&, float bodyDamage = .29f, int leftWingHits = 0,
               int rightWingHits = 0, bool nodule = false);
    // O Room é emprestado. Reindexa edições de geometria sem reiniciar a ocorrência.
    void rebuild(const Room&);

private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace venn
