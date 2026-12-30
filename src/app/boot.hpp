#pragma once

#include "../platform/ipc_socket.hpp"
#include <memory>
#include <string>

struct SDL_Window;

namespace venn {
struct GPU;
std::shared_ptr<GPU> openGPU(SDL_Window* window, bool validation);
// Mostra o andamento do preparo que o processo de autoria faz, com cancelar e tentar de novo, até a cena poder abrir.
// Só lê as linhas da abertura no canal não bloqueante. Devolve a janela sem swapchain nem ImGui,
// mas a superfície e o dispositivo seguem para a cena. Pacote vazio indica fechamento.
std::string awaitScene(SDL_Window* window, const ipc::Socket& channel, GPU& gpu);
}
