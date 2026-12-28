#include "cmdeck/shell/deck_workbench.hpp"

#include "cmdeck/abi/extensions.h"
#include "guikit/guikit.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/fields/select.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/layout/scroll_area.hpp"
#include "guikit/layout/split_view.hpp"
#include "guikit/layout/wrap.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/style/palette.hpp"
#include "guikit/surfaces/activity_bar.hpp"
#include "guikit/surfaces/card.hpp"
#include "guikit/surfaces/status_bar.hpp"
#include "guikit/actions/tab_bar.hpp"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/number.h"
#include "keel/time.h"

namespace cmdeck::shell {
using namespace keel;
namespace {

constexpr StringRef kShortcutsCfgPath = "/data/etc/shortcuts.cfg";
constexpr StringRef kUiCfgPath = "/data/etc/ui.cfg";
constexpr u64 kSnapshotIntervalMs = 250u;

[[nodiscard]] StringRef trim_ws(StringRef s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1u);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1u);
    }
    return s;
}

[[nodiscard]] StringRef kind_to_str(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return "app";
        case DeckShortcutKind::Script: return "script";
        case DeckShortcutKind::Driver: return "driver";
        case DeckShortcutKind::Folder: return "folder";
    }
    return "app";
}

[[nodiscard]] StringRef kind_to_badge(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return "APP";
        case DeckShortcutKind::Script: return "NK";
        case DeckShortcutKind::Driver: return "DRV";
        case DeckShortcutKind::Folder: return "DIR";
    }
    return "APP";
}

[[nodiscard]] guikit::UiVariant kind_to_variant(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return guikit::UiVariant::Primary;
        case DeckShortcutKind::Script: return guikit::UiVariant::Info;
        case DeckShortcutKind::Driver: return guikit::UiVariant::Warning;
        case DeckShortcutKind::Folder: return guikit::UiVariant::Success;
    }
    return guikit::UiVariant::Default;
}

[[nodiscard]] bool parse_kind(StringRef s, DeckShortcutKind& out) noexcept {
    if (s == "app")    { out = DeckShortcutKind::App; return true; }
    if (s == "script") { out = DeckShortcutKind::Script; return true; }
    if (s == "driver") { out = DeckShortcutKind::Driver; return true; }
    if (s == "folder") { out = DeckShortcutKind::Folder; return true; }
    return false;
}

void append_sanitized(String& dst, StringRef s) {
    for (usize i = 0u; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '|' || c == '\r' || c == '\n') {
            dst.push_back(' ');
        } else {
            dst.push_back(c);
        }
    }
}

[[nodiscard]] StringRef pop_pipe(StringRef& rest) noexcept {
    const usize pos = rest.find('|');
    if (pos == kInvalidIndex) {
        const StringRef tok = rest;
        rest = {};
        return tok;
    }
    const StringRef tok = rest.substr(0u, pos);
    rest.remove_prefix(pos + 1u);
    return tok;
}

[[nodiscard]] String join_vfs_path(StringRef dir, StringRef name) {
    PathBuf p;
    path_join_into(dir, name, p);
    return String::from(path_normalize_buf(p.as_ref()).as_ref());
}

[[nodiscard]] String parent_vfs_path(StringRef path) {
    StringRef d = path_dirname(path);
    if (d.empty()) return String::from("/");
    return String::from(d);
}

[[nodiscard]] StringRef format_bytes_short(u64 bytes, char* buf, usize cap) noexcept {
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        const u64 whole = bytes / (1024ULL * 1024ULL * 1024ULL);
        const u64 frac = ((bytes % (1024ULL * 1024ULL * 1024ULL)) * 10ULL) / (1024ULL * 1024ULL * 1024ULL);
        return format_buf(MutStringRef(buf, cap), "{}.{} GiB", whole, frac);
    }
    if (bytes >= 1024ULL * 1024ULL) {
        const u64 whole = bytes / (1024ULL * 1024ULL);
        const u64 frac = ((bytes % (1024ULL * 1024ULL)) * 10ULL) / (1024ULL * 1024ULL);
        return format_buf(MutStringRef(buf, cap), "{}.{} MiB", whole, frac);
    }
    if (bytes >= 1024ULL) {
        const u64 kb = bytes / 1024ULL;
        return format_buf(MutStringRef(buf, cap), "{} KiB", kb);
    }
    return format_buf(MutStringRef(buf, cap), "{} B", bytes);
}

[[nodiscard]] StringRef format_uptime_short(u64 ms, char* buf, usize cap) noexcept {
    const u64 sec = ms / 1000ULL;
    const u64 m = (sec / 60ULL) % 60ULL;
    const u64 h = sec / 3600ULL;
    const u64 s = sec % 60ULL;
    if (h > 0u) {
        return format_buf(MutStringRef(buf, cap), "{}h {:02}m {:02}s", h, m, s);
    }
    if (m > 0u) {
        return format_buf(MutStringRef(buf, cap), "{}m {:02}s", m, s);
    }
    return format_buf(MutStringRef(buf, cap), "{}s", s);
}

[[nodiscard]] StringRef classify_entry_kind(const DeckDirEntry& e) noexcept {
    if (e.is_dir) return "DIR";
    if (is_app_path(e.name.as_ref())) return "APP";
    if (is_nk_script_path(e.name.as_ref())) return "NK";
    if (is_drv_path(e.name.as_ref())) return "DRV";
    const StringRef ext = path_extension(e.name.as_ref());
    if (ext == ".efi" || ext == ".EFI") return "EFI";
    if (ext == ".bak" || ext == ".BAK") return "BAK";
    if (ext == ".log" || ext == ".txt" || ext == ".cfg" || ext == ".json" || ext == ".md") return "TXT";
    return "FILE";
}

[[nodiscard]] u64 mono_ms_safe() noexcept {
    return as<u64>(keel::monotonic_ns() / 1000000ULL);
}

[[nodiscard]] bool is_ascii_upper_or_digit(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

[[nodiscard]] char to_ascii_upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? as<char>(c - ('a' - 'A')) : c;
}

[[nodiscard]] bool is_rw_path(StringRef path) noexcept {
    return path.starts_with("/data") || path.starts_with("/boot");
}

} // namespace

void BuildDefaultShortcuts(Array<DeckShortcut>& out) {
    out.clear();
    DeckShortcut s{};

    s = {};
    s.kind = DeckShortcutKind::App;
    s.title.assign("Hello App (Ring-3)");
    s.target.assign("/data/apps/hello.app");
    s.cwd.assign("/data/apps");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Script;
    s.title.assign("Spectrum Monitor (.nk)");
    s.target.assign("/data/scripts/spectrum.nk");
    s.cwd.assign("/data/scripts");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Script;
    s.title.assign("Welcome Script (.nk)");
    s.target.assign("/data/scripts/welcome.nk");
    s.cwd.assign("/data/scripts");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Driver;
    s.title.assign("Load Diag Driver");
    s.target.assign("/data/drivers/diag.drv");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Folder;
    s.title.assign("NumKit Packages");
    s.target.assign("/data/numkit/packages");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Folder;
    s.title.assign("EFI Boot Folder");
    s.target.assign("/boot/EFI/BOOT");
    out.push_back(s);
}

void ParseShortcutsConfig(StringRef text, Array<DeckShortcut>& out) {
    out.clear();
    StringRef rest = text;
    while (!rest.empty()) {
        const usize nl = rest.find('\n');
        StringRef line = (nl == kInvalidIndex) ? rest : rest.substr(0u, nl);
        rest = (nl == kInvalidIndex) ? StringRef{} : rest.substr(nl + 1u);
        line = trim_ws(line);
        if (line.empty() || line.front() == '#') continue;

        const StringRef kindTok = trim_ws(pop_pipe(line));
        const StringRef titleTok = trim_ws(pop_pipe(line));
        const StringRef targetTok = trim_ws(pop_pipe(line));
        const StringRef argsTok = trim_ws(pop_pipe(line));
        const StringRef cwdTok = trim_ws(pop_pipe(line));

        DeckShortcutKind k = DeckShortcutKind::App;
        if (!parse_kind(kindTok, k) || titleTok.empty() || targetTok.empty()) continue;

        DeckShortcut s{};
        s.kind = k;
        s.title.assign(titleTok);
        s.target.assign(targetTok);
        s.args.assign(argsTok);
        s.cwd.assign(cwdTok);
        out.push_back(s);
    }
}

String SerializeShortcutsConfig(ArrayRef<DeckShortcut> items) {
    String out;
    out.append("# cmdeck shortcuts config (kind|title|target|args|cwd)\n");
    for (usize i = 0u; i < items.size(); ++i) {
        const auto& s = items[i];
        out.append(kind_to_str(s.kind));
        out.push_back('|');
        append_sanitized(out, s.title.as_ref());
        out.push_back('|');
        append_sanitized(out, s.target.as_ref());
        out.push_back('|');
        append_sanitized(out, s.args.as_ref());
        out.push_back('|');
        append_sanitized(out, s.cwd.as_ref());
        out.push_back('\n');
    }
    return out;
}

