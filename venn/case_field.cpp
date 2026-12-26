#include "case.hpp"
#include "case_actions.hpp"
#include "audio.hpp"
#include "exploration.hpp"
#include "gamepad.hpp"
#include "renderer.hpp"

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

constexpr glm::vec3 up{0, 1, 0};
constexpr float parasiteForce = 60.f; // N·s de um golpe da criatura do elenco.

// Rota guiada da primeira noite: chegar, desembarcar, bater, conversar, instalar e vigiar.
constexpr std::array<Tutorial::RouteStep, 6> openingRoute{{
    {"Chegue à propriedade dos Venn.", "V ACELERA EM CASA"},
    {"Desembarque da F-1000.", "E SAI DA CABINE"},
    {"Contorne o canteiro e bata à porta da frente.", "E BATE À PORTA"},
    {"Converse com Mara sobre a casa.", "E CONVERSA"},
    {"Retire o kit na caçamba e instale uma câmera com vista para os acessos.", "J RETIRA · P INSTALA"},
    {"Volte à cabine e vigie até o movimento aparecer.", "X VIGIA"},
}};

// Relógio HH:MM a partir dos segundos desde 00:00.
std::string clockLabel(double seconds) {
    const int minute = int(std::fmod(std::fmod(seconds, 86400.) + 86400., 86400.) / 60.);
    char text[16];
    std::snprintf(text, sizeof text, "%02d:%02d", minute / 60, minute % 60);
    return text;
}

// Corpo cujo retângulo contém o ponto XZ.
bool bodyContains(const Body& body, const glm::vec2& point) {
    const glm::vec2 offset = point - body.center;
    const glm::vec2 side{-body.axis.y, body.axis.x};
    return std::abs(glm::dot(offset, body.axis)) <= body.half.x &&
           std::abs(glm::dot(offset, side)) <= body.half.y;
}

// Chão sob o ponto: topo de laje ou de móvel de apoio; vazio quando nada serve.
std::optional<glm::vec3> groundAt(const Room& room, const glm::vec3& desired) {
    std::optional<glm::vec3> best;
    const glm::vec2 point{desired.x, desired.z};
    const auto consider = [&](float top) {
        if (top <= desired.y + .05f && (!best || top > best->y))
            best = glm::vec3{desired.x, top, desired.z};
    };
    for (const NavSlab& slab : room.slabs)
        if (point.x >= slab.low.x && point.x <= slab.high.x && point.y >= slab.low.y &&
            point.y <= slab.high.y)
            consider(slab.top);
    for (int i = room.doors; i < int(room.bodies.size()); ++i) {
        if (!room.collides(i)) continue;
        const Body& body = room.bodies[std::size_t(i)];
        if (body.top - body.bottom < .18f || body.top - body.bottom > .75f) continue; // parede não é apoio
        if (bodyContains(body, point)) consider(body.top);
    }
    if (!best) consider(0.f); // fora da casa, o terreno está em zero
    if (best && best->y < desired.y - 1.4f) return {}; // vão da escada ou laje aberta não serve de apoio
    return best;
}

// Móvel de apoio intacto sob o ponto, com o topo na faixa de altura indicada.
bool surfaceIntact(const Room& room, glm::vec2 point, float low, float high) {
    for (int i = room.doors; i < int(room.bodies.size()); ++i) {
        if (!room.collides(i)) continue;
        const Body& body = room.bodies[std::size_t(i)];
        if (body.top < low || body.top > high || !bodyContains(body, point)) continue;
        return true;
    }
    return false;
}

} // namespace

void Case::attachMedia(Renderer& renderer, Audio& audio) {
    renderer_ = &renderer;
    audio_ = &audio;
}

void Case::wireModules() {
    consequences_.attach(state);
    if (spec_.venn()) consequences_.setPayee(Mara);
    consequences_.setGroundSampler([this](const glm::vec3& desired) { return groundAt(room_, desired); });
    consequences_.setMedicalConsumer([this](P06Treatment treatment) {
        return clinic_.consumeMedical(treatment == P06Treatment::Clean
                                           ? Clinic::Treatment::Clean
                                           : Clinic::Treatment::Bandage);
    });
    if (spec_.venn()) tutorial_.setRoute("Primeira noite", openingRoute);
    else routePending_ = false;
    state.difficulty = tutorial_.difficulty;
}

