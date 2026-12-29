#include "cmdeck/shell/deck_workbench.hpp"

#include "cmdeck/abi/extensions.h"
#include "guikit/guikit.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/display/progress_bar.hpp"
#include "guikit/fields/address_bar.hpp"
#include "guikit/fields/select.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/layout/scroll_area.hpp"
#include "guikit/layout/split_view.hpp"
#include "guikit/layout/wrap.hpp"
#include "guikit/overlays/context_menu.hpp"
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

[[nodiscard]] char to_ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? as<char>(c + ('a' - 'A')) : c;
}

[[nodiscard]] i32 compare_ascii_icase(StringRef a, StringRef b) noexcept {
    const usize n = (a.size() < b.size()) ? a.size() : b.size();
    for (usize i = 0u; i < n; ++i) {
        const char ca = to_ascii_lower(a[i]);
        const char cb = to_ascii_lower(b[i]);
        if (ca < cb) return -1;
        if (ca > cb) return 1;
    }
    if (a.size() < b.size()) return -1;
    if (a.size() > b.size()) return 1;
    return 0;
}

[[nodiscard]] bool starts_with_icase(StringRef text, StringRef prefix) noexcept {
    if (prefix.size() > text.size()) return false;
    for (usize i = 0u; i < prefix.size(); ++i) {
        if (to_ascii_lower(text[i]) != to_ascii_lower(prefix[i])) return false;
    }
    return true;
}

[[nodiscard]] bool is_hidden_entry_name(StringRef name) noexcept {
    return !name.empty() && name.front() == '.';
}

[[nodiscard]] StringRef format_mtime_utc(i64 mtimeNs, char* buf, usize cap) noexcept {
    if (mtimeNs <= 0) {
        return "-";
    }
    const i64 totalSec = mtimeNs / 1000000000LL;
    i64 days = totalSec / 86400LL;
    i64 remSec = totalSec % 86400LL;
    if (remSec < 0) {
        remSec += 86400LL;
        --days;
    }
    const i64 z = days + 719468LL;
    const i64 era = ((z >= 0) ? z : (z - 146096LL)) / 146097LL;
    const u64 doe = as<u64>(z - era * 146097LL);
    const u64 yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    i64 y = as<i64>(yoe) + era * 400LL;
    const u64 doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    const u64 mp = (5ULL * doy + 2ULL) / 153ULL;
    const u32 d = as<u32>(doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL);
    const u32 m = as<u32>((mp < 10ULL) ? (mp + 3ULL) : (mp - 9ULL));
    if (m <= 2u) {
        ++y;
    }
    const u32 hh = as<u32>(remSec / 3600LL);
    const u32 mm = as<u32>((remSec % 3600LL) / 60LL);
    return format_buf(MutStringRef(buf, cap), "{:04}-{:02}-{:02} {:02}:{:02}", y, m, d, hh, mm);
}

[[nodiscard]] bool compare_dir_entries(
    const DeckDirEntry& a,
    const DeckDirEntry& b,
    CommanderSortKey sortKey,
    bool sortAsc
) noexcept {
    // Directories always stay grouped before files.
    if (a.is_dir != b.is_dir) {
        return a.is_dir;
    }
    i32 cmp = 0;
    switch (sortKey) {
        case CommanderSortKey::DateModified:
            if (a.mtime_ns != b.mtime_ns) {
                cmp = (a.mtime_ns < b.mtime_ns) ? -1 : 1;
            }
            break;
        case CommanderSortKey::Type:
            if (!a.is_dir) {
                cmp = compare_ascii_icase(classify_entry_kind(a), classify_entry_kind(b));
                if (cmp == 0) {
                    cmp = compare_ascii_icase(path_extension(a.name.as_ref()), path_extension(b.name.as_ref()));
                }
            }
            break;
        case CommanderSortKey::Size:
            if (!a.is_dir && a.size != b.size) {
                cmp = (a.size < b.size) ? -1 : 1;
            }
            break;
        case CommanderSortKey::Name:
        default:
            break;
    }
    if (cmp == 0) {
        cmp = compare_ascii_icase(a.name.as_ref(), b.name.as_ref());
        if (cmp == 0 && a.name.as_ref() != b.name.as_ref()) {
            cmp = (a.name.as_ref() < b.name.as_ref()) ? -1 : 1;
        }
    }
    return sortAsc ? (cmp < 0) : (cmp > 0);
}

void sort_dir_entries(
    Array<DeckDirEntry>& entries,
    CommanderSortKey sortKey = CommanderSortKey::Name,
    bool sortAsc = true
) noexcept {
    for (usize i = 1u; i < entries.size(); ++i) {
        DeckDirEntry cur = entries[i];
        usize j = i;
        while (j > 0u && compare_dir_entries(cur, entries[j - 1u], sortKey, sortAsc)) {
            entries[j] = entries[j - 1u];
            --j;
        }
        entries[j] = cur;
    }
}

[[nodiscard]] StringRef sort_key_to_cfg(CommanderSortKey k) noexcept {
    switch (k) {
        case CommanderSortKey::DateModified: return "date";
        case CommanderSortKey::Type:         return "type";
        case CommanderSortKey::Size:         return "size";
        case CommanderSortKey::Name:
        default:                             return "name";
    }
}

[[nodiscard]] CommanderSortKey parse_sort_key_cfg(StringRef s) noexcept {
    if (s == "date") return CommanderSortKey::DateModified;
    if (s == "type") return CommanderSortKey::Type;
    if (s == "size") return CommanderSortKey::Size;
    return CommanderSortKey::Name;
}

void clamp_hidden_sort_key(
    bool showDateModified,
    bool showType,
    bool showSize,
    CommanderSortKey& sortKey
) noexcept {
    if ((sortKey == CommanderSortKey::DateModified && !showDateModified) ||
        (sortKey == CommanderSortKey::Type && !showType) ||
        (sortKey == CommanderSortKey::Size && !showSize)) {
        sortKey = CommanderSortKey::Name;
    }
}

void ensure_sort_column_visible(
    CommanderSortKey sortKey,
    bool& showDateModified,
    bool& showType,
    bool& showSize
) noexcept {
    if (sortKey == CommanderSortKey::DateModified) showDateModified = true;
    else if (sortKey == CommanderSortKey::Type) showType = true;
    else if (sortKey == CommanderSortKey::Size) showSize = true;
}

[[nodiscard]] String normalize_vfs_input(StringRef baseDir, StringRef rawInput) {
    const StringRef t = trim_ws(rawInput);
    if (t.empty()) return String::from(baseDir.empty() ? StringRef("/") : baseDir);
    if (t.front() == '/') {
        PathBuf norm;
        path_normalize_into(t, norm);
        return norm.as_ref().empty() ? String::from("/") : String::from(norm.as_ref());
    }
    return join_vfs_path(baseDir, t);
}

[[nodiscard]] Optional<guikit::SyntaxConfig> syntax_for_vfs_path(StringRef vfsPath) noexcept {
    static constexpr StringRef kNkKeywords[] = {
        "fn", "pub", "return", "if", "else", "for", "while", "in",
        "break", "continue", "struct", "enum", "match", "box", "true", "false", "none"
    };
    static constexpr StringRef kNkTypes[] = {
        "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
        "f32", "f64", "bool", "str", "mat", "list", "map", "opt", "res"
    };
    static constexpr StringRef kNkBuiltins[] = {
        "use", "print", "fmt", "sin", "cos", "tan", "sqrt", "abs", "pi"
    };
    const StringRef ext = path_extension(vfsPath);
    if (ext == ".nk") {
        guikit::SyntaxConfig sc{};
        sc.enabled = true;
        sc.languageName = "NumKit";
        sc.keywords = ArrayRef<StringRef>(kNkKeywords, sizeof(kNkKeywords) / sizeof(kNkKeywords[0]));
        sc.types = ArrayRef<StringRef>(kNkTypes, sizeof(kNkTypes) / sizeof(kNkTypes[0]));
        sc.builtins = ArrayRef<StringRef>(kNkBuiltins, sizeof(kNkBuiltins) / sizeof(kNkBuiltins[0]));
        sc.lineComment = "//";
        sc.blockCommentStart = "/*";
        sc.blockCommentEnd = "*/";
        sc.preprocessorPrefix = '\0';
        return sc;
    }
    if (ext == ".json") {
        return guikit::SyntaxConfig::Json();
    }
    if (ext == ".cpp" || ext == ".hpp" || ext == ".h" || ext == ".c") {
        return guikit::SyntaxConfig::Cpp();
    }
    if (ext == ".cfg" || ext == ".conf" || ext == ".ini") {
        guikit::SyntaxConfig sc{};
        sc.enabled = true;
        sc.languageName = "Config";
        sc.lineComment = "#";
        sc.blockCommentStart = {};
        sc.blockCommentEnd = {};
        sc.preprocessorPrefix = '\0';
        return sc;
    }
    return kNullOpt;
}

constexpr usize kMaxEditableFileBytes = 512u * 1024u;
constexpr usize kMaxViewerPreviewBytes = 64u * 1024u;
constexpr usize kMaxPaneHistoryEntries = 8u;

constexpr StringRef kDefaultCommanderBookmarks[] = {
    "/data",
    "/data/apps",
    "/data/scripts",
    "/data/drivers",
    "/data/numkit/packages",
    "/data/etc",
    "/data/logs",
    "/boot",
    "/boot/EFI/BOOT",
    "/",
};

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

bool IsLikelyBinaryData(ByteRef bytes) noexcept {
    const usize probe = (bytes.size() < 512u) ? bytes.size() : 512u;
    for (usize i = 0u; i < probe; ++i) {
        const u8 b = bytes[i];
        if (b == 0u || (b < 0x09u) || (b > 0x0Du && b < 0x20u) || b == 0x7Fu) {
            return true;
        }
    }
    return false;
}