String FormatPreviewTextOrHex(ByteRef bytes, usize maxTextBytes, usize maxHexBytes) {
    if (bytes.empty()) {
        return String::from("(empty file)");
    }
    const usize probe = (bytes.size() < 256u) ? bytes.size() : 256u;
    bool isBinary = false;
    for (usize i = 0u; i < probe; ++i) {
        const u8 b = bytes[i];
        if (b == 0u || (b < 0x09u) || (b > 0x0Du && b < 0x20u) || b == 0x7Fu) {
            isBinary = true;
            break;
        }
    }
    if (!isBinary) {
        const usize take = (bytes.size() < maxTextBytes) ? bytes.size() : maxTextBytes;
        String out = String::from(StringRef(reinterpret_cast<const char*>(bytes.data()), take));
        if (bytes.size() > maxTextBytes) {
            char buf[64]{};
            out.append(format_buf(buf, "\n... (truncated, {} total bytes)", bytes.size()));
        }
        return out;
    }

    const usize show = (bytes.size() < maxHexBytes) ? bytes.size() : maxHexBytes;
    String out;
    char hdr[96]{};
    out.append(format_buf(hdr, "[Binary preview: {} bytes, showing first {} bytes]\n\n", bytes.size(), show));
    for (usize off = 0u; off < show; off += 16u) {
        char line[128]{};
        out.append(format_buf(line, "{:04x}: ", off));
        for (usize i = 0u; i < 16u; ++i) {
            if (off + i < show) {
                char hx[8]{};
                out.append(format_buf(hx, "{:02x} ", bytes[off + i]));
            } else {
                out.append("   ");
            }
        }
        out.append(" |");
        for (usize i = 0u; i < 16u; ++i) {
            if (off + i < show) {
                const u8 b = bytes[off + i];
                out.push_back((b >= 0x20u && b <= 0x7Eu) ? as<char>(b) : '.');
            }
        }
        out.append("|\n");
    }
    return out;
}

StringRef ClassifyPcieClass(u8 classCode, u8 subclass) noexcept {
    switch (classCode) {
        case 0x01u:
            if (subclass == 0x08u) return "NVMe Storage";
            if (subclass == 0x06u) return "SATA AHCI";
            return "Mass Storage";
        case 0x02u:
            if (subclass == 0x00u) return "Ethernet NIC";
            if (subclass == 0x80u) return "Wireless NIC";
            return "Network";
        case 0x03u: return "Display / GPU";
        case 0x04u: return (subclass == 0x03u) ? "HD Audio" : "Multimedia";
        case 0x06u:
            if (subclass == 0x00u) return "Host Bridge";
            if (subclass == 0x01u) return "ISA Bridge";
            if (subclass == 0x04u) return "PCIe Bridge";
            return "Bridge";
        case 0x0Cu:
            if (subclass == 0x03u) return "USB xHCI";
            if (subclass == 0x05u) return "SMBus";
            if (subclass == 0x80u) return "Serial Bus";
            return "Serial Controller";
        case 0x0Du: return "Wireless";
        default:    return "Device";
    }
}

FixedString<8> MakeAppMonogram(StringRef title) noexcept {
    FixedString<8> out{};
    bool wantNext = true;
    for (usize i = 0u; i < title.size() && out.size() < 2u; ++i) {
        const char c = title[i];
        const char u = to_ascii_upper(c);
        if (wantNext && is_ascii_upper_or_digit(u)) {
            out.push_back(u);
            wantNext = false;
        } else if (c == ' ' || c == '_' || c == '-' || c == '.') {
            wantNext = true;
        }
    }
    if (out.empty()) out.assign("AP");
    return out;
}

DeckWorkbench::DeckWorkbench(IDeckSystemBackend& backend)
    : m_backend(backend) {
    BuildDefaultShortcuts(m_shortcuts);
    m_panes[0].path.assign("/data");
    m_panes[0].pathInput.assign("/data");
    m_panes[1].path.assign("/boot");
    m_panes[1].pathInput.assign("/boot");
    m_consoleBuf.AppendInfo("cmdeck NumKit Console (nk>) — single language for scripts, math, and OS automation.");
    m_consoleBuf.AppendMuted("Try: os = use(\"os\"); os.uname()   or   x = 21; x * 2");
}

void DeckWorkbench::SetStatus(StringRef msg, bool isError) {
    m_statusMsg.assign(msg);
    m_statusIsError = isError;
}

void DeckWorkbench::SetSection(DeckSection sec) noexcept {
    if (sec != DeckSection::RunningApp) {
        m_lastOsSection = sec;
    }
    m_section = sec;
    if (sec == DeckSection::SystemInfo && m_sysInfoTab == 4) {
        RefreshDmesg();
    }
    if (sec == DeckSection::Processes) {
        m_forceSnapshot = true;
    }
}

void DeckWorkbench::SetActiveUiApp(u64 appId, bool fullscreen) noexcept {
    m_activeUiAppId = appId;
    m_section = DeckSection::RunningApp;
    for (usize i = 0u; i < m_runningAppCount; ++i) {
        if (m_runningApps[i].app_id == appId) {
            m_runningApps[i].fullscreen = fullscreen;
            break;
        }
    }
}

void DeckWorkbench::SetCommanderPanePath(usize paneIdx, StringRef path) {
    if (paneIdx >= 2u) return;
    m_panes[paneIdx].path.assign(path);
    m_panes[paneIdx].pathInput.assign(path);
    m_panes[paneIdx].needsReload = true;
    ReloadCommanderPane(paneIdx);
}

void DeckWorkbench::SetCommanderQuickView(bool enabled) {
    m_quickView = enabled;
    if (enabled) UpdateQuickView();
}

void DeckWorkbench::SetSelectedPid(u64 pid) {
    m_selectedPid = pid;
    RefreshSelectedProcessOutput();
}

void DeckWorkbench::SetSysInfoTab(i32 tabIdx) {
    m_sysInfoTab = tabIdx;
    if (tabIdx == 4) RefreshDmesg();
}

void DeckWorkbench::RefreshDmesg() {
    m_backend.readKernelLog(m_dmesgText);
}

