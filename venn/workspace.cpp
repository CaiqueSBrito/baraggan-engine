#include "workspace.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unistd.h>

namespace venn {
namespace {
constexpr float listLow = 206, listHigh = 420, sideLow = 262, sideHigh = 740, shelfLow = 150;
constexpr int frame = 2; // Versão da moldura a que as larguras gravadas pertencem.
constexpr float shelfShare = .6f; // Parte da altura que a gaveta pode ocupar.
constexpr float middleLow = 480;  // O centro nunca fica mais estreito que isto numa janela larga.
constexpr float divider = 4, stripWidth = 30, line = 1; // Entre faixas e painéis passa uma linha escura.

std::filesystem::path preferences() {
    if (const char* base = std::getenv("XDG_CONFIG_HOME"); base && *base == '/')
        return std::filesystem::path(base)/"vigilia"/"editor.json";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home)/".config"/"vigilia"/"editor.json";
    return {};
}
} // namespace

void Workspace::arrange(ImVec2 window, float scale) {
    unit = scale;
    const float width = window.x/scale, height = std::max(0.f,window.y/scale-barHeight-statusHeight);
    const Band next = width >= 1240 ? Band::Wide : width >= 1000 ? Band::Medium : Band::Compact;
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
    const float list = whole ? 0 : compact ? stripWidth : !outlineOpen ? 0 : wide ? outlineWidth : listLow;
    float side = whole ? 0 : space == Space::Creatures ? std::min(creatureWidth,width*.45f) :
                 !inspectorOpen ? 0 : wide ? inspectorWidth : std::min(sideLow,width*.45f);
    if (wide && side > 0) side = std::min(side,width-list-middleLow);
    // Só a janela larga muda as larguras com o mouse; na média elas são fixas. A divisória sai da área do painel.
    const float listEdge = wide && list > 0 ? divider : 0;
    const float sideEdge = side > 0 && (wide || (space == Space::Creatures && !compact)) ? divider : 0;
    const float middle = std::max(0.f,width-list-side), head = whole ? 0 : toolsHeight;
    // A gaveta vai de borda a borda; aberta por cima, na janela estreita, não encolhe nada.
    const float shelf = whole || !drawerOpen ? 0 : std::clamp(drawerHeight,std::min(shelfLow,height*shelfShare),height*shelfShare);
    const float reserved = compact ? 0 : shelf, bottom = barHeight+height, body = height-reserved;

    auto cut = [&](float x, float y, float w, float h) {
        const ImVec2 low{std::round(x*scale),std::round(y*scale)};
        return Area{low,{std::round((x+std::max(0.f,w))*scale)-low.x,std::round((y+std::max(0.f,h))*scale)-low.y}};
    };
    bar = cut(0,0,width,barHeight-line);
    status = cut(0,bottom+line,width,statusHeight-line);
    strip = compact && !whole ? cut(0,barHeight,stripWidth,height) : Area{};
    const float left = compact ? stripWidth : 0;
    const float listed = whole ? 0 : !compact ? list-listEdge : outlineOpen ? std::min(outlineWidth,middle) : 0;
    place = listed > 0 ? cut(left,barHeight,listed,head-line) : Area{};
    outline = listed > 0 ? cut(left,barHeight+head,listed,body-head) : Area{};
    heading = side > 0 ? cut(width-side+sideEdge,barHeight,side-sideEdge,head-line) : Area{};
    inspector = side > 0 ? cut(width-side+sideEdge,barHeight+head,side-sideEdge,body-head) : Area{};
    tools = cut(list,barHeight,middle,std::max(0.f,head-line));
    center = cut(list,barHeight+head,middle,body-head);
    const bool shelved = shelf > 0 && !compact;
    drawer = shelf > 0 ? cut(0,bottom-shelf+(shelved ? divider : 0),width,shelf-(shelved ? divider : 0)) : Area{};

    dividers[OutlineEdge] = {listEdge > 0 ? cut(list-listEdge,barHeight,listEdge,body) : Area{},true};
    dividers[InspectorEdge] = {sideEdge > 0 ? cut(width-side,barHeight,sideEdge,body) : Area{},true};
    dividers[DrawerEdge] = {shelved ? cut(0,bottom-shelf,width,divider) : Area{},false};
}

void Workspace::drag(Edge edge, float pointer) {
    const float right = inspector.at.x+inspector.size.x, bottom = drawer.at.y+drawer.size.y;
    if (edge == OutlineEdge) outlineWidth = pointer/unit;
    else if (edge == InspectorEdge) (space == Space::Creatures ? creatureWidth : inspectorWidth) = (right-pointer)/unit;
    else drawerHeight = (bottom-pointer)/unit;
    limit();
    if (edge == DrawerEdge) drawerHeight = std::min(drawerHeight,(status.at.y-bar.size.y)/unit*shelfShare);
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
    // O processo entra no nome: duas janelas não escrevem no mesmo arquivo temporário.
    auto temporary = path;
    temporary += "."+std::to_string(getpid())+".tmp";
    {
        std::ofstream file(temporary);
        file << data.dump(2) << '\n';
        if (!file.flush()) failure = std::make_error_code(std::errc::io_error);
    }
    if (!failure) std::filesystem::rename(temporary,path,failure);
    if (failure) {
        std::error_code ignored;
        std::filesystem::remove(temporary,ignored);
    }
    return !failure;
}
} // namespace venn
