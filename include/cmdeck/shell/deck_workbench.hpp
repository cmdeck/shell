#pragma once

#include "cmdeck/abi/prelude.h"
#include "guikit/context.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/plot/figures_explorer.hpp"
#include "guikit/plot/figures_gallery.hpp"
#include "guikit/plot/i_figure_host.hpp"
#include "guikit/plot/in_memory_figure_host.hpp"
#include "guikit/surfaces/dock_area.hpp"
#include "guikit/views/console.hpp"
#include "guikit/views/table.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/static_array.h"
#include "keel/string.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

enum class DeckSection : u8 {
    Shortcuts = 0u,
    Commander = 1u,
    Terminal = 2u,
    Processes = 3u,
    Hardware = 4u,
    Settings = 5u,
    RunningApp = 6u,
};

enum class CommanderMode : u8 {
    Panels = 0u,
    Viewer = 1u,
    Editor = 2u,
};

enum class CommanderSortKey : u8 {
    Name = 0u,
    DateModified = 1u,
    Type = 2u,
    Size = 3u,
};

enum class WorkspaceSortKey : u8 {
    Name = 0u,
    Type = 1u,
    Size = 2u,
    Bytes = 3u,
};

struct DeckWorkspaceVar {
    FixedString<96> name{};
    FixedString<64> type_text{};
    FixedString<48> dims_text{};
    u64 elem_count = 0u;
    u64 byte_size = 0u;
    bool is_plottable_1d = false;
    bool is_plottable_2d = false;
    String preview{};
    String full_value{};
};

struct DeckRunResult {
    u64 pid = 0u;
    i32 exit_code = -1;
    String stdout_text{};
    String stderr_text{};
};

enum class DeckShortcutKind : u8 {
    App = 0u,
    Script = 1u,
    Driver = 2u,
    Folder = 3u,
};

enum class DeckPowerAction : u8 {
    None = 0u,
    RebootSelf = 1u,
    RebootHost = 2u,
    PowerOff = 3u,
    ExitPreview = 4u,
};

struct DeckShortcut {
    DeckShortcutKind kind = DeckShortcutKind::App;
    FixedString<64> title{};
    FixedString<160> target{};
    FixedString<128> args{};
    FixedString<128> cwd{};
};

struct DeckDirEntry {
    FixedString<128> name{};
    u64 size = 0u;
    i64 mtime_ns = 0;
    bool is_dir = false;
};

struct DeckDiskInfo {
    FixedString<32> name{};
    u64 block_count = 0u;
    u32 block_size = 0u;
    bool removable = false;
    bool write_protected = true;
    bool mounted_data = false;
    bool mounted_boot = false;
};

struct DeckDriverInfo {
    FixedString<48> name{};
    FixedString<128> path{};
    usize mapped_pages = 0u;
    u32 ref_count = 0u;
};

struct DeckUsbInfo {
    u8 bus_id = 0u;
    u8 slot_id = 0u;
    u8 root_port = 0u;
    u8 speed = 0u;
    u16 vendor_id = 0u;
    u16 product_id = 0u;
    u8 dev_class = 0u;
    FixedString<48> manufacturer{};
    FixedString<48> product{};
};

struct DeckPcieInfo {
    u8 bus = 0u;
    u8 device = 0u;
    u8 function = 0u;
    u16 vendor_id = 0u;
    u16 device_id = 0u;
    u8 class_code = 0u;
    u8 subclass = 0u;
    u8 prog_if = 0u;
};

struct DeckProcInfo {
    u64 pid = 0u;
    FixedString<64> name{};
    FixedString<128> cwd{};
    bool exited = false;
    bool kill_requested = false;
    i32 exit_code = -1;
    u64 elapsed_ms = 0u;
    usize mapped_pages = 0u;
    usize stdout_bytes = 0u;
    usize stderr_bytes = 0u;
};

struct DeckThreadInfo {
    u64 tid = 0u;
    FixedString<32> name{};
    FixedString<16> state{};
    FixedString<16> priority{};
    bool is_idle = false;
    u64 affinity_mask = 0u;
    usize stack_pages = 0u;
    u64 user_pid = 0u;
};

