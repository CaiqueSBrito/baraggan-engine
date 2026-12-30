#pragma once

#include "../ui/editor_ui.hpp"
#include <glm/vec2.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

// Mapa 2D em metros, visto de cima, usado pela Planta e pelo Bairro do editor.
namespace venn::mapview {
using Json = nlohmann::json;
using Point = glm::dvec2;

inline constexpr ImU32 mapBg = IM_COL32(23,28,32,255), grid = IM_COL32(35,42,47,255);
inline constexpr ImU32 axes = IM_COL32(52,62,68,255), outline = IM_COL32(120,134,142,255);
inline constexpr ImU32 ink = IM_COL32(200,207,211,255), selected = IM_COL32(120,245,203,255);
inline constexpr ImU32 damageColor = IM_COL32(255,150,117,255);
inline constexpr double step = .25;

inline const Json& field(const Json& row, const char* key) {
    static const Json missing;
    const auto at = row.find(key);
    return at == row.end() ? missing : *at;
}
inline std::string_view text(const Json& value) {
    if (const auto* s = value.get_ptr<const std::string*>()) return *s;
    return {};
}
inline double number(const Json& row, const char* key) {
    const auto& value = field(row,key);
    return value.is_number() ? value.get<double>() : 0.;
}
inline void meters(const char* label, double& value) {
    ui::label(label);
    ImGui::PushID(label);
    ImGui::InputDouble("##metros",&value,0.,0.,"%.3f m");
    ImGui::PopID();
}
inline void heading(const char* label) {
    ui::band(label);
}
inline bool commit(const char* label, bool valid, const char* help = nullptr) {
    ImGui::BeginDisabled(!valid);
    const bool clicked = ImGui::Button(label,{-1,0});
    ImGui::EndDisabled();
    if (!valid && help && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",help);
    return clicked;
}

inline Point minPoint(Point a, Point b) { return {std::min(a.x,b.x),std::min(a.y,b.y)}; }
inline Point maxPoint(Point a, Point b) { return {std::max(a.x,b.x),std::max(a.y,b.y)}; }
inline Point snapped(Point p) { return {std::round(p.x/step)*step,std::round(p.y/step)*step}; }
inline bool contains(Point p, Point a, Point b) {
    return a.x <= p.x && p.x <= b.x && a.y <= p.y && p.y <= b.y;
}
inline double distance(Point a, Point b) { return std::hypot(b.x-a.x,b.y-a.y); }
inline bool finite(Point p) { return std::isfinite(p.x) && std::isfinite(p.y); }
inline Json coordinates(Point p) { return Json::array({p.x,p.y}); }

inline void dash(ImDrawList& list, ImVec2 a, ImVec2 b, ImU32 color, float width = 1.f) {
    const double length = std::hypot(double(b.x)-a.x,double(b.y)-a.y);
    if (length <= 0. || !std::isfinite(length)) return;
    const double dx = (double(b.x)-a.x)/length, dy = (double(b.y)-a.y)/length;
    const ImVec2 lo = list.GetClipRectMin(), hi = list.GetClipRectMax();
    double first = 0., last = length;
    const auto clip = [&](double origin, double slope, double min, double max) {
        if (!slope) return min <= origin && origin <= max;
        const double t0 = (min-origin)/slope, t1 = (max-origin)/slope;
        first = std::max(first,std::min(t0,t1));
        last = std::min(last,std::max(t0,t1));
        return first <= last;
    };
    if (!clip(a.x,dx,lo.x-width,hi.x+width) || !clip(a.y,dy,lo.y-width,hi.y+width)) return;
    const auto point = [&](double d) { return ImVec2{float(a.x+dx*d),float(a.y+dy*d)}; };
    for (double d = std::floor(first/10.)*10.; d < last && d+10. > d; d += 10.)
        list.AddLine(point(d),point(std::min(d+5.,length)),color,width);
}
// Medida para ler, com vírgula decimal.
inline std::string meters(double value, int digits = 2, const char* unit = "") {
    char text[32];
    std::snprintf(text,sizeof(text),"%.*f",digits,value);
    std::string result = text;
    std::ranges::replace(result,'.',',');
    return result+unit;
}
inline void label(ImDrawList& list, ImVec2 middle, ImU32 color, const char* message) {
    const ImVec2 size = ImGui::CalcTextSize(message);
    const ImVec2 p{middle.x-size.x*.5f,middle.y-size.y*.5f};
    list.AddRectFilled({p.x-4,p.y-2},{p.x+size.x+4,p.y+size.y+2},mapBg,2);
    list.AddText(p,color,message);
}

struct Canvas {
    ImDrawList& list;
    ImVec2 lo, hi;
    Point& center;
    double& scale;

    Point half() const { return {(hi.x-lo.x)*.5,(hi.y-lo.y)*.5}; }
    Point world(ImVec2 px) const { return center+(Point{px.x-lo.x,px.y-lo.y}-half())/scale; }
    ImVec2 pixel(Point p) const {
        const Point relative = (p-center)*scale+half();
        return {lo.x+float(relative.x),lo.y+float(relative.y)};
    }
    // Enquadra o retângulo com folga para as cotas.
    void frame(Point a, Point b, double least, double most, double margin = 100.) const {
        center = (a+b)*.5;
        scale = std::clamp(std::min((hi.x-lo.x-margin)/std::max(.5,b.x-a.x),
                                    (hi.y-lo.y-margin)/std::max(.5,b.y-a.y)),least,most);
    }
    // Aproxima mantendo o ponto sob o cursor.
    void zoom(const ImGuiIO& io, double least, double most) const {
        const auto cursor = world(io.MousePos);
        scale = std::clamp(scale*std::pow(1.18,io.MouseWheel),least,most);
        center += cursor-world(io.MousePos);
    }
    // Pinta fundo e grade; devolve o espaçamento em metros.
    double backdrop() const {
        list.AddRectFilled(lo,hi,mapBg);
        double spacing = step;
        while (scale*spacing < 22.) spacing *= 2.;
        const Point a = world(lo), b = world(hi);
        for (double x = std::ceil(a.x/spacing)*spacing; x <= b.x; x += spacing) line({x,a.y},{x,b.y},x == 0. ? axes : grid);
        for (double z = std::ceil(a.y/spacing)*spacing; z <= b.y; z += spacing) line({a.x,z},{b.x,z},z == 0. ? axes : grid);
        return spacing;
    }
    void line(Point a, Point b, ImU32 color, float width = 1.f) const {
        list.AddLine(pixel(a),pixel(b),color,width);
    }
    void dashed(Point a, Point b, ImU32 color, float width = 1.f) const {
        dash(list,pixel(a),pixel(b),color,width);
    }
    void rect(Point a, Point b, ImU32 color, float width = 1.f) const {
        list.AddRect(pixel(a),pixel(b),color,0,0,width);
    }
    void fill(Point a, Point b, ImU32 color) const { list.AddRectFilled(pixel(a),pixel(b),color); }
    // Polígono convexo em metros; o buffer em pixels é reaproveitado entre quadros.
    void fillConvex(const Point* corners, std::size_t count, ImU32 color) const {
        thread_local std::vector<ImVec2> pixels;
        pixels.clear();
        for (std::size_t i = 0; i < count; ++i) pixels.push_back(pixel(corners[i]));
        if (count > 2) list.AddConvexPolyFilled(pixels.data(),int(count),color);
    }
    // Polígono convexo de pares [x,z], como no bairro.
    void fillConvex(const Json& polygon, ImU32 color) const {
        thread_local std::vector<Point> corners;
        corners.clear();
        for (const auto& point : polygon) corners.push_back({point.at(0).get<double>(),point.at(1).get<double>()});
        fillConvex(corners.data(),corners.size(),color);
    }
    void measure(Point a, Point b, ImU32 color) const {
        const auto pa = pixel(a), pb = pixel(b);
        const float dx = pb.x-pa.x, dy = pb.y-pa.y;
        const float length = std::hypot(dx,dy);
        if (length < 5) return;
        const ImVec2 n{-dy/length*11.f,dx/length*11.f};
        const ImVec2 l{pa.x+n.x,pa.y+n.y}, r{pb.x+n.x,pb.y+n.y};
        list.AddLine(l,r,color);
        list.AddLine({l.x-n.x*.35f,l.y-n.y*.35f},{l.x+n.x*.35f,l.y+n.y*.35f},color);
        list.AddLine({r.x-n.x*.35f,r.y-n.y*.35f},{r.x+n.x*.35f,r.y+n.y*.35f},color);
        label(list,{(l.x+r.x)*.5f,(l.y+r.y)*.5f},color,meters(distance(a,b),2," m").c_str());
    }
    void dimensions(Point a, Point b, ImU32 color) const {
        measure({a.x,b.y},b,color);
        measure({b.x,a.y},b,color);
    }
};
} // namespace venn::mapview
