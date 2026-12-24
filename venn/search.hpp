#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace venn::search {
// Minúsculas e sem acento, na forma composta ou decomposta do UTF-8.
std::string fold(std::string_view text);
// `text` contém todas as palavras de `query`; só `query` já vem dobrada.
bool matches(std::string_view text, std::string_view query);

struct Entry {
    std::string id, label, detail, note; // À vista: nome, complemento apagado e, à direita, tipo ou atalho.
    std::string extra;                   // Só para a busca.
    std::string why;                     // Motivo de não poder ser escolhido; vazio quando pode.
    bool listed = true;                  // Aparece antes de haver texto.
};

// Campo com lista para usar dentro de um popup aberto: setas, PageUp, PageDown, Enter ou clique
// escolhem; Esc fecha. A lista só é refeita quando o texto muda.
class Box {
public:
    void open(std::vector<Entry> items);
    // Entrada escolhida neste quadro, válida até o próximo `open`; o popup já foi fechado.
    const Entry* draw(const char* hint);

private:
    struct Key { std::string name, all; };
    std::vector<Entry> entries;
    std::vector<Key> keys;
    std::vector<int> found;
    std::string words;
    char query[128]{};
    int cursor = 0;
    bool reveal = false, focus = false;
    void filter();
};
} // namespace venn::search
