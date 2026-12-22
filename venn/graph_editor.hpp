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
        std::string_view id, title, subtitle, kind;
        float x, y, height;
        std::size_t firstPin, inputs, outputs;
        const char* error;
        std::string_view detail;
    };
    struct PinView {
        std::string_view name, type;
        std::size_t node;
        float y;
        bool output, required;
        int links;
    };
    struct LinkView {
        std::size_t from, to;
        const char* error;
    };
    // `pendingOutput` é "nó.pino", como nas ligações do grafo.
    std::string graphId, nodeId, pendingOutput, draftName;
    const char* connectionMessage = nullptr;
    float grabX = 0, grabY = 0;
    // Área de trabalho reutilizada; as views do JSON só vivem durante draw().
    std::vector<NodeView> nodes;
    std::vector<PinView> pins;
    std::vector<LinkView> links;
    std::vector<std::size_t> nodeOrder;

    std::size_t findNode(std::string_view id) const;
    std::size_t findPin(std::string_view endpoint, bool output) const;
    void describe(const nlohmann::json& graph, const nlohmann::json& catalog);
    void arrange(const nlohmann::json& items);
    void place(nlohmann::json& items) const;
    void addNode(nlohmann::json& graph, const nlohmann::json& catalog, const std::string& type, float x, float y);
    bool canvas(nlohmann::json& graph, const nlohmann::json& catalog);
    void nodePanel(nlohmann::json& graph, const nlohmann::json& catalog, nlohmann::json& d);
    void parametersPanel(nlohmann::json& graph, nlohmann::json& d);
    void variablesPanel(nlohmann::json& graph, nlohmann::json& d);
    void diagnosticsPanel(nlohmann::json& graph);
};
} // namespace venn
