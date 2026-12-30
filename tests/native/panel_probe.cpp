// Banco de prova do painel de criaturas, sem janela: abre uma ficha, aciona controles pelo identificador e
// devolve o que o painel fez. Compilado e conferido por test_panel.py.
#include "../../src/audio/audio.hpp"
#include "../../src/render/renderer.hpp"
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <iostream>
#include <string>
// O roteiro muda a ficha entre dois quadros, como faz um comando do histórico.
#define private public
#include "../../src/editor/creature_panel.hpp"
#include "../../src/editor/creature_lab.hpp"
#undef private

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

// No lugar de audio.cpp: conta os dispositivos abertos e os passos pedidos.
namespace { int devices = 0, treads = 0; }
struct venn::Audio::State {};
venn::Audio::Audio() { ++devices; }
venn::Audio::~Audio() { --devices; }
void venn::Audio::update(glm::vec3, glm::vec3, float, bool) {}
void venn::Audio::setRoom(const Room&, const Acoustics&) {}
void venn::Audio::setPaused(bool) {}
void venn::Audio::tread(glm::vec3, glm::vec3, float, float) { ++treads; }

namespace {
using namespace venn;
using Json = nlohmann::json;

struct Desk {
    CreaturePanel panel;
    Workspace workspace;
    Json asked; // Último pedido feito por um botão.

    void frames(int count) {
        while (count--) {
            ImGui::NewFrame();
            workspace.arrange(ImGui::GetIO().DisplaySize,1);
            if (auto action = panel.draw(workspace); !action.is_null()) asked = std::move(action);
            ImGui::Render();
        }
    }
    void press(const char* window, const char* button, const std::string& item = {}) {
        auto id = ImHashStr(window);
        if (!item.empty()) id = ImHashStr(item.c_str(),0,id);
        ImGui::ActivateItemByID(ImHashStr(button,0,id));
        frames(3);
    }
};
} // namespace

int main() try {
    const Json script = Json::parse(std::cin);
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1920,1080};
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsAlpha8(&pixels,&width,&height);
    io.Fonts->SetTexID(1);

    Json out;
    {
        Desk desk;
        desk.workspace.space = Space::Creatures;
        desk.panel.receive({{"op","open"}},script.at("aberta"));
        desk.frames(2);
        desk.panel.go(7);
        desk.press("##criatura_ficha",script.at("publicar").get_ref<const std::string&>().c_str(),"/teste");
        out["pedido"] = desk.asked;
        desk.panel.release();
        desk.frames(2);
        out["solta"] = bool(desk.panel.lab);
        // Dispositivos: com o teste correndo, fora das Criaturas, de volta com ele parado, correndo e em outra etapa.
        auto& sounds = out["som"] = Json::array({devices});
        const auto note = [&] { desk.frames(2); sounds.push_back(devices); };
        desk.panel.update(false);
        sounds.push_back(devices);
        desk.panel.lab->playing = false;
        note();
        desk.panel.lab->playing = true;
        note();
        // Esta espécie é uma manifestação: não pisa. O passo de quem tem corpo chega uma vez só ao som.
        const CreatureEvent step{.kind = CreatureEvent::Kind::Noise,.amount = .1f,.up = {0,-1,0}};
        desk.panel.lab->report(step);
        desk.frames(2);
        out["passos"] = Json::array({treads});
        desk.panel.lab->treads_.push_back(step);
        desk.frames(2);
        out["passos"].push_back(treads);
        desk.panel.go(1);
        note();
        desk.panel.go(7);
        desk.panel.draft = script.at("quebrada");
        desk.frames(2);
        desk.press("##criatura_centro","Reiniciar");
        out["sala"] = bool(desk.panel.lab);
        out["motivo"] = desk.panel.unable;
    }
    ImGui::DestroyContext();
    std::cout << out.dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
