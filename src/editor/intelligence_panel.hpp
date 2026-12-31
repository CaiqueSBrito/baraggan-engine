#pragma once

#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace venn {

// Conteúdo da Biblioteca. O chamador transporta as intenções e entrega os recibos.
class IntelligencePanel {
public:
    nlohmann::json draw();
    void reply(const nlohmann::json& request, nlohmann::json result);
    void refuse(std::string message);
    void reset();

private:
    using Json = nlohmann::json;

    struct Field {
        Json path;
        std::string label;
    };

    Json profiles, shown, scope, history, capabilities;
    std::string profile, individual, bindingSubject, trialSubject;
    std::vector<std::string> bindingGroup;
    std::vector<Field> fields;
    std::string fieldPath, fieldValue;
    Json editingPath, changes = Json::array();

    Json review, selectedFields, allFields, diagnostics, trace, publication;
    bool stale = false, sourceStale = false;
    bool reviewFocus = false, canPublish = false, confirmPublication = false;
    std::string diagnosticTitle;

    std::string description, allowed = "{}", extraField, scenario;
    std::int64_t ceiling = 0;
    int route = 0, trialSource = 0;
    int trialPopulation = 1, trialWarmupTicks = 0;
    bool includeDraft = false;
    Json generationFields = Json::array();
    Json plan, job;
    double nextPoll = 0;
    bool jobUncertain = false, pollPaused = false;

    std::string trial, trialIndividual;
    double nextTrialPoll = 0;
    bool pendingTrialPoll = false, trialPollBlocked = false;

    std::string pending, notice, problem;
    bool needList = true, needShow = false, focusProfile = true;

    Json libraryForm();
    Json reviewForm();
    Json generationForm();
    Json diagnosticForm();
    Json dispatch(Json request);
    void selectTarget(std::string nextProfile, std::string nextIndividual);
    void loadFields();
    void loadReview(Json result);
    void loadTrial(const Json& request, Json receipt);
    void refuseAction(const std::string& op, const std::string& code);
    bool busy() const;
};

} // namespace venn
