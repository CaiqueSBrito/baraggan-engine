#pragma once

#include "../platform/ipc_socket.hpp"
#include "../world/room.hpp"
#include "../gameplay/mark.hpp"
#include "../world/visibility.hpp"
#include "../world/studio.hpp"
#include "brush_stroke.hpp"
#include "graph_editor.hpp"
#include "animation_graph.hpp"
#include "library_panel.hpp"
#include "intelligence_panel.hpp"
#include "cast_panel.hpp"
#include "movement_panel.hpp"
#include "dialogue_panel.hpp"
#include "../actors/fallen.hpp"
#include "floorplan.hpp"
#include "district_panel.hpp"
#include "treatments_panel.hpp"
#include "life_panel.hpp"
#include "items_panel.hpp"
#include "actions_panel.hpp"
#include "../world/population.hpp"
#include "occurrence_panel.hpp"
#include "creature_panel.hpp"
#include "problems.hpp"
#include "search.hpp"
#include "../ui/skin.hpp"
#include "../ui/workspace.hpp"
#include "editor_help.hpp"
#include <nlohmann/json.hpp>
#include "../world/edit_mesh.hpp"
#include <array>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Actors;
struct BanePose;
enum class Posture;
class Renderer;
// Olho em pé na abertura de uma ocorrência e no começo da partida, do piso, em metros.
constexpr float standingEye = 1.48f;
struct Overlay;
// Lote mais próximo no raio, ou -1; `depth` entra com o alcance e sai com a distância.
int pick(const EditMesh& mesh, glm::vec3 eye, glm::vec3 ray, float& depth);