String FormatPreviewTextOrHex(ByteRef bytes, usize maxTextBytes, usize maxHexBytes) {
    if (bytes.empty()) {
        return String::from("(empty file)");
    }
    const bool isBinary = IsLikelyBinaryData(bytes);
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
    RecordPaneHistory(0u, "/data");
    m_panes[1].path.assign("/boot");
    m_panes[1].pathInput.assign("/boot");
    RecordPaneHistory(1u, "/boot");
    m_consoleBuf.AppendInfo("cmdeck Terminal (nk>) — single language for scripts, math, and OS automation.");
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
    if (sec == DeckSection::Hardware && m_hardwareTab == 4) {
        RefreshDmesg();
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

void DeckWorkbench::RecordPaneHistory(usize paneIdx, StringRef path) {
    if (paneIdx >= 2u || path.empty()) return;
    auto& hist = m_panes[paneIdx].history;
    for (usize i = 0u; i < hist.size(); ++i) {
        if (hist[i].as_ref() == path) {
            hist.erase(i);
            break;
        }
    }
    FixedString<192> item{};
    item.assign(path);
    if (hist.size() < kMaxPaneHistoryEntries) {
        hist.push_back(item);
    }
    for (usize i = hist.size() - 1u; i > 0u; --i) {
        hist[i] = hist[i - 1u];
    }
    hist[0] = item;
}

void DeckWorkbench::SetCommanderPanePath(usize paneIdx, StringRef path, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    const String norm = normalize_vfs_input("/", path);
    m_panes[paneIdx].path.assign(norm.as_ref());
    m_panes[paneIdx].pathInput.assign(norm.as_ref());
    m_panes[paneIdx].needsReload = true;
    RecordPaneHistory(paneIdx, norm.as_ref());
    ReloadCommanderPane(paneIdx, selectEntry);
}

void DeckWorkbench::SetCommanderQuickView(bool enabled) {
    m_quickView = enabled;
    if (enabled) UpdateQuickView();
}

void DeckWorkbench::SetSelectedPid(u64 pid) {
    m_selectedPid = pid;
    RefreshSelectedProcessOutput();
}

void DeckWorkbench::SetHardwareTab(i32 tabIdx) {
    m_hardwareTab = tabIdx;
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

void DeckWorkbench::ReturnFromRunningApp() {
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
                } else if (line.starts_with("pane0_") || line.starts_with("pane1_")) {
                    const usize pIdx = (line[4u] == '1') ? 1u : 0u;
                    auto& pn = m_panes[pIdx];
                    const StringRef kv = line.substr(6u);
                    if (kv.starts_with("date=")) pn.showDateModified = (trim_ws(kv.substr(5u)) == "1");
                    else if (kv.starts_with("type=")) pn.showType = (trim_ws(kv.substr(5u)) != "0");
                    else if (kv.starts_with("size=")) pn.showSize = (trim_ws(kv.substr(5u)) != "0");
                    else if (kv.starts_with("hidden=")) pn.showHiddenFiles = (trim_ws(kv.substr(7u)) != "0");
                    else if (kv.starts_with("sort=")) pn.sortKey = parse_sort_key_cfg(trim_ws(kv.substr(5u)));
                    else if (kv.starts_with("asc=")) pn.sortAsc = (trim_ws(kv.substr(4u)) != "0");
                    clamp_hidden_sort_key(pn.showDateModified, pn.showType, pn.showSize, pn.sortKey);
                }
            }
            RebuildCommanderPaneView(0u);
            RebuildCommanderPaneView(1u);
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
    char buf[160]{};
    const usize pi = clamp<usize>(as<usize>(m_themePresetIdx), 0u, guikit::kThemePresetCount - 1u);
    cfg.append(format_buf(buf, "preset={}\nscale_idx={}\n", guikit::kThemePresetNames[pi], m_uiScaleIdx));
    for (usize p = 0u; p < 2u; ++p) {
        const auto& pn = m_panes[p];
        cfg.append(format_buf(
            buf,
            "pane{}_date={}\npane{}_type={}\npane{}_size={}\npane{}_hidden={}\npane{}_sort={}\npane{}_asc={}\n",
            p, pn.showDateModified ? 1 : 0,
            p, pn.showType ? 1 : 0,
            p, pn.showSize ? 1 : 0,
            p, pn.showHiddenFiles ? 1 : 0,
            p, sort_key_to_cfg(pn.sortKey),
            p, pn.sortAsc ? 1 : 0
        ));
    }
    keel::discard(m_backend.writeTextConfig(kUiCfgPath, cfg.as_ref()));
    if (win) {
        win->SetShellThemePreset(from_underlying<guikit::ThemePreset>(pi));
        win->SetShellScaleIndex(clamp<usize>(as<usize>(m_uiScaleIdx), 0u, guikit::MainWindow::kScaleLabels.size() - 1u));
    }
}

void DeckWorkbench::RebuildCommanderPaneView(usize paneIdx, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];

    FixedString<128> keepName{};
    if (!selectEntry.empty()) {
        keepName.assign(selectEntry);
    } else if (const DeckDirEntry* curSel = SelectedCommanderEntry(paneIdx)) {
        keepName = curSel->name;
    }
    const bool wasParentSelected = selectEntry.empty() && IsParentRowSelected(paneIdx);

    pane.entries.clear();
    pane.dirCount = 0u;
    pane.fileCount = 0u;
    pane.totalFileBytes = 0u;

    for (usize i = 0u; i < pane.rawEntries.size(); ++i) {
        const DeckDirEntry& re = pane.rawEntries[i];
        if (!pane.showHiddenFiles && is_hidden_entry_name(re.name.as_ref())) {
            continue;
        }
        pane.entries.push_back(re);
        if (re.is_dir) {
            ++pane.dirCount;
        } else {
            ++pane.fileCount;
            pane.totalFileBytes += re.size;
        }
    }
    sort_dir_entries(pane.entries, pane.sortKey, pane.sortAsc);

    const usize parentOffset = HasParentRow(paneIdx) ? 1u : 0u;
    const usize totalRows = parentOffset + pane.entries.size();
    if (wasParentSelected && parentOffset > 0u) {
        pane.tableState.selectedRow = 0;
    } else if (!keepName.empty()) {
        for (usize i = 0u; i < pane.entries.size(); ++i) {
            if (pane.entries[i].name.as_ref() == keepName.as_ref()) {
                pane.tableState.selectedRow = as<i32>(parentOffset + i);
                break;
            }
        }
    }
    if (pane.tableState.selectedRow >= as<i32>(totalRows)) {
        pane.tableState.selectedRow = (totalRows == 0u) ? -1 : as<i32>(totalRows - 1u);
    }
    if (pane.tableState.selectedRow < 0 && totalRows > 0u) {
        pane.tableState.selectedRow = 0;
    }
    if (m_quickView && paneIdx == m_activePane) {
        UpdateQuickView();
    }
}

void DeckWorkbench::ReloadCommanderPane(usize paneIdx, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];
    pane.needsReload = false;
    pane.errorMsg.clear();
    pane.rawEntries.clear();
    pane.pathInput.assign(pane.path.as_ref());

    const Error e = m_backend.listDir(pane.path.as_ref(), pane.rawEntries);
    if (e.is_err()) {
        char buf[128]{};
        pane.errorMsg.assign(format_buf(buf, "Cannot open {} (error {})", pane.path.as_ref(), as<i32>(e.code)));
    }
    RebuildCommanderPaneView(paneIdx, selectEntry);
}

bool DeckWorkbench::HasParentRow(usize paneIdx) const noexcept {
    if (paneIdx >= 2u) return false;
    const StringRef p = m_panes[paneIdx].path.as_ref();
    return !p.empty() && p != "/";
}

bool DeckWorkbench::IsParentRowSelected(usize paneIdx) const noexcept {
    if (!HasParentRow(paneIdx)) return false;
    return m_panes[paneIdx].tableState.selectedRow == 0;
}

const DeckDirEntry* DeckWorkbench::SelectedCommanderEntry(usize paneIdx) const noexcept {
    if (paneIdx >= 2u) return nullptr;
    const auto& pane = m_panes[paneIdx];
    const i32 sel = pane.tableState.selectedRow;
    if (sel < 0) return nullptr;
    const usize parentOffset = HasParentRow(paneIdx) ? 1u : 0u;
    if (as<usize>(sel) < parentOffset) return nullptr;
    const usize idx = as<usize>(sel) - parentOffset;
    if (idx >= pane.entries.size()) return nullptr;
    return &pane.entries[idx];
}

void DeckWorkbench::NavigateCommanderUp(usize paneIdx) {
    if (!HasParentRow(paneIdx)) return;
    const String cur = String::from(m_panes[paneIdx].path.as_ref());
    const String childName = String::from(path_basename(cur.as_ref()));
    const String par = parent_vfs_path(cur.as_ref());
    SetCommanderPanePath(paneIdx, par.as_ref(), childName.as_ref());
}

void DeckWorkbench::SwapCommanderPanes() {
    const FixedString<192> p0 = m_panes[0].path;
    const FixedString<192> p1 = m_panes[1].path;
    const i32 sel0 = m_panes[0].tableState.selectedRow;
    const i32 sel1 = m_panes[1].tableState.selectedRow;
    SetCommanderPanePath(0u, p1.as_ref());
    SetCommanderPanePath(1u, p0.as_ref());
    m_panes[0].tableState.selectedRow = sel1;
    m_panes[1].tableState.selectedRow = sel0;
    m_activePane = 1u - m_activePane;
    if (m_quickView) UpdateQuickView();
}

void DeckWorkbench::UpdateQuickView() {
    const auto& pane = m_panes[m_activePane];
    if (IsParentRowSelected(m_activePane)) {
        const String par = parent_vfs_path(pane.path.as_ref());
        m_quickViewPath.assign(par.as_ref());
        m_quickViewText.assign("Parent directory: ");
        m_quickViewText.append(par.as_ref());
        return;
    }
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) {
        m_quickViewPath.clear();
        m_quickViewText.assign("(no item selected)");
        return;
    }
    const String full = join_vfs_path(pane.path.as_ref(), entry->name.as_ref());
    if (entry->is_dir) {
        m_quickViewPath.assign(full.as_ref());
        Array<DeckDirEntry> sub;
        if (m_backend.listDir(full.as_ref(), sub).is_ok()) {
            usize dCnt = 0u;
            usize fCnt = 0u;
            u64 fBytes = 0u;
            for (usize i = 0u; i < sub.size(); ++i) {
                if (sub[i].is_dir) ++dCnt;
                else { ++fCnt; fBytes += sub[i].size; }
            }
            char buf[192]{};
            char szBuf[40]{};
            m_quickViewText.assign(format_buf(
                buf,
                "Directory: {}\nSubdirectories: {}\nFiles: {} ({})\n",
                full.as_ref(),
                dCnt,
                fCnt,
                format_bytes_short(fBytes, szBuf, sizeof(szBuf))
            ));
        } else {
            m_quickViewText.assign("Directory: ");
            m_quickViewText.append(full.as_ref());
        }
        return;
    }
    m_quickViewPath.assign(full.as_ref());
    const Error e = m_backend.readTextPreview(full.as_ref(), 16384u, m_quickViewText);
    if (e.is_err()) {
        m_quickViewText.assign("(cannot read file)");
    }
}

