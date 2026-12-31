#include "cmdeck/shell/shell_utils.hpp"

#include "cmdeck/abi/extensions.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/time.h"

namespace cmdeck::shell {
using namespace keel;

namespace {

[[nodiscard]] StringRef kind_to_str(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return "app";
        case DeckShortcutKind::Script: return "script";
        case DeckShortcutKind::Driver: return "driver";
        case DeckShortcutKind::Folder: return "folder";
    }
    return "app";
}

[[nodiscard]] bool parse_kind(StringRef s, DeckShortcutKind& out) noexcept {
    if (s == "app")    { out = DeckShortcutKind::App; return true; }
    if (s == "script") { out = DeckShortcutKind::Script; return true; }
    if (s == "driver") { out = DeckShortcutKind::Driver; return true; }
    if (s == "folder") { out = DeckShortcutKind::Folder; return true; }
    return false;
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

[[nodiscard]] bool compare_dir_entries(
    const DeckDirEntry& a,
    const DeckDirEntry& b,
    CommanderSortKey sortKey,
    bool sortAsc
) noexcept {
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
                cmp = CompareAsciiIcase(ClassifyDirEntryKind(a), ClassifyDirEntryKind(b));
                if (cmp == 0) {
                    cmp = CompareAsciiIcase(path_extension(a.name.as_ref()), path_extension(b.name.as_ref()));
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
        cmp = CompareAsciiIcase(a.name.as_ref(), b.name.as_ref());
        if (cmp == 0 && a.name.as_ref() != b.name.as_ref()) {
            cmp = (a.name.as_ref() < b.name.as_ref()) ? -1 : 1;
        }
    }
    return sortAsc ? (cmp < 0) : (cmp > 0);
}

[[nodiscard]] bool compare_ws_vars(
    const DeckWorkspaceVar& a,
    const DeckWorkspaceVar& b,
    WorkspaceSortKey sortKey,
    bool sortAsc
) noexcept {
    i32 cmp = 0;
    switch (sortKey) {
        case WorkspaceSortKey::Type:
            cmp = CompareAsciiIcase(a.type_text.as_ref(), b.type_text.as_ref());
            break;
        case WorkspaceSortKey::Size:
            if (a.elem_count != b.elem_count) {
                cmp = (a.elem_count < b.elem_count) ? -1 : 1;
            }
            break;
        case WorkspaceSortKey::Bytes:
            if (a.byte_size != b.byte_size) {
                cmp = (a.byte_size < b.byte_size) ? -1 : 1;
            }
            break;
        case WorkspaceSortKey::Name:
        default:
            break;
    }
    if (cmp == 0) {
        cmp = CompareAsciiIcase(a.name.as_ref(), b.name.as_ref());
        if (cmp == 0 && a.name.as_ref() != b.name.as_ref()) {
            cmp = (a.name.as_ref() < b.name.as_ref()) ? -1 : 1;
        }
    }
    return sortAsc ? (cmp < 0) : (cmp > 0);
}

} // namespace

StringRef TrimWs(StringRef s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1u);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1u);
    }
    return s;
}

StringRef PopPipeToken(StringRef& rest) noexcept {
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

void AppendSanitizedPipeText(String& dst, StringRef s) {
    for (usize i = 0u; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '|' || c == '\r' || c == '\n') {
            dst.push_back(' ');
        } else {
            dst.push_back(c);
        }
    }
}

FixedString<48> SanitizeSessionCustomTitle(StringRef raw) noexcept {
    String tmp;
    AppendSanitizedPipeText(tmp, raw);
    const StringRef trimmed = TrimWs(tmp.as_ref());
    FixedString<48> out{};
    out.assign(trimmed);
    return out;
}

void EncodeHistoryLine(String& dst, StringRef cmd) {
    for (usize i = 0u; i < cmd.size(); ++i) {
        const char c = cmd[i];
        if (c == '\\') {
            dst.append("\\\\");
        } else if (c == '\n') {
            dst.append("\\n");
        } else if (c == '\r') {
            continue;
        } else {
            dst.push_back(c);
        }
    }
}

String DecodeHistoryLine(StringRef line) {
    String out;
    out.reserve(line.size());
    for (usize i = 0u; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && i + 1u < line.size()) {
            const char nxt = line[i + 1u];
            if (nxt == 'n') {
                out.push_back('\n');
                ++i;
                continue;
            }
            if (nxt == '\\') {
                out.push_back('\\');
                ++i;
                continue;
            }
        }
        if (c != '\r') {
            out.push_back(c);
        }
    }
    return out;
}

