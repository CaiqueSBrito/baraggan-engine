#pragma once
#include "../ui/workspace.hpp"
#include <nlohmann/json.hpp>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace venn {

// Área Inteligência do editor. O chamador transporta as intenções e entrega os recibos.
class IntelligencePanel {
public:
    // Nome que o autor deu a um ID da cena, ou vazio; `line` pede o texto de uma fala.
    using Naming = std::function<std::string(const std::string& id, bool line)>;

    // Olho e direção de quem fica em pé sob a câmera; nulo se não há piso livre.
    using Standing = std::function<nlohmann::json()>;

    nlohmann::json draw(const Area& area, bool available, const Naming& naming, const Standing& standing);
    nlohmann::json poll(); // Consulta a geração e o ensaio em curso; roda também com a aba fechada.
    void reply(const nlohmann::json& request, nlohmann::json result);
    void refuse(std::string message);
    void relocate(const std::string& source); // Outra cena: os trabalhos da anterior acabaram, o rascunho fica.
    bool canUndo() const { return stepReady("undo"); }
    bool canRedo() const { return stepReady("redo"); }
    void step(bool redo);
    bool cancelInteraction(); // Esc: falso se não havia nome nem confirmação abertos.

private:
    using Json = nlohmann::json;
    enum class Prompt { None, Create, Duplicate, Rename, Delete };
    enum class Publication { Unknown, Never, Changed, Published };
    enum Side { Links, Generate, Review, Trial, Sides };
    struct Moment { std::string title; std::vector<std::string> lines; };

    // Fonte aprovada.
    Json profiles, individuals, shown, scope, capabilities, routes, revision, steps;
    std::string profile, individual, place;
    Publication publication = Publication::Unknown;
    bool needList = true, needShow = false, needHistory = true, needState = true, needCatalog = true, needRoutes = true;
    int lastFrame = -1;
    Json queued; // Próxima intenção, quando ela nasce fora do desenho.

    // Rascunho: cópia editável da vista aberta e o que nela difere da fonte.
    Json draft, changes = Json::array();
    std::map<std::pair<std::string,std::string>,Json> drafts; // Mudanças das outras vistas.
    std::string additions[3], fresh, filter;

    // Coluna de perfis.
    Prompt prompt = Prompt::None;
    std::string typed, profileQuery;
    bool focusName = false, confirmPublication = false;
    float footHeight = 0;

    // Coluna direita.
    int side = Links;
    Json group = Json::array();
    std::string groupQuery;
    Json review, selectedFields = Json::array(), allFields = Json::array();
    bool stale = false, applySelection = false;

    std::string description, extraField;
    double ceiling = .05;
    std::string route = "openrouter";
    int extraKind = 0;
    bool includeDraft = false;
    Json generationFields = Json::array(), permitted = Json::object();
    Json sizing, estimate; // Pedido completo da tela, sem o teto, e o custo que o serviço calculou para ele.
    std::string sizingProblem;
    double sizingAt = 0;
    bool sizingDue = false;
    Json plan, job;
    double nextPoll = 0;
    bool jobUncertain = false, pollPaused = false;

    std::string trialSubject, scenario, trialHour;
    Json trialScenario; // O do último ensaio: a repetição usa o mesmo.
    int trialStage = 0, trialSeconds = 10, trialSource = 0, trialPopulation = 1, trialWarmupTicks = 0;
    Json trace, trialNotes, diagnostics;
    std::string verdict, trialProblem;
    std::vector<Moment> moments;
    std::string trial, trialIndividual, diagnosticTitle;
    double nextTrialPoll = 0;
    bool pendingTrialPoll = false;

    std::string pending, notice, problem;
    bool citing = false; // Uma recusa traz IDs da cena, que `draw` troca pelos nomes.
    bool quiet = false; // A consulta em curso é da própria área: não apaga avisos.
    const Naming* scene = nullptr; // Só durante draw, como `standing`.
    const Standing* standing = nullptr;
    std::unordered_map<std::string,std::string> labels;

    Json profileColumn();
    Json profileFoot();
    Json profileForm();
    Json traits();
    Json objectives();
    Json rules();
    bool ruleFields(Json& rule);
    bool target(Json& rule);
    bool schedule(Json& rule);
    bool factors(Json& rule);
    Json draftBar();
    std::string incomplete() const; // Por que o rascunho ainda não pode ser revisado.
    Json lock(const char* category, const std::string& id);
    Json lockedParts(const std::string& rule) const; // Vazia se a regra está toda livre ou toda protegida.
    void addition(int category, const char* hint, const char* why, const Json& value);
    Json sideColumn();
    Json linksForm();
    Json reviewForm();
    Json generationForm();
    Json planForm();
    void permission(const Json& asking);
    Json granted(const Json& asking) const; // IDs que o pedido autoriza para as regras marcadas.
    Json trialForm();
    void explain();
    void forgetTrial();

    const Json& approved() const;
    const Json& people() const; // Indivíduos da cena.
    std::string boundProfile(const std::string& id) const;
    bool inherited(const char* category, const std::string& id) const; // Vista de indivíduo: o valor vem da base.
    bool differs(const char* category, const std::string& id) const;
    std::string removalBlocked(const char* category, const std::string& id) const;
    void remove(const char* category, const std::string& id);
    void touched();
    void applyDraft();
    const std::string& known(const std::string& id, bool line);
    std::string name(const std::string& id, bool line = false); // Sem nome dado pelo autor, o ID curto entre aspas.
    std::string cited(std::string message);
    std::string ignored() const; // O que o jogo não vai usar do que se publica.
    size_t ignoredRules() const;
    void ruleSummary(const Json& rule);
    std::string nameList(const Json& ids, size_t most);
    std::string summary(const Json& rule);
    std::string pathLabel(const Json& path);
    std::string valueLabel(const Json& value);

    bool stepReady(const char* direction) const;
    Json dispatch(Json request, bool silent = false);
    void selectTarget(std::string nextProfile, std::string nextIndividual);
    void loadReview(Json result);
    void loadTrial(const Json& request, Json receipt);
    void refuseAction(const std::string& op, const std::string& code, const Json& refusal = {});
    bool busy() const;
};

} // namespace venn
