#include "settings.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include "../platform/atomic_file.hpp"

namespace venn {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr int settingsFormat = 1;
constexpr std::uintmax_t maxSettingsSize = 1024 * 1024;
constexpr int maxJsonDepth = 16;
constexpr const char* settingsFile = "opcoes.json";

const Json* findObject(const Json& root, const char* key) {
    const auto it = root.find(key);
    if (it == root.end() || !it->is_object()) return nullptr;
    return &*it;
}

void readBool(const Json& obj, const char* key, bool& out) {
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_boolean()) out = it->get<bool>();
}

void readInt(const Json& obj, const char* key, int& out, int low, int high, bool allowZero = false) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return;
    const auto value = it->get<std::int64_t>();
    if ((allowZero && value == 0) || (value >= low && value <= high))
        out = static_cast<int>(value);
}

void readFloat(const Json& obj, const char* key, float& out, float low, float high) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number() || it->is_boolean()) return;
    const double raw = it->get<double>();
    const float value = static_cast<float>(raw);
    if (!std::isfinite(raw) || !std::isfinite(value)) return;
    if (value >= low && value <= high) out = value;
}

void readUpscale(const Json& obj, const char* key, Upscale& out) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return;
    const auto& text = it->get_ref<const std::string&>();
    const auto found = std::ranges::find(upscaleKeys, std::string_view(text));
    if (found != upscaleKeys.end())
        out = static_cast<Upscale>(found - upscaleKeys.begin());
}

template<class Enum, std::size_t N>
void readChoice(const Json& obj, const char* key, Enum& out, const std::array<std::string_view,N>& keys) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return;
    const auto found = std::ranges::find(keys,std::string_view(it->get_ref<const std::string&>()));
    if (found != keys.end()) out = static_cast<Enum>(found-keys.begin());
}

void readSubtitleScale(const Json& obj, const char* key, int& out) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return;
    const auto value = it->get<std::int64_t>();
    if (value == 100 || value == 125 || value == 150)
        out = static_cast<int>(value);
}

} // namespace

Settings loadSettings(const fs::path& directory) {
    Settings settings{};
    if (directory.empty()) return settings;
    const fs::path path = directory / settingsFile;
    std::error_code ec;
    const auto status = fs::status(path, ec);
    if (ec || !fs::is_regular_file(status)) return settings;
    const auto size = fs::file_size(path, ec);
    if (ec || size == 0 || size > maxSettingsSize) return settings;

    std::ifstream file(path, std::ios::binary);
    if (!file) return settings;
    std::string data(static_cast<std::size_t>(size), '\0');
    if (!file.read(data.data(), static_cast<std::streamsize>(size))) return settings;

    bool tooDeep = false;
    Json doc;
    try {
        doc = Json::parse(data, [&](int depth, Json::parse_event_t, Json&) {
            if (depth > maxJsonDepth) {
                tooDeep = true;
                return false;
            }
            return true;
        }, false);
    } catch (...) {
        return settings;
    }
    if (tooDeep || doc.is_discarded() || !doc.is_object()) return settings;

    if (const auto fmt = doc.find("formato"); fmt != doc.end()) {
        if (!fmt->is_number_integer() || fmt->get<std::int64_t>() != settingsFormat)
            return settings;
    }

    if (const Json* video = findObject(doc, "video")) {
        readBool(*video, "tela_cheia", settings.fullscreen);
        readBool(*video, "vsync", settings.vsync);
        readInt(*video, "limite_fps", settings.fpsLimit, 10, 1000, true);
        readUpscale(*video, "dlss", settings.dlss);
        readBool(*video, "raios", settings.rays);
        readFloat(*video, "brilho", settings.brightness, 0.15f, 3.0f);
    }
    if (const Json* audio = findObject(doc, "som")) {
        readInt(*audio, "geral", settings.masterVolume, 0, 100);
        readInt(*audio, "vozes", settings.voiceVolume, 0, 100);
        readInt(*audio, "efeitos", settings.effectsVolume, 0, 100);
        readInt(*audio, "ambiente", settings.ambientVolume, 0, 100);
    }
    if (const Json* controls = findObject(doc, "controles")) {
        readFloat(*controls, "sensibilidade_mouse", settings.mouseSensitivity, 0.2f, 3.0f);
        readFloat(*controls, "sensibilidade_controle", settings.padSensitivity, 0.2f, 3.0f);
        readBool(*controls, "inverter_vertical", settings.invertY);
        readBool(*controls, "vibracao", settings.vibration);
        readFloat(*controls, "balanco_veiculo", settings.vehicleSway, 0.0f, 1.0f);
        readChoice(*controls,"direcao_veiculo",settings.vehicleAxes.steer,vehicleSteerKeys);
        readChoice(*controls,"acelerador_veiculo",settings.vehicleAxes.throttle,vehiclePedalKeys);
        readChoice(*controls,"freio_veiculo",settings.vehicleAxes.brake,vehiclePedalKeys);
        readBool(*controls,"inverter_direcao_veiculo",settings.vehicleAxes.invertSteer);
    }
    if (const Json* comfort = findObject(doc, "conforto")) {
        readSubtitleScale(*comfort, "tamanho_legenda", settings.subtitleScale);
        readBool(*comfort, "indicacoes", settings.showPrompts);
        readBool(*comfort, "avisos", settings.showNotices);
        readBool(*comfort, "instrucoes", settings.showTutorial);
    }
    return settings;
}

