#include "intelligence_panel.hpp"
#include "intelligence_text.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>

// Coluna da direita: vínculos, geração e revisão.
namespace venn {
using namespace mind;

namespace {
constexpr const char* moods[] = {
#define VENN_MOOD(label, id) label,
#include "../catalog/moods.inc"
#undef VENN_MOOD
};
constexpr const char* categories[] = {"tracos","objetivos","regras"};
constexpr const char* categoryNames[] = {"Traço","Objetivo","Regra"};
constexpr size_t fieldLimit = 16, allowedLimit = 32, descriptionLimit = 2048; // Limites do serviço.

const char* routeName(const std::string& id) { return id == "openrouter" ? "OpenRouter" : id == "openai" ? "OpenAI" : id.c_str(); }

const char* fieldName(std::string_view key) {
    if (key == "acao") return "Ação";
    if (key == "objetivo") return "Objetivo";
    if (key == "prioridade") return "Prioridade";
    if (key == "condicoes") return "Só vale se";
    if (key == "efeitos") return "Efeitos";
    if (key == "alvo") return "Destino ou fala";
    if (key == "ritmo") return "Ritmo";
    if (key == "expressao") return "Expressão";
    if (key == "de") return "Início do horário";
    if (key == "ate") return "Fim do horário";
    if (key == "permanencia") return "Permanência (min)";
    if (key == "percepcao") return "Vai até quem fez";
    if (key == "validade") return "Lembrar por (s)";
    if (key == "peso") return "Peso";
    if (key == "curva") return "Curva";
    if (key == "fatores") return "Peso do traço";
    return "";
}

// Parte de um caminho do documento que o rascunho também usa: categoria, nome e campo.
Json localPath(const Json& path) {
    size_t from = 0;
    if (path.size() > 3 && path[1] == "perfis") from = 3;
    else if (path.size() > 4 && path[1] == "individuos" && path[3] == "ajuste") from = 4;
    else return Json::array();
    return Json(Json::array_t(path.begin()+std::ptrdiff_t(from),path.end()));
}

bool overlaps(const Json& a, const Json& b) { return startsWith(a,b) || startsWith(b,a); }

// A geração pode escrever esta parte de alguma regra.
bool asks(const Json& asking, const char* part) {
    return std::ranges::any_of(asking,[&](const Json& path) { return path[0] == "regras" && (path.size() == 2 || path[2] == part); });
}

void include(Json& list, const Json& item) { if (!includes(list,item)) list.push_back(item); }
} // namespace

std::string IntelligencePanel::pathLabel(const Json& path) {
    const auto local = localPath(path);
    const auto& shortened = local.empty() ? path : local;
    if (shortened.empty()) return {};
    const auto& category = text(shortened[0]);
    if (category == "conhecimento") return "Fatos conhecidos";
    for (size_t i = 0; i < std::size(categories); ++i)
        if (category == categories[i] && shortened.size() > 1) {
            auto label = std::string(categoryNames[i])+" “"+text(shortened[1])+"”";
            if (path.size() == 3 && local.empty())
                for (const auto& [key,part] : ruleParts) if (path[2] == key) label += std::string(" · ")+part;
            return label;
        }
    if (path.size() > 2 && path[1] == "individuos") return name(text(path[2]))+(path.size() > 3 && path[3] == "ajuste" ? ": ajustes" : ": perfil");
    if (path.size() > 2 && path[1] == "perfis") return "Perfil “"+text(path[2])+"”";
    return "Outros dados";
}

std::string IntelligencePanel::valueLabel(const Json& value) {
    if (value.is_null()) return "nada";
    if (value.is_boolean()) return value == true ? "sim" : "não";
    if (value.is_number_integer()) return value.dump();
    if (value.is_number()) return amount(value.get<double>());
    if (value.is_string()) {
        const auto& id = text(value);
        if (id.empty()) return "vazio";
        if (id == "linear") return "Linear";
        if (id == "quadratica") return "Quadrática";
        if (id == "pedido_ajuda") return "Pedido de ajuda";
        if (const char* known = capabilityName(id); *known) return known;
        if (includes(member(scope,"lines"),value) || !known(id,true).empty()) return name(id,true);
        return id.find('/') == id.npos ? id : name(id);
    }
    if (value.is_array() && !value.empty()) {
        std::string result;
        for (const auto& item : value) result += (result.empty() ? "" : ", ")+valueLabel(item);
        return result;
    }
    return value.empty() ? "nada" : "vários valores";
}

nlohmann::json IntelligencePanel::sideColumn() {
    constexpr const char* names[Sides] = {"Vínculos","Gerar","Revisão","Ensaio"};
    float widest = 0;
    for (const char* entry : names) widest = std::max(widest,ui::buttonWidth(entry));
    const float gap = ui::px(2), room = ImGui::GetContentRegionAvail().x;
    const int columns = widest*float(Sides)+gap*float(Sides-1) <= room ? int(Sides) : 2;
    const float wide = std::floor((room-gap*float(columns-1))/float(columns));
    for (int i = 0; i < Sides; ++i) {
        if (i%columns) ImGui::SameLine(0,gap);
        if (ui::choice(names[i],side == i,{wide,0})) {
            side = i;
            if (i == Generate) needRoutes = true; // A tarifa pode ter mudado no disco.
        }
        if (i == Review && !review.is_null()) {
            const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddCircleFilled({high.x-ui::px(7),low.y+ui::px(7)},ui::px(3),ImGui::GetColorU32(ui::accent));
        }
    }
    ImGui::Separator();

    Json action;
    ImGui::PushID(side);
    if (ImGui::BeginChild("##tarefa")) {
        if (side == Links) action = linksForm();
        else if (side == Generate) action = generationForm();
        else if (side == Review) action = reviewForm();
        else action = trialForm();
    }
    ImGui::EndChild();
    ImGui::PopID();
    return action;
}

nlohmann::json IntelligencePanel::linksForm() {
    const auto& present = people();
    if (present.empty()) {
        soft("A cena aberta não tem personagens. Abra o mundo ou a casa em que eles estão.");
        return {};
    }
    soft("Marque os personagens da cena e escolha o que fazer. A mudança passa pela Revisão.");
    if (present.size() > 12) searchField(groupQuery);
    else groupQuery.clear();

    const auto& style = ImGui::GetStyle();
    const float foot = 2*(ImGui::GetFrameHeight()+style.ItemSpacing.y)+style.ItemSpacing.y;
    if (ImGui::BeginChild("##personagens",{0,std::max(ImGui::GetFrameHeight()*4,ImGui::GetContentRegionAvail().y-foot)}))
        for (const auto& entry : present) {
            const auto& id = text(entry);
            const auto shownName = name(id);
            if (!matches(shownName,groupQuery) && !matches(id,groupQuery)) continue;
            const auto bound = boundProfile(id);
            tick(shownName+(bound.empty() ? "  ·  sem perfil" : "  ·  "+bound),group,entry,id);
        }
    ImGui::EndChild();

    Json joining = Json::array(), leaving = Json::array();
    for (const auto& id : group) {
        const auto bound = boundProfile(text(id));
        if (bound != profile) joining.push_back(id);
        if (!bound.empty()) leaving.push_back(id);
    }
    const bool ready = !busy() && !revision.is_null();
    const auto join = profile.empty() ? std::string("Vincular") : "Vincular a “"+profile+"”";
    // O nome pode não caber no botão; a dica o repete inteiro.
    const bool fits = ui::buttonWidth(join.c_str()) <= ImGui::GetContentRegionAvail().x;
    if (button(fits ? join.c_str() : "Vincular ao perfil escolhido",ready && !profile.empty() && !joining.empty(),true))
        return {{"op","bind"},{"profile",profile},{"individuals",std::move(joining)},{"revision",revision}};
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",group.empty() ? "Marque ao menos um personagem." : profile.empty() ? "Crie ou escolha um perfil." :
                               joining.empty() ? "Os marcados já usam este perfil." : join.c_str());
    if (button("Desvincular",ready && !leaving.empty()))
        return {{"op","bind"},{"profile",nullptr},{"individuals",std::move(leaving)},{"revision",revision}};
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",group.empty() ? "Marque ao menos um personagem." : leaving.empty() ? "Os marcados não têm perfil." :
                               "Sem perfil, o personagem volta a depender só dos blueprints.");
    return {};
}

