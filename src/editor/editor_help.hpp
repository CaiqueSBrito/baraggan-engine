#pragma once

#include "../ui/workspace.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace venn {
class EditorHelp {
public:
    void draw();
    void tour(Space current, bool playing, bool hasSelection, bool drawerOpen, bool& requestHelp);

private:
    struct Guide {
        std::string title, result, search;
        std::vector<std::string> steps, commands;
        bool visible = true;
    };
    struct Group {
        std::string name;
        std::vector<std::size_t> guides;
    };
    static constexpr std::size_t noGuide = static_cast<std::size_t>(-1);
    enum class Copy { None, Success, Failure };

    void loadCatalog();
    void filterGuides();
    void selectGuide(std::size_t index);
    void drawGuideList();
    void drawGuideDetail();

    std::vector<Guide> guides_;
    std::vector<Group> groups_;
    std::string query_;
    std::size_t selected_ = noGuide, copiedCommand_ = 0;
    Copy copy_ = Copy::None;
    bool catalogRead_ = false, resetDetailScroll_ = false, wideLayout_ = false;

    enum class TourStep { Select, Drawer, Test, Play, Help, Return, Offer, Closed };
    struct TourFrame {
        Space space;
        bool playing, hasSelection, drawerOpen;
    };

    void loadTour();
    void closeTour();
    void observeTour(const TourFrame& before, const TourFrame& now);

    std::optional<TourFrame> previous_;
    std::filesystem::path marker_;
    TourStep step_ = TourStep::Closed;
    bool reopenTour_ = false, markerPending_ = false, markerFailed_ = false;
};
} // namespace venn
