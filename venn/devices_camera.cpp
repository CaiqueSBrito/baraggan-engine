#include "devices_camera.hpp"
#include "gamepad.hpp"
#include "creature.hpp"
#include "occurrence.hpp"
#include "renderer.hpp"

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
constexpr double maximumCoordinate = 10000.0;
constexpr std::uint64_t toggleSuppressionNs = 80'000'000ull;

constexpr std::array<const char*, ActorCount> residentNames{"Mara", "Daren", "Lia", "Nilo", "Parasita"};
constexpr std::array<float, ActorCount> residentHeights{1.62f, 1.76f, 1.63f, 1.23f, .43f};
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
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (!viewport || viewport->Size.x <= 0.f || viewport->Size.y <= 0.f) return;
    const ImVec2 origin = viewport->Pos;
    const ImVec2 size = viewport->Size;
    ImDrawList& list = *ImGui::GetBackgroundDrawList();
    const ImU32 paper = IM_COL32(245, 237, 220, 239);
    const ImU32 shadow = IM_COL32(5, 7, 7, 210);
    const float left = origin.x + size.x * .10f;
    const float right = origin.x + size.x * .90f;
    const float top = origin.y + size.y * .10f;
    const float bottom = origin.y + size.y * .90f;
    const float arm = std::max(12.f, std::min(size.x, size.y) * (42.f / 900.f));
    constexpr float thickness = 2.f;
    const auto corner = [&](ImVec2 point, float dx, float dy) {
        const float hx0 = dx > 0.f ? point.x : point.x - arm;
        const float hx1 = dx > 0.f ? point.x + arm : point.x;
        const float hy0 = dy > 0.f ? point.y : point.y - thickness;
        const float hy1 = dy > 0.f ? point.y + thickness : point.y;
        const float vx0 = dx > 0.f ? point.x : point.x - thickness;
        const float vx1 = dx > 0.f ? point.x + thickness : point.x;
        const float vy0 = dy > 0.f ? point.y : point.y - arm;
        const float vy1 = dy > 0.f ? point.y + arm : point.y;
        list.AddRectFilled({hx0 + 1.f, hy0 + 1.f}, {hx1 + 1.f, hy1 + 1.f}, shadow);
        list.AddRectFilled({vx0 + 1.f, vy0 + 1.f}, {vx1 + 1.f, vy1 + 1.f}, shadow);
        list.AddRectFilled({hx0, hy0}, {hx1, hy1}, paper);
        list.AddRectFilled({vx0, vy0}, {vx1, vy1}, paper);
    };
    corner({left, top}, 1.f, 1.f);
    corner({right, top}, -1.f, 1.f);
    corner({left, bottom}, 1.f, -1.f);
    corner({right, bottom}, -1.f, -1.f);

    const ImVec2 center{origin.x + size.x * .5f, origin.y + size.y * .5f};
    const float half = std::max(6.f, std::min(size.x, size.y) * (7.5f / 900.f));
    list.AddRectFilled({center.x - half + 1.f, center.y - 1.f + 1.f},
                       {center.x + half + 1.f, center.y + 1.f + 1.f}, shadow);
    list.AddRectFilled({center.x - 1.f + 1.f, center.y - half + 1.f},
                       {center.x + 1.f + 1.f, center.y + half + 1.f}, shadow);
    list.AddRectFilled({center.x - half, center.y - 1.f},
                       {center.x + half, center.y + 1.f}, paper);
    list.AddRectFilled({center.x - 1.f, center.y - half},
                       {center.x + 1.f, center.y + half}, paper);

    const float denominator = std::tan(std::clamp(fov, 1.f, 179.f) * .5f * degreesToRadians);
    const float magnification = denominator > 0.f
                                    ? std::tan(28.5f * degreesToRadians) / denominator
                                    : 1.f;
    char label[160];
    std::snprintf(label, sizeof(label),
                  "35 mm   /   %.1f ×   /   %s", magnification,
                  padHint("Roda: zoom     Clique para fotografar", "D-pad cima/baixo: zoom     {RT} para fotografar"));
    const ImVec2 labelPos{origin.x + size.x * (202.f / 1600.f),
                          origin.y + size.y * (736.f / 900.f)};
    list.AddText({labelPos.x + 1.f, labelPos.y + 1.f}, shadow, label);
    list.AddText(labelPos, paper, label);

    const char* hint = padKeys("Esc Voltar");
    const ImVec2 hintPos{origin.x + size.x * (110.f / 1600.f),
                         origin.y + size.y * (816.f / 900.f)};
    list.AddText({hintPos.x + 1.f, hintPos.y + 1.f}, shadow, hint);
    list.AddText(hintPos, paper, hint);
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

