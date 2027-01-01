#include "cmdeck/shell/deck_workbench.hpp"

#include "guikit/app/main_window.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"

namespace cmdeck::shell {
using namespace keel;

namespace {
constexpr u64 kSnapshotIntervalMs = 250u;
} // namespace

DeckWorkbench::DeckWorkbench(IDeckSystemBackend& backend)
    : m_backend(backend)
    , m_scriptRunModal(backend)
    , m_commanderPage(backend)
    , m_inspectorPage(backend)
    , m_idePage(backend)
    , m_terminalPage(backend) {
    m_terminalPage.SetSaveUiConfigHook([this]() { SaveUiConfig(); });
}

DeckWorkbench::~DeckWorkbench() {
    m_inspectorPage.Workbench().FileSource().SetWakeCallback({});
    m_commanderPage.Workbench().InspectSource().SetWakeCallback({});
}

void DeckWorkbench::SetSection(DeckSection sec) {
    if (sec != DeckSection::RunningApp) {
        m_lastOsSection = sec;
    }
    m_section = sec;
    if (sec == DeckSection::Hardware && m_hardwarePage.Tab() == 4) {
        m_hardwarePage.RefreshDmesg(m_backend);
    }
    if (sec == DeckSection::Processes) {
        m_forceSnapshot = true;
    }
}

void DeckWorkbench::SetActiveUiApp(u64 appId, bool fullscreen) noexcept {
    m_activeUiAppId = appId;
    m_section = DeckSection::RunningApp;
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        if (m_runningApps[i].app_id == appId) {
            m_runningApps[i].fullscreen = fullscreen;
            break;
        }
    }
}

void DeckWorkbench::SetCommanderPanePath(usize paneIdx, StringRef path, StringRef selectEntry) {
    m_commanderPage.SetPanePath(m_backend, paneIdx, path, selectEntry);
}

void DeckWorkbench::SetCommanderQuickView(bool enabled) {
    m_commanderPage.SetQuickView(m_backend, enabled);
}

bool DeckWorkbench::OpenCommanderViewer(StringRef vfsPath) {
    const bool ok = m_commanderPage.OpenViewer(m_backend, vfsPath, [&](StringRef msg, bool err) {
        m_statusBar.SetStatus(msg, err);
    });
    if (ok) SetSection(DeckSection::Commander);
    return ok;
}

bool DeckWorkbench::OpenCommanderEditor(StringRef vfsPath, bool allowCreateNew) {
    const bool ok = m_commanderPage.OpenEditor(m_backend, vfsPath, allowCreateNew, [&](StringRef msg, bool err) {
        m_statusBar.SetStatus(msg, err);
    });
    if (ok) SetSection(DeckSection::Commander);
    return ok;
}

void DeckWorkbench::OpenCommanderInspector(StringRef vfsPath) {
    m_commanderPage.OpenInspector(vfsPath);
    SetSection(DeckSection::Commander);
}

void DeckWorkbench::OpenFileInInspector(StringRef vfsPath, bool splitCompare) {
    m_commanderPage.CloseSubView();
    m_inspectorPage.OpenFile(m_snap.data_mounted, vfsPath, splitCompare);
    SetSection(DeckSection::Inspector);
}

bool DeckWorkbench::OpenFileInIde(StringRef vfsPath, u32 line, u32 col) {
    if (!m_idePage.IsAvailable()) return false;
    m_commanderPage.CloseSubView();
    const bool ok = m_idePage.OpenFile(nullptr, m_snap.data_mounted, vfsPath, line, col);
    SetSection(DeckSection::Ide);
    return ok;
}

void DeckWorkbench::SyncRunningAppsList() {
    Array<u64> fullscreenIds;
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        if (m_runningApps[i].fullscreen) {
            fullscreenIds.push_back(m_runningApps[i].app_id);
        }
    }
    m_backend.listRunningUiApps(m_runningApps);
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        for (usize j = 0u; j < fullscreenIds.size(); ++j) {
            if (m_runningApps[i].app_id == fullscreenIds[j]) {
                m_runningApps[i].fullscreen = true;
                break;
            }
        }
    }
    if (m_section == DeckSection::RunningApp) {
        bool found = false;
        for (usize i = 0u; i < m_runningApps.size(); ++i) {
            if (m_runningApps[i].app_id == m_activeUiAppId) {
                found = true;
                break;
            }
        }
        if (!found) {
            ReturnFromRunningApp();
        }
    }
}

