// O estado de animação dos NPCs de uma partida. Fica fora de exploration.cpp porque só o jogo liga a máquina:
// quem usa a exploração sem ela não precisa dos módulos de animação.
#include "exploration.hpp"

#include <iostream>

namespace venn {

void Exploration::animate(const std::filesystem::path& folder, float dt) {
    const bool fresh = !animated || animated->first != folder;
    if (fresh || animated->second != room.revision) {
        animated.emplace(folder, room.revision);
        if (fresh) {
            controllers = {};
            bank.reset();
            try {
                bank = animation::loadBank(folder);
            } catch (const std::runtime_error& error) {
                std::cerr << error.what() << '\n';
            }
        }
        if (bank)
            for (const auto& npc : room.npcs) {
                animation::Bank::Use use;
                try {
                    use = bank->use(npc.id, npc.modelId);
                } catch (const std::runtime_error& error) {
                    std::cerr << error.what() << '\n';
                }
                const auto* now = controllers.find(npc.id);
                if (!use.definition) controllers.unbind(npc.id);
                else if (!now || now->definition() != use.definition) controllers.bind(npc.id, use.definition);
            }
    }
    controllers.step(dt);
}

} // namespace venn