struct DeckRunningUiAppInfo {
    u64 app_id = 0u;
    u64 pid = 0u;
    FixedString<64> title{};
    FixedString<8> monogram{};
    FixedString<160> source_path{};
    bool fullscreen = false;
};

struct DeckSystemSnapshot {
    FixedString<32> arch{"x86_64"};
    FixedString<48> gpu_name{"SwCanvas"};
    FixedString<48> audio_name{"none"};
    FixedString<32> nic_name{"none"};
    FixedString<32> ip_addr{"0.0.0.0"};
    FixedString<32> mac_addr{"00:00:00:00:00:00"};
    FixedString<64> net_endpoint{"offline"};
    bool net_up = false;
    bool boot_mounted = false;
    bool data_mounted = false;
    u64 boot_total_bytes = 0u;
    u64 boot_free_bytes = 0u;
    u64 data_total_bytes = 0u;
    u64 data_free_bytes = 0u;
    u32 fb_width = 1280u;
    u32 fb_height = 800u;
    u32 online_cpus = 1u;
    u32 active_threads = 0u;
    u32 ready_threads = 0u;
    u64 context_switches = 0u;
    i32 cpu_temp_c = -1;
    i32 battery_pct = -1;
    bool ac_online = true;
    u64 uptime_ms = 0u;
    u64 total_ram_bytes = 0u;
    u64 used_ram_bytes = 0u;
    u64 usb_irqs = 0u;
    bool bootnext_supported = false;
    bool has_boot_current = false;
    u16 boot_current = 0u;
    bool has_boot_next = false;
    u16 boot_next = 0u;
    u64 bootnext_efi_status = 0u;
    bool ota_efi_present = false;
    u64 ota_efi_bytes = 0u;
    bool ota_bak_present = false;
    u64 ota_bak_bytes = 0u;
    bool m_available = false;

    Array<DeckDiskInfo> disks{};
    Array<DeckDriverInfo> drivers{};
    Array<DeckUsbInfo> usb_devices{};
    Array<DeckPcieInfo> pcie_devices{};
    Array<DeckProcInfo> processes{};
    Array<DeckThreadInfo> threads{};
};

class IDeckSystemBackend {
public:
    virtual ~IDeckSystemBackend() noexcept = default;

    // --- VFS / Storage ---
    [[nodiscard]] virtual Error listDir(StringRef vfsPath, Array<DeckDirEntry>& out) = 0;
    [[nodiscard]] virtual Error readTextPreview(StringRef vfsPath, usize maxBytes, String& out) = 0;
    [[nodiscard]] virtual Error readEditableText(StringRef vfsPath, usize maxBytes, String& out, bool& outIsBinary) = 0;
    [[nodiscard]] virtual Error readTextConfig(StringRef vfsPath, String& out) = 0;
    [[nodiscard]] virtual Error writeTextConfig(StringRef vfsPath, StringRef content) = 0;
    [[nodiscard]] virtual Error makeDir(StringRef vfsPath) = 0;
    [[nodiscard]] virtual Error removePath(StringRef vfsPath) = 0;
    [[nodiscard]] virtual Error renamePath(StringRef oldPath, StringRef newPath) = 0;
    [[nodiscard]] virtual Error copyFile(StringRef srcPath, StringRef dstPath) = 0;

    // --- Execution / M Runtime ---
    [[nodiscard]] virtual bool launchApp(StringRef vfsPath, StringRef args, StringRef cwd, String& outMsg) = 0;
    [[nodiscard]] virtual bool runMScript(StringRef vfsPath, String& outMsg, u64 sessionId = 1u) = 0;
    [[nodiscard]] virtual bool loadDriver(StringRef vfsPath, String& outMsg) = 0;
    [[nodiscard]] virtual bool evalMRepl(StringRef line, String& outText, bool& outIsError, bool& outClearedScreen) = 0;
    [[nodiscard]] virtual bool isMReplIncomplete(StringRef code) const noexcept {
        keel::discard(code);
        return false;
    }
    virtual void resetMRepl() = 0;
    [[nodiscard]] virtual bool isMRuntimeAvailable() const noexcept = 0;