u64 DeckWorkbench::FindRunningUiAppBySource(StringRef vfsPath) const noexcept {
    if (vfsPath.empty()) return 0u;
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
        if (m_runningApps[i].source_path.as_ref() == vfsPath) {
            return m_runningApps[i].app_id;
        }
    }
    return 0u;
}

bool DeckWorkbench::RunOrFocusNkScript(StringRef vfsPath, String& outMsg, u64& outAppId) {
    SyncRunningAppsList();
    const u64 existingId = FindRunningUiAppBySource(vfsPath);
    if (existingId != 0u) {
        outAppId = existingId;
        char buf[160]{};
        outMsg.assign(format_buf(buf, "Focused running {}", path_basename(vfsPath)));
        OpenUiAppSlot(existingId);
        return true;
    }
    const bool ok = m_backend.runNkScript(vfsPath, outMsg, outAppId);
    if (ok && outAppId != 0u) {
        OpenUiAppSlot(outAppId);
    }
    return ok;
}

bool DeckWorkbench::OpenCommanderViewer(StringRef vfsPath) {
    String preview;
    const Error e = m_backend.readTextPreview(vfsPath, kMaxViewerPreviewBytes, preview);
    if (e.is_err()) {
        char buf[160]{};
        SetStatus(format_buf(buf, "Cannot view {}", vfsPath), true);
        return false;
    }
    m_viewerIsBinary = preview.as_ref().starts_with("[Binary preview:");
    m_viewerPath.assign(vfsPath);
    m_viewerText = keel::move(preview);
    m_viewerCtrl.ScrollToTop();
    m_commanderMode = CommanderMode::Viewer;
    SetSection(DeckSection::Commander);
    return true;
}

bool DeckWorkbench::OpenCommanderEditor(StringRef vfsPath, bool allowCreateNew) {
    String content;
    bool isBinary = false;
    const Error e = m_backend.readEditableText(vfsPath, kMaxEditableFileBytes, content, isBinary);
    if (e.is_err()) {
        if (allowCreateNew) {
            content.clear();
            if (is_nk_script_path(vfsPath)) {
                content.assign("// NumKit script\nos = use(\"os\");\nprint(os.uname());\n");
            }
        } else {
            char buf[160]{};
            SetStatus(format_buf(buf, "Cannot edit {} (error {})", vfsPath, as<i32>(e.code)), true);
            return false;
        }
    } else if (isBinary) {
        keel::discard(OpenCommanderViewer(vfsPath));
        SetStatus("Binary file opened in read-only Viewer (F3)", false);
        return true;
    }
    m_editorPath.assign(vfsPath);
    m_editorText = keel::move(content);
    m_editorDirty = allowCreateNew && e.is_err();
    m_editorDiscardModalOpen = false;
    m_editorCtrl.NavigateTo(1u, 1u);
    m_editorCtrl.ScrollToTop();
    m_editorCtrl.RequestFocus();
    m_commanderMode = CommanderMode::Editor;
    SetSection(DeckSection::Commander);
    return true;
}

void DeckWorkbench::CloseCommanderSubView() noexcept {
    m_commanderMode = CommanderMode::Panels;
    m_editorDiscardModalOpen = false;
}

bool DeckWorkbench::SaveCommanderEditor() {
    if (m_editorPath.empty()) return false;
    const Error e = m_backend.writeTextConfig(m_editorPath.as_ref(), m_editorText.as_ref());
    if (e.is_err()) {
        char buf[160]{};
        SetStatus(format_buf(buf, "Save failed for {}", m_editorPath.as_ref()), true);
        return false;
    }
    m_editorDirty = false;
    const String savedName = String::from(path_basename(m_editorPath.as_ref()));
    const String savedDir = parent_vfs_path(m_editorPath.as_ref());
    for (usize p = 0u; p < 2u; ++p) {
        if (m_panes[p].path.as_ref() == savedDir.as_ref()) {
            ReloadCommanderPane(p, savedName.as_ref());
        }
    }
    char buf[160]{};
    SetStatus(format_buf(buf, "Saved {}", m_editorPath.as_ref()), false);
    return true;
}

void DeckWorkbench::RequestCloseCommanderEditor() {
    if (m_editorDirty) {
        m_editorDiscardModalOpen = true;
    } else {
        CloseCommanderSubView();
    }
}

Error DeckWorkbench::CopyVfsRecursive(StringRef srcPath, StringRef dstPath, usize depth) {
    if (depth > 16u || srcPath.empty() || dstPath.empty()) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    if (dstPath == srcPath ||
        (dstPath.starts_with(srcPath) && dstPath.size() > srcPath.size() && dstPath[srcPath.size()] == '/')) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    Array<DeckDirEntry> children;
    if (m_backend.listDir(srcPath, children).is_ok()) {
        const Error me = m_backend.makeDir(dstPath);
        if (me.is_err()) return me;
        for (usize i = 0u; i < children.size(); ++i) {
            const String cs = join_vfs_path(srcPath, children[i].name.as_ref());
            const String cd = join_vfs_path(dstPath, children[i].name.as_ref());
            const Error ce = CopyVfsRecursive(cs.as_ref(), cd.as_ref(), depth + 1u);
            if (ce.is_err()) return ce;
        }
        return Error::ok();
    }
    return m_backend.copyFile(srcPath, dstPath);
}

Error DeckWorkbench::RemoveVfsRecursive(StringRef targetPath, bool isDir, usize depth) {
    if (depth > 16u || targetPath.empty() || targetPath == "/" || targetPath == "/data" || targetPath == "/boot") {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    if (isDir) {
        Array<DeckDirEntry> children;
        if (m_backend.listDir(targetPath, children).is_ok()) {
            for (usize i = 0u; i < children.size(); ++i) {
                const String cp = join_vfs_path(targetPath, children[i].name.as_ref());
                const Error ce = RemoveVfsRecursive(cp.as_ref(), children[i].is_dir, depth + 1u);
                if (ce.is_err()) return ce;
            }
        }
    }
    return m_backend.removePath(targetPath);
}

Error DeckWorkbench::MoveOrRenameVfs(StringRef srcPath, StringRef dstPath, bool isDir) {
    if (srcPath.empty() || dstPath.empty()) return Error{ErrorCode::InvalidArgument, 0};
    if (srcPath == dstPath) return Error::ok();
    if (isDir && dstPath.starts_with(srcPath) && dstPath.size() > srcPath.size() && dstPath[srcPath.size()] == '/') {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    const Error re = m_backend.renamePath(srcPath, dstPath);
    if (re.is_ok()) return Error::ok();
    const Error ce = CopyVfsRecursive(srcPath, dstPath);
    if (ce.is_err()) return ce;
    return RemoveVfsRecursive(srcPath, isDir);
}

void DeckWorkbench::ActivateCommanderRow(usize paneIdx, usize tableRowIdx) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];
    m_activePane = paneIdx;
    if (HasParentRow(paneIdx) && tableRowIdx == 0u) {
        NavigateCommanderUp(paneIdx);
        return;
    }
    const usize parentOffset = HasParentRow(paneIdx) ? 1u : 0u;
    if (tableRowIdx < parentOffset) return;
    const usize entryIdx = tableRowIdx - parentOffset;
    if (entryIdx >= pane.entries.size()) return;
    const auto& entry = pane.entries[entryIdx];
    const String full = join_vfs_path(pane.path.as_ref(), entry.name.as_ref());
    if (entry.is_dir) {
        pane.tableState.selectedRow = 0;
        SetCommanderPanePath(paneIdx, full.as_ref());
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
        const bool ok = RunOrFocusNkScript(full.as_ref(), msg, appId);
        SetStatus(msg.as_ref(), !ok);
        m_lastLaunchTitle.assign(entry.name.as_ref());
        m_lastLaunchOutput.assign(msg.as_ref());
        m_lastLaunchError = !ok;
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
    keel::discard(OpenCommanderViewer(full.as_ref()));
}

void DeckWorkbench::PinCommanderSelection() {
    const auto& pane = m_panes[m_activePane];
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) return;
    const String full = join_vfs_path(pane.path.as_ref(), entry->name.as_ref());
    DeckShortcut sc{};
    sc.title.assign(entry->name.as_ref());
    sc.target.assign(full.as_ref());
    if (entry->is_dir) {
        sc.kind = DeckShortcutKind::Folder;
    } else if (is_nk_script_path(entry->name.as_ref())) {
        sc.kind = DeckShortcutKind::Script;
        sc.cwd.assign(pane.path.as_ref());
    } else if (is_drv_path(entry->name.as_ref())) {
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

void DeckWorkbench::TriggerCommanderView() {
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) {
        SetStatus("Select a file to view (F3)", false);
        return;
    }
    if (entry->is_dir) {
        SetCommanderQuickView(!m_quickView);
        return;
    }
    const String full = join_vfs_path(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    keel::discard(OpenCommanderViewer(full.as_ref()));
}

void DeckWorkbench::TriggerCommanderEdit() {
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry || entry->is_dir) {
        SetStatus("Select a file to edit (F4) or press Shift+F4 for a new file", false);
        return;
    }
    const String full = join_vfs_path(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    keel::discard(OpenCommanderEditor(full.as_ref(), false));
}

void DeckWorkbench::TriggerCommanderNewFile() {
    m_newFileNameInput.assign("script.nk");
    m_newFileModalOpen = true;
}

void DeckWorkbench::TriggerCommanderCopy() {
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) {
        SetStatus("Select an item to copy (F5)", false);
        return;
    }
    const usize dstPane = 1u - m_activePane;
    m_copySrcName.assign(entry->name.as_ref());
    m_copySrcPath = join_vfs_path(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    m_copyIsDir = entry->is_dir;
    m_copyDstInput = join_vfs_path(m_panes[dstPane].path.as_ref(), entry->name.as_ref());
    m_copyModalOpen = true;
}

void DeckWorkbench::TriggerCommanderRenMov() {
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) {
        SetStatus("Select an item to rename or move (F6)", false);
        return;
    }
    const usize dstPane = 1u - m_activePane;
    m_renameSrcName.assign(entry->name.as_ref());
    m_renameOldPath = join_vfs_path(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    m_renameIsDir = entry->is_dir;
    if (m_panes[dstPane].path.as_ref() != m_panes[m_activePane].path.as_ref()) {
        m_renameNewInput = join_vfs_path(m_panes[dstPane].path.as_ref(), entry->name.as_ref());
    } else {
        m_renameNewInput.assign(entry->name.as_ref());
    }
    m_renameModalOpen = true;
}

void DeckWorkbench::TriggerCommanderMkdir() {
    m_mkdirNameInput.clear();
    m_mkdirModalOpen = true;
}

void DeckWorkbench::TriggerCommanderDelete() {
    const DeckDirEntry* entry = SelectedCommanderEntry(m_activePane);
    if (!entry) {
        SetStatus("Select an item to delete (F8)", false);
        return;
    }
    m_deleteTargetName.assign(entry->name.as_ref());
    m_deleteTargetPath = join_vfs_path(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    m_deleteIsDir = entry->is_dir;
    m_deleteModalOpen = true;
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
        m_commanderMode = CommanderMode::Panels;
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
        ok = RunOrFocusNkScript(s.target.as_ref(), msg, openedAppId);
    } else {
        ok = m_backend.loadDriver(s.target.as_ref(), msg);
    }
    m_lastLaunchTitle.assign(s.title.as_ref());
    m_lastLaunchOutput.assign(msg.as_ref());
    m_lastLaunchError = !ok;
    SetStatus(msg.empty() ? StringRef(ok ? "Launched" : "Launch failed") : msg.as_ref(), !ok);
    m_forceSnapshot = true;
}

void DeckWorkbench::SubmitTerminalLine(StringRef line) {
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

void DeckWorkbench::AppendTerminalInfo(StringRef text) {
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
    if (m_section == DeckSection::Hardware && m_hardwareTab == 4 && m_dmesgText.empty()) {
        RefreshDmesg();
    }
}

void DeckWorkbench::HandleGlobalShortcuts(guikit::Context& ui) {
    const auto mods = ui.GetKeyModifiers();
    const bool anyModal = m_powerModalOpen || m_shortcutModalOpen || m_copyModalOpen ||
                          m_mkdirModalOpen || m_newFileModalOpen || m_renameModalOpen ||
                          m_deleteModalOpen || m_rollbackModalOpen || m_editorDiscardModalOpen;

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
    if (anyModal) return;

    // Global section navigation on Alt+1..5 / Alt+9 / Alt+0 so F3..F8 belong cleanly to Commander & tools.
    if (mods.alt && !mods.ctrl && !mods.shift) {
        if (ui.IsKeyPressed(guikit::Key::Digit1)) { SetSection(DeckSection::Shortcuts); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit2)) { SetSection(DeckSection::Commander); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit3)) { SetSection(DeckSection::Terminal); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit4)) { SetSection(DeckSection::Processes); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit5)) { SetSection(DeckSection::Hardware); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit9)) { SetSection(DeckSection::Settings); return; }
        if (ui.IsKeyPressed(guikit::Key::Digit0)) { m_powerModalOpen = true; return; }
    }

    const bool inCommanderSubView =
        (m_section == DeckSection::Commander && m_commanderMode != CommanderMode::Panels);
    if (!mods.Any() && ui.IsKeyPressed(guikit::Key::F9)) {
        SetSection(DeckSection::Settings);
        return;
    }
    if (!mods.Any() && ui.IsKeyPressed(guikit::Key::F10) && !inCommanderSubView) {
        m_powerModalOpen = true;
        return;
    }
}