nlohmann::json IntelligencePanel::reviewForm() {
    if (review.is_null()) {
        soft("Nada em revisão. Mude o perfil, os vínculos ou gere uma proposta: o antes e o depois aparecem aqui e nada é gravado sem a sua aprovação.");
        return {};
    }
    const auto& proposal = review.at("proposal");
    const auto& kind = text(proposal,"kind");
    const auto& owner = text(proposal,"profile");
    const auto& who = member(proposal,"individual");
    ui::group(kind == "bind" ? "Vínculo" : kind == "generated" ? "Proposta gerada" : "Mudanças do rascunho");
    if (kind == "bind") wrap((owner.empty() ? "Deixam de usar um perfil: " : "Passam a usar “"+owner+"”: ")+
                             (who.is_array() ? nameList(who,8) : name(text(who))));
    else wrap(who.is_string() ? "Ajuste de "+name(text(who))+" no perfil “"+owner+"”" : "Base do perfil “"+owner+"”: vale para todos que o usam");
    if (stale) warn("Os perfis mudaram depois desta prévia. Descarte-a e prepare outra; o rascunho continua no centro.");

    const auto& diff = member(review,"diff");
    const auto& edits = member(proposal,"changes");
    const auto line = [this](const Json& change, size_t skip) {
        const auto &before = member(change,"before"), &after = member(change,"after");
        if (before.is_null() && after.is_null()) return;
        const auto path = localPath(member(change,"field"));
        std::string label;
        for (size_t i = skip; i < path.size(); ++i) {
            const auto& key = text(path[i]);
            if (key == "execucao" || key == "horario") continue;
            const bool trait = i > 0 && path[i-1] == "fatores";
            const char* known = trait ? "" : fieldName(key);
            label += (label.empty() ? "" : " · ")+(*known ? std::string(known) : key);
        }
        const auto shownChange = before.is_null() ? valueLabel(after)+" (novo)" : valueLabel(before)+"  →  "+(after.is_null() ? "retirado" : valueLabel(after));
        wrap(label.empty() ? shownChange : label+": "+shownChange);
    };
    for (const auto& edit : edits) {
        const auto& path = member(edit,"field");
        const auto& value = member(edit,"value");
        ImGui::PushID(path.dump().c_str());
        if (allFields.size() > 1) tick(pathLabel(path),selectedFields,path);
        else {
            ImGui::PushFont(ui::type.bold);
            wrap(pathLabel(path));
            ImGui::PopFont();
        }
        ImGui::Indent(ui::px(24));
        if (value.is_null()) soft(who.is_string() ? "O ajuste sai e volta a valer a base." : "Será retirado do perfil.");
        else {
            if (value.is_object() && path.size() == 2) ruleSummary(value);
            for (const auto& change : diff) if (startsWith(localPath(member(change,"field")),path)) line(change,path.size());
        }
        ImGui::Unindent(ui::px(24));
        ImGui::PopID();
    }
    // Vínculos e o que mais mudou fora dos campos da proposta.
    for (const auto& change : diff) {
        const auto& full = member(change,"field");
        const auto path = localPath(full);
        if (std::ranges::any_of(allFields,[&](const Json& own) { return startsWith(path,own); })) continue;
        const auto &before = member(change,"before"), &after = member(change,"after");
        if (path.empty() && before.is_object() == after.is_object() && (before.is_string() || after.is_string()))
            wrap(pathLabel(full)+": "+(before.is_null() ? "nenhum" : text(before))+"  →  "+(after.is_null() ? "nenhum" : text(after)));
        else if (!path.empty()) {
            wrap(pathLabel(full));
            ImGui::Indent(ui::px(24));
            line(change,2);
            ImGui::Unindent(ui::px(24));
        }
    }
    if (diff.empty()) soft("Nada muda em relação ao que já foi aprovado.");
    else {
        const auto& affected = member(member(review,"affected"),"individuals");
        soft(affected.empty() ? "Nenhum personagem muda de comportamento." : "Muda o comportamento de "+nameList(affected,6)+".");
    }

    const bool subset = selectedFields.size() != allFields.size();
    const bool ready = !stale && !busy() && !diff.empty() && (!subset || !selectedFields.empty());
    const auto partial = "Aprovar "+std::to_string(selectedFields.size())+" de "+std::to_string(allFields.size());
    ImGui::Dummy({0,ui::px(4)});
    if (button(subset ? partial.c_str() : allFields.size() > 1 ? "Aprovar tudo" : "Aprovar",ready,true)) {
        if (!subset) return {{"op","apply"},{"proposal",proposal}};
        applySelection = true; // O serviço refaz a proposta só com os marcados; a aprovação vai em seguida.
        return {{"op","select"},{"proposal",proposal},{"fields",selectedFields}};
    }
    if (button("Descartar proposta",!busy())) {
        review = nullptr;
        stale = false;
        return {};
    }
    if (!advanced("revisao")) return {};
    if (button("Validar proposta",!stale && !busy())) return {{"op","validate"},{"proposal",proposal}};
    if (button("Comparar com o publicado",!stale && !busy())) return {{"op","compare"},{"proposal",proposal},{"source","published"}};
    namedValue(review,"proposal","Proposta");
    namedValue(review,"affected","Afetados");
    namedValue(review,"published","Diferenças para o pacote publicado");
    return {};
}

