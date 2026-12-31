#include "intelligence_panel.hpp"
#include "intelligence_text.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <algorithm>
#include <cfloat>
#include <map>
#include <tuple>

// Ensaio local de um perfil e a explicação da decisão em frases.
namespace venn {
using namespace mind;

namespace {
constexpr int tickRate = 60, longestTrial = 60; // Passos por segundo e segundos aceitos pelo palco.
constexpr size_t momentLimit = 40;

std::string because(const Json& rule) {
    const auto& reason = text(rule,"reason");
    const auto& condition = text(rule,"condition");
    if (reason == "condition_false") {
        if (condition == "relogio.entre") return "estava fora do horário dela";
        if (condition == "npc.andando") return "o personagem não estava andando";
        if (condition == "pessoa.estado") return "o corpo do personagem não conseguia andar";
        return "uma condição não valia";
    }
    if (reason == "condition_unknown")
        return condition == "relogio.entre" ? "a cena não tinha relógio para conferir o horário" : "não dava para conferir uma condição";
    if (reason == "physical") return "o corpo do personagem estava fora do controle dele";
    if (reason == "reserved") return "a cena já usava o personagem em outra coisa";
    if (reason == "explicit") return "um blueprint comandava o personagem";
    if (reason == "missing_binding") return "ela ainda não tem destino nem fala";
    if (reason == "target_unavailable") return "o destino ou a fala não estava disponível";
    if (reason == "navigation_unavailable") return "o personagem não tinha como andar até lá";
    if (reason == "capability_unavailable") return "o personagem não podia fazer essa ação";
    if (reason == "state_unavailable") return "um traço estava sem valor válido";
    if (reason == "observation_missing") return "ele não percebeu nenhum pedido de ajuda";
    if (reason == "observation_expired") return "o pedido de ajuda percebido já era antigo";
    if (reason == "path_blocked") return "o caminho estava bloqueado";
    if (reason == "destination_unreachable") return "não havia caminho até o destino";
    if (reason == "stay_finished") return "ele já tinha ficado lá pelo tempo pedido";
    return "ela não podia valer naquele momento";
}

std::string lost(const Json& rule, const Json& winner) {
    const auto compared = [&](const char* key) { return " ("+member(rule,key).dump()+" contra "+member(winner,key).dump()+")"; };
    if (member(rule,"goal_priority") != member(winner,"goal_priority"))
        return "o objetivo dela tem prioridade menor"+compared("goal_priority");
    if (member(rule,"rule_priority") != member(winner,"rule_priority"))
        return "a prioridade dela é menor"+compared("rule_priority");
    const double own = rule.value("score",0.), best = winner.value("score",0.);
    if (own < best) return "os traços a favorecem menos ("+amount(own)+" contra "+amount(best)+")";
    if (own > best) return "a vantagem dela era pequena demais para trocar de regra no meio";
    return "empatou em tudo e perdeu pela ordem do nome";
}

std::string clock(const Json& entry) { return decimal(entry.value("tick",0.)/tickRate,1)+" s"; }

using Weighed = std::map<std::string,Json>; // Última avaliação de cada regra antes da decisão.

// O resultado numa frase: a regra escolhida diante da rival mais forte.
std::string won(const std::string& id, const Weighed& weighed) {
    const auto start = "Escolheu “"+id+"”";
    const auto winner = weighed.find(id);
    if (winner == weighed.end()) return start+".";
    if (weighed.size() == 1) return start+": é a única regra do perfil.";
    const auto strength = [](const Json& rule) {
        return std::tuple(rule.value("goal_priority",0),rule.value("rule_priority",0),rule.value("score",0.));
    };
    const Weighed::value_type* rival = nullptr;
    for (const auto& entry : weighed)
        if (entry.first != id && text(entry.second,"reason") == "eligible" && (!rival || strength(entry.second) > strength(rival->second)))
            rival = &entry;
    if (!rival) return start+": era a única que valia.";
    const auto [goal,priority,score] = strength(winner->second);
    const auto [otherGoal,otherPriority,otherScore] = strength(rival->second);
    if (goal != otherGoal) return start+": o objetivo dela tem a maior prioridade.";
    if (priority != otherPriority) return start+": a prioridade dela é a maior.";
    if (score > otherScore) return start+": os traços a favoreciam mais que “"+rival->first+"”.";
    if (score < otherScore) return start+": a vantagem de “"+rival->first+"” era pequena demais para trocar.";
    return start+": empatou com “"+rival->first+"” e venceu pela ordem do nome.";
}

std::string idle(const Weighed& weighed) {
    const auto missing = std::ranges::count_if(weighed,[](const auto& entry) { return text(entry.second,"reason") == "missing_binding"; });
    if (size_t(missing) == weighed.size())
        return "Não decidiu nada: nenhuma regra tem destino nem fala. Escolha-os no perfil, aprove e ensaie de novo.";
    if (weighed.size() == 1) return "Não decidiu nada: “"+weighed.begin()->first+"” não valeu porque "+because(weighed.begin()->second)+".";
    return "Não decidiu nada: nenhuma regra valeu."+(missing ? " Sem destino nem fala: "+counted(size_t(missing),"regra","regras")+"." : std::string{});
}
} // namespace

void IntelligencePanel::forgetTrial() {
    trace = trialNotes = nullptr;
    moments.clear();
    verdict.clear();
    trialProblem.clear();
}

void IntelligencePanel::explain() {
    Weighed weighed;
    bool decided = false;
    std::string previous;
    const auto add = [&](std::string title, std::vector<std::string> lines) {
        if (moments.size() < momentLimit) moments.push_back({std::move(title),std::move(lines)});
    };
    for (const auto& entry : member(trace,"entries")) {
        const auto& kind = text(entry,"kind");
        const auto& data = member(entry,"data");
        const auto& rule = text(data,"rule");
        if (kind == "rule") weighed[rule] = data;
        else if (kind == "decision") {
            std::vector<std::string> lines;
            const auto winner = weighed.find(rule);
            if (!decided && !rule.empty()) {
                decided = true;
                verdict = won(rule,weighed);
            } else if (!decided && !weighed.empty()) verdict = idle(weighed);
            if (member(data,"held") == true) lines.push_back("Continuou nela: a vantagem da outra não bastou para trocar.");
            for (const auto& [id,seen] : weighed) {
                if (id == rule) continue;
                const bool valid = text(seen,"reason") == "eligible";
                lines.push_back("“"+id+"” não valeu: "+(valid && winner != weighed.end() ? lost(seen,winner->second) : because(seen))+".");
            }
            weighed.clear();
            // Uma decisão igual à anterior não conta outra história.
            std::string story = rule;
            for (const auto& line : lines) story += "\n"+line;
            if (story == previous) continue;
            previous = std::move(story);
            add(clock(entry)+": "+(rule.empty() ? "nenhuma regra valeu" : "escolheu “"+rule+"”"),std::move(lines));
        } else if (kind == "result") {
            const auto& phase = text(data,"phase");
            if (phase == "completed") add(clock(entry)+": terminou “"+rule+"”",{});
            else if (phase == "failed") add(clock(entry)+": não conseguiu cumprir “"+rule+"”",{"Motivo: "+because(data)+"."});
            else if (phase == "interrupted") add(clock(entry)+": interrompeu “"+rule+"”",{});
        }
    }
}

nlohmann::json IntelligencePanel::trialForm() {
    const auto& present = people();
    if (present.empty()) {
        soft("A cena aberta não tem personagens para ensaiar.");
        return {};
    }
    soft("Roda a cena à parte, sem gravar nada, e conta o que o personagem decidiu.");
    const bool idle = trial.empty();
    ImGui::BeginDisabled(!idle);
    field("Personagem");
    if (ui::beginCombo("##personagem",trialSubject.empty() ? "Escolher..." : name(trialSubject).c_str(),ImGuiComboFlags_HeightLarge)) {
        std::string next;
        for (const auto& entry : present) {
            const auto& id = text(entry);
            const auto bound = boundProfile(id);
            if (option(name(id)+(bound.empty() ? "  ·  sem perfil" : "  ·  "+bound),id,id == trialSubject)) next = id;
        }
        if (!next.empty() && next != trialSubject) {
            trialSubject = std::move(next);
            forgetTrial();
        }
        ImGui::EndCombo();
    }
    constexpr const char* stages[] = {"Vista atual da cena","Arquivo do projeto"};
    field("Cenário");
    ui::combo("##cenario",&trialStage,stages);
    if (trialStage == 0) {
        field("Começar às");
        inputText("##hora","hora da cena",trialHour,ui::px(110));
        ImGui::SetItemTooltip("Horário no formato HH:MM. Vazio usa a hora da cena.");
        field("Duração (s)");
        ImGui::SliderInt("##duracao",&trialSeconds,1,longestTrial,"%d",ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("O jogador fica parado, em pé, sob a câmera da Cena.");
    } else {
        field("Nome");
        inputText("##arquivo","Nome ou caminho do cenário",scenario,ImGui::CalcItemWidth());
        ImGui::SetItemTooltip("Um cenário de ensaio da pasta de cenários do projeto, sem a extensão.");
    }
    constexpr const char* sources[] = {"Perfis aprovados","Proposta em revisão","Pacote publicado"};
    field("Origem");
    ui::combo("##origem",&trialSource,sources);
    ImGui::EndDisabled();

    const bool candidate = trialSource == 1;
    const auto wanted = trimmed(scenario), hour = trimmed(trialHour);
    std::string why, time;
    if (trialSubject.empty()) why = "Escolha um personagem.";
    else if (candidate && review.is_null()) why = "Não há proposta em revisão para ensaiar.";
    else if (candidate && stale) why = "A proposta em revisão ficou velha. Prepare outra.";
    else if (candidate && selectedFields.size() != allFields.size()) why = "Na Revisão, marque todas as mudanças para ensaiar a proposta.";
    else if (trialStage == 1 && wanted.empty()) why = "Escreva o nome do cenário.";
    else if (trialStage == 0 && !hour.empty() && !clockTime(hour,time)) why = "Escreva a hora como 22:15 ou deixe o campo vazio.";
    const auto staged = [&]() -> Json {
        if (trialStage == 1) return wanted;
        auto start = (*standing)();
        if (start.is_null()) {
            trialProblem = "Não há piso livre sob a câmera. Na Cena, leve-a a um cômodo ou ao terreno e ensaie de novo.";
            return {};
        }
        if (!time.empty()) start["hour"] = (time[0]-'0')*10+(time[1]-'0')+((time[3]-'0')*10+(time[4]-'0'))/60.;
        return {{"format",1},{"start",std::move(start)},{"ticks",trialSeconds*tickRate},{"seed",0},{"inputs",Json::array()}};
    };
    const auto request = [&](Json action, Json stage) {
        action["scenario"] = std::move(stage);
        action["source"] = trialSource == 2 ? "published" : candidate ? "candidate" : "approved";
        if (candidate) action["proposal"] = review.at("proposal");
        return action;
    };
    if (idle && !why.empty()) soft(why);
    if (!idle) soft("Em andamento: "+std::string(actionName(trial))+". Você pode continuar editando.");
    if (button("Ensaiar",idle && why.empty(),true)) {
        auto stage = staged();
        if (stage.is_null()) return {};
        trialScenario = std::move(stage);
        return request({{"op","simulate"},{"individual",trialSubject}},trialScenario);
    }
    if (!trialProblem.empty()) warn(trialProblem);

    if (!trace.is_null()) {
        ui::group("O que ele decidiu");
        ImGui::PushFont(ui::type.bold);
        wrap(verdict.empty() ? "Não decidiu nada. Confira se o personagem usa um perfil com regras." : verdict);
        ImGui::PopFont();
        for (const auto& moment : moments) {
            ImGui::PushFont(ui::type.bold);
            wrap(moment.title);
            ImGui::PopFont();
            ImGui::Indent(ui::px(14));
            for (const auto& line : moment.lines) soft(line);
            ImGui::Unindent(ui::px(14));
        }
        if (moments.size() == momentLimit) soft("O ensaio continuou; aqui estão só os primeiros momentos.");
        if (!trialNotes.empty() && ImGui::TreeNodeEx("O ensaio não simula",ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth))
            for (const auto& note : trialNotes) soft(text(note));
    }
    if (!advanced("ensaio")) return {};

    const bool traced = idle && !trace.is_null() && !trialSubject.empty();
    if (button("Conferir a trilha do ensaio",traced)) return {{"op","explain"},{"individual",trialSubject},{"trace",trace}};
    if (button("Repetir o ensaio e comparar",traced && why.empty()))
        return request({{"op","replay"},{"individual",trialSubject},{"trace",trace}},trialScenario);
    ui::group("Escala em CPU");
    soft("A população precisa ser igual ao número de personagens vinculados na cena.");
    field("População");
    if (ImGui::InputInt("##populacao",&trialPopulation)) trialPopulation = std::clamp(trialPopulation,1,1000);
    field("Aquecimento");
    if (ImGui::InputInt("##aquecimento",&trialWarmupTicks)) trialWarmupTicks = std::clamp(trialWarmupTicks,0,120);
    ImGui::SetItemTooltip("Passos de 1/60 s antes da medida; precisa ser menor que o ensaio.");
    if (button("Medir escala",idle && why.empty())) {
        auto stage = staged();
        if (stage.is_null()) return {};
        return request({{"op","bench"},{"population",trialPopulation},{"warmup_ticks",trialWarmupTicks}},std::move(stage));
    }
    ui::group("Conferência");
    if (button("Validar os perfis aprovados")) return {{"op","validate"}};
    if (button("Conferir o pacote publicado")) return {{"op","check"}};
    if (button("Comparar aprovado e publicado")) return {{"op","compare"},{"source","published"}};
    if (diagnostics.is_null()) return {};
    ui::group(diagnosticTitle.c_str());
    const auto& error = text(member(member(diagnostics,"report"),"error"),"code");
    if (error == "replay_divergence") warn("A repetição saiu diferente. A primeira diferença está no relatório.");
    else if (error == "identity_mismatch") warn("A trilha é de outro cenário ou de outra versão dos perfis.");
    else if (error == "trace_incomplete") warn("A trilha está incompleta. Ensaie de novo.");
    valueTree("Relatório",diagnostics);
    return {};
}

} // namespace venn
