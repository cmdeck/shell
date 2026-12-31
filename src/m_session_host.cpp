#include "cmdeck/shell/m_session_host.hpp"

#include "guikit/plot/figure_document.hpp"
#include "guikit/plot/in_memory_figure_host.hpp"
#include "keel/atomic.h"
#include "keel/exception.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/hwinfo.h"
#include "keel/math.h"
#include "keel/number.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"
#include "keel/sync.h"
#include "keel/thread.h"
#include "numkit/engine/engine.hpp"
#include "numkit/engine/plugin_loader.hpp"
#include "numkit/linalg.hpp"
#include "numkit/m_lang/lang.hpp"
#include "numkit/m_lang/lexer.hpp"
#include "numkit/math.hpp"
#include "numkit/os.hpp"
#include "numkit/str.hpp"
#include "numkit/sys/system_provider.hpp"
#include "numkit/sys/vfs.hpp"
#include "numkit/value/error.hpp"
#include "numkit/value/struct_ops.hpp"
#include "numkit/value/tensor_ops.hpp"
#include "numkit/value/text_format.hpp"

#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
#include "keel/ipc.h"
#if defined(CMDECK_SHELL_HAS_AUDIO)
#include "numkit/audio.hpp"
#endif
#include "numkit/dsp.hpp"
#include "numkit/hdf5.hpp"
#include "numkit/ide/ide_protocol.hpp"
#include "numkit/ide/ide_session.hpp"
#include "numkit/io.hpp"
#include "numkit/pkg.hpp"
#include "numkit/signal.hpp"
#include "numkit/table.hpp"
#endif

namespace cmdeck::shell {
namespace {

using numkit::CallContext;
using numkit::DisplayFormat;
using numkit::DisplayLineSpacing;
using numkit::Value;
using numkit::ValueType;

[[nodiscard]] char to_lower_ascii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? keel::as<char>(c + ('a' - 'A')) : c;
}

[[nodiscard]] bool is_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

[[nodiscard]] bool starts_with_icase(keel::StringRef text, keel::StringRef prefix) noexcept {
    if (prefix.size() > text.size()) return false;
    for (keel::usize i = 0u; i < prefix.size(); ++i) {
        if (to_lower_ascii(text[i]) != to_lower_ascii(prefix[i])) return false;
    }
    return true;
}

[[nodiscard]] bool equals_icase(keel::StringRef a, keel::StringRef b) noexcept {
    if (a.size() != b.size()) return false;
    for (keel::usize i = 0u; i < a.size(); ++i) {
        if (to_lower_ascii(a[i]) != to_lower_ascii(b[i])) return false;
    }
    return true;
}

[[nodiscard]] keel::String normalize_vfs_path(keel::StringRef cwd, keel::StringRef inputPath) {
    keel::StringRef trimmed = inputPath.trim();
    if (trimmed == "~") {
        return keel::String::from("/data");
    }
    if (trimmed.starts_with("~/")) {
        keel::PathBuf homeTmp;
        keel::PathBuf homeNorm;
        keel::path_join_into("/data", trimmed.substr(2u), homeTmp);
        keel::path_normalize_into(homeTmp.as_ref(), homeNorm);
        keel::String out = keel::String::from(homeNorm.as_ref());
        if (out.empty()) return keel::String::from("/data");
        if (out.front() != '/') {
            keel::String prefixed = keel::String::from("/");
            prefixed.append(out.as_ref());
            return prefixed;
        }
        return out;
    }
    if (trimmed.empty() || trimmed == ".") {
        keel::PathBuf norm;
        keel::path_normalize_into(cwd.empty() ? keel::StringRef("/data") : cwd, norm);
        keel::String res = keel::String::from(norm.as_ref());
        if (res.empty() || res.front() != '/') {
            keel::String prefixed = keel::String::from("/");
            prefixed.append(res.as_ref());
            return prefixed;
        }
        return res;
    }
    keel::PathBuf joined;
    if (trimmed.front() == '/') {
        keel::path_normalize_into(trimmed, joined);
    } else {
        keel::PathBuf tmp;
        keel::path_join_into(cwd.empty() ? keel::StringRef("/data") : cwd, trimmed, tmp);
        keel::path_normalize_into(tmp.as_ref(), joined);
    }
    keel::String out = keel::String::from(joined.as_ref());
    if (out.empty()) return keel::String::from("/");
    if (out.front() != '/') {
        keel::String prefixed = keel::String::from("/");
        prefixed.append(out.as_ref());
        return prefixed;
    }
    return out;
}

[[nodiscard]] bool resolve_sandbox_host_path(keel::StringRef sandboxRoot,
                                             keel::StringRef vfsPath,
                                             keel::String& outHost) {
    if (sandboxRoot.empty()) return false;
    keel::PathBuf norm;
    keel::path_normalize_into(vfsPath.empty() ? keel::StringRef("/") : vfsPath, norm);
    keel::StringRef rel = norm.as_ref();
    if (rel == "/") {
        outHost = keel::String::from(sandboxRoot);
        return true;
    }
    while (!rel.empty() && rel.front() == '/') rel.remove_prefix(1u);
    if (rel.starts_with("..") || rel.find("/../") != keel::kInvalidIndex) {
        return false;
    }
    outHost = keel::path_join(sandboxRoot, rel);
    return true;
}

[[nodiscard]] keel::String map_host_or_vfs_to_vfs(keel::StringRef sandboxRoot,
                                                  keel::StringRef fallbackVfsCwd,
                                                  keel::StringRef rawPath) {
    keel::StringRef trimmed = rawPath.trim();
    if (trimmed.empty()) {
        return normalize_vfs_path("/data", fallbackVfsCwd);
    }
    if (!sandboxRoot.empty()) {
        keel::PathBuf normRoot;
        keel::PathBuf normIn;
        keel::path_normalize_into(sandboxRoot, normRoot);
        keel::path_normalize_into(trimmed, normIn);
        const keel::StringRef rRef = normRoot.as_ref();
        const keel::StringRef inRef = normIn.as_ref();
        if (!rRef.empty() && starts_with_icase(inRef, rRef)) {
            if (inRef.size() == rRef.size()) {
                return keel::String::from("/");
            }
            if (inRef[rRef.size()] == '/') {
                return normalize_vfs_path("/data", inRef.substr(rRef.size()));
            }
        }
    }
    return normalize_vfs_path(fallbackVfsCwd, trimmed);
}

[[nodiscard]] bool line_has_m_continuation(keel::StringRef line) noexcept {
    bool inDQuote = false;
    bool inSQuote = false;
    for (keel::usize i = 0u; i < line.size(); ++i) {
        const char c = line[i];
        if (inDQuote) {
            if (c == '"') {
                if (i + 1u < line.size() && line[i + 1u] == '"') {
                    ++i;
                } else {
                    inDQuote = false;
                }
            }
            continue;
        }
        if (inSQuote) {
            if (c == '\'') {
                if (i + 1u < line.size() && line[i + 1u] == '\'') {
                    ++i;
                } else {
                    inSQuote = false;
                }
            }
            continue;
        }
        if (c == '%') return false;
        if (c == '"') {
            inDQuote = true;
            continue;
        }
        if (c == '\'') {
            const bool isTranspose = (i > 0u) &&
                (is_ident_char(line[i - 1u]) || line[i - 1u] == ')' ||
                 line[i - 1u] == ']' || line[i - 1u] == '}' || line[i - 1u] == '.');
            if (!isTranspose) inSQuote = true;
            continue;
        }
        if (c == '.' && i + 2u < line.size() && line[i + 1u] == '.' && line[i + 2u] == '.') {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool has_unclosed_m_block_comment(keel::StringRef src) noexcept {
    keel::i32 depth = 0;
    keel::usize start = 0u;
    auto checkLine = [&](keel::StringRef line) noexcept {
        keel::StringRef t = line.trim();
        if (t == "%{") {
            ++depth;
        } else if (t == "%}" && depth > 0) {
            --depth;
        }
    };
    for (keel::usize i = 0u; i < src.size(); ++i) {
        if (src[i] == '\n') {
            checkLine(src.substr(start, i - start));
            start = i + 1u;
        }
    }
    checkLine(src.substr(start));
    return depth > 0;
}

[[nodiscard]] keel::String format_eval_error(const numkit::Engine::EvalResult& r) {
    keel::String out;
    if (!r.errorFile.empty()) {
        out.append(r.errorFile.as_ref());
        out.append(": ");
    }
    if (r.errorLine > 0) {
        out.append(keel::format("line {}, column {}: ", r.errorLine, r.errorCol).as_ref());
    }
    out.append(r.errorMessage.as_ref());
    if (!r.errorContext.empty()) {
        out.append(" (");
        out.append(r.errorContext.as_ref());
        out.append(")");
    }
    for (keel::usize i = 0u; i < r.errorStack.size(); ++i) {
        const auto& fr = r.errorStack[i];
        if (r.errorStack.size() == 1u && fr.file.empty()) break;
        if (!fr.file.empty() && fr.line > 0) {
            out.append(keel::format("\n  in {} ({}:{})", fr.name, fr.file, fr.line).as_ref());
        } else if (fr.line > 0) {
            out.append(keel::format("\n  in {} (line {})", fr.name, fr.line).as_ref());
        } else if (!fr.name.empty()) {
            out.append(keel::format("\n  in {}", fr.name).as_ref());
        }
    }
    return out;
}

// Thin `IFigureHost` wrapper over `InMemoryFigureHost` allowing in-place plotting mutations to
// bump `SceneGeneration()`, per-axes `hold on` / `hold off` tracking, and external mutex synchronization
// between the GUI render thread and the session's background M worker thread.
class SessionFigureHost final : public guikit::plot::IFigureHost {
public:
    SessionFigureHost() = default;

    [[nodiscard]] keel::Mutex& mutex() const noexcept { return m_figMtx; }
    [[nodiscard]] guikit::plot::InMemoryFigureHost& inner() noexcept { return m_inner; }
    [[nodiscard]] const guikit::plot::InMemoryFigureHost& inner() const noexcept { return m_inner; }

    void bumpGeneration() noexcept { ++m_extraGen; }

    [[nodiscard]] bool isAxesHoldOn(keel::i32 axesId) const noexcept {
        for (keel::usize i = 0u; i < m_holdAxesIds.size(); ++i) {
            if (m_holdAxesIds[i] == axesId) return true;
        }
        return false;
    }

    void setAxesHold(keel::i32 axesId, bool holdOn) {
        for (keel::usize i = 0u; i < m_holdAxesIds.size(); ++i) {
            if (m_holdAxesIds[i] == axesId) {
                if (!holdOn) m_holdAxesIds.erase(i);
                return;
            }
        }
        if (holdOn) m_holdAxesIds.push_back(axesId);
    }

    void clearHoldStates() noexcept { m_holdAxesIds.clear(); }

    [[nodiscard]] keel::u64 SceneGeneration() const noexcept override {
        return m_inner.SceneGeneration() + m_extraGen;
    }
    [[nodiscard]] keel::usize FigureCount() const noexcept override { return m_inner.FigureCount(); }
    [[nodiscard]] guikit::plot::FigureSummary FigureSummaryAt(keel::usize index) const override {
        return m_inner.FigureSummaryAt(index);
    }
    [[nodiscard]] keel::i32 ActiveFigureId() const noexcept override { return m_inner.ActiveFigureId(); }

    bool TryGetFigureScene(keel::i32 figId,
                           keel::u64 expectedGen,
                           keel::Arena& arena,
                           guikit::plot::FigureSceneView& outScene) override {
        return m_inner.TryGetFigureScene(figId, expectedGen, arena, outScene);
    }

    void CommitAxesLimits(keel::i32 figId, keel::i32 axesId, const guikit::plot::AxesLimitsCommit& commit) override {
        m_inner.CommitAxesLimits(figId, axesId, commit);
    }
    void ResetAxesView(keel::i32 figId, keel::i32 axesId) override {
        m_inner.ResetAxesView(figId, axesId);
    }
    void CommitAxesView3D(keel::i32 figId, keel::i32 axesId, keel::f64 azDeg, keel::f64 elDeg) override {
        m_inner.CommitAxesView3D(figId, axesId, azDeg, elDeg);
    }
    void SetAxesGrid(keel::i32 figId, keel::i32 axesId, bool majorOn, bool minorOn) override {
        m_inner.SetAxesGrid(figId, axesId, majorOn, minorOn);
    }
    void ToggleAxesLegend(keel::i32 figId, keel::i32 axesId) override {
        m_inner.ToggleAxesLegend(figId, axesId);
    }
    void ToggleAxesColorbar(keel::i32 figId, keel::i32 axesId) override {
        m_inner.ToggleAxesColorbar(figId, axesId);
    }
    void ToggleSeriesVisible(keel::i32 figId, keel::i32 axesId, keel::i32 seriesId) override {
        m_inner.ToggleSeriesVisible(figId, axesId, seriesId);
    }
    void SetFigureColormap(keel::i32 figId, keel::i32 axesId, keel::StringRef cmapName) override {
        m_inner.SetFigureColormap(figId, axesId, cmapName);
    }
    void ApplyStylePatch(keel::i32 figId, keel::i32 targetAxesId, const guikit::plot::FigureStylePatch& patch) override {
        m_inner.ApplyStylePatch(figId, targetAxesId, patch);
    }
    void SetActiveFigure(keel::i32 figId) override { m_inner.SetActiveFigure(figId); }
    void CreateFigure() override { m_inner.CreateFigure(); }
    void ClearFigure(keel::i32 figId) override { m_inner.ClearFigure(figId); }
    void CloseFigure(keel::i32 figId) override { m_inner.CloseFigure(figId); }
    void CloseAllFigures() override {
        m_holdAxesIds.clear();
        m_inner.CloseAllFigures();
    }

private:
    mutable keel::Mutex m_figMtx{};
    guikit::plot::InMemoryFigureHost m_inner{};
    keel::Array<keel::i32> m_holdAxesIds{};
    keel::u64 m_extraGen = 0u;
};

struct SessionEnv {
    IMOsProvider* osProvider = nullptr;
    keel::String sandboxRoot{};
    keel::String cwd{"/data"};
    SessionFigureHost figureHost{};
    bool screenClearedFlag = false;

    void syncCwdFromEngine(const numkit::Engine& eng) {
        const keel::StringRef ec = eng.cwd().as_ref();
        if (!ec.empty()) {
            cwd = map_host_or_vfs_to_vfs(sandboxRoot.as_ref(), "/data", ec);
        }
    }

    void pushCwdToEngine(numkit::Engine& eng) const {
        eng.setCwd(cwd.as_ref());
    }

    [[nodiscard]] bool vfsIsDir(keel::StringRef vfsPath) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->isDirectory(vfsPath);
        }
        keel::String host;
        return resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host) && keel::fs_is_dir(host.as_ref());
    }

    [[nodiscard]] keel::Error vfsListDir(keel::StringRef vfsPath, keel::Array<DeckDirEntry>& out) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->listDir(vfsPath, out);
        }
        out.clear();
        keel::String host;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        return keel::fs_read_dir(host.as_ref(), [&](const keel::DirEntry& e) -> bool {
            DeckDirEntry d{};
            d.name.assign(e.name);
            d.is_dir = e.is_dir;
            if (auto st = keel::fs_stat(e.full_path); st.is_ok()) {
                if (!e.is_dir) d.size = st.value().size;
                d.mtime_ns = st.value().mtime_ns;
            }
            out.push_back(d);
            return true;
        });
    }

    [[nodiscard]] keel::Error vfsReadText(keel::StringRef vfsPath, keel::String& out) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->readTextConfig(vfsPath, out);
        }
        keel::String host;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        auto tr = keel::fs_read_text(host.as_ref());
        if (tr.is_err()) return tr.error();
        out = keel::move(tr.value());
        return keel::Error::ok();
    }

    [[nodiscard]] keel::Error vfsWriteText(keel::StringRef vfsPath, keel::StringRef content) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->writeTextConfig(vfsPath, content);
        }
        keel::String host;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        const keel::StringRef dir = keel::path_dirname(host.as_ref());
        if (!dir.empty()) keel::discard(keel::fs_create_dirs(dir));
        return keel::fs_write_text(host.as_ref(), content);
    }

    [[nodiscard]] keel::Error vfsMkdir(keel::StringRef vfsPath) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->makeDir(vfsPath);
        }
        keel::String host;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        return keel::fs_create_dirs(host.as_ref());
    }

    [[nodiscard]] keel::Error vfsRemove(keel::StringRef vfsPath) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->removePath(vfsPath);
        }
        keel::String host;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), vfsPath, host)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        return keel::fs_remove_all(host.as_ref());
    }

    [[nodiscard]] keel::Error vfsRename(keel::StringRef oldPath, keel::StringRef newPath) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->renamePath(oldPath, newPath);
        }
        keel::String h1;
        keel::String h2;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), oldPath, h1) ||
            !resolve_sandbox_host_path(sandboxRoot.as_ref(), newPath, h2)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        return keel::fs_rename(h1.as_ref(), h2.as_ref());
    }

    [[nodiscard]] keel::Error vfsCopy(keel::StringRef srcPath, keel::StringRef dstPath) const {
        if (osProvider && osProvider->hasCustomVfs()) {
            return osProvider->copyFile(srcPath, dstPath);
        }
        keel::String h1;
        keel::String h2;
        if (!resolve_sandbox_host_path(sandboxRoot.as_ref(), srcPath, h1) ||
            !resolve_sandbox_host_path(sandboxRoot.as_ref(), dstPath, h2)) {
            return keel::Error{keel::ErrorCode::InvalidArgument, 0};
        }
        return keel::fs_copy_file(h1.as_ref(), h2.as_ref());
    }
};