void DeckWorkbench::RefreshSelectedProcessOutput() {
    if (m_selectedPid == 0u) {
        m_selectedProcOut.clear();
        return;
    }
    String so;
    String se;
    m_backend.readProcessOutput(m_selectedPid, so, se);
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

void DeckWorkbench::SyncRunningAppsList() {
    m_runningAppCount = m_backend.listRunningUiApps(m_runningApps.as_mut_ref());
    if (m_section == DeckSection::RunningApp) {
        bool found = false;
        for (usize i = 0u; i < m_runningAppCount; ++i) {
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

void DeckWorkbench::ReturnFromRunningApp() {
    for (usize i = 0u; i < m_runningAppCount; ++i) {
        if (m_runningApps[i].app_id == m_activeUiAppId) {
            m_runningApps[i].fullscreen = false;
        }
    }
    m_section = (m_lastOsSection == DeckSection::RunningApp) ? DeckSection::Shortcuts : m_lastOsSection;
}

void DeckWorkbench::CycleRunningApp() {
    SyncRunningAppsList();
    if (m_runningAppCount == 0u) return;
    if (m_section != DeckSection::RunningApp) {
        OpenUiAppSlot(m_runningApps[0].app_id);
        return;
    }
    for (usize i = 0u; i < m_runningAppCount; ++i) {
        if (m_runningApps[i].app_id == m_activeUiAppId) {
            if (i + 1u < m_runningAppCount) {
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
    if (!m_shortcutsLoaded) {
        m_shortcutsLoaded = true;
        String text;
        if (m_backend.readTextConfig(kShortcutsCfgPath, text).is_ok() && !text.empty()) {
            Array<DeckShortcut> loaded;
            ParseShortcutsConfig(text.as_ref(), loaded);
            if (!loaded.empty()) {
                m_shortcuts = keel::move(loaded);
            }
        } else {
            BuildDefaultShortcuts(m_shortcuts);
            SaveShortcuts();
        }
    }
    if (!m_uiConfigLoaded) {
        m_uiConfigLoaded = true;
        String text;
        if (m_backend.readTextConfig(kUiCfgPath, text).is_ok()) {
            StringRef rest = text.as_ref();
            while (!rest.empty()) {
                const usize nl = rest.find('\n');
                StringRef line = (nl == kInvalidIndex) ? rest : rest.substr(0u, nl);
                rest = (nl == kInvalidIndex) ? StringRef{} : rest.substr(nl + 1u);
                line = trim_ws(line);
                if (line.starts_with("preset=")) {
                    const StringRef nm = trim_ws(line.substr(7u));
                    for (usize i = 0u; i < guikit::kThemePresetCount; ++i) {
                        if (guikit::kThemePresetNames[i] == nm) {
                            m_themePresetIdx = as<i32>(i);
                            if (win) win->SetShellThemePreset(from_underlying<guikit::ThemePreset>(i));
                            break;
                        }
                    }
                } else if (line.starts_with("scale_idx=")) {
                    auto sv = parse_u64(trim_ws(line.substr(10u)), 10);
                    if (sv.is_ok() && sv.value() < guikit::MainWindow::kScaleLabels.size()) {
                        m_uiScaleIdx = as<i32>(sv.value());
                        if (win) win->SetShellScaleIndex(as<usize>(m_uiScaleIdx));
                    }
                }
            }
        } else if (win) {
            for (usize i = 0u; i < guikit::kThemePresetCount; ++i) {
                if (from_underlying<guikit::ThemePreset>(i) == win->GetShellThemePreset()) {
                    m_themePresetIdx = as<i32>(i);
                    break;
                }
            }
            m_uiScaleIdx = as<i32>(win->GetShellScaleIndex());
        }
    }
}

void DeckWorkbench::SaveShortcuts() {
    if (!m_snap.data_mounted) return;
    const String cfg = SerializeShortcutsConfig(m_shortcuts.as_ref());
    const Error e = m_backend.writeTextConfig(kShortcutsCfgPath, cfg.as_ref());
    if (e.is_err()) {
        SetStatus("Failed to save /data/etc/shortcuts.cfg", true);
    }
}

void DeckWorkbench::SaveUiConfig(guikit::MainWindow* win) {
    if (!m_snap.data_mounted) return;
    String cfg;
    char buf[96]{};
    const usize pi = clamp<usize>(as<usize>(m_themePresetIdx), 0u, guikit::kThemePresetCount - 1u);
    cfg.append(format_buf(buf, "preset={}\nscale_idx={}\n", guikit::kThemePresetNames[pi], m_uiScaleIdx));
    keel::discard(m_backend.writeTextConfig(kUiCfgPath, cfg.as_ref()));
    if (win) {
        win->SetShellThemePreset(from_underlying<guikit::ThemePreset>(pi));
        win->SetShellScaleIndex(clamp<usize>(as<usize>(m_uiScaleIdx), 0u, guikit::MainWindow::kScaleLabels.size() - 1u));
    }
}

void DeckWorkbench::ReloadCommanderPane(usize paneIdx) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];
    pane.needsReload = false;
    pane.errorMsg.clear();
    pane.entries.clear();
    const Error e = m_backend.listDir(pane.path.as_ref(), pane.entries);
    if (e.is_err()) {
        char buf[128]{};
        pane.errorMsg.assign(format_buf(buf, "Cannot open {} (error {})", pane.path.as_ref(), as<i32>(e.code)));
    }
    if (pane.tableState.selectedRow >= as<i32>(pane.entries.size())) {
        pane.tableState.selectedRow = pane.entries.empty() ? -1 : 0;
    }
    if (pane.tableState.selectedRow < 0 && !pane.entries.empty()) {
        pane.tableState.selectedRow = 0;
    }
    if (m_quickView && paneIdx == m_activePane) {
        UpdateQuickView();
    }
}

void DeckWorkbench::UpdateQuickView() {
    const auto& pane = m_panes[m_activePane];
    const i32 sel = pane.tableState.selectedRow;
    if (sel < 0 || as<usize>(sel) >= pane.entries.size()) {
        m_quickViewPath.clear();
        m_quickViewText.assign("(no item selected)");
        return;
    }
    const auto& entry = pane.entries[as<usize>(sel)];
    const String full = join_vfs_path(pane.path.as_ref(), entry.name.as_ref());
    if (entry.is_dir) {
        m_quickViewPath.assign(full.as_ref());
        m_quickViewText.assign("Directory: ");
        m_quickViewText.append(full.as_ref());
        return;
    }
    m_quickViewPath.assign(full.as_ref());
    const Error e = m_backend.readTextPreview(full.as_ref(), 16384u, m_quickViewText);
    if (e.is_err()) {
        m_quickViewText.assign("(cannot read file)");
    }
}

void DeckWorkbench::ActivateCommanderEntry(usize paneIdx, usize rowIdx) {
    auto& pane = m_panes[paneIdx];
    if (rowIdx >= pane.entries.size()) return;
    const auto& entry = pane.entries[rowIdx];
    const String full = join_vfs_path(pane.path.as_ref(), entry.name.as_ref());
    if (entry.is_dir) {
        pane.path.assign(full.as_ref());
        pane.pathInput.assign(full.as_ref());
        pane.tableState.selectedRow = 0;
        ReloadCommanderPane(paneIdx);
        return;
    }
    String msg;
    if (is_app_path(entry.name.as_ref())) {
        const bool ok = m_backend.launchApp(full.as_ref(), {}, pane.path.as_ref(), msg);
        SetStatus(msg.as_ref(), !ok);
        m_lastLaunchTitle.assign(entry.name.as_ref());
        m_lastLaunchOutput.assign(msg.as_ref());
        m_lastLaunchError = !ok;
        m_forceSnapshot = true;
        return;
    }
    if (is_nk_script_path(entry.name.as_ref())) {
        u64 appId = 0u;
        const bool ok = m_backend.runNkScript(full.as_ref(), msg, appId);
        SetStatus(msg.as_ref(), !ok);
        m_lastLaunchTitle.assign(entry.name.as_ref());
        m_lastLaunchOutput.assign(msg.as_ref());
        m_lastLaunchError = !ok;
        if (ok && appId != 0u) {
            OpenUiAppSlot(appId);
        }
        m_forceSnapshot = true;
        return;
    }
    if (is_drv_path(entry.name.as_ref())) {
        const bool ok = m_backend.loadDriver(full.as_ref(), msg);
        SetStatus(msg.as_ref(), !ok);
        m_lastLaunchTitle.assign(entry.name.as_ref());
        m_lastLaunchOutput.assign(msg.as_ref());
        m_lastLaunchError = !ok;
        m_forceSnapshot = true;
        return;
    }
    m_quickView = true;
    m_activePane = paneIdx;
    pane.tableState.selectedRow = as<i32>(rowIdx);
    UpdateQuickView();
}

void DeckWorkbench::PinCommanderSelection() {
    const auto& pane = m_panes[m_activePane];
    const i32 sel = pane.tableState.selectedRow;
    if (sel < 0 || as<usize>(sel) >= pane.entries.size()) return;
    const auto& entry = pane.entries[as<usize>(sel)];
    const String full = join_vfs_path(pane.path.as_ref(), entry.name.as_ref());
    DeckShortcut sc{};
    sc.title.assign(entry.name.as_ref());
    sc.target.assign(full.as_ref());
    if (entry.is_dir) {
        sc.kind = DeckShortcutKind::Folder;
    } else if (is_nk_script_path(entry.name.as_ref())) {
        sc.kind = DeckShortcutKind::Script;
        sc.cwd.assign(pane.path.as_ref());
    } else if (is_drv_path(entry.name.as_ref())) {
        sc.kind = DeckShortcutKind::Driver;
    } else {
        sc.kind = DeckShortcutKind::App;
        sc.cwd.assign(pane.path.as_ref());
    }
    m_shortcuts.push_back(sc);
    SaveShortcuts();
    char buf[160]{};
    SetStatus(format_buf(buf, "Pinned '{}' to Shortcuts", sc.title.as_ref()), false);
}

void DeckWorkbench::OpenShortcutEditor(i32 editIndex, const DeckShortcut& seed) {
    m_shortcutEditIdx = editIndex;
    m_shortcutKindIdx = as<i32>(to_underlying(seed.kind));
    m_shortcutTitleInput.assign(seed.title.as_ref());
    m_shortcutTargetInput.assign(seed.target.as_ref());
    m_shortcutArgsInput.assign(seed.args.as_ref());
    m_shortcutCwdInput.assign(seed.cwd.as_ref());
    m_shortcutModalOpen = true;
}

void DeckWorkbench::LaunchShortcutAt(usize idx) {
    if (idx >= m_shortcuts.size()) return;
    const auto& s = m_shortcuts[idx];
    if (s.kind == DeckShortcutKind::Folder) {
        SetCommanderPanePath(m_activePane, s.target.as_ref());
        SetSection(DeckSection::Commander);
        char buf[160]{};
        SetStatus(format_buf(buf, "Opened {}", s.target.as_ref()), false);
        return;
    }
    String msg;
    bool ok = false;
    u64 openedAppId = 0u;
    if (s.kind == DeckShortcutKind::App) {
        ok = m_backend.launchApp(s.target.as_ref(), s.args.as_ref(), s.cwd.as_ref(), msg);
    } else if (s.kind == DeckShortcutKind::Script) {
        ok = m_backend.runNkScript(s.target.as_ref(), msg, openedAppId);
    } else {
        ok = m_backend.loadDriver(s.target.as_ref(), msg);
    }
    m_lastLaunchTitle.assign(s.title.as_ref());
    m_lastLaunchOutput.assign(msg.as_ref());
    m_lastLaunchError = !ok;
    SetStatus(msg.empty() ? StringRef(ok ? "Launched" : "Launch failed") : msg.as_ref(), !ok);
    m_forceSnapshot = true;
    if (ok && openedAppId != 0u) {
        OpenUiAppSlot(openedAppId);
    }
}

void DeckWorkbench::SubmitConsoleLine(StringRef line) {
    const StringRef trimmed = trim_ws(line);
    if (trimmed.empty() && m_consolePendingInput.empty()) return;
    const bool isCont = !m_consolePendingInput.empty();
    m_consoleBuf.AppendCommand(isCont ? "...> " : "nk> ", line);
    if (!trimmed.empty()) m_consoleBuf.PushHistory(trimmed);
    if (isCont) m_consolePendingInput.push_back('\n');
    m_consolePendingInput.append(line);
    if (m_backend.isNkReplIncomplete(m_consolePendingInput.as_ref())) {
        m_consoleBuf.ScrollToBottom();
        return;
    }
    const String fullCmd = keel::move(m_consolePendingInput);
    m_consolePendingInput.clear();
    String outText;
    bool isErr = false;
    u64 openedAppId = 0u;
    const bool ok = m_backend.evalNkRepl(fullCmd.as_ref(), outText, isErr, openedAppId);
    if (!outText.empty()) {
        if (isErr || !ok) {
            m_consoleBuf.AppendError(outText.as_ref());
        } else {
            m_consoleBuf.AppendOutput(outText.as_ref());
        }
    }
    m_consoleBuf.ScrollToBottom();
    m_forceSnapshot = true;
    if (openedAppId != 0u) {
        OpenUiAppSlot(openedAppId);
    }
}

void DeckWorkbench::AppendConsoleInfo(StringRef text) {
    if (!text.empty()) {
        m_consoleBuf.AppendInfo(text);
        m_consoleBuf.ScrollToBottom();
    }
}

void DeckWorkbench::RefreshAll(guikit::MainWindow* win) {
    m_backend.pollAndSnapshot(m_snap);
    m_lastSnapshotMs = mono_ms_safe();
    m_forceSnapshot = false;
    SyncRunningAppsList();
    EnsureConfigsLoaded(win);
    if (m_panes[0].needsReload) ReloadCommanderPane(0u);
    if (m_panes[1].needsReload) ReloadCommanderPane(1u);
    if (!m_ipInputSeeded && !m_snap.ip_addr.empty() && m_snap.ip_addr.as_ref() != "0.0.0.0") {
        m_ipInput.assign(m_snap.ip_addr.as_ref());
        m_ipInput.append("/24");
        m_ipInputSeeded = true;
    }
    if (m_section == DeckSection::Processes) {
        if (m_selectedPid == 0u && !m_snap.processes.empty()) {
            m_selectedPid = m_snap.processes[0].pid;
            m_procTableState.selectedRow = 0;
        }
        RefreshSelectedProcessOutput();
    }
    if (m_section == DeckSection::SystemInfo && m_sysInfoTab == 4 && m_dmesgText.empty()) {
        RefreshDmesg();
    }
}

void DeckWorkbench::HandleGlobalShortcuts(guikit::Context& ui) {
    const auto mods = ui.GetKeyModifiers();
    const bool anyModal = m_powerModalOpen || m_shortcutModalOpen || m_mkdirModalOpen ||
                          m_renameModalOpen || m_deleteModalOpen || m_rollbackModalOpen;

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
        for (usize i = 0u; i < m_runningAppCount; ++i) {
            if (m_runningApps[i].app_id == m_activeUiAppId) {
                m_runningApps[i].fullscreen = !m_runningApps[i].fullscreen;
                break;
            }
        }
        return;
    }
    if (anyModal) return;

    if (ui.IsKeyPressed(guikit::Key::F1)) SetSection(DeckSection::Shortcuts);
    else if (ui.IsKeyPressed(guikit::Key::F2)) SetSection(DeckSection::Commander);
    else if (ui.IsKeyPressed(guikit::Key::F3) && m_section != DeckSection::Commander) SetSection(DeckSection::Console);
    else if (ui.IsKeyPressed(guikit::Key::F4)) SetSection(DeckSection::Processes);
    else if (ui.IsKeyPressed(guikit::Key::F5) && m_section != DeckSection::Commander) SetSection(DeckSection::SystemInfo);
    else if (ui.IsKeyPressed(guikit::Key::F9)) SetSection(DeckSection::Settings);
    else if (ui.IsKeyPressed(guikit::Key::F10)) m_powerModalOpen = true;
}

void DeckWorkbench::RenderShortcuts(guikit::Context& ui) {
    using namespace guikit;
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Heading(ui, HeadingOptions{.label = "Quick Launch Shortcuts", .level = HeadingLevel::H2, .width = AxisSize::Fit()});
        Tag(ui, "/data/etc/shortcuts.cfg", TagOptions{.variant = UiVariant::Default});
        Spacer(ui);
        if (Button(ui, ButtonOptions{.text = "Add Shortcut", .icon = Icon::Plus(), .variant = UiVariant::Primary}).clicked) {
            DeckShortcut blank{};
            blank.kind = DeckShortcutKind::App;
            blank.target.assign("/data/apps/");
            blank.cwd.assign("/data/apps");
            OpenShortcutEditor(-1, blank);
        }
        if (Button(ui, ButtonOptions{.text = "Reset Defaults", .style = ButtonStyle::Ghost}).clicked) {
            BuildDefaultShortcuts(m_shortcuts);
            SaveShortcuts();
            SetStatus("Shortcuts reset to defaults", false);
        }
    }

    {
        auto sc = ScrollArea(ui, ScrollAreaOptions{.gap = 10.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
        {
            auto grid = Wrap(ui, WrapOptions{.gap = 12.0f, .runGap = 12.0f, .width = SizeMode::Stretch, .height = SizeMode::Fit});
            i32 removeIdx = -1;
            for (usize i = 0u; i < m_shortcuts.size(); ++i) {
                const auto& s = m_shortcuts[i];
                auto card = Card(ui, CardOptions{
                    .gap = 8.0f,
                    .padding = Padding::All(14.0f),
                    .width = AxisSize::Fixed(276.0f),
                    .height = SizeMode::Fit,
                    .surface = SurfaceRole::Raised
                });
                {
                    auto top = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                    Tag(ui, kind_to_badge(s.kind), TagOptions{.variant = kind_to_variant(s.kind)});
                    Text(ui, s.title.as_ref(), TextOptions{.role = TextRole::TitleSmall});
                }
                Text(ui, s.target.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
                {
                    auto acts = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                    const StringRef launchLabel = (s.kind == DeckShortcutKind::Folder) ? "Open" :
                                                  (s.kind == DeckShortcutKind::Driver) ? "Load" : "Launch";
                    if (Button(ui, ButtonOptions{
                        .text = launchLabel,
                        .icon = (s.kind == DeckShortcutKind::Folder) ? Icon::Folder() : Icon::Play(),
                        .size = UiSize::Sm,
                        .variant = UiVariant::Primary
                    }).clicked) {
                        LaunchShortcutAt(i);
                    }
                    if (Button(ui, ButtonOptions{.text = "Edit", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                        OpenShortcutEditor(as<i32>(i), s);
                    }
                    Spacer(ui);
                    if (Button(ui, ButtonOptions{.icon = Icon::Trash(), .tooltip = "Unpin shortcut", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                        removeIdx = as<i32>(i);
                    }
                }
            }
            if (removeIdx >= 0 && as<usize>(removeIdx) < m_shortcuts.size()) {
                m_shortcuts.erase(as<usize>(removeIdx));
                SaveShortcuts();
                SetStatus("Shortcut removed", false);
            }
        }
    }

    if (!m_lastLaunchTitle.empty()) {
        auto last = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Sunken});
        {
            auto lhdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, m_lastLaunchError ? "ERROR" : "LAST", TagOptions{.variant = m_lastLaunchError ? UiVariant::Danger : UiVariant::Success});
            Text(ui, m_lastLaunchTitle.as_ref(), TextOptions{.role = TextRole::LabelMedium});
            Spacer(ui);
            if (Button(ui, ButtonOptions{.text = "Processes", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                SetSection(DeckSection::Processes);
            }
            if (Button(ui, ButtonOptions{.text = "Console", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                SetSection(DeckSection::Console);
            }
        }
        Text(ui, m_lastLaunchOutput.as_ref(), TextOptions{.role = TextRole::CodeSmall});
    }

    // Add / Edit Shortcut Modal
    if (auto modal = Modal(ui, m_shortcutModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(460.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = (m_shortcutEditIdx >= 0) ? "Edit Shortcut" : "Add Shortcut", .level = HeadingLevel::H3});
        static constexpr StringRef kKindLabels[4] = {"App (*.app)", "Script (*.nk)", "Driver (*.drv)", "Folder"};
        Select(ui, m_shortcutKindIdx, ArrayRef<StringRef>(kKindLabels, 4u), SelectOptions{.placeholder = "Type"});
        InputField(ui, m_shortcutTitleInput, InputFieldOptions{.placeholder = "Title (e.g. Spectrum Monitor)"});
        InputField(ui, m_shortcutTargetInput, InputFieldOptions{.placeholder = "Path (e.g. /data/scripts/spectrum.nk)"});
        InputField(ui, m_shortcutArgsInput, InputFieldOptions{.placeholder = "Arguments (optional)"});
        InputField(ui, m_shortcutCwdInput, InputFieldOptions{.placeholder = "Working directory (optional)"});
        {
            auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) {
                modal.Close();
            }
            if (Button(ui, ButtonOptions{.text = "Save", .variant = UiVariant::Primary}).clicked) {
                if (!trim_ws(m_shortcutTitleInput.as_ref()).empty() && !trim_ws(m_shortcutTargetInput.as_ref()).empty()) {
                    DeckShortcut sc{};
                    sc.kind = from_underlying<DeckShortcutKind>(clamp<i32>(m_shortcutKindIdx, 0, 3));
                    sc.title.assign(trim_ws(m_shortcutTitleInput.as_ref()));
                    sc.target.assign(trim_ws(m_shortcutTargetInput.as_ref()));
                    sc.args.assign(trim_ws(m_shortcutArgsInput.as_ref()));
                    sc.cwd.assign(trim_ws(m_shortcutCwdInput.as_ref()));
                    if (m_shortcutEditIdx >= 0 && as<usize>(m_shortcutEditIdx) < m_shortcuts.size()) {
                        m_shortcuts[as<usize>(m_shortcutEditIdx)] = sc;
                    } else {
                        m_shortcuts.push_back(sc);
                    }
                    SaveShortcuts();
                    SetStatus("Shortcut saved", false);
                    modal.Close();
                }
            }
        }
    }
}

void DeckWorkbench::RenderCommander(guikit::Context& ui) {
    using namespace guikit;
    // Bookmark & action toolbar
    {
        auto tb = Wrap(ui, WrapOptions{.gap = 6.0f, .runGap = 6.0f, .width = SizeMode::Stretch, .height = SizeMode::Fit});
        auto bmBtn = [&](StringRef label, StringRef path) {
            if (Button(ui, ButtonOptions{.text = label, .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
                SetCommanderPanePath(m_activePane, path);
            }
        };
        bmBtn("/", "/");
        bmBtn("/data", "/data");
        bmBtn("Apps", "/data/apps");
        bmBtn("Scripts", "/data/scripts");
        bmBtn("Drivers", "/data/drivers");
        bmBtn("Packages", "/data/numkit/packages");
        bmBtn("/boot", "/boot");
        bmBtn("EFI", "/boot/EFI/BOOT");

        if (Button(ui, ButtonOptions{.text = "Open/Run", .icon = Icon::Play(), .size = UiSize::Sm, .variant = UiVariant::Primary}).clicked) {
            const i32 sel = m_panes[m_activePane].tableState.selectedRow;
            if (sel >= 0) ActivateCommanderEntry(m_activePane, as<usize>(sel));
        }
        if (Button(ui, ButtonOptions{.text = m_quickView ? "Dual Pane" : "Quick View", .icon = Icon::Eye(), .active = m_quickView, .size = UiSize::Sm}).clicked) {
            SetCommanderQuickView(!m_quickView);
        }
        if (Button(ui, ButtonOptions{.text = "Pin", .icon = Icon::Flash(), .size = UiSize::Sm}).clicked) {
            PinCommanderSelection();
        }
        if (Button(ui, ButtonOptions{.text = "Copy", .icon = Icon::Copy(), .size = UiSize::Sm}).clicked) {
            const usize srcIdx = m_activePane;
            const usize dstIdx = 1u - m_activePane;
            const i32 sel = m_panes[srcIdx].tableState.selectedRow;
            if (sel >= 0 && as<usize>(sel) < m_panes[srcIdx].entries.size()) {
                const auto& e = m_panes[srcIdx].entries[as<usize>(sel)];
                if (!e.is_dir) {
                    const String sp = join_vfs_path(m_panes[srcIdx].path.as_ref(), e.name.as_ref());
                    const String dp = join_vfs_path(m_panes[dstIdx].path.as_ref(), e.name.as_ref());
                    const Error ce = m_backend.copyFile(sp.as_ref(), dp.as_ref());
                    if (ce.is_ok()) {
                        ReloadCommanderPane(dstIdx);
                        SetStatus("File copied to opposite pane", false);
                    } else {
                        SetStatus("Copy failed (check RW mount / path)", true);
                    }
                }
            }
        }
        if (Button(ui, ButtonOptions{.text = "Mkdir", .icon = Icon::Plus(), .size = UiSize::Sm}).clicked) {
            m_mkdirNameInput.clear();
            m_mkdirModalOpen = true;
        }
        if (Button(ui, ButtonOptions{.text = "Rename", .icon = Icon::Edit(), .size = UiSize::Sm}).clicked) {
            const auto& p = m_panes[m_activePane];
            const i32 sel = p.tableState.selectedRow;
            if (sel >= 0 && as<usize>(sel) < p.entries.size()) {
                m_renameOldPath = join_vfs_path(p.path.as_ref(), p.entries[as<usize>(sel)].name.as_ref());
                m_renameNewInput.assign(p.entries[as<usize>(sel)].name.as_ref());
                m_renameModalOpen = true;
            }
        }
        if (Button(ui, ButtonOptions{.text = "Delete", .icon = Icon::Trash(), .size = UiSize::Sm, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            const auto& p = m_panes[m_activePane];
            const i32 sel = p.tableState.selectedRow;
            if (sel >= 0 && as<usize>(sel) < p.entries.size()) {
                m_deleteTargetName.assign(p.entries[as<usize>(sel)].name.as_ref());
                m_deleteTargetPath = join_vfs_path(p.path.as_ref(), m_deleteTargetName.as_ref());
                m_deleteModalOpen = true;
            }
        }
        if (Button(ui, ButtonOptions{.icon = Icon::Refresh(), .tooltip = "Refresh panes", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            ReloadCommanderPane(0u);
            ReloadCommanderPane(1u);
            if (m_quickView) UpdateQuickView();
        }
    }

    auto renderPane = [&](usize paneIdx) {
        auto& pane = m_panes[paneIdx];
        const bool isActive = (m_activePane == paneIdx);
        auto card = Card(ui, CardOptions{
            .gap = 8.0f,
            .padding = Padding::All(10.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
            .surface = isActive ? SurfaceRole::Raised : SurfaceRole::Flat,
            .active = isActive
        });
        Text(ui, (paneIdx == 0u) ? "Left Pane" : "Right Pane", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
        {
            auto pr = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.icon = Icon::ArrowUp(), .tooltip = "Parent directory", .size = UiSize::Sm}).clicked) {
                const String par = parent_vfs_path(pane.path.as_ref());
                SetCommanderPanePath(paneIdx, par.as_ref());
                m_activePane = paneIdx;
            }
            const auto inp = InputField(ui, pane.pathInput, InputFieldOptions{.placeholder = "/data", .size = UiSize::Sm});
            if (inp.submitted) {
                SetCommanderPanePath(paneIdx, trim_ws(pane.pathInput.as_ref()));
                m_activePane = paneIdx;
            }
            Tag(ui, is_rw_path(pane.path.as_ref()) ? "RW" : "RO",
                TagOptions{.variant = is_rw_path(pane.path.as_ref()) ? UiVariant::Success : UiVariant::Warning});
        }
        if (!pane.errorMsg.empty()) {
            Text(ui, pane.errorMsg.as_ref(), TextOptions{.variant = UiVariant::Danger});
        }
        static constexpr TableColumn kCols[3] = {
            TableColumn{.title = "Name", .flex = 2.6f, .minWidth = 120.0f},
            TableColumn{.title = "Type", .width = 68.0f, .minWidth = 56.0f, .align = Alignment::Center},
            TableColumn{.title = "Size", .width = 96.0f, .minWidth = 72.0f, .align = Alignment::End},
        };
        auto tbl = Table(ui, pane.tableState, ArrayRef<TableColumn>(kCols, 3u), TableOptions{
            .totalRows = pane.entries.size(),
            .emptyText = "(empty directory)",
            .size = UiSize::Sm,
            .height = SizeMode::Stretch,
        });
        if (tbl.SelectionChanged()) {
            m_activePane = paneIdx;
            if (m_quickView) UpdateQuickView();
        }
        while (auto row = tbl.NextRow()) {
            const auto& e = pane.entries[row.Index()];
            char szBuf[40]{};
            tbl.TextCell(e.is_dir ? StringRef(e.name.as_ref()) : StringRef(e.name.as_ref()));
            tbl.TextCell(classify_entry_kind(e));
            tbl.TextCell(e.is_dir ? StringRef("<DIR>") : format_bytes_short(e.size, szBuf, sizeof(szBuf)));
        }
        if (tbl.DoubleClickedRow() >= 0) {
            m_activePane = paneIdx;
            ActivateCommanderEntry(paneIdx, as<usize>(tbl.DoubleClickedRow()));
        }
    };

    {
        auto split = SplitView(ui, m_commanderSplit, SplitViewOptions{
            .orientation = Orientation::Horizontal,
            .defaultRatio = 0.5f,
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
        });
        {
            auto p0 = split.First();
            if (m_quickView && m_activePane == 1u) {
                auto qcard = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(10.0f), .height = SizeMode::Stretch, .surface = SurfaceRole::Sunken});
                Text(ui, "Quick View", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
                Text(ui, m_quickViewPath.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Info});
                TextArea(ui, StringRef(m_quickViewText.as_ref()), TextAreaOptions{.readOnly = true, .showLineNumbers = true, .wordWrap = false, .height = SizeMode::Stretch});
            } else {
                renderPane(0u);
            }
        }
        {
            auto p1 = split.Second();
            if (m_quickView && m_activePane == 0u) {
                auto qcard = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(10.0f), .height = SizeMode::Stretch, .surface = SurfaceRole::Sunken});
                Text(ui, "Quick View", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
                Text(ui, m_quickViewPath.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Info});
                TextArea(ui, StringRef(m_quickViewText.as_ref()), TextAreaOptions{.readOnly = true, .showLineNumbers = true, .wordWrap = false, .height = SizeMode::Stretch});
            } else {
                renderPane(1u);
            }
        }
    }

    // Commander Modals
    if (auto modal = Modal(ui, m_mkdirModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(380.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Create Directory", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_mkdirNameInput, InputFieldOptions{.placeholder = "Folder name"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Create", .variant = UiVariant::Primary}).clicked || inp.submitted) && !trim_ws(m_mkdirNameInput.as_ref()).empty()) {
            const String full = join_vfs_path(m_panes[m_activePane].path.as_ref(), trim_ws(m_mkdirNameInput.as_ref()));
            const Error e = m_backend.makeDir(full.as_ref());
            if (e.is_ok()) { ReloadCommanderPane(m_activePane); SetStatus("Directory created", false); }
            else SetStatus("mkdir failed", true);
            modal.Close();
        }
    }
    if (auto modal = Modal(ui, m_renameModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(400.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Rename Entry", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_renameNewInput, InputFieldOptions{.placeholder = "New name"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Rename", .variant = UiVariant::Primary}).clicked || inp.submitted) && !trim_ws(m_renameNewInput.as_ref()).empty()) {
            const String newPath = join_vfs_path(parent_vfs_path(m_renameOldPath.as_ref()).as_ref(), trim_ws(m_renameNewInput.as_ref()));
            const Error e = m_backend.renamePath(m_renameOldPath.as_ref(), newPath.as_ref());
            if (e.is_ok()) { ReloadCommanderPane(m_activePane); SetStatus("Entry renamed", false); }
            else SetStatus("Rename failed", true);
            modal.Close();
        }
    }
    if (auto modal = Modal(ui, m_deleteModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(400.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Confirm Delete", .level = HeadingLevel::H3});
        Text(ui, m_deleteTargetPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if (Button(ui, ButtonOptions{.text = "Delete", .variant = UiVariant::Danger}).clicked) {
            const Error e = m_backend.removePath(m_deleteTargetPath.as_ref());
            if (e.is_ok()) { ReloadCommanderPane(m_activePane); SetStatus("Deleted entry", false); }
            else SetStatus("Delete failed", true);
            modal.Close();
        }
    }
}

void DeckWorkbench::RenderConsole(guikit::Context& ui) {
    using namespace guikit;
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Heading(ui, HeadingOptions{.label = "NumKit Console", .level = HeadingLevel::H2, .width = AxisSize::Fit()});
        Tag(ui, m_snap.nk_available ? "nk_lang VM ready" : "nk.app pending",
            TagOptions{.variant = m_snap.nk_available ? UiVariant::Success : UiVariant::Warning});
        Tag(ui, "/data/numkit/packages", TagOptions{.variant = UiVariant::Default});
        Spacer(ui);
        if (!m_consolePendingInput.empty()) {
            if (Button(ui, ButtonOptions{.text = "Cancel Multi-line", .icon = Icon::Close(), .size = UiSize::Sm, .style = ButtonStyle::Soft, .variant = UiVariant::Warning}).clicked) {
                m_consolePendingInput.clear();
                m_consoleBuf.AppendInfo("Multi-line input cancelled.");
            }
        }
        if (Button(ui, ButtonOptions{.text = "Reset Session", .icon = Icon::Refresh(), .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            m_consolePendingInput.clear();
            m_backend.resetNkRepl();
            m_consoleBuf.AppendInfo("NumKit REPL session reset.");
        }
        if (Button(ui, ButtonOptions{.text = "Clear", .icon = Icon::Trash(), .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            m_consolePendingInput.clear();
            m_consoleBuf.Clear();
        }
    }

    ConsoleOptions copts{};
    copts.prompt = m_consolePendingInput.empty() ? "nk> " : "...> ";
    copts.autoEchoCommand = false;
    copts.multilineMode = ConsoleMultilineMode::SingleLine;
    copts.wordWrap = true;
    copts.width = SizeMode::Stretch;
    copts.height = SizeMode::Stretch;
    const auto cres = Console(ui, m_consoleBuf, copts);
    if (cres.submitted && !cres.submittedCommand.empty()) {
        SubmitConsoleLine(cres.submittedCommand);
    }
}

void DeckWorkbench::RenderProcesses(guikit::Context& ui) {
    using namespace guikit;
    char buf[128]{};
    usize runningCount = 0u;
    for (usize i = 0u; i < m_snap.processes.size(); ++i) {
        if (!m_snap.processes[i].exited) ++runningCount;
    }

    // Top telemetry cards
    {
        auto row = Row(ui, RowOptions{.gap = 10.0f, .height = AxisSize::Fit()});
        {
            auto c1 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Physical Memory", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            char b1[40]{}, b2[40]{};
            Text(ui, format_buf(buf, "{} / {}", format_bytes_short(m_snap.used_ram_bytes, b1, sizeof(b1)),
                                format_bytes_short(m_snap.total_ram_bytes, b2, sizeof(b2))),
                 TextOptions{.role = TextRole::TitleSmall});
            const f64 ratio = (m_snap.total_ram_bytes > 0u)
                ? (as<f64>(m_snap.used_ram_bytes) / as<f64>(m_snap.total_ram_bytes))
                : 0.0;
            ProgressBar(ui, ratio * 100.0, 0.0, 100.0, ProgressBarOptions{.multiZoneColor = true, .size = UiSize::Sm});
        }
        {
            auto c2 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Ring-3 Processes", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, format_buf(buf, "{} running / {} tracked", runningCount, m_snap.processes.size()),
                 TextOptions{.role = TextRole::TitleSmall});
            if (Button(ui, ButtonOptions{.text = "Clear Finished", .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
                m_backend.clearFinishedProcesses();
                m_forceSnapshot = true;
            }
        }
        {
            auto c3 = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "SMP Scheduler", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, format_buf(buf, "{} CPUs · {} threads", m_snap.online_cpus, m_snap.active_threads),
                 TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "Context switches: {}", m_snap.context_switches),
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
                        const bool ok = m_backend.killProcess(m_selectedPid, msg);
                        SetStatus(msg.as_ref(), !ok);
                        m_forceSnapshot = true;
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
                    .totalRows = m_snap.processes.size(),
                    .emptyText = "No user processes spawned yet. Launch an app from Shortcuts or Commander.",
                    .size = UiSize::Sm,
                    .height = SizeMode::Stretch,
                });
                if (tbl.SelectionChanged() && tbl.SelectedRow() >= 0 && as<usize>(tbl.SelectedRow()) < m_snap.processes.size()) {
                    m_selectedPid = m_snap.processes[as<usize>(tbl.SelectedRow())].pid;
                    RefreshSelectedProcessOutput();
                }
                while (auto r = tbl.NextRow()) {
                    const auto& pr = m_snap.processes[r.Index()];
                    char bPid[24]{}, bSt[32]{}, bEl[32]{}, bMem[32]{};
                    tbl.TextCell(format_buf(bPid, "{}", pr.pid));
                    tbl.TextCell(pr.name.as_ref());
                    tbl.TextCell(pr.exited ? format_buf(bSt, "Exit {}", pr.exit_code)
                                           : (pr.kill_requested ? StringRef("Stopping") : StringRef("Running")));
                    tbl.TextCell(format_buf(bEl, "{} ms", pr.elapsed_ms));
                    tbl.TextCell(format_bytes_short(as<u64>(pr.mapped_pages) * 4096ULL, bMem, sizeof(bMem)));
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
                    .totalRows = m_snap.threads.size(),
                    .emptyText = "No thread snapshot available.",
                    .size = UiSize::Sm,
                    .height = SizeMode::Stretch,
                });
                while (auto r = tbl.NextRow()) {
                    const auto& t = m_snap.threads[r.Index()];
                    char bTid[24]{}, bStk[32]{}, bPid[24]{};
                    tbl.TextCell(format_buf(bTid, "{}", t.tid));
                    tbl.TextCell(t.name.as_ref());
                    tbl.TextCell(t.state.as_ref());
                    tbl.TextCell(t.priority.as_ref());
                    tbl.TextCell(format_bytes_short(as<u64>(t.stack_pages) * 4096ULL, bStk, sizeof(bStk)));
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

void DeckWorkbench::RenderSystemInfo(guikit::Context& ui) {
    using namespace guikit;
    char buf[128]{};
    // 4 summary cards
    {
        auto row = Row(ui, RowOptions{.gap = 10.0f, .height = AxisSize::Fit()});
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "CPU & Thermal", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            char tBuf[40]{};
            Text(ui, (m_snap.cpu_temp_c >= 0) ? format_buf(buf, "{} C · {} CPUs", m_snap.cpu_temp_c, m_snap.online_cpus)
                                              : format_buf(buf, "{} CPUs", m_snap.online_cpus),
                 TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "Uptime: {}", format_uptime_short(m_snap.uptime_ms, tBuf, sizeof(tBuf))),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Display & GPU", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, m_snap.gpu_name.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "{} x {} ({})", m_snap.fb_width, m_snap.fb_height, m_snap.arch.as_ref()),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Network", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, m_snap.ip_addr.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "{} · {}", m_snap.nic_name.as_ref(), m_snap.net_up ? "UP" : "DOWN"),
                 TextOptions{.role = TextRole::CodeSmall, .variant = m_snap.net_up ? UiVariant::Success : UiVariant::Warning});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Audio & Power", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, m_snap.audio_name.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, (m_snap.battery_pct >= 0)
                         ? format_buf(buf, "BAT {}% · {}", m_snap.battery_pct, m_snap.ac_online ? "AC" : "DC")
                         : StringRef(m_snap.ac_online ? "AC Power" : "Battery"),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
    }

    if (auto bar = TabBar(ui, m_sysInfoTab, TabBarOptions{.style = TabBarStyle::Underline})) {
        if (auto tab = bar.Tab("Storage & Write-Protection")) {
            static constexpr TableColumn kCols[5] = {
                TableColumn{.title = "Device", .flex = 2.0f, .minWidth = 140.0f},
                TableColumn{.title = "Capacity", .width = 110.0f, .minWidth = 90.0f, .align = Alignment::End},
                TableColumn{.title = "Type", .width = 120.0f, .minWidth = 96.0f, .align = Alignment::Center},
                TableColumn{.title = "Protection", .width = 150.0f, .minWidth = 120.0f, .align = Alignment::Center},
                TableColumn{.title = "Mounts", .flex = 1.2f, .minWidth = 100.0f},
            };
            auto tbl = Table(ui, m_diskTableState, ArrayRef<TableColumn>(kCols, 5u), TableOptions{
                .totalRows = m_snap.disks.size(),
                .emptyText = "No block devices registered.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& d = m_snap.disks[r.Index()];
                char capBuf[40]{};
                FixedString<48> mnts{};
                if (d.mounted_boot) mnts.append("/boot ");
                if (d.mounted_data) mnts.append("/data");
                tbl.TextCell(d.name.as_ref());
                tbl.TextCell(format_bytes_short(d.block_count * as<u64>(d.block_size), capBuf, sizeof(capBuf)));
                tbl.TextCell(d.removable ? "REMOVABLE" : "FIXED SSD");
                tbl.TextCell(d.write_protected ? "WRITE-PROTECTED" : "READ-WRITE");
                tbl.TextCell(mnts.empty() ? StringRef("-") : mnts.as_ref());
            }
        }
        if (auto tab = bar.Tab("Drivers (*.drv)")) {
            static constexpr TableColumn kCols[4] = {
                TableColumn{.title = "Name", .flex = 1.5f, .minWidth = 120.0f},
                TableColumn{.title = "Path", .flex = 2.5f, .minWidth = 180.0f},
                TableColumn{.title = "Pages", .width = 90.0f, .minWidth = 72.0f, .align = Alignment::End},
                TableColumn{.title = "Refs", .width = 80.0f, .minWidth = 64.0f, .align = Alignment::End},
            };
            auto tbl = Table(ui, m_drvTableState, ArrayRef<TableColumn>(kCols, 4u), TableOptions{
                .totalRows = m_snap.drivers.size(),
                .emptyText = "No signed .drv modules loaded.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& m = m_snap.drivers[r.Index()];
                char bP[24]{}, bR[24]{};
                tbl.TextCell(m.name.as_ref());
                tbl.TextCell(m.path.as_ref());
                tbl.TextCell(format_buf(bP, "{}", m.mapped_pages));
                tbl.TextCell(format_buf(bR, "{}", m.ref_count));
            }
        }
        if (auto tab = bar.Tab("USB Bus (xHCI)")) {
            auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            {
                auto rHdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                Text(ui, format_buf(buf, "Devices: {} · xHCI IRQs: {}", m_snap.usb_devices.size(), m_snap.usb_irqs),
                     TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
                Spacer(ui);
                if (Button(ui, ButtonOptions{.text = "Rescan USB", .icon = Icon::Refresh(), .size = UiSize::Sm}).clicked) {
                    String msg;
                    const bool ok = m_backend.rescanUsbHotplug(msg);
                    SetStatus(msg.as_ref(), !ok);
                    m_forceSnapshot = true;
                }
            }
            static constexpr TableColumn kCols[5] = {
                TableColumn{.title = "Slot/Port", .width = 96.0f, .minWidth = 80.0f, .align = Alignment::Center},
                TableColumn{.title = "VID:PID", .width = 104.0f, .minWidth = 88.0f, .align = Alignment::Center},
                TableColumn{.title = "Speed", .width = 86.0f, .minWidth = 68.0f, .align = Alignment::Center},
                TableColumn{.title = "Vendor", .flex = 1.3f, .minWidth = 100.0f},
                TableColumn{.title = "Product", .flex = 2.0f, .minWidth = 140.0f},
            };
            auto tbl = Table(ui, m_usbTableState, ArrayRef<TableColumn>(kCols, 5u), TableOptions{
                .totalRows = m_snap.usb_devices.size(),
                .emptyText = "No USB devices enumerated.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& u = m_snap.usb_devices[r.Index()];
                char bSp[32]{}, bId[24]{};
                const StringRef spd = (u.speed >= 4u) ? "SS" : (u.speed == 3u) ? "HS" : (u.speed == 2u) ? "LS" : "FS";
                tbl.TextCell(format_buf(bSp, "s{}/p{}", u.slot_id, u.root_port));
                tbl.TextCell(format_buf(bId, "{:04x}:{:04x}", u.vendor_id, u.product_id));
                tbl.TextCell(spd);
                tbl.TextCell(u.manufacturer.as_ref());
                tbl.TextCell(u.product.as_ref());
            }
        }
        if (auto tab = bar.Tab("PCIe Bus")) {
            static constexpr TableColumn kCols[4] = {
                TableColumn{.title = "BDF", .width = 96.0f, .minWidth = 80.0f, .align = Alignment::Center},
                TableColumn{.title = "VID:PID", .width = 108.0f, .minWidth = 92.0f, .align = Alignment::Center},
                TableColumn{.title = "Class", .width = 92.0f, .minWidth = 76.0f, .align = Alignment::Center},
                TableColumn{.title = "Description", .flex = 2.2f, .minWidth = 160.0f},
            };
            auto tbl = Table(ui, m_pcieTableState, ArrayRef<TableColumn>(kCols, 4u), TableOptions{
                .totalRows = m_snap.pcie_devices.size(),
                .emptyText = "No PCIe devices discovered.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& d = m_snap.pcie_devices[r.Index()];
                char bBdf[24]{}, bId[24]{}, bCls[24]{};
                tbl.TextCell(format_buf(bBdf, "{:02x}:{:02x}.{:x}", d.bus, d.device, d.function));
                tbl.TextCell(format_buf(bId, "{:04x}:{:04x}", d.vendor_id, d.device_id));
                tbl.TextCell(format_buf(bCls, "{:02x}:{:02x}", d.class_code, d.subclass));
                tbl.TextCell(ClassifyPcieClass(d.class_code, d.subclass));
            }
        }
        if (auto tab = bar.Tab("Kernel Log (dmesg)")) {
            auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            {
                auto rHdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                Text(ui, "Live ring-buffer boot and driver diagnostics", TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
                Spacer(ui);
                if (Button(ui, ButtonOptions{.text = "Refresh Log", .icon = Icon::Refresh(), .size = UiSize::Sm}).clicked) {
                    RefreshDmesg();
                }
            }
            TextArea(ui, StringRef(m_dmesgText.as_ref()), TextAreaOptions{.readOnly = true, .showLineNumbers = true, .wordWrap = true, .height = SizeMode::Stretch});
        }
    }
}

void DeckWorkbench::RenderSettings(guikit::Context& ui, guikit::MainWindow* win) {
    using namespace guikit;
    char buf[192]{};
    Heading(ui, HeadingOptions{.label = "System Settings", .level = HeadingLevel::H2});

    auto sc = ScrollArea(ui, ScrollAreaOptions{.gap = 12.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    // 1. Network card
    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "Network (IPv4)", .level = HeadingLevel::H4});
        {
            auto infoRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, m_snap.net_up ? "LINK UP" : "LINK DOWN", TagOptions{.variant = m_snap.net_up ? UiVariant::Success : UiVariant::Warning});
            Text(ui, format_buf(buf, "NIC: {}   MAC: {}   Endpoint: {}", m_snap.nic_name.as_ref(), m_snap.mac_addr.as_ref(), m_snap.net_endpoint.as_ref()),
                 TextOptions{.role = TextRole::CodeSmall});
        }
        {
            auto editRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            InputField(ui, m_ipInput, InputFieldOptions{.placeholder = "192.168.1.77/24 or dhcp", .width = AxisSize::Fixed(260.0f)});
            if (Button(ui, ButtonOptions{.text = "Apply IPv4", .variant = UiVariant::Primary}).clicked) {
                String msg;
                const bool ok = m_backend.applyNetworkIpv4(trim_ws(m_ipInput.as_ref()), msg);
                SetStatus(msg.as_ref(), !ok);
                m_forceSnapshot = true;
            }
            if (Button(ui, ButtonOptions{.text = "Use DHCP", .style = ButtonStyle::Soft}).clicked) {
                String msg;
                const bool ok = m_backend.applyNetworkIpv4("dhcp", msg);
                SetStatus(msg.as_ref(), !ok);
                m_forceSnapshot = true;
            }
        }
    }

    // 2. UEFI Boot & Atomic OTA card
    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "UEFI Boot & Atomic OTA", .level = HeadingLevel::H4});
        {
            auto bnRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, m_snap.bootnext_supported ? "EFI_RT READY" : "NO EFI_RT", TagOptions{.variant = m_snap.bootnext_supported ? UiVariant::Success : UiVariant::Warning});
            Text(ui, format_buf(buf, "BootCurrent: 0x{:04x} (valid={})   BootNext: 0x{:04x} (armed={})",
                                m_snap.boot_current, m_snap.has_boot_current ? "yes" : "no",
                                m_snap.boot_next, m_snap.has_boot_next ? "yes" : "no"),
                 TextOptions{.role = TextRole::CodeSmall});
        }
        {
            auto btnRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Arm BootNext (Self)", .variant = UiVariant::Primary}).clicked) {
                String msg;
                const bool ok = m_backend.armBootNext(msg);
                SetStatus(msg.as_ref(), !ok);
                m_forceSnapshot = true;
            }
            if (Button(ui, ButtonOptions{.text = "Clear BootNext", .style = ButtonStyle::Soft}).clicked) {
                String msg;
                const bool ok = m_backend.clearBootNext(msg);
                SetStatus(msg.as_ref(), !ok);
                m_forceSnapshot = true;
            }
        }
        Separator(ui);
        char s1[40]{}, s2[40]{};
        Text(ui, format_buf(buf, "/boot/EFI/BOOT/BOOTX64.EFI: {}   |   BOOTX64.EFI.BAK: {}",
                            m_snap.ota_efi_present ? format_bytes_short(m_snap.ota_efi_bytes, s1, sizeof(s1)) : StringRef("missing"),
                            m_snap.ota_bak_present ? format_bytes_short(m_snap.ota_bak_bytes, s2, sizeof(s2)) : StringRef("missing")),
             TextOptions{.role = TextRole::CodeSmall});
        if (Button(ui, ButtonOptions{.text = "Rollback to BOOTX64.EFI.BAK", .disabled = !m_snap.ota_bak_present, .style = ButtonStyle::Soft, .variant = UiVariant::Warning}).clicked) {
            m_rollbackModalOpen = true;
        }
    }

    // 3. Appearance card
    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "Appearance & Display", .level = HeadingLevel::H4});
        {
            auto row1 = Row(ui, RowOptions{.gap = 12.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Text(ui, "Theme Preset", TextOptions{.role = TextRole::LabelMedium});
            if (Select(ui, m_themePresetIdx, ArrayRef<StringRef>(kThemePresetNames.data(), kThemePresetNames.size()),
                       SelectOptions{.width = AxisSize::Fixed(240.0f)}).changed) {
                SaveUiConfig(win);
                SetStatus("Theme updated", false);
            }
            Text(ui, "UI Scale", TextOptions{.role = TextRole::LabelMedium});
            if (Select(ui, m_uiScaleIdx, ArrayRef<StringRef>(MainWindow::kScaleLabels.data(), MainWindow::kScaleLabels.size()),
                       SelectOptions{.width = AxisSize::Fixed(120.0f)}).changed) {
                SaveUiConfig(win);
                SetStatus("UI scale updated", false);
            }
        }
    }

    if (auto modal = Modal(ui, m_rollbackModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(420.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Confirm OTA Rollback", .level = HeadingLevel::H3});
        Text(ui, "Restore /boot/EFI/BOOT/BOOTX64.EFI.BAK over the active BOOTX64.EFI image (PE32+ verified).");
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if (Button(ui, ButtonOptions{.text = "Rollback", .variant = UiVariant::Warning}).clicked) {
            String msg;
            const bool ok = m_backend.rollbackOtaEfi(msg);
            SetStatus(msg.as_ref(), !ok);
            m_forceSnapshot = true;
            modal.Close();
        }
    }
}

void DeckWorkbench::RenderRunningAppView(guikit::Context& ui) {
    using namespace guikit;
    DeckRunningUiAppInfo* activeInfo = nullptr;
    for (usize i = 0u; i < m_runningAppCount; ++i) {
        if (m_runningApps[i].app_id == m_activeUiAppId) {
            activeInfo = &m_runningApps[i];
            break;
        }
    }
    if (!activeInfo) {
        ReturnFromRunningApp();
        return;
    }

    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Tag(ui, "APP", TagOptions{.variant = UiVariant::Info});
        Heading(ui, HeadingOptions{.label = activeInfo->title.as_ref(), .level = HeadingLevel::H3, .width = AxisSize::Fit()});
        Text(ui, activeInfo->source_path.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        Spacer(ui);
        if (Button(ui, ButtonOptions{.text = "Shell (Ctrl+Esc)", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            ReturnFromRunningApp();
            return;
        }
        if (Button(ui, ButtonOptions{.text = activeInfo->fullscreen ? "Exit Fullscreen" : "Fullscreen (F11)", .icon = activeInfo->fullscreen ? Icon::Collapse() : Icon::Expand(), .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
            activeInfo->fullscreen = !activeInfo->fullscreen;
        }
        if (Button(ui, ButtonOptions{.text = "Close", .icon = Icon::Close(), .size = UiSize::Sm, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            const u64 cid = activeInfo->app_id;
            m_backend.closeRunningUiApp(cid);
            SyncRunningAppsList();
            return;
        }
    }

    auto body = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    m_backend.renderRunningUiApp(activeInfo->app_id, ui);
}

void DeckWorkbench::RenderPowerModal(guikit::Context& ui, guikit::MainWindow* win) {
    using namespace guikit;
    if (auto modal = Modal(ui, m_powerModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 12.0f, .padding = Padding::All(20.0f), .width = AxisSize::Fixed(480.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Power & Boot", .level = HeadingLevel::H2});
        Text(ui, "Normal boot never modifies BIOS/NVRAM variables.",
             TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        if (Button(ui, ButtonOptions{.text = "Reboot into cmdeck (Arm BootNext)", .icon = Icon::Refresh(), .width = SizeMode::Stretch, .variant = UiVariant::Primary}).clicked) {
            m_pendingPower = DeckPowerAction::RebootSelf;
            m_backend.requestPowerAction(DeckPowerAction::RebootSelf);
            SetStatus("Rebooting into cmdeck...", false);
            modal.Close();
        }
        if (Button(ui, ButtonOptions{.text = "Boot Host OS / Windows", .icon = Icon::ExternalLink(), .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_pendingPower = DeckPowerAction::RebootHost;
            m_backend.requestPowerAction(DeckPowerAction::RebootHost);
            SetStatus("Rebooting into default host OS...", false);
            modal.Close();
        }
        if (Button(ui, ButtonOptions{.text = "Power Off", .icon = Icon::Stop(), .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            m_pendingPower = DeckPowerAction::PowerOff;
            m_backend.requestPowerAction(DeckPowerAction::PowerOff);
            SetStatus("Powering off...", false);
            modal.Close();
        }
        if (m_backend.isHostPreview()) {
            if (Button(ui, ButtonOptions{.text = "Exit Desktop Preview", .width = SizeMode::Stretch, .style = ButtonStyle::Outline}).clicked) {
                m_pendingPower = DeckPowerAction::ExitPreview;
                m_backend.requestPowerAction(DeckPowerAction::ExitPreview);
                if (win) win->Close();
                modal.Close();
            }
        }
        if (Button(ui, ButtonOptions{.text = "Cancel", .width = SizeMode::Stretch, .style = ButtonStyle::Ghost}).clicked) {
            modal.Close();
        }
    }
}

void DeckWorkbench::RenderStatusBar(guikit::Context& ui) {
    using namespace guikit;
    char buf[96]{};
    usize runningProcs = 0u;
    for (usize i = 0u; i < m_snap.processes.size(); ++i) {
        if (!m_snap.processes[i].exited) ++runningProcs;
    }

    auto sb = StatusBar(ui, StatusBarOptions{.style = StatusBarStyle::Surface});
    sb.Segment(StatusItemOptions{.text = format_buf(buf, "cmdeck {}", m_snap.arch.as_ref()), .priority = 2});
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = (m_snap.boot_mounted && m_snap.data_mounted) ? "/boot /data" :
                (m_snap.data_mounted ? "/data" : (m_snap.boot_mounted ? "/boot" : "NO DISK")),
        .dotColor = (m_snap.boot_mounted && m_snap.data_mounted) ? Color::Hex(0x22C55E) : Color::Hex(0xF59E0B),
        .tooltip = "Storage & mount status (System Info)"
    }).clicked) {
        SetSysInfoTab(0);
        SetSection(DeckSection::SystemInfo);
    }
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = m_snap.net_endpoint.as_ref(),
        .dotColor = m_snap.net_up ? Color::Hex(0x22C55E) : Color::Hex(0xEF4444),
        .tooltip = "Open Network settings"
    }).clicked) {
        SetSection(DeckSection::Settings);
    }
    sb.Separator();
    if (sb.Action(StatusItemOptions{
        .text = format_buf(buf, "Procs: {}", runningProcs),
        .tooltip = "Open Processes manager"
    }).clicked) {
        SetSection(DeckSection::Processes);
    }
    if (m_snap.cpu_temp_c >= 0) {
        sb.Separator();
        if (sb.Action(StatusItemOptions{
            .text = format_buf(buf, "CPU {} C", m_snap.cpu_temp_c),
            .tooltip = "Hardware & thermal telemetry"
        }).clicked) {
            SetSection(DeckSection::SystemInfo);
        }
    }
    sb.Spacer();
    sb.Segment(StatusItemOptions{
        .text = m_statusMsg.as_ref(),
        .color = m_statusIsError ? StateColor{.normal = Color::Hex(0xEF4444)} : StateColor{},
        .priority = -1
    });
    sb.Separator();
    sb.Segment(StatusItemOptions{.text = "Alt+Tab · Ctrl+Esc", .priority = -2});
}

void DeckWorkbench::Render(guikit::Context& ui, guikit::MainWindow* win) {
    using namespace guikit;
    const u64 nowMs = mono_ms_safe();
    if (m_forceSnapshot || (nowMs - m_lastSnapshotMs) >= kSnapshotIntervalMs) {
        RefreshAll(win);
    } else if (m_section == DeckSection::Processes && (nowMs - m_lastProcOutPollMs) >= 150u) {
        m_lastProcOutPollMs = nowMs;
        RefreshSelectedProcessOutput();
    }

    HandleGlobalShortcuts(ui);

    // Check fullscreen UI app override
    if (m_section == DeckSection::RunningApp) {
        for (usize i = 0u; i < m_runningAppCount; ++i) {
            if (m_runningApps[i].app_id == m_activeUiAppId && m_runningApps[i].fullscreen) {
                auto fsRoot = Column(ui, ColumnOptions{.gap = 6.0f, .padding = Padding::All(8.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
                RenderRunningAppView(ui);
                RenderPowerModal(ui, win);
                return;
            }
        }
    }

    usize activeProcCount = 0u;
    for (usize i = 0u; i < m_snap.processes.size(); ++i) {
        if (!m_snap.processes[i].exited) ++activeProcCount;
    }
    char badgeBuf[16]{};
    const StringRef procBadge = (activeProcCount > 0u) ? format_buf(badgeBuf, "{}", activeProcCount) : StringRef{};

    auto root = Column(ui, ColumnOptions{.gap = 0.0f, .padding = Padding::All(0.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    {
        auto mid = Row(ui, RowOptions{.gap = 0.0f, .padding = Padding::All(0.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
        {
            auto bar = ActivityBar(ui, ActivityBarOptions{.side = SidebarSide::Left, .style = ActivityBarStyle::Indicator});
            if (bar.Option(m_section, DeckSection::Shortcuts, ActivityBarItem{.icon = Icon::Flash(), .text = "Shortcuts", .tooltip = "Quick Launch Shortcuts (F1)"}).changed) {
                m_lastOsSection = DeckSection::Shortcuts;
            }
            if (bar.Option(m_section, DeckSection::Commander, ActivityBarItem{.icon = Icon::Folder(), .text = "Commander", .tooltip = "Dual-Pane File Commander (F2)"}).changed) {
                m_lastOsSection = DeckSection::Commander;
            }
            if (bar.Option(m_section, DeckSection::Console, ActivityBarItem{.icon = Icon::RunSection(), .text = "Console", .tooltip = "NumKit REPL Console nk> (F3)"}).changed) {
                m_lastOsSection = DeckSection::Console;
            }
            if (bar.Option(m_section, DeckSection::Processes, ActivityBarItem{.icon = Icon::LineChart(), .text = "Processes", .tooltip = "Processes & Threads (F4)", .badge = procBadge}).changed) {
                m_lastOsSection = DeckSection::Processes;
                m_forceSnapshot = true;
            }
            if (bar.Option(m_section, DeckSection::SystemInfo, ActivityBarItem{.icon = Icon::Info(), .text = "System Info", .tooltip = "Hardware & Telemetry (F5)"}).changed) {
                m_lastOsSection = DeckSection::SystemInfo;
                m_forceSnapshot = true;
            }

            if (m_runningAppCount > 0u) {
                bar.Separator();
                for (usize i = 0u; i < m_runningAppCount; ++i) {
                    const auto& app = m_runningApps[i];
                    char tip[96]{};
                    const bool isCur = (m_section == DeckSection::RunningApp && m_activeUiAppId == app.app_id);
                    if (bar.Action(ActivityBarItem{
                        .text = app.monogram.as_ref(),
                        .tooltip = format_buf(tip, "{} [Running App]", app.title.as_ref()),
                        .active = isCur
                    }).clicked) {
                        OpenUiAppSlot(app.app_id);
                    }
                }
            }

            bar.Spacer();
            if (bar.Option(m_section, DeckSection::Settings, ActivityBarItem{.icon = Icon::Settings(), .text = "Settings", .tooltip = "System Settings (F9)"}).changed) {
                m_lastOsSection = DeckSection::Settings;
            }
            if (bar.Action(ActivityBarItem{.icon = Icon::Stop(), .text = "Power", .tooltip = "Power & Reboot Menu (F10)"}).clicked) {
                m_powerModalOpen = true;
            }
        }

        {
            auto body = Column(ui, ColumnOptions{.gap = 10.0f, .padding = Padding::All(14.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            switch (m_section) {
                case DeckSection::Shortcuts:  RenderShortcuts(ui); break;
                case DeckSection::Commander:  RenderCommander(ui); break;
                case DeckSection::Console:    RenderConsole(ui); break;
                case DeckSection::Processes:  RenderProcesses(ui); break;
                case DeckSection::SystemInfo: RenderSystemInfo(ui); break;
                case DeckSection::Settings:   RenderSettings(ui, win); break;
                case DeckSection::RunningApp: RenderRunningAppView(ui); break;
            }
        }
    }

    RenderStatusBar(ui);
    RenderPowerModal(ui, win);
}

} // namespace cmdeck::shell