    // --- Multi-Session M Terminal, Workspace & Figures ---
    [[nodiscard]] virtual u64 createMSession(StringRef initialCwd = "/data") {
        keel::discard(initialCwd);
        return 1u;
    }
    virtual void closeMSession(u64 sessionId) {
        keel::discard(sessionId);
    }
    virtual void resetMSession(u64 sessionId) {
        if (sessionId <= 1u) resetMRepl();
    }
    [[nodiscard]] virtual String getMSessionCwd(u64 sessionId) const {
        keel::discard(sessionId);
        return String{};
    }
    virtual void setMSessionCwd(u64 sessionId, StringRef vfsPath) {
        keel::discard(sessionId);
        keel::discard(vfsPath);
    }
    [[nodiscard]] virtual bool evalMSession(u64 sessionId,
                                            StringRef line,
                                            String& outText,
                                            bool& outIsError,
                                            bool& outClearedScreen) {
        keel::discard(sessionId);
        return evalMRepl(line, outText, outIsError, outClearedScreen);
    }
    virtual void listMSessionVars(u64 sessionId, Array<DeckWorkspaceVar>& out) const {
        keel::discard(sessionId);
        out.clear();
    }
    virtual bool removeMSessionVar(u64 sessionId, StringRef varName) {
        keel::discard(sessionId);
        keel::discard(varName);
        return false;
    }
    virtual void clearMSessionVars(u64 sessionId) {
        resetMSession(sessionId);
    }
    virtual void completeMSession(u64 sessionId,
                                  StringRef input,
                                  usize cursorByte,
                                  Array<String>& outCandidates,
                                  usize& outReplaceStart,
                                  usize& outReplaceEnd) const {
        keel::discard(sessionId);
        keel::discard(input);
        outCandidates.clear();
        outReplaceStart = cursorByte;
        outReplaceEnd = cursorByte;
    }
    [[nodiscard]] virtual guikit::plot::IFigureHost* getMFigureHost(u64 sessionId) noexcept {
        keel::discard(sessionId);
        return nullptr;
    }
    virtual void lockMFigures(u64 sessionId) const noexcept {
        keel::discard(sessionId);
    }
    virtual void unlockMFigures(u64 sessionId) const noexcept {
        keel::discard(sessionId);
    }
    [[nodiscard]] virtual bool supportsAsyncMEval() const noexcept {
        return false;
    }
    [[nodiscard]] virtual bool startMSessionEvalAsync(u64 sessionId, StringRef line) {
        keel::discard(sessionId);
        keel::discard(line);
        return false;
    }
    [[nodiscard]] virtual bool startMSessionScriptAsync(u64 sessionId, StringRef vfsPath) {
        keel::discard(sessionId);
        keel::discard(vfsPath);
        return false;
    }
    [[nodiscard]] virtual bool isMSessionBusy(u64 sessionId) const noexcept {
        keel::discard(sessionId);
        return false;
    }
    virtual void cancelMSessionEval(u64 sessionId) noexcept {
        keel::discard(sessionId);
    }
    [[nodiscard]] virtual bool pollMSessionAsync(u64 sessionId,
                                                 String& outStreamChunk,
                                                 bool& outClearedScreen,
                                                 bool& outFinished,
                                                 bool& outHadError,
                                                 String& outErrorText) {
        keel::discard(sessionId);
        outStreamChunk.clear();
        outClearedScreen = false;
        outFinished = false;
        outHadError = false;
        outErrorText.clear();
        return false;
    }

    // --- Running UI App Slots ---
    virtual void listRunningUiApps(Array<DeckRunningUiAppInfo>& out) const = 0;
    virtual void renderRunningUiApp(u64 appId, guikit::Context& ui) = 0;
    virtual void closeRunningUiApp(u64 appId) = 0;

