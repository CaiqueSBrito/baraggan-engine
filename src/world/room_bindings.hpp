#pragma once

#include "room_geometry.hpp"
#include "../gameplay/target.hpp"
#include <nlohmann/json_fwd.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace venn {
// Uma entidade da planta como os blueprints a veem durante a partida.
struct Thing {
    std::string id, name;     // `name`: como aparece para o jogador.
    Target::Kind kind{};      // Npc, Door, Light, Object ou Rule.
    glm::vec3 at{};           // Ponto na planta; no piso para gente e porta.
    float yaw{}, scale = 1;   // `yaw` em graus, como na planta.
    int body = -1, bodies{};  // Colisores próprios em Room::bodies.
    std::optional<Body> box;  // Volume para a mira quando não há colisor; de um NPC, o do lugar na planta.
    std::string device;       // Tipo do aparelho; vazio se não é um.
    bool placed{};            // Peça da Biblioteca.
    // Onde alguém deita ou senta neste móvel: o quadril e, em radianos, o rumo dos pés. Vazio: não é um assento.
    struct Rest { glm::vec3 at; float yaw; bool lying; };
    std::optional<Rest> rest;
};
struct RoomBindings {
    // `object` é o ID de quem tem o blueprint: a instância dele muda de uma máquina para outra.
    struct Trigger {
        Body volume;
        int body;
        std::string object;
        std::optional<glm::vec3> grip;
        bool lightSwitch = false;
    };
    std::vector<Trigger> triggers;
    std::vector<Thing> things; // As entidades da planta, em ordem de ID.
    const Thing* thing(std::string_view id) const; // Nulo: não há nenhuma com este ID.
    uint32_t revision{}; // Outro a cada Studio::update, que refaz `triggers` e `things`.
    // Pontos de pega dos objetos que os definem, no mundo; a mão vai até eles.
    std::map<std::string, glm::vec3, std::less<>> grips;
    // Grafos e vínculos desta casa; nulo quando nenhum objeto tem blueprint.
    std::shared_ptr<const nlohmann::json> blueprints;
};
} // namespace venn
