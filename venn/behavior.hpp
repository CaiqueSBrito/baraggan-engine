#pragma once
#include "creature.hpp"
#include <glm/vec3.hpp>
#include <memory>
#include <span>

namespace venn {
class Acoustics;
struct GameState;
struct Room;
struct Species;
struct View;

// Boca de cima do cano do caso: no piso do quarto, ao lado da cama.
inline constexpr glm::vec3 pipeTop{6.12f,3,11.32f};

class Behavior {
public:
    // Os ruídos chegam aos ouvidos por `acoustics`, que deve acompanhar a mesma casa. `species` é a ficha
    // da criatura do caso: fica emprestada e precisa das partes que ele fere pelo nome.
    Behavior(const Room&, const Species& species, const Acoustics& acoustics, GameState&);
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
    // Portas trancadas da casa; os moradores não as abrem. Repassa ao navegador.
    void bar(std::span<const uint8_t> bolted);
    // Pose que a criatura mostra agora, só lida do estado: nada muda no save, no tempo nem no dano.
    Species::Clip pose(const GameState&) const;

private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace venn