    // --- Processes & Telemetry ---
    virtual void pollAndSnapshot(DeckSystemSnapshot& out) = 0;
    [[nodiscard]] virtual bool killProcess(u64 pid, String& outMsg) = 0;
    virtual void clearFinishedProcesses() = 0;
    virtual void readProcessOutput(u64 pid, String& outStdout, String& outStderr) = 0;
    virtual void readKernelLog(String& outLog) = 0;
    [[nodiscard]] virtual bool rescanUsbHotplug(String& outMsg) = 0;

    // --- Settings & Power ---
    [[nodiscard]] virtual bool applyNetworkIpv4(StringRef spec, String& outMsg) = 0;
    [[nodiscard]] virtual bool armBootNext(String& outMsg) = 0;
    [[nodiscard]] virtual bool clearBootNext(String& outMsg) = 0;
    [[nodiscard]] virtual bool rollbackOtaEfi(String& outMsg) = 0;
    virtual void requestPowerAction(DeckPowerAction act) noexcept = 0;
    [[nodiscard]] virtual bool isHostPreview() const noexcept = 0;
};

// Pure helpers for shortcut config serialization and binary hex preview (unit-tested on host).
void BuildDefaultShortcuts(Array<DeckShortcut>& out);
void ParseShortcutsConfig(StringRef text, Array<DeckShortcut>& out);
[[nodiscard]] String SerializeShortcutsConfig(ArrayRef<DeckShortcut> items);
[[nodiscard]] bool IsLikelyBinaryData(ByteRef bytes) noexcept;
[[nodiscard]] String FormatPreviewTextOrHex(ByteRef bytes, usize maxTextBytes = 16384u, usize maxHexBytes = 512u);
[[nodiscard]] StringRef ClassifyPcieClass(u8 classCode, u8 subclass) noexcept;
[[nodiscard]] FixedString<8> MakeAppMonogram(StringRef title) noexcept;

class DeckWorkbench {
public:
    explicit DeckWorkbench(IDeckSystemBackend& backend);

    void Render(guikit::Context& ui, guikit::MainWindow* win);

    // State & automation helpers (used by host preview screenshot dumper and unit tests).
    void RefreshAll(guikit::MainWindow* win = nullptr);
    void SetSection(DeckSection sec) noexcept;
    [[nodiscard]] DeckSection Section() const noexcept { return m_section; }
    void SetActiveUiApp(u64 appId, bool fullscreen = false) noexcept;
    void SetPowerModalOpen(bool open) noexcept { m_powerModalOpen = open; }
    void SetCommanderPanePath(usize paneIdx, StringRef path, StringRef selectEntry = {});
    void SetCommanderQuickView(bool enabled);
    [[nodiscard]] bool OpenCommanderViewer(StringRef vfsPath);
    [[nodiscard]] bool OpenCommanderEditor(StringRef vfsPath, bool allowCreateNew = false);
    void CloseCommanderSubView() noexcept;
    [[nodiscard]] CommanderMode ActiveCommanderMode() const noexcept { return m_commanderMode; }
    void SetProcessesTab(i32 tabIdx) noexcept { m_processesTab = tabIdx; }
    void SetSelectedPid(u64 pid);
    void SetHardwareTab(i32 tabIdx);
    u64 CreateTerminalSession(StringRef initialCwd = "/data");
    void CloseTerminalSession(usize idx);
    void SetActiveTerminalSession(usize idx);
    [[nodiscard]] usize TerminalSessionCount() const noexcept { return m_termSessions.size(); }
    [[nodiscard]] usize ActiveTerminalSession() const noexcept { return ActiveTerminalSessionIndex(); }
    [[nodiscard]] u32 TerminalSessionOrdinal(usize idx) const noexcept;
    [[nodiscard]] StringRef TerminalSessionCwd(usize idx) const noexcept;
    [[nodiscard]] StringRef TerminalSessionTitle(usize idx) const noexcept;
    [[nodiscard]] StringRef TerminalSessionCustomTitle(usize idx) const noexcept;
    void SetTerminalSessionTitle(usize idx, StringRef customTitle);
    [[nodiscard]] ArrayRef<String> TerminalReplHistory() const noexcept { return m_replHistory.as_ref(); }
    [[nodiscard]] guikit::DockLayout& TerminalDockLayout() noexcept { return m_terminalDock; }
    void SubmitTerminalLine(StringRef line);
    void AppendTerminalInfo(StringRef text);
    void LaunchShortcutAt(usize idx);
    [[nodiscard]] DeckPowerAction PendingPowerAction() const noexcept { return m_pendingPower; }
    void ClearPendingPowerAction() noexcept { m_pendingPower = DeckPowerAction::None; }

private:
    struct CommanderPane {
        FixedString<192> path{"/data"};
        String pathInput{"/data"};
        Array<FixedString<192>> history{};
        Array<DeckDirEntry> rawEntries{};
        Array<DeckDirEntry> entries{};
        guikit::TableViewState tableState{};
        bool showDateModified = false;
        bool showType = true;
        bool showSize = true;
        bool showHiddenFiles = true;
        CommanderSortKey sortKey = CommanderSortKey::Name;
        bool sortAsc = true;
        u32 tableResetRev = 0u;
        bool needsReload = true;
        bool isEditingAddress = false;
        String errorMsg{};
        usize dirCount = 0u;
        usize fileCount = 0u;
        u64 totalFileBytes = 0u;
    };

