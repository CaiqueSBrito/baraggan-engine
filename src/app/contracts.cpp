#include "contracts.hpp"
#include "../ui/theme.hpp"
#include "../ui/weather_forecast.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace venn {
namespace {
// Vista de cima com o norte (-Z) no alto: regiões, contratos conhecidos e o jogador.
void drawMap(const ContractSheet& sheet, std::string_view selected) {
    glm::vec2 low{sheet.player.x, sheet.player.z}, high = low;
    const auto grow = [&](glm::vec2 a, glm::vec2 b) { low = glm::min(low, a); high = glm::max(high, b); };
    for (const auto& region : sheet.regions) grow({region.bounds.x, region.bounds.y}, {region.bounds.z, region.bounds.w});
    for (const auto& entry : sheet.entries)
        if (entry.status != ContractEntry::Status::Unknown) grow({entry.site.x, entry.site.z}, {entry.site.x, entry.site.z});
    low -= 20.f;
    high += 20.f;

    const float width = ImGui::GetContentRegionAvail().x;
    const float height = std::min(width * .7f, ImGui::GetContentRegionAvail().y * .6f);
    if (width < 80.f || height < 80.f) return;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy({width, height});
    const float scale = std::min(width / (high.x - low.x), height / (high.y - low.y));
    const glm::vec2 middle = (low + high) * .5f;
    const auto place = [&](float x, float z) {
        return ImVec2{at.x + width * .5f + (x - middle.x) * scale, at.y + height * .5f + (z - middle.y) * scale};
    };
    auto& draw = *ImGui::GetWindowDrawList();
    draw.PushClipRect(at, {at.x + width, at.y + height}, true);
    draw.AddRectFilled(at, {at.x + width, at.y + height}, IM_COL32(28, 36, 34, 255));
    for (const auto& region : sheet.regions) {
        const auto a = place(region.bounds.x, region.bounds.y), b = place(region.bounds.z, region.bounds.w);
        draw.AddRect(a, b, theme::hairline);
        draw.AddText({a.x + 4.f, a.y + 2.f}, theme::hairline, region.name.c_str());
    }
    const ImVec2 self = place(sheet.player.x, sheet.player.z);
    const ContractEntry* focus = nullptr;
    for (const auto& entry : sheet.entries) {
        if (entry.status == ContractEntry::Status::Unknown) continue;
        if (entry.id == selected) focus = &entry;
        const bool chosen = entry.marked || entry.id == selected;
        const ImU32 color = chosen ? theme::amberInk : theme::ivoryInk;
        if (entry.area)
            draw.AddRect(place(entry.area->x, entry.area->y), place(entry.area->z, entry.area->w), color);
        const auto point = place(entry.site.x, entry.site.z);
        if (entry.marked) draw.AddLine(self, point, theme::amberInk, 1.f);
        draw.AddCircleFilled(point, chosen ? 5.f : 3.f, color);
    }
    // Um único rótulo, fora da linha de viagem e dos marcadores de casas vizinhas.
    if (focus) {
        const auto point = place(focus->site.x, focus->site.z);
        const auto title = focus->title;
        const float wrap = width - 12.f;
        auto* font = ImGui::GetFont();
        const float px = ImGui::GetFontSize();
        const auto size = theme::measure(font,px,title,wrap);
        const float x = at.x + 6.f + std::clamp(point.x-at.x-6.f-size.x*.5f,0.f,std::max(0.f,wrap-size.x));
        const float y = point.y-at.y > size.y+20.f ? point.y-size.y-15.f : point.y+15.f;
        draw.AddRectFilled({x-4.f,y-2.f},{x+size.x+4.f,y+size.y+2.f},theme::graphite);
        theme::ink(draw,font,px,{x,y},theme::amberInk,title,wrap);
    }
    glm::vec2 way{sheet.forward.x, sheet.forward.z};
    way = glm::dot(way, way) > 1e-6f ? glm::normalize(way) : glm::vec2{0.f, -1.f};
    const glm::vec2 side{-way.y, way.x};
    draw.AddTriangleFilled({self.x + way.x * 9.f, self.y + way.y * 9.f},
                           {self.x - way.x * 5.f + side.x * 5.f, self.y - way.y * 5.f + side.y * 5.f},
                           {self.x - way.x * 5.f - side.x * 5.f, self.y - way.y * 5.f - side.y * 5.f}, IM_COL32(122, 190, 160, 255));
    draw.PopClipRect();
}

// Rumo em oito direções; -Z é o norte.
const char* bearing(glm::vec3 from, glm::vec3 to) {
    static constexpr const char* names[]{"norte", "nordeste", "leste", "sudeste", "sul", "sudoeste", "oeste", "noroeste"};
    const float turn = std::atan2(to.x - from.x, from.z - to.z);
    return names[(int(std::lround(turn / (3.14159265f / 4.f))) + 8) % 8];
}
} // namespace

