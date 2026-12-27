#pragma once
#include <nlohmann/json.hpp>
#include <string>
namespace venn {
class Actors;
// Itens do jogo no inspetor. Trabalha numa cópia de `studio.items` (id -> campos) e devolve se mudou e se o gesto
// acabou; o Editor grava no rascunho e refaz o Studio.
class ItemsPanel {
public:
// Lista os itens do projeto; o escolhido abre Identificador, Nome, Aparência e Cabem na mão.
bool draw(nlohmann::json& items, const Actors* actors, bool& ended);
private:
std::string chosen; // Item aberto nos campos; vazio sem itens.
};
} // namespace venn
