#pragma once

#include "../app/settings.hpp"
#include <SDL3/SDL_scancode.h>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ImFont;

namespace venn {

class Audio;

struct GameOccurrence {
    std::string id;
    std::string title;
    std::string description;
    std::filesystem::path manifest;
    std::filesystem::path package;
};

struct GameSpec {
    std::string name;
    std::string subtitle;
    std::string credits;
    std::filesystem::path bgPackage;
    glm::vec3 bgEye{};
    glm::vec3 bgForward{0.f, 0.f, 1.f};
    int bgPeriod = 1;
    int bgWeather = 1;
    std::vector<GameOccurrence> occurrences;
    bool campaign{}; // Há campanha.json ao lado do fundo: os contratos se aceitam no mundo, não no menu.

    static GameSpec load(const std::filesystem::path& path);
};

class TitleMenu {
public:
    enum class Screen { None, Title, Occurrences, Credits, Pause, Options, Confirm, Loading };
    enum class OptionsTab { Video, Audio, Controls, Comfort };

    struct MenuCaps {
        const char* unlockedMode = nullptr;
        bool dlssAvailable = false;
        std::string raysReason;
        bool hasGameSpec = false;
        bool canSave = false; // Há partida aberta, com ou sem ocorrência, e ela grava.
        bool preparingWorld = false, retryWorld = false;
        bool unsaved = false;
        bool pauseAllowed = false;
        bool hasOccurrence = false;
        bool hasCampaign = false;
        std::string controlsText;
    };

    struct MenuAction {
        enum class Kind {
            None,
            StartFree,
            ContinueFree,
            StartOccurrence,
            ContinueOccurrence,
            Resume,
            Save,
            Load,
            ReturnTitle,
            Quit,
            SettingsChanged,
            SettingsClosed,
            OpenNotebook,
            OpenSurveillance,
            OpenGuide,
            OpenContracts,
            RetryWorld
        };
        Kind kind = Kind::None;
        int occurrenceIndex = -1;
    };

    struct LatestSave {
        int occurrenceIndex = -1; // -1: a partida livre.
        std::string title;
        std::string when;
    };

    void attachSpec(const GameSpec* spec);
    void setAudio(Audio* audio) { audio_ = audio; }
    // Fontes em tamanhos crescentes: o menu usa a menor que cobre a altura da janela.
    struct Fonts { std::array<ImFont*, 3> body{}; ImFont* heading{}; };
    void setFonts(const Fonts& fonts) { fonts_ = fonts; }
    void refreshSaves(const std::filesystem::path& prefDir);

    void openTitle(const std::filesystem::path& prefDir);
    void openPause();
    void confirmQuit();
    void close();
    void setNotice(std::string notice) { notice_ = std::move(notice); }
    void clearNotice() { notice_.clear(); }

    Screen screen() const { return screen_; }
    OptionsTab tab() const { return tab_; }
    bool open() const { return screen_ != Screen::None; }
    bool inPause() const {
        return screen_ == Screen::Pause ||
               (screen_ == Screen::Options && optionsReturn_ == Screen::Pause) ||
               (screen_ == Screen::Confirm &&
                (confirmReturn_ == Screen::Pause || confirmReturn_ == Screen::None));
    }
    bool inTitle() const {
        return screen_ == Screen::Title || screen_ == Screen::Occurrences ||
               screen_ == Screen::Credits || screen_ == Screen::Loading ||
               (screen_ == Screen::Options && optionsReturn_ == Screen::Title) ||
               (screen_ == Screen::Confirm && confirmReturn_ == Screen::Title);
    }

    MenuAction takeAction();
    MenuAction takePendingLoad();

    void handleKey(SDL_Scancode key, Settings& settings, const MenuCaps& caps);
    void draw(Settings& settings, const MenuCaps& caps);

    nlohmann::json describe(const Settings& settings, const MenuCaps& caps) const;
    void choose(std::string_view id, Settings& settings, const MenuCaps& caps);
    void set(std::string_view id, std::string_view value, Settings& settings, const MenuCaps& caps);

private:
    enum class ItemKind { Action, Tab, Toggle, IntRange, FloatRange, Choice };
    struct MenuItem {
        std::string id;
        std::string text;
        std::string detail;
        bool active = true;
        ItemKind kind = ItemKind::Action;
        nlohmann::json value = nullptr;
    };
    enum class ConfirmTarget { None, ReturnTitle, Quit, Load };

    std::vector<MenuItem> buildItems(const Settings& settings, const MenuCaps& caps) const;
    void emit(MenuAction action);
    void beginLoad(MenuAction action);
    void activate(std::string_view id, Settings& settings, const MenuCaps& caps);
    void stepValue(std::string_view id, int direction, Settings& settings, const MenuCaps& caps);
    void setFocus(int index);
    void moveFocus(int delta, const std::vector<MenuItem>& items);
    void switchTab(int delta);
    void leaveOptions();
    void playMove();
    void playConfirm();

    const GameSpec* spec_ = nullptr;
    Audio* audio_ = nullptr;
    Fonts fonts_{};
    Screen screen_ = Screen::None;
    Screen optionsReturn_ = Screen::Title;
    Screen confirmReturn_ = Screen::Pause;
    OptionsTab tab_ = OptionsTab::Video;
    ConfirmTarget confirmTarget_ = ConfirmTarget::None;
    std::optional<LatestSave> latestSave_;
    std::string notice_;
    int focus_ = 0;
    float scrollDelta_ = 0.f;
    bool focusPending_ = false;
    MenuAction action_{};
    MenuAction pendingLoad_{};
};

} // namespace venn