// O que uma regra gerada pode usar. O que não estiver marcado não é oferecido ao serviço da rota.
void IntelligencePanel::permission(const Json& asking) {
    if (capabilities.is_null()) return soft("Carregando o que uma regra pode usar...");
    struct Group { const char *category, *part, *title; };
    constexpr Group groups[] = {{"acoes","acao","Ações permitidas"},{"condicoes","condicoes","Condições permitidas"},
                                {"efeitos","efeitos","Efeitos permitidos"}};
    if (permitted.empty()) {
        for (const auto& group : groups) permitted[group.category] = Json::array();
        permitted["alvos"] = permitted["expressoes"] = Json::array();
        for (const auto& entry : capabilities)
            if (const auto& category = text(entry,"category"); category == "acoes" || category == "condicoes")
                permitted[category].push_back(member(entry,"id"));
    }
    for (const auto& group : groups) {
        if (!asks(asking,group.part)) continue;
        ui::group(group.title);
        for (const auto& entry : capabilities) {
            if (text(entry,"category") != group.category) continue;
            const auto& id = text(entry,"id");
            const char* given = capabilityName(id);
            tick(*given ? given : id,permitted[group.category],entry.at("id"),text(entry,"limit"));
        }
    }
    if (!asks(asking,"execucao")) return;
    if (asks(asking,"efeitos") && includes(permitted["efeitos"],"npc.expressao")) {
        ui::group("Expressões permitidas");
        for (const char* entry : moods) tick(entry,permitted["expressoes"],entry);
    }
    auto& targets = permitted["alvos"];
    const auto section = [&](const char* title, const char* key, bool line, const char* none) {
        const auto& options = member(scope,key);
        ui::group(title);
        if (!line) tick("Pedido de ajuda",targets,"pedido_ajuda");
        if (options.empty()) return soft(none);
        ImGui::PushID(key);
        if (options.size() > 12) searchField(filter);
        const float row = ImGui::GetFrameHeightWithSpacing();
        if (ImGui::BeginChild("##alvos",{0,row*float(std::min<size_t>(options.size(),6))}))
            for (const auto& entry : options) {
                const auto& id = text(entry);
                const auto shownName = name(id,line);
                if (options.size() <= 12 || matches(shownName,filter) || matches(id,filter)) tick(shownName,targets,entry,id);
            }
        ImGui::EndChild();
        ImGui::PopID();
    };
    const auto actions = granted(asking)["acoes"];
    if (includes(actions,"npc.andar"))
        section("Destinos permitidos","places",false,"Os personagens deste perfil não têm lugares em comum.");
    if (includes(actions,"npc.falar"))
        section("Falas permitidas","lines",true,"Os personagens deste perfil não têm falas em comum.");
    if (targets.size() > allowedLimit) warn("Escolha até "+std::to_string(allowedLimit)+" destinos e falas.");
}

