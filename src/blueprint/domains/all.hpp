#pragma once

#include "../domain.hpp"
#include "../../actors/habitat.hpp"
#include "../../world/region.hpp"
#include "veiculo.hpp"
#if __has_include("inteligencia.hpp")
#include "inteligencia.hpp"
#endif
#include <span>
#include <string_view>

#include <filesystem>
#include <initializer_list>
#include <memory>

namespace venn {

struct Systems;
struct View;
class Exploration;
class SceneTargets;
class Actors;
class Renderer;
class Acoustics;
class Audio;
class DustEffects;

// A partida que os sistemas da cena servem. O jogador já está no lugar dele, e tudo aqui dura mais que os sistemas:
// guarde as referências, e não a `SceneStage`. Perder o foco, recomeçar e carregar calam o som, e `Audio::setLoop` devolve
// falso para um laço que acabou: quem o quer de volta o refaz em `advance`.
struct SceneStage {
    Systems& systems;
    Exploration& player;
    Renderer& renderer;
    Acoustics& acoustics;
    Audio& audio;
    View& view;
    DustEffects& dust;
    const std::filesystem::path& package; // O casa.vig aberto; a estrutura das paredes está ao lado.
    SceneTargets& targets; // Os mesmos de `systems.targets`, para quem põe gente ou coisa na cena com `add`.
    Actors* actors;        // Nulo: o jogo abriu sem elenco.
    const std::vector<Habitat::Member>* creatures = nullptr; // Nulo: vale a lista da cena livre.
    struct VehicleControl* driving = nullptr;
    std::span<const WorldRegion> regions{};
    std::string_view occurrenceId{}; // ID autoral da ocorrência, não do arquivo nem da partida; copie-o para guardá-lo.
};
// Cria o sistema de um domínio e liga o ponteiro dele em Systems. Nunca devolve nulo. O jogo põe o sistema em
// Systems::domains, avança-o depois dos blueprints e zera o ponteiro ao fechar; numa ocorrência, é ela quem o avança,
// depois das teclas do quadro.
// Quando um sistema fecha, o jogador ainda existe, mas o editor já pode ter refeito a casa.
using OpenDomain = std::unique_ptr<Domain> (*)(const SceneStage&);

} // namespace venn

// Um arquivo por domínio, que declara a função de abertura. O domínio sem arquivo não existe.
#if __has_include("casa.hpp")
#include "casa.hpp"
#endif
#if __has_include("itens.hpp")
#include "itens.hpp"
#endif
#if __has_include("som.hpp")
#include "som.hpp"
#endif
#if __has_include("pessoas.hpp")
#include "pessoas.hpp"
#endif
#if __has_include("criaturas.hpp")
#include "criaturas.hpp"
#endif
#if __has_include("caso.hpp")
#include "caso.hpp"
#endif

namespace venn {

// Na ordem em que abrem e avançam; fecham na contrária.
inline constexpr std::initializer_list<OpenDomain> domainOpeners = {
    openVehicle,
#if __has_include("casa.hpp")
    openHouse,
#endif
#if __has_include("itens.hpp")
    openItems,
#endif
#if __has_include("som.hpp")
    openSounds,
#endif
#if __has_include("inteligencia.hpp")
    openIntelligence,
#endif
#if __has_include("pessoas.hpp")
    openPeople,
#endif
#if __has_include("criaturas.hpp")
    openBeasts,
#endif
#if __has_include("caso.hpp")
    openStory,
#endif
};

// Os que uma ocorrência abre. Os outros assuntos ainda são de `Case`; o domínio entra aqui quando o ramo dele sai de lá.
inline constexpr std::initializer_list<OpenDomain> occurrenceOpeners = {
    openVehicle,
#if __has_include("casa.hpp")
    openHouse,
#endif
#if __has_include("itens.hpp")
    openItems,
#endif
#if __has_include("som.hpp")
    openSounds,
#endif
#if __has_include("inteligencia.hpp")
    openIntelligence,
#endif
#if __has_include("pessoas.hpp")
    openPeople,
#endif
#if __has_include("criaturas.hpp")
    openBeasts,
#endif
#if __has_include("caso.hpp")
    openStory,
#endif
};

} // namespace venn
