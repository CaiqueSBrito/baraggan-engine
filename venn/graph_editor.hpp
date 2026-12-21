#pragma once

#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct GraphEditor {
    void draw(nlohmann::json& d, const nlohmann::json& catalog);
    void inspector(nlohmann::json& d, const nlohmann::json& entities, const std::string& id);
    bool cancelConnection() {
        if (pendingOutput.empty()) return false;
        pendingOutput.clear();
        connectionMessage = nullptr;
        return true;
    }

private:
    struct NodeView {
        std::string_view id, type, kind, target;
        float x, y;
        const char* error;
    };
    struct LinkView {
        std::size_t from, to;
        const char* error;
    };
    std::string graphId, nodeId, pendingOutput, draftName;
    const char* connectionMessage = nullptr;
    // Área de trabalho reutilizada; as views do JSON só vivem durante draw().
    std::vector<NodeView> nodes;
    std::vector<LinkView> links;
    std::vector<std::size_t> nodeOrder, linkOrder;

    std::size_t findNode(std::string_view id) const;
    void describe(const nlohmann::json& graph, const nlohmann::json& catalog, float actionX, float rowHeight);
    void canvas(nlohmann::json& graph, float actionX);
    void nodePanel(nlohmann::json& graph, const nlohmann::json& catalog);
    void parametersPanel(nlohmann::json& graph, nlohmann::json& d, const nlohmann::json& catalog);
    void diagnosticsPanel(nlohmann::json& graph);
};
} // namespace venn