void DeckWorkbench::OpenUiAppSlot(u64 appId) {
    if (appId == 0u) return;
    SyncRunningAppsList();
    m_activeUiAppId = appId;
    m_section = DeckSection::RunningApp;
}

void DeckWorkbench::ReturnFromRunningApp() noexcept {
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        if (m_runningApps[i].app_id == m_activeUiAppId) {
            m_runningApps[i].fullscreen = false;
        }
    }
    m_section = (m_lastOsSection == DeckSection::RunningApp) ? DeckSection::Shortcuts : m_lastOsSection;
}

void DeckWorkbench::CycleRunningApp() {
    SyncRunningAppsList();
    if (m_runningApps.empty()) return;
    if (m_section != DeckSection::RunningApp) {
        OpenUiAppSlot(m_runningApps[0].app_id);
        return;
    }
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        if (m_runningApps[i].app_id == m_activeUiAppId) {
            if (i + 1u < m_runningApps.size()) {
                m_activeUiAppId = m_runningApps[i + 1u].app_id;
            } else {
                ReturnFromRunningApp();
            }
            return;
        }
    }
    OpenUiAppSlot(m_runningApps[0].app_id);
}

void DeckWorkbench::EnsureConfigsLoaded(guikit::MainWindow* win) {
    if (!m_snap.data_mounted) return;
    m_shortcutsPage.LoadIfNeeded(m_backend, m_snap.data_mounted);
    m_terminalPage.LoadHistoryIfNeeded(m_snap.data_mounted);

    if (!m_uiConfigLoaded) {
        m_uiConfigLoaded = true;
        String text;
        if (m_backend.readTextConfig(kUiCfgPath, text).is_ok()) {
            Array<SavedTermSessionSpec> savedSessions;
            StringRef rest = text.as_ref();
            while (!rest.empty()) {
                const usize nl = rest.find('\n');
                StringRef line = (nl == kInvalidIndex) ? rest : rest.substr(0u, nl);
                rest = (nl == kInvalidIndex) ? StringRef{} : rest.substr(nl + 1u);
                line = TrimWs(line);
                m_settingsPage.ApplyConfigLine(line, win);
                m_commanderPage.ApplyConfigLine(line);
                m_terminalPage.ApplyConfigLine(line, savedSessions);
            }
            m_commanderPage.RebuildAllPaneViews(m_backend);
            m_terminalPage.FinalizeLoadedConfig(savedSessions.as_ref(), true);
        } else {
            m_settingsPage.SyncFromWindow(win);
            m_terminalPage.SetUiConfigLoaded(true);
        }
    }
}

void DeckWorkbench::SaveUiConfig(guikit::MainWindow* win) {
    if (!m_snap.data_mounted) return;
    String cfg;
    m_settingsPage.AppendConfig(cfg);
    m_commanderPage.AppendConfig(cfg);
    m_terminalPage.AppendConfig(cfg);
    keel::discard(m_backend.writeTextConfig(kUiCfgPath, cfg.as_ref()));
    m_settingsPage.ApplyToWindow(win);
}

void DeckWorkbench::RunScriptAction(guikit::MainWindow* win, StringRef vfsPath) {
    if (m_scriptRunModal.IsAvailable()) {
        if (m_scriptRunModal.OpenAndRun(win, vfsPath, [&](StringRef s, bool err) {
            m_statusBar.SetStatus(s, err);
        })) {
            return;
        }
    }
    String msg;
    const bool ok = m_terminalPage.RunScriptInActiveSession(vfsPath, msg, TerminalPageCallbacks{
        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
        .onSaveUiConfig = [&]() { SaveUiConfig(); },
        .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
    });
    m_statusBar.SetStatus(msg.as_ref(), !ok);
    m_shortcutsPage.RecordExternalLaunch(vfsPath, msg.as_ref(), !ok);
    m_forceSnapshot = true;
}

bool DeckWorkbench::RunScriptInModal(StringRef vfsPath) {
    return m_scriptRunModal.OpenAndRun(nullptr, vfsPath, [&](StringRef s, bool err) {
        m_statusBar.SetStatus(s, err);
    });
}

void DeckWorkbench::LaunchShortcutAt(usize idx) {
    m_shortcutsPage.LaunchAt(idx, m_backend, ShortcutsPageCallbacks{
        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
        .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
        .onOpenFolderInCommander = [&](StringRef folderPath) {
            m_commanderPage.CloseSubView();
            m_commanderPage.SetPanePath(m_backend, m_commanderPage.ActivePaneIndex(), folderPath);
            SetSection(DeckSection::Commander);
        },
        .onOpenInInspector = [&](StringRef filePath) {
            OpenFileInInspector(filePath, false);
        },
        .onRunScript = [&](StringRef scriptPath) { RunScriptAction(nullptr, scriptPath); },
        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
    });
}

