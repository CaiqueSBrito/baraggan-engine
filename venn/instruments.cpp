#include "instruments.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace venn {
namespace {
// HUD original em canvas 1600×900 com letterbox.
constexpr float canvasWidth = 1600.f;
constexpr float canvasHeight = 900.f;
constexpr float centreX = 800.f;
constexpr float contactStripY = 562.f;
constexpr float thermalStripY = 555.f;
constexpr float stripHeight = 54.f;
constexpr float stripMaxWidth = 1430.f;
constexpr float stripPadding = 56.f;
constexpr float stripFontSize = 26.f;

constexpr float highlightReach = 4.f;   // metros: profundidade máxima de uma marca UV
constexpr float highlightHalf = 6.f;    // meio lado da marca, em canvas
constexpr float openingReach2 = 16.f;   // (4 m)²: alcance da telemetria UV

constexpr float ambientCelsius = 20.4f;
constexpr float ambientPerMetre = .12f; // °C por metro de altura

constexpr ImU32 paper = IM_COL32(231, 223, 201, 255);
constexpr ImU32 stripFill = IM_COL32(8, 15, 23, 212);
constexpr ImU32 stripBar = IM_COL32(243, 189, 121, 255);
constexpr ImU32 uvMark = IM_COL32(117, 255, 186, 230);

// Escala do canvas 16:9 dentro da área, centralizado.
struct Canvas {
    ImVec2 origin, size;
    float scale;
    ImVec2 offset;

    static Canvas fit(ImVec2 origin, ImVec2 size) {
        const float scale = std::min(size.x / canvasWidth, size.y / canvasHeight);
        return {origin, size, scale,
                {(size.x - canvasWidth * scale) * .5f, (size.y - canvasHeight * scale) * .5f}};
    }
    ImVec2 at(float x, float y) const {
        return {origin.x + offset.x + x * scale, origin.y + offset.y + y * scale};
    }
};

float surfaceCelsius(const InstrumentInput& in) {
    if (std::isfinite(in.surfaceTemperature)) return in.surfaceTemperature;
    for (const SurfaceHeat& heat : in.heat)
        if (heat.kind == in.surfaceKind) return heat.celsius;
    return ambientCelsius - in.point.y * ambientPerMetre;
}

// Microfone: só superfícies de parede ou estrutura transmitem o som da fonte.
float contactVolume(const InstrumentInput& in) {
    if (!in.active || in.item != microphoneItem || !in.hit || !in.sourceActive || in.sourceDistance < 0.f) return 0.f;
    if (in.surfaceKind != "wall" && in.surfaceKind != "structure") return 0.f;
    return (in.insideStructure ? .85f : .65f) / (1.f + in.sourceDistance);
}

OpeningMark openingMark(const InstrumentInput& in) {
    if (!in.active || !in.openingTelemetry || !in.hit) return OpeningMark::None;
    switch (in.item) {
    case microphoneItem:
        return in.surfaceKind == "wall" || in.surfaceKind == "structure" ? OpeningMark::Microphone
                                                                          : OpeningMark::None;
    case ultravioletItem:
        return glm::dot(in.eye - in.point, in.eye - in.point) < openingReach2 ? OpeningMark::Ultraviolet
                                                                              : OpeningMark::None;
    case thermalItem:
        return OpeningMark::Thermal;
    default:
        return OpeningMark::None;
    }
}

std::string stripText(const InstrumentInput& in) {
    if (in.item == microphoneItem)
        return in.surfaceKind == "wall" ? "Contato   /   Parede" : "Aproxime o microfone da parede";
    if (in.item == thermalItem) {
        char text[32];
        std::snprintf(text, sizeof text, "%.1f °C", surfaceCelsius(in));
        return text;
    }
    return {};
}

void crosshair(ImDrawList& list, const Canvas& canvas) {
    list.AddRectFilled(canvas.at(794.f, 450.f), canvas.at(807.f, 451.f), paper);
    list.AddRectFilled(canvas.at(800.f, 444.f), canvas.at(801.f, 457.f), paper);
}

// Faixa escura com filete dourado e texto centralizado, na altura y do canvas.
void strip(ImDrawList& list, const Canvas& canvas, float y, const std::string& text) {
    ImFont* font = ImGui::GetFont();
    const float fontSize = stripFontSize * canvas.scale;
    const ImVec2 textSize = font->CalcTextSizeA(fontSize, std::numeric_limits<float>::max(), 0.f, text.c_str());
    const float width = std::min(stripMaxWidth * canvas.scale, textSize.x + stripPadding * canvas.scale);
    const float height = stripHeight * canvas.scale;
    const float left = canvas.at(centreX, 0.f).x - width * .5f;
    const float top = canvas.at(0.f, y).y;
    list.AddRectFilled({left, top}, {left + width, top + height}, stripFill);
    list.AddRectFilled({left + 7.f * canvas.scale, top + 11.f * canvas.scale},
                       {left + 9.f * canvas.scale, top + 43.f * canvas.scale}, stripBar);
    list.AddText(font, fontSize, {left + (width - textSize.x) * .5f, top + (height - textSize.y) * .5f},
                 paper, text.c_str());
}

// Marca UV só aparece à frente, até 4 m e sem oclusão.
void highlight(ImDrawList& list, const Canvas& canvas, const InstrumentInput& in, glm::vec3 at,
               const Projector& project, const Visible& visible) {
    glm::vec2 viewport{};
    float depth = 0.f;
    if (!project(at, viewport, depth) || depth <= 0.f || depth > highlightReach || !visible(in.eye, at)) return;
    const ImVec2 centre{canvas.origin.x + viewport.x * canvas.size.x,
                        canvas.origin.y + viewport.y * canvas.size.y};
    const float half = highlightHalf * canvas.scale;
    list.AddRectFilled({centre.x - half, centre.y - half}, {centre.x + half, centre.y + half}, uvMark);
}
} // namespace

InstrumentOutput Instruments::advance(const InstrumentInput& in) {
    InstrumentOutput out;
    out.startedSound = in.active && !on_;
    on_ = in.active;
    out.contactVolume = contactVolume(in);
    out.openingMark = openingMark(in);
    if (!in.active) return out;
    if (in.item == ultravioletItem && in.pointedSite >= 0 && in.pointedHasIlluminatedEvidence)
        out.revealSite = in.pointedSite;
    if (in.hit && (in.item == microphoneItem || in.item == thermalItem)) out.strip = stripText(in);
    return out;
}

void Instruments::draw(ImDrawList& list, ImVec2 origin, ImVec2 size, const InstrumentInput& in,
                       const InstrumentOutput& out, const Projector& project, const Visible& visible) {
    if (!in.active) return;
    const Canvas canvas = Canvas::fit(origin, size);
    crosshair(list, canvas);
    if (!in.hit) return;
    if (in.item == ultravioletItem) {
        for (const glm::vec3& at : in.uvMarks) highlight(list, canvas, in, at, project, visible);
        if (in.pointedSite >= 0 && in.pointedHasSample)
            highlight(list, canvas, in, in.point + in.normal * .005f, project, visible);
        return;
    }
    if (!out.strip.empty())
        strip(list, canvas, in.item == microphoneItem ? contactStripY : thermalStripY, out.strip);
}

} // namespace venn