[[nodiscard]] keel::String require_text_arg(const Value& v, keel::StringRef fnName, keel::usize idx1) {
    if (!v.isText()) {
        const keel::String msg = keel::format("{}: argument {} must be a string or character vector", fnName, idx1);
        throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:badTextArg");
    }
    return v.toString();
}

// Sandboxed VirtualFS adapter connecting `numkit::os` directly to `SessionEnv` (`sandboxRoot` or `IMOsProvider`).
class CmdeckVirtualFS final : public numkit::VirtualFS {
public:
    explicit CmdeckVirtualFS(SessionEnv& env) noexcept : m_env(env) {}

    keel::String name() const override { return keel::String::from("cmdeck"); }

    keel::String cwd() override { return m_env.cwd.clone(); }

    keel::String tempArea() override { return keel::String::from("/data/tmp"); }

    keel::String canonicalPath(keel::StringRef path) const override {
        return normalize_vfs_path(m_env.cwd.as_ref(), path);
    }

    bool exists(keel::StringRef path) override {
        return stat(path).has_value();
    }

    keel::Optional<numkit::FileStat> stat(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        if (m_env.osProvider && m_env.osProvider->hasCustomVfs()) {
            if (m_env.osProvider->isDirectory(norm.as_ref())) {
                numkit::FileStat st{};
                st.kind = numkit::FileStat::Kind::Directory;
                return st;
            }
            const keel::StringRef parent = keel::path_dirname(norm.as_ref());
            const keel::StringRef base = keel::path_basename(norm.as_ref());
            keel::Array<DeckDirEntry> entries;
            if (!base.empty() && m_env.osProvider->listDir(parent.empty() ? keel::StringRef("/") : parent, entries).is_ok()) {
                for (keel::usize i = 0u; i < entries.size(); ++i) {
                    if (entries[i].name.as_ref() == base) {
                        numkit::FileStat st{};
                        st.kind = entries[i].is_dir ? numkit::FileStat::Kind::Directory : numkit::FileStat::Kind::File;
                        st.size = keel::as<keel::i64>(entries[i].size);
                        st.mtimeNs = entries[i].mtime_ns;
                        st.mtime = entries[i].mtime_ns / 1000000000LL;
                        return st;
                    }
                }
            }
            return keel::kNullOpt;
        }

        keel::String host;
        if (!resolve_sandbox_host_path(m_env.sandboxRoot.as_ref(), norm.as_ref(), host)) {
            return keel::kNullOpt;
        }
        auto hst = keel::fs_stat(host.as_ref());
        if (hst.is_err()) return keel::kNullOpt;
        numkit::FileStat st{};
        st.size = keel::as<keel::i64>(hst->size);
        st.mtimeNs = hst->mtime_ns;
        st.mtime = hst->mtime_ns / 1000000000LL;
        st.kind = hst->is_dir ? numkit::FileStat::Kind::Directory
                              : (hst->is_file ? numkit::FileStat::Kind::File : numkit::FileStat::Kind::Other);
        return st;
    }

    keel::Array<numkit::DirEntry> listDir(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        keel::Array<DeckDirEntry> raw;
        const keel::Error err = m_env.vfsListDir(norm.as_ref(), raw);
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot list '{}': {}", norm, keel::error_message(err)).c_str());
        }
        keel::Array<numkit::DirEntry> out;
        out.reserve(raw.size());
        for (keel::usize i = 0u; i < raw.size(); ++i) {
            out.push_back(numkit::DirEntry{keel::String::from(raw[i].name.as_ref()), raw[i].is_dir});
        }
        return out;
    }

    keel::String readFile(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        keel::String text;
        const keel::Error err = m_env.vfsReadText(norm.as_ref(), text);
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot read '{}': {}", norm, keel::error_message(err)).c_str());
        }
        return text;
    }

    keel::String readFileBytes(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        if (!m_env.osProvider || !m_env.osProvider->hasCustomVfs()) {
            keel::String host;
            if (resolve_sandbox_host_path(m_env.sandboxRoot.as_ref(), norm.as_ref(), host)) {
                auto bytes = keel::fs_read_file(host.as_ref());
                if (bytes.is_err()) {
                    throw keel::Exception(keel::format("cannot read '{}': {}", norm, keel::error_message(bytes.error())).c_str());
                }
                return keel::String::from(
                    keel::StringRef(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
            }
        }
        return readFile(path);
    }

    void writeFile(keel::StringRef path, keel::StringRef content) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        const keel::Error err = m_env.vfsWriteText(norm.as_ref(), content);
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot write '{}': {}", norm, keel::error_message(err)).c_str());
        }
    }

    void mkdir(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        const keel::Error err = m_env.vfsMkdir(norm.as_ref());
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot mkdir '{}': {}", norm, keel::error_message(err)).c_str());
        }
    }

    void rmdir(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        const keel::Error err = m_env.vfsRemove(norm.as_ref());
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot rmdir '{}': {}", norm, keel::error_message(err)).c_str());
        }
    }

    void unlink(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        const keel::Error err = m_env.vfsRemove(norm.as_ref());
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot remove '{}': {}", norm, keel::error_message(err)).c_str());
        }
    }

    void copy(keel::StringRef src, keel::StringRef dst, bool overwrite) override {
        const keel::String nSrc = normalize_vfs_path(m_env.cwd.as_ref(), src);
        const keel::String nDst = normalize_vfs_path(m_env.cwd.as_ref(), dst);
        if (!overwrite && exists(nDst.as_ref())) {
            throw keel::Exception("destination already exists");
        }
        const auto st = stat(nSrc.as_ref());
        if (!st) {
            throw keel::Exception(keel::format("source '{}' not found", nSrc).c_str());
        }
        if (st->kind == numkit::FileStat::Kind::Directory) {
            numkit::VirtualFS::copy(nSrc.as_ref(), nDst.as_ref(), overwrite);
            return;
        }
        const keel::Error err = m_env.vfsCopy(nSrc.as_ref(), nDst.as_ref());
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot copy '{}' -> '{}': {}", nSrc, nDst, keel::error_message(err)).c_str());
        }
    }

    void move(keel::StringRef src, keel::StringRef dst) override {
        const keel::String nSrc = normalize_vfs_path(m_env.cwd.as_ref(), src);
        const keel::String nDst = normalize_vfs_path(m_env.cwd.as_ref(), dst);
        const keel::Error err = m_env.vfsRename(nSrc.as_ref(), nDst.as_ref());
        if (err.is_err()) {
            throw keel::Exception(keel::format("cannot move '{}' -> '{}': {}", nSrc, nDst, keel::error_message(err)).c_str());
        }
    }

    void touch(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        if (!m_env.osProvider || !m_env.osProvider->hasCustomVfs()) {
            keel::String host;
            if (resolve_sandbox_host_path(m_env.sandboxRoot.as_ref(), norm.as_ref(), host)) {
                if (keel::fs_exists(host.as_ref())) {
                    keel::discard(keel::fs_set_mtime_now(host.as_ref()));
                    return;
                }
            }
        }
        numkit::VirtualFS::touch(norm.as_ref());
    }

    keel::Optional<numkit::DiskSpaceInfo> diskSpace(keel::StringRef path) override {
        const keel::String norm = normalize_vfs_path(m_env.cwd.as_ref(), path);
        if (m_env.osProvider && m_env.osProvider->hasCustomVfs()) {
            keel::u64 totalB = 0u;
            keel::u64 freeB = 0u;
            keel::u64 availB = 0u;
            if (m_env.osProvider->queryDiskSpace(norm.as_ref(), totalB, freeB, availB)) {
                return numkit::DiskSpaceInfo{totalB, freeB, availB};
            }
            return keel::kNullOpt;
        }
        keel::String host;
        if (resolve_sandbox_host_path(m_env.sandboxRoot.as_ref(), norm.as_ref(), host)) {
            if (auto sp = keel::fs_disk_space(host.as_ref()); sp.is_ok()) {
                return numkit::DiskSpaceInfo{sp->total_bytes, sp->free_bytes, sp->available_bytes};
            }
        }
        return keel::kNullOpt;
    }

private:
    SessionEnv& m_env;
};

// SystemProvider bridging `IMOsProvider` microkernel snapshots with `numkit::os::defaultNativeSystemProvider()`.
class CmdeckSystemProvider final : public numkit::sys::SystemProvider {
public:
    explicit CmdeckSystemProvider(IMOsProvider& osp) noexcept
        : m_osp(osp), m_native(numkit::os::defaultNativeSystemProvider()) {}

    keel::String name() const override { return keel::String::from("cmdeck"); }

    numkit::sys::SysOverview overview(keel::Allocator* alloc) override {
        auto ov = m_native.overview(alloc);
        ov.osName = keel::String::from(m_osp.uname().as_ref(), alloc);
        ov.osVersion.clear();
        const keel::u64 up = m_osp.uptimeMs();
        if (up > 0ULL) ov.uptimeMs = up;

        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (sn.total_ram_bytes > 0ULL) {
            ov.totalRamBytes = sn.total_ram_bytes;
            ov.availableRamBytes = (sn.total_ram_bytes >= sn.used_ram_bytes)
                ? (sn.total_ram_bytes - sn.used_ram_bytes) : 0ULL;
        }
        return ov;
    }

    keel::CpuTopology cpuTopology() noexcept override { return m_native.cpuTopology(); }
    keel::CpuFeatures cpuFeatures() noexcept override { return m_native.cpuFeatures(); }

    keel::PowerInfo powerInfo() noexcept override {
        auto p = m_native.powerInfo();
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (sn.battery_pct >= 0) {
            p.has_battery = true;
            p.battery_percent = sn.battery_pct;
            p.ac_online = sn.ac_online;
        }
        const auto tc = m_osp.cpuTempC();
        if (tc.has_value()) {
            p.cpu_temp_c = tc;
        } else if (sn.cpu_temp_c >= 0) {
            p.cpu_temp_c = sn.cpu_temp_c;
        } else {
            p.cpu_temp_c = keel::kNullOpt;
        }
        return p;
    }

    keel::Result<keel::Array<keel::EnvEntry>> envVars(keel::Allocator* alloc) override {
        return m_native.envVars(alloc);
    }

    keel::Result<keel::Array<keel::MountInfo>> mounts(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.disks.empty()) {
            keel::Array<keel::MountInfo> out(alloc);
            out.reserve(sn.disks.size());
            for (keel::usize i = 0u; i < sn.disks.size(); ++i) {
                const auto& d = sn.disks[i];
                const keel::u64 total = d.block_count * keel::as<keel::u64>(d.block_size);
                keel::u64 freeB = total;
                if (d.mounted_boot && d.mounted_data && (sn.boot_total_bytes > 0ULL || sn.data_total_bytes > 0ULL)) {
                    freeB = sn.boot_free_bytes + sn.data_free_bytes;
                } else if (d.mounted_data && sn.data_total_bytes > 0ULL) {
                    freeB = sn.data_free_bytes;
                } else if (d.mounted_boot && sn.boot_total_bytes > 0ULL) {
                    freeB = sn.boot_free_bytes;
                }
                if (freeB > total) freeB = total;
                const keel::StringRef mnt = (d.mounted_boot && d.mounted_data) ? "/boot,/data"
                    : (d.mounted_boot ? "/boot" : (d.mounted_data ? "/data" : "-"));
                keel::MountInfo m{};
                m.device = keel::String::from(d.name.as_ref(), alloc);
                m.mount_point = keel::String::from(mnt, alloc);
                m.fs_type = keel::String::from(d.write_protected ? "ro" : "rw", alloc);
                m.total_bytes = total;
                m.free_bytes = freeB;
                m.available_bytes = freeB;
                m.removable = d.removable;
                m.read_only = d.write_protected;
                out.push_back(keel::move(m));
            }
            return out;
        }
        return m_native.mounts(alloc);
    }

    keel::Result<keel::Array<keel::ProcessEntry>> processes(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.processes.empty()) {
            keel::Array<keel::ProcessEntry> out(alloc);
            out.reserve(sn.processes.size());
            for (keel::usize i = 0u; i < sn.processes.size(); ++i) {
                const auto& pr = sn.processes[i];
                out.push_back(keel::ProcessEntry{
                    pr.pid, 1ULL, keel::String::from(pr.name.as_ref(), alloc),
                    keel::as<keel::u64>(pr.mapped_pages) * 4096ULL,
                    pr.exited ? 0u : 1u
                });
            }
            return out;
        }
        return m_native.processes(alloc);
    }

    keel::Error killProcess(keel::u64 pid, bool /*force*/) noexcept override {
        keel::String msg;
        keel::discard(m_osp.killProcess(pid, msg));
        return keel::Error::ok();
    }

    keel::Result<keel::Array<numkit::sys::PciDevice>> pciDevices(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.pcie_devices.empty()) {
            keel::Array<numkit::sys::PciDevice> out(alloc);
            out.reserve(sn.pcie_devices.size());
            for (keel::usize i = 0u; i < sn.pcie_devices.size(); ++i) {
                const auto& d = sn.pcie_devices[i];
                numkit::sys::PciDevice pd{};
                pd.bus = d.bus;
                pd.device = d.device;
                pd.function = d.function;
                pd.vendorId = d.vendor_id;
                pd.deviceId = d.device_id;
                pd.classCode = d.class_code;
                pd.subclass = d.subclass;
                pd.progIf = d.prog_if;
                pd.name = keel::String::from(
                    keel::hwinfo::pci_class_name(d.class_code, d.subclass, d.prog_if), alloc);
                out.push_back(keel::move(pd));
            }
            return out;
        }
        return m_native.pciDevices(alloc);
    }

    keel::Result<keel::Array<numkit::sys::UsbDevice>> usbDevices(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.usb_devices.empty()) {
            keel::Array<numkit::sys::UsbDevice> out(alloc);
            out.reserve(sn.usb_devices.size());
            for (keel::usize i = 0u; i < sn.usb_devices.size(); ++i) {
                const auto& u = sn.usb_devices[i];
                keel::u32 spdMbps = 0u;
                switch (u.speed) {
                    case 1u: spdMbps = 1u; break;
                    case 2u: spdMbps = 12u; break;
                    case 3u: spdMbps = 480u; break;
                    case 4u: spdMbps = 5000u; break;
                    case 5u: spdMbps = 10000u; break;
                    default: break;
                }
                numkit::sys::UsbDevice ud{};
                ud.bus = keel::as<keel::u16>(u.bus_id > 0u ? u.bus_id : 1u);
                ud.port = keel::as<keel::u16>(u.root_port);
                ud.address = keel::as<keel::u16>(u.slot_id);
                ud.vendorId = u.vendor_id;
                ud.productId = u.product_id;
                ud.deviceClass = u.dev_class;
                ud.speedMbps = spdMbps;
                ud.manufacturer = keel::String::from(u.manufacturer.as_ref(), alloc);
                ud.product = keel::String::from(u.product.as_ref(), alloc);
                out.push_back(keel::move(ud));
            }
            return out;
        }
        return m_native.usbDevices(alloc);
    }

    keel::Result<keel::Array<numkit::sys::GpuAdapter>> gpuAdapters(keel::Allocator* alloc) override {
        auto nat = m_native.gpuAdapters(alloc);
        if (nat.is_ok() && !nat->empty()) return nat;
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.gpu_name.empty()) {
            keel::Array<numkit::sys::GpuAdapter> out(alloc);
            numkit::sys::GpuAdapter g{};
            g.name = keel::String::from(sn.gpu_name.as_ref(), alloc);
            g.driver = keel::String::from("cmdeck-fb", alloc);
            out.push_back(keel::move(g));
            return out;
        }
        return nat;
    }

    keel::Result<keel::Array<numkit::sys::KernelModule>> kernelModules(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        if (!sn.drivers.empty()) {
            keel::Array<numkit::sys::KernelModule> out(alloc);
            out.reserve(sn.drivers.size());
            for (keel::usize i = 0u; i < sn.drivers.size(); ++i) {
                const auto& m = sn.drivers[i];
                out.push_back(numkit::sys::KernelModule{
                    keel::String::from(m.name.as_ref(), alloc),
                    keel::String::from(m.path.as_ref(), alloc),
                    0ULL,
                    keel::as<keel::u64>(m.mapped_pages) * 4096ULL,
                    (m.ref_count > 0u) ? m.ref_count : 1u
                });
            }
            return out;
        }
        return m_native.kernelModules(alloc);
    }

    keel::Result<keel::String> kernelLog(keel::Allocator* alloc) override {
        keel::String log(alloc);
        m_osp.readKernelLog(log);
        if (!log.empty()) return log;
        return m_native.kernelLog(alloc);
    }

    keel::Result<keel::Array<numkit::sys::NetInterface>> netInterfaces(keel::Allocator* alloc) override {
        DeckSystemSnapshot sn{};
        m_osp.pollAndSnapshot(sn);
        const bool hasDeckNic = sn.net_up ||
            (!sn.nic_name.empty() && sn.nic_name.as_ref() != "none") ||
            (!sn.ip_addr.empty() && sn.ip_addr.as_ref() != "0.0.0.0");
        if (hasDeckNic) {
            keel::Array<numkit::sys::NetInterface> out(alloc);
            numkit::sys::NetInterface nic{};
            nic.name = keel::String::from(
                (sn.nic_name.empty() || sn.nic_name.as_ref() == "none") ? keel::StringRef("eth0") : sn.nic_name.as_ref(),
                alloc);
            nic.ipv4 = keel::String::from(sn.ip_addr.as_ref(), alloc);
            nic.mac = keel::String::from(sn.mac_addr.as_ref(), alloc);
            nic.up = sn.net_up;
            out.push_back(keel::move(nic));
            return out;
        }
        return m_native.netInterfaces(alloc);
    }

    keel::Result<keel::Array<numkit::sys::NetSocket>> netSockets(keel::Allocator* alloc) override {
        return m_native.netSockets(alloc);
    }

    keel::Result<keel::Array<keel::String>> resolveDns(keel::StringRef host, keel::Allocator* alloc) override {
        return m_native.resolveDns(host, alloc);
    }

    keel::Result<numkit::sys::PingResult> ping(keel::StringRef host, keel::u32 count,
                                               keel::u32 timeoutMs, keel::Allocator* alloc) override {
        return m_native.ping(host, count, timeoutMs, alloc);
    }