nlohmann::json IntelligencePanel::granted(const Json& asking) const {
    const auto taken = [&](const char* category, const char* part) {
        const auto& list = member(permitted,category);
        return list.is_array() && asks(asking,part) ? list : Json::array();
    };
    Json allowed{{"acoes",taken("acoes","acao")},{"condicoes",taken("condicoes","condicoes")},{"efeitos",taken("efeitos","efeitos")},
                 {"alvos",taken("alvos","execucao")},{"expressoes",Json::array()}};
    if (includes(allowed["efeitos"],"npc.expressao")) allowed["expressoes"] = taken("expressoes","execucao");
    // Uma parte gerada sozinha precisa combinar com o que a regra mantém: ação, horário e expressão.
    const auto& rules = member(approved(),"regras");
    bool timed = asks(asking,"execucao");
    for (const auto& path : asking) {
        if (path.size() != 3) continue;
        const auto& rule = member(rules,text(path[1]).c_str());
        timed |= member(rule,"execucao").contains("horario");
        if (path[2] != "execucao") continue;
        const auto keeps = [&](const char* part) { return !includes(asking,{"regras",path[1],part}); };
        if (keeps("acao")) include(allowed["acoes"],member(rule,"acao"));
        if (keeps("condicoes") && includes(member(rule,"condicoes"),"relogio.entre")) include(allowed["condicoes"],"relogio.entre");
        if (keeps("efeitos") && includes(member(rule,"efeitos"),"npc.expressao"))
            if (const auto& mood = member(member(rule,"execucao"),"expressao"); mood.is_string()) include(allowed["expressoes"],mood);
    }
    if (!timed) std::erase(allowed["condicoes"].get_ref<Json::array_t&>(),Json("relogio.entre"));
    // Um destino marcado antes de a ação ser desmarcada não segue no pedido.
    const bool walks = includes(allowed["acoes"],"npc.andar"), speaks = includes(allowed["acoes"],"npc.falar");
    std::erase_if(allowed["alvos"].get_ref<Json::array_t&>(),[&](const Json& target) {
        return includes(member(scope,"lines"),target) ? !speaks : !walks;
    });
    for (const char* category : {"tracos","objetivos"}) {
        auto& names = allowed[category] = Json::array();
        const auto& own = member(includeDraft ? draft : approved(),category);
        for (auto it = own.begin(); it != own.end(); ++it) names.push_back(it.key());
        for (const auto& entry : asking) if (entry[0] == category) include(names,entry[1]);
        if (names.size() > allowedLimit) names.erase(names.begin()+std::ptrdiff_t(allowedLimit),names.end());
    }
    return allowed;
}

