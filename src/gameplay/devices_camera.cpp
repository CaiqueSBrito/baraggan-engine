#include "devices_camera.hpp"
#include "snapshot.hpp"
#include "../platform/gamepad.hpp"
#include "../actors/creature.hpp"
#include "occurrence.hpp"
#include "../render/renderer.hpp"
#include "../ui/field_sheet.hpp"

#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_timer.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace venn {
namespace {

constexpr std::uint32_t feedWidth = 256;
constexpr std::uint32_t feedHeight = 144;
constexpr std::uint32_t photoWidth = 1024;
constexpr std::uint32_t photoHeight = 576;
constexpr float defaultPhotoFov = 57.f;
constexpr float minimumPhotoFov = 14.f;
constexpr float maximumPhotoFov = 75.f;
constexpr float photoFovStep = 5.f;
constexpr float degreesToRadians = 3.14159265358979323846f / 180.f;
constexpr double previewPeriod = 1.0 / 12.0;
// 2,8 Hz por câmera: acima de 2 Hz mesmo com duas instaladas.
constexpr double recordPeriod = 0.36;
constexpr double playbackStep = 0.45;
constexpr std::size_t maximumFramesPerRecord = 24;
constexpr std::size_t maximumFramesTotal = 40;
constexpr std::size_t maximumInactiveRecords = 6;
constexpr std::size_t maximumLoadedRecords = 16;
constexpr std::size_t saveFrameBudget = 4'300'000;
constexpr std::uint64_t maximumPersistBytes = 8ull * 1024ull * 1024ull;
constexpr int saveVersion = 1;
constexpr glm::vec3 upVector{0.f, 1.f, 0.f};

bool finite(glm::vec3 value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

glm::vec3 unit(glm::vec3 value, glm::vec3 fallback = {0.f, 0.f, 1.f}) {
    const float squared = glm::dot(value, value);
    return squared > 1e-10f && std::isfinite(squared) ? value / std::sqrt(squared) : fallback;
}

std::string clockLabel(double seconds) {
    long long whole = static_cast<long long>(std::floor(std::fmod(std::max(0.0, seconds), 86400.0)));
    if (whole < 0) whole = 0;
    const long long hours = whole / 3600;
    const long long minutes = (whole % 3600) / 60;
    const long long secs = whole % 60;
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld:%02lld", hours, minutes, secs);
    return buffer;
}

// Moldura e legenda do modo foto, sem janela ImGui (paridade com PhotoFinder).
void drawPhotoFinder(float fov) {
    const FieldSheet sheet(*ImGui::GetBackgroundDrawList());
    sheet.fade(sheet.left(), 620, sheet.right() - sheet.left(), sheet.bottom() - 620, IM_COL32(8, 16, 23, 222), FieldSheet::Side::Up);
    sheet.border(160, 90, 1280, 720, FieldSheet::line);
    sheet.corners(160, 90, 1280, 720, 42, FieldSheet::ivory);
    sheet.bar(792, 448, 17, 4, IM_COL32(5, 7, 7, 170));
    sheet.bar(798, 442, 4, 17, IM_COL32(5, 7, 7, 170));
    sheet.bar(793, 449, 15, 2, FieldSheet::ivory);
    sheet.bar(799, 443, 2, 15, FieldSheet::ivory);

    const float denominator = std::tan(std::clamp(fov, 1.f, 179.f) * .5f * degreesToRadians);
    const float magnification = denominator > 0.f
                                    ? std::tan(28.5f * degreesToRadians) / denominator
                                    : 1.f;
    char label[160];
    std::snprintf(label, sizeof(label),
                  "35 mm   /   %.1f ×   /   %s", magnification,
                  padHint("Roda: zoom     Clique para fotografar", "D-pad cima/baixo: zoom     {RT} para fotografar"));
    sheet.label(202, 736, 1190, 50, label, 18, FieldSheet::ivory, FieldSheet::Face::Mono);
    sheet.key(110, 816, padHint("Esc", "{B}"), "Voltar");
}

// O que a câmera na mão verá, no alto à direita, fora da área da mira.
void drawPreview(std::uint64_t texture, bool cast) {
    using Face = FieldSheet::Face;
    const FieldSheet sheet(*ImGui::GetBackgroundDrawList());
    const float x = sheet.right() - 400, y = 64;
    sheet.fill(x - 5, y - 5, 330, cast ? 280.f : 224.f, IM_COL32(8, 16, 23, 236));
    if (texture) sheet.image(texture, x, y, 320, 180);
    else sheet.label(x, y, 320, 180, "Capturando prévia...", 18, FieldSheet::muted, Face::Serif, FieldSheet::Align::Center);
    sheet.fade(x, y, 320, 70, IM_COL32(8, 16, 23, 225), FieldSheet::Side::Down);
    sheet.border(x, y, 320, 180, FieldSheet::line);
    sheet.corners(x, y, 320, 180, 18, FieldSheet::ivory);
    sheet.label(x + 16, y + 6, 280, 32, "PRÉVIA", 16, FieldSheet::amber, Face::Mono);
    if (!cast) return sheet.label(x + 6, y + 184, 308, 30, "O que a câmera verá deste ponto.", 16, FieldSheet::muted);
    sheet.label(x + 6, y + 184, 308, 28, padHint("[P] Instalar câmera"), 16, FieldSheet::amber, Face::Mono);
    sheet.label(x + 6, y + 212, 308, 28, "Roda do mouse: girar", 16, FieldSheet::ivory);
    sheet.label(x + 6, y + 240, 308, 28, padHint("[M] Monitor de câmeras"), 16, FieldSheet::muted, Face::Mono);
}

std::string intervalLabel(double from, double to) {
    double delta = std::fmod(to - from + 43200.0, 86400.0);
    if (delta < 0.0) delta += 86400.0;
    delta -= 43200.0;
    const long long rounded = static_cast<long long>(std::llround(std::abs(delta)));
    if (rounded == 0) return "mesmo instante";
    const char sign = delta < 0.0 ? '-' : '+';
    const long long hours = rounded / 3600;
    const long long minutes = (rounded % 3600) / 60;
    const long long secs = rounded % 60;
    char buffer[40];
    if (hours > 0)
        std::snprintf(buffer, sizeof(buffer), "%c%02lld:%02lld:%02lld", sign, hours, minutes, secs);
    else
        std::snprintf(buffer, sizeof(buffer), "%c%02lld:%02lld", sign, minutes, secs);
    return buffer;
}

const char* b64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string encodeBase64(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    std::size_t index = 0;
    while (index + 3 <= bytes.size()) {
        const std::uint32_t value = (std::uint32_t(bytes[index]) << 16) |
                                    (std::uint32_t(bytes[index + 1]) << 8) |
                                    std::uint32_t(bytes[index + 2]);
        out.push_back(b64Alphabet[(value >> 18) & 63u]);
        out.push_back(b64Alphabet[(value >> 12) & 63u]);
        out.push_back(b64Alphabet[(value >> 6) & 63u]);
        out.push_back(b64Alphabet[value & 63u]);
        index += 3;
    }
    const std::size_t remainder = bytes.size() - index;
    if (remainder == 1) {
        const std::uint32_t value = std::uint32_t(bytes[index]) << 16;
        out.push_back(b64Alphabet[(value >> 18) & 63u]);
        out.push_back(b64Alphabet[(value >> 12) & 63u]);
        out.push_back('=');
        out.push_back('=');
    } else if (remainder == 2) {
        const std::uint32_t value = (std::uint32_t(bytes[index]) << 16) |
                                    (std::uint32_t(bytes[index + 1]) << 8);
        out.push_back(b64Alphabet[(value >> 18) & 63u]);
        out.push_back(b64Alphabet[(value >> 12) & 63u]);
        out.push_back(b64Alphabet[(value >> 6) & 63u]);
        out.push_back('=');
    }
    return out;
}

int base64Value(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

std::vector<std::uint8_t> decodeBase64(const std::string& text, std::size_t expected) {
    const std::size_t encoded = ((expected + 2) / 3) * 4;
    if (text.size() != encoded) throw std::runtime_error("pixels: tamanho base64 inválido");
    std::vector<std::uint8_t> out;
    out.reserve(expected);
    for (std::size_t index = 0; index < text.size(); index += 4) {
        const int a = base64Value(text[index]);
        const int b = base64Value(text[index + 1]);
        if (a < 0 || b < 0) throw std::runtime_error("pixels: caractere base64 inválido");
        const bool last = index + 4 == text.size();
        const bool pad2 = text[index + 2] == '=';
        const bool pad3 = text[index + 3] == '=';
        if (pad2 && !pad3) throw std::runtime_error("pixels: preenchimento base64 inválido");
        if ((pad2 || pad3) && !last) throw std::runtime_error("pixels: preenchimento base64 fora do fim");
        const int c = pad2 ? 0 : base64Value(text[index + 2]);
        const int d = pad3 ? 0 : base64Value(text[index + 3]);
        if (c < 0 || d < 0) throw std::runtime_error("pixels: caractere base64 inválido");
        const std::uint32_t value = (std::uint32_t(a) << 18) | (std::uint32_t(b) << 12) |
                                    (std::uint32_t(c) << 6) | std::uint32_t(d);
        out.push_back(std::uint8_t((value >> 16) & 0xffu));
        if (!pad2) out.push_back(std::uint8_t((value >> 8) & 0xffu));
        if (!pad3) out.push_back(std::uint8_t(value & 0xffu));
    }
    if (out.size() != expected) throw std::runtime_error("pixels: quantidade decodificada inválida");
    return out;
}

std::uint64_t jsonUnsigned(const nlohmann::json& value, const char* what) {
    if (!value.is_number_integer() && !value.is_number_unsigned())
        throw std::runtime_error(std::string(what) + " não é inteiro");
    if (value.is_number_integer() && value.get<std::int64_t>() < 0)
        throw std::runtime_error(std::string(what) + " é negativo");
    return value.get<std::uint64_t>();
}

double jsonFinite(const nlohmann::json& value, const char* what) {
    if (!value.is_number()) throw std::runtime_error(std::string(what) + " não é número");
    const double number = value.get<double>();
    if (!std::isfinite(number)) throw std::runtime_error(std::string(what) + " não é finito");
    return number;
}

glm::vec3 jsonVector(const nlohmann::json& value, const char* what, const OriginFrame& origin, const HeightGrid* grid) {
    if (!value.is_array() || value.size() != 3)
        throw std::runtime_error(std::string(what) + " deve ter três coordenadas");
    if (!snapshot::savedPoint(value, grid)) throw std::runtime_error(std::string(what) + " fora dos limites");
    return snapshot::readPoint(origin,value);
}

// Enquadramento interno de 78° verticais (16:9), o mesmo usado por captureFeed.
int detectSubject(const Room& room, const View& view, const GameState& game,
                  const CameraSurveillance::Placement& placement, glm::vec3& target) {
    const glm::vec3 lens = placement.position;
    const glm::vec3 forward = unit(placement.forward);
    const glm::vec3 right = unit(glm::cross(forward, upVector), {1.f, 0.f, 0.f});
    const glm::vec3 cameraUp = glm::cross(right, forward);
    constexpr float tanHalfVertical = .809784f; // tan(39°)
    const float tanHalfHorizontal = tanHalfVertical * float(feedWidth) / float(feedHeight);

    const auto framed = [&](int index, glm::vec3& point) -> bool {
        const Actor& actor = game.actors[index];
        if (!actor.visible) return false;
        point = actor.feet + upVector * (.59f * game.members[index].height);
        const glm::vec3 offset = point - lens;
        const float depth = glm::dot(offset, forward);
        if (depth <= .08f || depth > 12.f) return false;
        if (std::abs(glm::dot(offset, right)) > depth * tanHalfHorizontal) return false;
        if (std::abs(glm::dot(offset, cameraUp)) > depth * tanHalfVertical) return false;
        return visible(room, view, lens, point);
    };

    glm::vec3 point{};
    int best = -1;
    float nearest = std::numeric_limits<float>::max();
    glm::vec3 bestPoint{};
    for (int index = 0; index < int(game.members.size()); ++index) {
        if (!framed(index, point)) continue;
        if (game.members[index].creature) {
            target = point;
            return index;
        }
        const float depth = glm::dot(point - lens, forward);
        if (depth < nearest) {
            nearest = depth;
            best = index;
            bestPoint = point;
        }
    }
    if (best >= 0) target = bestPoint;
    return best;
}

} // namespace

struct CameraSurveillance::State {
    const GameState* cast = nullptr;
    std::vector<Record> records;
    std::uint64_t nextSerial = 1;
    std::uint64_t nextFrameId = 1;
    std::unordered_map<std::uint64_t, glm::vec3> targets;
    std::vector<std::pair<std::uint64_t, double>> lastCapture;

    bool previewActive = false, previewAllowed = true;
    Placement previewPlacement;
    std::uint64_t previewTex = 0;
    std::uint64_t liveTex = 0, liveSerial = 0;
    double lastLive = -1;
    double lastPreviewCapture = -1.0;

    bool monitorOpen = false;
    bool compareView = false;
    bool browsing = false, enlarged = false; // A lista do arquivo aberta; a imagem aproximada.
    std::uint64_t selectedSerial = 0;
    std::uint64_t compareSerial = 0;
    std::uint64_t replayFrameId = 0;
    std::uint64_t compareFrameId = 0;
    bool liveView = true;
    bool playing = false;
    double playTimer = 0.0;
    std::uint64_t primaryTex = 0;
    std::uint64_t compareTex = 0;
    std::uint64_t shownPrimaryId = 0;
    std::uint64_t shownCompareId = 0;
    bool exportRequested = false;
    Export pendingExport;
    std::string exportMessage;
    bool exportOk = false;

    // Estado transiente do modo foto: não vai para save()/load().
    bool photoActive = false;
    bool photoZoomed = false; // O visor ampliou a vista no quadro anterior.
    float photoFov = defaultPhotoFov;
    bool photoRequest = false;
    std::optional<PhotoCapture> pendingPhoto;
    // Captura em voo na GPU: foto, gravação de uma câmera (serial) ou prévia.
    struct PendingFeed {
        std::optional<PhotoCapture> photo;
        bool live = false;
        std::uint64_t serial = 0;
        Frame frame;
        glm::vec3 target{};
    };
    std::optional<PendingFeed> pendingFeed;
    std::deque<std::string> pendingSounds;

    void enqueueSound(const char* clip) {
        pendingSounds.emplace_back(clip);
    }

    void resetPhotoTransient() {
        photoActive = false;
        photoFov = defaultPhotoFov;
        photoRequest = false;
        pendingPhoto.reset();
        pendingSounds.clear();
    }

    Record* record(std::uint64_t serial) {
        for (auto& item : records)
            if (item.serial == serial) return &item;
        return nullptr;
    }

    const Record* record(std::uint64_t serial) const {
        for (const auto& item : records)
            if (item.serial == serial) return &item;
        return nullptr;
    }

    static const Frame* frame(const Record& item, std::uint64_t id) {
        for (const auto& candidate : item.frames)
            if (candidate.id == id) return &candidate;
        return nullptr;
    }

    static int indexOf(const Record& item, std::uint64_t id) {
        for (std::size_t index = 0; index < item.frames.size(); ++index)
            if (item.frames[index].id == id) return static_cast<int>(index);
        return -1;
    }

    const Frame* desiredPrimary(const Record& item) const {
        if (item.frames.empty()) return nullptr;
        if (liveView && item.active) return &item.frames.back();
        if (const Frame* selected = frame(item, replayFrameId)) return selected;
        return &item.frames.back();
    }

    const Frame* desiredCompare(const Record& item) const {
        if (item.frames.empty()) return nullptr;
        if (const Frame* selected = frame(item, compareFrameId)) return selected;
        return &item.frames.front();
    }

    std::uint64_t defaultSerial(std::uint64_t avoid) const {
        if (records.empty()) return 0;
        if (avoid != 0) {
            for (auto it = records.rbegin(); it != records.rend(); ++it)
                if (it->serial != avoid) return it->serial;
            if (record(avoid)) return avoid;
        }
        for (auto it = records.rbegin(); it != records.rend(); ++it)
            if (it->active) return it->serial;
        return records.back().serial;
    }

    void ensureSelection() {
        if (records.empty()) {
            selectedSerial = 0;
            compareSerial = 0;
            replayFrameId = 0;
            compareFrameId = 0;
            liveView = false;
            playing = false;
            primaryTex = 0;
            shownPrimaryId = 0;
            compareTex = 0;
            shownCompareId = 0;
            return;
        }
        if (!record(selectedSerial)) {
            selectedSerial = defaultSerial(0);
            const Record* selected = record(selectedSerial);
            liveView = selected && selected->active;
            replayFrameId = selected && !selected->frames.empty() ? selected->frames.back().id : 0;
            playing = false;
            playTimer = 0.0;
            primaryTex = 0;
            shownPrimaryId = 0;
            compareSerial = selectedSerial;
            compareFrameId = 0;
            compareTex = 0;
            shownCompareId = 0;
        }
        Record* selected = record(selectedSerial);
        if (!selected) {
            selectedSerial = 0;
            return;
        }
        if (liveView && !selected->active) liveView = false;
        if (selected->frames.empty()) {
            replayFrameId = 0;
            playing = false;
        } else if (!frame(*selected, replayFrameId)) {
            replayFrameId = selected->frames.back().id;
        }
        if (!record(compareSerial)) {
            compareSerial = selectedSerial;
            compareFrameId = 0;
            compareTex = 0;
            shownCompareId = 0;
        }
        if (compareView) ensureCompare();
    }

    void ensureCompare() {
        if (records.empty()) {
            compareSerial = 0;
            compareFrameId = 0;
            compareTex = 0;
            shownCompareId = 0;
            return;
        }
        if (!record(compareSerial)) {
            compareSerial = defaultSerial(selectedSerial);
            compareFrameId = 0;
            compareTex = 0;
            shownCompareId = 0;
        }
        Record* selected = record(compareSerial);
        if (!selected) {
            compareSerial = selectedSerial;
            selected = record(compareSerial);
        }
        if (!selected || selected->frames.empty()) {
            compareFrameId = 0;
            compareTex = 0;
            shownCompareId = 0;
            return;
        }
        if (!frame(*selected, compareFrameId)) compareFrameId = selected->frames.front().id;
    }

    void selectRecord(std::uint64_t serial) {
        if (selectedSerial == serial) return;
        if (!record(serial)) return;
        selectedSerial = serial;
        const Record* selected = record(serial);
        liveView = selected->active;
        replayFrameId = selected->frames.empty() ? 0 : selected->frames.back().id;
        playing = false;
        playTimer = 0.0;
        primaryTex = 0;
        shownPrimaryId = 0;
        if (compareView) ensureCompare();
    }

    void setMonitorOpen(bool open) {
        if (monitorOpen == open) return;
        monitorOpen = open;
        browsing = enlarged = playing = false;
        playTimer = 0.0;
        primaryTex = 0;
        shownPrimaryId = 0;
        compareTex = 0;
        shownCompareId = 0;
        if (open) {
            if (photoActive) photoActive = false;
            photoRequest = false;
            ensureSelection();
            if (const auto* selected = record(selectedSerial)) liveView = selected->active;
            if (compareView) ensureCompare();
        }
    }

    // O monitor na folha dada. Verdadeiro: o jogador pediu para fechar.
    bool drawMonitor(FieldSheet& sheet);

    double lastWall(std::uint64_t serial) const {
        for (const auto& [id, stamp] : lastCapture)
            if (id == serial) return stamp;
        return -1.0;
    }

    void setLastWall(std::uint64_t serial, double stamp) {
        for (auto& [id, value] : lastCapture) {
            if (id == serial) {
                value = stamp;
                return;
            }
        }
        lastCapture.emplace_back(serial, stamp);
    }

    void eraseFrame(Record& item, std::size_t index) {
        if (index >= item.frames.size()) return;
        targets.erase(item.frames[index].id);
        item.frames.erase(item.frames.begin() + static_cast<std::ptrdiff_t>(index));
    }

    void appendFrame(Record& item, Frame&& frame, glm::vec3 target) {
        targets[frame.id] = target;
        item.frames.push_back(std::move(frame));
        while (item.frames.size() > maximumFramesPerRecord) eraseFrame(item, 0);
        std::size_t total = 0;
        for (const auto& candidate : records) total += candidate.frames.size();
        while (total > maximumFramesTotal) {
            Record* oldestRecord = nullptr;
            std::size_t oldestIndex = 0;
            std::uint64_t oldestId = std::numeric_limits<std::uint64_t>::max();
            for (auto& candidate : records) {
                for (std::size_t index = 0; index < candidate.frames.size(); ++index) {
                    if (candidate.frames[index].id < oldestId) {
                        oldestId = candidate.frames[index].id;
                        oldestRecord = &candidate;
                        oldestIndex = index;
                    }
                }
            }
            if (!oldestRecord) break;
            eraseFrame(*oldestRecord, oldestIndex);
            --total;
        }
    }
};

std::size_t CameraSurveillance::castSize() const {
    return state->cast ? state->cast->members.size() : 0;
}

bool CameraSurveillance::Frame::valid() const {
    return id != 0 && width > 0 && height > 0 && width <= 1024 && height <= 1024 &&
           pixels.size() == std::size_t(width) * height * 4 &&
           std::isfinite(elapsed) && std::isfinite(clockSeconds) &&
           subject >= -1;
}

CameraSurveillance::CameraSurveillance() : state(std::make_unique<State>()) {}
CameraSurveillance::~CameraSurveillance() = default;
CameraSurveillance::CameraSurveillance(CameraSurveillance&&) noexcept = default;
CameraSurveillance& CameraSurveillance::operator=(CameraSurveillance&&) noexcept = default;

void CameraSurveillance::translate(glm::vec3 d) {
    if (!state) return;
    auto& data = *state;
    for (auto& item : data.records) item.placement.position += d;
    for (auto& entry : data.targets) entry.second += d;
    if (data.previewActive) data.previewPlacement.position += d;
    if (data.pendingFeed) data.pendingFeed->target += d;
    if (data.exportRequested) {
        data.pendingExport.origin += d;
        data.pendingExport.target += d;
    }
}

void CameraSurveillance::reconcile(const std::vector<Placement>& installed) {
    if (!state) state = std::make_unique<State>();
    auto& data = *state;
    std::vector<std::uint8_t> wasActive(data.records.size(), 0);
    std::vector<std::uint8_t> claimed(data.records.size(), 0);
    for (std::size_t index = 0; index < data.records.size(); ++index) {
        wasActive[index] = data.records[index].active ? 1 : 0;
        data.records[index].active = false;
    }
    for (const Placement& raw : installed) {
        if (!finite(raw.position) || !finite(raw.forward)) continue;
        const glm::vec3 forward = unit(raw.forward);
        if (glm::dot(forward, forward) < .5f) continue;
        int match = -1;
        float bestScore = std::numeric_limits<float>::max();
        for (std::size_t index = 0; index < data.records.size(); ++index) {
            if (!wasActive[index] || claimed[index]) continue;
            const auto& candidate = data.records[index];
            const float distance = glm::length(candidate.placement.position - raw.position);
            const float alignment = glm::dot(unit(candidate.placement.forward), forward);
            if (distance <= .03f && alignment >= .999f) {
                const float score = distance + (1.f - alignment);
                if (score < bestScore) {
                    bestScore = score;
                    match = static_cast<int>(index);
                }
            }
        }
        if (match >= 0) {
            claimed[std::size_t(match)] = 1;
            auto& candidate = data.records[std::size_t(match)];
            candidate.active = true;
            candidate.placement = {raw.position, forward};
        } else {
            Record created;
            created.serial = data.nextSerial++;
            created.active = true;
            created.placement = {raw.position, forward};
            data.records.push_back(std::move(created));
        }
    }
    std::erase_if(data.records, [](const Record& item) {
        return !item.active && item.frames.empty();
    });
    auto inactiveCount = [&]() {
        std::size_t count = 0;
        for (const auto& item : data.records)
            if (!item.active) ++count;
        return count;
    };
    while (inactiveCount() > maximumInactiveRecords) {
        auto oldest = data.records.end();
        for (auto it = data.records.begin(); it != data.records.end(); ++it) {
            if (it->active) continue;
            if (oldest == data.records.end() || it->serial < oldest->serial) oldest = it;
        }
        if (oldest == data.records.end()) break;
        for (const auto& frame : oldest->frames) data.targets.erase(frame.id);
        data.records.erase(oldest);
    }
    std::erase_if(data.lastCapture, [&](const auto& entry) {
        return data.record(entry.first) == nullptr;
    });
    if (data.selectedSerial != 0 && !data.record(data.selectedSerial)) {
        data.selectedSerial = 0;
        data.primaryTex = 0;
        data.shownPrimaryId = 0;
    }
    if (data.compareSerial != 0 && !data.record(data.compareSerial)) {
        data.compareSerial = 0;
        data.compareTex = 0;
        data.shownCompareId = 0;
    }
}

void CameraSurveillance::allowPreview(bool allowed) {
    state->previewAllowed = allowed;
    if (!allowed) setPreview(false, {});
}

void CameraSurveillance::setPreview(bool active, const Placement& placement) {
    if (!state) state = std::make_unique<State>();
    auto& data = *state;
    if (!active || !data.previewAllowed) {
        data.previewActive = false;
        data.previewPlacement = {};
        data.previewTex = 0;
        data.lastPreviewCapture = -1.0;
        return;
    }
    if (!finite(placement.position) || !finite(placement.forward)) {
        data.previewActive = false;
        data.previewPlacement = {};
        data.previewTex = 0;
        data.lastPreviewCapture = -1.0;
        return;
    }
    const bool wasActive = data.previewActive;
    data.previewActive = true;
    data.previewPlacement = {placement.position, unit(placement.forward)};
    if (!wasActive) {
        data.previewTex = 0;
        data.lastPreviewCapture = -1.0;
    }
}

void CameraSurveillance::attach(const GameState& cast) { state->cast = &cast; }

bool CameraSurveillance::attached() const { return state && state->cast; }

bool CameraSurveillance::previewing() const { return state && state->previewActive; }

void CameraSurveillance::capture(Renderer& renderer, View& view, double elapsed, double clockSeconds, bool record,
                                 const Framed& who) {
    if (!this->state) this->state = std::make_unique<State>();
    auto& data = *this->state;
    applyPhotoView(renderer, view);
    if (std::exchange(data.photoZoomed, data.photoActive) && !data.photoActive) view.zoom = 1.f; // Fechar o visor devolve o olho nu.
    const double now = double(SDL_GetTicksNS()) * 1e-9;
    if (data.pendingFeed) {
        if (auto pixels = renderer.takeFeed(); !pixels.empty()) {
            auto& pending = *data.pendingFeed;
            if (pending.photo) {
                pending.photo->rgba = std::move(pixels);
                data.pendingPhoto = std::move(pending.photo);
                data.enqueueSound("trigger_click");
            } else if (pending.live) {
                if (data.monitorOpen && data.liveView && data.selectedSerial == pending.serial) {
                    data.liveTex = renderer.uploadFeedTexture(0, feedWidth, feedHeight, pixels.data());
                    data.liveSerial = pending.serial;
                }
            } else if (pending.serial == 0) {
                data.previewTex = renderer.uploadFeedTexture(0, feedWidth, feedHeight, pixels.data());
            } else if (Record* camera = data.record(pending.serial)) {
                pending.frame.id = data.nextFrameId++;
                pending.frame.pixels = std::move(pixels);
                data.appendFrame(*camera, std::move(pending.frame), pending.target);
            }
            data.pendingFeed.reset();
        }
    }
    if (!data.previewActive) {
        data.lastPreviewCapture = -1.0;
        data.previewTex = 0;
    }

    // Uma captura em voo por vez; as demais ficam para os próximos quadros.
    auto request = [&](const Placement& placement) {
        View feedView = view;
        feedView.forward = unit(placement.forward);
        // A origem salva é o suporte óptico; avance até a frente da objetiva.
        feedView.eye = placement.position + feedView.forward * .09f;
        feedView.focus.aperture = 0; // A câmera de vigilância vê tudo nítido.
        return renderer.requestFeed(feedView, feedWidth, feedHeight);
    };
    if (!data.pendingFeed && data.photoActive && data.photoRequest && !data.monitorOpen &&
        renderer.requestFeed(view, photoWidth, photoHeight, data.photoFov)) {
        data.photoRequest = false;
        PhotoCapture photo;
        photo.width = photoWidth;
        photo.height = photoHeight;
        const int minute = int(std::fmod(clockSeconds, 86400.0) / 60.0);
        char caption[16];
        std::snprintf(caption, sizeof(caption), "%02d:%02d", minute / 60, minute % 60);
        photo.caption = caption;
        data.pendingFeed.emplace().photo = std::move(photo);
    }
    if (record) {
        for (auto& camera : data.records) {
            if (data.pendingFeed) break;
            if (!camera.active) continue;
            const double previous = data.lastWall(camera.serial);
            if (previous >= 0.0 && now - previous < recordPeriod) continue;
            if (!request(camera.placement)) break;
            data.setLastWall(camera.serial, now);
            auto& pending = data.pendingFeed.emplace();
            pending.serial = camera.serial;
            pending.frame.elapsed = elapsed;
            pending.frame.clockSeconds = clockSeconds;
            pending.frame.width = feedWidth;
            pending.frame.height = feedHeight;
            pending.target = camera.placement.position + unit(camera.placement.forward) * 2.f;
            if (data.cast) {
                View feedView = view;
                feedView.eye = camera.placement.position;
                feedView.forward = unit(camera.placement.forward);
                pending.frame.subject = detectSubject(renderer.room(), feedView, *data.cast, camera.placement, pending.target);
            } else pending.frame.name = who(camera.placement);
        }
    }
    if (data.monitorOpen && data.liveView) {
        if (!data.pendingFeed && now - data.lastLive >= 1.0 / 24.0) {
            const auto* selected = data.record(data.selectedSerial);
            if (selected && selected->active && request(selected->placement)) {
                auto& pending = data.pendingFeed.emplace();
                pending.live = true;
                pending.serial = selected->serial;
                data.lastLive = now;
            }
        }
    } else data.liveTex = 0;
    if (!data.pendingFeed && data.previewActive && now - data.lastPreviewCapture >= previewPeriod &&
        request(data.previewPlacement)) {
        data.lastPreviewCapture = now;
        data.pendingFeed.emplace();
    }

    if (data.monitorOpen) {
        data.ensureSelection();
        if (Record* selected = data.record(data.selectedSerial)) {
            if (const Frame* frame = data.desiredPrimary(*selected)) {
                if (data.primaryTex == 0 || data.shownPrimaryId != frame->id) {
                    data.primaryTex = renderer.uploadFeedTexture(1, frame->width, frame->height, frame->pixels.data());
                    data.shownPrimaryId = frame->id;
                }
            } else {
                data.primaryTex = 0;
                data.shownPrimaryId = 0;
            }
        } else {
            data.primaryTex = 0;
            data.shownPrimaryId = 0;
        }
        if (data.compareView) {
            data.ensureCompare();
            if (Record* compared = data.record(data.compareSerial)) {
                if (const Frame* frame = data.desiredCompare(*compared)) {
                    if (data.compareTex == 0 || data.shownCompareId != frame->id) {
                        data.compareTex = renderer.uploadFeedTexture(2, frame->width, frame->height, frame->pixels.data());
                        data.shownCompareId = frame->id;
                    }
                } else {
                    data.compareTex = 0;
                    data.shownCompareId = 0;
                }
            } else {
                data.compareTex = 0;
                data.shownCompareId = 0;
            }
        } else {
            data.compareTex = 0;
            data.shownCompareId = 0;
        }
    }
}

void CameraSurveillance::draw() {
    if (!state) return;
    auto& data = *state;

    if (data.photoActive) {
        drawPhotoFinder(data.photoFov);
        if (!data.monitorOpen) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0.f) photoWheel(wheel);
            if (!ImGui::GetIO().WantCaptureMouse &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                requestPhoto();
        }
    }

    if (data.previewActive) drawPreview(data.previewTex, data.cast != nullptr);
    if (!data.monitorOpen) return;
    bool closing;
    {
        FieldSheet sheet("Monitor de câmeras###venn_camera_monitor");
        closing = data.drawMonitor(sheet);
    }
    if (closing) data.setMonitorOpen(false);
}

bool CameraSurveillance::State::drawMonitor(FieldSheet& sheet) {
    using Face = FieldSheet::Face;
    using Align = FieldSheet::Align;
    using Side = FieldSheet::Side;
    const float left = sheet.left(), top = sheet.top(), across = sheet.right() - left;
    sheet.fill(left, top, across, sheet.bottom() - top, FieldSheet::graphite);

    ensureSelection();
    Record* const selected = record(selectedSerial);
    if (!selected) {
        sheet.place(140, 78, "MONITOR");
        sheet.label(140, 111, 1290, 90, "Vigilância", 58);
        sheet.text(140, 260, "Nenhuma câmera instalada.", 26);
        sheet.text(140, 318, cast ? padHint("Equipe a câmera [3] e fixe com [P] numa parede.",
                                            "Equipe a câmera no inventário e fixe com {D-pad baixo} numa parede.")
                                  : "Empunhe uma câmera e fixe-a numa parede.", 22, FieldSheet::muted, Face::Serif, 1100);
        return sheet.keyButton("##voltar", 140, 822, padHint("Esc", "{B}"), "Voltar");
    }

    if (playing) {
        if (liveView || selected->frames.size() < 2) {
            playing = false;
        } else {
            playTimer += double(ImGui::GetIO().DeltaTime);
            if (playTimer >= playbackStep) {
                playTimer = std::fmod(playTimer, playbackStep);
                const int current = std::max(0, indexOf(*selected, replayFrameId));
                replayFrameId = selected->frames[std::size_t(current + 1) % selected->frames.size()].id;
            }
        }
    }
    if (compareView) ensureCompare();
    const Record* const other = compareView ? record(compareSerial) : nullptr;
    const Frame* const primary = desiredPrimary(*selected);
    const Frame* const second = other ? desiredCompare(*other) : nullptr;
    const int primaryIndex = primary ? indexOf(*selected, primary->id) : -1;
    const int secondIndex = second ? indexOf(*other, second->id) : -1;
    const bool live = liveView && selected->active;

    const auto suspect = [&](const Frame& frame) { return cast && frame.subject >= 0 && cast->members[frame.subject].creature; };
    const auto cameraName = [](std::uint64_t serial) {
        char name[32];
        std::snprintf(name, sizeof(name), "CAM %02llu", static_cast<unsigned long long>(serial));
        return std::string(name);
    };
    const auto counted = [](std::size_t frames) { return std::to_string(frames) + (frames == 1 ? " quadro" : " quadros"); };

    // Imagens: uma na folha toda ou duas lado a lado.
    const auto picture = [&](const Record& from, const Frame* frame, std::uint64_t texture, std::uint64_t shown,
                             float x, float y, float w, float h, float crop) {
        if (live && x == 0 && liveTex && liveSerial == from.serial)
            return sheet.image(liveTex, x, y, w, h, crop);
        if (frame && texture != 0 && shown == frame->id) return sheet.image(texture, x, y, w, h, crop);
        sheet.border(x, y, w, h, FieldSheet::line);
        sheet.label(x, y, w, h, frame ? "Sincronizando quadro..." : from.active ? "Aguardando o primeiro quadro..." : "Sem quadros gravados",
                    22, FieldSheet::muted, Face::Serif, Align::Center);
    };
    if (other) {
        picture(*selected, primary, primaryTex, shownPrimaryId, 0, 210, 798, 449, 0);
        picture(*other, second, compareTex, shownCompareId, 802, 210, 798, 449, 0);
    } else {
        picture(*selected, primary, primaryTex, shownPrimaryId, 0, 0, FieldSheet::wide, FieldSheet::tall, enlarged ? .17f : 0.f);
        sheet.fade(left, top, across, 300 - top, FieldSheet::graphite, Side::Down);
        sheet.fade(left, 590, across, 110, IM_COL32(8, 16, 23, 232), Side::Up);
        sheet.fill(left, 700, across, sheet.bottom() - 700, IM_COL32(8, 16, 23, 232));
    }
    if (other) {
        sheet.fade(left, top, across, 260 - top, FieldSheet::graphite, Side::Down);
        sheet.fade(left, 610, across, 290, FieldSheet::graphite, Side::Up);
    }
    sheet.border(88, 52, 1424, 826, FieldSheet::line);
    sheet.corners(88, 52, 1424, 826, 44, FieldSheet::ivory);

    const auto heading = [&](float x, const Record& from, const Frame* frame, int index, bool now) {
        sheet.label(x, 62, 640, 38, cameraName(from.serial) + (from.active ? "  —  instalada" : "  —  retirada"), 21, FieldSheet::ivory, Face::Mono);
        if (!frame) return;
        sheet.fill(x + 2, 115, 8, 8, FieldSheet::amber);
        std::string state = (now ? "AO VIVO  ·  REC  " : "ARQUIVO  ") + clockLabel(frame->clockSeconds);
        if (!now) state += "   QUADRO " + std::to_string(index + 1);
        sheet.label(x + 26, 100, 600, 38, state, 18, FieldSheet::ivory, Face::Mono);
        const std::string_view who = frame->subject >= 0 && cast ? std::string_view(cast->members[frame->subject].name) : std::string_view(frame->name);
        const bool odd = suspect(*frame);
        sheet.label(x + 26, 136, 600, 30,
                    who.empty() ? std::string(cast ? "Sem residente em linha de vista" : "Ninguém no quadro")
                                : "No quadro: " + std::string(who) + (odd ? "  ·  SUSPEITO" : ""),
                    18, odd ? FieldSheet::amber : who.empty() ? FieldSheet::muted : FieldSheet::ivory);
    };
    heading(122, *selected, primary, primaryIndex, live);
    if (other) heading(850, *other, second, secondIndex, false);

    const auto seek = [&](int index) {
        liveView = playing = false;
        playTimer = 0.0;
        replayFrameId = selected->frames[std::size_t(index)].id;
    };
    // Anterior, próximo, linha do tempo e contagem de uma das imagens.
    const auto track = [&](const char* id, float y, int index, int count, auto&& go) {
        ImGui::PushID(id);
        if (sheet.command("##anterior", 276, y, 104, 42, "Anterior", index > 0)) go(index - 1);
        if (sheet.command("##proximo", 388, y, 104, 42, "Próximo", index >= 0 && index + 1 < count)) go(index + 1);
        if (const int wanted = sheet.timeline("##tempo", 520, y, 730, 42, std::max(0, index), count); wanted >= 0) go(wanted);
        char place[32];
        std::snprintf(place, sizeof(place), "%02d / %02d", std::max(0, index) + 1, count);
        sheet.label(1282, y, 204, 42, place, 17, FieldSheet::amber, Face::Mono, Align::Right);
        ImGui::PopID();
    };
    const int frames = int(selected->frames.size());
    if (frames > 0) {
        if (sheet.command("##reproduzir", 116, 709, 150, 42, playing ? "Pausar" : "Reproduzir", frames > 1, playing)) {
            if (playing) playing = false;
            else {
                if (liveView || primaryIndex < 0 || primaryIndex + 1 >= frames) replayFrameId = selected->frames.front().id;
                liveView = false;
                playing = true;
                playTimer = 0.0;
            }
        }
        track("A", 709, primaryIndex, frames, seek);
    }
    if (other && !other->frames.empty()) {
        sheet.label(116, 760, 150, 42, cameraName(other->serial), 17, FieldSheet::ivory, Face::Mono, Align::Center);
        track("B", 760, secondIndex, int(other->frames.size()),
              [&](int index) { compareFrameId = other->frames[std::size_t(index)].id; });
    }

    if (primary && second)
        sheet.label(122, 655, 390, 42, "Intervalo: " + intervalLabel(primary->clockSeconds, second->clockSeconds), 19, FieldSheet::amber);
    if (cast) {
        if (!exportMessage.empty())
            sheet.label(520, 655, 400, 42, exportMessage, 18, exportOk ? IM_COL32(158, 214, 161, 255) : IM_COL32(240, 158, 125, 255),
                        Face::Serif, Align::Right);
        const bool ready = primary && primaryTex != 0 && shownPrimaryId == primary->id;
        if (sheet.command("##exportar", 930, 655, 264, 42, "Exportar para o álbum", ready)) {
            pendingExport.origin = selected->placement.position;
            const auto stored = targets.find(primary->id);
            pendingExport.target = stored != targets.end()
                ? stored->second
                : selected->placement.position + unit(selected->placement.forward) * 2.f;
            pendingExport.elapsed = float(primary->elapsed);
            pendingExport.actor = primary->subject;
            exportRequested = true;
            exportMessage.clear();
            exportOk = false;
        }
    }
    const bool ended = other && sheet.command("##encerrar", 1204, 655, 282, 42, "Encerrar comparação");

    // A troca de câmera espera o fim do desenho: ela invalida o que está à mostra.
    std::uint64_t watch = 0, open = 0, against = 0;
    if (browsing) {
        constexpr float pitch = 66;
        sheet.fill(885, 132, 602, 515, IM_COL32(8, 16, 23, 246));
        sheet.border(885, 132, 602, 515, FieldSheet::line);
        sheet.openArea("##arquivo", 891, 138, 590, 503, float(records.size()) * pitch);
        float y = 0;
        for (auto item = records.rbegin(); item != records.rend(); ++item, y += pitch) {
            ImGui::PushID(int(item->serial));
            if (sheet.choice("##trecho", 0, y, 366, 62, {}, item->serial == selected->serial).clicked)
                (item->active ? watch : open) = item->serial;
            sheet.label(14, y + 4, 230, 30, cameraName(item->serial) + (item->active ? "  instalada" : "  retirada"), 17, FieldSheet::ivory, Face::Mono);
            sheet.label(14, y + 32, 230, 26, item->frames.empty() ? counted(0) : counted(item->frames.size()) + "  ·  " + clockLabel(item->frames.back().clockSeconds),
                        16, FieldSheet::muted);
            if (std::ranges::any_of(item->frames, suspect))
                sheet.label(248, y, 108, 62, "SUSPEITO", 16, FieldSheet::amber, Face::Mono, Align::Right);
            const bool same = item->serial == selected->serial;
            if (frames > 0 && item->frames.size() > (same ? 1u : 0u) &&
                sheet.command("##comparar", 374, y + 9, 216, 42, same ? "Comparar quadros" : "Comparar", true, other && compareSerial == item->serial))
                against = item->serial;
            ImGui::PopID();
        }
        sheet.closeArea();
    }

    // As câmeras instaladas mostram a imagem de agora. Com mais do que cabem, a faixa acompanha a escolhida.
    constexpr int shownCameras = 5;
    int installed = 0, current = 0;
    for (const Record& item : records) if (item.active) {
        if (item.serial == selected->serial) current = installed;
        ++installed;
    }
    const int first = std::clamp(current - shownCameras + 1, 0, std::max(0, installed - shownCameras));
    int slot = -first;
    for (const Record& item : records) {
        if (!item.active) continue;
        if (slot >= 0 && slot < shownCameras) {
            ImGui::PushID(int(item.serial));
            if (sheet.command("##camera", 116 + float(slot) * 122, 820, 114, 44,
                              item.serial == selected->serial ? "Ao vivo" : cameraName(item.serial), true, live && item.serial == selected->serial))
                watch = item.serial;
            ImGui::PopID();
        }
        ++slot;
    }
    if (!other && primary && sheet.command("##ampliar", 780, 820, 150, 44, enlarged ? "Reduzir" : "Ampliar", true, enlarged)) enlarged = !enlarged;
    if (!other && frames > 0 && (records.size() > 1 || frames > 1) && sheet.command("##comparar", 940, 820, 150, 44, "Comparar")) browsing = true;
    if (sheet.command("##lista", 1100, 820, 150, 44, browsing ? "Fechar lista" : "Arquivo", true, browsing)) browsing = !browsing;
    const bool closing = sheet.keyButton("##voltar", 1330, 822, padHint("Esc", "{B}"), "Voltar");
    sheet.label(700, 878, 806, 22, padHint("Esquerda/Direita Quadro · Espaço Reproduzir", "{LB}/{RB} Quadro · {Y} Reproduzir"),
                15, FieldSheet::muted, Face::Mono, Align::Right);

    if (watch || open) {
        const std::uint64_t serial = watch ? watch : open;
        selectRecord(serial);
        const Record& now = *record(serial);
        liveView = watch != 0 && now.active;
        if (!now.frames.empty()) replayFrameId = now.frames.back().id;
        compareView = browsing = playing = enlarged = false;
        playTimer = 0.0;
    } else if (against) {
        compareView = true;
        compareSerial = against;
        const auto& kept = record(against)->frames;
        // Um trecho contra ele mesmo começa em outro quadro.
        compareFrameId = kept[against == selected->serial && primaryIndex == 0 ? 1 : 0].id;
        browsing = enlarged = false;
    } else if (ended) compareView = false;
    if (watch || open || against || ended) {
        compareTex = 0;
        shownCompareId = 0;
    }
    return closing;
}

bool CameraSurveillance::key(int scancode) {
    if (!state) return false;
    auto& data = *state;
    if (!data.monitorOpen) return false;
    if (scancode == SDL_SCANCODE_ESCAPE) {
        data.setMonitorOpen(false);
        return true;
    }
    if (scancode != SDL_SCANCODE_LEFT && scancode != SDL_SCANCODE_RIGHT &&
        scancode != SDL_SCANCODE_SPACE)
        return false;
    data.ensureSelection();
    Record* selected = data.record(data.selectedSerial);
    if (!selected) return true;
    if (scancode == SDL_SCANCODE_SPACE) {
        if (selected->frames.size() < 2) return true;
        if (data.playing) {
            data.playing = false;
            return true;
        }
        const Frame* current = data.desiredPrimary(*selected);
        int index = current ? State::indexOf(*selected, current->id) : -1;
        const bool startOver = data.liveView || index < 0 || index + 1 >= int(selected->frames.size());
        if (startOver) data.replayFrameId = selected->frames.front().id;
        data.liveView = false;
        data.playing = true;
        data.playTimer = 0.0;
        return true;
    }
    if (selected->frames.empty()) return true;
    const Frame* current = data.desiredPrimary(*selected);
    int index = current ? State::indexOf(*selected, current->id) : -1;
    if (index < 0) index = int(selected->frames.size()) - 1;
    int next = index;
    if (scancode == SDL_SCANCODE_LEFT) next = std::max(0, index - 1);
    else next = std::min(int(selected->frames.size()) - 1, index + 1);
    data.liveView = false;
    data.playing = false;
    data.playTimer = 0.0;
    data.replayFrameId = selected->frames[std::size_t(next)].id;
    return true;
}

bool CameraSurveillance::monitorOpen() const {
    return state && state->monitorOpen;
}

void CameraSurveillance::openMonitor() { state->setMonitorOpen(true); }

void CameraSurveillance::closeMonitor() {
    if (state) state->setMonitorOpen(false);
}

bool CameraSurveillance::photoMode() const {
    return state && state->photoActive;
}

void CameraSurveillance::togglePhoto() {
    if (!state) state = std::make_unique<State>();
    auto& data = *state;
    if (!data.photoActive && data.monitorOpen) return;
    data.photoActive = !data.photoActive;
    data.photoRequest = false;
    data.enqueueSound("photo_handle");
}

void CameraSurveillance::cancelPhoto() {
    if (!state || !state->photoActive) return;
    auto& data = *state;
    data.photoActive = false;
    data.photoRequest = false;
    data.enqueueSound("photo_handle");
}

void CameraSurveillance::photoWheel(float steps) {
    if (!state || !state->photoActive || !std::isfinite(steps) || steps == 0.f) return;
    auto& data = *state;
    const float next = std::clamp(data.photoFov - steps * photoFovStep,
                                  minimumPhotoFov, maximumPhotoFov);
    if (next == data.photoFov) return;
    data.photoFov = next;
    data.enqueueSound("photo_zoom");
}

void CameraSurveillance::requestPhoto() {
    if (!state || !state->photoActive || state->photoRequest) return;
    state->photoRequest = true;
}

void CameraSurveillance::applyPhotoView(Renderer& renderer, View& view) const {
    if (!state || !state->photoActive) return;
    const float denominator = std::tan(state->photoFov * .5f * degreesToRadians);
    const float base = renderer.baseFov();
    if (base <= 0.f || denominator <= 0.f) return;
    view.zoom = std::tan(base * .5f * degreesToRadians) / denominator;
}

std::optional<CameraSurveillance::PhotoCapture> CameraSurveillance::takePhoto() {
    if (!state || !state->pendingPhoto) return std::nullopt;
    PhotoCapture photo = std::move(*state->pendingPhoto);
    state->pendingPhoto.reset();
    return photo;
}

std::string CameraSurveillance::takeSound() {
    if (!state || state->pendingSounds.empty()) return {};
    std::string clip = std::move(state->pendingSounds.front());
    state->pendingSounds.pop_front();
    return clip;
}

bool CameraSurveillance::takeExport(Export& out) {
    if (!state || !state->exportRequested) return false;
    out = state->pendingExport;
    state->exportRequested = false;
    return true;
}

void CameraSurveillance::exportResult(bool ok) {
    if (!state) state = std::make_unique<State>();
    state->exportOk = ok;
    state->exportMessage = ok ? "Quadro exportado ao Álbum." : "Álbum cheio ou quadro indisponível.";
}

nlohmann::json CameraSurveillance::save(const OriginFrame& origin) const {
    if (!state || state->records.empty()) return nlohmann::json();
    const auto& data = *state;

    std::vector<std::vector<std::uint8_t>> keep(data.records.size());
    std::size_t estimated = 1024 + data.records.size() * 512;
    for (std::size_t recordIndex = 0; recordIndex < data.records.size(); ++recordIndex) {
        const auto& frames = data.records[recordIndex].frames;
        keep[recordIndex].assign(frames.size(), 0);
        if (!frames.empty()) {
            const std::size_t newest = frames.size() - 1;
            const std::size_t cost = ((frames[newest].pixels.size() + 2) / 3) * 4 + 320;
            if (estimated + cost <= saveFrameBudget) {
                keep[recordIndex][newest] = 1;
                estimated += cost;
            }
        }
    }
    struct Candidate { std::size_t record; std::size_t frame; std::uint64_t id; };
    std::vector<Candidate> remaining;
    for (std::size_t recordIndex = 0; recordIndex < data.records.size(); ++recordIndex) {
        const auto& frames = data.records[recordIndex].frames;
        for (std::size_t frameIndex = 0; frameIndex < frames.size(); ++frameIndex) {
            if (!keep[recordIndex][frameIndex])
                remaining.push_back({recordIndex, frameIndex, frames[frameIndex].id});
        }
    }
    std::sort(remaining.begin(), remaining.end(), [](const Candidate& a, const Candidate& b) {
        return a.id > b.id;
    });
    for (const Candidate& candidate : remaining) {
        const auto& frame = data.records[candidate.record].frames[candidate.frame];
        const std::size_t cost = ((frame.pixels.size() + 2) / 3) * 4 + 320;
        if (estimated + cost > saveFrameBudget) continue;
        keep[candidate.record][candidate.frame] = 1;
        estimated += cost;
    }

    nlohmann::json root = nlohmann::json::object();
    root["versao"] = saveVersion;
    root["proximo_registro"] = data.nextSerial;
    root["cameras"] = nlohmann::json::array();
    for (std::size_t recordIndex = 0; recordIndex < data.records.size(); ++recordIndex) {
        const auto& record = data.records[recordIndex];
        nlohmann::json recordJson = nlohmann::json::object();
        recordJson["id"] = record.serial;
        recordJson["ativa"] = record.active;
        recordJson["posicao"] = snapshot::writePoint(origin,record.placement.position);
        recordJson["direcao"] = nlohmann::json::array(
            {double(record.placement.forward.x), double(record.placement.forward.y),
             double(record.placement.forward.z)});
        recordJson["quadros"] = nlohmann::json::array();
        for (std::size_t frameIndex = 0; frameIndex < record.frames.size(); ++frameIndex) {
            if (!keep[recordIndex][frameIndex]) continue;
            const auto& frame = record.frames[frameIndex];
            glm::vec3 target = record.placement.position + unit(record.placement.forward) * 2.f;
            if (const auto stored = data.targets.find(frame.id); stored != data.targets.end())
                target = stored->second;
            nlohmann::json frameJson = nlohmann::json::object();
            frameJson["id"] = frame.id;
            frameJson["tempo"] = frame.elapsed;
            frameJson["relogio"] = frame.clockSeconds;
            frameJson["sujeito"] = frame.subject;
            if (!frame.name.empty()) frameJson["nome"] = frame.name;
            frameJson["largura"] = frame.width;
            frameJson["altura"] = frame.height;
            frameJson["alvo"] = snapshot::writePoint(origin,target);
            frameJson["pixels"] = encodeBase64(frame.pixels);
            recordJson["quadros"].push_back(std::move(frameJson));
        }
        root["cameras"].push_back(std::move(recordJson));
    }
    return root;
}

void CameraSurveillance::load(const nlohmann::json& data, std::size_t subjects, const HeightGrid* grid, const OriginFrame& origin) {
    try {
        if (!data.is_object()) throw std::runtime_error("objeto esperado");
        const nlohmann::json& versionJson = data.at("versao");
        if (!versionJson.is_number_integer() || versionJson.get<std::int64_t>() != saveVersion)
            throw std::runtime_error("versão desconhecida");
        const nlohmann::json& cameras = data.at("cameras");
        if (!cameras.is_array() || cameras.size() > maximumLoadedRecords)
            throw std::runtime_error("lista de câmeras inválida");
        const std::uint64_t nextSerial = jsonUnsigned(data.at("proximo_registro"), "proximo_registro");
        if (nextSerial == 0) throw std::runtime_error("proximo_registro inválido");

        auto fresh = std::make_unique<State>();
        fresh->nextSerial = nextSerial;
        std::uint64_t maximumSerial = 0;
        std::uint64_t maximumFrameId = 0;
        std::size_t totalFrames = 0;
        std::size_t totalBytes = 0;
        std::unordered_set<std::uint64_t> recordIds;
        std::unordered_set<std::uint64_t> frameIds;

        for (const auto& cameraJson : cameras) {
            if (!cameraJson.is_object()) throw std::runtime_error("câmera deve ser objeto");
            Record record;
            record.serial = jsonUnsigned(cameraJson.at("id"), "id da câmera");
            if (record.serial == 0 || !recordIds.insert(record.serial).second)
                throw std::runtime_error("id de câmera repetido ou inválido");
            maximumSerial = std::max(maximumSerial, record.serial);
            const nlohmann::json& activeJson = cameraJson.at("ativa");
            if (!activeJson.is_boolean()) throw std::runtime_error("ativa deve ser booleana");
            record.active = activeJson.get<bool>();
            record.placement.position = jsonVector(cameraJson.at("posicao"), "posicao", origin, grid);
            glm::vec3 direction = jsonVector(cameraJson.at("direcao"), "direcao", {}, nullptr);
            const float length = glm::length(direction);
            if (!(length > .5f && length < 2.f))
                throw std::runtime_error("direcao inválida");
            record.placement.forward = direction / length;
            const nlohmann::json& frames = cameraJson.at("quadros");
            if (!frames.is_array() || frames.size() > maximumFramesPerRecord)
                throw std::runtime_error("lista de quadros inválida");
            for (const auto& frameJson : frames) {
                if (totalFrames >= maximumFramesTotal)
                    throw std::runtime_error("quadros excedem o orçamento");
                if (!frameJson.is_object()) throw std::runtime_error("quadro deve ser objeto");
                Frame frame;
                frame.id = jsonUnsigned(frameJson.at("id"), "id do quadro");
                if (frame.id == 0 || !frameIds.insert(frame.id).second)
                    throw std::runtime_error("id de quadro repetido ou inválido");
                maximumFrameId = std::max(maximumFrameId, frame.id);
                frame.elapsed = jsonFinite(frameJson.at("tempo"), "tempo");
                if (frame.elapsed < 0.0 || frame.elapsed > 1e12)
                    throw std::runtime_error("tempo fora dos limites");
                frame.clockSeconds = jsonFinite(frameJson.at("relogio"), "relogio");
                if (frame.clockSeconds < 0.0 || frame.clockSeconds > 1e12)
                    throw std::runtime_error("relogio fora dos limites");
                const nlohmann::json& subjectJson = frameJson.at("sujeito");
                if (!subjectJson.is_number_integer())
                    throw std::runtime_error("sujeito deve ser inteiro");
                const std::int64_t subject = subjectJson.get<std::int64_t>();
                if (subject < -1 || subject >= std::int64_t(subjects))
                    throw std::runtime_error("sujeito fora dos limites");
                frame.subject = int(subject);
                frame.name = frameJson.value("nome", std::string());
                const std::uint64_t width = jsonUnsigned(frameJson.at("largura"), "largura");
                const std::uint64_t height = jsonUnsigned(frameJson.at("altura"), "altura");
                if (width == 0 || height == 0 || width > 1024 || height > 1024)
                    throw std::runtime_error("dimensões inválidas");
                frame.width = std::uint32_t(width);
                frame.height = std::uint32_t(height);
                const std::uint64_t expected = width * height * 4;
                if (expected > maximumPersistBytes || totalBytes + expected > maximumPersistBytes)
                    throw std::runtime_error("pixels excedem o orçamento");
                const nlohmann::json& pixelsJson = frameJson.at("pixels");
                if (!pixelsJson.is_string()) throw std::runtime_error("pixels deve ser texto");
                frame.pixels = decodeBase64(pixelsJson.get_ref<const std::string&>(), std::size_t(expected));
                if (!frame.valid()) throw std::runtime_error("quadro inválido");
                glm::vec3 target = record.placement.position + unit(record.placement.forward) * 2.f;
                if (frameJson.contains("alvo"))
                    target = jsonVector(frameJson.at("alvo"), "alvo", origin, grid);
                fresh->targets[frame.id] = target;
                totalBytes += std::size_t(expected);
                ++totalFrames;
                record.frames.push_back(std::move(frame));
            }
            fresh->records.push_back(std::move(record));
        }
        if (nextSerial <= maximumSerial)
            throw std::runtime_error("proximo_registro deve superar os ids existentes");
        if (maximumFrameId == std::numeric_limits<std::uint64_t>::max())
            throw std::runtime_error("id de quadro esgotado");
        fresh->nextFrameId = maximumFrameId + 1;
        state = std::move(fresh);
    } catch (const std::runtime_error&) {
        throw;
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string("câmeras inválidas: ") + error.what());
    }
}