private:
    IMOsProvider& m_osp;
    numkit::sys::SystemProvider& m_native;
};

template <class T>
void copy_span_to_f64(keel::ArrayRef<T> sp, keel::Array<keel::f64>& out) {
    out.reserve(sp.size());
    for (keel::usize i = 0u; i < sp.size(); ++i) {
        out.push_back(keel::as<keel::f64>(sp[i]));
    }
}

void extract_f64_flat(const Value& v, keel::Array<keel::f64>& out) {
    out.clear();
    if (v.isNone() || v.isEmpty()) return;
    if (v.isScalar() && (v.isNumeric() || v.isLogical())) {
        out.push_back(v.isLogical() ? (v.toBool() ? 1.0 : 0.0) : v.toScalar());
        return;
    }
    if (v.isLogical()) {
        const auto sp = v.logicalSpan();
        out.reserve(sp.size());
        for (keel::usize i = 0u; i < sp.size(); ++i) out.push_back(sp[i] != 0u ? 1.0 : 0.0);
        return;
    }
    switch (v.type()) {
        case ValueType::DOUBLE: copy_span_to_f64(v.span<keel::f64>(), out); break;
        case ValueType::SINGLE: copy_span_to_f64(v.span<keel::f32>(), out); break;
        case ValueType::INT64:  copy_span_to_f64(v.span<keel::i64>(), out); break;
        case ValueType::INT32:  copy_span_to_f64(v.span<keel::i32>(), out); break;
        case ValueType::INT16:  copy_span_to_f64(v.span<keel::i16>(), out); break;
        case ValueType::INT8:   copy_span_to_f64(v.span<keel::i8>(), out); break;
        case ValueType::UINT64: copy_span_to_f64(v.span<keel::u64>(), out); break;
        case ValueType::UINT32: copy_span_to_f64(v.span<keel::u32>(), out); break;
        case ValueType::UINT16: copy_span_to_f64(v.span<keel::u16>(), out); break;
        case ValueType::UINT8:  copy_span_to_f64(v.span<keel::u8>(), out); break;
        default: break;
    }
}

void extract_f64_matrix_row_major(const Value& v,
                                  keel::Array<keel::f64>& outRowMajor,
                                  keel::u32& outRows,
                                  keel::u32& outCols) {
    outRowMajor.clear();
    outRows = 0u;
    outCols = 0u;
    keel::Array<keel::f64> colMajor;
    extract_f64_flat(v, colMajor);
    if (colMajor.empty()) return;
    const keel::usize rows = v.dims().rows();
    const keel::usize cols = v.dims().cols();
    if (rows == 0u || cols == 0u || rows * cols != colMajor.size()) return;
    outRows = keel::as<keel::u32>(rows);
    outCols = keel::as<keel::u32>(cols);
    outRowMajor.resize(rows * cols, 0.0);
    for (keel::usize r = 0u; r < rows; ++r) {
        for (keel::usize c = 0u; c < cols; ++c) {
            outRowMajor[r * cols + c] = colMajor[c * rows + r];
        }
    }
}

void fill_1based_ramp(keel::usize n, keel::Array<keel::f64>& outX) {
    outX.resize(n);
    for (keel::usize i = 0u; i < n; ++i) {
        outX[i] = keel::as<keel::f64>(i + 1u);
    }
}

[[nodiscard]] guikit::Color series_palette_color(keel::usize seriesIdx) noexcept {
    static constexpr guikit::Color kPalette[7] = {
        guikit::Color{0u, 114u, 189u, 255u},
        guikit::Color{217u, 83u, 25u, 255u},
        guikit::Color{237u, 177u, 32u, 255u},
        guikit::Color{126u, 47u, 142u, 255u},
        guikit::Color{119u, 172u, 48u, 255u},
        guikit::Color{77u, 190u, 238u, 255u},
        guikit::Color{162u, 20u, 47u, 255u},
    };
    return kPalette[seriesIdx % 7u];
}

void style_added_series(guikit::plot::AxesDocument& ax,
                        guikit::plot::SeriesDocument& s,
                        keel::StringRef label) {
    const keel::usize idx = (ax.series.size() > 0u) ? (ax.series.size() - 1u) : 0u;
    const guikit::Color col = series_palette_color(idx);
    s.color = col;
    s.faceColor = col;
    s.markerFaceColor = col;
    s.markerEdgeColor = col;
    if (!label.empty()) {
        ax.legendVisible = true;
    }
}

guikit::plot::FigureDocument& ensure_active_figure(SessionFigureHost& host) {
    if (guikit::plot::FigureDocument* existing = host.inner().FindFigure(-1)) {
        return *existing;
    }
    guikit::plot::FigureDocument& created = host.inner().AddFigure("Figure 1");
    guikit::plot::AxesDocument& ax = created.AddAxes();
    ax.SetGrid(true, false);
    created.currentAxesId = ax.nodeId;
    return created;
}

guikit::plot::AxesDocument& ensure_active_axes(SessionFigureHost& host,
                                               guikit::plot::FigureDocument*& outFig) {
    guikit::plot::FigureDocument& fig = ensure_active_figure(host);
    outFig = &fig;
    if (fig.currentAxesId > 0) {
        if (guikit::plot::AxesDocument* ax = fig.FindAxes(fig.currentAxesId)) {
            return *ax;
        }
    }
    if (!fig.axes.empty()) {
        fig.currentAxesId = fig.axes.back().nodeId;
        return fig.axes.back();
    }
    guikit::plot::AxesDocument& ax = fig.AddAxes();
    ax.SetGrid(true, false);
    fig.currentAxesId = ax.nodeId;
    return ax;
}

guikit::plot::AxesDocument& prepare_axes_for_plot(SessionFigureHost& host,
                                                  guikit::plot::FigureDocument*& outFig) {
    guikit::plot::AxesDocument& ax = ensure_active_axes(host, outFig);
    if (!host.isAxesHoldOn(ax.nodeId)) {
        ax.series.clear();
        ax.colorbarVisible = false;
        ax.legendVisible = false;
    }
    return ax;
}

void bind_cmdeck_fn(numkit::Engine& eng, keel::StringRef name, numkit::ExternalFunc fn) {
    if (eng.hasFunction(name)) {
        eng.removeDynamicFunction(name);
    }
    eng.registerDynamicFunction(name, keel::move(fn));
}

