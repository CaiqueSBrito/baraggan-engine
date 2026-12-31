#include "workspace.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include "../platform/atomic_file.hpp"

namespace venn {
namespace {
constexpr float listLow = 206, listHigh = 420, sideLow = 262, sideHigh = 740, shelfLow = 150;
constexpr int frame = 2; // Versão da moldura a que as larguras gravadas pertencem.
constexpr float shelfShare = .6f; // Parte da altura que a gaveta pode ocupar.
constexpr float middleLimit = 480;
constexpr float divider = 4, stripWidth = 30, line = 1; // Entre faixas e painéis passa uma linha escura.

std::filesystem::path preferences() {
#ifdef _WIN32
    if (const wchar_t* base = _wgetenv(L"APPDATA"); base && *base)
        return std::filesystem::path(base)/"Baraggan"/"Baraggan Engine"/"editor.json";
#else
    if (const char* base = std::getenv("XDG_CONFIG_HOME"); base && *base == '/')
        return std::filesystem::path(base)/"vigilia"/"editor.json";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home)/".config"/"vigilia"/"editor.json";
#endif
    return {};
}
} // namespace

void Workspace::arrange(ImVec2 window, float scale) {
    // As larguras são medidas com a fonte de 17 px a 100%; px() tem base de 15.
    // Na vertical, barra e rodapé conservam a altura da moldura do Teste.
    horizontalUnit = scale*15.f/17.f;
    verticalUnit = scale;
    const float width = window.x/horizontalUnit, height = std::max(0.f,window.y/scale-barHeight-statusHeight);
    const Band next = width >= 788 ? Band::Wide : width >= 640 ? Band::Medium : Band::Compact;
    // Sair da janela larga fecha a gaveta; estreitar mais fecha a lista. Voltar devolve os dois.
    if (band == Band::Wide && next != Band::Wide) {
        dockedDrawer = drawerOpen;
        drawerOpen = false;
    } else if (band != Band::Wide && next == Band::Wide) drawerOpen = dockedDrawer;
    if (band != Band::Compact && next == Band::Compact) {
        dockedOutline = outlineOpen;
        outlineOpen = drawerOpen = false;
    } else if (band == Band::Compact && next != Band::Compact) outlineOpen = dockedOutline;
    band = next;
    compact = band == Band::Compact;

    const bool whole = clean || space == Space::Play, wide = band == Band::Wide;
    const bool alone = whole || space == Space::Intelligence; // O painel traz as próprias colunas.
    const bool hasList = !alone && outlineOpen, hasSide = !alone && inspectorOpen;
    const bool leftRail = !alone && !hasList, rightRail = !alone && !hasSide;
    panelBudget = width-std::min(middleLimit,std::floor(width*.4f));
    const int rails = int(leftRail)+int(rightRail);
    const float rail = rails ? std::min(stripWidth,panelBudget/rails) : 0.f;
    const float frameBudget = std::max(0.f,panelBudget-rails*rail);
    const float minima = (hasList ? listLow : 0.f)+(hasSide ? sideLow : 0.f);
    const float fit = minima > frameBudget ? frameBudget/minima : 1.f;
    const float listMin = hasList ? listLow*fit : 0.f, sideMin = hasSide ? sideLow*fit : 0.f;
    const float free = std::max(0.f,frameBudget-listMin-sideMin);
    const float sideWanted = space == Space::Creatures ? std::min(creatureWidth,width*.45f) : inspectorWidth;
    const float extraSide = hasSide ? std::clamp(sideWanted-sideMin,0.f,free) : 0.f;
    const float list = hasList ? listMin+std::min(outlineWidth-listMin,free-extraSide) : leftRail ? rail : 0.f;
    const float side = hasSide ? sideMin+extraSide : rightRail ? rail : 0.f;
    listTaken = list;
    sideTaken = side;
    const float listEdge = wide && hasList && list > divider ? divider : 0.f;
    const float sideEdge = hasSide && side > divider && (wide || (space == Space::Creatures && !compact)) ? divider : 0.f;
    const float middle = std::max(0.f,width-list-side);
    const float shelf = whole || !drawerOpen ? 0 : std::clamp(drawerHeight,std::min(shelfLow,height*shelfShare),height*shelfShare);
    const float bottom = barHeight+height, body = height-shelf;
    const float head = alone ? 0.f : std::min(toolsHeight,body);

    auto cut = [&](float x, float y, float w, float h) {
        const ImVec2 low{std::round(x*horizontalUnit),std::round(y*scale)};
        return Area{low,{std::round((x+std::max(0.f,w))*horizontalUnit)-low.x,std::round((y+std::max(0.f,h))*scale)-low.y}};
    };
    bar = cut(0,0,width,barHeight-line);
    status = cut(0,bottom+line,width,statusHeight-line);
    strip = leftRail ? cut(0,barHeight,list,body) : Area{};
    inspectorStrip = rightRail ? cut(width-side,barHeight,side,body) : Area{};
    place = hasList ? cut(0,barHeight,list-listEdge,head-line) : Area{};
    outline = hasList ? cut(0,barHeight+head,list-listEdge,body-head) : Area{};
    heading = hasSide ? cut(width-side+sideEdge,barHeight,side-sideEdge,head-line) : Area{};
    inspector = hasSide ? cut(width-side+sideEdge,barHeight+head,side-sideEdge,body-head) : Area{};
    tools = cut(list,barHeight,middle,std::max(0.f,head-line));
    center = cut(list,barHeight+head,middle,body-head);
    const float drawerEdge = shelf > divider ? divider : 0.f;
    drawer = shelf > 0 ? cut(0,bottom-shelf+drawerEdge,width,shelf-drawerEdge) : Area{};

    dividers[OutlineEdge] = {listEdge > 0 ? cut(list-listEdge,barHeight,listEdge,body) : Area{},true};
    dividers[InspectorEdge] = {sideEdge > 0 ? cut(width-side,barHeight,sideEdge,body) : Area{},true};
    dividers[DrawerEdge] = {drawerEdge > 0 ? cut(0,bottom-shelf,width,drawerEdge) : Area{},false};
}

