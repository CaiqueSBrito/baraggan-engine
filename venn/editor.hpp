#pragma once

#include "exploration.hpp"
#include "visibility.hpp"
#include "studio.hpp"
#include "graph_editor.hpp"
#include "library_panel.hpp"
#include "dialogue_panel.hpp"
#include "floorplan.hpp"
#include "district_panel.hpp"
#include "occurrence_panel.hpp"
#include "problems.hpp"
#include "workspace.hpp"
#include <nlohmann/json.hpp>
#include "../scene/vertex.hpp"
#include <array>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace venn {
class Actors;
struct BanePose;
class Renderer;
// Espelho de CPU só na janela de autoria. Os intervalos alterados são enviados
// na próxima gravação de comandos, nunca no meio de um quadro em voo.
struct EditMesh {
    struct Range { uint32_t vertex, vertices, batch, count; };
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Range> uploads;
    std::span<Batch> batches;
    Room* room{};
    Studio* studio{};
    glm::vec3 lamp{};
    float fov{};
};
// Lote mais próximo no raio, ou -1; `depth` entra com o alcance e sai com a distância.
int pick(const EditMesh& mesh, glm::vec3 eye, glm::vec3 ray, float& depth);

class Editor {
public:
    enum Mode { Editing, Playing, Paused } mode = Editing;
    EditMesh mesh;
    bool closing = false, quit = false;
    Workspace workspace;
    // Hora, clima, luzes acesas e portas abertas só para olhar a cena; não são gravados.
    struct Preview { int period = 0, sky = 1, upscale = 0; bool lights = false, doors = false; } preview;
    explicit Editor(int fd);
    void open(Renderer& renderer);
    void setActors(Actors* target);
    void poseActors(glm::vec3 viewer, float dt); // Os da planta em edição, como o jogo os abre.
    void draw(View& view);

private:
    using Pose = std::array<float,5>; // XYZ, graus Y, escala uniforme
    using Json = nlohmann::json;
    enum Panel { SceneList, Library, Blueprints, Plan, Surface, Lots, Occurrences } panel = SceneList;
    Renderer* renderer{};
    Actors* actors{};
    FloorPlan plan;
    DistrictPanel lots;
    OccurrencePanel occurrences;
    Json district; // Vazio fora de um bairro.
    Problems problems;
    Tasks tasks;
    bool pending = false;
    double nextCheck = 0;
    enum class Command { None, Save, Quit } command = Command::None; // Espera o campo aberto entregar o texto.
    int settling = 0;
    Json sheet, layers, clips;
    struct Object {
        std::string path, room, resource, id;
        int instance = -1;
        bool isSwitch = false;
        bool isNpc = false;
        bool isEmpty = false;
        bool isLight = false;
        int light = -1; // índice em Room::lights
        bool isSound = false;
        int sound = -1; // índice em Room::sounds
        bool point() const { return isLight || isSound; }
        bool loose() const { return isNpc || isEmpty || point(); } // sem malha própria
        std::string npcModel;
        ResidentMotion npcPose = ResidentMotion::Auto;
        float npcHeight = 1.7f, npcRadius = .25f;
        Bounds switchBox{};
        const char* name() const { return path.c_str()+path.rfind('/')+1; }
        uint32_t body, bodies;
        bool lamp;
        EditMesh::Range range;
        Pose baked, saved, pose;
        struct Point { glm::vec3 position, normal; };
        std::vector<Point> original;
    };
    struct Field {
        std::string name, unit;
        uint32_t offset, count;
        float low, high;
    };
    struct Change {
        int index;
        Pose before{}, after{};
        Json alternate;
    };
    struct CloseFile {
        void operator()(FILE* file) const noexcept { std::fclose(file); }
    };
    using File = std::unique_ptr<FILE,CloseFile>;
    File input, output;
    std::string source, message;
    std::vector<std::string> houses;
    std::vector<Field> fields;
    std::vector<Object> objects;
    std::vector<int> owners;
    size_t bakedCount{};
    std::vector<std::string> selection;
    LibraryPanel library;
    GraphEditor graph;
    DialoguePanel dialoguePanel;
    Json catalog, types, entities, draft, saved, checkpoint;
    bool studioDirty = false;
    std::vector<Change> edits;
    size_t cursor = 0;
    uint32_t house{}, undos{}, redos{};
    std::array<glm::vec3,3> clues;
    glm::vec3 bakedLamp{};
    std::vector<Body> bakedBodies;
    int selected = -1;
    char filter[96]{};
    bool error = false, reveal = false, dragging = false, snap = false;
    bool openCategoryConfirm = false;
    std::string pendingCatId, pendingCatTarget;
    std::string renameTargetId, renameSyncedName;
    char renameBuf[128]{};
    glm::vec3 anchor{};
    Pose start{};
    void read(void* data, size_t size);
    uint32_t integer();
    std::string text();
    void snapshot();
    void resources(bool reset);
    bool recordStudio();
    void arrange(Json action, glm::vec3 position);
    bool request(const char* command, uint32_t active, const Json& action = {});
    bool dirty() const;
    bool save(); // A cena e a ocorrência aberta.
    void transform(Object& object, const Pose& pose);
    void finishEdit();
    Json* ownLight(const std::string& id);
    const Json* lightOverride(const std::string& id) const;
    void overrideLight(const std::string& id, Json settings);
    void carryLight(const Object& instance);
    Bounds extent(const Object& object) const;
    void history(bool redo);
    void select(int index, bool extend = false);
    void fly(View& view);
    void viewport(View& view);
    void focus(View& view) const;
    bool spawnPoint(const View& view, glm::vec3& out) const;
    void inspector(View& view);
};
} // namespace venn
