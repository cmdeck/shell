#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/shell_utils.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "cmdeck/shell/views/chrome/deck_status_bar.hpp"
#include "cmdeck/shell/views/chrome/nav_rail.hpp"
#include "cmdeck/shell/views/modals/power_modal.hpp"
#include "cmdeck/shell/views/modals/script_run_modal.hpp"
#include "cmdeck/shell/views/pages/commander_page.hpp"
#include "cmdeck/shell/views/pages/hardware_page.hpp"
#include "cmdeck/shell/views/pages/ide_page.hpp"
#include "cmdeck/shell/views/pages/inspector_page.hpp"
#include "cmdeck/shell/views/pages/processes_page.hpp"
#include "cmdeck/shell/views/pages/running_app_page.hpp"
#include "cmdeck/shell/views/pages/settings_page.hpp"
#include "cmdeck/shell/views/pages/shortcuts_page.hpp"
#include "cmdeck/shell/views/pages/terminal_page.hpp"
#include "guikit/context.hpp"
#include "guikit/surfaces/dock_area.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/ref.h"
#include "keel/string.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

class DeckWorkbench {
public:
    explicit DeckWorkbench(IDeckSystemBackend& backend);
    ~DeckWorkbench();

    void Render(guikit::Context& ui, guikit::MainWindow* win);

    // State & automation facade (used by host preview screenshot dumper, remote server, and unit tests).
    void RefreshAll(guikit::MainWindow* win = nullptr);
    void SetSection(DeckSection sec);
    [[nodiscard]] DeckSection Section() const noexcept { return m_section; }
    void SetActiveUiApp(keel::u64 appId, bool fullscreen = false) noexcept;
    void SetPowerModalOpen(bool open) noexcept { m_powerModal.SetOpen(open); }

    void SetCommanderPanePath(keel::usize paneIdx, keel::StringRef path, keel::StringRef selectEntry = {});
    void SetCommanderQuickView(bool enabled);
    [[nodiscard]] bool OpenCommanderViewer(keel::StringRef vfsPath);
    [[nodiscard]] bool OpenCommanderEditor(keel::StringRef vfsPath, bool allowCreateNew = false);
    void OpenCommanderInspector(keel::StringRef vfsPath);
    void OpenFileInInspector(keel::StringRef vfsPath, bool splitCompare = false);
    [[nodiscard]] InspectorPage& Inspector() noexcept { return m_inspectorPage; }
    [[nodiscard]] const InspectorPage& Inspector() const noexcept { return m_inspectorPage; }
    [[nodiscard]] bool OpenFileInIde(keel::StringRef vfsPath, keel::u32 line = 0u, keel::u32 col = 1u);
    [[nodiscard]] bool IsIdeAvailable() const noexcept { return m_idePage.IsAvailable(); }
    [[nodiscard]] bool RunScriptInModal(keel::StringRef vfsPath);
    [[nodiscard]] ScriptRunModal& ScriptRunnerModal() noexcept { return m_scriptRunModal; }
    [[nodiscard]] const ScriptRunModal& ScriptRunnerModal() const noexcept { return m_scriptRunModal; }
    void CloseCommanderSubView() noexcept { m_commanderPage.CloseSubView(); }
    [[nodiscard]] CommanderMode ActiveCommanderMode() const noexcept { return m_commanderPage.ActiveMode(); }

    void SetProcessesTab(keel::i32 tabIdx) noexcept { m_processesPage.SetTab(tabIdx); }
    void SetSelectedPid(keel::u64 pid) { m_processesPage.SetSelectedPid(m_backend, pid); }
    void SetHardwareTab(keel::i32 tabIdx) { m_hardwarePage.SetTab(m_backend, tabIdx); }

    keel::u64 CreateTerminalSession(keel::StringRef initialCwd = "/data") { return m_terminalPage.CreateSession(initialCwd); }
    void CloseTerminalSession(keel::usize idx) { m_terminalPage.CloseSession(idx); }
    void SetActiveTerminalSession(keel::usize idx) { m_terminalPage.SetActiveSession(idx); }
    [[nodiscard]] keel::usize TerminalSessionCount() const noexcept { return m_terminalPage.SessionCount(); }
    [[nodiscard]] keel::usize ActiveTerminalSession() const noexcept { return m_terminalPage.ActiveSession(); }
    [[nodiscard]] keel::u32 TerminalSessionOrdinal(keel::usize idx) const noexcept { return m_terminalPage.SessionOrdinal(idx); }
    [[nodiscard]] keel::StringRef TerminalSessionCwd(keel::usize idx) const noexcept { return m_terminalPage.SessionCwd(idx); }
    [[nodiscard]] keel::StringRef TerminalSessionTitle(keel::usize idx) const noexcept { return m_terminalPage.SessionTitle(idx); }
    [[nodiscard]] keel::StringRef TerminalSessionCustomTitle(keel::usize idx) const noexcept { return m_terminalPage.SessionCustomTitle(idx); }
    void SetTerminalSessionTitle(keel::usize idx, keel::StringRef customTitle) { m_terminalPage.SetSessionTitle(idx, customTitle); }
    [[nodiscard]] keel::ArrayRef<keel::String> TerminalReplHistory() const noexcept { return m_terminalPage.ReplHistory(); }
    [[nodiscard]] guikit::DockLayout& TerminalDockLayout() noexcept { return m_terminalPage.DockLayout(); }
    void SubmitTerminalLine(keel::StringRef line) { m_terminalPage.SubmitLine(line); }
    void AppendTerminalInfo(keel::StringRef text) { m_terminalPage.AppendInfo(text); }

    void LaunchShortcutAt(keel::usize idx);
    [[nodiscard]] DeckPowerAction PendingPowerAction() const noexcept { return m_powerModal.PendingAction(); }
    void ClearPendingPowerAction() noexcept { m_powerModal.ClearPendingAction(); }

private:
    void EnsureConfigsLoaded(guikit::MainWindow* win);
    void SaveUiConfig(guikit::MainWindow* win = nullptr);
    void SyncRunningAppsList();
    void OpenUiAppSlot(keel::u64 appId);
    void ReturnFromRunningApp() noexcept;
    void CycleRunningApp();
    [[nodiscard]] bool IsAnyModalOpen() const noexcept;
    void HandleGlobalShortcuts(guikit::Context& ui);
    void RunScriptAction(guikit::MainWindow* win, keel::StringRef vfsPath);

    IDeckSystemBackend& m_backend;
    DeckSystemSnapshot m_snap{};
    keel::u64 m_lastSnapshotMs = 0u;
    bool m_forceSnapshot = true;
    bool m_uiConfigLoaded = false;

    DeckSection m_section = DeckSection::Shortcuts;
    DeckSection m_lastOsSection = DeckSection::Shortcuts;
    keel::u64 m_activeUiAppId = 0u;
    keel::Array<DeckRunningUiAppInfo> m_runningApps{};

    NavRail m_navRail{};
    DeckStatusBar m_statusBar{};
    PowerModal m_powerModal{};
    ScriptRunModal m_scriptRunModal;

    ShortcutsPage m_shortcutsPage{};
    CommanderPage m_commanderPage;
    InspectorPage m_inspectorPage;
    IdePage m_idePage;
    TerminalPage m_terminalPage;
    ProcessesPage m_processesPage{};
    HardwarePage m_hardwarePage{};
    SettingsPage m_settingsPage{};
    RunningAppPage m_runningAppPage{};
    guikit::MainWindow* m_boundWakeWindow = nullptr;
};

} // namespace cmdeck::shell
