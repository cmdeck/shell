#include "cmdeck/shell/views/pages/processes_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/actions/tab_bar.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/spacer.hpp"
#include "guikit/layout/split_view.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/format.h"

namespace cmdeck::shell {
using namespace keel;

void ProcessesPage::SetSelectedPid(IDeckSystemBackend& backend, u64 pid) {
    m_selectedPid = pid;
    RefreshSelectedProcessOutput(backend);
}

void ProcessesPage::RefreshSelectedProcessOutput(IDeckSystemBackend& backend) {
    if (m_selectedPid == 0u) {
        m_selectedProcOut.clear();
        return;
    }
    String so;
    String se;
    backend.readProcessOutput(m_selectedPid, so, se);
    m_selectedProcOut.clear();
    if (!so.empty()) {
        m_selectedProcOut.append(so.as_ref());
    }
    if (!se.empty()) {
        if (!m_selectedProcOut.empty() && m_selectedProcOut.back() != '\n') {
            m_selectedProcOut.push_back('\n');
        }
        m_selectedProcOut.append("[stderr]\n");
        m_selectedProcOut.append(se.as_ref());
    }
    if (m_selectedProcOut.empty()) {
        m_selectedProcOut.assign("(no output captured yet)");
    }
}

void ProcessesPage::PollIfActive(IDeckSystemBackend& backend, const DeckSystemSnapshot& snap, u64 nowMs) {
    keel::discard(snap);
    if ((nowMs - m_lastProcOutPollMs) >= 150u) {
        m_lastProcOutPollMs = nowMs;
        RefreshSelectedProcessOutput(backend);
    }
}

void ProcessesPage::OnSnapshotRefreshed(IDeckSystemBackend& backend, const DeckSystemSnapshot& snap) {
    if (m_selectedPid == 0u && !snap.processes.empty()) {
        m_selectedPid = snap.processes[0].pid;
        m_procTableState.selectedRow = 0;
    }
    RefreshSelectedProcessOutput(backend);
}

void ProcessesPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    const DeckSystemSnapshot& snap,
    FunctionRef<void(StringRef msg, bool isError)> onStatus,
    FunctionRef<void()> onForceSnapshot
) {
    using namespace guikit;
    char buf[128]{};
    usize runningCount = 0u;
    for (usize i = 0u; i < snap.processes.size(); ++i) {
        if (!snap.processes[i].exited) ++runningCount;
    }

    Heading(ui, HeadingOptions{.label = "Processes", .level = HeadingLevel::H2});

    {
        auto row = Row(ui, RowOptions{.gap = 10.0f, .height = AxisSize::Fit()});
        {
            auto c1 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Physical Memory", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            char b1[40]{}, b2[40]{};
            Text(ui, format_buf(buf, "{} / {}", FormatBytesShort(snap.used_ram_bytes, b1, sizeof(b1)),
                                FormatBytesShort(snap.total_ram_bytes, b2, sizeof(b2))),
                 TextOptions{.role = TextRole::TitleSmall});
            const f64 ratio = (snap.total_ram_bytes > 0u)
                ? (as<f64>(snap.used_ram_bytes) / as<f64>(snap.total_ram_bytes))
                : 0.0;
            ProgressBar(ui, ratio * 100.0, 0.0, 100.0, ProgressBarOptions{.multiZoneColor = true, .size = UiSize::Sm});
        }
        {
            auto c2 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Ring-3 Processes", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, format_buf(buf, "{} running / {} tracked", runningCount, snap.processes.size()),
                 TextOptions{.role = TextRole::TitleSmall});
            if (Button(ui, ButtonOptions{.text = "Clear Finished", .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
                backend.clearFinishedProcesses();
                if (onForceSnapshot) onForceSnapshot();
            }
        }
        {
            auto c3 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "SMP Scheduler", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, format_buf(buf, "{} CPUs · {} threads", snap.online_cpus, snap.active_threads),
                 TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "Context switches: {}", snap.context_switches),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
    }

    auto split = SplitView(ui, m_processesSplit, SplitViewOptions{
        .orientation = Orientation::Vertical,
        .defaultRatio = 0.58f,
        .width = SizeMode::Stretch,
        .height = SizeMode::Stretch,
    });
    {
        auto top = split.First();
        auto col = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
        if (auto bar = TabBar(ui, m_processesTab, TabBarOptions{.style = TabBarStyle::Underline})) {
            if (auto tab = bar.Tab("User Processes")) {
                auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
                {
                    auto actRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                    Text(ui, "Isolated Ring-3 *.app processes and managed tasks", TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
                    Spacer(ui);
                    if (Button(ui, ButtonOptions{.text = "Kill Selected", .icon = Icon::Stop(), .disabled = (m_selectedPid == 0u), .size = UiSize::Sm, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
                        String msg;
                        const bool ok = backend.killProcess(m_selectedPid, msg);
                        if (onStatus) onStatus(msg.as_ref(), !ok);
                        if (onForceSnapshot) onForceSnapshot();
                    }
                }
                static constexpr TableColumn kProcCols[6] = {
                    TableColumn{.title = "PID", .width = 68.0f, .minWidth = 56.0f, .align = Alignment::End},
                    TableColumn{.title = "Name", .flex = 2.4f, .minWidth = 140.0f},
                    TableColumn{.title = "State", .width = 104.0f, .minWidth = 80.0f, .align = Alignment::Center},
                    TableColumn{.title = "Elapsed", .width = 92.0f, .minWidth = 72.0f, .align = Alignment::End},
                    TableColumn{.title = "Mem", .width = 92.0f, .minWidth = 72.0f, .align = Alignment::End},
                    TableColumn{.title = "CWD", .flex = 1.6f, .minWidth = 100.0f},
                };
                auto tbl = Table(ui, m_procTableState, ArrayRef<TableColumn>(kProcCols, 6u), TableOptions{
                    .totalRows = snap.processes.size(),
                    .emptyText = "No user processes spawned yet. Launch an app from Shortcuts or Commander.",
                    .size = UiSize::Sm,
                    .height = SizeMode::Stretch,
                });
                if (tbl.SelectionChanged() && tbl.SelectedRow() >= 0 && as<usize>(tbl.SelectedRow()) < snap.processes.size()) {
                    m_selectedPid = snap.processes[as<usize>(tbl.SelectedRow())].pid;
                    RefreshSelectedProcessOutput(backend);
                }
                while (auto r = tbl.NextRow()) {
                    const auto& pr = snap.processes[r.Index()];
                    char bPid[24]{}, bSt[32]{}, bEl[32]{}, bMem[32]{};
                    tbl.TextCell(format_buf(bPid, "{}", pr.pid));
                    tbl.TextCell(pr.name.as_ref());
                    tbl.TextCell(pr.exited ? format_buf(bSt, "Exit {}", pr.exit_code)
                                           : (pr.kill_requested ? StringRef("Stopping") : StringRef("Running")));
                    tbl.TextCell(format_buf(bEl, "{} ms", pr.elapsed_ms));
                    tbl.TextCell(FormatBytesShort(as<u64>(pr.mapped_pages) * 4096ULL, bMem, sizeof(bMem)));
                    tbl.TextCell(pr.cwd.as_ref());
                }
            }
            if (auto tab = bar.Tab("Kernel Threads")) {
                auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
                static constexpr TableColumn kThrCols[6] = {
                    TableColumn{.title = "TID", .width = 64.0f, .minWidth = 52.0f, .align = Alignment::End},
                    TableColumn{.title = "Name", .flex = 2.0f, .minWidth = 120.0f},
                    TableColumn{.title = "State", .width = 96.0f, .minWidth = 76.0f, .align = Alignment::Center},
                    TableColumn{.title = "Priority", .width = 92.0f, .minWidth = 76.0f, .align = Alignment::Center},
                    TableColumn{.title = "Stack", .width = 92.0f, .minWidth = 72.0f, .align = Alignment::End},
                    TableColumn{.title = "Bound PID", .width = 92.0f, .minWidth = 72.0f, .align = Alignment::End},
                };
                auto tbl = Table(ui, m_threadTableState, ArrayRef<TableColumn>(kThrCols, 6u), TableOptions{
                    .totalRows = snap.threads.size(),
                    .emptyText = "No thread snapshot available.",
                    .size = UiSize::Sm,
                    .height = SizeMode::Stretch,
                });
                while (auto r = tbl.NextRow()) {
                    const auto& t = snap.threads[r.Index()];
                    char bTid[24]{}, bStk[32]{}, bPid[24]{};
                    tbl.TextCell(format_buf(bTid, "{}", t.tid));
                    tbl.TextCell(t.name.as_ref());
                    tbl.TextCell(t.state.as_ref());
                    tbl.TextCell(t.priority.as_ref());
                    tbl.TextCell(FormatBytesShort(as<u64>(t.stack_pages) * 4096ULL, bStk, sizeof(bStk)));
                    tbl.TextCell(t.user_pid > 0u ? format_buf(bPid, "{}", t.user_pid) : StringRef("-"));
                }
            }
        }
    }
    {
        auto bot = split.Second();
        auto outCard = Card(ui, CardOptions{
            .gap = 6.0f,
            .padding = Padding::All(10.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
            .surface = SurfaceRole::Sunken,
        });
        Text(ui, "Process Output (stdout / stderr)", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
        char pHdr[64]{};
        Text(ui, (m_selectedPid > 0u) ? format_buf(pHdr, "PID {}", m_selectedPid) : StringRef("No process selected"),
             TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Info});
        TextArea(ui, StringRef(m_selectedProcOut.as_ref()), TextAreaOptions{.readOnly = true, .wordWrap = true, .height = SizeMode::Stretch});
    }
}

} // namespace cmdeck::shell