    void EnsureConfigsLoaded(guikit::MainWindow* win);
    void SaveShortcuts();
    void SaveUiConfig(guikit::MainWindow* win = nullptr);
    void SaveReplHistory();
    void PushReplHistory(StringRef cmd);
    void ClearReplHistory();
    void RecordPaneHistory(usize paneIdx, StringRef path);
    void RebuildCommanderPaneView(usize paneIdx, StringRef selectEntry = {});
    void ReloadCommanderPane(usize paneIdx, StringRef selectEntry = {});
    void NavigateCommanderUp(usize paneIdx);
    void SwapCommanderPanes();
    [[nodiscard]] bool HasParentRow(usize paneIdx) const noexcept;
    [[nodiscard]] bool IsParentRowSelected(usize paneIdx) const noexcept;
    [[nodiscard]] const DeckDirEntry* SelectedCommanderEntry(usize paneIdx) const noexcept;
    void UpdateQuickView();
    void ActivateCommanderRow(usize paneIdx, usize tableRowIdx);
    void PinCommanderSelection();
    void TriggerCommanderView();
    void TriggerCommanderEdit();
    void TriggerCommanderCopy();
    void TriggerCommanderRenMov();
    void TriggerCommanderMkdir();
    void TriggerCommanderDelete();
    void TriggerCommanderNewFile();
    [[nodiscard]] bool SaveCommanderEditor();
    void RequestCloseCommanderEditor();
    [[nodiscard]] Error CopyVfsRecursive(StringRef srcPath, StringRef dstPath, usize depth = 0u);
    [[nodiscard]] Error RemoveVfsRecursive(StringRef targetPath, bool isDir, usize depth = 0u);
    [[nodiscard]] Error MoveOrRenameVfs(StringRef srcPath, StringRef dstPath, bool isDir);
    [[nodiscard]] u64 FindRunningUiAppBySource(StringRef vfsPath) const noexcept;
    [[nodiscard]] bool RunMScript(StringRef vfsPath, String& outMsg);
    void OpenShortcutEditor(i32 editIndex, const DeckShortcut& seed);
    void HandleGlobalShortcuts(guikit::Context& ui);
    void HandleCommanderShortcuts(guikit::Context& ui);
    void SetStatus(StringRef msg, bool isError = false);
    void RefreshDmesg();
    void RefreshSelectedProcessOutput();
    void SyncRunningAppsList();
    void CycleRunningApp();
    void ReturnFromRunningApp();
    void OpenUiAppSlot(u64 appId);

