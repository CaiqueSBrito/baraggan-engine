#pragma once

#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <cstdint>
#include <bitset>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
enum class Gear : uint8_t {
    Flashlight, Camera, Sensor, Recorder, ContactMic, Ultraviolet, Thermal, SampleKit, Shotgun, Hammer, Trap, Person, Count
};
std::optional<Gear> gearNamed(std::string_view id); // Pelos ids de gear.inc.
// Item que se leva, guarda ou põe na cena.
struct ItemDef {
    std::string id, name;
    std::string model; // Aparelho do elenco que o mostra na mão e na cena; vazio: não aparece.
    int limit = 99;    // Quantos cabem na mão.
    bool visible = true; // Falso: posto na cena, ninguém o vê, e ele não precisa de modelo.
};
// Os de gear.inc mais a seção `items` da planta, já validada. O mesmo id troca o nome, o modelo e o limite.
std::vector<ItemDef> itemsOf(const nlohmann::json& items);
using GearSet = std::bitset<size_t(Gear::Count)>;

// Quem se joga. Os valores daqui são os do personagem de sempre; a cena descreve os outros em `players`.
struct Playable {
    static inline std::string usual; // Id do personagem de sempre; preenchido ao abrir o elenco.
    std::string id, name;
    std::string model;       // Vazio: o corpo jogável do pacote de elenco.
    bool firstPerson = false;
    float eye = 1.78f;       // Olhos em pé, do piso, em metros.
    float stoop = .70f;      // Quanto os olhos descem ao agachar.
    float walk = 1.55f, run = 3.75f, sneak = .82f; // Metros por segundo.
    float sway = 1;          // Balanço da câmera ao andar, de 0 a 1.
    GearSet carries = GearSet{}.set();
    GearSet starts = GearSet{}.set(size_t(Gear::SampleKit)); // Já na mão ao começar.
    bool plays = false;      // O escolhido da cena.
    bool can(Gear gear) const { return carries[size_t(gear)]; }
};
// Personagem de sempre: o de `elenco.vig`, posto por setUsualPlayable ao abrir o elenco.
const Playable& usualPlayable();
void setUsualPlayable(Playable who);
std::vector<Playable> playablesOf(const nlohmann::json& players); // A seção `players` da planta, já validada.
// Quem joga: o de `id`; com `id` vazio, o escolhido da cena; sem ele, o de sempre. Nulo se o id não existe.
std::optional<Playable> playableFrom(const std::vector<Playable>& players, std::string_view id = {});
} // namespace venn
