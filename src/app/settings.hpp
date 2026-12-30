#pragma once

#include "../render/renderer.hpp"
#include <cstdint>
#include <filesystem>

namespace venn {

struct Settings {
    // Vídeo
    bool fullscreen = false;
    bool vsync = true;
    int fpsLimit = 0; // 0 = sem limite; senão [10, 1000]
    Upscale dlss = Upscale::Off;
    bool rays = false;
    float brightness = 1.0f; // [0.15f, 3.0f] -> View::exposure

    // Som (0..100)
    int masterVolume = 100;
    int voiceVolume = 100;
    int effectsVolume = 100;
    int ambientVolume = 100;

    // Controles
    float mouseSensitivity = 1.0f; // [0.2f, 3.0f]
    float padSensitivity = 1.0f;   // [0.2f, 3.0f]
    bool invertY = false;
    bool vibration = true;
    float vehicleSway = 1.0f;      // [0.0f, 1.0f]: balanço da câmera na cabine

    // Conforto
    int subtitleScale = 100; // 100, 125 ou 150
    bool showPrompts = true;
    bool showNotices = true;
    bool showTutorial = true;
};

struct SettingsOverrides {
    bool dlss = false;
    Upscale dlssValue = Upscale::Off;
    bool rays = false;
    bool raysValue = false;
};

Settings loadSettings(const std::filesystem::path& directory);
bool saveSettings(const std::filesystem::path& directory, const Settings& settings);
Settings applyOverrides(const Settings& saved, const SettingsOverrides& overrides);

void resetVideo(Settings& settings);
void resetAudio(Settings& settings);
void resetControls(Settings& settings);
void resetComfort(Settings& settings);

uint64_t frameIntervalNs(int fpsLimit);

} // namespace venn