void Workspace::drag(Edge edge, float pointer) {
    if (edge == DrawerEdge) {
        const float bottom = drawer.at.y+drawer.size.y;
        drawerHeight = std::clamp(std::round((bottom-pointer)/verticalUnit),shelfLow,2000.f);
        drawerHeight = std::min(drawerHeight,(status.at.y-bar.size.y)/verticalUnit*shelfShare);
        return;
    }
    const bool left = edge == OutlineEdge, creatures = !left && space == Space::Creatures;
    const float width = bar.size.x/horizontalUnit;
    const float room = panelBudget-(left ? sideTaken : listTaken);
    const float low = left ? listLow : sideLow;
    const float high = std::floor(std::min(room,left ? listHigh : creatures ? std::min(sideHigh,width*.45f) : sideHigh));
    if (high < low) return; // As mínimas já foram reduzidas; não há folga para arrastar.
    auto& chosenWidth = left ? outlineWidth : creatures ? creatureWidth : inspectorWidth;
    chosenWidth = std::clamp(std::round(left ? pointer/horizontalUnit : width-pointer/horizontalUnit),low,high);
}

void Workspace::limit() {
    outlineWidth = std::clamp(std::round(outlineWidth),listLow,listHigh);
    inspectorWidth = std::clamp(std::round(inspectorWidth),sideLow,sideHigh);
    creatureWidth = std::clamp(std::round(creatureWidth),sideLow,sideHigh);
    drawerHeight = std::clamp(std::round(drawerHeight),shelfLow,2000.f);
}

void Workspace::restore() {
    const int size = textSize;
    static_cast<Arrangement&>(*this) = {};
    textSize = size;
    band = Band::Wide; // `arrange` fecha a gaveta e a lista se a janela for menor.
    clean = false;
}

Arrangement Workspace::chosen() const {
    Arrangement result = *this;
    if (band == Band::Compact) result.outlineOpen = dockedOutline;
    if (band != Band::Wide) result.drawerOpen = dockedDrawer;
    return result;
}

void Workspace::load() {
    const auto path = preferences();
    std::ifstream file(path);
    if (file) try {
        const auto data = nlohmann::json::parse(file);
        // As medidas de antes da moldura atual não valem; o que está aberto e o texto continuam.
        const bool current = data.value("moldura",0) == frame;
        Arrangement read;
        for (auto [key,value] : {std::pair{"lista",&read.outlineWidth},{"inspetor",&read.inspectorWidth},
                                 {"criaturas",&read.creatureWidth},{"gaveta",&read.drawerHeight}}) {
            if (!current) continue;
            data.at(key).get_to(*value);
            if (!std::isfinite(*value)) throw std::domain_error(key);
        }
        data.at("lista_aberta").get_to(read.outlineOpen);
        data.at("inspetor_aberto").get_to(read.inspectorOpen);
        data.at("gaveta_aberta").get_to(read.drawerOpen);
        read.textSize = std::clamp(data.at("texto").get<int>(),0,2);
        static_cast<Arrangement&>(*this) = read;
        limit();
    } catch (const std::exception&) {} // Arquivo inválido: vale a disposição padrão.
    written = *this;
}

bool Workspace::remember() {
    const Arrangement current = chosen();
    if (resizing || current == written) return true;
    written = current;
    const auto path = preferences();
    if (path.empty()) return true;
    const nlohmann::ordered_json data{
        {"moldura",frame},{"lista",current.outlineWidth},{"inspetor",current.inspectorWidth},{"criaturas",current.creatureWidth},
        {"gaveta",current.drawerHeight},{"lista_aberta",current.outlineOpen},{"inspetor_aberto",current.inspectorOpen},
        {"gaveta_aberta",current.drawerOpen},{"texto",current.textSize}};
    std::error_code failure;
    std::filesystem::create_directories(path.parent_path(),failure);
    return !failure && writeAtomic(path,data.dump(2)+"\n");
}
} // namespace venn
