#pragma once

#include "animation_panel.hpp"
#include "intelligence_panel.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <string>
#include <vector>

struct ImDrawList;
struct ImVec2;

namespace venn {
class CastPanel;
// Miniatura de um modelo: triângulos com cor, como scene/library.py os entrega.
const nlohmann::json* modelThumbnail(const nlohmann::json& model); // A de uma entrada do catálogo; nula se faltar.
void drawThumbnail(ImDrawList& draw, ImVec2 origin, float size, const nlohmann::json* tiles); // Sem `tiles`, só o fundo.
// Itens que o autor põe na cena. Só mostra e devolve ações; quem altera a cena é o editor.
struct LibraryPanel {
    // Dados do editor emprestados por um quadro. `blocked` diz por que nada pode ser inserido agora e
    // `homeless`, por que nenhuma criatura pode; `species` é a lista de espécies, nula antes de lida.
    struct Contents {
        const nlohmann::json &catalog, &draft, &layers, &clips, &ready;
        const char* blocked = nullptr;
        const nlohmann::json* species = nullptr;
        const char* homeless = nullptr;
        CastPanel* cast = nullptr;
    };
    // `op`: place, instantiate, create_sound, material, blueprint, ready (blueprint pronto), inspect, pick (escolher arquivo),
    // species (abrir a espécie) ou new_species.
    nlohmann::json draw(const Contents& contents);
    // Detalhes do modelo ou prefab escolhido por último; falso se não houver.
    bool inspector(const Contents& contents, nlohmann::json& action);
    void inspect(); // O item escolhido na categoria aberta passa ao inspetor.
    void release() { shown.clear(); intelligence.reset(); }
    void show(const std::string& name, bool prefab);
    void offer(std::string path, const Contents& contents); // Arquivo escolhido: abre a janela de importar.
    nlohmann::json importForm(const Contents& contents);
    void vehicleReply(const std::string& op, nlohmann::json result);
    nlohmann::json inspectVehicle(std::string path) const;
    std::string vehicleNote;
    AnimationPanel animations;
    IntelligencePanel intelligence;

private:
    enum Category { Models, Prefabs, Materials, Sounds, Blueprints, Ready, Species, Characters, Vehicles, Animations, Intelligence, Categories };
    nlohmann::json vehicleData;
    std::string vehicleFile;
    nlohmann::json vehiclePanel();
    struct Tab { std::string query, selected; };
    std::array<Tab,Categories> tabs;
    int open = Models;
    std::string filter; // Categoria dos modelos.
    std::string shown;
    bool shownPrefab = false, reveal = false;
    std::string importPath, importId, importCategory;
    bool offered = false;
    // Espaço reutilizado para chaves emprestadas apenas durante um quadro.
    std::vector<const std::string*> keys;

    std::string materialPath, materialDigest;
    std::vector<std::string> materialNames;
    bool materialsAvailable = false, usesDefaultMaterial = false;

    nlohmann::json items(const Contents& contents);
    nlohmann::json grid(const Contents& contents, bool typing);
    bool card(const Contents& contents, const std::string& id, float width, float height);
    void updateMaterials(const nlohmann::json& model);
};
} // namespace venn
