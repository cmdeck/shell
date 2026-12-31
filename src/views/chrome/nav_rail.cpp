#include "cmdeck/shell/views/chrome/nav_rail.hpp"

#include "guikit/graphics/icon.hpp"
#include "guikit/surfaces/activity_bar.hpp"
#include "keel/format.h"

namespace cmdeck::shell {
using namespace keel;

void NavRail::Render(
    guikit::Context& ui,
    DeckSection activeSection,
    bool showIdeSection,
    u64 activeUiAppId,
    ArrayRef<DeckRunningUiAppInfo> runningApps,
    usize activeProcCount,
    const NavRailCallbacks& cbs
) {
    using namespace guikit;

    char badgeBuf[16]{};
    const StringRef procBadge = (activeProcCount > 0u) ? format_buf(badgeBuf, "{}", activeProcCount) : StringRef{};
    DeckSection sec = activeSection;

    auto bar = ActivityBar(ui, ActivityBarOptions{.side = SidebarSide::Left, .style = ActivityBarStyle::Indicator});
    if (bar.Option(sec, DeckSection::Shortcuts, ActivityBarItem{
        .icon = Icon::Flash(),
        .text = "Shortcuts",
        .tooltip = "Shortcuts (Alt+1)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Shortcuts);
    }
    if (bar.Option(sec, DeckSection::Commander, ActivityBarItem{
        .icon = Icon::Folder(),
        .text = "Commander",
        .tooltip = "Commander (Alt+2)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Commander);
    }
    if (bar.Option(sec, DeckSection::Inspector, ActivityBarItem{
        .icon = Icon::Eye(),
        .text = "Inspector",
        .tooltip = "Data & Media Inspector (Alt+3)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Inspector);
    }
    if (showIdeSection) {
        if (bar.Option(sec, DeckSection::Ide, ActivityBarItem{
            .icon = Icon::Edit(),
            .text = "IDE",
            .tooltip = "NumKit IDE (Alt+4)",
        }).changed) {
            if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Ide);
        }
    }
    if (bar.Option(sec, DeckSection::Terminal, ActivityBarItem{
        .icon = Icon::RunSection(),
        .text = "Terminal",
        .tooltip = showIdeSection ? "Terminal (Alt+5)" : "Terminal (Alt+4)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Terminal);
    }
    if (bar.Option(sec, DeckSection::Processes, ActivityBarItem{
        .icon = Icon::LineChart(),
        .text = "Processes",
        .tooltip = showIdeSection ? "Processes (Alt+6)" : "Processes (Alt+5)",
        .badge = procBadge,
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Processes);
    }
    if (bar.Option(sec, DeckSection::Hardware, ActivityBarItem{
        .icon = Icon::Info(),
        .text = "Hardware",
        .tooltip = showIdeSection ? "Hardware (Alt+7)" : "Hardware (Alt+6)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Hardware);
    }

    if (!runningApps.empty()) {
        bar.Separator();
        for (usize i = 0u; i < runningApps.size(); ++i) {
            const auto& app = runningApps[i];
            char tip[96]{};
            const bool isCur = (activeSection == DeckSection::RunningApp && activeUiAppId == app.app_id);
            if (bar.Action(ActivityBarItem{
                .text = app.monogram.as_ref(),
                .tooltip = format_buf(tip, "{} [Running App]", app.title.as_ref()),
                .active = isCur,
            }).clicked) {
                if (cbs.onOpenUiApp) cbs.onOpenUiApp(app.app_id);
            }
        }
    }

    bar.Spacer();
    if (bar.Option(sec, DeckSection::Settings, ActivityBarItem{
        .icon = Icon::Settings(),
        .text = "Settings",
        .tooltip = "Settings (Alt+9)",
    }).changed) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Settings);
    }
    if (bar.Action(ActivityBarItem{
        .icon = Icon::Stop(),
        .text = "Power",
        .tooltip = "Power (F10 / Alt+0)",
    }).clicked) {
        if (cbs.onOpenPowerModal) cbs.onOpenPowerModal();
    }
}

} // namespace cmdeck::shell