bool saveSettings(const fs::path& directory, const Settings& settings) {
    if (directory.empty()) return false;
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) return false;

    const auto dlssIndex = std::min<std::size_t>(static_cast<std::size_t>(settings.dlss), upscaleKeys.size() - 1);
    const int fps = (settings.fpsLimit == 0 || (settings.fpsLimit >= 10 && settings.fpsLimit <= 1000))
                        ? settings.fpsLimit
                        : 0;
    const int subScale = (settings.subtitleScale == 100 || settings.subtitleScale == 125 || settings.subtitleScale == 150)
                             ? settings.subtitleScale
                             : 100;
    const float brightness = std::isfinite(settings.brightness) ? std::clamp(settings.brightness, 0.15f, 3.0f) : 1.0f;
    const float mouseSens = std::isfinite(settings.mouseSensitivity) ? std::clamp(settings.mouseSensitivity, 0.2f, 3.0f) : 1.0f;
    const float padSens = std::isfinite(settings.padSensitivity) ? std::clamp(settings.padSensitivity, 0.2f, 3.0f) : 1.0f;

    Json doc{
        {"formato", settingsFormat},
        {"video", {
            {"tela_cheia", settings.fullscreen},
            {"vsync", settings.vsync},
            {"limite_fps", fps},
            {"dlss", upscaleKeys[dlssIndex]},
            {"raios", settings.rays},
            {"brilho", brightness},
        }},
        {"som", {
            {"geral", std::clamp(settings.masterVolume, 0, 100)},
            {"vozes", std::clamp(settings.voiceVolume, 0, 100)},
            {"efeitos", std::clamp(settings.effectsVolume, 0, 100)},
            {"ambiente", std::clamp(settings.ambientVolume, 0, 100)},
        }},
        {"controles", {
            {"sensibilidade_mouse", mouseSens},
            {"sensibilidade_controle", padSens},
            {"inverter_vertical", settings.invertY},
            {"balanco_veiculo", std::isfinite(settings.vehicleSway) ? std::clamp(settings.vehicleSway, 0.0f, 1.0f) : 1.0f},
            {"vibracao", settings.vibration},
            {"direcao_veiculo", vehicleSteerKeys[size_t(settings.vehicleAxes.steer)]},
            {"acelerador_veiculo", vehiclePedalKeys[size_t(settings.vehicleAxes.throttle)]},
            {"freio_veiculo", vehiclePedalKeys[size_t(settings.vehicleAxes.brake)]},
            {"inverter_direcao_veiculo", settings.vehicleAxes.invertSteer},
        }},
        {"conforto", {
            {"tamanho_legenda", subScale},
            {"indicacoes", settings.showPrompts},
            {"avisos", settings.showNotices},
            {"instrucoes", settings.showTutorial},
        }},
    };

    try {
        std::string text = doc.dump(2);
        text.push_back('\n');
        if (text.size() > maxSettingsSize) return false;
        return writeAtomic(directory / settingsFile, text);
    } catch (...) {
        return false;
    }
}

Settings applyOverrides(const Settings& saved, const SettingsOverrides& overrides) {
    Settings copy = saved;
    if (overrides.dlss) copy.dlss = overrides.dlssValue;
    if (overrides.rays) copy.rays = overrides.raysValue;
    return copy;
}

void resetVideo(Settings& settings) {
    const Settings defaults{};
    settings.fullscreen = defaults.fullscreen;
    settings.vsync = defaults.vsync;
    settings.fpsLimit = defaults.fpsLimit;
    settings.dlss = defaults.dlss;
    settings.rays = defaults.rays;
    settings.brightness = defaults.brightness;
}

void resetAudio(Settings& settings) {
    const Settings defaults{};
    settings.masterVolume = defaults.masterVolume;
    settings.voiceVolume = defaults.voiceVolume;
    settings.effectsVolume = defaults.effectsVolume;
    settings.ambientVolume = defaults.ambientVolume;
}

void resetControls(Settings& settings) {
    const Settings defaults{};
    settings.mouseSensitivity = defaults.mouseSensitivity;
    settings.padSensitivity = defaults.padSensitivity;
    settings.invertY = defaults.invertY;
    settings.vibration = defaults.vibration;
    settings.vehicleSway = defaults.vehicleSway;
    settings.vehicleAxes = defaults.vehicleAxes;
}

void resetComfort(Settings& settings) {
    const Settings defaults{};
    settings.subtitleScale = defaults.subtitleScale;
    settings.showPrompts = defaults.showPrompts;
    settings.showNotices = defaults.showNotices;
    settings.showTutorial = defaults.showTutorial;
}

uint64_t frameIntervalNs(int fpsLimit) {
    if (fpsLimit <= 0) return 0;
    const auto rate = static_cast<uint64_t>(fpsLimit);
    return (1000000000ULL + rate - 1ULL) / rate;
}

} // namespace venn
