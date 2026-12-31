#pragma once

#include "animation_retarget_panel.hpp"
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
#ifdef VIGILIA_DEVELOPMENT
class Actors;
class Exploration;
struct PlacedActor;

[[nodiscard]] nlohmann::json inspectNpcAnimation(const Exploration* player, const Actors* actors,
                                                std::span<const PlacedActor> npcs, std::string_view npc);
void drawAnimationInspection(const Exploration& player, const Actors* actors, std::span<const PlacedActor> npcs,
                             bool left, float top, float bottom);
#endif

// Autoria da biblioteca; nenhuma operação depende do lugar aberto na cena.
class AnimationPanel {
public:
    nlohmann::json draw();
    nlohmann::json inspect(std::string file) const;
    nlohmann::json reimport(std::string file) const;
    void reply(const nlohmann::json& request, nlohmann::json result);
    void refuse(const nlohmann::json& request, std::string message);
    void invalidate() { outdated = true; } // O catálogo mudou fora daqui: relê mantendo o clipe escolhido.
private:
    nlohmann::json shelf, inspection, draft, credits, markers;
    std::vector<unsigned char> include;
    std::string notice, search, category, sourceFile, importCategory;
    std::string selected, reimportSource, previewBody;
    std::string bodyTrialSummary, bodyTrialError;
    bool bodyTrialReveal = false;
    bool outdated = false, asking = false, trimmed = false, clipDirty = false, creditDirty = false;
    double first = 0, last = 0;
    int retargetFrames = 0;
    AnimationRetargetPanel retarget;

    // Enquadramento ortográfico em torno do mesmo centro para a prévia inteira.
    struct Thumbnail {
        void load(const nlohmann::json& preview);
        void clear();
        void draw(const std::string& focused);
        std::vector<glm::vec3> points, rest, mesh, projected;
        std::vector<glm::quat> rotations, restRotations;
        std::vector<std::string> names;
        std::vector<int> parents;
        struct Face { float depth, shade; std::size_t first; };
        std::vector<Face> order;
        glm::vec3 center{};
        double began = 0, duration = 0;
        float yaw = .55f, pitch = .20f, extent = 1;
        int meshFrame = -1;
        bool loop = false, showRest = false, showAxes = false, showMesh = false, recookMesh = false;
    } thumb, bodyTrial;

    void drawBodyTrial();
    nlohmann::json importForm();
    nlohmann::json clipForm();
    nlohmann::json clipAction(const char* op) const;
    nlohmann::json listAction() const;
    void select(const nlohmann::json& clip);
};
} // namespace venn