StringRef ShortcutKindToBadge(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return "APP";
        case DeckShortcutKind::Script: return "M";
        case DeckShortcutKind::Driver: return "DRV";
        case DeckShortcutKind::Folder: return "DIR";
    }
    return "APP";
}

guikit::UiVariant ShortcutKindToVariant(DeckShortcutKind k) noexcept {
    switch (k) {
        case DeckShortcutKind::App:    return guikit::UiVariant::Primary;
        case DeckShortcutKind::Script: return guikit::UiVariant::Info;
        case DeckShortcutKind::Driver: return guikit::UiVariant::Warning;
        case DeckShortcutKind::Folder: return guikit::UiVariant::Success;
    }
    return guikit::UiVariant::Default;
}

String JoinVfsPath(StringRef dir, StringRef name) {
    PathBuf p;
    path_join_into(dir, name, p);
    return String::from(path_normalize_buf(p.as_ref()).as_ref());
}

String ParentVfsPath(StringRef path) {
    const StringRef d = path_dirname(path);
    if (d.empty()) return String::from("/");
    return String::from(d);
}

String NormalizeVfsInput(StringRef baseDir, StringRef rawInput) {
    const StringRef t = TrimWs(rawInput);
    if (t.empty()) return String::from(baseDir.empty() ? StringRef("/") : baseDir);
    if (t.front() == '/') {
        PathBuf norm;
        path_normalize_into(t, norm);
        return norm.as_ref().empty() ? String::from("/") : String::from(norm.as_ref());
    }
    return JoinVfsPath(baseDir, t);
}

ArrayRef<StringRef> DefaultCommanderBookmarks() noexcept {
    static constexpr StringRef kBookmarks[] = {
        "/data",
        "/data/apps",
        "/data/scripts",
        "/data/drivers",
        "/data/m/packages",
        "/data/etc",
        "/data/logs",
        "/boot",
        "/boot/EFI/BOOT",
        "/",
    };
    return ArrayRef<StringRef>(kBookmarks, sizeof(kBookmarks) / sizeof(kBookmarks[0]));
}