void install_cmdeck_io_builtins(numkit::Engine& eng) {
    bind_cmdeck_fn(eng, "disp", [](keel::ArrayRef<Value> args,
                                    keel::usize,
                                    keel::MutArrayRef<Value> outs,
                                    CallContext& ctx) {
        if (args.empty()) {
            if (!outs.empty()) outs[0] = Value();
            return;
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        const Value& v = args[0];
        if (v.isText() && !v.isEmpty()) {
            keel::String txt = numkit::dispFormat(v);
            if (txt.empty() || txt.back() != '\n') txt.push_back('\n');
            e.outputText(txt.as_ref());
        } else if (!v.isEmpty()) {
            keel::String txt = numkit::formatDisplay(v, "", e.displayFormat(), e.allocator());
            if (!txt.empty()) {
                e.outputText(txt.as_ref());
                if (txt.back() != '\n') e.outputText("\n");
            }
        }
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "fprintf", [](keel::ArrayRef<Value> args,
                                       keel::usize nargout,
                                       keel::MutArrayRef<Value> outs,
                                       CallContext& ctx) {
        if (args.empty()) {
            if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(0.0);
            return;
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        keel::usize fmtIdx = 0u;
        if (args.size() >= 2u && args[0].isNumeric() && args[0].isScalar() && args[1].isText()) {
            const keel::i32 fid = keel::as<keel::i32>(args[0].toScalar());
            if (fid != 1 && fid != 2) {
                throw numkit::Error("fprintf: only stdout (1) and stderr (2) are supported in console",
                                    0, 0, "fprintf", "", "cmdeck:fprintfFid");
            }
            fmtIdx = 1u;
        }
        const keel::String fmtStr = require_text_arg(args[fmtIdx], "fprintf", fmtIdx + 1u);
        const keel::String formatted = numkit::formatCyclic(fmtStr.as_ref(), args, fmtIdx + 1u, e.allocator());
        e.outputText(formatted.as_ref());
        if (nargout > 0u && !outs.empty()) {
            outs[0] = Value::scalar(keel::as<keel::f64>(formatted.size()));
        } else if (!outs.empty()) {
            outs[0] = Value();
        }
    });
}

// Registers ONLY cmdeck microkernel-specific builtins and REPL `cat` dual
// (standard VFS, OS, process, hardware bus, and network commands come from `numkit::os::install`).
void install_cmdeck_kernel_builtins(numkit::Engine& eng, SessionEnv& env) {
    SessionEnv* envPtr = &env;
    IMOsProvider* osp = env.osProvider;

    bind_cmdeck_fn(eng, "cat", [envPtr](keel::ArrayRef<Value> args,
                                         keel::usize nargout,
                                         keel::MutArrayRef<Value> outs,
                                         CallContext& ctx) {
        if (!args.empty() && args[0].isNumeric()) {
            if (!outs.empty()) {
                outs[0] = numkit::cat(args, ctx.engine->allocator());
            }
            return;
        }
        if (args.empty()) {
            throw numkit::Error("cat: missing file path", 0, 0, "cat", "", "cmdeck:missingPath");
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        envPtr->syncCwdFromEngine(e);
        const keel::String raw = require_text_arg(args[0], "cat", 1u);
        const keel::String target = map_host_or_vfs_to_vfs(envPtr->sandboxRoot.as_ref(), envPtr->cwd.as_ref(), raw.as_ref());
        keel::String text;
        if (envPtr->vfsReadText(target.as_ref(), text).is_err()) {
            const keel::String msg = keel::format("cat: cannot read '{}'", target.as_ref());
            throw numkit::Error(msg.as_ref(), 0, 0, "cat", "", "cmdeck:catFailed");
        }
        if (nargout == 0u) {
            e.outputText(text.as_ref());
            if (!text.empty() && text.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(text.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "loaddrv", [envPtr, osp](keel::ArrayRef<Value> args,
                                                  keel::usize nargout,
                                                  keel::MutArrayRef<Value> outs,
                                                  CallContext& ctx) {
        if (args.empty()) {
            throw numkit::Error("loaddrv: missing driver path", 0, 0, "loaddrv", "", "cmdeck:arity");
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        envPtr->syncCwdFromEngine(e);
        const keel::String raw = require_text_arg(args[0], "loaddrv", 1u);
        const keel::String p = map_host_or_vfs_to_vfs(envPtr->sandboxRoot.as_ref(), envPtr->cwd.as_ref(), raw.as_ref());
        keel::String msg;
        const bool ok = osp->loadDriver(p.as_ref(), msg);
        if (!ok) {
            throw numkit::Error(msg.as_ref(), 0, 0, "loaddrv", "", "cmdeck:loaddrvFailed");
        }
        if (nargout == 0u) {
            e.outputText(msg.as_ref());
            if (!msg.empty() && msg.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(msg.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "spawn", [envPtr, osp](keel::ArrayRef<Value> args,
                                                keel::usize nargout,
                                                keel::MutArrayRef<Value> outs,
                                                CallContext& ctx) {
        if (args.empty()) {
            throw numkit::Error("spawn: missing application path", 0, 0, "spawn", "", "cmdeck:arity");
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        envPtr->syncCwdFromEngine(e);
        const keel::String raw = require_text_arg(args[0], "spawn", 1u);
        const keel::String rawArgs = (args.size() >= 2u) ? require_text_arg(args[1], "spawn", 2u) : keel::String{};
        const keel::String p = map_host_or_vfs_to_vfs(envPtr->sandboxRoot.as_ref(), envPtr->cwd.as_ref(), raw.as_ref());
        keel::String msg;
        keel::discard(osp->launchApp(p.as_ref(), rawArgs.as_ref(), envPtr->cwd.as_ref(), msg));
        if (nargout == 0u) {
            e.outputText(msg.as_ref());
            if (!msg.empty() && msg.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(msg.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "run", [envPtr, osp](keel::ArrayRef<Value> args,
                                              keel::usize nargout,
                                              keel::MutArrayRef<Value> outs,
                                              CallContext& ctx) {
        if (args.empty()) {
            throw numkit::Error("run: missing script or application path", 0, 0, "run", "", "cmdeck:arity");
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        envPtr->syncCwdFromEngine(e);
        const keel::String rawPath = require_text_arg(args[0], "run", 1u);
        const keel::String rawArgs = (args.size() >= 2u) ? require_text_arg(args[1], "run", 2u) : keel::String{};

        keel::String resolved = map_host_or_vfs_to_vfs(envPtr->sandboxRoot.as_ref(), envPtr->cwd.as_ref(), rawPath.as_ref());
        if (resolved.as_ref().ends_with(".m")) {
            keel::String src;
            if (envPtr->vfsReadText(resolved.as_ref(), src).is_err()) {
                const keel::String inScripts = normalize_vfs_path("/data/scripts", rawPath.as_ref());
                if (rawPath.find('/') == keel::kInvalidIndex &&
                    envPtr->vfsReadText(inScripts.as_ref(), src).is_ok()) {
                    resolved = inScripts.clone();
                } else {
                    const keel::String msg = keel::format("run: cannot open '{}'", resolved.as_ref());
                    throw numkit::Error(msg.as_ref(), 0, 0, "run", "", "cmdeck:runNotFound");
                }
            }
            const auto er = e.evalFileSourceSafe(src.as_ref(), /*suppressEntryDisplay=*/true);
            if (!er.ok) {
                throw numkit::Error(er.errorMessage.as_ref(), er.errorLine, er.errorCol, "run", resolved.as_ref(), "cmdeck:scriptError");
            }
            if (!outs.empty()) outs[0] = Value();
            return;
        }

        if (rawPath.find('/') == keel::kInvalidIndex) {
            const keel::String inApps = normalize_vfs_path("/data/apps", rawPath.as_ref());
            keel::Array<DeckDirEntry> appEntries;
            if (envPtr->vfsListDir("/data/apps", appEntries).is_ok()) {
                for (keel::usize i = 0u; i < appEntries.size(); ++i) {
                    if (appEntries[i].name.as_ref() == rawPath.as_ref()) {
                        resolved = inApps.clone();
                        break;
                    }
                }
            }
        }

        DeckRunResult rr{};
        keel::discard(osp->runAppCapture(resolved.as_ref(), rawArgs.as_ref(), envPtr->cwd.as_ref(), rr));
        if (!rr.stdout_text.empty()) {
            e.outputText(rr.stdout_text.as_ref());
            if (rr.stdout_text.back() != '\n') e.outputText("\n");
        }
        if (!rr.stderr_text.empty()) {
            e.outputText(rr.stderr_text.as_ref());
            if (rr.stderr_text.back() != '\n') e.outputText("\n");
        }
        if (nargout > 0u && !outs.empty()) {
            auto* mr = e.allocator();
            Value st = numkit::structs::create(mr);
            numkit::structs::setField(st, 0u, "pid", Value::scalar(keel::as<keel::f64>(rr.pid), mr));
            numkit::structs::setField(st, 0u, "exitCode", Value::scalar(keel::as<keel::f64>(rr.exit_code), mr));
            numkit::structs::setField(st, 0u, "stdout", Value::fromString(rr.stdout_text.as_ref(), mr));
            numkit::structs::setField(st, 0u, "stderr", Value::fromString(rr.stderr_text.as_ref(), mr));
            outs[0] = keel::move(st);
        } else if (!outs.empty()) {
            outs[0] = Value();
        }
    });

    bind_cmdeck_fn(eng, "net", [osp](keel::ArrayRef<Value>,
                                      keel::usize,
                                      keel::MutArrayRef<Value> outs,
                                      CallContext& ctx) {
        if (outs.empty()) return;
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        auto* mr = ctx.engine->allocator();
        Value st = numkit::structs::create(mr);
        numkit::structs::setField(st, 0u, "ip", Value::fromString(sn.ip_addr.as_ref(), mr));
        numkit::structs::setField(st, 0u, "nic", Value::fromString(sn.nic_name.as_ref(), mr));
        numkit::structs::setField(st, 0u, "mac", Value::fromString(sn.mac_addr.as_ref(), mr));
        numkit::structs::setField(st, 0u, "up", Value::logicalScalar(sn.net_up, mr));
        outs[0] = keel::move(st);
    });

    bind_cmdeck_fn(eng, "setip", [osp](keel::ArrayRef<Value> args,
                                        keel::usize nargout,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext& ctx) {
        if (args.empty()) {
            throw numkit::Error("setip: expected IPv4 CIDR spec (e.g. '192.168.1.77/24')", 0, 0, "setip", "", "cmdeck:arity");
        }
        numkit::Engine& e = numkit::coreEngine(ctx);
        const keel::String spec = require_text_arg(args[0], "setip", 1u);
        keel::String msg;
        keel::discard(osp->applyNetworkIpv4(spec.as_ref(), msg));
        if (nargout == 0u) {
            e.outputText(msg.as_ref());
            if (!msg.empty() && msg.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(msg.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "bootnext", [osp](keel::ArrayRef<Value>,
                                           keel::usize,
                                           keel::MutArrayRef<Value> outs,
                                           CallContext& ctx) {
        if (outs.empty()) return;
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        auto* mr = ctx.engine->allocator();
        Value st = numkit::structs::create(mr);
        numkit::structs::setField(st, 0u, "supported", Value::logicalScalar(sn.bootnext_supported, mr));
        numkit::structs::setField(st, 0u, "bootCurrent", Value::scalar(keel::as<keel::f64>(sn.boot_current), mr));
        numkit::structs::setField(st, 0u, "bootNext", Value::scalar(keel::as<keel::f64>(sn.boot_next), mr));
        numkit::structs::setField(st, 0u, "armed", Value::logicalScalar(sn.has_boot_next, mr));
        outs[0] = keel::move(st);
    });

    bind_cmdeck_fn(eng, "armbootnext", [osp](keel::ArrayRef<Value>,
                                              keel::usize nargout,
                                              keel::MutArrayRef<Value> outs,
                                              CallContext& ctx) {
        numkit::Engine& e = numkit::coreEngine(ctx);
        keel::String msg;
        keel::discard(osp->armBootNext(msg));
        if (nargout == 0u) {
            e.outputText(msg.as_ref());
            if (!msg.empty() && msg.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(msg.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "clearbootnext", [osp](keel::ArrayRef<Value>,
                                                keel::usize nargout,
                                                keel::MutArrayRef<Value> outs,
                                                CallContext& ctx) {
        numkit::Engine& e = numkit::coreEngine(ctx);
        keel::String msg;
        keel::discard(osp->clearBootNext(msg));
        if (nargout == 0u) {
            e.outputText(msg.as_ref());
            if (!msg.empty() && msg.back() != '\n') e.outputText("\n");
            if (!outs.empty()) outs[0] = Value();
        } else if (!outs.empty()) {
            outs[0] = Value::fromString(msg.as_ref(), e.allocator());
        }
    });

    bind_cmdeck_fn(eng, "reboot", [osp](keel::ArrayRef<Value>,
                                         keel::usize nargout,
                                         keel::MutArrayRef<Value> outs,
                                         CallContext& ctx) {
        osp->requestPowerAction(DeckPowerAction::RebootSelf);
        if (nargout > 0u && !outs.empty()) outs[0] = Value::fromString("reboot requested", ctx.engine->allocator());
        else if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "boothost", [osp](keel::ArrayRef<Value>,
                                           keel::usize nargout,
                                           keel::MutArrayRef<Value> outs,
                                           CallContext& ctx) {
        osp->requestPowerAction(DeckPowerAction::RebootHost);
        if (nargout > 0u && !outs.empty()) outs[0] = Value::fromString("host reboot requested", ctx.engine->allocator());
        else if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "poweroff", [osp](keel::ArrayRef<Value>,
                                           keel::usize nargout,
                                           keel::MutArrayRef<Value> outs,
                                           CallContext& ctx) {
        osp->requestPowerAction(DeckPowerAction::PowerOff);
        if (nargout > 0u && !outs.empty()) outs[0] = Value::fromString("power off requested", ctx.engine->allocator());
        else if (!outs.empty()) outs[0] = Value();
    });
}

void install_cmdeck_plot_builtins(numkit::Engine& eng, SessionFigureHost& figHost) {
    SessionFigureHost* hp = &figHost;

    bind_cmdeck_fn(eng, "figure", [hp](keel::ArrayRef<Value> args,
                                        keel::usize nargout,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* docPtr = nullptr;
        if (args.size() == 1u && args[0].isNumeric() && args[0].isScalar()) {
            const keel::i32 fid = keel::as<keel::i32>(args[0].toScalar());
            if (auto* existing = hp->inner().FindFigure(fid)) {
                hp->inner().SetActiveFigure(fid);
                docPtr = existing;
            }
        }
        if (!docPtr) {
            keel::String title;
            if (args.size() == 1u && args[0].isText()) {
                title = args[0].toString();
            } else if (args.size() >= 2u && args[0].isText() && equals_icase(args[0].toString().as_ref(), "Name") && args[1].isText()) {
                title = args[1].toString();
            }
            auto& doc = title.empty() ? hp->inner().AddFigure() : hp->inner().AddFigure(title.as_ref());
            if (!title.empty()) doc.displayTitle = title.clone();
            auto& ax = doc.AddAxes();
            ax.SetGrid(true, false);
            doc.currentAxesId = ax.nodeId;
            docPtr = &doc;
        }
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) {
            outs[0] = Value::scalar(keel::as<keel::f64>(docPtr->figNodeId));
        } else if (!outs.empty()) {
            outs[0] = Value();
        }
    });

    bind_cmdeck_fn(eng, "subplot", [hp](keel::ArrayRef<Value> args,
                                         keel::usize nargout,
                                         keel::MutArrayRef<Value> outs,
                                         CallContext&) {
        if (args.size() < 3u) {
            throw numkit::Error("subplot: expected (rows, cols, index)", 0, 0, "subplot", "", "cmdeck:arity");
        }
        const keel::i32 rows = keel::max<keel::i32>(1, keel::as<keel::i32>(args[0].toScalar()));
        const keel::i32 cols = keel::max<keel::i32>(1, keel::as<keel::i32>(args[1].toScalar()));
        const keel::i32 idx = keel::clamp<keel::i32>(keel::as<keel::i32>(args[2].toScalar()), 1, rows * cols);
        const keel::String subTitle = (args.size() >= 4u && args[3].isText()) ? args[3].toString() : keel::String{};
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        auto& fig = (hp->inner().FigureCount() > 0u) ? ensure_active_figure(*hp) : hp->inner().AddFigure();
        if (fig.axes.size() == 1u && fig.axes[0].series.empty() && !fig.axes[0].posIsOuterSlot) {
            fig.axes.clear();
        }
        auto& ax = fig.AddSubplot(rows, cols, idx, subTitle.as_ref());
        ax.SetGrid(true, false);
        fig.currentAxesId = ax.nodeId;
        fig.TouchGeneration();
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) {
            outs[0] = Value::scalar(keel::as<keel::f64>(ax.nodeId));
        } else if (!outs.empty()) {
            outs[0] = Value();
        }
    });

    bind_cmdeck_fn(eng, "hold", [hp](keel::ArrayRef<Value> args,
                                      keel::usize,
                                      keel::MutArrayRef<Value> outs,
                                      CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        bool nextHold = !hp->isAxesHoldOn(ax.nodeId);
        if (!args.empty()) {
            if (args[0].isLogical() || (args[0].isNumeric() && args[0].isScalar())) {
                nextHold = args[0].toBool();
            } else if (args[0].isText()) {
                const keel::String s = args[0].toString();
                if (equals_icase(s.as_ref(), "on")) nextHold = true;
                else if (equals_icase(s.as_ref(), "off")) nextHold = false;
            }
        }
        hp->setAxesHold(ax.nodeId, nextHold);
        if (!outs.empty()) outs[0] = Value();
    });

    auto register1d2dSeries = [&](keel::StringRef fnName, keel::u8 kindTag) {
        bind_cmdeck_fn(eng, fnName, [hp, fnName, kindTag](keel::ArrayRef<Value> args,
                                                           keel::usize nargout,
                                                           keel::MutArrayRef<Value> outs,
                                                           CallContext&) {
            if (args.empty()) {
                const keel::String msg = keel::format("{}: expected (y) or (x, y)", fnName);
                throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:arity");
            }

            struct ParsedLineSpec {
                bool hasLine = false;
                guikit::plot::LineStyle lineStyle = guikit::plot::LineStyle::Solid;
                bool hasColor = false;
                guikit::Color color{};
                bool hasMarker = false;
                char markerChar = '\0';
            };

            auto tryParseLineSpec = [](keel::StringRef s, ParsedLineSpec& out) noexcept -> bool {
                out = ParsedLineSpec{};
                if (s.empty() || s.size() > 4u) return false;
                keel::usize i = 0u;
                while (i < s.size()) {
                    if (i + 1u < s.size() && s[i] == '-' && s[i + 1u] == '-') {
                        if (out.hasLine) return false;
                        out.hasLine = true;
                        out.lineStyle = guikit::plot::LineStyle::Dashed;
                        i += 2u;
                        continue;
                    }
                    if (i + 1u < s.size() && s[i] == '-' && s[i + 1u] == '.') {
                        if (out.hasLine) return false;
                        out.hasLine = true;
                        out.lineStyle = guikit::plot::LineStyle::DashDot;
                        i += 2u;
                        continue;
                    }
                    const char c = s[i];
                    if (c == '-' || c == ':') {
                        if (out.hasLine) return false;
                        out.hasLine = true;
                        out.lineStyle = (c == '-') ? guikit::plot::LineStyle::Solid : guikit::plot::LineStyle::Dotted;
                        ++i;
                        continue;
                    }
                    bool matchedColor = true;
                    guikit::Color col{};
                    switch (c) {
                        case 'r': col = guikit::Color{220u, 38u, 38u, 255u}; break;
                        case 'g': col = guikit::Color{22u, 163u, 74u, 255u}; break;
                        case 'b': col = guikit::Color{0u, 114u, 189u, 255u}; break;
                        case 'c': col = guikit::Color{14u, 165u, 233u, 255u}; break;
                        case 'm': col = guikit::Color{192u, 38u, 211u, 255u}; break;
                        case 'y': col = guikit::Color{234u, 179u, 8u, 255u}; break;
                        case 'k': col = guikit::Color{30u, 41u, 59u, 255u}; break;
                        case 'w': col = guikit::Color{248u, 250u, 252u, 255u}; break;
                        default: matchedColor = false; break;
                    }
                    if (matchedColor) {
                        if (out.hasColor) return false;
                        out.hasColor = true;
                        out.color = col;
                        ++i;
                        continue;
                    }
                    if (c == 'o' || c == '+' || c == '*' || c == '.' || c == 'x' ||
                        c == 's' || c == 'd' || c == '^' || c == 'v' || c == '>' ||
                        c == '<' || c == 'p' || c == 'h') {
                        if (out.hasMarker) return false;
                        out.hasMarker = true;
                        out.markerChar = c;
                        ++i;
                        continue;
                    }
                    return false;
                }
                return out.hasLine || out.hasColor || out.hasMarker;
            };

            // 1. Peel off trailing MATLAB name-value options (`'DisplayName'`, `'LineWidth'`, `'MarkerSize'`).
            keel::usize posEnd = args.size();
            keel::String propDisplayName{};
            keel::f32 propLineWidth = -1.0f;
            keel::f32 propMarkerSize = -1.0f;
            while (posEnd >= 2u && args[posEnd - 2u].isText()) {
                const keel::String key = args[posEnd - 2u].toString();
                if (equals_icase(key.as_ref(), "DisplayName") && args[posEnd - 1u].isText()) {
                    propDisplayName = args[posEnd - 1u].toString();
                    posEnd -= 2u;
                } else if (equals_icase(key.as_ref(), "LineWidth") && args[posEnd - 1u].isNumeric() && args[posEnd - 1u].isScalar()) {
                    propLineWidth = keel::as<keel::f32>(args[posEnd - 1u].toScalar());
                    posEnd -= 2u;
                } else if (equals_icase(key.as_ref(), "MarkerSize") && args[posEnd - 1u].isNumeric() && args[posEnd - 1u].isScalar()) {
                    propMarkerSize = keel::as<keel::f32>(args[posEnd - 1u].toScalar());
                    posEnd -= 2u;
                } else {
                    break;
                }
            }
            if (posEnd == 0u) {
                const keel::String msg = keel::format("{}: missing data arguments", fnName);
                throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:arity");
            }

            keel::LockGuard<keel::Mutex> figLk(hp->mutex());
            guikit::plot::FigureDocument* fig = nullptr;
            auto& ax = prepare_axes_for_plot(*hp, fig);
            keel::i32 lastSeriesId = 0;

            auto emitSingleSeries = [&](keel::ArrayRef<keel::f64> xRef,
                                        keel::ArrayRef<keel::f64> yRef,
                                        keel::StringRef lbl,
                                        const ParsedLineSpec& spec,
                                        bool hasSpec) {
                guikit::plot::SeriesDocument* s = nullptr;
                switch (kindTag) {
                    case 0u: s = &ax.AddLine(lbl, xRef, yRef); break;
                    case 1u: s = &ax.AddScatter(lbl, xRef, yRef); break;
                    case 2u: s = &ax.AddBar(lbl, xRef, yRef); break;
                    case 3u: s = &ax.AddStem(lbl, xRef, yRef); break;
                    case 4u: s = &ax.AddStairs(lbl, xRef, yRef); break;
                    default: s = &ax.AddArea(lbl, xRef, yRef); break;
                }
                style_added_series(ax, *s, lbl);
                if (hasSpec) {
                    if (spec.hasColor) {
                        s->color = spec.color;
                        s->faceColor = spec.color;
                        s->markerFaceColor = spec.color;
                        s->markerEdgeColor = spec.color;
                    }
                    if (kindTag == 0u) {
                        if (spec.hasLine) {
                            s->lineStyle = spec.lineStyle;
                        } else if (spec.hasMarker) {
                            s->lineStyle = guikit::plot::LineStyle::None;
                        }
                    }
                    if (spec.hasMarker) {
                        const char mb[2] = {spec.markerChar, '\0'};
                        s->marker.assign(keel::StringRef(mb, 1u));
                    }
                }
                if (propLineWidth > 0.0f) s->lineWidth = propLineWidth;
                if (propMarkerSize > 0.0f) s->markerSize = propMarkerSize;
                lastSeriesId = s->nodeId;
            };

            // 2. Parse one or more `(y, [specOrLabel])` or `(x, y, [specOrLabel])` groups.
            keel::usize cursor = 0u;
            while (cursor < posEnd) {
                const Value* xArg = nullptr;
                const Value* yArg = nullptr;
                if (!(args[cursor].isNumeric() || args[cursor].isLogical())) {
                    const keel::String msg = keel::format("{}: unexpected argument at position {}", fnName, cursor + 1u);
                    throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:badPlotArg");
                }
                if (cursor + 1u < posEnd && (args[cursor + 1u].isNumeric() || args[cursor + 1u].isLogical())) {
                    xArg = &args[cursor];
                    yArg = &args[cursor + 1u];
                    cursor += 2u;
                } else {
                    yArg = &args[cursor];
                    cursor += 1u;
                }

                ParsedLineSpec lspec{};
                bool hasLspec = false;
                keel::String groupLabel = propDisplayName.clone();
                if (cursor < posEnd && args[cursor].isText()) {
                    const keel::String rawStr = args[cursor].toString();
                    ++cursor;
                    if (tryParseLineSpec(rawStr.as_ref(), lspec)) {
                        hasLspec = true;
                    } else if (groupLabel.empty()) {
                        groupLabel = rawStr.clone();
                    }
                }

                const keel::usize yRows = yArg->dims().rows();
                const keel::usize yCols = yArg->dims().cols();
                if (kindTag == 0u && yRows > 1u && yCols > 1u) {
                    // 2D matrix `Y`: plot each column of `Y` as its own series (column-major storage).
                    keel::Array<keel::f64> yColMajor;
                    extract_f64_flat(*yArg, yColMajor);
                    keel::Array<keel::f64> xVec;
                    if (xArg != nullptr) {
                        extract_f64_flat(*xArg, xVec);
                    } else {
                        fill_1based_ramp(yRows, xVec);
                    }
                    const bool xIsMatrix = (xArg != nullptr && xArg->dims().rows() == yRows && xArg->dims().cols() == yCols);
                    keel::Array<keel::f64> colX;
                    keel::Array<keel::f64> colY;
                    colY.resize(yRows);
                    for (keel::usize c = 0u; c < yCols && (c + 1u) * yRows <= yColMajor.size(); ++c) {
                        for (keel::usize r = 0u; r < yRows; ++r) {
                            colY[r] = yColMajor[c * yRows + r];
                        }
                        if (xIsMatrix && (c + 1u) * yRows <= xVec.size()) {
                            colX.resize(yRows);
                            for (keel::usize r = 0u; r < yRows; ++r) colX[r] = xVec[c * yRows + r];
                            emitSingleSeries(colX.as_ref(), colY.as_ref(), groupLabel.as_ref(), lspec, hasLspec);
                        } else {
                            const keel::usize n = keel::min(xVec.size(), colY.size());
                            emitSingleSeries(xVec.as_ref().slice(0u, n), colY.as_ref().slice(0u, n), groupLabel.as_ref(), lspec, hasLspec);
                        }
                    }
                } else {
                    keel::Array<keel::f64> x;
                    keel::Array<keel::f64> y;
                    extract_f64_flat(*yArg, y);
                    if (xArg != nullptr) {
                        extract_f64_flat(*xArg, x);
                        const keel::usize n = keel::min(x.size(), y.size());
                        x.resize(n);
                        y.resize(n);
                    } else {
                        fill_1based_ramp(y.size(), x);
                    }
                    emitSingleSeries(x.as_ref(), y.as_ref(), groupLabel.as_ref(), lspec, hasLspec);
                }
            }

            fig->TouchGeneration();
            hp->bumpGeneration();
            if (nargout > 0u && !outs.empty()) {
                outs[0] = Value::scalar(keel::as<keel::f64>(lastSeriesId));
            } else if (!outs.empty()) {
                outs[0] = Value();
            }
        });
    };

    register1d2dSeries("plot", 0u);
    register1d2dSeries("scatter", 1u);
    register1d2dSeries("bar", 2u);
    register1d2dSeries("stem", 3u);
    register1d2dSeries("stairs", 4u);
    register1d2dSeries("area", 5u);

    auto histFn = [hp](keel::ArrayRef<Value> args,
                       keel::usize nargout,
                       keel::MutArrayRef<Value> outs,
                       CallContext&) {
        if (args.empty()) {
            throw numkit::Error("histogram: expected sample vector", 0, 0, "histogram", "", "cmdeck:arity");
        }
        keel::Array<keel::f64> samples;
        extract_f64_flat(args[0], samples);
        const keel::u32 bins = (args.size() >= 2u && args[1].isNumeric() && args[1].isScalar() && args[1].toScalar() > 0.0)
            ? keel::as<keel::u32>(args[1].toScalar())
            : 0u;
        const keel::String lbl = (args.size() >= 3u && args[2].isText()) ? args[2].toString() : keel::String{};
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = prepare_axes_for_plot(*hp, fig);
        auto& s = ax.AddHistogramSamples(lbl.as_ref(), samples.as_ref(), bins);
        style_added_series(ax, s, lbl.as_ref());
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(keel::as<keel::f64>(s.nodeId));
        else if (!outs.empty()) outs[0] = Value();
    };
    bind_cmdeck_fn(eng, "histogram", histFn);
    bind_cmdeck_fn(eng, "hist", histFn);

    auto heatmapFn = [hp](keel::ArrayRef<Value> args,
                          keel::usize nargout,
                          keel::MutArrayRef<Value> outs,
                          CallContext&) {
        if (args.empty()) {
            throw numkit::Error("imagesc: expected 2D numeric matrix", 0, 0, "imagesc", "", "cmdeck:arity");
        }
        keel::Array<keel::f64> rowMajor;
        keel::u32 rows = 0u;
        keel::u32 cols = 0u;
        extract_f64_matrix_row_major(args[0], rowMajor, rows, cols);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = prepare_axes_for_plot(*hp, fig);
        if (args.size() >= 2u && args[1].isText()) {
            ax.title = args[1].toString();
        }
        auto& s = ax.AddHeatmap(rowMajor.as_ref(), rows, cols);
        ax.colorbarVisible = true;
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(keel::as<keel::f64>(s.nodeId));
        else if (!outs.empty()) outs[0] = Value();
    };
    bind_cmdeck_fn(eng, "imagesc", heatmapFn);
    bind_cmdeck_fn(eng, "heatmap", heatmapFn);

    auto registerGridSurface = [&](keel::StringRef fnName, keel::u8 gridKind) {
        bind_cmdeck_fn(eng, fnName, [hp, fnName, gridKind](keel::ArrayRef<Value> args,
                                                            keel::usize nargout,
                                                            keel::MutArrayRef<Value> outs,
                                                            CallContext&) {
            if (args.empty()) {
                const keel::String msg = keel::format("{}: expected (Z) or (x, y, Z)", fnName);
                throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:arity");
            }
            keel::Array<keel::f64> x;
            keel::Array<keel::f64> y;
            keel::Array<keel::f64> zRowMajor;
            keel::u32 rows = 0u;
            keel::u32 cols = 0u;
            if (args.size() == 1u) {
                extract_f64_matrix_row_major(args[0], zRowMajor, rows, cols);
                fill_1based_ramp(cols, x);
                fill_1based_ramp(rows, y);
            } else if (args.size() >= 3u) {
                extract_f64_matrix_row_major(args[2], zRowMajor, rows, cols);
                if (args[0].dims().rows() > 1u && args[0].dims().cols() > 1u) {
                    // Meshgrid X/Y matrices -> extract first row of X and first col of Y.
                    keel::Array<keel::f64> xFlat;
                    keel::Array<keel::f64> yFlat;
                    extract_f64_flat(args[0], xFlat);
                    extract_f64_flat(args[1], yFlat);
                    const keel::usize xr = args[0].dims().rows();
                    const keel::usize xc = args[0].dims().cols();
                    x.resize(xc);
                    for (keel::usize c = 0u; c < xc && c * xr < xFlat.size(); ++c) x[c] = xFlat[c * xr];
                    const keel::usize yr = args[1].dims().rows();
                    y.resize(yr);
                    for (keel::usize r = 0u; r < yr && r < yFlat.size(); ++r) y[r] = yFlat[r];
                } else {
                    extract_f64_flat(args[0], x);
                    extract_f64_flat(args[1], y);
                }
            } else {
                const keel::String msg = keel::format("{}: expected (Z) or (x, y, Z)", fnName);
                throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:arity");
            }
            keel::LockGuard<keel::Mutex> figLk(hp->mutex());
            guikit::plot::FigureDocument* fig = nullptr;
            auto& ax = prepare_axes_for_plot(*hp, fig);
            guikit::plot::SeriesDocument* s = nullptr;
            if (gridKind == 0u) {
                s = &ax.AddContour(x.as_ref(), y.as_ref(), zRowMajor.as_ref(), rows, cols, 12u, false);
            } else if (gridKind == 1u) {
                s = &ax.AddContourf(x.as_ref(), y.as_ref(), zRowMajor.as_ref(), rows, cols, 14u);
                ax.colorbarVisible = true;
            } else if (gridKind == 2u) {
                s = &ax.AddSurface(x.as_ref(), y.as_ref(), zRowMajor.as_ref(), rows, cols);
                ax.colorbarVisible = true;
            } else {
                s = &ax.AddMesh(x.as_ref(), y.as_ref(), zRowMajor.as_ref(), rows, cols);
            }
            fig->TouchGeneration();
            hp->bumpGeneration();
            if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(keel::as<keel::f64>(s->nodeId));
            else if (!outs.empty()) outs[0] = Value();
        });
    };

    registerGridSurface("contour", 0u);
    registerGridSurface("contourf", 1u);
    registerGridSurface("surf", 2u);
    registerGridSurface("mesh", 3u);

    bind_cmdeck_fn(eng, "plot3", [hp](keel::ArrayRef<Value> args,
                                       keel::usize nargout,
                                       keel::MutArrayRef<Value> outs,
                                       CallContext&) {
        if (args.size() < 3u) {
            throw numkit::Error("plot3: expected (x, y, z)", 0, 0, "plot3", "", "cmdeck:arity");
        }
        keel::Array<keel::f64> x;
        keel::Array<keel::f64> y;
        keel::Array<keel::f64> z;
        extract_f64_flat(args[0], x);
        extract_f64_flat(args[1], y);
        extract_f64_flat(args[2], z);
        const keel::usize n = keel::min(x.size(), keel::min(y.size(), z.size()));
        x.resize(n);
        y.resize(n);
        z.resize(n);
        const keel::String lbl = (args.size() >= 4u && args[3].isText()) ? args[3].toString() : keel::String{};
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = prepare_axes_for_plot(*hp, fig);
        auto& s = ax.AddPlot3(lbl.as_ref(), x.as_ref(), y.as_ref(), z.as_ref());
        style_added_series(ax, s, lbl.as_ref());
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(keel::as<keel::f64>(s.nodeId));
        else if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "polarplot", [hp](keel::ArrayRef<Value> args,
                                           keel::usize nargout,
                                           keel::MutArrayRef<Value> outs,
                                           CallContext&) {
        if (args.size() < 2u) {
            throw numkit::Error("polarplot: expected (theta, rho)", 0, 0, "polarplot", "", "cmdeck:arity");
        }
        keel::Array<keel::f64> theta;
        keel::Array<keel::f64> rho;
        extract_f64_flat(args[0], theta);
        extract_f64_flat(args[1], rho);
        const keel::usize n = keel::min(theta.size(), rho.size());
        theta.resize(n);
        rho.resize(n);
        const keel::String lbl = (args.size() >= 3u && args[2].isText()) ? args[2].toString() : keel::String{};
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = prepare_axes_for_plot(*hp, fig);
        auto& s = ax.AddPolarLine(lbl.as_ref(), theta.as_ref(), rho.as_ref());
        style_added_series(ax, s, lbl.as_ref());
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (nargout > 0u && !outs.empty()) outs[0] = Value::scalar(keel::as<keel::f64>(s.nodeId));
        else if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "pie", [hp](keel::ArrayRef<Value> args,
                                     keel::usize,
                                     keel::MutArrayRef<Value> outs,
                                     CallContext&) {
        if (args.empty()) {
            throw numkit::Error("pie: expected values vector", 0, 0, "pie", "", "cmdeck:arity");
        }
        keel::Array<keel::f64> vals;
        extract_f64_flat(args[0], vals);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = prepare_axes_for_plot(*hp, fig);
        ax.AddPie(vals.as_ref());
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    // Annotations & Axes state (`title`, `xlabel`, `ylabel`, `zlabel`, `grid`, `legend`, `colorbar`, `colormap`, `xlim`, `ylim`, `clf`, `close`)
    bind_cmdeck_fn(eng, "title", [hp](keel::ArrayRef<Value> args,
                                       keel::usize,
                                       keel::MutArrayRef<Value> outs,
                                       CallContext&) {
        if (args.empty()) throw numkit::Error("title: expected string", 0, 0, "title", "", "cmdeck:arity");
        const keel::String txt = require_text_arg(args[0], "title", 1u);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        ax.title = txt.clone();
        if (fig->axes.size() == 1u) {
            fig->displayTitle = ax.title.clone();
        }
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "xlabel", [hp](keel::ArrayRef<Value> args,
                                        keel::usize,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext&) {
        if (args.empty()) throw numkit::Error("xlabel: expected string", 0, 0, "xlabel", "", "cmdeck:arity");
        keel::String txt = require_text_arg(args[0], "xlabel", 1u);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        ax.xLabel = keel::move(txt);
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "ylabel", [hp](keel::ArrayRef<Value> args,
                                        keel::usize,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext&) {
        if (args.empty()) throw numkit::Error("ylabel: expected string", 0, 0, "ylabel", "", "cmdeck:arity");
        keel::String txt = require_text_arg(args[0], "ylabel", 1u);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        ax.yLabel = keel::move(txt);
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "zlabel", [hp](keel::ArrayRef<Value> args,
                                        keel::usize,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext&) {
        if (args.empty()) throw numkit::Error("zlabel: expected string", 0, 0, "zlabel", "", "cmdeck:arity");
        keel::String txt = require_text_arg(args[0], "zlabel", 1u);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        ax.zLabel = keel::move(txt);
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "grid", [hp](keel::ArrayRef<Value> args,
                                      keel::usize,
                                      keel::MutArrayRef<Value> outs,
                                      CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        bool majorOn = true;
        bool minorOn = false;
        if (args.empty()) {
            majorOn = !ax.xGrid;
        } else if (args[0].isLogical() || (args[0].isNumeric() && args[0].isScalar())) {
            majorOn = args[0].toBool();
        } else if (args[0].isText()) {
            const keel::String s = args[0].toString();
            if (equals_icase(s.as_ref(), "on")) { majorOn = true; minorOn = false; }
            else if (equals_icase(s.as_ref(), "off")) { majorOn = false; minorOn = false; }
            else if (equals_icase(s.as_ref(), "minor")) { majorOn = true; minorOn = !ax.xMinorGrid; }
        }
        ax.SetGrid(majorOn, minorOn);
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "legend", [hp](keel::ArrayRef<Value> args,
                                        keel::usize,
                                        keel::MutArrayRef<Value> outs,
                                        CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        if (args.empty()) {
            ax.legendVisible = true;
        } else if (args.size() == 1u && (args[0].isLogical() || (args[0].isNumeric() && args[0].isScalar()))) {
            ax.legendVisible = args[0].toBool();
        } else if (args.size() == 1u && args[0].isText() &&
                   (equals_icase(args[0].toString().as_ref(), "on") || equals_icase(args[0].toString().as_ref(), "show"))) {
            ax.legendVisible = true;
        } else if (args.size() == 1u && args[0].isText() &&
                   (equals_icase(args[0].toString().as_ref(), "off") || equals_icase(args[0].toString().as_ref(), "hide"))) {
            ax.legendVisible = false;
        } else {
            for (keel::usize i = 0u; i < args.size() && i < ax.series.size(); ++i) {
                if (args[i].isText()) {
                    ax.series[i].label = args[i].toString();
                }
            }
            ax.legendVisible = true;
        }
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "colorbar", [hp](keel::ArrayRef<Value> args,
                                          keel::usize,
                                          keel::MutArrayRef<Value> outs,
                                          CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        bool vis = true;
        if (!args.empty()) {
            if (args[0].isLogical() || (args[0].isNumeric() && args[0].isScalar())) vis = args[0].toBool();
            else if (args[0].isText() && equals_icase(args[0].toString().as_ref(), "off")) vis = false;
        }
        ax.colorbarVisible = vis;
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "colormap", [hp](keel::ArrayRef<Value> args,
                                          keel::usize,
                                          keel::MutArrayRef<Value> outs,
                                          CallContext&) {
        if (args.empty()) throw numkit::Error("colormap: expected colormap name", 0, 0, "colormap", "", "cmdeck:arity");
        keel::String cmap = require_text_arg(args[0], "colormap", 1u);
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        ax.colormapName = keel::move(cmap);
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    });

    auto limBuiltin = [hp](keel::u8 axisIdx, keel::StringRef fnName, keel::ArrayRef<Value> args, keel::MutArrayRef<Value> outs) {
        keel::f64 lo = 0.0;
        keel::f64 hi = 1.0;
        if (args.size() == 1u) {
            keel::Array<keel::f64> v;
            extract_f64_flat(args[0], v);
            if (v.size() < 2u) {
                const keel::String msg = keel::format("{}: expected [min max]", fnName);
                throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:badLim");
            }
            lo = v[0];
            hi = v[1];
        } else if (args.size() >= 2u) {
            lo = args[0].toScalar();
            hi = args[1].toScalar();
        } else {
            const keel::String msg = keel::format("{}: expected [min max]", fnName);
            throw numkit::Error(msg.as_ref(), 0, 0, fnName, "", "cmdeck:arity");
        }
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        if (axisIdx == 0u) ax.SetXLim(lo, hi);
        else if (axisIdx == 1u) ax.SetYLim(lo, hi);
        else { ax.zLo = lo; ax.zHi = hi; ax.hasExplicitZLim = true; }
        fig->TouchGeneration();
        hp->bumpGeneration();
        if (!outs.empty()) outs[0] = Value();
    };

    bind_cmdeck_fn(eng, "xlim", [limBuiltin](keel::ArrayRef<Value> args,
                                              keel::usize,
                                              keel::MutArrayRef<Value> outs,
                                              CallContext&) {
        limBuiltin(0u, "xlim", args, outs);
    });
    bind_cmdeck_fn(eng, "ylim", [limBuiltin](keel::ArrayRef<Value> args,
                                              keel::usize,
                                              keel::MutArrayRef<Value> outs,
                                              CallContext&) {
        limBuiltin(1u, "ylim", args, outs);
    });
    bind_cmdeck_fn(eng, "zlim", [limBuiltin](keel::ArrayRef<Value> args,
                                              keel::usize,
                                              keel::MutArrayRef<Value> outs,
                                              CallContext&) {
        limBuiltin(2u, "zlim", args, outs);
    });

    bind_cmdeck_fn(eng, "view", [hp](keel::ArrayRef<Value> args,
                                      keel::usize nargout,
                                      keel::MutArrayRef<Value> outs,
                                      CallContext& ctx) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        guikit::plot::FigureDocument* fig = nullptr;
        auto& ax = ensure_active_axes(*hp, fig);
        if (args.size() == 1u) {
            keel::Array<keel::f64> v;
            extract_f64_flat(args[0], v);
            if (v.size() == 1u) {
                if (keel::as<keel::i32>(v[0]) == 2) {
                    ax.is3D = false;
                } else if (keel::as<keel::i32>(v[0]) == 3) {
                    ax.is3D = true;
                    ax.viewAz = -37.5;
                    ax.viewEl = 30.0;
                }
            } else if (v.size() >= 2u) {
                ax.is3D = true;
                ax.viewAz = v[0];
                ax.viewEl = v[1];
            }
            fig->TouchGeneration();
            hp->bumpGeneration();
        } else if (args.size() >= 2u) {
            ax.is3D = true;
            ax.viewAz = args[0].toScalar();
            ax.viewEl = args[1].toScalar();
            fig->TouchGeneration();
            hp->bumpGeneration();
        }
        if (nargout >= 2u && outs.size() >= 2u) {
            outs[0] = Value::scalar(ax.viewAz, ctx.engine->allocator());
            outs[1] = Value::scalar(ax.viewEl, ctx.engine->allocator());
        } else if (nargout == 1u && !outs.empty()) {
            Value m = Value::matrix(1u, 2u, ValueType::DOUBLE, ctx.engine->allocator());
            auto sp = m.spanMut<keel::f64>();
            sp[0] = ax.viewAz;
            sp[1] = ax.viewEl;
            outs[0] = keel::move(m);
        } else if (!outs.empty()) {
            outs[0] = Value();
        }
    });

    bind_cmdeck_fn(eng, "clf", [hp](keel::ArrayRef<Value>,
                                     keel::usize,
                                     keel::MutArrayRef<Value> outs,
                                     CallContext&) {
        keel::LockGuard<keel::Mutex> figLk(hp->mutex());
        if (auto* fig = hp->inner().FindFigure(-1)) {
            for (keel::usize i = 0u; i < fig->axes.size(); ++i) {
                hp->setAxesHold(fig->axes[i].nodeId, false);
            }
            hp->inner().ClearFigure(fig->figNodeId);
            hp->bumpGeneration();
        }
        if (!outs.empty()) outs[0] = Value();
    });

    bind_cmdeck_fn(eng, "close", [hp](keel::ArrayRef<Value> args,
                                       keel::usize,
                                       keel::MutArrayRef<Value> outs,
                                       CallContext&) {
        if (args.empty()) {
            keel::LockGuard<keel::Mutex> figLk(hp->mutex());
            if (auto* fig = hp->inner().FindFigure(-1)) {
                hp->inner().CloseFigure(fig->figNodeId);
                hp->bumpGeneration();
            }
        } else if (args[0].isText() && equals_icase(args[0].toString().as_ref(), "all")) {
            keel::LockGuard<keel::Mutex> figLk(hp->mutex());
            hp->CloseAllFigures();
            hp->bumpGeneration();
        } else if (args[0].isNumeric() && args[0].isScalar()) {
            const keel::i32 fid = keel::as<keel::i32>(args[0].toScalar());
            keel::LockGuard<keel::Mutex> figLk(hp->mutex());
            hp->inner().CloseFigure(fid);
            hp->bumpGeneration();
        }
        if (!outs.empty()) outs[0] = Value();
    });
}

void install_cmdeck_help_topics(numkit::Engine& eng) {
    // Appended into the `"os"` help category already seeded by `numkit::os::install(eng)`.
    static constexpr numkit::HelpItem kCmdeckKernelOsHelp[] = {
        {"cat",           "cat <file> / cat(dim,..)","Print/read VFS text file, or concatenate arrays along dim"},
        {"loaddrv",       "loaddrv <path.drv>",     "Verify DRVSIG01 signature and load Ring-0 driver module"},
        {"spawn",         "spawn <app> [args]",     "Launch Ring-3 *.app asynchronously"},
        {"run",           "run <file.m | file.app>","Execute *.m script in current workspace or run *.app"},
        {"net",           "n = net",                "Return active NIC, IPv4, MAC, and link status struct"},
        {"setip",         "setip <cidr|dhcp>",      "Configure IPv4 address (e.g. '192.168.1.77/24' or 'dhcp')"},
        {"bootnext",      "bootnext",               "Inspect UEFI BootCurrent / BootNext status"},
        {"armbootnext",   "armbootnext",            "Arm one-shot UEFI BootNext for cmdeck"},
        {"clearbootnext", "clearbootnext",          "Clear armed UEFI BootNext variable"},
        {"reboot",        "reboot / boothost",      "Request system reboot (or reboot into host OS)"},
        {"poweroff",      "poweroff",               "Request clean system shutdown"},
    };

    static constexpr numkit::HelpItem kPlotHelp[] = {
        {"figure",    "figure([id | 'Title'])",            "Create or activate a figure in the Figures pane"},
        {"subplot",   "subplot(rows, cols, index)",        "Create or select subplot axes within active figure"},
        {"hold",      "hold on / hold off",                "Retain or replace existing series on next plot command"},
        {"plot",      "plot(x, y, [LineSpec], ...)",       "2D line plot (supports '--r', 'o-', multi-series, 2D matrix Y)"},
        {"scatter",   "scatter(x, y, [LineSpec])",         "2D scatter plot"},
        {"bar",       "bar([x,] y)",                       "Vertical bar chart"},
        {"stem",      "stem([x,] y)",                      "Discrete sequence stem plot"},
        {"stairs",    "stairs([x,] y)",                    "Stairstep graph"},
        {"area",      "area([x,] y)",                      "Filled area 2D plot"},
        {"histogram", "histogram(data [, nbins])",         "Binned sample histogram (alias: hist)"},
        {"imagesc",   "imagesc(Z [, 'Title'])",            "Scaled 2D matrix heatmap with colorbar (alias: heatmap)"},
        {"contour",   "contour([X, Y,] Z)",                "2D isoline contour plot (filled: contourf)"},
        {"surf",      "surf([X, Y,] Z)",                   "3D shaded surface plot (wireframe: mesh)"},
        {"plot3",     "plot3(x, y, z)",                    "3D space curve plot"},
        {"polarplot", "polarplot(theta, rho)",             "Polar coordinate line plot"},
        {"pie",       "pie(values)",                       "Proportional pie chart"},
        {"title",     "title('text')",                     "Set active axes title"},
        {"xlabel",    "xlabel('text') / ylabel / zlabel",  "Set X, Y, or Z axis label"},
        {"xlim",      "xlim([lo hi]) / ylim / zlim",       "Set explicit X, Y, or Z axis range"},
        {"view",      "view(az, el) / view(2) / view(3)",  "Set 3D camera azimuth/elevation or 2D/3D projection"},
        {"grid",      "grid on / off / minor",             "Toggle major and minor axes grid lines"},
        {"legend",    "legend('s1', 's2', ...) / off",     "Show, label, or hide series legend"},
        {"colorbar",  "colorbar [on|off]",                 "Show or hide colormap scale bar"},
        {"colormap",  "colormap('parula'|'turbo'|'jet')",  "Set active axes colormap"},
        {"clf",       "clf",                               "Clear all axes and series from current figure"},
        {"close",     "close / close(id) / close all",     "Close active figure, specific figure, or all figures"},
    };

    eng.registerHelpTopic("os", "cmdeck OS, VFS & Hardware Commands", false, kCmdeckKernelOsHelp);
    eng.registerHelpTopic("graphics", "2D/3D Plotting & Figure Commands", false, kPlotHelp);
}

[[nodiscard]] keel::String make_single_line_preview(keel::StringRef full, keel::usize maxChars = 72u) {
    keel::String out;
    out.reserve(keel::min(full.size(), maxChars + 4u));
    bool prevSpace = false;
    for (keel::usize i = 0u; i < full.size(); ++i) {
        const char c = full[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
            continue;
        }
        if (c == ' ') {
            if (prevSpace) continue;
            prevSpace = true;
        } else {
            prevSpace = false;
        }
        if (out.size() >= maxChars) {
            out.append("...");
            break;
        }
        out.push_back(c);
    }
    return out;
}

[[nodiscard]] keel::StringRef describe_value_class(const Value& val) noexcept {
    if (val.isLogical()) return "logical";
    if (val.isChar()) return "char";
    if (val.isString()) return "string";
    if (val.isStruct()) return "struct";
    if (val.isCell()) return "cell";
    if (val.isFuncHandle()) return "function_handle";
    switch (val.type()) {
        case ValueType::DOUBLE: return "double";
        case ValueType::SINGLE: return "single";
        case ValueType::INT64:  return "int64";
        case ValueType::INT32:  return "int32";
        case ValueType::INT16:  return "int16";
        case ValueType::INT8:   return "int8";
        case ValueType::UINT64: return "uint64";
        case ValueType::UINT32: return "uint32";
        case ValueType::UINT16: return "uint16";
        case ValueType::UINT8:  return "uint8";
        default: return "value";
    }
}

void describe_value_dims(const Value& val,
                         keel::FixedString<48>& outDims,
                         keel::u64& outElems,
                         bool& outPlot1d,
                         bool& outPlot2d) {
    outPlot1d = false;
    outPlot2d = false;
    outElems = val.numel();
    const auto& d = val.dims();
    char b[48]{};
    if (d.ndim() <= 2) {
        outDims.assign(keel::format_buf(b, "{}x{}", d.rows(), d.cols()));
        if (val.isNumeric() || val.isLogical()) {
            if (outElems >= 2u && (d.rows() == 1u || d.cols() == 1u)) {
                outPlot1d = true;
            } else if (d.rows() >= 2u && d.cols() >= 2u) {
                outPlot2d = true;
            }
        }
    } else {
        outDims.assign(keel::format_buf(b, "{}x{}x{}", d.dim(0), d.dim(1), d.dim(2)));
    }
}

static constexpr keel::StringRef kTopSymbols[] = {
    // OS, VFS, Hardware & Network commands (numkit::os + cmdeck kernel extensions)
    "pwd", "cd", "ls", "dir", "stat", "isfile", "isfolder", "cat", "type", "head", "fhead", "tail", "ftail",
    "grep", "findfiles", "sha256sum", "crc32sum", "touch", "writefile", "mkdir", "rm", "rmdir",
    "cp", "copyfile", "mv", "movefile", "df", "disks", "du", "filesep", "pathsep", "fullfile",
    "fileparts", "tempdir", "tempname", "genpath", "uname", "sysinfo", "hostname", "uptime", "uptimems",
    "cputemp", "lscpu", "mem", "powerinfo", "env", "ps", "kill", "lsusb", "lspci", "lsgpu",
    "lsdrv", "loaddrv", "spawn", "run", "net", "ifconfig", "netstat", "nslookup", "ping",
    "setip", "bootnext", "armbootnext", "clearbootnext", "dmesg", "reboot", "boothost", "poweroff",
    // Plotting & Figures
    "figure", "subplot", "hold", "plot", "scatter", "bar", "stem", "stairs", "area",
    "histogram", "hist", "imagesc", "heatmap", "contour", "contourf", "surf", "mesh",
    "plot3", "polarplot", "pie", "title", "xlabel", "ylabel", "zlabel",
    "xlim", "ylim", "zlim", "view", "grid", "legend", "colorbar", "colormap", "clf", "close",
    // Workspace, Language & Numerical builtins
    "ans", "who", "whos", "clear", "clc", "help", "which", "exist", "format",
    "disp", "fprintf", "sprintf", "eval", "feval", "struct", "cell", "dictionary",
    "linspace", "logspace", "meshgrid", "zeros", "ones", "eye", "rand", "randn",
    "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "exp", "log", "log10",
    "sqrt", "abs", "round", "floor", "ceil", "mod", "rem", "sum", "mean", "std",
    "min", "max", "diff", "cumsum", "reshape", "transpose", "length", "numel", "size",
    "inv", "det", "eig", "svd", "lu", "qr", "chol", "norm", "rank", "poly", "roots",
    "interp1", "integral", "strcmp", "strcmpi", "contains", "split", "join", "replace",
    "num2str", "int2str", "dec2hex", "hex2dec", "pi",
    "function", "if", "elseif", "else", "for", "while", "switch", "case", "otherwise",
    "try", "catch", "end", "return", "break", "continue",
};

} // namespace

struct MSessionInstance {
    enum class AsyncJobKind : keel::u8 {
        None = 0u,
        EvalLine = 1u,
        RunScript = 2u,
    };

    keel::u64 id = 0u;
    SessionEnv env{};
    numkit::Engine engine{};
    keel::String packagesHostDir{};
    keel::String scriptsHostDir{};

    keel::Atomic<bool> cancelFlag{false};
    keel::Atomic<bool> busyFlag{false};
    mutable keel::Mutex asyncMtx{};
    keel::CondVar asyncCv{};
    keel::Thread workerThread{};
    bool workerSpawned = false;
    bool stopWorker = false;
    AsyncJobKind pendingJob = AsyncJobKind::None;
    keel::String pendingInput{};
    keel::String streamChunk{};
    bool streamClearedScreen = false;
    bool jobFinished = false;
    bool jobHadError = false;
    keel::String jobErrorText{};
    keel::String cachedCwd{"/data"};

    MSessionInstance(keel::u64 sessionId,
                     keel::StringRef sandboxRoot,
                     keel::StringRef packagesDir,
                     keel::StringRef initialCwd,
                     IMOsProvider& os)
        : id(sessionId),
          packagesHostDir(keel::String::from(packagesDir)),
          scriptsHostDir(sandboxRoot.empty() ? keel::String{} : keel::path_join(sandboxRoot, "data/scripts")) {
        env.osProvider = &os;
        env.sandboxRoot = keel::String::from(sandboxRoot);
        env.cwd = normalize_vfs_path("/data", initialCwd);
        cachedCwd = env.cwd.clone();

        configureEngine();
    }

    ~MSessionInstance() noexcept {
        cancelFlag.store(true, keel::MemoryOrder::Release);
        engine.requestCancel();
        if (workerSpawned) {
            {
                keel::LockGuard<keel::Mutex> lk(asyncMtx);
                stopWorker = true;
                asyncCv.notify_all();
            }
            workerThread.join();
            workerSpawned = false;
        }
    }

    void configureEngine() {
        engine.registerVirtualFS(keel::make_unique<CmdeckVirtualFS>(env));
        engine.pushScriptOrigin("cmdeck", "/data");
        engine.setCwd(env.cwd.as_ref());
        engine.setSystemProvider(keel::make_unique<CmdeckSystemProvider>(*env.osProvider));

        numkit::m_lang::installLanguageRuntime(engine);
        numkit::os::install(engine);
        numkit::math::install(engine);
        numkit::str::install(engine);
        numkit::linalg::install(engine);
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
        numkit::io::install(engine);
        numkit::hdf5::install(engine);
        numkit::table::install(engine);
        numkit::dsp::install(engine);
        numkit::signal::install(engine);
#if defined(CMDECK_SHELL_HAS_AUDIO)
        numkit::audio::install(engine);
#endif
        numkit::pkg::install(engine);
#endif
        install_cmdeck_io_builtins(engine);
        install_cmdeck_kernel_builtins(engine, env);
        install_cmdeck_plot_builtins(engine, env.figureHost);
        install_cmdeck_help_topics(engine);

        DisplayFormat fmt = engine.displayFormat();
        fmt.spacing = DisplayLineSpacing::Compact;
        engine.setDisplayFormat(fmt);

        MSessionInstance* self = this;
        engine.setClearScreenFunc([self]() {
            self->env.screenClearedFlag = true;
            if (self->busyFlag.load(keel::MemoryOrder::Acquire)) {
                keel::LockGuard<keel::Mutex> lk(self->asyncMtx);
                self->streamChunk.clear();
                self->streamClearedScreen = true;
            }
        });

        keel::Atomic<bool>* cancelPtr = &cancelFlag;
        engine.setCancelPollHook([cancelPtr]() -> bool {
            return cancelPtr->load(keel::MemoryOrder::Acquire);
        });

        if (!packagesHostDir.empty()) {
            engine.pluginLoader().addSearchPath(packagesHostDir.as_ref());
        }
        engine.addPath("/data/m/packages");
        engine.addPath("/data/scripts");
    }

    [[nodiscard]] bool isBusy() const noexcept {
        return busyFlag.load(keel::MemoryOrder::Acquire);
    }

    void cancelAndWaitIdle() noexcept {
        cancelFlag.store(true, keel::MemoryOrder::Release);
        engine.requestCancel();
        keel::LockGuard<keel::Mutex> lk(asyncMtx);
        while (busyFlag.load(keel::MemoryOrder::Acquire) || pendingJob != AsyncJobKind::None) {
            asyncCv.wait(asyncMtx);
        }
        cancelFlag.store(false, keel::MemoryOrder::Release);
        engine.clearCancel();
        streamChunk.clear();
        streamClearedScreen = false;
        jobFinished = false;
        jobHadError = false;
        jobErrorText.clear();
    }

    [[nodiscard]] bool startAsyncJob(AsyncJobKind kind, keel::StringRef input) {
        keel::LockGuard<keel::Mutex> lk(asyncMtx);
        if (busyFlag.load(keel::MemoryOrder::Acquire) || pendingJob != AsyncJobKind::None) {
            return false;
        }
        if (!workerSpawned) {
            MSessionInstance* self = this;
            char thName[32]{};
            const keel::StringRef tname = keel::format_buf(thName, "m_sess_{}", id);
            auto tr = keel::Thread::spawn([self]() { self->workerLoop(); }, tname);
            if (tr.is_err()) {
                return false;
            }
            workerThread = keel::move(tr.value());
            workerSpawned = true;
        }
        cancelFlag.store(false, keel::MemoryOrder::Release);
        engine.clearCancel();
        streamChunk.clear();
        streamClearedScreen = false;
        jobFinished = false;
        jobHadError = false;
        jobErrorText.clear();
        pendingInput.assign(input);
        pendingJob = kind;
        busyFlag.store(true, keel::MemoryOrder::Release);
        asyncCv.notify_one();
        return true;
    }

    void workerLoop() noexcept {
        for (;;) {
            AsyncJobKind kind = AsyncJobKind::None;
            keel::String input;
            {
                keel::LockGuard<keel::Mutex> lk(asyncMtx);
                while (!stopWorker && pendingJob == AsyncJobKind::None) {
                    asyncCv.wait(asyncMtx);
                }
                if (stopWorker) return;
                kind = pendingJob;
                pendingJob = AsyncJobKind::None;
                input = keel::move(pendingInput);
            }

            bool hadErr = false;
            keel::String errTxt;
            try {
                engine.rehashFiles();
                env.syncCwdFromEngine(engine);
                {
                    keel::LockGuard<keel::Mutex> lk(asyncMtx);
                    cachedCwd = env.cwd.clone();
                }
                env.screenClearedFlag = false;

                MSessionInstance* self = this;
                auto prevOut = engine.swapOutputFunc([self](keel::StringRef chunk) {
                    keel::LockGuard<keel::Mutex> lk(self->asyncMtx);
                    self->env.screenClearedFlag = false;
                    self->streamChunk.append(chunk);
                });

                if (kind == AsyncJobKind::EvalLine) {
                    const auto r = engine.evalSafe(input.as_ref());
                    if (!r.ok) {
                        hadErr = true;
                        errTxt = format_eval_error(r);
                    }
                } else if (kind == AsyncJobKind::RunScript) {
                    const keel::String normVfs = normalize_vfs_path(env.cwd.as_ref(), input.as_ref());
                    keel::String src;
                    if (env.vfsReadText(normVfs.as_ref(), src).is_err()) {
                        hadErr = true;
                        errTxt = keel::format("Cannot read script '{}'", normVfs.as_ref());
                    } else {
                        const keel::StringRef vfsDir = keel::path_dirname(normVfs.as_ref());
                        engine.pushScriptOrigin("cmdeck", vfsDir.empty() ? keel::StringRef("/data") : vfsDir, normVfs.as_ref());
                        const auto r = engine.evalFileSourceSafe(src.as_ref(), /*suppressEntryDisplay=*/true);
                        engine.popScriptOrigin();
                        if (!r.ok) {
                            hadErr = true;
                            errTxt = format_eval_error(r);
                        }
                    }
                }

                engine.swapOutputFunc(keel::move(prevOut));
                env.syncCwdFromEngine(engine);
            } catch (const keel::Exception& ex) {
                hadErr = true;
                errTxt = keel::String::from(ex.what());
            } catch (...) {
                hadErr = true;
                errTxt = keel::String::from("Unhandled exception during M evaluation");
            }

            {
                keel::LockGuard<keel::Mutex> lk(asyncMtx);
                env.screenClearedFlag = false;
                cachedCwd = env.cwd.clone();
                jobHadError = hadErr;
                jobErrorText = keel::move(errTxt);
                jobFinished = true;
                busyFlag.store(false, keel::MemoryOrder::Release);
                asyncCv.notify_all();
            }
        }
    }

    void clearWorkspaceVarsOnly() {
        cancelFlag.store(false, keel::MemoryOrder::Release);
        engine.clearCancel();
        keel::discard(engine.evalSafe("clear;"));
    }

    void resetAll() {
        cancelAndWaitIdle();
        clearWorkspaceVarsOnly();
        keel::LockGuard<keel::Mutex> figLk(env.figureHost.mutex());
        env.figureHost.clearHoldStates();
        env.figureHost.inner().ClearAll();
        env.figureHost.bumpGeneration();
    }
};

#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
void init_ide_worker_builtins(numkit::Engine& eng) {
    numkit::os::install(eng);
    numkit::math::install(eng);
    numkit::str::install(eng);
    numkit::linalg::install(eng);
    numkit::table::install(eng);
    numkit::dsp::install(eng);
    numkit::signal::install(eng);
#if defined(CMDECK_SHELL_HAS_AUDIO)
    numkit::audio::install(eng);
#endif
    numkit::pkg::install(eng);
    install_cmdeck_help_topics(eng);

    DisplayFormat fmt = eng.displayFormat();
    fmt.spacing = DisplayLineSpacing::Compact;
    eng.setDisplayFormat(fmt);
}

struct InProcIdeWorker {
    keel::u64 id = 0u;
    SessionEnv env{};
    keel::UniquePtr<numkit::ide::IdeSession> session{};
    keel::ipc::IpcChannel workerChannel{};
    keel::Thread thread{};
    keel::Atomic<bool> finished{false};
    bool threadSpawned = false;

    ~InProcIdeWorker() noexcept {
        stopAndJoin();
    }

    void stopAndJoin() noexcept {
        if (session) {
            session->engine().requestCancel();
        }
        workerChannel.signal_interrupt();
        workerChannel.close();
        if (threadSpawned) {
            thread.join();
            threadSpawned = false;
        }
    }
};
#endif

struct MSessionHost::Impl {
    IMOsProvider& osProvider;
    keel::String sandboxRoot{};
    keel::String packagesDir{};
    keel::Array<keel::UniquePtr<MSessionInstance>> sessions{};
    keel::u64 nextSessionId = 1u;
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
    mutable keel::Mutex ideWorkersMtx{};
    keel::Array<keel::UniquePtr<InProcIdeWorker>> ideWorkers{};
    keel::u64 nextIdeWorkerId = 1u;
#endif

    Impl(keel::StringRef root, IMOsProvider& os)
        : osProvider(os),
          sandboxRoot(keel::String::from(root)),
          packagesDir(root.empty() ? keel::String{} : keel::path_join(root, "data/m/packages")) {
        if (!packagesDir.empty()) {
            keel::discard(keel::fs_create_dirs(packagesDir.as_ref()));
        }
        // Always create default session #1 so `evalReplLine` / `resetRepl` work immediately.
        keel::discard(createSession("/data"));
    }

    ~Impl() noexcept {
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
        keel::Array<keel::UniquePtr<InProcIdeWorker>> closing;
        {
            keel::LockGuard<keel::Mutex> lk(ideWorkersMtx);
            closing = keel::move(ideWorkers);
        }
        for (keel::usize i = 0u; i < closing.size(); ++i) {
            if (closing[i]) closing[i]->stopAndJoin();
        }
#endif
    }

    [[nodiscard]] u64 createSession(keel::StringRef initialCwd) {
        const keel::u64 id = nextSessionId++;
        sessions.push_back(keel::make_unique<MSessionInstance>(
            id, sandboxRoot.as_ref(), packagesDir.as_ref(), initialCwd, osProvider));
        return id;
    }

    [[nodiscard]] MSessionInstance* findSession(keel::u64 sessionId) noexcept {
        if (sessions.empty()) return nullptr;
        for (keel::usize i = 0u; i < sessions.size(); ++i) {
            if (sessions[i] && sessions[i]->id == sessionId) return sessions[i].get();
        }
        return sessions[0].get();
    }

    [[nodiscard]] const MSessionInstance* findSession(keel::u64 sessionId) const noexcept {
        if (sessions.empty()) return nullptr;
        for (keel::usize i = 0u; i < sessions.size(); ++i) {
            if (sessions[i] && sessions[i]->id == sessionId) return sessions[i].get();
        }
        return sessions[0].get();
    }
};

MSessionHost::MSessionHost(keel::StringRef sandboxRoot, IMOsProvider& osProvider)
    : m_impl(keel::make_unique<Impl>(sandboxRoot, osProvider)),
      m_sandboxRoot(keel::String::from(sandboxRoot)),
      m_packagesDir(sandboxRoot.empty() ? keel::String{} : keel::path_join(sandboxRoot, "data/m/packages")) {}

MSessionHost::~MSessionHost() noexcept = default;

bool MSessionHost::isIncompleteInput(keel::StringRef code) noexcept {
    if (has_unclosed_m_block_comment(code)) return true;

    keel::i32 bracket = 0;
    keel::i32 blockOpen = 0;
    try {
        numkit::m_lang::Lexer lex(code);
        const auto toks = lex.tokenize();
        bool prevWasDot = false;
        for (keel::usize i = 0u; i < toks.size(); ++i) {
            const auto& t = toks[i];
            if (t.type == numkit::m_lang::TokenType::COMMENT) continue;
            switch (t.type) {
                case numkit::m_lang::TokenType::LPAREN:
                case numkit::m_lang::TokenType::LBRACKET:
                case numkit::m_lang::TokenType::LBRACE:
                    ++bracket;
                    break;
                case numkit::m_lang::TokenType::RPAREN:
                case numkit::m_lang::TokenType::RBRACKET:
                case numkit::m_lang::TokenType::RBRACE:
                    if (bracket > 0) --bracket;
                    break;
                case numkit::m_lang::TokenType::KW_IF:
                case numkit::m_lang::TokenType::KW_FOR:
                case numkit::m_lang::TokenType::KW_WHILE:
                case numkit::m_lang::TokenType::KW_FUNCTION:
                case numkit::m_lang::TokenType::KW_SWITCH:
                case numkit::m_lang::TokenType::KW_TRY:
                case numkit::m_lang::TokenType::KW_CLASSDEF:
                    if (bracket == 0 && !prevWasDot) ++blockOpen;
                    break;
                case numkit::m_lang::TokenType::KW_END:
                    if (bracket == 0 && !prevWasDot && blockOpen > 0) --blockOpen;
                    break;
                case numkit::m_lang::TokenType::IDENTIFIER:
                    if (bracket == 0 && !prevWasDot) {
                        if (t.value.as_ref() == "spmd") {
                            ++blockOpen;
                        } else if (blockOpen > 0 &&
                                   (t.value.as_ref() == "arguments" || t.value.as_ref() == "properties" ||
                                    t.value.as_ref() == "methods" || t.value.as_ref() == "events" ||
                                    t.value.as_ref() == "enumeration")) {
                            ++blockOpen;
                        }
                    }
                    break;
                default:
                    break;
            }
            prevWasDot = (t.type == numkit::m_lang::TokenType::DOT);
        }
    } catch (const numkit::Error& err) {
        if (err.what() != nullptr && keel::StringRef(err.what()).starts_with("Unclosed bracket")) {
            return true;
        }
        return false;
    } catch (...) {
        return false;
    }

    if (bracket > 0 || blockOpen > 0) return true;

    keel::StringRef trimmed = code;
    while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r')) {
        trimmed.remove_suffix(1u);
    }
    const keel::usize lastNl = trimmed.rfind('\n');
    const keel::StringRef lastLine = (lastNl == keel::kInvalidIndex) ? trimmed : trimmed.substr(lastNl + 1u);
    return line_has_m_continuation(lastLine);
}

u64 MSessionHost::createSession(keel::StringRef initialCwd) {
    return m_impl->createSession(initialCwd);
}

void MSessionHost::closeSession(keel::u64 sessionId) {
    if (m_impl->sessions.size() <= 1u) {
        resetSession(sessionId);
        return;
    }
    for (keel::usize i = 0u; i < m_impl->sessions.size(); ++i) {
        if (m_impl->sessions[i] && m_impl->sessions[i]->id == sessionId) {
            m_impl->sessions.erase(i);
            return;
        }
    }
}

void MSessionHost::resetSession(keel::u64 sessionId) {
    if (MSessionInstance* s = m_impl->findSession(sessionId)) {
        s->resetAll();
    }
}

String MSessionHost::getSessionCwd(keel::u64 sessionId) const {
    if (const MSessionInstance* s = m_impl->findSession(sessionId)) {
        if (s->isBusy()) {
            keel::LockGuard<keel::Mutex> lk(s->asyncMtx);
            return s->cachedCwd.clone();
        }
        const keel::StringRef ec = s->engine.cwd().as_ref();
        if (!ec.empty()) {
            return normalize_vfs_path("/data", ec);
        }
        return s->env.cwd.clone();
    }
    return String::from("/data");
}

void MSessionHost::setSessionCwd(keel::u64 sessionId, keel::StringRef vfsPath) {
    if (MSessionInstance* s = m_impl->findSession(sessionId)) {
        if (s->isBusy()) return;
        s->env.syncCwdFromEngine(s->engine);
        s->env.cwd = normalize_vfs_path(s->env.cwd.as_ref(), vfsPath);
        s->env.pushCwdToEngine(s->engine);
        keel::LockGuard<keel::Mutex> lk(s->asyncMtx);
        s->cachedCwd = s->env.cwd.clone();
    }
}

bool MSessionHost::evalReplLine(keel::StringRef line,
                                keel::String& outText,
                                bool& outIsError,
                                bool& outClearedScreen) {
    return evalSessionLine(1u, line, outText, outIsError, outClearedScreen);
}

void MSessionHost::resetRepl() {
    resetSession(1u);
}

bool MSessionHost::evalSessionLine(keel::u64 sessionId,
                                   keel::StringRef line,
                                   keel::String& outText,
                                   bool& outIsError,
                                   bool& outClearedScreen) {
    outClearedScreen = false;
    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s) {
        outIsError = true;
        outText.assign("No active M session");
        return false;
    }
    if (s->isBusy()) {
        outIsError = true;
        outText.assign("M session is busy evaluating another command");
        return false;
    }

    s->cancelFlag.store(false, keel::MemoryOrder::Release);
    s->engine.clearCancel();
    s->engine.rehashFiles();
    s->env.syncCwdFromEngine(s->engine);
    s->env.screenClearedFlag = false;

    keel::String captured;
    auto prevOut = s->engine.swapOutputFunc([s, &captured, &outClearedScreen](keel::StringRef chunk) {
        if (s->env.screenClearedFlag) {
            captured.clear();
            s->env.screenClearedFlag = false;
            outClearedScreen = true;
        }
        captured.append(chunk);
    });
    const auto r = s->engine.evalSafe(line);
    s->engine.swapOutputFunc(keel::move(prevOut));
    s->env.syncCwdFromEngine(s->engine);
    {
        keel::LockGuard<keel::Mutex> lk(s->asyncMtx);
        s->cachedCwd = s->env.cwd.clone();
    }

    if (s->env.screenClearedFlag) {
        captured.clear();
        s->env.screenClearedFlag = false;
        outClearedScreen = true;
    }

    if (!r.ok) {
        outIsError = true;
        outText = format_eval_error(r);
        return false;
    }
    outIsError = false;
    outText = keel::move(captured);
    return true;
}

void MSessionHost::listSessionVariables(keel::u64 sessionId, keel::Array<DeckWorkspaceVar>& out) const {
    out.clear();
    const MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s || s->isBusy()) return;

    auto& eng = const_cast<numkit::Engine&>(s->engine);
    const auto names = eng.workspaceVarNames(true);
    out.reserve(names.size());
    for (keel::usize i = 0u; i < names.size(); ++i) {
        const keel::StringRef varName = names[i].as_ref();
        const Value* vp = eng.getVariable(varName);
        if (!vp) continue;

        DeckWorkspaceVar dst{};
        dst.name.assign(varName);
        dst.type_text.assign(describe_value_class(*vp));
        dst.byte_size = keel::as<keel::u64>(vp->deepBytes());
        if (dst.byte_size == 0u) dst.byte_size = 8u;
        describe_value_dims(*vp, dst.dims_text, dst.elem_count, dst.is_plottable_1d, dst.is_plottable_2d);

        DisplayFormat compactFmt = eng.displayFormat();
        compactFmt.spacing = DisplayLineSpacing::Compact;
        if (vp->isChar() && vp->dims().rows() <= 1u) {
            const keel::String sVal = vp->toString();
            dst.full_value = keel::format("'{}'", sVal.as_ref());
            dst.preview = keel::format("'{}'", make_single_line_preview(sVal.as_ref(), 64u));
        } else if (vp->isString() && vp->isScalar()) {
            const keel::String sVal = vp->toString();
            dst.full_value = keel::format("\"{}\"", sVal.as_ref());
            dst.preview = keel::format("\"{}\"", make_single_line_preview(sVal.as_ref(), 64u));
        } else {
            dst.full_value = numkit::formatDisplay(*vp, "", compactFmt, eng.allocator());
            dst.preview = make_single_line_preview(dst.full_value.as_ref(), 72u);
        }
        out.push_back(keel::move(dst));
    }
}

bool MSessionHost::removeSessionVariable(keel::u64 sessionId, keel::StringRef varName) {
    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s || s->isBusy() || varName.empty()) return false;
    for (keel::usize i = 0u; i < varName.size(); ++i) {
        if (!is_ident_char(varName[i])) return false;
    }
    if (s->engine.getVariable(varName) == nullptr) return false;
    const keel::String cmd = keel::format("clear('{}');", varName);
    return s->engine.evalSafe(cmd.as_ref()).ok;
}

void MSessionHost::clearSessionVariables(keel::u64 sessionId) {
    if (MSessionInstance* s = m_impl->findSession(sessionId)) {
        if (s->isBusy()) return;
        s->clearWorkspaceVarsOnly();
    }
}

void MSessionHost::completeSessionInput(keel::u64 sessionId,
                                        keel::StringRef input,
                                        keel::usize cursorByte,
                                        keel::Array<keel::String>& outCandidates,
                                        keel::usize& outReplaceStart,
                                        keel::usize& outReplaceEnd) const {
    outCandidates.clear();
    const keel::usize cur = keel::min(cursorByte, input.size());
    outReplaceStart = cur;
    outReplaceEnd = cur;

    const MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s || s->isBusy()) return;

    auto completeVfsFragment = [&](keel::StringRef rawFrag, keel::usize fragStart) {
        const keel::usize lastSlash = rawFrag.rfind('/');
        keel::String dirQuery;
        keel::StringRef namePrefix;
        if (lastSlash == keel::kInvalidIndex) {
            dirQuery = s->env.cwd.clone();
            namePrefix = rawFrag;
            outReplaceStart = fragStart;
        } else {
            const keel::StringRef dirPart = (lastSlash == 0u) ? keel::StringRef("/") : rawFrag.substr(0u, lastSlash);
            dirQuery = normalize_vfs_path(s->env.cwd.as_ref(), dirPart);
            namePrefix = rawFrag.substr(lastSlash + 1u);
            outReplaceStart = fragStart + lastSlash + 1u;
        }
        keel::Array<DeckDirEntry> entries;
        if (s->env.vfsListDir(dirQuery.as_ref(), entries).is_ok()) {
            for (keel::usize i = 0u; i < entries.size(); ++i) {
                if (starts_with_icase(entries[i].name.as_ref(), namePrefix)) {
                    keel::String cand = keel::String::from(entries[i].name.as_ref());
                    if (entries[i].is_dir) cand.push_back('/');
                    outCandidates.push_back(keel::move(cand));
                }
            }
        }
    };

    // 1. Check if cursor is inside an unclosed `'...'` or `"..."` string literal -> complete VFS paths!
    bool inDQuote = false;
    bool inSQuote = false;
    keel::usize strStart = 0u;
    for (keel::usize i = 0u; i < cur; ++i) {
        const char c = input[i];
        if (inDQuote) {
            if (c == '"') {
                if (i + 1u < cur && input[i + 1u] == '"') ++i;
                else inDQuote = false;
            }
            continue;
        }
        if (inSQuote) {
            if (c == '\'') {
                if (i + 1u < cur && input[i + 1u] == '\'') ++i;
                else inSQuote = false;
            }
            continue;
        }
        if (c == '"') {
            inDQuote = true;
            strStart = i + 1u;
        } else if (c == '\'') {
            const bool isTranspose = (i > 0u) &&
                (is_ident_char(input[i - 1u]) || input[i - 1u] == ')' ||
                 input[i - 1u] == ']' || input[i - 1u] == '}' || input[i - 1u] == '.');
            if (!isTranspose) {
                inSQuote = true;
                strStart = i + 1u;
            }
        }
    }
    if (inDQuote || inSQuote) {
        completeVfsFragment(input.substr(strStart, cur - strStart), strStart);
        return;
    }

    // 2. Check command-style path completion (`cd scr<Tab>`, `ls /da<Tab>`, `cat bo<Tab>`, `run wel<Tab>`).
    keel::usize lineStart = cur;
    while (lineStart > 0u && input[lineStart - 1u] != '\n' && input[lineStart - 1u] != ';') {
        --lineStart;
    }
    keel::usize p = lineStart;
    while (p < cur && (input[p] == ' ' || input[p] == '\t')) ++p;
    const keel::usize cmdStart = p;
    while (p < cur && is_ident_char(input[p])) ++p;
    const keel::StringRef firstTok = input.substr(cmdStart, p - cmdStart);
    if (p < cur && (input[p] == ' ' || input[p] == '\t')) {
        static constexpr keel::StringRef kPathCommands[] = {
            "cd", "ls", "dir", "stat", "isfile", "isfolder", "cat", "type",
            "head", "fhead", "tail", "ftail", "grep", "findfiles", "sha256sum", "crc32sum",
            "touch", "du", "mkdir", "rm", "rmdir", "cp", "copyfile",
            "mv", "movefile", "loaddrv", "spawn", "run",
        };
        bool isPathCmd = false;
        for (keel::usize k = 0u; k < sizeof(kPathCommands) / sizeof(kPathCommands[0]); ++k) {
            if (firstTok == kPathCommands[k]) { isPathCmd = true; break; }
        }
        if (isPathCmd) {
            keel::usize argStart = cur;
            while (argStart > p && input[argStart - 1u] != ' ' && input[argStart - 1u] != '\t') {
                --argStart;
            }
            completeVfsFragment(input.substr(argStart, cur - argStart), argStart);
            return;
        }
    }

    // 3. Struct field completion (`st.<field>`).
    keel::usize tokStart = cur;
    while (tokStart > 0u && is_ident_char(input[tokStart - 1u])) {
        --tokStart;
    }
    outReplaceStart = tokStart;
    const keel::StringRef prefix = input.substr(tokStart, cur - tokStart);

    if (tokStart > 1u && input[tokStart - 1u] == '.') {
        keel::usize baseStart = tokStart - 1u;
        while (baseStart > 0u && is_ident_char(input[baseStart - 1u])) {
            --baseStart;
        }
        const keel::StringRef varName = input.substr(baseStart, (tokStart - 1u) - baseStart);
        if (const Value* vp = const_cast<numkit::Engine&>(s->engine).getVariable(varName)) {
            if (vp->isStruct()) {
                const auto fnames = numkit::structs::fieldNamesInOrder(*vp);
                for (keel::usize i = 0u; i < fnames.size(); ++i) {
                    if (starts_with_icase(fnames[i].as_ref(), prefix)) {
                        outCandidates.push_back(fnames[i].clone());
                    }
                }
                return;
            }
        }
    }

    auto pushIfMatch = [&](keel::StringRef sym) {
        if (!starts_with_icase(sym, prefix)) return;
        for (keel::usize k = 0u; k < outCandidates.size(); ++k) {
            if (outCandidates[k].as_ref() == sym) return;
        }
        outCandidates.push_back(keel::String::from(sym));
    };

    const auto varNames = s->engine.workspaceVarNames(true);
    for (keel::usize i = 0u; i < varNames.size(); ++i) {
        pushIfMatch(varNames[i].as_ref());
    }
    for (keel::usize i = 0u; i < sizeof(kTopSymbols) / sizeof(kTopSymbols[0]); ++i) {
        pushIfMatch(kTopSymbols[i]);
    }
}

guikit::plot::IFigureHost* MSessionHost::sessionFigureHost(keel::u64 sessionId) noexcept {
    if (MSessionInstance* s = m_impl->findSession(sessionId)) {
        return &s->env.figureHost;
    }
    return nullptr;
}

void MSessionHost::lockSessionFigures(keel::u64 sessionId) const noexcept {
    if (const MSessionInstance* s = m_impl->findSession(sessionId)) {
        s->env.figureHost.mutex().lock();
    }
}

void MSessionHost::unlockSessionFigures(keel::u64 sessionId) const noexcept {
    if (const MSessionInstance* s = m_impl->findSession(sessionId)) {
        s->env.figureHost.mutex().unlock();
    }
}

bool MSessionHost::runScriptFile(keel::StringRef vfsPath, keel::String& outMsg, keel::u64 sessionId) {
    outMsg.clear();
    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s) {
        outMsg.assign("No active M session");
        return false;
    }
    if (s->isBusy()) {
        outMsg.assign("M session is busy evaluating another command");
        return false;
    }

    const keel::String normVfs = normalize_vfs_path("/data", vfsPath);
    keel::String src;
    if (s->env.vfsReadText(normVfs.as_ref(), src).is_err()) {
        outMsg = keel::format("Cannot read script '{}'", normVfs.as_ref());
        return false;
    }

    s->cancelFlag.store(false, keel::MemoryOrder::Release);
    s->engine.clearCancel();
    s->engine.rehashFiles();
    const keel::StringRef vfsDir = keel::path_dirname(normVfs.as_ref());
    s->engine.pushScriptOrigin("cmdeck", vfsDir.empty() ? keel::StringRef("/data") : vfsDir, normVfs.as_ref());

    keel::String printed;
    auto prevOut = s->engine.swapOutputFunc([&printed](keel::StringRef chunk) {
        printed.append(chunk);
    });
    const auto res = s->engine.evalFileSourceSafe(src.as_ref(), /*suppressEntryDisplay=*/true);
    s->engine.swapOutputFunc(keel::move(prevOut));
    s->engine.popScriptOrigin();
    s->env.syncCwdFromEngine(s->engine);
    {
        keel::LockGuard<keel::Mutex> lk(s->asyncMtx);
        s->cachedCwd = s->env.cwd.clone();
    }

    if (!res.ok) {
        outMsg = format_eval_error(res);
        return false;
    }
    outMsg = printed.empty() ? keel::String::from("Script finished (exit 0)") : keel::move(printed);
    return true;
}

bool MSessionHost::startSessionEvalAsync(keel::u64 sessionId, keel::StringRef line) {
    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s) return false;
    return s->startAsyncJob(MSessionInstance::AsyncJobKind::EvalLine, line);
}

bool MSessionHost::startSessionScriptAsync(keel::u64 sessionId, keel::StringRef vfsPath) {
    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s) return false;
    return s->startAsyncJob(MSessionInstance::AsyncJobKind::RunScript, vfsPath);
}

bool MSessionHost::isSessionBusy(keel::u64 sessionId) const noexcept {
    const MSessionInstance* s = m_impl->findSession(sessionId);
    return s ? s->isBusy() : false;
}

void MSessionHost::cancelSessionEval(keel::u64 sessionId) noexcept {
    if (MSessionInstance* s = m_impl->findSession(sessionId)) {
        s->cancelFlag.store(true, keel::MemoryOrder::Release);
        s->engine.requestCancel();
    }
}

bool MSessionHost::pollSessionAsync(keel::u64 sessionId,
                                    keel::String& outStreamChunk,
                                    bool& outClearedScreen,
                                    bool& outFinished,
                                    bool& outHadError,
                                    keel::String& outErrorText) {
    outStreamChunk.clear();
    outClearedScreen = false;
    outFinished = false;
    outHadError = false;
    outErrorText.clear();

    MSessionInstance* s = m_impl->findSession(sessionId);
    if (!s) return false;

    keel::LockGuard<keel::Mutex> lk(s->asyncMtx);
    bool anyActivity = false;
    if (s->streamClearedScreen) {
        outClearedScreen = true;
        s->streamClearedScreen = false;
        anyActivity = true;
    }
    if (!s->streamChunk.empty()) {
        outStreamChunk = keel::move(s->streamChunk);
        s->streamChunk.clear();
        anyActivity = true;
    }
    if (s->jobFinished) {
        outFinished = true;
        outHadError = s->jobHadError;
        outErrorText = keel::move(s->jobErrorText);
        s->jobFinished = false;
        s->jobHadError = false;
        s->jobErrorText.clear();
        anyActivity = true;
    }
    return anyActivity;
}

bool MSessionHost::supportsEmbeddedIde() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
    return true;
#else
    return false;
#endif
}

String MSessionHost::resolveIdeHostPath(keel::StringRef vfsPath) const {
    keel::String normVfs = map_host_or_vfs_to_vfs(m_sandboxRoot.as_ref(), "/data", vfsPath);
    if (m_sandboxRoot.empty()) {
        return normVfs;
    }
    keel::String host;
    if (resolve_sandbox_host_path(m_sandboxRoot.as_ref(), normVfs.as_ref(), host)) {
        return keel::path_normalize(host.as_ref());
    }
    return keel::path_normalize(m_sandboxRoot.as_ref());
}

String MSessionHost::toDeckVfsPath(keel::StringRef ideOrVfsPath) const {
    return map_host_or_vfs_to_vfs(m_sandboxRoot.as_ref(), "/data", ideOrVfsPath);
}

String MSessionHost::defaultIdeWorkingDir() const {
    keel::String scriptsDir = resolveIdeHostPath("/data/scripts");
    if (keel::fs_is_dir(scriptsDir.as_ref())) {
        return scriptsDir;
    }
    return resolveIdeHostPath("/data");
}

void MSessionHost::getDefaultIdeSearchPaths(keel::Array<keel::String>& outPaths) const {
    outPaths.clear();
    outPaths.push_back(resolveIdeHostPath("/data/m/packages"));
    outPaths.push_back(resolveIdeHostPath("/data/scripts"));
}

u64 MSessionHost::spawnIdeWorkerChannel(keel::ipc::IpcChannel& outClientChannel) {
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
    // Reap any previously finished worker threads first.
    {
        keel::Array<keel::UniquePtr<InProcIdeWorker>> reaped;
        {
            keel::LockGuard<keel::Mutex> lk(m_impl->ideWorkersMtx);
            keel::usize i = 0u;
            while (i < m_impl->ideWorkers.size()) {
                if (m_impl->ideWorkers[i] &&
                    m_impl->ideWorkers[i]->finished.load(keel::MemoryOrder::Acquire)) {
                    reaped.push_back(keel::move(m_impl->ideWorkers[i]));
                    m_impl->ideWorkers.erase(i);
                } else {
                    ++i;
                }
            }
        }
        for (keel::usize i = 0u; i < reaped.size(); ++i) {
            if (reaped[i]) reaped[i]->stopAndJoin();
        }
    }

    keel::ipc::ChannelOptions opts{};
    opts.magic = numkit::ide::kIdeMagic;
    auto pairRes = keel::ipc::IpcChannel::create_pair(opts);
    if (pairRes.is_err()) {
        return 0u;
    }

    auto worker = keel::make_unique<InProcIdeWorker>();
    worker->env.osProvider = &m_impl->osProvider;
    worker->env.sandboxRoot = m_sandboxRoot.clone();
    worker->env.cwd = keel::String::from("/data/scripts");
    worker->session = keel::make_unique<numkit::ide::IdeSession>(&init_ide_worker_builtins);

    numkit::Engine& eng = worker->session->engine();
    eng.setSystemProvider(keel::make_unique<CmdeckSystemProvider>(m_impl->osProvider));
    install_cmdeck_kernel_builtins(eng, worker->env);
    const keel::String initDir = defaultIdeWorkingDir();
    if (!initDir.empty()) {
        eng.setCwd(initDir.as_ref());
    }
    if (!m_packagesDir.empty()) {
        eng.pluginLoader().addSearchPath(m_packagesDir.as_ref());
    }
    keel::Array<keel::String> sp;
    getDefaultIdeSearchPaths(sp);
    for (keel::usize i = 0u; i < sp.size(); ++i) {
        eng.addPath(sp[i].as_ref());
    }

    worker->workerChannel = keel::move(pairRes.value().second);

    keel::u64 workerId = 0u;
    {
        keel::LockGuard<keel::Mutex> lk(m_impl->ideWorkersMtx);
        workerId = m_impl->nextIdeWorkerId++;
        worker->id = workerId;
        InProcIdeWorker* raw = worker.get();
        char thName[32]{};
        const keel::StringRef tname = keel::format_buf(thName, "ide_w_{}", workerId);
        auto tr = keel::Thread::spawn([raw]() {
            keel::discard(raw->session->runBlocking(raw->workerChannel));
            raw->finished.store(true, keel::MemoryOrder::Release);
        }, tname);
        if (tr.is_err()) {
            return 0u;
        }
        worker->thread = keel::move(tr.value());
        worker->threadSpawned = true;
        m_impl->ideWorkers.push_back(keel::move(worker));
    }

    outClientChannel = keel::move(pairRes.value().first);
    return workerId;
#else
    keel::discard(outClientChannel);
    return 0u;
#endif
}

void MSessionHost::stopIdeWorkerChannel(keel::u64 workerId) noexcept {
#if defined(CMDECK_SHELL_HAS_IDE_WORKER)
    if (workerId == 0u) return;
    keel::UniquePtr<InProcIdeWorker> target;
    {
        keel::LockGuard<keel::Mutex> lk(m_impl->ideWorkersMtx);
        for (keel::usize i = 0u; i < m_impl->ideWorkers.size(); ++i) {
            if (m_impl->ideWorkers[i] && m_impl->ideWorkers[i]->id == workerId) {
                target = keel::move(m_impl->ideWorkers[i]);
                m_impl->ideWorkers.erase(i);
                break;
            }
        }
    }
    if (target) {
        target->stopAndJoin();
    }
#else
    keel::discard(workerId);
#endif
}

} // namespace cmdeck::shell
