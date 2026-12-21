#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

namespace venn {
struct LibraryPanel {
    nlohmann::json draw(const nlohmann::json& catalog, const nlohmann::json& d,
                        const std::vector<std::string>& selection);

private:
    struct TabState {
        std::string query, selected;
    } models, prefabs;

    std::string category, importPath, importId, importCategory, prefabName;
    // Espaço reutilizado para chaves emprestadas apenas durante draw().
    std::vector<const std::string*> keys;

    std::string materialPath, materialDigest;
    std::vector<std::string> materialNames;
    bool materialsAvailable = false, usesDefaultMaterial = false;

    nlohmann::json drawTab(bool prefab, const nlohmann::json& entries, const nlohmann::json& catalog,
                           const nlohmann::json& imports, const std::vector<std::string>& selection);
    nlohmann::json importForm(const nlohmann::json& imports);
    nlohmann::json prefabForm(const nlohmann::json& entries, const std::vector<std::string>& selection);
    void updateMaterials(const nlohmann::json& model);
};
} // namespace venn