void DeckWorkbench::RefreshAll(guikit::MainWindow* win) {
    m_backend.pollAndSnapshot(m_snap);
    m_lastSnapshotMs = MonotonicMsSafe();
    m_forceSnapshot = false;
    SyncRunningAppsList();
    EnsureConfigsLoaded(win);
    m_commanderPage.ReloadDirtyPanes(m_backend, m_snap.data_mounted);
    m_settingsPage.OnSnapshotRefreshed(m_snap);
    if (m_section == DeckSection::Processes) {
        m_processesPage.OnSnapshotRefreshed(m_backend, m_snap);
    }
    if (m_section == DeckSection::Hardware) {
        m_hardwarePage.EnsureDmesgIfVisible(m_backend);
    }
}

bool DeckWorkbench::IsAnyModalOpen() const noexcept {
    return m_powerModal.IsOpen() ||
           m_scriptRunModal.IsOpen() ||
           m_shortcutsPage.IsModalOpen() ||
           m_commanderPage.IsAnyModalOpen() ||
           m_idePage.IsAnyModalOpen() ||
           m_terminalPage.IsAnyModalOpen() ||
           m_settingsPage.IsModalOpen();
}

void DeckWorkbench::HandleGlobalShortcuts(guikit::Context& ui) {
    const auto mods = ui.GetKeyModifiers();

    if (ui.IsKeyPressed(guikit::Key::Escape) && mods.ctrl) {
        if (m_section == DeckSection::RunningApp) {
            ReturnFromRunningApp();
            return;
        }
    }
    if (ui.IsKeyPressed(guikit::Key::Tab) && mods.alt) {
        CycleRunningApp();
        return;
    }
    if (m_section == DeckSection::RunningApp && ui.IsKeyPressed(guikit::Key::F11)) {
        for (usize i = 0u; i < m_runningApps.size(); ++i) {
            if (m_runningApps[i].app_id == m_activeUiAppId) {
                m_runningApps[i].fullscreen = !m_runningApps[i].fullscreen;
                break;
            }
        }
        return;
    }
    if (IsAnyModalOpen()) return;

    const bool hasIde = m_idePage.IsAvailable();
    if (mods.alt && !mods.ctrl && !mods.shift) {
        if (ui.IsKeyPressed(guikit::Key::Digit1)) { SetSection(DeckSection::Shortcuts); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit2)) { SetSection(DeckSection::Commander); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit3)) { SetSection(DeckSection::Inspector); return; }
        if (hasIde) {
            if (ui.IsKeyPressed(guikit::Key::Digit4)) { SetSection(DeckSection::Ide); return; }
            if (ui.IsKeyPressed(guikit::Key::Digit5)) { SetSection(DeckSection::Terminal); return; }
            if (ui.IsKeyPressed(guikit::Key::Digit6)) { SetSection(DeckSection::Processes); return; }
            if (ui.IsKeyPressed(guikit::Key::Digit7)) { SetSection(DeckSection::Hardware); return; }
        } else {
            if (ui.IsKeyPressed(guikit::Key::Digit4)) { SetSection(DeckSection::Terminal); return; }
            if (ui.IsKeyPressed(guikit::Key::Digit5)) { SetSection(DeckSection::Processes); return; }
            if (ui.IsKeyPressed(guikit::Key::Digit6)) { SetSection(DeckSection::Hardware); return; }
        }
        if (ui.IsKeyPressed(guikit::Key::Digit9)) { SetSection(DeckSection::Settings); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit0)) { m_powerModal.SetOpen(true); return; }
    }

    if (!mods.Any() && ui.IsKeyPressed(guikit::Key::F10)) {
        m_powerModal.SetOpen(true);
    }
}