StringRef FormatBytesShort(u64 bytes, char* buf, usize cap) noexcept {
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

StringRef FormatUptimeShort(u64 ms, char* buf, usize cap) noexcept {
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

StringRef FormatMtimeUtc(i64 mtimeNs, char* buf, usize cap) noexcept {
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

u64 MonotonicMsSafe() noexcept {
    return as<u64>(keel::monotonic_ns() / 1000000ULL);
}

i32 CompareAsciiIcase(StringRef a, StringRef b) noexcept {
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

bool StartsWithIcase(StringRef text, StringRef prefix) noexcept {
    if (prefix.size() > text.size()) return false;
    for (usize i = 0u; i < prefix.size(); ++i) {
        if (to_ascii_lower(text[i]) != to_ascii_lower(prefix[i])) return false;
    }
    return true;
}

bool ContainsIcase(StringRef haystack, StringRef needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    const usize limit = haystack.size() - needle.size();
    for (usize i = 0u; i <= limit; ++i) {
        if (StartsWithIcase(haystack.substr(i), needle)) return true;
    }
    return false;
}

bool IsHiddenEntryName(StringRef name) noexcept {
    return !name.empty() && name.front() == '.';
}

StringRef ClassifyDirEntryKind(const DeckDirEntry& e) noexcept {
    if (e.is_dir) return "DIR";
    if (is_app_path(e.name.as_ref())) return "APP";
    if (is_m_script_path(e.name.as_ref())) return "M";
    if (is_drv_path(e.name.as_ref())) return "DRV";
    const StringRef ext = path_extension(e.name.as_ref());
    if (ext == ".efi" || ext == ".EFI") return "EFI";
    if (ext == ".bak" || ext == ".BAK") return "BAK";
    if (ext == ".log" || ext == ".txt" || ext == ".cfg" || ext == ".json" || ext == ".md") return "TXT";
    return "FILE";
}

void SortDirEntries(Array<DeckDirEntry>& entries, CommanderSortKey sortKey, bool sortAsc) noexcept {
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

StringRef CommanderSortKeyToCfg(CommanderSortKey k) noexcept {
    switch (k) {
        case CommanderSortKey::DateModified: return "date";
        case CommanderSortKey::Type:         return "type";
        case CommanderSortKey::Size:         return "size";
        case CommanderSortKey::Name:
        default:                             return "name";
    }
}

CommanderSortKey ParseCommanderSortKeyCfg(StringRef s) noexcept {
    if (s == "date") return CommanderSortKey::DateModified;
    if (s == "type") return CommanderSortKey::Type;
    if (s == "size") return CommanderSortKey::Size;
    return CommanderSortKey::Name;
}

void ClampHiddenCommanderSortKey(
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

void EnsureCommanderSortColumnVisible(
    CommanderSortKey sortKey,
    bool& showDateModified,
    bool& showType,
    bool& showSize
) noexcept {
    if (sortKey == CommanderSortKey::DateModified) showDateModified = true;
    else if (sortKey == CommanderSortKey::Type) showType = true;
    else if (sortKey == CommanderSortKey::Size) showSize = true;
}

StringRef WorkspaceSortKeyToCfg(WorkspaceSortKey k) noexcept {
    switch (k) {
        case WorkspaceSortKey::Type:  return "type";
        case WorkspaceSortKey::Size:  return "size";
        case WorkspaceSortKey::Bytes: return "bytes";
        case WorkspaceSortKey::Name:
        default:                      return "name";
    }
}

WorkspaceSortKey ParseWorkspaceSortKeyCfg(StringRef s) noexcept {
    if (s == "type")  return WorkspaceSortKey::Type;
    if (s == "size")  return WorkspaceSortKey::Size;
    if (s == "bytes") return WorkspaceSortKey::Bytes;
    return WorkspaceSortKey::Name;
}

void ClampHiddenWorkspaceSortKey(
    bool showType,
    bool showSize,
    bool showBytes,
    WorkspaceSortKey& sortKey
) noexcept {
    if ((sortKey == WorkspaceSortKey::Type && !showType) ||
        (sortKey == WorkspaceSortKey::Size && !showSize) ||
        (sortKey == WorkspaceSortKey::Bytes && !showBytes)) {
        sortKey = WorkspaceSortKey::Name;
    }
}

void EnsureWorkspaceSortColumnVisible(
    WorkspaceSortKey sortKey,
    bool& showType,
    bool& showSize,
    bool& showBytes
) noexcept {
    if (sortKey == WorkspaceSortKey::Type) showType = true;
    else if (sortKey == WorkspaceSortKey::Size) showSize = true;
    else if (sortKey == WorkspaceSortKey::Bytes) showBytes = true;
}

void SortWorkspaceVars(Array<DeckWorkspaceVar>& vars, WorkspaceSortKey sortKey, bool sortAsc) noexcept {
    for (usize i = 1u; i < vars.size(); ++i) {
        DeckWorkspaceVar cur = keel::move(vars[i]);
        usize j = i;
        while (j > 0u && compare_ws_vars(cur, vars[j - 1u], sortKey, sortAsc)) {
            vars[j] = keel::move(vars[j - 1u]);
            --j;
        }
        vars[j] = keel::move(cur);
    }
}

guikit::SyntaxConfig MakeMSyntaxConfig() noexcept {
    static constexpr StringRef kMBuiltins[] = {
        "pwd", "cd", "ls", "dir", "cat", "type", "writefile", "mkdir", "rm", "rmdir",
        "cp", "copyfile", "mv", "movefile", "uname", "uptime", "uptimems", "cputemp",
        "mem", "disks", "lsusb", "lspci", "lsdrv", "loaddrv", "ps", "spawn", "run",
        "kill", "net", "setip", "bootnext", "armbootnext", "clearbootnext", "dmesg",
        "reboot", "boothost", "poweroff", "lscpu",
        "figure", "subplot", "hold", "plot", "scatter", "bar", "stem", "stairs", "area",
        "histogram", "hist", "imagesc", "heatmap", "contour", "contourf", "surf", "mesh",
        "plot3", "polarplot", "pie", "title", "xlabel", "ylabel", "zlabel",
        "xlim", "ylim", "zlim", "view", "grid", "legend", "colorbar", "colormap", "clf", "close",
        "who", "whos", "clear", "clc", "help", "which", "exist", "format",
        "disp", "fprintf", "sprintf", "eval", "feval", "isempty", "isnan", "isinf",
        "linspace", "logspace", "meshgrid", "zeros", "ones", "eye", "rand", "randn",
        "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "exp", "log", "log10",
        "sqrt", "abs", "round", "floor", "ceil", "mod", "rem", "sum", "mean", "std",
        "min", "max", "diff", "cumsum", "reshape", "transpose", "length", "numel", "size",
        "inv", "det", "eig", "svd", "lu", "qr", "chol", "norm", "rank", "poly", "roots",
        "interp1", "integral", "strcmp", "strcmpi", "contains", "split", "join", "replace",
        "num2str", "int2str", "dec2hex", "hex2dec", "pi", "inf", "nan", "eps", "ans"
    };
    guikit::SyntaxConfig sc = guikit::SyntaxConfig::Matlab();
    sc.languageName = "M";
    sc.builtins = ArrayRef<StringRef>(kMBuiltins, sizeof(kMBuiltins) / sizeof(kMBuiltins[0]));
    return sc;
}

Optional<guikit::SyntaxConfig> SyntaxForVfsPath(StringRef vfsPath) noexcept {
    const StringRef ext = path_extension(vfsPath);
    if (ext == ".m" || ext == ".M") {
        return MakeMSyntaxConfig();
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

Error CopyVfsRecursive(IDeckSystemBackend& backend, StringRef srcPath, StringRef dstPath, usize depth) {
    if (depth > 16u || srcPath.empty() || dstPath.empty()) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    if (dstPath == srcPath ||
        (dstPath.starts_with(srcPath) && dstPath.size() > srcPath.size() && dstPath[srcPath.size()] == '/')) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    Array<DeckDirEntry> children;
    if (backend.listDir(srcPath, children).is_ok()) {
        const Error me = backend.makeDir(dstPath);
        if (me.is_err()) return me;
        for (usize i = 0u; i < children.size(); ++i) {
            const String cs = JoinVfsPath(srcPath, children[i].name.as_ref());
            const String cd = JoinVfsPath(dstPath, children[i].name.as_ref());
            const Error ce = CopyVfsRecursive(backend, cs.as_ref(), cd.as_ref(), depth + 1u);
            if (ce.is_err()) return ce;
        }
        return Error::ok();
    }
    return backend.copyFile(srcPath, dstPath);
}

Error RemoveVfsRecursive(IDeckSystemBackend& backend, StringRef targetPath, bool isDir, usize depth) {
    if (depth > 16u || targetPath.empty() || targetPath == "/" || targetPath == "/data" || targetPath == "/boot") {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    if (isDir) {
        Array<DeckDirEntry> children;
        if (backend.listDir(targetPath, children).is_ok()) {
            for (usize i = 0u; i < children.size(); ++i) {
                const String cp = JoinVfsPath(targetPath, children[i].name.as_ref());
                const Error ce = RemoveVfsRecursive(backend, cp.as_ref(), children[i].is_dir, depth + 1u);
                if (ce.is_err()) return ce;
            }
        }
    }
    return backend.removePath(targetPath);
}

Error MoveOrRenameVfs(IDeckSystemBackend& backend, StringRef srcPath, StringRef dstPath, bool isDir) {
    if (srcPath.empty() || dstPath.empty()) return Error{ErrorCode::InvalidArgument, 0};
    if (srcPath == dstPath) return Error::ok();
    if (isDir && dstPath.starts_with(srcPath) && dstPath.size() > srcPath.size() && dstPath[srcPath.size()] == '/') {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    const Error re = backend.renamePath(srcPath, dstPath);
    if (re.is_ok()) return Error::ok();
    const Error ce = CopyVfsRecursive(backend, srcPath, dstPath);
    if (ce.is_err()) return ce;
    return RemoveVfsRecursive(backend, srcPath, isDir);
}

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
    s.title.assign("Signal & Surface Demo (.m)");
    s.target.assign("/data/scripts/signals.m");
    s.cwd.assign("/data/scripts");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Script;
    s.title.assign("Welcome Script (.m)");
    s.target.assign("/data/scripts/welcome.m");
    s.cwd.assign("/data/scripts");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Driver;
    s.title.assign("Load Diag Driver");
    s.target.assign("/data/drivers/diag.drv");
    out.push_back(s);

    s = {};
    s.kind = DeckShortcutKind::Folder;
    s.title.assign("M Packages");
    s.target.assign("/data/m/packages");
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
        line = TrimWs(line);
        if (line.empty() || line.front() == '#') continue;

        const StringRef kindTok = TrimWs(PopPipeToken(line));
        const StringRef titleTok = TrimWs(PopPipeToken(line));
        const StringRef targetTok = TrimWs(PopPipeToken(line));
        const StringRef argsTok = TrimWs(PopPipeToken(line));
        const StringRef cwdTok = TrimWs(PopPipeToken(line));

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
        AppendSanitizedPipeText(out, s.title.as_ref());
        out.push_back('|');
        AppendSanitizedPipeText(out, s.target.as_ref());
        out.push_back('|');
        AppendSanitizedPipeText(out, s.args.as_ref());
        out.push_back('|');
        AppendSanitizedPipeText(out, s.cwd.as_ref());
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

} // namespace cmdeck::shell
