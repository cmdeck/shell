#pragma once

#include "cmdeck/abi/prelude.h"
#include "guikit/context.hpp"
#include "guikit/views/console.hpp"
#include "guikit/views/table.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/ref.h"
#include "keel/static_array.h"
#include "keel/string.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

enum class DeckSection : u8 {
    Shortcuts = 0u,
    Commander = 1u,
    Console = 2u,
    Processes = 3u,
    SystemInfo = 4u,
    Settings = 5u,
    RunningApp = 6u,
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
    bool nk_available = false;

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
    [[nodiscard]] virtual Error readTextConfig(StringRef vfsPath, String& out) = 0;
    [[nodiscard]] virtual Error writeTextConfig(StringRef vfsPath, StringRef content) = 0;
    [[nodiscard]] virtual Error makeDir(StringRef vfsPath) = 0;
    [[nodiscard]] virtual Error removePath(StringRef vfsPath) = 0;
    [[nodiscard]] virtual Error renamePath(StringRef oldPath, StringRef newPath) = 0;
    [[nodiscard]] virtual Error copyFile(StringRef srcPath, StringRef dstPath) = 0;

    // --- Execution / NumKit ---
    [[nodiscard]] virtual bool launchApp(StringRef vfsPath, StringRef args, StringRef cwd, String& outMsg) = 0;
    [[nodiscard]] virtual bool runNkScript(StringRef vfsPath, String& outMsg, u64& outOpenedUiAppId) = 0;
    [[nodiscard]] virtual bool loadDriver(StringRef vfsPath, String& outMsg) = 0;
    [[nodiscard]] virtual bool evalNkRepl(StringRef line, String& outText, bool& outIsError, u64& outOpenedUiAppId) = 0;
    [[nodiscard]] virtual bool isNkReplIncomplete(StringRef code) const noexcept {
        keel::discard(code);
        return false;
    }
    virtual void resetNkRepl() = 0;
    [[nodiscard]] virtual bool isNkRuntimeAvailable() const noexcept = 0;

    // --- Running UI App Slots ---
    [[nodiscard]] virtual usize listRunningUiApps(MutArrayRef<DeckRunningUiAppInfo> out) const = 0;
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
[[nodiscard]] String FormatPreviewTextOrHex(ByteRef bytes, usize maxTextBytes = 16384u, usize maxHexBytes = 512u);
[[nodiscard]] StringRef ClassifyPcieClass(u8 classCode, u8 subclass) noexcept;
[[nodiscard]] FixedString<8> MakeAppMonogram(StringRef title) noexcept;

class DeckWorkbench {
public:
    static constexpr usize kMaxRunningUiSlots = 12u;

    explicit DeckWorkbench(IDeckSystemBackend& backend);

    void Render(guikit::Context& ui, guikit::MainWindow* win);

    // State & automation helpers (used by host preview screenshot dumper and unit tests).
    void RefreshAll(guikit::MainWindow* win = nullptr);
    void SetSection(DeckSection sec) noexcept;
    [[nodiscard]] DeckSection Section() const noexcept { return m_section; }
    void SetActiveUiApp(u64 appId, bool fullscreen = false) noexcept;
    void SetPowerModalOpen(bool open) noexcept { m_powerModalOpen = open; }
    void SetCommanderPanePath(usize paneIdx, StringRef path);
    void SetCommanderQuickView(bool enabled);
    void SetProcessesTab(i32 tabIdx) noexcept { m_processesTab = tabIdx; }
    void SetSelectedPid(u64 pid);
    void SetSysInfoTab(i32 tabIdx);
    void SubmitConsoleLine(StringRef line);
    void AppendConsoleInfo(StringRef text);
    void LaunchShortcutAt(usize idx);
    [[nodiscard]] DeckPowerAction PendingPowerAction() const noexcept { return m_pendingPower; }
    void ClearPendingPowerAction() noexcept { m_pendingPower = DeckPowerAction::None; }

private:
    struct CommanderPane {
        FixedString<192> path{"/data"};
        String pathInput{};
        Array<DeckDirEntry> entries{};
        guikit::TableViewState tableState{};
        bool needsReload = true;
        String errorMsg{};
    };

    void EnsureConfigsLoaded(guikit::MainWindow* win);
    void SaveShortcuts();
    void SaveUiConfig(guikit::MainWindow* win);
    void ReloadCommanderPane(usize paneIdx);
    void UpdateQuickView();
    void ActivateCommanderEntry(usize paneIdx, usize rowIdx);
    void PinCommanderSelection();
    void OpenShortcutEditor(i32 editIndex, const DeckShortcut& seed);
    void HandleGlobalShortcuts(guikit::Context& ui);
    void SetStatus(StringRef msg, bool isError = false);
    void RefreshDmesg();
    void RefreshSelectedProcessOutput();
    void SyncRunningAppsList();
    void CycleRunningApp();
    void ReturnFromRunningApp();
    void OpenUiAppSlot(u64 appId);

    void RenderShortcuts(guikit::Context& ui);
    void RenderCommander(guikit::Context& ui);
    void RenderConsole(guikit::Context& ui);
    void RenderProcesses(guikit::Context& ui);
    void RenderSystemInfo(guikit::Context& ui);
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
    StaticArray<DeckRunningUiAppInfo, kMaxRunningUiSlots> m_runningApps{};
    usize m_runningAppCount = 0u;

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
    bool m_quickView = false;
    FixedString<192> m_quickViewPath{};
    String m_quickViewText{};

    bool m_mkdirModalOpen = false;
    String m_mkdirNameInput{};
    bool m_renameModalOpen = false;
    String m_renameOldPath{};
    String m_renameNewInput{};
    bool m_deleteModalOpen = false;
    String m_deleteTargetPath{};
    String m_deleteTargetName{};

    guikit::ConsoleBuffer m_consoleBuf{};
    String m_consolePendingInput{};

    i32 m_processesTab = 0;
    f32 m_processesSplit = 0.58f;
    guikit::TableViewState m_procTableState{};
    guikit::TableViewState m_threadTableState{};
    u64 m_selectedPid = 0u;
    String m_selectedProcOut{};
    u64 m_lastProcOutPollMs = 0u;

    i32 m_sysInfoTab = 0;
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