void DeckWorkbench::Render(guikit::Context& ui, guikit::MainWindow* win) {
    using namespace guikit;
    if (win != m_boundWakeWindow) {
        m_boundWakeWindow = win;
        if (win != nullptr) {
            m_inspectorPage.Workbench().FileSource().SetWakeCallback([win]() { win->WakeUp(); });
            m_commanderPage.Workbench().InspectSource().SetWakeCallback([win]() { win->WakeUp(); });
        } else {
            m_inspectorPage.Workbench().FileSource().SetWakeCallback({});
            m_commanderPage.Workbench().InspectSource().SetWakeCallback({});
        }
    }
    const u64 nowMs = MonotonicMsSafe();
    if (m_forceSnapshot || (nowMs - m_lastSnapshotMs) >= kSnapshotIntervalMs) {
        RefreshAll(win);
    } else if (m_section == DeckSection::Processes) {
        m_processesPage.PollIfActive(m_backend, m_snap, nowMs);
    }

    const TerminalPageCallbacks termCbs{
        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
        .onSaveUiConfig = [&]() { SaveUiConfig(); },
        .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
        .onOpenFileLocation = [&](StringRef vfsPath, usize ln, usize col) {
            if (OpenCommanderEditor(vfsPath, false)) {
                m_commanderPage.NavigateEditorTo(ln, col);
            }
        },
        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
    };

    m_terminalPage.PollAsyncSessions(ui, m_snap.data_mounted, termCbs);
    HandleGlobalShortcuts(ui);

    auto renderPower = [&]() {
        m_powerModal.Render(ui, m_backend, win, [&](StringRef s, bool err) {
            m_statusBar.SetStatus(s, err);
        });
    };

    if (m_section == DeckSection::RunningApp) {
        for (usize i = 0u; i < m_runningApps.size(); ++i) {
            if (m_runningApps[i].app_id == m_activeUiAppId && m_runningApps[i].fullscreen) {
                auto fsRoot = Column(ui, ColumnOptions{
                    .gap = 6.0f,
                    .padding = Padding::All(8.0f),
                    .width = SizeMode::Stretch,
                    .height = SizeMode::Stretch,
                });
                m_runningAppPage.Render(
                    ui,
                    m_backend,
                    m_activeUiAppId,
                    m_runningApps,
                    [&]() { ReturnFromRunningApp(); },
                    [&]() { SyncRunningAppsList(); }
                );
                renderPower();
                return;
            }
        }
    }

    usize activeProcCount = 0u;
    for (usize i = 0u; i < m_snap.processes.size(); ++i) {
        if (!m_snap.processes[i].exited) ++activeProcCount;
    }

    const bool showIde = m_idePage.IsAvailable();
    const CommanderPageCallbacks cmdCbs{
        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
        .onSaveUiConfig = [&]() { SaveUiConfig(); },
        .onPinShortcut = [&](const DeckShortcut& sc) {
            m_shortcutsPage.PinShortcut(m_backend, m_snap.data_mounted, sc, [&](StringRef s, bool err) {
                m_statusBar.SetStatus(s, err);
            });
        },
        .onRunScript = [&, win](StringRef scriptPath) { RunScriptAction(win, scriptPath); },
        .onOpenInInspector = [&](StringRef vfsPath, bool splitCompare) {
            OpenFileInInspector(vfsPath, splitCompare);
        },
        .onOpenInIde = showIde
            ? keel::Function<void(StringRef, usize, usize)>([&, win](StringRef vfsPath, usize line1, usize col1) {
                m_commanderPage.CloseSubView();
                keel::discard(m_idePage.OpenFile(
                    win,
                    m_snap.data_mounted,
                    vfsPath,
                    keel::as<u32>(line1),
                    keel::as<u32>(col1 > 0u ? col1 : 1u)
                ));
                SetSection(DeckSection::Ide);
            })
            : keel::Function<void(StringRef, usize, usize)>{},
        .onRecordLaunch = [&](StringRef title, StringRef out, bool err) {
            m_shortcutsPage.RecordExternalLaunch(title, out, err);
        },
        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
    };

    auto root = Column(ui, ColumnOptions{.gap = 0.0f, .padding = Padding::All(0.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    {
        auto mid = Row(ui, RowOptions{.gap = 0.0f, .padding = Padding::All(0.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
        m_navRail.Render(
            ui,
            m_section,
            showIde,
            m_activeUiAppId,
            m_runningApps.as_ref(),
            activeProcCount,
            NavRailCallbacks{
                .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
                .onOpenUiApp = [&](u64 appId) { OpenUiAppSlot(appId); },
                .onOpenPowerModal = [&]() { m_powerModal.SetOpen(true); },
            }
        );

        {
            const bool isFlushSection =
                (m_section == DeckSection::Commander ||
                 m_section == DeckSection::Inspector ||
                 m_section == DeckSection::Terminal ||
                 m_section == DeckSection::Ide);
            const f32 pad = isFlushSection ? 0.0f : 14.0f;
            const f32 gap = isFlushSection ? 0.0f : 10.0f;
            auto body = Column(ui, ColumnOptions{
                .gap = gap,
                .padding = Padding::All(pad),
                .width = SizeMode::Stretch,
                .height = SizeMode::Stretch,
            });
            switch (m_section) {
                case DeckSection::Shortcuts:
                    m_shortcutsPage.Render(ui, m_backend, m_snap.data_mounted, ShortcutsPageCallbacks{
                        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
                        .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
                        .onOpenFolderInCommander = [&](StringRef folderPath) {
                            m_commanderPage.CloseSubView();
                            m_commanderPage.SetPanePath(m_backend, m_commanderPage.ActivePaneIndex(), folderPath);
                            SetSection(DeckSection::Commander);
                        },
                        .onOpenInInspector = [&](StringRef filePath) {
                            OpenFileInInspector(filePath, false);
                        },
                        .onRunScript = [&, win](StringRef scriptPath) { RunScriptAction(win, scriptPath); },
                        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
                    });
                    break;
                case DeckSection::Commander: {
                    const bool extModal = m_powerModal.IsOpen() || m_scriptRunModal.IsOpen() ||
                                          m_shortcutsPage.IsModalOpen() ||
                                          m_terminalPage.IsAnyModalOpen() || m_settingsPage.IsModalOpen();
                    m_commanderPage.Render(ui, m_backend, extModal, cmdCbs);
                    break;
                }
                case DeckSection::Inspector:
                    m_inspectorPage.Render(ui, m_snap.data_mounted);
                    break;
                case DeckSection::Ide:
                    m_idePage.Render(ui, win, m_snap.data_mounted);
                    break;
                case DeckSection::Terminal:
                    m_terminalPage.Render(ui, m_snap, m_snap.data_mounted, termCbs);
                    break;
                case DeckSection::Processes:
                    m_processesPage.Render(
                        ui,
                        m_backend,
                        m_snap,
                        [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
                        [&]() { m_forceSnapshot = true; }
                    );
                    break;
                case DeckSection::Hardware:
                    m_hardwarePage.Render(
                        ui,
                        m_backend,
                        m_snap,
                        [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
                        [&]() { m_forceSnapshot = true; }
                    );
                    break;
                case DeckSection::Settings:
                    m_settingsPage.Render(
                        ui,
                        m_backend,
                        m_snap,
                        win,
                        [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
                        [&](guikit::MainWindow* w) { SaveUiConfig(w); },
                        [&]() { m_forceSnapshot = true; }
                    );
                    break;
                case DeckSection::RunningApp:
                    m_runningAppPage.Render(
                        ui,
                        m_backend,
                        m_activeUiAppId,
                        m_runningApps,
                        [&]() { ReturnFromRunningApp(); },
                        [&]() { SyncRunningAppsList(); }
                    );
                    break;
            }
        }
    }

    m_commanderPage.RenderEditorModal(ui, m_backend, m_scriptRunModal.IsOpen() || m_powerModal.IsOpen(), cmdCbs);
    m_scriptRunModal.Render(ui, win, ScriptRunModalCallbacks{
        .onStatus = [&](StringRef s, bool err) { m_statusBar.SetStatus(s, err); },
        .onOpenFileLocation = [&](StringRef vfsPath, usize ln, usize col) {
            if (OpenCommanderEditor(vfsPath, false)) {
                m_commanderPage.NavigateEditorTo(ln, col);
            }
        },
        .onOpenInIde = showIde
            ? keel::Function<void(StringRef, usize, usize)>([&, win](StringRef vfsPath, usize ln, usize col) {
                m_commanderPage.CloseSubView();
                keel::discard(m_idePage.OpenFile(
                    win,
                    m_snap.data_mounted,
                    vfsPath,
                    keel::as<u32>(ln > 0u ? ln : 1u),
                    keel::as<u32>(col > 0u ? col : 1u)
                ));
                SetSection(DeckSection::Ide);
            })
            : keel::Function<void(StringRef, usize, usize)>{},
        .onRecordLaunch = [&](StringRef title, StringRef out, bool err) {
            m_shortcutsPage.RecordExternalLaunch(title, out, err);
        },
        .onForceSnapshot = [&]() { m_forceSnapshot = true; },
    });
    m_statusBar.Render(ui, m_snap, showIde, DeckStatusBarCallbacks{
        .onSelectSection = [&](DeckSection sec) { SetSection(sec); },
        .onSelectHardwareTab = [&](i32 tab) { SetHardwareTab(tab); },
    });
    renderPower();
}

} // namespace cmdeck::shell
