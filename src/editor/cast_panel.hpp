#pragma once

#include <nlohmann/json.hpp>
#include <map>
#include <string>
#include <string_view>

namespace venn {
// Aba Personagens da Biblioteca e modal de importação de personagens (.glb, .gltf, .fbx).
class CastPanel {
public:
    using Json = nlohmann::json;

    void receive(const Json& operation, const Json& reply);
    void refuse(const Json& operation, const std::string& message);
    void setStatus(bool running, const std::string& stage, float share);
    [[nodiscard]] bool needsListing() const { return !listed && !listingInFlight && !listingFailed; }

    void openImport();
    void offerFile(const std::string& target, std::string path);

    Json draw(const char* blocked);
    Json importForm();
    bool inspector(const char* blocked, Json& action);
    void release() { selected.clear(); }
    [[nodiscard]] const std::string& selectedId() const { return selected; }

    [[nodiscard]] const Json* findCharacter(std::string_view id) const;

private:
    Json listing = Json::object();
    Json preparation = Json::object(); // Custo e motivo da última preparação, por personagem.
    bool listed = false;
    bool listingInFlight = false;
    bool listingFailed = false;
    bool rebuilding = false;
    std::string stage;
    float share = 0.f;

    std::string query;
    std::string selected;
    std::string renameTarget;
    std::string renameBuffer;

    // Estado do modal "Importar personagem".
    bool modalOpenPending = false;
    bool modalOpen = false;
    bool checkPending = false;
    std::string modelPath;
    std::string clipsPath;
    Json report;
    std::string checkError;
    std::string formId;
    std::string formName;
    std::string formMovesLike;
    bool autoFilled = false;
    std::map<std::string, std::string> clipBindings;

    void drawPreparation() const;
    void resetForm();
    [[nodiscard]] bool idTaken(std::string_view id) const;
    [[nodiscard]] static bool validId(std::string_view id);
    [[nodiscard]] std::string formatClips(const Json& entry) const;
    [[nodiscard]] static std::string formatUses(const Json& entry);
    void fillSuggestions();
};
} // namespace venn