const char* statusName(ContractEntry::Status status) {
    switch (status) {
    case ContractEntry::Status::Unknown: return "unknown";
    case ContractEntry::Status::Offered: return "offered";
    case ContractEntry::Status::Accepted: return "accepted";
    case ContractEntry::Status::Running: return "running";
    case ContractEntry::Status::Suspended: return "suspended";
    case ContractEntry::Status::Concluded: return "concluded";
    case ContractEntry::Status::Abandoned: return "abandoned";
    }
    return "unknown";
}

std::vector<std::pair<ContractAction, const char*>> contractActions(const ContractEntry& entry) {
    using Status = ContractEntry::Status;
    using Action = ContractAction;
    std::vector<std::pair<Action, const char*>> out;
    switch (entry.status) {
    case Status::Offered: out.push_back({Action::Accept, "Aceitar contrato"}); break;
    case Status::Accepted:
    case Status::Suspended:
        if (entry.here) out.push_back({Action::Start, entry.status == Status::Accepted ? "Iniciar ocorrência" : "Retomar"});
        out.push_back({Action::Travel, "Ir direto ao local"});
        out.push_back({Action::Mark, "Ir pelo mapa"});
        out.push_back({Action::Abandon, "Abandonar contrato"});
        break;
    case Status::Running:
        if (entry.finished) out.push_back({Action::Conclude, "Concluir contrato"});
        out.push_back({Action::Travel, "Voltar ao local"});
        out.push_back({Action::Mark, "Ir pelo mapa"});
        out.push_back({Action::Suspend, "Recuar e suspender"});
        if (!entry.finished) out.push_back({Action::Abandon, "Abandonar contrato"});
        break;
    case Status::Unknown:
    case Status::Concluded:
    case Status::Abandoned: break;
    }
    return out;
}

std::optional<ContractChoice> drawContracts(const ContractSheet& sheet, std::string& selected, bool& open) {
    static constexpr const char* labels[]{"", "Ligação", "Aceito", "Em curso", "Suspenso", "Concluído", "Abandonado"};
    std::optional<ContractChoice> chosen;
    theme::pushField();
    if (ImGui::Begin("Contratos", &open, theme::fieldFlags)) {
        const ContractEntry* current = nullptr;
        for (const auto& entry : sheet.entries) {
            if (entry.status == ContractEntry::Status::Unknown) continue;
            if (selected.empty()) selected = entry.id;
            const std::string row = std::string(entry.title) + "  ·  " + labels[size_t(entry.status)] + "##" + std::string(entry.id);
            if (ImGui::Selectable(row.c_str(), entry.id == selected)) selected = entry.id;
            if (entry.id == selected) current = &entry;
        }
        if (!current) theme::fieldHint("Nenhum contrato por enquanto. Ligações chegam aqui; o que você encontrar no caminho também.");
        else {
            theme::fieldHeading(std::string(current->title).c_str());
            ImGui::TextWrapped("%.*s · %s", int(current->contractor.size()), current->contractor.data(), current->payment.c_str());
            ImGui::TextWrapped("%.*s", int(current->address.size()), current->address.data());
            ImGui::TextWrapped("%.*s", int(current->request.size()), current->request.data());
            if (current->here) ImGui::TextColored(theme::fieldAmber, "Você está no local.");
            else ImGui::TextColored(theme::fieldMuted, "%.0f m a %s", double(current->distance), bearing(sheet.player, current->site));
            for (const auto& [action, label] : contractActions(*current))
                if (ImGui::Button(label, {-FLT_MIN, 0})) chosen = ContractChoice{action, std::string(current->id)};
        }
        if (!sheet.notice.empty()) ImGui::TextWrapped("%.*s", int(sheet.notice.size()), sheet.notice.data());
        theme::fieldHeading("Mapa");
        drawMap(sheet, selected);
        if (sheet.weather && ImGui::CollapsingHeader("Previsão do tempo")) {
            theme::fieldHint("Tendências; mudanças locais podem fugir da previsão.");
            if (ImGui::BeginTable("##contract-weather", 3, ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Período");
                ImGui::TableSetupColumn("Tendência");
                ImGui::TableSetupColumn("Confiança");
                ImGui::TableHeadersRow();
                for (const auto& entry : sheet.weather->forecast()) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("+%02d h", entry.hoursAhead);
                    ImGui::TableSetColumnIndex(1);
                    const auto tendency = ui::weatherTendency(entry.tendency);
                    ImGui::TextUnformatted(tendency.data(), tendency.data() + tendency.size());
                    ImGui::TableSetColumnIndex(2);
                    const auto confidence = ui::weatherConfidence(entry.confidence);
                    ImGui::TextUnformatted(confidence.data(), confidence.data() + confidence.size());
                }
                ImGui::EndTable();
            }
        }
        theme::fieldHint("F4 ou Esc fecha. O relógio continua correndo.");
    }
    ImGui::End();
    theme::popField();
    return chosen;
}

} // namespace venn