void DeckWorkbench::HandleCommanderShortcuts(guikit::Context& ui) {
    const auto mods = ui.GetKeyModifiers();
    const bool anyModal = m_powerModalOpen || m_shortcutModalOpen || m_copyModalOpen ||
                          m_mkdirModalOpen || m_newFileModalOpen || m_renameModalOpen ||
                          m_deleteModalOpen || m_rollbackModalOpen || m_editorDiscardModalOpen;
    if (anyModal) return;

    if (m_commanderMode == CommanderMode::Viewer) {
        if (!mods.Any() && (ui.IsKeyPressed(guikit::Key::Escape) ||
                            ui.IsKeyPressed(guikit::Key::F3) ||
                            ui.IsKeyPressed(guikit::Key::F10))) {
            if (!m_viewerCtrl.IsSearchOpen()) {
                CloseCommanderSubView();
            }
            return;
        }
        if (!mods.Any() && ui.IsKeyPressed(guikit::Key::F2)) {
            m_viewerWordWrap = !m_viewerWordWrap;
            return;
        }
        if (!mods.Any() && ui.IsKeyPressed(guikit::Key::F4) && !m_viewerIsBinary) {
            const FixedString<192> p = m_viewerPath;
            keel::discard(OpenCommanderEditor(p.as_ref(), false));
            return;
        }
        return;
    }

    if (m_commanderMode == CommanderMode::Editor) {
        if ((!mods.Any() && ui.IsKeyPressed(guikit::Key::F2)) ||
            (mods.IsPrimary() && !mods.shift && !mods.alt && ui.IsKeyPressed(guikit::Key::S))) {
            keel::discard(SaveCommanderEditor());
            return;
        }
        if (!mods.Any() && (ui.IsKeyPressed(guikit::Key::Escape) || ui.IsKeyPressed(guikit::Key::F10))) {
            if (!m_editorCtrl.IsSearchOpen()) {
                RequestCloseCommanderEditor();
            }
            return;
        }
        return;
    }

    // Dual-pane mode shortcuts (suppressed while user is typing in either AddressBar).
    if (m_panes[0].isEditingAddress || m_panes[1].isEditingAddress) {
        return;
    }

    if (!mods.Any()) {
        if (ui.IsKeyPressed(guikit::Key::Tab)) {
            m_activePane = 1u - m_activePane;
            if (m_quickView) UpdateQuickView();
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::Backspace)) {
            NavigateCommanderUp(m_activePane);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::Enter) || ui.IsKeyPressed(guikit::Key::NumpadEnter)) {
            const i32 sel = m_panes[m_activePane].tableState.selectedRow;
            if (sel >= 0) ActivateCommanderRow(m_activePane, as<usize>(sel));
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::F3)) { TriggerCommanderView(); return; }
        if (ui.IsKeyPressed(guikit::Key::F4)) { TriggerCommanderEdit(); return; }
        if (ui.IsKeyPressed(guikit::Key::F5)) { TriggerCommanderCopy(); return; }
        if (ui.IsKeyPressed(guikit::Key::F6)) { TriggerCommanderRenMov(); return; }
        if (ui.IsKeyPressed(guikit::Key::F7)) { TriggerCommanderMkdir(); return; }
        if (ui.IsKeyPressed(guikit::Key::F8) || ui.IsKeyPressed(guikit::Key::Delete)) {
            TriggerCommanderDelete();
            return;
        }
    } else if (mods.shift && !mods.ctrl && !mods.alt) {
        if (ui.IsKeyPressed(guikit::Key::F4)) {
            TriggerCommanderNewFile();
            return;
        }
    } else if (mods.IsPrimary() && !mods.shift && !mods.alt) {
        if (ui.IsKeyPressed(guikit::Key::Q)) {
            SetCommanderQuickView(!m_quickView);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::U)) {
            SwapCommanderPanes();
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::R)) {
            ReloadCommanderPane(0u);
            ReloadCommanderPane(1u);
            SetStatus("Commander refreshed", false);
            return;
        }
    }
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
            if (Button(ui, ButtonOptions{.text = "Terminal", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                SetSection(DeckSection::Terminal);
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
    HandleCommanderShortcuts(ui);

    switch (m_commanderMode) {
        case CommanderMode::Panels: RenderCommanderPanels(ui); break;
        case CommanderMode::Viewer: RenderCommanderViewer(ui); break;
        case CommanderMode::Editor: RenderCommanderEditor(ui); break;
    }

    RenderCommanderModals(ui);
}

void DeckWorkbench::RenderCommanderPanels(guikit::Context& ui) {
    using namespace guikit;

    auto renderPane = [&](usize paneIdx) {
        auto scope = ui.IdScope((paneIdx == 0u) ? "commander_left_pane" : "commander_right_pane");
        auto& pane = m_panes[paneIdx];
        const bool isActive = (m_activePane == paneIdx);
        auto card = Card(ui, CardOptions{
            .gap = 6.0f,
            .padding = Padding::All(8.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
            .surface = isActive ? SurfaceRole::Raised : SurfaceRole::Flat,
            .active = isActive
        });

        // Build breadcrumb segments & prefix table for AddressBar.
        Array<AddressBarSegment> segments;
        Array<String> segPrefixes;
        Array<StringRef> segNames;
        segments.push_back(AddressBarSegment{.text = "/", .icon = Icon::Folder(), .tooltip = "/"});
        segPrefixes.push_back(String::from("/"));
        segNames.push_back("/");

        StringRef rem = pane.path.as_ref();
        while (!rem.empty() && rem.front() == '/') rem.remove_prefix(1u);
        String accum = String::from("/");
        while (!rem.empty()) {
            const usize sl = rem.find('/');
            const StringRef part = (sl == kInvalidIndex) ? rem : rem.substr(0u, sl);
            rem = (sl == kInvalidIndex) ? StringRef{} : rem.substr(sl + 1u);
            if (part.empty()) continue;
            accum = join_vfs_path(accum.as_ref(), part);
            segments.push_back(AddressBarSegment{.text = part, .tooltip = accum.as_ref()});
            segPrefixes.push_back(accum.clone());
            segNames.push_back(part);
        }

        // Build deduplicated history + quick-jump roots for the trailing `▾` dropdown.
        Array<StringRef> histRefs;
        for (usize i = 0u; i < pane.history.size(); ++i) {
            histRefs.push_back(pane.history[i].as_ref());
        }
        constexpr usize kBmCount = sizeof(kDefaultCommanderBookmarks) / sizeof(kDefaultCommanderBookmarks[0]);
        for (usize b = 0u; b < kBmCount; ++b) {
            const StringRef bm = kDefaultCommanderBookmarks[b];
            bool seen = false;
            for (usize i = 0u; i < histRefs.size(); ++i) {
                if (histRefs[i] == bm) { seen = true; break; }
            }
            if (!seen) histRefs.push_back(bm);
        }

        Array<AddressBarHistoryItem> histItems;
        histItems.reserve(histRefs.size());
        for (usize i = 0u; i < histRefs.size(); ++i) {
            histItems.push_back(AddressBarHistoryItem{.text = histRefs[i], .icon = Icon::Folder()});
        }

        AddressBarCallbacks addrCbs{};
        addrCbs.onChildren = [this, &segPrefixes, &segNames](usize segIdx, Array<AddressBarEntry>& outEntries) {
            outEntries.clear();
            if (segIdx >= segPrefixes.size()) return;
            Array<DeckDirEntry> children;
            if (m_backend.listDir(segPrefixes[segIdx].as_ref(), children).is_err()) return;
            sort_dir_entries(children);
            const StringRef nextSeg = (segIdx + 1u < segNames.size()) ? segNames[segIdx + 1u] : StringRef{};
            for (usize i = 0u; i < children.size(); ++i) {
                if (!children[i].is_dir) continue;
                AddressBarEntry ae{};
                ae.text = String::from(children[i].name.as_ref());
                ae.value = join_vfs_path(segPrefixes[segIdx].as_ref(), children[i].name.as_ref());
                ae.icon = Icon::Folder();
                ae.active = (!nextSeg.empty() && children[i].name.as_ref() == nextSeg);
                outEntries.push_back(keel::move(ae));
            }
        };
        addrCbs.onComplete = [this, &pane](StringRef query, Array<AddressBarEntry>& outCompletions) {
            outCompletions.clear();
            const String fullQuery = query.empty()
                ? String::from(pane.path.as_ref())
                : (query.front() == '/' ? String::from(query) : join_vfs_path(pane.path.as_ref(), query));
            const StringRef qRef = fullQuery.as_ref();
            usize lastSlash = kInvalidIndex;
            for (usize i = 0u; i < qRef.size(); ++i) {
                if (qRef[i] == '/') lastSlash = i;
            }
            const StringRef dirPart = (lastSlash == kInvalidIndex || lastSlash == 0u)
                ? StringRef("/")
                : qRef.substr(0u, lastSlash);
            const StringRef prefix = (lastSlash == kInvalidIndex)
                ? qRef
                : qRef.substr(lastSlash + 1u);
            Array<DeckDirEntry> items;
            if (m_backend.listDir(dirPart, items).is_err()) return;
            sort_dir_entries(items);
            for (usize i = 0u; i < items.size(); ++i) {
                if (!starts_with_icase(items[i].name.as_ref(), prefix)) continue;
                const String candidate = join_vfs_path(dirPart, items[i].name.as_ref());
                AddressBarEntry ce{};
                ce.text = candidate.clone();
                ce.value = candidate.clone();
                ce.tabValue = candidate.clone();
                if (items[i].is_dir && !ce.tabValue.as_ref().ends_with("/")) {
                    ce.tabValue.push_back('/');
                }
                ce.suffix = items[i].is_dir ? String::from("DIR") : String{};
                ce.icon = items[i].is_dir ? Icon::Folder() : Icon{};
                outCompletions.push_back(keel::move(ce));
            }
        };

        const AddressBarResult addrRes = AddressBar(
            ui,
            pane.pathInput,
            segments.as_ref(),
            histItems.as_ref(),
            keel::move(addrCbs),
            AddressBarOptions{
                .placeholder = "/data",
                .emptyChildrenText = "No subdirectories",
                .showTrailingSeparator = true,
                .size = UiSize::Sm,
                .width = SizeMode::Stretch,
            }
        );
        pane.isEditingAddress = addrRes.isEditing;
        if (addrRes.isEditing || addrRes.response.clicked) {
            m_activePane = paneIdx;
        }
        if (addrRes.clickedSegment.has_value() && *addrRes.clickedSegment < segPrefixes.size()) {
            m_activePane = paneIdx;
            SetCommanderPanePath(paneIdx, segPrefixes[*addrRes.clickedSegment].as_ref());
        } else if (addrRes.childSegment.has_value() && !addrRes.selectedChildValue.empty()) {
            m_activePane = paneIdx;
            SetCommanderPanePath(paneIdx, addrRes.selectedChildValue);
        } else if (addrRes.selectedHistory.has_value() && *addrRes.selectedHistory < histRefs.size()) {
            m_activePane = paneIdx;
            SetCommanderPanePath(paneIdx, histRefs[*addrRes.selectedHistory]);
        } else if (addrRes.submittedText) {
            m_activePane = paneIdx;
            const String dest = normalize_vfs_input(pane.path.as_ref(), pane.pathInput.as_ref());
            SetCommanderPanePath(paneIdx, dest.as_ref());
        }

        if (!pane.errorMsg.empty()) {
            Text(ui, pane.errorMsg.as_ref(), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Danger});
        }

        // Build dynamic columns & active sort mapping (matching NumKit IDE Filesystem / WorkspaceTable).
        const bool hasExtraCols = pane.showDateModified || pane.showType || pane.showSize;
        TableColumn cols[4]{};
        CommanderSortKey colKeys[4]{};
        usize colCount = 0u;
        cols[colCount] = TableColumn{
            .title = "Name",
            .flex = 2.6f,
            .minWidth = 110.0f,
            .sortable = true,
            .resizable = hasExtraCols,
        };
        colKeys[colCount++] = CommanderSortKey::Name;

        if (pane.showDateModified) {
            cols[colCount] = TableColumn{
                .title = "Date Modified",
                .width = 128.0f,
                .minWidth = 92.0f,
                .sortable = true,
            };
            colKeys[colCount++] = CommanderSortKey::DateModified;
        }
        if (pane.showType) {
            cols[colCount] = TableColumn{
                .title = "Type",
                .width = 68.0f,
                .minWidth = 54.0f,
                .align = Alignment::Center,
                .sortable = true,
            };
            colKeys[colCount++] = CommanderSortKey::Type;
        }
        if (pane.showSize) {
            cols[colCount] = TableColumn{
                .title = "Size",
                .width = 92.0f,
                .minWidth = 68.0f,
                .align = Alignment::End,
                .sortable = true,
            };
            colKeys[colCount++] = CommanderSortKey::Size;
        }

        i32 resolvedSortCol = -1;
        for (usize ci = 0u; ci < colCount; ++ci) {
            if (colKeys[ci] == pane.sortKey) {
                resolvedSortCol = as<i32>(ci);
                break;
            }
        }
        pane.tableState.sortColumn = resolvedSortCol;
        pane.tableState.sortDirection = (resolvedSortCol >= 0)
            ? (pane.sortAsc ? TableSortDirection::Ascending : TableSortDirection::Descending)
            : TableSortDirection::None;

        const bool hasParent = HasParentRow(paneIdx);
        const usize parentOffset = hasParent ? 1u : 0u;
        const usize totalRows = parentOffset + pane.entries.size();

        enum class PaneMenuCmd : u8 {
            None = 0u,
            ActivateRow,
            GoParent,
            ViewRow,
            EditRow,
            CopyRow,
            RenMovRow,
            DeleteRow,
            PinRow,
            NewFile,
            NewFolder,
            Refresh,
            CopyText,
        };
        PaneMenuCmd pendingCmd = PaneMenuCmd::None;
        usize pendingRowIdx = 0u;
        String pendingText{};
        bool needRebuildView = false;

        auto emitColumnsItems = [&](MenuScope& menu) {
            if (menu.Checkbox("Date Modified", pane.showDateModified, {.keepOpen = true})) {
                clamp_hidden_sort_key(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
                needRebuildView = true;
            }
            if (menu.Checkbox("Type", pane.showType, {.keepOpen = true})) {
                clamp_hidden_sort_key(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
                needRebuildView = true;
            }
            if (menu.Checkbox("Size", pane.showSize, {.keepOpen = true})) {
                clamp_hidden_sort_key(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
                needRebuildView = true;
            }
            menu.Separator();
            if (menu.Checkbox("Hidden Files", pane.showHiddenFiles, {.keepOpen = true})) {
                needRebuildView = true;
            }
        };

        auto emitSortItems = [&](MenuScope& menu) {
            const CommanderSortKey prevKey = pane.sortKey;
            const bool prevAsc = pane.sortAsc;
            keel::discard(menu.Radio("Name", pane.sortKey, CommanderSortKey::Name));
            keel::discard(menu.Radio("Date Modified", pane.sortKey, CommanderSortKey::DateModified));
            keel::discard(menu.Radio("Type", pane.sortKey, CommanderSortKey::Type));
            keel::discard(menu.Radio("Size", pane.sortKey, CommanderSortKey::Size));
            menu.Separator();
            keel::discard(menu.Radio("Ascending", pane.sortAsc, true));
            keel::discard(menu.Radio("Descending", pane.sortAsc, false));
            if (pane.sortKey != prevKey || pane.sortAsc != prevAsc) {
                ensure_sort_column_visible(pane.sortKey, pane.showDateModified, pane.showType, pane.showSize);
                needRebuildView = true;
            }
        };

        auto resetPaneColumnsToDefault = [&]() {
            pane.showDateModified = false;
            pane.showType = true;
            pane.showSize = true;
            pane.showHiddenFiles = true;
            pane.sortKey = CommanderSortKey::Name;
            pane.sortAsc = true;
            pane.tableState.columnOrder.clear();
            ++pane.tableResetRev;
            needRebuildView = true;
        };

        auto emitViewSubmenus = [&](MenuScope& menu) {
            if (auto showSub = menu.SubMenu("Show")) {
                emitColumnsItems(showSub);
                showSub.Separator();
                if (showSub.Item("Reset Default Columns")) {
                    resetPaneColumnsToDefault();
                }
            }
            if (auto sortSub = menu.SubMenu("Sort By")) {
                emitSortItems(sortSub);
            }
        };

        static constexpr f32 kCommanderTableHeaderH = 26.0f;
        Rect tblRect{};
        Id tblId = Id::Null();
        bool rowRightClicked = false;

        {
            auto revScope = ui.IdScope(pane.tableResetRev);
            auto tbl = Table(ui, pane.tableState, ArrayRef<TableColumn>(cols, colCount), TableOptions{
                .totalRows = totalRows,
                .headerHeight = kCommanderTableHeaderH,
                .emptyText = "(empty directory)",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            tblRect = tbl.GetResponse().rect;
            tblId = tbl.GetResponse().id;

            if (tbl.SortChanged() && tbl.SortedColumn() >= 0 && as<usize>(tbl.SortedColumn()) < colCount) {
                pane.sortKey = colKeys[as<usize>(tbl.SortedColumn())];
                pane.sortAsc = (tbl.SortDirection() != TableSortDirection::Descending);
                needRebuildView = true;
            }
            if (tbl.SelectionChanged() || tbl.ClickedRow() >= 0) {
                m_activePane = paneIdx;
                if (m_quickView) UpdateQuickView();
            }
            while (auto row = tbl.NextRow()) {
                const usize rIdx = row.Index();
                if (hasParent && rIdx == 0u) {
                    tbl.TextCell("..");
                    if (pane.showDateModified) tbl.TextCell("-");
                    if (pane.showType) tbl.TextCell("UP");
                    if (pane.showSize) tbl.TextCell("<UP>");
                    const Response upRes = row.GetResponse();
                    if (upRes.rightClicked) {
                        rowRightClicked = true;
                        m_activePane = paneIdx;
                        pane.tableState.selectedRow = 0;
                        if (m_quickView) UpdateQuickView();
                    }
                    if (auto upMenu = ContextMenuOnRightClick(ui, upRes, {.size = UiSize::Sm})) {
                        tbl.HighlightRow(rIdx);
                        if (upMenu.Item("Open Parent Folder", {.shortcut = "Backspace", .icon = Icon::ArrowUp()})) {
                            pendingCmd = PaneMenuCmd::GoParent;
                        }
                        upMenu.Separator();
                        emitViewSubmenus(upMenu);
                    }
                    continue;
                }

                const auto& e = pane.entries[rIdx - parentOffset];
                char dtBuf[32]{};
                char szBuf[40]{};
                tbl.TextCell(e.name.as_ref());
                if (pane.showDateModified) {
                    tbl.TextCell(format_mtime_utc(e.mtime_ns, dtBuf, sizeof(dtBuf)));
                }
                if (pane.showType) {
                    tbl.TextCell(classify_entry_kind(e));
                }
                if (pane.showSize) {
                    tbl.TextCell(e.is_dir ? StringRef("<DIR>") : format_bytes_short(e.size, szBuf, sizeof(szBuf)));
                }

                const Response rowRes = row.GetResponse();
                if (rowRes.rightClicked) {
                    rowRightClicked = true;
                    m_activePane = paneIdx;
                    pane.tableState.selectedRow = as<i32>(rIdx);
                    if (m_quickView) UpdateQuickView();
                }
                if (auto rMenu = ContextMenuOnRightClick(ui, rowRes, {.size = UiSize::Sm})) {
                    tbl.HighlightRow(rIdx);
                    const String fullEntryPath = join_vfs_path(pane.path.as_ref(), e.name.as_ref());
                    if (e.is_dir) {
                        if (rMenu.Item("Open Folder", {.shortcut = "Enter", .icon = Icon::Folder()})) {
                            pendingCmd = PaneMenuCmd::ActivateRow;
                            pendingRowIdx = rIdx;
                        }
                    } else {
                        if (is_app_path(e.name.as_ref()) || is_nk_script_path(e.name.as_ref()) || is_drv_path(e.name.as_ref())) {
                            const StringRef runLbl = is_drv_path(e.name.as_ref()) ? "Load Driver" :
                                                     is_nk_script_path(e.name.as_ref()) ? "Run Script" : "Run App";
                            if (rMenu.Item(runLbl, {.shortcut = "Enter", .icon = Icon::Play()})) {
                                pendingCmd = PaneMenuCmd::ActivateRow;
                                pendingRowIdx = rIdx;
                            }
                        }
                        if (rMenu.Item("View", {.shortcut = "F3", .icon = Icon::Eye()})) {
                            pendingCmd = PaneMenuCmd::ViewRow;
                            pendingRowIdx = rIdx;
                        }
                        if (rMenu.Item("Edit", {.shortcut = "F4", .icon = Icon::Edit()})) {
                            pendingCmd = PaneMenuCmd::EditRow;
                            pendingRowIdx = rIdx;
                        }
                    }
                    rMenu.Separator();
                    if (rMenu.Item("Copy...", {.shortcut = "F5", .icon = Icon::Copy()})) {
                        pendingCmd = PaneMenuCmd::CopyRow;
                        pendingRowIdx = rIdx;
                    }
                    if (rMenu.Item("Rename / Move...", {.shortcut = "F6"})) {
                        pendingCmd = PaneMenuCmd::RenMovRow;
                        pendingRowIdx = rIdx;
                    }
                    if (rMenu.Item("Copy Path")) {
                        pendingCmd = PaneMenuCmd::CopyText;
                        pendingText = fullEntryPath.clone();
                    }
                    if (rMenu.Item("Copy Name")) {
                        pendingCmd = PaneMenuCmd::CopyText;
                        pendingText = String::from(e.name.as_ref());
                    }
                    if (rMenu.Item("Pin to Shortcuts", {.icon = Icon::Flash()})) {
                        pendingCmd = PaneMenuCmd::PinRow;
                        pendingRowIdx = rIdx;
                    }
                    rMenu.Separator();
                    if (rMenu.Item("New File...", {.shortcut = "Shift+F4", .icon = Icon::Plus()})) {
                        pendingCmd = PaneMenuCmd::NewFile;
                    }
                    if (rMenu.Item("New Folder...", {.shortcut = "F7", .icon = Icon::Folder()})) {
                        pendingCmd = PaneMenuCmd::NewFolder;
                    }
                    rMenu.Separator();
                    if (rMenu.Item("Delete", {.shortcut = "F8", .icon = Icon::Trash(), .variant = UiVariant::Danger})) {
                        pendingCmd = PaneMenuCmd::DeleteRow;
                        pendingRowIdx = rIdx;
                    }
                    rMenu.Separator();
                    emitViewSubmenus(rMenu);
                }
            }
            if (tbl.DoubleClickedRow() >= 0) {
                pendingCmd = PaneMenuCmd::ActivateRow;
                pendingRowIdx = as<usize>(tbl.DoubleClickedRow());
            }
        }

        // Right-click on the sticky column header: direct column checklist + Sort By + Reset Default Columns.
        const f32 hdrH = (kCommanderTableHeaderH < tblRect.h) ? kCommanderTableHeaderH : tblRect.h;
        const Rect hdrRect{tblRect.x, tblRect.y, tblRect.w, hdrH};
        Response hdrRes{};
        hdrRes.rect = hdrRect;
        hdrRes.rightClicked = !rowRightClicked &&
                              hdrRect.w > 1.0f &&
                              hdrRect.h > 1.0f &&
                              ui.IsRectHovered(tblId, hdrRect) &&
                              ui.IsRightMouseClicked();
        if (hdrRes.rightClicked) {
            m_activePane = paneIdx;
        }
        {
            auto hdrMenuScope = ui.IdScope("cmd_hdr_menu");
            if (auto hdrMenu = ContextMenuOnRightClick(ui, hdrRes, {.size = UiSize::Sm})) {
                emitColumnsItems(hdrMenu);
                hdrMenu.Separator();
                if (auto sortSub = hdrMenu.SubMenu("Sort By")) {
                    emitSortItems(sortSub);
                }
                hdrMenu.Separator();
                if (hdrMenu.Item("Reset Default Columns")) {
                    resetPaneColumnsToDefault();
                }
            }
        }

        // Right-click on empty table space below rows: folder actions + Show / Sort By submenus.
        const Rect bodyRect{
            tblRect.x,
            tblRect.y + hdrH,
            tblRect.w,
            (tblRect.h > hdrH) ? (tblRect.h - hdrH) : 0.0f
        };
        Response bodyRes{};
        bodyRes.rect = bodyRect;
        bodyRes.rightClicked = !rowRightClicked &&
                               !hdrRes.rightClicked &&
                               bodyRect.w > 1.0f &&
                               bodyRect.h > 1.0f &&
                               ui.IsRectHovered(tblId, bodyRect) &&
                               ui.IsRightMouseClicked();
        if (bodyRes.rightClicked) {
            m_activePane = paneIdx;
        }
        {
            auto bgMenuScope = ui.IdScope("cmd_bg_menu");
            if (auto bgMenu = ContextMenuOnRightClick(ui, bodyRes, {.size = UiSize::Sm})) {
                if (bgMenu.Item("New File...", {.shortcut = "Shift+F4", .icon = Icon::Plus()})) {
                    pendingCmd = PaneMenuCmd::NewFile;
                }
                if (bgMenu.Item("New Folder...", {.shortcut = "F7", .icon = Icon::Folder()})) {
                    pendingCmd = PaneMenuCmd::NewFolder;
                }
                if (bgMenu.Item("Refresh", {.shortcut = "Ctrl+R", .icon = Icon::Refresh()})) {
                    pendingCmd = PaneMenuCmd::Refresh;
                }
                bgMenu.Separator();
                if (bgMenu.Item("Copy Folder Path", {.icon = Icon::Copy()})) {
                    pendingCmd = PaneMenuCmd::CopyText;
                    pendingText = String::from(pane.path.as_ref());
                }
                bgMenu.Separator();
                emitViewSubmenus(bgMenu);
            }
        }

        if (needRebuildView) {
            RebuildCommanderPaneView(paneIdx);
            SaveUiConfig();
        }

        switch (pendingCmd) {
            case PaneMenuCmd::ActivateRow:
                ActivateCommanderRow(paneIdx, pendingRowIdx);
                break;
            case PaneMenuCmd::GoParent:
                m_activePane = paneIdx;
                NavigateCommanderUp(paneIdx);
                break;
            case PaneMenuCmd::ViewRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCommanderView();
                break;
            case PaneMenuCmd::EditRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCommanderEdit();
                break;
            case PaneMenuCmd::CopyRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCommanderCopy();
                break;
            case PaneMenuCmd::RenMovRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCommanderRenMov();
                break;
            case PaneMenuCmd::DeleteRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCommanderDelete();
                break;
            case PaneMenuCmd::PinRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                PinCommanderSelection();
                break;
            case PaneMenuCmd::NewFile:
                m_activePane = paneIdx;
                TriggerCommanderNewFile();
                break;
            case PaneMenuCmd::NewFolder:
                m_activePane = paneIdx;
                TriggerCommanderMkdir();
                break;
            case PaneMenuCmd::Refresh:
                ReloadCommanderPane(paneIdx);
                break;
            case PaneMenuCmd::CopyText:
                ui.SetClipboardText(pendingText.as_ref());
                SetStatus("Copied to clipboard", false);
                break;
            case PaneMenuCmd::None:
            default:
                break;
        }

        // Far-style compact pane footer summary.
        {
            auto ftr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .width = SizeMode::Stretch, .height = AxisSize::Fit()});
            char selBuf[160]{};
            char szBuf[40]{};
            StringRef selText = "";
            if (IsParentRowSelected(paneIdx)) {
                selText = "..  <Parent directory>";
            } else if (const DeckDirEntry* selEntry = SelectedCommanderEntry(paneIdx)) {
                selText = selEntry->is_dir
                    ? format_buf(selBuf, "{}  <DIR>", selEntry->name.as_ref())
                    : format_buf(selBuf, "{}  ({})", selEntry->name.as_ref(),
                                 format_bytes_short(selEntry->size, szBuf, sizeof(szBuf)));
            }
            Text(ui, selText, TextOptions{.role = TextRole::CodeSmall, .variant = isActive ? UiVariant::Info : UiVariant::Muted});
            Spacer(ui);
            char sumBuf[96]{};
            char totBuf[40]{};
            Text(ui, format_buf(sumBuf, "{} dirs, {} files ({})",
                                pane.dirCount, pane.fileCount,
                                format_bytes_short(pane.totalFileBytes, totBuf, sizeof(totBuf))),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
    };

    auto renderQuickViewPane = [&]() {
        auto qcard = Card(ui, CardOptions{
            .gap = 6.0f,
            .padding = Padding::All(8.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
            .surface = SurfaceRole::Sunken
        });
        {
            auto qhdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, "QUICK VIEW", TagOptions{.variant = UiVariant::Info});
            Text(ui, m_quickViewPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
            Spacer(ui);
            if (Button(ui, ButtonOptions{.icon = Icon::Close(), .tooltip = "Close Quick View (Ctrl+Q)", .size = UiSize::Xs, .style = ButtonStyle::Ghost}).clicked) {
                SetCommanderQuickView(false);
            }
        }
        TextAreaOptions qopts{};
        qopts.readOnly = true;
        qopts.showLineNumbers = true;
        qopts.wordWrap = false;
        qopts.syntax = syntax_for_vfs_path(m_quickViewPath.as_ref());
        qopts.height = SizeMode::Stretch;
        TextArea(ui, StringRef(m_quickViewText.as_ref()), qopts);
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
            if (m_quickView && m_activePane == 1u) renderQuickViewPane();
            else renderPane(0u);
        }
        {
            auto p1 = split.Second();
            if (m_quickView && m_activePane == 0u) renderQuickViewPane();
            else renderPane(1u);
        }
    }

    // Far-style full-width bottom function key bar.
    {
        auto kb = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .width = SizeMode::Stretch, .height = AxisSize::Fit()});
        const DeckDirEntry* sel = SelectedCommanderEntry(m_activePane);
        const bool hasSel = (sel != nullptr);
        const bool hasFileSel = (sel != nullptr && !sel->is_dir);

        if (Button(ui, ButtonOptions{.text = "View", .badge = "F3", .focusable = false, .tooltip = "Open file in Viewer (F3)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderView();
        }
        if (Button(ui, ButtonOptions{.text = "Edit", .badge = "F4", .focusable = false, .tooltip = "Open file in Editor (F4)", .disabled = !hasFileSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderEdit();
        }
        if (Button(ui, ButtonOptions{.text = "Quick", .badge = "^Q", .active = m_quickView, .focusable = false, .tooltip = "Toggle Quick View in opposite pane (Ctrl+Q)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            SetCommanderQuickView(!m_quickView);
        }
        if (Button(ui, ButtonOptions{.text = "Copy", .badge = "F5", .focusable = false, .tooltip = "Copy to target path (F5)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderCopy();
        }
        if (Button(ui, ButtonOptions{.text = "RenMov", .badge = "F6", .focusable = false, .tooltip = "Rename or move item (F6)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderRenMov();
        }
        if (Button(ui, ButtonOptions{.text = "Mkdir", .badge = "F7", .focusable = false, .tooltip = "Create directory (F7)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderMkdir();
        }
        if (Button(ui, ButtonOptions{.text = "Delete", .badge = "F8", .focusable = false, .tooltip = "Delete selected item (F8)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            TriggerCommanderDelete();
        }
        if (Button(ui, ButtonOptions{.text = "New", .badge = "+F4", .focusable = false, .tooltip = "Create & edit new text/script file (Shift+F4)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCommanderNewFile();
        }
        if (Button(ui, ButtonOptions{.text = "Pin", .icon = Icon::Flash(), .focusable = false, .tooltip = "Pin selected item to Shortcuts", .disabled = !hasSel, .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            PinCommanderSelection();
        }
    }
}

void DeckWorkbench::RenderCommanderViewer(guikit::Context& ui) {
    using namespace guikit;
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Tag(ui, m_viewerIsBinary ? "HEX VIEW" : "VIEW", TagOptions{.variant = UiVariant::Info});
        Text(ui, m_viewerPath.as_ref(), TextOptions{.role = TextRole::TitleSmall});
        Spacer(ui);
        if (!m_viewerIsBinary) {
            if (Button(ui, ButtonOptions{.text = "Edit", .badge = "F4", .icon = Icon::Edit(), .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
                const FixedString<192> p = m_viewerPath;
                keel::discard(OpenCommanderEditor(p.as_ref(), false));
                return;
            }
        }
        if (Button(ui, ButtonOptions{.text = "Wrap", .badge = "F2", .active = m_viewerWordWrap, .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
            m_viewerWordWrap = !m_viewerWordWrap;
        }
        if (Button(ui, ButtonOptions{.text = "Panels", .badge = "Esc", .icon = Icon::Close(), .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
            CloseCommanderSubView();
            return;
        }
    }

    TextAreaOptions vopts{};
    vopts.readOnly = true;
    vopts.showLineNumbers = !m_viewerIsBinary;
    vopts.wordWrap = m_viewerWordWrap;
    vopts.showStatusBar = true;
    vopts.controller = m_viewerCtrl;
    if (!m_viewerIsBinary) {
        vopts.syntax = syntax_for_vfs_path(m_viewerPath.as_ref());
    }
    vopts.width = SizeMode::Stretch;
    vopts.height = SizeMode::Stretch;
    TextArea(ui, StringRef(m_viewerText.as_ref()), vopts);

    {
        auto kb = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .width = SizeMode::Stretch, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Wrap", .badge = "F2", .active = m_viewerWordWrap, .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_viewerWordWrap = !m_viewerWordWrap;
        }
        if (Button(ui, ButtonOptions{.text = "Find", .badge = "^F", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_viewerCtrl.OpenFind();
        }
        if (Button(ui, ButtonOptions{.text = "Edit", .badge = "F4", .focusable = false, .disabled = m_viewerIsBinary, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            const FixedString<192> p = m_viewerPath;
            keel::discard(OpenCommanderEditor(p.as_ref(), false));
            return;
        }
        if (Button(ui, ButtonOptions{.text = "Close Viewer", .badge = "Esc", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            CloseCommanderSubView();
        }
    }
}

void DeckWorkbench::RenderCommanderEditor(guikit::Context& ui) {
    using namespace guikit;
    const bool isNk = is_nk_script_path(m_editorPath.as_ref());
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Tag(ui, m_editorDirty ? "MODIFIED" : "EDIT",
            TagOptions{.variant = m_editorDirty ? UiVariant::Warning : UiVariant::Success});
        Text(ui, m_editorPath.as_ref(), TextOptions{.role = TextRole::TitleSmall});
        Spacer(ui);
        if (isNk) {
            if (Button(ui, ButtonOptions{.text = "Save & Run", .icon = Icon::Play(), .size = UiSize::Sm, .style = ButtonStyle::Soft, .variant = UiVariant::Info}).clicked) {
                if (!m_editorDirty || SaveCommanderEditor()) {
                    String msg;
                    u64 appId = 0u;
                    const bool ok = RunOrFocusNkScript(m_editorPath.as_ref(), msg, appId);
                    SetStatus(msg.as_ref(), !ok);
                    m_lastLaunchTitle.assign(path_basename(m_editorPath.as_ref()));
                    m_lastLaunchOutput.assign(msg.as_ref());
                    m_lastLaunchError = !ok;
                }
            }
        }
        if (Button(ui, ButtonOptions{.text = "Save", .badge = "F2", .icon = Icon::Save(), .size = UiSize::Sm, .variant = UiVariant::Primary}).clicked) {
            keel::discard(SaveCommanderEditor());
        }
        if (Button(ui, ButtonOptions{.text = "Panels", .badge = "Esc", .icon = Icon::Close(), .size = UiSize::Sm, .style = ButtonStyle::Soft}).clicked) {
            RequestCloseCommanderEditor();
            return;
        }
    }

    CodeEditorOptions eopts{};
    eopts.showLineNumbers = true;
    eopts.showStatusBar = true;
    eopts.showIndentGuides = true;
    eopts.syntax = syntax_for_vfs_path(m_editorPath.as_ref());
    eopts.controller = m_editorCtrl;
    eopts.width = SizeMode::Stretch;
    eopts.height = SizeMode::Stretch;
    const auto eres = CodeEditor(ui, m_editorText, eopts);
    if (eres.changed) {
        m_editorDirty = true;
    }

    {
        auto kb = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .width = SizeMode::Stretch, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Save", .badge = "F2", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = m_editorDirty ? UiVariant::Primary : UiVariant::Default}).clicked) {
            keel::discard(SaveCommanderEditor());
        }
        if (Button(ui, ButtonOptions{.text = "Find", .badge = "^F", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_editorCtrl.OpenFind();
        }
        if (Button(ui, ButtonOptions{.text = "Replace", .badge = "^H", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_editorCtrl.OpenReplace();
        }
        if (Button(ui, ButtonOptions{.text = "Go to Line", .badge = "^G", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            m_editorCtrl.OpenGoToLine();
        }
        if (Button(ui, ButtonOptions{.text = "Close Editor", .badge = "Esc", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            RequestCloseCommanderEditor();
        }
    }
}

void DeckWorkbench::RenderCommanderModals(guikit::Context& ui) {
    using namespace guikit;

    // F5 Copy Modal
    if (auto modal = Modal(ui, m_copyModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(440.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Copy (F5)", .level = HeadingLevel::H3});
        char lbl[220]{};
        Text(ui, format_buf(lbl, "Copy '{}' to:", m_copySrcName.as_ref()), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        const auto inp = InputField(ui, m_copyDstInput, InputFieldOptions{.placeholder = "/data/..."});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Copy", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !trim_ws(m_copyDstInput.as_ref()).empty()) {
            const String dst = normalize_vfs_input(m_panes[1u - m_activePane].path.as_ref(), m_copyDstInput.as_ref());
            const Error ce = CopyVfsRecursive(m_copySrcPath.as_ref(), dst.as_ref());
            if (ce.is_ok()) {
                ReloadCommanderPane(0u);
                ReloadCommanderPane(1u);
                char msg[160]{};
                SetStatus(format_buf(msg, "Copied to {}", dst.as_ref()), false);
            } else {
                SetStatus("Copy failed (check target path / RW mount)", true);
            }
            modal.Close();
        }
    }

    // F6 Rename / Move Modal
    if (auto modal = Modal(ui, m_renameModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(440.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Rename / Move (F6)", .level = HeadingLevel::H3});
        char lbl[220]{};
        Text(ui, format_buf(lbl, "Rename or move '{}' to:", m_renameSrcName.as_ref()), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        const auto inp = InputField(ui, m_renameNewInput, InputFieldOptions{.placeholder = "New name or destination path"});
        {
            auto presets = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Same Folder (Rename)", .size = UiSize::Xs, .style = ButtonStyle::Soft}).clicked) {
                m_renameNewInput.assign(m_renameSrcName.as_ref());
            }
            if (Button(ui, ButtonOptions{.text = "Opposite Pane (Move)", .size = UiSize::Xs, .style = ButtonStyle::Soft}).clicked) {
                m_renameNewInput = join_vfs_path(m_panes[1u - m_activePane].path.as_ref(), m_renameSrcName.as_ref());
            }
        }
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Apply", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !trim_ws(m_renameNewInput.as_ref()).empty()) {
            const String baseDir = parent_vfs_path(m_renameOldPath.as_ref());
            const String newPath = normalize_vfs_input(baseDir.as_ref(), m_renameNewInput.as_ref());
            const Error e = MoveOrRenameVfs(m_renameOldPath.as_ref(), newPath.as_ref(), m_renameIsDir);
            if (e.is_ok()) {
                const String newName = String::from(path_basename(newPath.as_ref()));
                const String newDir = parent_vfs_path(newPath.as_ref());
                ReloadCommanderPane(0u, (m_panes[0].path.as_ref() == newDir.as_ref()) ? newName.as_ref() : StringRef{});
                ReloadCommanderPane(1u, (m_panes[1].path.as_ref() == newDir.as_ref()) ? newName.as_ref() : StringRef{});
                char msg[160]{};
                SetStatus(format_buf(msg, "Moved/renamed to {}", newPath.as_ref()), false);
            } else {
                SetStatus("Rename / Move failed", true);
            }
            modal.Close();
        }
    }

    // F7 Mkdir Modal
    if (auto modal = Modal(ui, m_mkdirModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(390.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Create Directory (F7)", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_mkdirNameInput, InputFieldOptions{.placeholder = "Folder name"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Create", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !trim_ws(m_mkdirNameInput.as_ref()).empty()) {
            const String full = normalize_vfs_input(m_panes[m_activePane].path.as_ref(), m_mkdirNameInput.as_ref());
            const Error e = m_backend.makeDir(full.as_ref());
            if (e.is_ok()) {
                const String createdName = String::from(path_basename(full.as_ref()));
                ReloadCommanderPane(m_activePane, createdName.as_ref());
                if (m_panes[1u - m_activePane].path.as_ref() == m_panes[m_activePane].path.as_ref()) {
                    ReloadCommanderPane(1u - m_activePane);
                }
                SetStatus("Directory created", false);
            } else {
                SetStatus("mkdir failed", true);
            }
            modal.Close();
        }
    }

    // Shift+F4 New File Modal
    if (auto modal = Modal(ui, m_newFileModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(400.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Create & Edit File (Shift+F4)", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_newFileNameInput, InputFieldOptions{.placeholder = "File name (e.g. script.nk)"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Edit", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !trim_ws(m_newFileNameInput.as_ref()).empty()) {
            const String full = normalize_vfs_input(m_panes[m_activePane].path.as_ref(), m_newFileNameInput.as_ref());
            modal.Close();
            keel::discard(OpenCommanderEditor(full.as_ref(), true));
        }
    }

    // F8 Delete Modal
    if (auto modal = Modal(ui, m_deleteModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(410.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Confirm Delete (F8)", .level = HeadingLevel::H3});
        Text(ui, m_deleteTargetPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
        if (m_deleteIsDir) {
            Text(ui, "Directory and all its contents will be deleted.",
                 TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Warning});
        }
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if (Button(ui, ButtonOptions{.text = "Delete", .variant = UiVariant::Danger}).clicked) {
            const Error e = RemoveVfsRecursive(m_deleteTargetPath.as_ref(), m_deleteIsDir);
            if (e.is_ok()) {
                ReloadCommanderPane(0u);
                ReloadCommanderPane(1u);
                SetStatus("Deleted entry", false);
            } else {
                SetStatus("Delete failed", true);
            }
            modal.Close();
        }
    }

    // Unsaved Editor Changes Modal
    if (auto modal = Modal(ui, m_editorDiscardModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(420.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Unsaved Changes", .level = HeadingLevel::H3});
        Text(ui, m_editorPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
        Text(ui, "Save changes before closing the editor?", TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) {
            modal.Close();
        }
        if (Button(ui, ButtonOptions{.text = "Discard", .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            m_editorDirty = false;
            modal.Close();
            CloseCommanderSubView();
        }
        if (Button(ui, ButtonOptions{.text = "Save", .variant = UiVariant::Primary}).clicked) {
            if (SaveCommanderEditor()) {
                modal.Close();
                CloseCommanderSubView();
            }
        }
    }
}

void DeckWorkbench::RenderTerminal(guikit::Context& ui) {
    using namespace guikit;
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Heading(ui, HeadingOptions{.label = "Terminal", .level = HeadingLevel::H2, .width = AxisSize::Fit()});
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
        SubmitTerminalLine(cres.submittedCommand);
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

void DeckWorkbench::RenderHardware(guikit::Context& ui) {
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

    if (auto bar = TabBar(ui, m_hardwareTab, TabBarOptions{.style = TabBarStyle::Underline})) {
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
    for (usize i = 0u; i < m_runningApps.size(); ++i) {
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
        .tooltip = "Storage & mount status (Hardware)"
    }).clicked) {
        SetHardwareTab(0);
        SetSection(DeckSection::Hardware);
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
            SetSection(DeckSection::Hardware);
        }
    }
    sb.Spacer();
    sb.Segment(StatusItemOptions{
        .text = m_statusMsg.as_ref(),
        .color = m_statusIsError ? StateColor{.normal = Color::Hex(0xEF4444)} : StateColor{},
        .priority = -1
    });
    sb.Separator();
    sb.Segment(StatusItemOptions{.text = "Alt+1..5 · Alt+Tab · Ctrl+Esc", .priority = -2});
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
        for (usize i = 0u; i < m_runningApps.size(); ++i) {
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
            if (bar.Option(m_section, DeckSection::Shortcuts, ActivityBarItem{.icon = Icon::Flash(), .text = "Shortcuts", .tooltip = "Quick Launch Shortcuts (Alt+1)"}).changed) {
                m_lastOsSection = DeckSection::Shortcuts;
            }
            if (bar.Option(m_section, DeckSection::Commander, ActivityBarItem{.icon = Icon::Folder(), .text = "Commander", .tooltip = "Dual-Pane File Commander (Alt+2)"}).changed) {
                m_lastOsSection = DeckSection::Commander;
            }
            if (bar.Option(m_section, DeckSection::Terminal, ActivityBarItem{.icon = Icon::RunSection(), .text = "Terminal", .tooltip = "NumKit & System Terminal (Alt+3)"}).changed) {
                m_lastOsSection = DeckSection::Terminal;
            }
            if (bar.Option(m_section, DeckSection::Processes, ActivityBarItem{.icon = Icon::LineChart(), .text = "Processes", .tooltip = "Processes & Threads (Alt+4)", .badge = procBadge}).changed) {
                m_lastOsSection = DeckSection::Processes;
                m_forceSnapshot = true;
            }
            if (bar.Option(m_section, DeckSection::Hardware, ActivityBarItem{.icon = Icon::Info(), .text = "Hardware", .tooltip = "Hardware & Bus Telemetry (Alt+5)"}).changed) {
                m_lastOsSection = DeckSection::Hardware;
                m_forceSnapshot = true;
            }

            if (!m_runningApps.empty()) {
                bar.Separator();
                for (usize i = 0u; i < m_runningApps.size(); ++i) {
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
            if (bar.Option(m_section, DeckSection::Settings, ActivityBarItem{.icon = Icon::Settings(), .text = "Settings", .tooltip = "System Settings (F9 / Alt+9)"}).changed) {
                m_lastOsSection = DeckSection::Settings;
            }
            if (bar.Action(ActivityBarItem{.icon = Icon::Stop(), .text = "Power", .tooltip = "Power & Reboot Menu (F10 / Alt+0)"}).clicked) {
                m_powerModalOpen = true;
            }
        }

        {
            auto body = Column(ui, ColumnOptions{.gap = 10.0f, .padding = Padding::All(14.0f), .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            switch (m_section) {
                case DeckSection::Shortcuts:  RenderShortcuts(ui); break;
                case DeckSection::Commander:  RenderCommander(ui); break;
                case DeckSection::Terminal:   RenderTerminal(ui); break;
                case DeckSection::Processes:  RenderProcesses(ui); break;
                case DeckSection::Hardware:   RenderHardware(ui); break;
                case DeckSection::Settings:   RenderSettings(ui, win); break;
                case DeckSection::RunningApp: RenderRunningAppView(ui); break;
            }
        }
    }

    RenderStatusBar(ui);
    RenderPowerModal(ui, win);
}

} // namespace cmdeck::shell
