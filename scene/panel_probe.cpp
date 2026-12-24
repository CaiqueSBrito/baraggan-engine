// Banco de prova do painel de criaturas, sem janela: abre uma ficha, aciona controles pelo identificador e
// devolve o que o painel fez. Compilado e conferido por test_panel.py.
#include "../venn/renderer.hpp"
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <iostream>
#include <string>
// O roteiro muda a ficha entre dois quadros, como faz um comando do histórico.
#define private public
#include "../venn/creature_panel.hpp"
#include "../venn/creature_lab.hpp"
#undef private

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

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