nlohmann::json IntelligencePanel::planForm() {
    ui::group("Conferir antes de enviar");
    wrap("Nada foi enviado ainda. Confirmar pode gastar até a reserva máxima e não muda o perfil: a proposta vem para a Revisão.");
    const auto row = [](const char* label, const std::string& value) {
        field(label);
        ImGui::AlignTextToFramePadding();
        wrap(value);
    };
    row("Rota",routeName(text(plan,"route")));
    row("Modelo",text(plan,"model"));
    row("Enviado para",text(member(plan,"destination"),"host"));
    row("Por tentativa",dollars(member(plan,"reservation")));
    row("Reserva máxima",dollars(member(plan,"max_reserved")));
    row("Seu teto",dollars(member(plan,"ceiling")));
    if (const auto& attempts = member(plan,"max_attempts"); attempts.is_number()) row("Tentativas","até "+attempts.dump());
    std::string asked;
    for (const auto& path : member(plan,"selectors")) asked += (asked.empty() ? "" : ", ")+pathLabel(path);
    row("Pode propor",asked);
    if (button("Confirmar envio",!text(plan,"token").empty(),true)) {
        auto token = text(plan,"token");
        plan = job = nullptr;
        return {{"op","generate"},{"token",std::move(token)}};
    }
    if (button("Voltar sem enviar")) {
        plan = nullptr;
        return {};
    }
    if (advanced("plano")) valueTree("Plano",plan);
    return {};
}

