// Domínios de nós, para o catálogo do C++. O Python lê todos os nodes/*.inc.
// Incluído várias vezes: cada uso define as macros à sua maneira. O domínio sem arquivo não existe.
#include "nodes/energia.inc"
#include "nodes/veiculo.inc"
#include "nodes/nucleo.inc"
#include "nodes/tela.inc"
#if __has_include("nodes/casa.inc")
#include "nodes/casa.inc"
#endif
#if __has_include("nodes/itens.inc")
#include "nodes/itens.inc"
#endif
#if __has_include("nodes/som.inc")
#include "nodes/som.inc"
#endif
#if __has_include("nodes/pessoas.inc")
#include "nodes/pessoas.inc"
#endif
#if __has_include("nodes/inteligencia.inc")
#include "nodes/inteligencia.inc"
#endif
#if __has_include("nodes/criaturas.inc")
#include "nodes/criaturas.inc"
#endif
#if __has_include("nodes/caso.inc")
#include "nodes/caso.inc"
#endif