    void RenderShortcuts(guikit::Context& ui);
    void RenderCommander(guikit::Context& ui);
    void RenderCommanderPanels(guikit::Context& ui);
    void RenderCommanderViewer(guikit::Context& ui);
    void RenderCommanderEditor(guikit::Context& ui);
    void RenderCommanderModals(guikit::Context& ui);
    void RenderTerminal(guikit::Context& ui);
    void RenderTerminalWorkspacePane(guikit::Context& ui, usize activeSessIdx);
    void RenderTerminalSessionPane(guikit::Context& ui, usize sessIdx);
    void RenderTerminalFiguresPane(guikit::Context& ui, usize activeSessIdx);
    void RenderTerminalFiguresModal(guikit::Context& ui, usize activeSessIdx);
    void OpenFiguresOverviewModal(usize sessIdx) noexcept;
    void OpenFigureModal(usize sessIdx, i32 figId, i32 axesId = -1) noexcept;
    void RenderProcesses(guikit::Context& ui);
    void RenderHardware(guikit::Context& ui);
    void RenderSettings(guikit::Context& ui, guikit::MainWindow* win);
    void RenderRunningAppView(guikit::Context& ui);
    void RenderPowerModal(guikit::Context& ui, guikit::MainWindow* win);
    void RenderStatusBar(guikit::Context& ui);

    IDeckSystemBackend& m_backend;
    DeckSystemSnapshot m_snap{};
    u64 m_lastSnapshotMs = 0u;
    bool m_forceSnapshot = true;

    DeckSection m_section = DeckSection::Shortcuts;
    DeckSection m_lastOsSection = DeckSection::Shortcuts;
    u64 m_activeUiAppId = 0u;
    Array<DeckRunningUiAppInfo> m_runningApps{};

    bool m_shortcutsLoaded = false;
    bool m_uiConfigLoaded = false;
    Array<DeckShortcut> m_shortcuts{};
    String m_lastLaunchTitle{};
    String m_lastLaunchOutput{};
    bool m_lastLaunchError = false;

    bool m_shortcutModalOpen = false;
    i32 m_shortcutEditIdx = -1;
    i32 m_shortcutKindIdx = 0;
    String m_shortcutTitleInput{};
    String m_shortcutTargetInput{};
    String m_shortcutArgsInput{};
    String m_shortcutCwdInput{};

    StaticArray<CommanderPane, 2> m_panes{};
    usize m_activePane = 0u;
    f32 m_commanderSplit = 0.5f;
    CommanderMode m_commanderMode = CommanderMode::Panels;
    bool m_quickView = false;
    FixedString<192> m_quickViewPath{};
    String m_quickViewText{};

    FixedString<192> m_viewerPath{};
    String m_viewerText{};
    bool m_viewerIsBinary = false;
    bool m_viewerWordWrap = false;
    guikit::TextAreaController m_viewerCtrl{};

    FixedString<192> m_editorPath{};
    String m_editorText{};
    bool m_editorDirty = false;
    bool m_editorDiscardModalOpen = false;
    guikit::TextAreaController m_editorCtrl{};

    bool m_copyModalOpen = false;
    String m_copySrcPath{};
    String m_copySrcName{};
    bool m_copyIsDir = false;
    String m_copyDstInput{};

    bool m_mkdirModalOpen = false;
    String m_mkdirNameInput{};
    bool m_newFileModalOpen = false;
    String m_newFileNameInput{};
    bool m_renameModalOpen = false;
    String m_renameOldPath{};
    String m_renameSrcName{};
    bool m_renameIsDir = false;
    String m_renameNewInput{};
    bool m_deleteModalOpen = false;
    String m_deleteTargetPath{};
    String m_deleteTargetName{};
    bool m_deleteIsDir = false;

    struct TerminalSession {
        u64 backendId = 0u;
        u32 ordinal = 1u;
        FixedString<32> panelId{};
        FixedString<48> title{};
        FixedString<48> customTitle{};
        FixedString<192> cwd{"/data"};
        String cwdInput{"/data"};
        Array<FixedString<192>> cwdHistory{};
        bool isEditingCwd = false;
        u8 filterMode = 0u; // 0 = All, 1 = Commands, 2 = Problems
        bool wordWrap = true;
        usize lastFigureCount = 0u;
        u64 lastSceneGen = 0u;
        FixedString<64> runningScriptName{};
        guikit::ConsoleBuffer consoleBuf{};
        guikit::plot::FiguresGallery figuresGallery{1u};
        guikit::plot::FiguresExplorer figuresExplorer{};
    };

