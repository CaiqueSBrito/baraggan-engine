#pragma once

namespace venn {

struct Power;
struct Screen;

// Sistemas que a cena oferece aos nós. Ponteiro nulo = este jogo não tem o sistema.
struct Systems {
    Power* power{};
    Screen* screen{};
};

} // namespace venn