void Case::feedConsequences(const Exploration& player, const View& view) {
    const glm::vec3 feet = player.feet();
    consequences_.setPlayerPose(feet, std::atan2(view.forward.x, view.forward.z));
    // O banco do passageiro recebe e devolve a vítima pela porta dele, com o jogador a pé.
    consequences_.setTruck(spec_.cab, atPassengerDoor(view), passengerSeat, passengerStep, 1.5707963f);
    // Móveis de apoio: cama do casal e sofá da sala; sem eles ninguém descansa.
    const bool bedUsable = surfaceIntact(room_, {bed_.x, bed_.z}, 3.2f, 3.9f);
    const bool sofaUsable = surfaceIntact(room_, {sofa.x, sofa.z}, .2f, .9f);
    consequences_.clearFurniture();
    FurnitureSpot spot;
    if (bedUsable) {
        spot.id = "DoubleBed";
        spot.seat = bed_;
        spot.usable = true;
        consequences_.setFurniture(spot);
    }
    if (sofaUsable) {
        spot = {};
        spot.id = "Sofa";
        spot.seat = {sofa.x, .45f, sofa.z};
        spot.usable = true;
        consequences_.setFurniture(spot);
    }
    // Reserva junto à mesa de cabeceira: destruída por tiro, ou inacessível quando
    // o colapso derruba o piso do quarto em volta dela.
    ReserveAccess access;
    access.exists = true;
    access.destroyed = consequences_.isSourceDestroyed(kP06ReserveSite);
    access.floorMissing = structureFailed_ &&
        glm::length(xz(collapsePoint_) - xz(money)) < 2.2f;
    access.payeeFound = state.actors[Mara].alive;
    access.reachableFromFront = access.reachableFromRear = true;
    consequences_.setReserveAccess(access);
    HabitabilityInput input;
    input.diningTableUsable = room_.collides(room_.table());
    input.sofaUsable = sofaUsable;
    for (int i = 0; i < Consequences::kResidentCount; ++i) {
        auto& resident = input.residents[std::size_t(i)];
        const glm::vec3 at = state.actors[i].feet;
        resident.outside = room_.zone(at + up * 1.2f) == nullptr;
        resident.escape = true;
        resident.hygiene = true;
        resident.food = input.diningTableUsable;
        resident.rest = bedUsable || sofaUsable;
        resident.living = !structureFailed_ || glm::length(xz(at) - xz(collapsePoint_)) > 2.2f;
    }
    consequences_.setHabitabilityInput(input);
}

void Case::consumeHits(const Exploration& player, const View& view) {
    if (!state.hitCount) return;
    const glm::vec3 feet = player.feet();
    // A clínica espera o yaw em graus (contato por região do corpo).
    const float yaw = glm::degrees(std::atan2(view.forward.x, -view.forward.z));
    const float eyeHeight = view.eye.y - feet.y;
    for (std::size_t i = 0; i < std::size_t(state.hitCount); ++i) {
        const Hit& hit = state.hits[i];
        if (hit.victim < 0) clinic_.hit(hit.at, feet, yaw, eyeHeight, hit.piercing, state.difficulty);
        else {
            const auto id = bodyId(hit.victim);
            if (hit.cause == Cause::Creature && std::ranges::find(blows_, id, &Blow::id) == blows_.end())
                blow(id, hit.at, hit.at - state.actors[Parasite].feet, parasiteForce);
            consequences_.hit(hit, state);
        }
    }
    state.hitCount = 0;
}

Notebook::Sources Case::buildSources() {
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
    const auto tapes = electronics_.archivedTapes();
    for (std::size_t i = 0; i < tapes.size(); ++i) {
        char title[40];
        std::snprintf(title, sizeof title, "Fita %02zu · %s", i + 1,
                      clockLabel(double(startSeconds) + tapes[i].recordedAt * double(clockScale)).c_str());
        sources.tapes.push_back({title, tapes[i].duration});
    }
    bool playing = false;
    double position = 0.0;
    const int transport = electronics_.tapeInTransport(playing, position);
    sources.playingTape = playing && transport >= 0 ? transport : -1;
    sources.tapeTime = position;
    sources.playTape = [this](int index) {
        if (index < 0) electronics_.stopTransport();
        else if (electronics_.loadArchiveTape(index)) electronics_.startPlayback(false);
    };
    return sources;
}

