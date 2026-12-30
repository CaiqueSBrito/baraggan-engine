// Troca de malha por tamanho e distância (lod.hpp). Compilado e conferido por test_lod.py.
#include "../../src/actors/lod.hpp"
#include <cstdio>

using namespace venn;

int main() {
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) { std::puts(what); ++failures; }
    };
    const auto fine = [](float distance, float span, bool coarse) {
        return keepsFine(distance * distance, creatureSimplifies(span), coarse);
    };
    check(fine(10.f, 3.f, true), "corpo comprido perto perdeu detalhe");
    check(!fine(10.f, .5f, true), "bicho pequeno longe ficou com a malha de perto");
    check(fine(4.f, .2f, true), "de perto, o menor bicho tem de ter a malha inteira");
    // Na faixa da folga, fica como estava.
    check(fine(8.2f, 2.f, false), "trocou para a simples dentro da folga");
    check(!fine(7.8f, 2.f, true), "trocou para a de perto dentro da folga");
    check(!fine(8.5f, 2.f, false), "não trocou para a simples além da folga");
    check(fine(7.5f, 2.f, true), "não voltou à de perto aquém da folga");
    return failures != 0;
}