class Editor {
public:
    enum Mode { Editing, Playing, Paused } mode = Editing;
    EditMesh mesh;
    bool closing = false, quit = false, reopenProjects = false;
    Workspace workspace;
    EditorHelp help;
    Space beforeHelp = Space::Scene;
    std::array<skin::Type,3> fonts{}; // Texto a 100, 125 e 150%; main.cpp carrega.
    // Hora, clima, luzes acesas e portas abertas só para olhar a cena; não são gravados.
    struct Preview {
        int period = 0, sky = 1, upscale = 0;
        bool lights = false, doors = false;
        float aperture = 0; // Lente em metros, com foco no centro da vista; zero deixa tudo nítido.
    } preview;
    explicit Editor(ipc::Socket connection); // Já não bloqueante, depois das linhas de `awaitScene`.
    void open(Renderer& renderer);
    void setActors(Actors* target);
    void poseActors(const View& view, float dt); // Os da planta em edição, como o jogo os abre.
    void draw(View& view);
    // Uma cena está sendo gerada: a edição desenha menos para ceder a placa ao cálculo da luz.
    bool yielding() const { return mode == Editing && (tasks.working() || terrainStep != TerrainStep::Idle); }
    // Nada em curso depende dos próximos quadros: sem o foco, a janela só se redesenha quando mexem nela.
    // Desenhada à toda, ela toma do jogo aberto ao lado mais da metade da placa.
    bool resting() const { return mode == Editing && !closing && (occurrences.playing() || !yielding()); }
    bool playHere = false; // O próximo teste começa na câmera do editor.
    bool statistics = false; // Painel de desempenho aberto no Teste.
    bool over(ImVec2 mouse) const; // Dentro da cena visível.
    Area sceneArea() const;
    View sceneView(const View& view) const; // A vista pequena do Blueprint olha para o objeto escolhido.
    void halted(std::string_view graph, std::string_view node, std::string_view object, std::string_view text);

private:
    using Pose = std::array<float,5>; // XYZ, graus Y, escala uniforme
    using Json = nlohmann::json;
    Renderer* renderer{};
    Actors* actors{};
    std::optional<Fallen> fallen; // Quem cai no elenco da planta; solta Actors::setFalls ao sair.
    // Quem está na pose Caindo: mudou de golpe, lugar, giro ou modelo, espera 0,25 s sem mudança na pose Caindo animada.
    struct FallKey {
        std::string model;
        glm::vec3 feet{};
        float yaw{};
        glm::vec3 push{};
        uint64_t scene{}; // Corpos e lajes perto do ponto do piso: mudou algo ali, cai de novo.
        bool operator==(const FallKey&) const = default;
    };
    std::map<std::string,FallKey,std::less<>> fallKeys;
    std::set<std::string,std::less<>> fallWaiting;
    float fallQuiet = 0;
    std::string fallReplay; // "Ver a queda" do inspetor; o próximo quadro o aplica.
    std::vector<MarkList> npcMarks; // Marcas de cada NPC posto na cena; `placed` aponta para elas.
    FloorPlan plan;
    TreatmentsPanel treatments; // Procedimentos de socorro no inspetor da casa.
    DistrictPanel lots;
    LifePanel lifePanel; // Vida do bairro e da rua no inspetor.
    ItemsPanel itemsPanel; // Itens do jogo no inspetor da casa.
    ActionsPanel actionsPanel; // Teclas do jogador no inspetor da casa.
    OccurrencePanel occurrences;
    CreaturePanel creatures;
    Json district; // Vazio fora de um bairro.
    // Estado exclusivo da janela de relevo; o rascunho comum não o guarda.
    struct TerrainTool { Json info, report; bool open=false, preview=false, gesture=false, capture=false; int tool=0, layer=0; float radius=3, strength=1, softness=.5f, amount=1, heights[2]={0,1}, frequency=.1f, amplitude=1; uint32_t seed=1; std::vector<glm::vec2> path;
        int expand[4]{0,1,0,1}; // Regiões a acrescentar em -X, +X, -Z, +Z.
        int paintIndex=0; float maskValue=0; char finishId[64]="acabamento";
        struct Plant { std::string id, name; };
        std::vector<Plant> plants;   // Modelos que o pincel aceita, em ordem de nome.
        std::vector<int> plantFound; // Os que correspondem à busca, em índices de `plants`.
        int plantCursor = -1;        // Posição do teclado em `plantFound`.
        std::map<std::string,Json,std::less<>> plantPictures; // Miniatura pedida à sessão; texto diz por que ela falta.
        std::string plantModel, plantFilter;
        float plantDensity=50, plantRadius=12, plantSpacing=3;
        // Bioma em edição, nulo fora dela, e o mundo a que pertence; só chega ao mapa pela prévia.
        Json biomeDraft; std::string biomeOwner;
        // Via, fundação ou água em edição, nula fora dela, com o ID e o mundo a que pertence.
        Json infraDraft; std::string infraOwner, infraId; char waterId[96] = "";
        // Geração por regras: grafo em edição (nulo fora dela), nó e objeto escolhidos. O rascunho só chega ao mapa
        // pela prévia, e fechar a janela do grafo não o descarta.
        Json pcgDraft; std::string pcgOwner, pcgSelection, pcgKind, pcgItem; char graphId[96] = "floresta", nodeId[96] = "area";
        ImVec2 pcgPan{}; std::string pcgGraph, pcgFilter; char paramId[96] = ""; bool pcgOpen = false;
        Json pcgItemDraft, pcgItemSource;        // Medidas do objeto manual em edição e as gravadas de que partiram.
        std::vector<const std::string*> pcgRows; // IDs filtrados, emprestados de `info` por um quadro.
        // Quadro do grafo: escala, nó de onde sai a ligação em curso e aviso do último gesto.
        float pcgZoom = 1; std::string pcgPending; const char* pcgMessage = nullptr; ImVec2 pcgGrab{};
        // Lugar só de tela dos cartões que o rascunho põe um em cima do outro, por ID; nunca vai para o rascunho.
        std::map<std::string,ImVec2,std::less<>> pcgDisplay;
        bool pcgInitialView = true; // O rascunho ainda não foi mostrado: falta separar os cartões e enquadrar.
        // Com o grafo em foco no quadro anterior, os atalhos são dele. `pcgBusy`: lista aberta ou campo em uso, que gastam o Esc.
        bool pcgActive = false, pcgBusy = false, pcgEscape = false;
        void leaveGraph() { // Fecha a janela; o rascunho e a vista ficam como estavam.
            pcgOpen = pcgActive = pcgBusy = pcgEscape = false;
            pcgPending.clear();
            pcgMessage = nullptr;
        }
        void resetGraphView() { // Outro rascunho ou outro bairro.
            pcgZoom = 1;
            pcgPan = {};
            pcgDisplay.clear();
            pcgInitialView = true;
        }
    };
    TerrainTool terrainTool;
    BrushStroke brush; // Prévia transitória do traço em curso, e depois dele até a resposta da sessão.
    void brushBegin();
    void brushRevert(); // Devolve o relevo anterior ao traço; antes de qualquer dado novo da sessão.
    // Trecho do mundo que o painel mostra: tudo na janela flutuante, ou a categoria da aba Mundo no inspetor.
    enum class Ground { All, Terrain, Paint, Streets, Water, Plants };
    void terrainPanel(bool embedded = false, Ground scope = Ground::All);
    void graphPanel(Json& operation); // Grafos e objetos da geração por regras; o pedido volta em `operation`.
    void plantPicker(); // Campo Modelo do pincel de vegetação: grade com miniaturas e busca. Só muda o pincel.
    void filterPlants(); // Refaz `plantFound` quando a busca ou a lista muda.
    const char* paintBlocked() const; // Por que o pincel escolhido não vale na camada agora; vazio, vale.
    void terrainPreview(const Json& operation);
    Problems problems;
    Tasks tasks;
    struct Progress { // Geração em curso no processo da sessão.
        std::string stage;
        float share = 0;
        int percent() const { return int(share*100); }
    };
    Progress progress(); // Lê a resposta.
    Progress arriving;   // Do lugar para onde se vai.
    enum class TerrainStep { Idle, Preview, Stopping, Restore, Save, Textures };
    TerrainStep terrainStep = TerrainStep::Idle;
    Progress terrainProgress;
    void terrainDialog();
    float arrivalShown = 0;
    void arrivalBanner();
    bool pending = false;
    bool refining = false; // A cena completa do mundo é gerada em segundo plano; edita-se enquanto isso.
    bool partial = false;  // A vista mostra só a região visível, com luz provisória: não se joga nela.
    bool blockedPlay();
    double nextCheck = 0;
    double nextTextures = 0;
    bool moved = false; // Uma peça mudou de lugar e os avisos de posição ainda são de antes.
    enum class Command { None, Save, Quit } command = Command::None; // Espera o campo aberto entregar o texto.
    int settling = 0;
    Json sheet, layers, clips;
    Json rooms; // Cômodos do lugar: {"id","zone","name"}; `id` é a chave em draft/ambients.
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
    // Um passo do histórico: a pose de uma peça da casa ou o rascunho da cena, da ocorrência ou da espécie.
    struct Change {
        enum class Kind { Pose, Scene, Occurrence, Creature } kind;
        Json alternate;  // Rascunho do outro lado do passo.
        int index = -1;
        Pose before{}, after{};
        bool joined = false; // Volta e refaz junto com o passo anterior.
    };
    ipc::Socket channel;
    std::array<char,8192> input;
    size_t firstByte = 0, lastByte = 0;
    std::string output;
    std::string source;
    std::vector<std::string> houses;
    std::vector<Field> fields;
    std::vector<Object> objects;
    std::vector<int> owners;
    size_t bakedCount{};
    std::vector<std::string> selection;
    LibraryPanel library;
    IntelligencePanel intelligence;
    GraphEditor graph;
    AnimationGraph animationGraph;
    bool animating = false; // O espaço Blueprint mostra os controladores de animação.
    std::vector<AnimationGraph::Npc> animated; // NPCs do lugar aberto, refeitos a cada quadro.
    DialoguePanel dialoguePanel;
    Json catalog, types, entities, draft, saved, checkpoint;
    Json ready; // Blueprints prontos da engine, por título; chegam depois de types.
    Json profiles; // draft/motion como o elenco o recebeu.
    Json projectMovements = Json::object(); // Por ID, com quem usa cada um nas cenas gravadas.
    bool movementsChanged = true; // O elenco ainda não recebeu projectMovements.
    void setMovements(Json movements);
    MovementPanel movementPanel;
    // Alguém percorrendo o circuito que mostra o movimento dele: um NPC, em torno de onde está, ou um personagem.
    struct Rehearsal {
        std::string id;      // Chave do perfil; vazia, ninguém.
        std::string model;
        glm::vec3 center{};
        std::string state;   // Estado livre em ensaio; vazio: automático (Normal).
        float seconds = 0;
        int frame = -1;      // Último em que os campos dele estavam à vista: sem eles, o ensaio acaba.
        bool running = false;
        bool cut = false;    // Some por um quadro: o corpo recomeça no lugar novo, em vez de deslizar até ele.
    } rehearsal;
    void treatmentFields(); // Procedimentos de socorro da cena, no inspetor da casa.
    std::string mover;       // Personagem escolhido no inspetor da casa.
    std::string player; // Personagem da cena escolhido na lista.
    void actionFields(); // Teclas e ações do projeto, no inspetor da casa.
    void playerFields(); // Personagens jogáveis da cena, no inspetor da casa.
    void itemFields(); // Itens do jogo do projeto, no inspetor da casa.
    bool studioDirty = false;
    std::vector<Change> edits;
    size_t cursor = 0;
    uint32_t house{}, undos{}, redos{};
    std::vector<Clue> clues;
    glm::vec3 bakedLamp{};
    std::vector<Body> bakedBodies;
    int selected = -1;
    char filter[96]{};
    int decal = -1; // Decalque escolhido em draft/finishes/<casa>/decals.
    std::set<std::string,std::less<>> hidden, locked; // Object::id; só na vista do editor, não gravados.
    std::string element; // Elemento da planta escolhido, com o ID de `sheet`.
    struct Surface { int layer = -1; glm::vec3 point{}, normal{}; std::vector<std::string> shared; } surface; // layer < 0: nada.
    Area canvas; // Área em que a imagem da cena está; só muda com o mouse solto.
    Space canvasSpace = Space::Play; ImVec2 canvasWindow{}; // Espaço e janela com que `canvas` foi calculada.
    void frameScene(View& view);
    void sceneTools(View& view);
    void applyHidden(); // Reaplica Batch::Hidden, Studio::hidden e poseActors a partir de `hidden`.
    void chooseElement(std::string id);
    void surfaceInspector();
    // Cômodo na seção Ambiente: acompanha a câmera ou a superfície até o autor escolher outro na lista.
    struct { std::string seen, chosen; } ambience;
    void ambientSection(const View& view);
    bool outdoorEcho();
    void startSection(View& view);
    void lifeSection(bool street); // Vida do bairro, ou da rua escolhida.
    void creaturesSection(const View& view); // Criaturas soltas, da casa aberta ou do bairro inteiro.
    // Prévia de movimento: só existe ligada; não grava nada. `built` guarda a cidade e o Room de que a população saiu.
    struct MotionPreview {
        bool on = false;
        float hour = 12;
        const Room* built = nullptr;
        std::shared_ptr<const City> city;
        std::optional<Population> crowd;
        glm::vec2 settled{}; // Onde estava a câmera quando a rua se encheu.
    } motionPreview;
    void previewSection(); // Ver em movimento e a hora da prévia, na área do bairro.
    std::span<const PlacedActor> previewCrowd(const View& view, float dt, std::span<const PlacedActor> placed);
    bool chooseSurface(int batch, glm::vec3 eye, glm::vec3 ray, float depth); // Lote sem dono atingido em eye+ray*depth.
    bool paint(int batch, glm::vec3 eye, glm::vec3 ray, float depth, const std::string& texture);
    bool paint(const std::string& texture); // Aplica na superfície já escolhida (`surface.layer`); show + recordStudio.
    std::optional<Bounds> elementBounds() const; // Caixa do `element`, em metros do mundo.
    bool districtMap = false; // Em Space::Plan: Bairro no lugar da Casa.
    // Campos ainda não enviados do painel Terreno; semente, frequência e amplitude são as de `terrainTool`.
    struct TerrainForm {
        float origin[2] = {-64,-64}, size[2] = {128,128}, spacing = 1, spawn[2] = {0,0}, height = 0;
        int region = 32;
        bool noise = false, reverse = false, integer = false, loss = false; // Base com ruído, mapa -z, mapa u16le, perda aceita.
        double scale = 1, limits[2] = {-100,100};
        char file[1024] = {};
    };
    TerrainForm terrainForm;
    bool reveal = false, dragging = false, snap = false;
    enum class Handle { None, Move, Turn, Scale } handle = Handle::None; // Ferramenta: quais alças aparecem; None só escolhe e arrasta no piso.
    int grip = -1; // Alça sob o mouse ou em uso: 0..2 eixos X/Y/Z, 3 giro, 4 escala, 5 arraste no piso.
    struct Hit { int object; int batch; float depth; }; // Objeto (-1 se for parede) e lote que o raio atinge.
    std::vector<Hit> sceneHits(glm::vec3 eye, glm::vec3 ray, bool all) const; // Por profundidade, um por objeto.
    void press(const View& view, glm::vec3 ray);
    void drop(const ImGuiPayload& payload, const View& view, glm::vec3 ray);
    bool gripAllowed(int index) const;
    int gripUnder(const Overlay& overlay) const;
    void drawGrips(const Overlay& overlay) const;
    void startGrip(glm::vec3 eye, glm::vec3 ray);
    void dragGrip(const View& view, glm::vec3 ray);
    void constrain(Pose& pose, const Pose& from) const;
    bool symbols = true; // Símbolos de luz, som, NPC e objeto vazio na vista do editor.
    std::string pendingCatId, pendingCatTarget;
    std::string renameTargetId, renameSyncedName, renameBuffer;
    glm::vec3 anchor{};
    Pose start{};
    void read(void* data, size_t size);
    uint32_t integer();
    std::string text();
    void enter();              // Lê o cabeçalho e o conteúdo de um lugar.
    void snapshot(bool fresh); // `fresh`: a cena veio do disco e o histórico local não vale mais.
    void resources(bool reset);
    void record(Change step);
    bool recordStudio();
    // Aplica a operação da planta como um passo só, com os móveis que andaram com a parede.
    void construct(const Json& action);
    std::vector<std::pair<int,Pose>> carried; // Poses novas da última resposta, à espera do passo.
    void recordOccurrence(bool force = false); // Sem `force`, espera o autor soltar o campo ou o marcador.
    void recordCreature(bool force = false);
    void forget(Change::Kind kind); // Tira do histórico os passos de um rascunho que não está mais aberto.
    bool arrange(Json action, glm::vec3 position); // Verdadeiro se foi aceito.
    bool request(const char* command, uint32_t active, const Json& action = {});
    bool dirty() const;
    bool modified() const { return dirty() || occurrences.dirty() || creatures.dirty(); }
    bool save(); // A cena, a ocorrência e a espécie abertas.
    // Sair do editor ou trocar de projeto leva embora também o controlador de animação.
    bool unsaved() const { return modified() || animationGraph.dirty(); }
    bool saveAll(); // O controlador e, se ele foi aceito, o resto; a recusa fica em `leaveNote`.
    enum class Leave { None, Cancel, Discard, Save };
    // Dentro do diálogo: o que falta salvar, quem muda junto e os botões. Só `scene`, `creature` e
    // `controller` dizem o que está em jogo; a ocorrência sempre está.
    Leave leaveForm(bool scene, bool creature, bool controller, const std::string& detail, const char* confirm);
    std::string leaveNote;
    void transform(Object& object, const Pose& pose);
    void finishEdit();
    Json* ownLight(const std::string& id);
    static const Json* lightRecord(const Json& d, const std::string& id);
    void storeInstance(const Object& object); // Pose da peça no rascunho.
    const Json* lightOverride(const std::string& id) const;
    void overrideLight(const std::string& id, Json settings);
    void carryLight(const Object& instance);
    Bounds extent(const Object& object) const;
    void history(bool redo);
    bool step(bool redo); // Um registro do histórico; falso se não havia ou se foi recusado.
    // Sem passos na sessão, o histórico é o das gravações da cena; o criador, onde ela não está à vista, não chega a ele.
    bool rewinds(bool redo) const { return (redo ? redos : undos) && !dirty() && workspace.space != Space::Creatures; }
    bool canUndo() const;
    bool canRedo() const;
    // Troca de lugar sem sair do editor (editor_session.cpp).
    bool area() const { return house >= houses.size(); } // Bairro inteiro, sem uma casa em edição.
    void reshape(const Json& action); // Aplica um passo do bairro, do mapa ou da cena; nulo não faz nada.
    void perform(Json action); // Trata a resposta de um painel de ocorrência; nula não faz nada.
    void visit(Json place);    // {"source","casa"?} ou {"new"}; pergunta sozinho sobre pendências.
    void reopen();             // Lê de novo do disco o lugar aberto.
    void switching(View& view); // Uma vez por quadro, no fim: pergunta, espera do pacote e câmera.
    bool staying() const;      // O destino é o lugar já aberto.
    void depart(View& view);
    void abandon();
    Json destination;          // Aonde ir quando não houver pendência nem espera; nulo se não há troca.
    bool asking = false, opened = false; // `opened`: a resposta do último `open` já trouxe o lugar.
    uint64_t revision = 0, consent = 0; // Mudanças feitas e a última que o autor aceitou perder.
    double nextOpen = 0;
    // Criaturas (editor_creatures.cpp).
    void creatureSpace();
    void intelligenceSpace(const View& view); // Desenha a área, se aberta, e transporta o que ela pede.
    nlohmann::json standing(const View& view) const; // Olho no mundo e direção de quem fica em pé perto da câmera; nulo se não cabe.
    std::string sceneName(const std::string& id, bool line) const; // Nome de uma peça ou texto de uma fala; vazio se não há.
    void followCreatures();          // Uma vez por quadro: consultas, histórico, avisos e troca de espécie.
    void openSpecies(Json action);   // Resposta de `open` ou `new`; pergunta sozinho sobre pendências.
    void editSpecies(const std::string& id); // Vai à aba Criaturas com a espécie aberta.
    void createSpecies();
    void placeCreature(const std::string& id, glm::vec3 at);
    std::string placementBlocked(const std::string& id) const; // Por que a espécie não entra na ocorrência; vazio se entra.
    bool runSpecies(const Json& job);
    Json nextSpecies;                // Espécie a abrir quando não houver pendência.
    bool askingSpecies = false;
    Json speciesJob;                 // Operação demorada, à espera de a tarefa aparecer na tela.
    int speciesDelay = 0;
    // Elenco (editor_cast.cpp).
    CastPanel castPanel;
    bool castRebuilding = false;
    uint64_t castRevision = 0;
    double nextCastCheck = 0;
    std::string castFailure; // A última falha de preparo já mostrada.
    std::string castUrged;   // Quem o preparo em curso já sabe que vem antes.
    void useCast(Json action, const View& view);
    void offerCastFile(const std::string& target, std::string path);
    void receiveCast(const Json& operation, const Json& reply);
    bool reloadCast(const std::string& packagePath);
    void urgeCast();
    void followCast(const View& view);
    void placeCharacter(const std::string& id, glm::vec3 at, const View& view);
    // Blueprints (editor_blueprint.cpp).
    void graphSpace(View& view);
    void animationSpace();
    bool syncAnimationGraph(); // Faz as leituras pendentes do grafo; falso se uma delas falhou.
    bool animationHistory() const { return animating && workspace.space == Space::Blueprint; }
    void answer(const GraphEditor::Reply& reply); // O que o quadro e o inspetor pedem em comum.
    void blueprintSection(const std::string& id); // Vínculo do objeto ou da regra, dentro da janela do inspetor.
    void openBlueprint(const std::string& id);    // O blueprint do objeto ou da regra `id`, com ele escolhido.
    void choose(std::string id);                  // Objeto ou regra; nada muda se já é o escolhido ou se não existe.
    void rulesSection();                          // Regras da cena, no inspetor da casa.
    bool ruleInspector();                         // Regra escolhida na janela atual; falso se não houver.
    void problemsOf(const std::string& id, const char* title); // Problemas de uma peça ou regra, com a correção de cada um.
    void arrive(std::string_view section);        // Antes do cabeçalho: abre e mostra a seção pedida por um problema.
    std::string landing;                          // Seção ainda por mostrar.
    std::string withNames(std::string text) const; // Troca os IDs da cena pelo nome que o autor vê.
    void propertyFields(const std::string& id);   // Números com nome de qualquer entidade.
    bool offerRule(const std::string& name);      // Pronto `name` feito para regra: pede o nome dela; falso se é de outro dono.
    void createRule(const std::string& name, const std::string& library); // Regra já com o pronto, num passo só.
    std::string rule;         // Regra da cena escolhida; vazia com um objeto escolhido.
    std::string offered;      // Pronto à espera do nome da regra.
    std::string propertyName; // Propriedade nova, ainda sem gravar.
    bool openNode(std::string_view target);       // `blueprint:<grafo>/<nó>`; falso se o alvo é de outro tipo.
    bool bindBlueprint(const std::string& id, const std::string& name); // Um passo do histórico; recusa com aviso.
    bool useReady(std::string id, std::string name); // Copia o pronto `name` para o projeto e o põe em `id`; recusa com aviso.
    void showGraph(const std::string& name, std::string_view node = {});
    void checkBlueprints();
    int graphFrame = -2;      // Último quadro desenhado no espaço Blueprint.
    unsigned graphField = 0;  // Campo ativo nele; quando muda, o que foi digitado vira um passo.
    struct Framing { std::string id; Bounds box; glm::vec3 eye, forward; };
    mutable Framing framing;  // Câmera da vista pequena, refeita quando o objeto muda.
    // Busca geral (palette.cpp).
    void openPalette();
    void palette(View& view);
    search::Box finder;
    int finding = 0; // Quadros até abrir, enquanto o campo em edição entrega o texto.
    void select(int index, bool extend = false);
    void fly(View& view);
    void viewport(View& view);
    void focus(View& view);
    void overview(View& view); // Do alto, com todas as casas e construções do bairro no quadro.
    bool spawnPoint(const View& view, glm::vec3& out) const;
    bool objectPoint(const View& view, glm::vec3& out) const;
    // Moldura. Cada região desenha na sua área de `workspace`.
    struct Action {
        const char* menu;
        std::string text;
        const char* shortcut;
        bool enabled;
        std::function<void()> run;
        const char* why = ""; // Motivo quando não está disponível.
        bool checked = false;
    };
    std::vector<Action> actions(View& view); // Só com um menu ou a busca abertos.
    void bar(View& view);
    void menuEntries(std::string_view menu, View& view, std::function<void()>& run); // Itens e submenus de `menu`.
    template<class Body> void popup(const char* id, const Area& under, Body&& body);
    void headers(View& view); // O lugar aberto e o título do inspetor.
    void lines() const;
    void outline(View& view);
    // Mundo único (editor_world.cpp): o projeto tem um mapa só e as casas se abrem de dentro dele.
    enum class WorldTool { Buildings, Terrain, Paint, Streets, Water, Plants, Regions, People, Occurrences };
    struct Vantage { glm::vec3 eye, forward; };
    bool worldProject = false;
    WorldTool worldTool = WorldTool::Buildings;
    glm::vec3 viewOrigin{};            // Origem da vista, no mundo.
    std::optional<Vantage> worldView;  // Câmera do mundo enquanto uma casa está aberta.
    bool frameWorld = false;           // Enquadrar o mundo quando a área da cena existir.
    std::string region, regionName;    // Região escolhida e o nome em edição.
    std::optional<glm::vec2> regionStart, regionEnd; // Retângulo sendo desenhado, em XZ.
    bool drawingRegion = false;
    bool worldScene() const { return worldProject && area() && workspace.space == Space::Scene; }
    bool brushArmed() const;           // O clique na cena pinta ou esculpe o relevo.
    void chooseWorldTool(WorldTool next);
    void worldList(View& view);
    void worldInspector(View& view);
    void regionInspector(View& view);
    // Regiões e marcações de ocorrência sobre a cena do mundo; verdadeiro se o clique foi delas.
    bool worldViewport(View& view, const Overlay& overlay, glm::vec3 ray);
    float groundHeight(glm::vec2 at) const; // Altura do relevo na vista; zero fora dele.
    std::optional<glm::vec3> groundHit(glm::vec3 eye, glm::vec3 ray) const;
    std::string houseAt(glm::vec3 eye, glm::vec3 ray) const; // Casa jogável do bairro sob o raio.
    void openHouse(const std::string& id);
    void leaveHouse();
    void frameHouse(View& view);       // A casa aberta, vista de perto, na direção em que se olhava.
    // A campanha de teste abre em outra janela, com o mundo salvo e as ocorrências; as partidas ficam em .umbra.
    std::string campaignBlocked() const; // Por que não pode abrir agora; vazio se pode.
    void testCampaign(Json action);
    void playWorld();                    // Sem mundo, a simulação da cena nesta janela.
    void playFromCamera(const View& view);
    void continueCampaign();

