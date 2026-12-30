#include "life_panel.hpp"
#include "../ui/editor_ui.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <random>
#include <vector>

namespace venn {
namespace {

using Json = nlohmann::json;
using namespace ui;

constexpr int kHours = 24;
constexpr int kLivelyPeople = 40, kLivelyCars = 10; // Valores de "Dar vida ao bairro".

// Arredonda para a casa decimal que o Studio grava.
double rounded(double value, double scale) { return std::round(value*scale)/scale; }

// Valor do campo no rascunho; sem ele, o padrão de options.range.
double current(const Json& life, const Json& options, const char* field) {
    return life.contains(field) ? life.at(field).get<double>() : options.at("range").at(field).at(0).get<double>();
}

} // namespace

bool LifePanel::district(Json& life, const Json& saved, const Json& options, bool& ended) {
    if (!section("Vida do bairro")) return false;
    bool changed = false;
    const bool alive = current(life,options,"people") > 0 || current(life,options,"cars") > 0;
    if (ImGui::Button(alive ? "Tirar a vida" : "Dar vida ao bairro",{-1,0})) {
        life["people"] = alive ? 0 : kLivelyPeople;
        life["cars"] = alive ? 0 : kLivelyCars;
        changed = ended = true;
    }
    ImGui::SetItemTooltip("%s", alive ? "Tira as pessoas e os carros. Ruas, comércios e horários ficam como estão."
                                      : "Põe 40 pessoas e 10 carros nas ruas, nas horas do padrão.");

    auto count = [&](const char* text, const char* key, const char* help) {
        ImGui::PushID(key);
        const Json& range = options.at("range").at(key);
        const int before = saved.contains(key) ? saved.at(key).get<int>() : range.at(0).get<int>();
        int value = int(current(life,options,key));
        if (label(text,value != before)) {
            value = before;
            life[key] = before;
            changed = ended = true;
        }
        if (ImGui::DragInt("##valor",&value,.2f,range.at(1).get<int>(),range.at(2).get<int>(),"%d",
                           ImGuiSliderFlags_AlwaysClamp)) {
            life[key] = value;
            changed = true;
        }
        ended |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    count("Pessoas na rua","people","Quantos pedestres andam pelas ruas em hora de pico. Zero deixa as ruas sem gente.");
    count("Carros","cars","Quantos carros circulam em hora de pico. Zero deixa as ruas sem trânsito.");
    count("Semente","seed","Muda os veículos e as cores sorteados. A mesma semente dá o mesmo bairro.");
    ImGui::PushID("sortear");
    if (ImGui::Button("Sortear",{-1,0})) {
        static std::mt19937 dice{std::random_device{}()};
        const Json& range = options.at("range").at("seed");
        life["seed"] = std::uniform_int_distribution<int>(range.at(1).get<int>(),range.at(2).get<int>())(dice);
        changed = ended = true;
    }
    ImGui::SetItemTooltip("Sorteia outra semente.");
    ImGui::PopID();

    auto hour = [&](const char* text, const char* key, const char* help) {
        ImGui::PushID(key);
        const Json& range = options.at("range").at(key);
        const double now = current(life,options,key);
        const double before = saved.contains(key) ? saved.at(key).get<double>() : range.at(0).get<double>();
        float value = float(now);
        if (label(text,now != before)) {
            life[key] = before;
            value = float(before);
            changed = ended = true;
        }
        if (ImGui::DragFloat("##valor",&value,.1f,range.at(1).get<float>(),range.at(2).get<float>(),"%.1f h",
                             ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
            life[key] = rounded(value,10);
            changed = true;
        }
        ended |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    hour("Comércio abre","open","Hora em que as lojas abrem. Fora dela, as portas ficam fechadas.");
    hour("Comércio fecha","close","Hora em que as lojas fecham.");

    changed |= bars("Pessoas por hora","people_hours",life,saved,options,ended);
    changed |= bars("Carros por hora","cars_hours",life,saved,options,ended);
    return changed;
}

bool LifePanel::bars(const char* text, const char* key, Json& life, const Json& saved, const Json& options,
                     bool& ended) {
    ImGui::PushID(key);
    const auto standard = options.at("hours").at(key).get<std::vector<double>>();
    const auto before = saved.contains(key) ? saved.at(key).get<std::vector<double>>() : standard;
    auto values = life.contains(key) ? life.at(key).get<std::vector<double>>() : standard;
    bool changed = false;
    label(text);
    const float height = px(90);
    ImGui::InvisibleButton("##horas",{-FLT_MIN,height});
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const float column = (high.x-low.x)/kHours;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const int hour = std::clamp(int((mouse.x-low.x)/column),0,kHours-1);
    if (ImGui::IsItemActive()) {
        // Arrastar do ponto anterior até este pinta as horas do caminho, para um movimento rápido não pular nenhuma.
        const double value = rounded(std::clamp(double((high.y-mouse.y)/height),0.,1.),100);
        const int from = painting == key ? paint : hour;
        for (int i = std::min(from,hour); i <= std::max(from,hour); ++i)
            if (values[i] != value) {
                values[i] = value;
                changed = true;
            }
        painting = key;
        paint = hour;
    } else if (painting == key) {
        painting.clear();
        ended = true;
    }
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(low,high,ImGui::GetColorU32(ImGuiCol_FrameBg));
    const ImU32 ink = ImGui::GetColorU32(accent);
    for (int i = 0; i < kHours; ++i)
        list->AddRectFilled({low.x+i*column+px(1),high.y-height*float(values[i])},{low.x+(i+1)*column-px(1),high.y},ink);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%02d h · %d%% do pico",hour,int(std::lround(values[hour]*100)));
    for (int h : {0,6,12,18})
        list->AddText({low.x+h*column,high.y+px(1)},ImGui::GetColorU32(ImGuiCol_Text),std::to_string(h).c_str());
    ImGui::Dummy({0,ImGui::GetTextLineHeight()+px(2)});
    ImGui::BeginDisabled(values == before);
    if (ImGui::Button("Restaurar",{-1,0})) {
        values = before;
        changed = ended = true;
    }
    ImGui::EndDisabled();
    if (changed) life[key] = values;
    ImGui::PopID();
    return changed;
}

bool LifePanel::street(Json& life, const Json& saved, const Json& options, const std::string& id, bool& ended) {
    if (!section("Vida da rua")) return false;
    const Json savedOwn = saved.contains("streets") && saved.at("streets").contains(id) ? saved.at("streets").at(id)
                                                                                     : Json::object();
    Json own = life.contains("streets") && life.at("streets").contains(id) ? life.at("streets").at(id) : Json::object();
    bool changed = false;
    ImGui::PushID(id.c_str());
    const Json& range = options.at("street");
    auto multiplier = [&](const char* text, const char* key, const char* help) {
        ImGui::PushID(key);
        const double standard = range.at(key).at(0).get<double>();
        const double now = own.value(key,standard), before = savedOwn.value(key,standard);
        float value = float(now);
        if (label(text,now != before)) {
            own[key] = before;
            value = float(before);
            changed = ended = true;
        }
        if (ImGui::DragFloat("##valor",&value,.05f,range.at(key).at(1).get<float>(),range.at(key).at(2).get<float>(),
                             "%.2f x",ImGuiSliderFlags_AlwaysClamp) && std::isfinite(value)) {
            own[key] = rounded(value,100);
            changed = true;
        }
        ended |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SetItemTooltip("%s",help);
        ImGui::PopID();
    };
    multiplier("Pessoas ×","people","Quantas vezes a quantidade de pessoas do bairro passa por esta rua.");
    multiplier("Carros ×","cars","Quantas vezes a quantidade de carros do bairro passa por esta rua.");

    // A primeira opção de `flows` é o padrão.
    const Json& flows = options.at("flows");
    const std::string fallback = flows.at(0).at(0).get<std::string>();
    const std::string now = own.value("flow",fallback), before = savedOwn.value("flow",fallback);
    if (label("Mão",now != before)) {
        own["flow"] = before;
        changed = ended = true;
    }
    const auto chosen = std::ranges::find_if(flows,[&](const Json& item) { return item.at(0).get<std::string>() == now; });
    const char* preview = chosen != flows.end() ? chosen->at(1).get_ref<const std::string&>().c_str() : now.c_str();
    if (ui::beginCombo("##mao",preview)) {
        for (const auto& item : flows) {
            const std::string& code = item.at(0).get_ref<const std::string&>();
            if (ImGui::Selectable(item.at(1).get_ref<const std::string&>().c_str(),code == now)) {
                own["flow"] = code;
                changed = ended = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Para onde os carros seguem nesta rua: nos dois sentidos, ou só num deles.");

    ImGui::BeginDisabled(own == savedOwn);
    if (ImGui::Button("Restaurar rua",{-1,0})) {
        own = savedOwn;
        changed = ended = true;
    }
    ImGui::EndDisabled();
    if (changed) {
        if (own.empty()) {
            if (life.contains("streets")) life["streets"].erase(id);
        } else {
            life["streets"][id] = own;
        }
    }
    ImGui::PopID();
    return changed;
}

void LifePanel::trim(Json& life, const Json& options) {
    const Json& range = options.at("range");
    for (const char* key : {"people","cars","seed","open","close"})
        if (life.contains(key) && life.at(key) == range.at(key).at(0)) life.erase(key);
    for (const char* key : {"people_hours","cars_hours"})
        if (life.contains(key) && life.at(key) == options.at("hours").at(key)) life.erase(key);
    if (!life.contains("streets")) return;
    const Json& street = options.at("street");
    const Json& fallback = options.at("flows").at(0).at(0);
    Json& streets = life["streets"];
    for (auto it = streets.begin(); it != streets.end();) {
        Json& own = *it;
        for (const char* key : {"people","cars"})
            if (own.contains(key) && own.at(key) == street.at(key).at(0)) own.erase(key);
        if (own.contains("flow") && own.at("flow") == fallback) own.erase("flow");
        it = own.empty() ? streets.erase(it) : std::next(it);
    }
    if (streets.empty()) life.erase("streets");
}

} // namespace venn