    void EnsureDefaultTerminalLayout();
    [[nodiscard]] u32 AllocateTerminalOrdinal() const noexcept;
    u64 CreateTerminalSessionInternal(StringRef initialCwd,
                                      u32 requestedOrdinal,
                                      bool wordWrap,
                                      u8 filterMode,
                                      StringRef customTitle,
                                      bool persistCfg);
    [[nodiscard]] usize ActiveTerminalSessionIndex() const noexcept;
    void RecordTerminalCwdHistory(TerminalSession& sess, StringRef path);
    void SyncTerminalSessionCwd(TerminalSession& sess);
    void PollAsyncTerminalSessions(guikit::Context& ui);
    void SubmitSessionLineSync(usize sessIdx, StringRef code, bool echoCommand);
    void SubmitSessionLine(usize sessIdx, StringRef code, bool echoCommand);
    void RefreshWorkspaceVars(u64 sessionId, bool force = false);
    void RebuildWorkspaceVarsView();

    guikit::DockLayout m_terminalDock{};
    bool m_terminalDockSeeded = false;
    bool m_primaryBackendSessionUsed = false;
    u64 m_lastSavedTermDockRev = 0u;
    u32 m_lastSavedActiveTermOrdinal = 0u;
    String m_loadedTermDockLayout{};
    u32 m_loadedActiveTermOrdinal = 0u;
    Array<UniquePtr<TerminalSession>> m_termSessions{};
    usize m_activeTermSessIdx = 0u;
    Array<String> m_replHistory{};
    bool m_replHistoryLoaded = false;
    bool m_renameTermModalOpen = false;
    u32 m_renameTermOrdinal = 0u;
    String m_renameTermInput{};

    String m_wsFilterInput{};
    Array<DeckWorkspaceVar> m_wsRawVars{};
    Array<DeckWorkspaceVar> m_wsVars{};
    u64 m_wsSyncedSessionId = 0u;
    bool m_wsDirty = true;
    guikit::TableViewState m_wsTableState{};
    bool m_wsShowValue = true;
    bool m_wsShowType = true;
    bool m_wsShowSize = false;
    bool m_wsShowBytes = false;
    WorkspaceSortKey m_wsSortKey = WorkspaceSortKey::Name;
    bool m_wsSortAsc = true;
    u32 m_wsTableResetRev = 0u;
    bool m_wsInspectModalOpen = false;
    DeckWorkspaceVar m_wsInspectVar{};
    bool m_figuresModalOpen = false;
    bool m_figuresModalFullscreen = false;

    guikit::plot::InMemoryFigureHost m_emptyFigureHost{};

    i32 m_processesTab = 0;
    f32 m_processesSplit = 0.58f;
    guikit::TableViewState m_procTableState{};
    guikit::TableViewState m_threadTableState{};
    u64 m_selectedPid = 0u;
    String m_selectedProcOut{};
    u64 m_lastProcOutPollMs = 0u;

    i32 m_hardwareTab = 0;
    guikit::TableViewState m_diskTableState{};
    guikit::TableViewState m_drvTableState{};
    guikit::TableViewState m_usbTableState{};
    guikit::TableViewState m_pcieTableState{};
    String m_dmesgText{};

    String m_ipInput{};
    bool m_ipInputSeeded = false;
    i32 m_themePresetIdx = 0;
    i32 m_uiScaleIdx = 2;
    bool m_rollbackModalOpen = false;

    bool m_powerModalOpen = false;
    DeckPowerAction m_pendingPower = DeckPowerAction::None;

    FixedString<160> m_statusMsg{"Ready"};
    bool m_statusIsError = false;
};

} // namespace cmdeck::shell