    // Espaços Ocorrências e Teste (editor_stages.cpp).
    enum class Launch { Scene, Camera, Occurrence } launch = Launch::Scene; // De onde o teste começa.
    struct PlayIntent {
        uint64_t ticket, revision;
        std::string id, source;
        uint32_t house;
        Json token;
    };
    std::optional<PlayIntent> playIntent;
    void selectLaunch(Launch choice);
    const char* playKind() const;
    std::string playLabel() const;
    std::string playWhy, campaignWhy;  // Motivos dos itens do menu Jogar enquanto ele está aberto.
    void playHint() const;
    std::string launchChoice(Launch choice) const;
    void playOccurrence();
    void cancelPlay();
    void advancePlay();
    void playBanner();
    void roomMap(View& view);      // Planta pequena do pavimento em que a câmera está.
    void canvasWidgets(View& view); // Ferramentas e legenda sobre a cena.
    void occurrenceList(View& view);
    void testList(View& view);
    void testInspector(View& view);
    void inspector(View& view);
    void drawer(View& view);
    void statusBar();
    void playBar();
    void dividers();
    void dialogs(); // Atalhos, sobre, nomes pedidos e confirmações.
    void shortcuts(const View& view);
    void go(Space space);
    void playSelected(const View& view); // Jogar e F5 seguem o ponto de partida escolhido em Teste.
    void play(const View* here = nullptr); // Do início do lugar ou da câmera `here`.
    void validate();
    void create(std::string_view op, View& view);
    OccurrencePanel::Camera camera(View& view);
    // O que se faz com a seleção, pelo inspetor, pelo menu ou pelo teclado.
    enum class Edit { Duplicate, Remove, Rename, Prefab, Restore };
    const char* refusal(Edit edit) const; // Motivo para não agir; vazio se pode.
    void editSelection(Edit edit);
    void arrangeAll(const char* op); // Cada peça da seleção, num passo só do histórico.
    static const char* iconOf(const Object& object);
    static const Json* entry(const Json& d, const char* section, const std::string& id); // Nulo se não existe.
    bool linkChanged(const char* section, const std::string& id) const;
    void restoreLink(const char* section, const std::string& id);
    bool unsaved(const Object& object) const;
    int countUnsaved() const;
    void pieceInspector(View& view, std::function<void()>& after); // `after` roda com o painel já fechado.
    void characterFields(Object& object, std::function<void()>& after);
    void faceFields(Object& object, std::function<void()>& after);
    void markFields(Object& object, std::function<void()>& after);
    // Movimento nomeado de `key` (NPC ou corpo da casa), usando `MovementPanel`.
    void drawMovement(const std::string& key, const std::string& model, const View& view);
    void groupInspector(View& view, std::function<void()>& after);
    void decalInspector(View& view, std::function<void()>& after);
    void houseInspector(View& view);
    void nameField(Object& object);
    void positionFields(Object& object);
    struct Row {
        enum class Kind { House, Group, Object, Decal } kind;
        int depth, index, first, last; // `first` e `last` delimitam os objetos do grupo em `members`.
        std::string key, label;
        bool open;
    };
    void listRows();
    static bool listable(const Object& object, std::string_view query); // `query` já dobrada por search::fold.
    std::vector<Row> rows;
    std::vector<int> members;
    std::map<std::string,bool,std::less<>> folds; // Grupos que o autor abriu ou fechou.
    std::string line; // Linha em que as setas estão.
    bool listed = false; // `rows` corresponde aos objetos, ao filtro e aos grupos abertos.
    enum class Dialog { None, Shortcuts, About, District, Prefab, Category, Rule } dialog = Dialog::None;
    std::string dialogName;
    Space resume = Space::Scene; // Espaço para onde o fim do teste volta.
    bool renaming = false;
    int unsavedItems = 0;
    double counted = -1;
    std::vector<Pose> groupStart;
    glm::vec3 groupMove{};
    float groupTurn = 0, groupScale = 1;
    void notify(std::string text); // Confirmação ou recusa simples; some sozinha.
    void fail(std::string source, std::string text, std::string target, std::string fix); // Fica em Problemas até ser resolvido.
    const std::string& notice() const; // Aviso atual; vazio quando o tempo dele passou.
    void showLibrary(const std::string& name, bool prefab); // Abre a gaveta na Biblioteca com o item à vista.
    bool itemInspector(); // Item da Biblioteca na janela atual; falso se não houver.
    // Abre o seletor de arquivos do sistema. `target` vazio é a Biblioteca; senão, "modelo" ou "animacoes" da espécie.
    void importModel(const std::string& target = {});
    std::string importTarget, importSpecies; // Destino do arquivo e a espécie aberta quando ele foi pedido.
    enum class Shelf { Library, Problems, Tasks } shelf = Shelf::Library; // Aba da gaveta.
    std::string announcement;
    double announced = -1e9; // Quando `announcement` apareceu.
    Json importing; // Importação ou reimportação à espera de a tarefa aparecer na tela.
    int importDelay = 0;
    void importWindow();
    const char* insertBlocked() const; // Por que nada pode ser inserido agora; nulo se puder.
    void useLibrary(Json action, const View& view);
    void problemList(View& view);
    void taskList();
    bool goTo(std::string_view target, View& view); // Escolhe e enquadra o alvo de um problema ou da busca.
};
} // namespace venn