nlohmann::json IntelligencePanel::generationForm() {
    const auto& state = text(job,"state");
    if (const char* line = jobState(state); *line) soft(line);
    if (jobUncertain) warn("Não foi possível confirmar se o envio saiu. Consulte antes de enviar outro.");
    if (!job.is_null()) {
        const auto& result = member(job,"result");
        const auto& code = text(result,"code").empty() ? text(job,"code") : text(result,"code");
        if (state == "failed" && !code.empty()) warn("Motivo: "+std::string(recovery(code)));
        if (const auto& spent = member(result,"provenance"); !spent.empty() && advanced("lote")) valueTree("Envio",spent);
    }
    if (busy()) {
        if (pollPaused && button("Consultar de novo")) {
            pollPaused = false;
            return {{"op","poll"}};
        }
        if (button("Cancelar geração")) return {{"op","cancel"}};
        return {};
    }
    if (!shown.is_object()) {
        soft("Crie ou escolha um perfil para gerar uma proposta.");
        return {};
    }
    if (plan.is_object()) return planForm();

    soft(individual.empty() ? "Propõe mudanças para a base de “"+profile+"”." : "Propõe mudanças só para "+name(individual)+".");
    field("Rota");
    if (ui::beginCombo("##rota",routeName(route))) {
        std::string next;
        for (const auto& entry : routes)
            if (const auto& id = text(entry,"id"); option(routeName(id),id,id == route)) next = id;
        if (!next.empty()) route = std::move(next);
        ImGui::EndCombo();
    }
    bool keyed = false, priced = false;
    if (const auto at = std::ranges::find_if(routes,[this](const Json& entry) { return text(entry,"id") == route; }); at != routes.end()) {
        keyed = member(*at,"key") == true;
        priced = member(*at,"tariff") == true;
        if (!keyed) warn("A chave do "+std::string(routeName(route))+" não está nesta sessão. Feche o editor, defina a variável "+
                         text(*at,"variable")+" e abra de novo.");
        if (!priced) warn("Falta uma tarifa vigente do "+std::string(routeName(route))+" em ~/.config/baraggan/inteligencia-tarifas.json.");
    }
    ui::group("O que você quer mudar");
    ImGui::InputTextMultiline("##descricao",description.data(),description.capacity()+1,{-FLT_MIN,ImGui::GetTextLineHeight()*5+ui::px(8)},
                              ImGuiInputTextFlags_CallbackResize,resizeText,&description);
    ImGui::SetItemTooltip("Ex.: ela fica mais cautelosa e volta para o quarto depois das 22h.");
    field("Teto (US$)");
    decimalField("##teto",ceiling,0,1000,4,ui::px(90));
    ImGui::SetItemTooltip("O máximo que este envio pode gastar, somadas as tentativas.");

    ui::group("O que a geração pode propor");
    const auto& approvedNow = approved();
    const auto drafted = [this](const Json& path) {
        return includeDraft && std::ranges::any_of(changes,[&](const Json& change) { return overlaps(change.at("field"),path); });
    };
    const auto barred = [&](const Json& path) {
        for (const auto& own : member(shown,"protected")) if (overlaps(own,path)) return "Protegido pelo cadeado.";
        return drafted(path) ? "Já está no seu rascunho." : "";
    };
    Json asking = Json::array(); // Só o que está na lista, marcado e livre.
    const auto offer = [&](const Json& path, const char* added) {
        const char* why = barred(path);
        ImGui::PushID(path.dump().c_str());
        ImGui::BeginDisabled(*why);
        Json none = Json::array();
        tick(pathLabel(path)+added+(*why ? std::string("  ·  ")+why : std::string{}),*why ? none : generationFields,path);
        ImGui::EndDisabled();
        ImGui::PopID();
        if (!*why && includes(generationFields,path)) asking.push_back(path);
    };
    for (const char* category : categories)
        for (auto it = member(approvedNow,category).begin(); it != member(approvedNow,category).end(); ++it) {
            const Json path{category,it.key()};
            const Json locked = std::string_view(category) == "regras" ? lockedParts(it.key()) : Json::array();
            if (locked.empty() || locked.size() == std::size(ruleParts) || drafted(path)) offer(path,"");
            else for (const auto& [part,label] : ruleParts) if (!includes(locked,part)) offer({category,it.key(),part},"");
        }
    const Json asked = generationFields;
    for (const auto& path : asked)
        if (path.size() == 2 && !member(approvedNow,text(path[0]).c_str()).contains(text(path[1]))) offer(path,"  ·  novo");

    ImGui::PushID("campo_novo");
    const float gap = ImGui::GetStyle().ItemSpacing.x, kindWidth = ui::px(110);
    ImGui::SetNextItemWidth(kindWidth);
    ui::combo("##tipo",&extraKind,categoryNames);
    ImGui::SameLine();
    const float wide = ui::buttonWidth("Incluir");
    bool confirm = inputText("##nome","Nome novo",extraField,std::max(ui::px(60),ImGui::GetContentRegionAvail().x-wide-gap),ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const auto id = trimmed(extraField);
    const Json path{categories[extraKind],id};
    const char* refused = id.empty() ? "Escreva o nome que a geração vai criar." : id.find_first_of("/\\") != id.npos ? "O nome não pode ter barras." :
                          includes(generationFields,path) || member(approvedNow,categories[extraKind]).contains(id) ? "Esse nome já está na lista." : "";
    confirm |= ui::act("Incluir",refused,"Deixar a geração criar este item",wide);
    if (confirm && !*refused) {
        generationFields.push_back(path);
        extraField.clear();
    }
    ImGui::PopID();

    if (!changes.empty()) {
        if (tick("Considerar o meu rascunho",includeDraft)) includeDraft = !includeDraft;
        if (includeDraft) soft("As suas mudanças vão junto e não podem ser trocadas pela geração.");
    } else includeDraft = false;

    const bool writesRules = std::ranges::any_of(asking,[](const Json& entry) { return entry[0] == "regras"; });
    if (writesRules) permission(asking);
    Json allowed = writesRules ? granted(asking) : Json::object();

    const auto microUsd = std::llround(ceiling*1e6);
    std::string why;
    if (trimmed(description).empty()) why = "Descreva o que quer mudar.";
    else if (description.size() > descriptionLimit) why = "A descrição passou do tamanho aceito. Encurte-a.";
    else if (asking.empty()) why = "Marque ao menos um item que a geração pode propor.";
    else if (asking.size() > fieldLimit) why = "Marque até "+std::to_string(fieldLimit)+" itens.";
    else if (asks(asking,"acao") && allowed["acoes"].empty()) why = "Permita ao menos uma ação para a regra.";
    else if (asks(asking,"execucao") && allowed["alvos"].empty()) why = "Permita ao menos um destino ou uma fala para a regra.";
    else if (writesRules && allowed["alvos"].size() > allowedLimit) why = "Há destinos e falas demais.";

    // O custo é consultado quando o pedido para de mudar, nunca a cada quadro.
    Json wanted;
    if (why.empty()) {
        wanted = {{"profile",profile},{"individual",subject(individual)},{"route",route},{"description",trimmed(description)},
                  {"fields",std::move(asking)},{"allowed",std::move(allowed)},{"revision",revision}};
        if (includeDraft && !changes.empty()) wanted["draft"] = changes;
    }
    if (wanted != sizing) {
        sizing = std::move(wanted);
        estimate = nullptr;
        sizingProblem.clear();
        sizingAt = ImGui::GetTime()+.6;
    }
    sizingDue = priced && !sizing.is_null() && estimate.is_null() && sizingProblem.empty();

    ImGui::Dummy({0,ui::px(4)});
    if (estimate.is_object()) {
        const auto attempt = estimate.value("attempt",std::int64_t(0)), maximum = estimate.value("maximum",std::int64_t(0));
        soft("Custo máximo: "+dollars(maximum)+" (até "+counted(estimate.value("max_attempts",size_t(1)),"tentativa","tentativas")+")");
        if (microUsd > 0 && microUsd < attempt)
            why = "O teto não cobre nem uma tentativa, que pode custar "+dollars(attempt)+". Aumente o teto ou reduza o pedido.";
        else if (microUsd > 0 && microUsd < maximum) soft("O seu teto cobre só "+counted(size_t(microUsd/attempt),"tentativa","tentativas")+".");
    } else if (!sizingProblem.empty()) warn(sizingProblem);
    else if (sizingDue) soft("Calculando o custo máximo...");
    if (why.empty() && microUsd <= 0) why = "Defina o teto em dólares.";
    if (!why.empty()) soft(why);
    if (!button("Preparar envio",why.empty() && keyed && priced,true)) return {};
    Json action{{"op","plan"},{"max_cost_microusd",microUsd}};
    action.update(sizing);
    return action;
}

} // namespace venn