Tutorial::Context Case::tutorialContext(const Exploration& player) const {
    Tutorial::Context ctx;
    ctx.guideContext = true;
    ctx.inField = !inCab_;
    ctx.fieldFocused = !player.focused();
    ctx.capturing = ctx.photo = cameras_.photoMode();
    ctx.pageClinic = clinicOpen_;
    ctx.pageKit = inventoryOpen_;
    ctx.cabin = ctx.seated = inCab_;
    const auto equipped = inventory_.equipped();
    ctx.aiming = equipped == Tool::Shotgun;
    ctx.probing = player.inspection >= 0;
    ctx.handsOccupied = ctx.carrying = consequences_.carrying();
    ctx.usingInstrument = equipped.has_value() || player.held >= 0;
    ctx.watching = watch_;
    ctx.cameraPreview = !inCab_ && !notebook_.visible() && !finished() &&
        equipped == Tool::Camera && inventory_.inHand(Tool::Camera) > 0;
    ctx.openingRoutePending = routePending_;
    ctx.openingStep = routePending_ ? routeStep_ : -1;
    ctx.away = clinic_.atHome();
    ctx.baneActive = state.actors[Parasite].alive;
    ctx.baneBuried = clinic_.buried();
    ctx.baneBusy = clinic_.busy();
    ctx.caseBusy = consequences_.caseBusy();
    ctx.wounded = clinic_.openWounds() > 0;
    ctx.canDepart = finished();
    ctx.corpseResting = !state.actors[Parasite].alive && consequences_.creatureBuried();
    ctx.hammerEquipped = equipped == Tool::Hammer && inventory_.inHand(Tool::Hammer) > 0;
    ctx.hammerCut = weakBody_ >= 0 && player.target == weakBody_;
    ctx.canProbe = ctx.hammerCut && ctx.usingInstrument;
    const int victim = consequences_.fieldVictim();
    if (victim >= 0) {
        const ResidentState& resident = consequences_.resident(victim);
        ctx.victimInField = true;
        ctx.victimBuried = resident.buried;
        ctx.victimDead = resident.physical == Physical::Dead;
        ctx.victimCritical = resident.physical == Physical::Critical;
        ctx.victimSheltered = consequences_.residentSheltered(victim);
    }
    return ctx;
}

void Case::advanceRoute() {
    if (!routePending_) return;
    switch (routeStep_) {
    case 0: // Chegada: concluída assim que o jogo começa.
        routeStep_ = 1;
        break;
    case 1: // Desembarque.
        if (!inCab_) routeStep_ = 2;
        break;
    case 2: // Bater à porta.
        if (visit_ != DoorVisit::Waiting) routeStep_ = 3;
        break;
    case 3: // Conversa com Mara.
        if (interviews_[Mara] > 0) routeStep_ = 4;
        break;
    case 4: { // Instalação da câmera.
        const auto installed = [this](const Device& device) { return device.kind == DeviceKind::Camera; };
        if (std::any_of(devices_.begin(), devices_.end(), installed)) routeStep_ = 5;
        break;
    }
    case 5: // Vigia na cabine encerra a rota.
        if (watch_) routePending_ = false;
        break;
    default:
        routePending_ = false;
        break;
    }
}

