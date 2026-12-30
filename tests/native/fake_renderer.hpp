#pragma once
// Desenho falso, para as sondas dos domínios: a casa é a da sala, cada pedido fica anotado e toda imagem pedida fica
// pronta no quadro seguinte, cinza.
#include "../../src/render/renderer.hpp"
#include "../../src/physics/rubble.hpp"

#include <nlohmann/json.hpp>
#include <utility>

namespace venn {
struct {
    Room* room{};
    nlohmann::json* drawn{};
    const Rubble* rubble{};
    std::size_t hidden = 0;
} canvas;
struct Renderer::State { std::size_t asked = 0; };
Renderer::Renderer(SDL_Window*, std::shared_ptr<GPU>, bool, EditMesh*, const char*, const Actors*,
                   const std::function<void()>&) : state(std::make_unique<State>()) {}
Renderer::~Renderer() = default;
Room& Renderer::world() { return *canvas.room; }
const Room& Renderer::room() const { return *canvas.room; }
void Renderer::dynamics(const Rubble* rubble) { canvas.rubble = rubble; }
void Renderer::fracture(const Breach& breach) { canvas.hidden = breach.hidden.size(); }
void Renderer::placeModel(std::string_view id, glm::vec3 at, float yaw, float scale) {
    canvas.drawn->push_back({id,{at.x,at.y,at.z},yaw,scale});
}
void Renderer::slideModel(std::string_view id, glm::vec3 at, float yaw, float scale) { placeModel(id,at,yaw,scale); }
bool Renderer::requestFeed(const View&, std::uint32_t width, std::uint32_t height, float) {
    if (state->asked) return false;
    state->asked = std::size_t(width)*height*4;
    return true;
}
std::vector<std::uint8_t> Renderer::takeFeed() { return std::vector<std::uint8_t>(std::exchange(state->asked,0),128); }
std::uint64_t Renderer::uploadFeedTexture(std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*) { return 1; }
float Renderer::baseFov() const { return 60; }
} // namespace venn