void CameraSurveillance::adopt(CameraSurveillance&& staged) {
    if (this == &staged) return;
    const bool wasOpen = state && state->monitorOpen;
    const GameState* const cast = state ? state->cast : nullptr;
    if (staged.state)
        state = std::move(staged.state);
    else
        state = std::make_unique<State>();
    auto& data = *state;
    data.cast = cast;
    data.previewActive = false;
    data.previewPlacement = {};
    data.previewTex = 0;
    data.lastPreviewCapture = -1.0;
    data.primaryTex = 0;
    data.compareTex = 0;
    data.shownPrimaryId = 0;
    data.shownCompareId = 0;
    data.playing = false;
    data.playTimer = 0.0;
    data.exportRequested = false;
    data.pendingExport = {};
    data.exportMessage.clear();
    data.exportOk = false;
    data.lastCapture.clear();
    data.resetPhotoTransient();
    data.monitorOpen = wasOpen;
    if (data.monitorOpen) {
        data.ensureSelection();
        if (data.compareView) data.ensureCompare();
    }
}

std::size_t CameraSurveillance::cameraCount() const {
    return state ? state->records.size() : 0;
}

std::size_t CameraSurveillance::frameCount(std::uint64_t serial) const {
    if (!state) return 0;
    const Record* record = state->record(serial);
    return record ? record->frames.size() : 0;
}

bool CameraSurveillance::empty() const {
    return !state || state->records.empty();
}

} // namespace venn
