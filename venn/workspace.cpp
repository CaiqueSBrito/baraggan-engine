#include "workspace.hpp"
#include <algorithm>

namespace venn {
void Workspace::arrange(ImVec2 window) {
    bar = {{0,0},{window.x,barHeight}};
    status = {{0,window.y-statusHeight},{window.x,statusHeight}};
    const float top = barHeight, height = std::max(0.f,status.at.y-top);
    const bool whole = clean || space == Space::Play;
    const bool wide = window.x >= 1600;
    const float side = whole ? 0 : wide ? inspectorWidth : std::min(inspectorWidth,300.f);
    const float list = whole || !outlineOpen ? 0 : wide ? outlineWidth : std::min(outlineWidth,220.f);
    const float right = whole ? 0 : space == Space::Creatures ? std::min(creatureWidth,window.x*.45f) :
                        inspectorOpen ? side : 0;
    outline = {{0,top},{list,height}};
    inspector = {{window.x-right,top},{right,height}};
    const float width = std::max(0.f,window.x-list-right), strip = whole ? 0 : toolsHeight;
    const float shelf = whole ? 0 : drawerOpen ? std::min(drawerHeight,height*.6f) : drawerTab;
    tools = {{list,top},{width,strip}};
    drawer = {{list,status.at.y-shelf},{width,shelf}};
    center = {{list,top+strip},{width,std::max(0.f,height-strip-shelf)}};
}
} // namespace venn
