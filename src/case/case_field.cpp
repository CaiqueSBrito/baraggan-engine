#include "case.hpp"
#include "../gameplay/case_actions.hpp"
#include "../audio/audio.hpp"
#include "../gameplay/exploration.hpp"
#include "../platform/gamepad.hpp"
#include "../render/renderer.hpp"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace venn {
namespace {

// Relógio HH:MM a partir dos segundos desde 00:00.
std::string clockLabel(double seconds) {
    const int minute = int(std::fmod(std::fmod(seconds, 86400.) + 86400., 86400.) / 60.);
    char text[16];
    std::snprintf(text, sizeof text, "%02d:%02d", minute / 60, minute % 60);
    return text;
}

} // namespace

void Case::attachMedia(Renderer& renderer, Audio& audio) {
    renderer_ = &renderer;
    audio_ = &audio;
}

Notebook::Sources Case::sources() {
    Notebook::Sources sources;
    sources.contract = spec_.contractor + " · " + spec_.upperId();
    sources.title = spec_.title;
    sources.heading = spec_.upperId() + " · " + spec_.title;
    sources.brief = spec_.request + "  Cliente: " + spec_.client + " · " + spec_.address + ".";
    sources.clock = clockLabel(double(startSeconds) + double(state.elapsed) * double(clockScale));
    // Planta: um andar por nível de zona; contorno grosso nas paredes, detalhe em lajes e escadas.
    std::vector<float> levels;
    for (const Zone& zone : room_.zones)
        if (std::find(levels.begin(), levels.end(), zone.floor) == levels.end())
            levels.push_back(zone.floor);
    std::sort(levels.begin(), levels.end());
    for (const float level : levels) {
        Notebook::PlanFloor floor;
        floor.title = level < .5f ? "Térreo" : "Andar de cima";
        floor.scale = 16.f;
        for (const Zone& zone : room_.zones) {
            if (zone.floor != level) continue;
            const glm::vec2 corners[]{zone.low, {zone.high.x, zone.low.y}, zone.high, {zone.low.x, zone.high.y}};
            for (int c = 0; c < 4; ++c)
                floor.lines.push_back({corners[c], corners[(c + 1) % 4], false});
        }
        for (const NavSlab& slab : room_.slabs) {
            if (slab.top < level - .05f || slab.top > level + .45f) continue;
            const glm::vec2 corners[]{slab.low, {slab.high.x, slab.low.y}, slab.high, {slab.low.x, slab.high.y}};
            for (int c = 0; c < 4; ++c)
                floor.lines.push_back({corners[c], corners[(c + 1) % 4], true});
        }
        for (const StairFlight& flight : room_.flights) {
            if (std::abs(flight.floor - level) > .5f) continue;
            const glm::vec2 corners[]{{flight.rect.x, flight.rect.z},
                                      {flight.rect.y, flight.rect.z},
                                      {flight.rect.y, flight.rect.w},
                                      {flight.rect.x, flight.rect.w}};
            for (int c = 0; c < 4; ++c)
                floor.lines.push_back({corners[c], corners[(c + 1) % 4], true});
        }
        sources.floors.push_back(std::move(floor));
    }
    // Fitas arquivadas pelo gravador; a que toca fica marcada.
    const auto tapes = gadgets().archivedTapes();
    for (std::size_t i = 0; i < tapes.size(); ++i) {
        char title[40];
        std::snprintf(title, sizeof title, "Fita %02zu · %s", i + 1,
                      clockLabel(double(startSeconds) + tapes[i].recordedAt * double(clockScale)).c_str());
        sources.tapes.push_back({title, tapes[i].duration});
    }
    bool playing = false;
    double position = 0.0;
    const int transport = gadgets().tapeInTransport(playing, position);
    sources.playingTape = playing && transport >= 0 ? transport : -1;
    sources.tapeTime = position;
    sources.playTape = [this](int index) {
        if (index < 0) gadgets().stopTransport();
        else if (gadgets().loadArchiveTape(index)) gadgets().startPlayback(false);
    };
    return sources;
}

Tutorial::Context Case::tutorialContext(const Exploration& player) const {
    Tutorial::Context ctx;
    ctx.guideContext = true;
    ctx.inField = !seated();
    ctx.fieldFocused = !player.focused();
    ctx.capturing = ctx.photo = cameras().photoMode();
    ctx.pageClinic = careOpen();
    ctx.pageKit = items().bagOpen();
    ctx.cabin = ctx.seated = seated();
    const auto equipped = items().wielded();
    ctx.aiming = equipped == "espingarda";
    ctx.probing = player.inspection >= 0;
    ctx.handsOccupied = ctx.carrying = burdened();
    ctx.usingInstrument = !equipped.empty() || player.held >= 0;
    ctx.watching = watching();
    ctx.cameraPreview = placingCamera();
    if (systems_ && systems_->story) {
        ctx.routePrompt = story().objective();
        ctx.routeKeys = story().objectiveAction();
    }
    ctx.away = clinic().atHome();
    ctx.baneActive = threatened();
    ctx.baneBuried = clinic().buried();
    ctx.baneBusy = clinic().busy();
    ctx.caseBusy = aid();
    ctx.wounded = clinic().openWounds() > 0;
    ctx.canDepart = finished();
    return ctx;
}

std::string Case::controls() const {
    std::string text;
    int line = caseActions[0].line;
    for (const auto& action : caseActions) {
        if (!action.label) continue;
        if (!text.empty()) text += action.line == line ? " · " : "\n";
        text += action.label;
        line = action.line;
    }
    return text + "\n" + gadgets().controlsHelp();
}

std::string Case::stakes() const {
    return threatened() ? Tutorial::modeHelp(tutorial_.difficulty) : "";
}

std::string Case::reportTitle() const { return spec_.upperId() + " · " + spec_.title; }

void Case::situation(std::vector<Line>& out) const {
    using enum Line::Kind;
    out.push_back({Text, finished() ? "Inspeção concluída." : "Inspeção em andamento."});
    out.push_back({Text, "Vestígios registrados: " + std::to_string(tracesCollected()) + " de " + std::to_string(spec_.traces.size())});
}

std::vector<Dossier::Line> Case::reportLines() const {
    using enum Line::Kind;
    std::vector<Line> out{{Section, "Situação"}};
    situation(out);
    out.push_back({Section, "Pagamento"});
    const auto reais = [](const char* what, int amount) { return std::string(what) + ": R$ " + std::to_string(amount) + ",00"; };
    out.push_back({Text, reais("Valor combinado", agreedPayment)});
    if (received() > 0) out.push_back({Text, reais("Recebido", received())});
    else if (!spec_.hasCast() && finished()) out.push_back({Text, reais("A receber", spec_.payout(state.damaged))});
    if (state.damaged)
        out.push_back({Quiet, "Dano material registrado: desconto único de " + std::to_string(spec_.damageDiscount) + "% sobre o valor combinado."});
    return out;
}

} // namespace venn