void Case::drawGuide() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport->WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({viewport->WorkPos.x + edge, viewport->WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, 640.f)),
                              std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {0.016f, 0.016f, 0.024f, 0.855f});
    ImGui::PushStyleColor(ImGuiCol_Border, {0.7f, 0.585f, 0.35f, 0.545f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 11.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14.f, 12.f});
    constexpr ImGuiWindowFlags panelFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;
    if (ImGui::Begin("Guia###venn_case_guide", nullptr, panelFlags)) {
        ImGui::TextUnformatted(padHint("Guia de campo · F1 fecha", "Guia de campo · {B} fecha"));
        ImGui::Spacing();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const bool changed = tutorial_.drawModes(*ImGui::GetWindowDrawList(), origin,
                                                 {ImGui::GetContentRegionAvail().x, 52.f},
                                                 state.actors[Parasite].alive);
        ImGui::Dummy({0.f, 58.f});
        if (changed && audio_) audio_->ui("ui_move", .35f);
        ImGui::SeparatorText("Controles");
        static const std::string controls = [] {
            std::string text;
            int line = caseActions[0].line;
            for (const auto& action : caseActions) {
                if (!action.label) continue;
                if (!text.empty()) text += action.line == line ? " · " : "\n";
                text += action.label;
                line = action.line;
            }
            return text;
        }();
        if (const char* pad = padGuide()) ImGui::TextWrapped("%s", pad);
        else {
            ImGui::TextWrapped("%s", controls.c_str());
            ImGui::TextWrapped("%s", electronics_.controlsHelp());
        }
        ImGui::Spacing();
        ImGui::TextDisabled("%s", padHint("Setas esquerda/direita trocam a dificuldade · F2 pula a rota guiada",
                                          "{LB}/{RB} trocam a dificuldade"));
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void Case::drawReport() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport->WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({viewport->WorkPos.x + edge, viewport->WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, 560.f)),
                              std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {0.016f, 0.016f, 0.024f, 0.855f});
    ImGui::PushStyleColor(ImGuiCol_Border, {0.7f, 0.585f, 0.35f, 0.545f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 11.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14.f, 12.f});
    constexpr ImGuiWindowFlags panelFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;
    if (ImGui::Begin("Relatório###venn_case_report", nullptr, panelFlags)) {
        const std::string heading = spec_.upperId() + " · " + spec_.title;
        ImGui::TextUnformatted(heading.c_str());
        ImGui::Spacing();
        ImGui::SeparatorText("Situação");
        if (!spec_.venn()) {
            ImGui::TextWrapped("%s", finished() ? "Inspeção concluída." : "Inspeção em andamento.");
            ImGui::Text("Vestígios registrados: %zu de %zu", tracesCollected(), spec_.traces.size());
        } else {
            ImGui::TextWrapped("%s", consequences_.reportStatus().c_str());
            if (const std::string& note = consequences_.notice(); !note.empty())
                ImGui::TextDisabled("%s", note.c_str());
            ImGui::SeparatorText("Moradores");
        }
        for (int i = 0; spec_.venn() && i < Parasite; ++i) {
            const ResidentState& resident = consequences_.resident(i);
            const char* text = resident.physical == Physical::Dead     ? "não sobreviveu"
                               : resident.buried                       ? "sob os escombros"
                               : resident.physical == Physical::Critical ? "em estado crítico"
                               : resident.physical == Physical::Stabilized ? "estabilizado"
                               : resident.physical == Physical::Injured ? "ferido, mas de pé"
                                                                        : "bem";
            ImGui::BulletText("%s: %s", speakers[std::size_t(i)], text);
        }
        ImGui::SeparatorText("Pagamento");
        ImGui::Text("Valor combinado: R$ %d,00", agreedPayment);
        if (received_ > 0) ImGui::Text("Recebido: R$ %d,00", received_);
        else if (!spec_.venn() && finished())
            ImGui::Text("A receber: R$ %d,00", spec_.payout(state.damaged));
        if (state.damaged)
            ImGui::TextDisabled("Dano material registrado: desconto único de %d%% sobre o valor combinado.",
                                spec_.damageDiscount);
        ImGui::Spacing();
        ImGui::TextDisabled("%s", padHint("F6 fecha", "{B} fecha"));
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void Case::settlePayment() {
    const int paid = consequences_.paidAmount();
    if (paid <= received_) return;
    received_ = paid;
    if (recordPayment(paid)) {
        feedback_ = "Recompensa do contrato registrada: R$ " + std::to_string(paid) + ",00.";
    } else {
        feedback_ = "O recebimento não pôde ser gravado no arquivo. Salve de novo com F5.";
    }
    feedbackHold_ = 6.f;
}

} // namespace venn
