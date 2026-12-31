#include "cmdeck/shell/views/chrome/deck_status_bar.hpp"

#include "guikit/style/state_color.hpp"
#include "guikit/surfaces/status_bar.hpp"
#include "keel/format.h"

namespace cmdeck::shell {
using namespace keel;

void DeckStatusBar::SetStatus(StringRef msg, bool isError) noexcept {
    m_statusMsg.assign(msg);
    m_statusIsError = isError;
}

void DeckStatusBar::Render(
    guikit::Context& ui,
    const DeckSystemSnapshot& snap,
    bool showIdeSection,
    const DeckStatusBarCallbacks& cbs
) {
    using namespace guikit;
    char buf[96]{};
    usize runningProcs = 0u;
    for (usize i = 0u; i < snap.processes.size(); ++i) {
        if (!snap.processes[i].exited) ++runningProcs;
    }

    auto sb = StatusBar(ui, StatusBarOptions{.style = StatusBarStyle::Surface});
    sb.Segment(StatusItemOptions{.text = format_buf(buf, "cmdeck {}", snap.arch.as_ref()), .priority = 2});
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = (snap.boot_mounted && snap.data_mounted) ? "/boot /data" :
                (snap.data_mounted ? "/data" : (snap.boot_mounted ? "/boot" : "NO DISK")),
        .dotColor = (snap.boot_mounted && snap.data_mounted) ? Color::Hex(0x22C55E) : Color::Hex(0xF59E0B),
        .tooltip = showIdeSection ? "Hardware (Alt+6)" : "Hardware (Alt+5)",
    }).clicked) {
        if (cbs.onSelectHardwareTab) cbs.onSelectHardwareTab(0);
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Hardware);
    }
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = snap.net_endpoint.as_ref(),
        .dotColor = snap.net_up ? Color::Hex(0x22C55E) : Color::Hex(0xEF4444),
        .tooltip = "Settings (Alt+9)",
    }).clicked) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Settings);
    }
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = format_buf(buf, "Procs: {}", runningProcs),
        .tooltip = showIdeSection ? "Processes (Alt+5)" : "Processes (Alt+4)",
    }).clicked) {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Processes);
    }
    if (snap.cpu_temp_c >= 0) {
        sb.Separator();
        if (sb.Action(StatusItemOptions{
            .text = format_buf(buf, "CPU {} C", snap.cpu_temp_c),
            .tooltip = showIdeSection ? "Hardware (Alt+6)" : "Hardware (Alt+5)",
        }).clicked) {
            if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Hardware);
        }
    }
    sb.Spacer();
    sb.Segment(StatusItemOptions{
        .text = m_statusMsg.as_ref(),
        .color = m_statusIsError ? StateColor{.normal = Color::Hex(0xEF4444)} : StateColor{},
        .priority = -1,
    });
    sb.Separator();
    sb.Segment(StatusItemOptions{
        .text = showIdeSection ? "Alt+1..6 · Alt+Tab · Ctrl+Esc" : "Alt+1..5 · Alt+Tab · Ctrl+Esc",
        .priority = -2,
    });
}

} // namespace cmdeck::shell