glm::vec3 jsonVector(const nlohmann::json& value, const char* what) {
    if (!value.is_array() || value.size() != 3)
        throw std::runtime_error(std::string(what) + " deve ter três coordenadas");
    float coordinates[3]{};
    for (int axis = 0; axis != 3; ++axis) {
        const double number = jsonFinite(value[axis], what);
        if (std::abs(number) > maximumCoordinate)
            throw std::runtime_error(std::string(what) + " fora dos limites");
        coordinates[axis] = static_cast<float>(number);
    }
    return {coordinates[0], coordinates[1], coordinates[2]};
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
        point = actor.feet + upVector * (.59f * residentHeights[index]);
        const glm::vec3 offset = point - lens;
        const float depth = glm::dot(offset, forward);
        if (depth <= .08f || depth > 12.f) return false;
        if (std::abs(glm::dot(offset, right)) > depth * tanHalfHorizontal) return false;
        if (std::abs(glm::dot(offset, cameraUp)) > depth * tanHalfVertical) return false;
        return visible(room, view, lens, point);
    };

    glm::vec3 point{};
    if (framed(int(Parasite), point)) {
        target = point;
        return int(Parasite);
    }
    int best = -1;
    float nearest = std::numeric_limits<float>::max();
    glm::vec3 bestPoint{};
    for (int index = 0; index < int(Parasite); ++index) {
        if (!framed(index, point)) continue;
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
    bool album = true;
    std::vector<Record> records;
    std::uint64_t nextSerial = 1;
    std::uint64_t nextFrameId = 1;
    std::unordered_map<std::uint64_t, glm::vec3> targets;
    std::vector<std::pair<std::uint64_t, double>> lastCapture;

    bool previewActive = false;
    Placement previewPlacement;
    std::uint64_t previewTex = 0;
    double lastPreviewCapture = -1.0;

    bool monitorOpen = false;
    bool compareView = false;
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
    std::uint64_t suppressToggleUntil = 0;

    // Estado transiente do modo foto: não vai para save()/load().
    bool photoActive = false;
    bool photoZoomed = false; // O visor ampliou a vista no quadro anterior.
    float photoFov = defaultPhotoFov;
    bool photoRequest = false;
    std::optional<PhotoCapture> pendingPhoto;
    // Captura em voo na GPU: foto, gravação de uma câmera (serial) ou prévia.
    struct PendingFeed {
        std::optional<PhotoCapture> photo;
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
        playing = false;
        playTimer = 0.0;
        primaryTex = 0;
        shownPrimaryId = 0;
        compareTex = 0;
        shownCompareId = 0;
        if (open) {
            if (photoActive) photoActive = false;
            photoRequest = false;
            ensureSelection();
            if (compareView) ensureCompare();
        }
    }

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

bool CameraSurveillance::Frame::suspicious() const {
    return subject == int(Parasite);
}

bool CameraSurveillance::Frame::valid() const {
    return id != 0 && width > 0 && height > 0 && width <= 1024 && height <= 1024 &&
           pixels.size() == std::size_t(width) * height * 4 &&
           std::isfinite(elapsed) && std::isfinite(clockSeconds) &&
           subject >= -1 && subject < ActorCount;
}

CameraSurveillance::CameraSurveillance() : state(std::make_unique<State>()) {}
CameraSurveillance::CameraSurveillance(bool album) : CameraSurveillance() { state->album = album; }
CameraSurveillance::~CameraSurveillance() = default;
CameraSurveillance::CameraSurveillance(CameraSurveillance&&) noexcept = default;
CameraSurveillance& CameraSurveillance::operator=(CameraSurveillance&&) noexcept = default;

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

void CameraSurveillance::setPreview(bool active, const Placement& placement) {
    if (!state) state = std::make_unique<State>();
    auto& data = *state;
    if (!active) {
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

void CameraSurveillance::capture(Renderer& renderer, View& view, const GameState& state,
                                 double clockSeconds, bool record) {
    shoot(renderer, view, double(state.elapsed), clockSeconds, record,
          [&](const Placement& camera, Frame& frame, glm::vec3& target) {
              View feedView = view;
              feedView.eye = camera.position;
              feedView.forward = unit(camera.forward);
              frame.subject = detectSubject(renderer.room(), feedView, state, camera, target);
          });
}

void CameraSurveillance::capture(Renderer& renderer, View& view, double elapsed, double clockSeconds, bool record,
                                 const Framed& who) {
    shoot(renderer, view, elapsed, clockSeconds, record,
          [&](const Placement& camera, Frame& frame, glm::vec3&) { frame.name = who(camera); });
}

void CameraSurveillance::shoot(Renderer& renderer, View& view, double elapsed, double clockSeconds, bool record,
                               const Subject& subject) {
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
        feedView.eye = placement.position;
        feedView.forward = unit(placement.forward);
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
            subject(camera.placement, pending.frame, pending.target);
        }
    }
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
    const double wall = double(SDL_GetTicksNS()) * 1e-9;
    const ImGuiIO& io = ImGui::GetIO();
    if (data.album && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_M, false) &&
        std::uint64_t(SDL_GetTicksNS()) >= data.suppressToggleUntil) {
        data.setMonitorOpen(!data.monitorOpen);
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 workPos = viewport->WorkPos;
    const ImVec2 workSize = viewport->WorkSize;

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

    if (data.previewActive) {
        ImGui::SetNextWindowPos({workPos.x + workSize.x - 300.f, workPos.y + 70.f}, ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowBgAlpha(.92f);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoFocusOnAppearing;
        if (ImGui::Begin("Prévia da câmera###venn_camera_preview", nullptr, flags)) {
            if (data.previewTex != 0) {
                ImGui::Image(static_cast<ImTextureID>(data.previewTex), {256.f, 144.f});
            } else {
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::Dummy({256.f, 144.f});
                ImGuiIO& mutableIo = ImGui::GetIO();
                (void)mutableIo;
                auto* drawList = ImGui::GetWindowDrawList();
                drawList->AddRectFilled(origin, {origin.x + 256.f, origin.y + 144.f}, IM_COL32(8, 13, 18, 255));
                drawList->AddRect(origin, {origin.x + 256.f, origin.y + 144.f}, IM_COL32(117, 124, 131, 255));
                const char* label = "Capturando prévia...";
                const ImVec2 text = ImGui::CalcTextSize(label);
                drawList->AddText({origin.x + (256.f - text.x) * .5f, origin.y + (144.f - text.y) * .5f},
                                  IM_COL32(225, 219, 207, 230), label);
            }
            if (data.album) {
                ImGui::TextColored({.96f, .76f, .48f, 1.f}, "%s", padHint("[P] Instalar câmera"));
                ImGui::TextDisabled("Mire numa superfície a até 2,6 m.");
                ImGui::TextDisabled("%s", padHint("[M] Monitor de câmeras"));
            } else {
                ImGui::TextDisabled("O que a câmera verá deste ponto.");
            }
        }
        ImGui::End();
    }

    if (!data.monitorOpen) return;

    bool open = true;
    ImGui::SetNextWindowPos({workPos.x + std::max(20.f, workSize.x - 680.f),
                             workPos.y + std::max(20.f, workSize.y - 500.f)}, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize({640.f, 480.f}, ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Monitor de câmeras###venn_camera_monitor", &open, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        if (!open) data.setMonitorOpen(false);
        return;
    }

    constexpr ImVec4 muted{.73f, .75f, .71f, 1.f};
    constexpr ImVec4 amber{.96f, .76f, .48f, 1.f};
    constexpr ImVec4 good{.62f, .84f, .63f, 1.f};
    constexpr ImVec4 warn{.94f, .62f, .49f, 1.f};

    if (data.records.empty()) {
        ImGui::TextUnformatted("Nenhuma câmera instalada.");
        if (data.album) {
            ImGui::TextDisabled("%s", padHint("Equipe a câmera [3] e fixe com [P] numa parede.",
                                              "Equipe a câmera no inventário e fixe com {D-pad baixo} numa parede."));
            ImGui::TextDisabled("%s", padHint("[M] abre/fecha este monitor."));
        } else {
            ImGui::TextDisabled("Empunhe uma câmera e fixe-a numa parede.");
        }
        if (ImGui::Button("Fechar")) open = false;
        ImGui::End();
        if (!open) data.setMonitorOpen(false);
        return;
    }

    data.ensureSelection();
    Record* selected = data.record(data.selectedSerial);
    if (!selected) {
        ImGui::TextUnformatted("Nenhuma câmera selecionada.");
        if (ImGui::Button("Fechar")) open = false;
        ImGui::End();
        if (!open) data.setMonitorOpen(false);
        return;
    }

    const auto recordLabel = [](const Record& item) {
        return "Câmera #" + std::to_string(item.serial) +
               (item.active ? " (instalada)" : " (gravada)") +
               " - " + std::to_string(item.frames.size()) + " quadros";
    };
    const auto drawFrame = [&](const Frame* frame, std::uint64_t texture, std::uint64_t shown,
                               ImVec2 size, const char* emptyLabel) {
        const bool ready = frame && texture != 0 && shown == frame->id;
        if (ready) {
            ImGui::Image(static_cast<ImTextureID>(texture), size);
            return;
        }
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::Dummy(size);
        auto* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(origin, {origin.x + size.x, origin.y + size.y}, IM_COL32(8, 13, 18, 255));
        drawList->AddRect(origin, {origin.x + size.x, origin.y + size.y}, IM_COL32(117, 124, 131, 255));
        const char* label = emptyLabel;
        if (frame && !ready) label = "Sincronizando quadro...";
        const ImVec2 text = ImGui::CalcTextSize(label);
        drawList->AddText({origin.x + std::max(4.f, (size.x - text.x) * .5f),
                           origin.y + (size.y - text.y) * .5f},
                          IM_COL32(225, 219, 207, 230), label);
    };
    const auto drawFrameInfo = [&](const Frame* frame, const char* prefix) {
        if (!frame) {
            ImGui::TextDisabled("%s aguardando primeiro quadro...", prefix);
            return;
        }
        ImGui::Text("%s %s  -  t=%.1fs  -  quadro #%llu", prefix,
                    clockLabel(frame->clockSeconds).c_str(), frame->elapsed,
                    static_cast<unsigned long long>(frame->id));
        if (frame->subject >= 0) {
            const int subject = std::min(frame->subject, int(Parasite));
            if (frame->suspicious())
                ImGui::TextColored(amber, "Enquadramento: %s - SUSPEITO", residentNames[std::size_t(subject)]);
            else
                ImGui::TextColored(muted, "Enquadramento: %s", residentNames[std::size_t(subject)]);
        } else {
            if (data.album) ImGui::TextDisabled("Enquadramento: sem residente em linha de vista");
            else if (frame->name.empty()) ImGui::TextDisabled("Ninguém no quadro");
            else ImGui::TextColored(amber, "No quadro: %s", frame->name.c_str());
        }
    };

    // Seleção e navegação entre câmeras (ativas e gravadas).
    ImGui::SetNextItemWidth(330.f);
    if (ImGui::BeginCombo("Câmera selecionada", recordLabel(*selected).c_str())) {
        for (const auto& item : data.records) {
            const bool current = item.serial == selected->serial;
            if (ImGui::Selectable(recordLabel(item).c_str(), current)) data.selectRecord(item.serial);
            if (current) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    selected = data.record(data.selectedSerial);
    if (!selected) {
        ImGui::End();
        if (!open) data.setMonitorOpen(false);
        return;
    }
    if (data.records.size() > 1) {
        const auto position = std::find_if(data.records.begin(), data.records.end(),
            [&](const Record& item) { return item.serial == selected->serial; });
        const std::size_t index = std::size_t(position - data.records.begin());
        if (ImGui::Button("Câmera anterior"))
            data.selectRecord(data.records[(index + data.records.size() - 1) % data.records.size()].serial);
        ImGui::SameLine();
        if (ImGui::Button("Próxima câmera"))
            data.selectRecord(data.records[(index + 1) % data.records.size()].serial);
        selected = data.record(data.selectedSerial);
        if (!selected) {
            ImGui::End();
            if (!open) data.setMonitorOpen(false);
            return;
        }
    }

    // Reprodução do quadro selecionado antes dos controles deste quadro.
    if (data.playing) {
        if (data.liveView || selected->frames.size() < 2) {
            data.playing = false;
        } else {
            data.playTimer += double(ImGui::GetIO().DeltaTime);
            if (data.playTimer >= playbackStep) {
                data.playTimer = std::fmod(data.playTimer, playbackStep);
                int current = State::indexOf(*selected, data.replayFrameId);
                if (current < 0) current = 0;
                const int next = (current + 1) % int(selected->frames.size());
                data.replayFrameId = selected->frames[std::size_t(next)].id;
            }
        }
    }

    ImGui::BeginDisabled(!selected->active);
    if (ImGui::Button("Ao vivo")) {
        data.liveView = true;
        data.playing = false;
        data.playTimer = 0.0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(selected->frames.empty());
    if (ImGui::Button("Gravação")) {
        data.liveView = false;
        data.replayFrameId = selected->frames.back().id;
        data.playing = false;
        data.playTimer = 0.0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (data.liveView && selected->active)
        ImGui::TextColored(amber, "AO VIVO");
    else
        ImGui::TextColored(muted, "GRAVAÇÃO");
    ImGui::SameLine();
    ImGui::TextDisabled("%zu quadros", selected->frames.size());

    const Frame* primary = data.desiredPrimary(*selected);
    int primaryIndex = primary ? State::indexOf(*selected, primary->id) : -1;

    if (!selected->frames.empty()) {
        ImGui::Separator();
        ImGui::BeginDisabled(primaryIndex <= 0);
        if (ImGui::Button("Anterior")) {
            data.liveView = false;
            data.playing = false;
            data.playTimer = 0.0;
            data.replayFrameId = selected->frames[std::size_t(primaryIndex - 1)].id;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(primaryIndex < 0 || primaryIndex + 1 >= int(selected->frames.size()));
        if (ImGui::Button("Próximo")) {
            data.liveView = false;
            data.playing = false;
            data.playTimer = 0.0;
            data.replayFrameId = selected->frames[std::size_t(primaryIndex + 1)].id;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(selected->frames.size() < 2);
        if (ImGui::Button(data.playing ? "Pausar" : "Reproduzir")) {
            if (data.playing) {
                data.playing = false;
            } else {
                const bool startOver = data.liveView || primaryIndex < 0 ||
                                       primaryIndex + 1 >= int(selected->frames.size());
                if (startOver) data.replayFrameId = selected->frames.front().id;
                data.liveView = false;
                data.playing = true;
                data.playTimer = 0.0;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        int sliderIndex = std::max(0, primaryIndex);
        ImGui::SetNextItemWidth(220.f);
        if (ImGui::SliderInt("##camera_timeline", &sliderIndex, 0, int(selected->frames.size()) - 1,
                             "Quadro %d")) {
            data.liveView = false;
            data.playing = false;
            data.playTimer = 0.0;
            data.replayFrameId = selected->frames[std::size_t(sliderIndex)].id;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%d/%zu", std::max(0, primaryIndex) + 1, selected->frames.size());
    }

    primary = data.desiredPrimary(*selected);
    primaryIndex = primary ? State::indexOf(*selected, primary->id) : -1;

    ImGui::Checkbox("Comparar dois momentos / duas câmeras", &data.compareView);
    if (!data.compareView) {
        data.compareTex = 0;
        data.shownCompareId = 0;
    } else {
        data.ensureCompare();
        Record* compared = data.record(data.compareSerial);
        if (!compared) {
            ImGui::End();
            if (!open) data.setMonitorOpen(false);
            return;
        }
        ImGui::SetNextItemWidth(330.f);
        if (ImGui::BeginCombo("Comparar com", recordLabel(*compared).c_str())) {
            for (const auto& item : data.records) {
                const bool current = item.serial == compared->serial;
                if (ImGui::Selectable(recordLabel(item).c_str(), current)) {
                    if (data.compareSerial != item.serial) {
                        data.compareSerial = item.serial;
                        data.compareFrameId = 0;
                        data.compareTex = 0;
                        data.shownCompareId = 0;
                    }
                }
                if (current) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        compared = data.record(data.compareSerial);
        if (compared && !compared->frames.empty()) {
            const Frame* comparedFrame = data.desiredCompare(*compared);
            int comparedIndex = comparedFrame ? State::indexOf(*compared, comparedFrame->id) : -1;
            ImGui::BeginDisabled(comparedIndex <= 0);
            if (ImGui::Button("Anterior##compare")) {
                data.compareFrameId = compared->frames[std::size_t(comparedIndex - 1)].id;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(comparedIndex < 0 ||
                                 comparedIndex + 1 >= int(compared->frames.size()));
            if (ImGui::Button("Próximo##compare")) {
                data.compareFrameId = compared->frames[std::size_t(comparedIndex + 1)].id;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            int comparedSlider = std::max(0, comparedIndex);
            ImGui::SetNextItemWidth(220.f);
            if (ImGui::SliderInt("##compare_timeline", &comparedSlider, 0,
                                 int(compared->frames.size()) - 1, "Quadro %d"))
                data.compareFrameId = compared->frames[std::size_t(comparedSlider)].id;
        }
    }

    primary = data.desiredPrimary(*selected);
    primaryIndex = primary ? State::indexOf(*selected, primary->id) : -1;
    const Record* comparedRecord = data.compareView ? data.record(data.compareSerial) : nullptr;
    const Frame* compared = comparedRecord ? data.desiredCompare(*comparedRecord) : nullptr;

    ImGui::Separator();
    const ImVec2 primarySize = data.compareView ? ImVec2(292.f, 164.f) : ImVec2(320.f, 180.f);
    ImGui::BeginGroup();
    const char* primaryEmpty = selected->frames.empty()
        ? (selected->active ? "Aguardando primeiro quadro..." : "Sem quadros gravados")
        : "Sincronizando quadro...";
    drawFrame(primary, data.primaryTex, data.shownPrimaryId, primarySize, primaryEmpty);
    drawFrameInfo(primary, "A:");
    if (data.album) {
        const bool canExport = primary && data.primaryTex != 0 && data.shownPrimaryId == primary->id;
        ImGui::BeginDisabled(!canExport);
        if (ImGui::Button("Exportar quadro ao Álbum")) {
            if (primary) {
                data.pendingExport.origin = selected->placement.position;
                const auto stored = data.targets.find(primary->id);
                data.pendingExport.target = stored != data.targets.end()
                    ? stored->second
                    : selected->placement.position + unit(selected->placement.forward) * 2.f;
                data.pendingExport.elapsed = float(primary->elapsed);
                data.pendingExport.actor = primary->subject;
                data.exportRequested = true;
                data.exportMessage.clear();
                data.exportOk = false;
            }
        }
        ImGui::EndDisabled();
        if (!data.exportMessage.empty())
            ImGui::TextColored(data.exportOk ? good : warn, "%s", data.exportMessage.c_str());
    }
    ImGui::EndGroup();

    if (data.compareView && comparedRecord) {
        ImGui::SameLine();
        ImGui::BeginGroup();
        const char* compareEmpty = comparedRecord->frames.empty()
            ? (comparedRecord->active ? "Aguardando primeiro quadro..." : "Sem quadros gravados")
            : "Sincronizando quadro...";
        drawFrame(compared, data.compareTex, data.shownCompareId, primarySize, compareEmpty);
        drawFrameInfo(compared, "B:");
        if (primary && compared)
            ImGui::TextColored(amber, "Intervalo: %s",
                               intervalLabel(primary->clockSeconds, compared->clockSeconds).c_str());
        ImGui::EndGroup();
    } else if (data.album && !data.compareView && data.exportMessage.empty()) {
        ImGui::TextDisabled("Exportação independente: o quadro vai ao Álbum do Caderno.");
    }

    ImGui::Separator();
    if (!data.album) ImGui::TextDisabled("%s", padHint("Esc fecha - Esquerda/Direita quadro - Espaço reproduz",
                                                       "{B} fecha - {LB}/{RB} quadro - {Y} reproduz"));
    else ImGui::TextDisabled("%s", padHint("Teclas: M abre/fecha - Esc fecha - Esquerda/Direita quadro - Espaço reproduz",
                                      "{B} fecha - {LB}/{RB} quadro - {Y} reproduz"));
    ImGui::End();
    if (!open) data.setMonitorOpen(false);
}

bool CameraSurveillance::key(int scancode) {
    if (!state) return false;
    auto& data = *state;
    const std::uint64_t now = SDL_GetTicksNS();
    if (data.album && scancode == SDL_SCANCODE_M) {
        data.setMonitorOpen(!data.monitorOpen);
        data.suppressToggleUntil = now + toggleSuppressionNs;
        return true;
    }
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

nlohmann::json CameraSurveillance::save() const {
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
        recordJson["posicao"] = nlohmann::json::array(
            {double(record.placement.position.x), double(record.placement.position.y),
             double(record.placement.position.z)});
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
            frameJson["alvo"] = nlohmann::json::array({double(target.x), double(target.y), double(target.z)});
            frameJson["pixels"] = encodeBase64(frame.pixels);
            recordJson["quadros"].push_back(std::move(frameJson));
        }
        root["cameras"].push_back(std::move(recordJson));
    }
    return root;
}

void CameraSurveillance::load(const nlohmann::json& data) {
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
        fresh->album = !state || state->album;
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
            record.placement.position = jsonVector(cameraJson.at("posicao"), "posicao");
            glm::vec3 direction = jsonVector(cameraJson.at("direcao"), "direcao");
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
                if (subject < -1 || subject >= ActorCount)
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
                    target = jsonVector(frameJson.at("alvo"), "alvo");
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
    if (staged.state)
        state = std::move(staged.state);
    else
        state = std::make_unique<State>();
    auto& data = *state;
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
    data.suppressToggleUntil = 0;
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
