#include "cmdeck/shell/views/pages/commander_page.hpp"

#include "cmdeck/abi/extensions.h"
#include "cmdeck/shell/shell_utils.hpp"
#include "keel/fs.h"
#include "keel/io.h"

namespace cmdeck::shell {
using namespace keel;

// ============================================================================
// DeckBackendCommanderVfs
// ============================================================================

void DeckBackendCommanderVfs::ListVolumes(Array<cmdeck::commander::CommanderVolume>& out) {
    out.clear();
    {
        cmdeck::commander::CommanderVolume vData{};
        vData.label.assign("/data");
        vData.rootPath = String::from("/data");
        out.push_back(keel::move(vData));
    }
    {
        cmdeck::commander::CommanderVolume vBoot{};
        vBoot.label.assign("/boot");
        vBoot.rootPath = String::from("/boot");
        out.push_back(keel::move(vBoot));
    }
    {
        cmdeck::commander::CommanderVolume vRoot{};
        vRoot.label.assign("/");
        vRoot.rootPath = String::from("/");
        out.push_back(keel::move(vRoot));
    }
}

String DeckBackendCommanderVfs::DefaultLeftPath() {
    return String::from("/data");
}

String DeckBackendCommanderVfs::DefaultRightPath() {
    return String::from("/boot");
}

bool DeckBackendCommanderVfs::IsRootPath(StringRef path) const noexcept {
    return path.empty() || path == "/";
}

String DeckBackendCommanderVfs::NormalizePath(StringRef baseDir, StringRef rawInput) const {
    return NormalizeVfsInput(baseDir.empty() ? StringRef("/") : baseDir, rawInput);
}

String DeckBackendCommanderVfs::ParentPath(StringRef path) const {
    return ParentVfsPath(path);
}

String DeckBackendCommanderVfs::JoinPath(StringRef dir, StringRef name) const {
    return JoinVfsPath(dir, name);
}

bool DeckBackendCommanderVfs::PathExists(StringRef path, bool& outIsDir) {
    const String norm = NormalizeVfsInput("/", path);
    if (norm.empty() || norm.as_ref() == "/") {
        outIsDir = true;
        return true;
    }
    const String par = ParentVfsPath(norm.as_ref());
    const StringRef base = path_basename(norm.as_ref());
    Array<DeckDirEntry> entries{};
    if (m_backend.listDir(par.as_ref(), entries).is_err()) {
        outIsDir = false;
        return false;
    }
    for (usize i = 0u; i < entries.size(); ++i) {
        if (entries[i].name.as_ref() == base) {
            outIsDir = entries[i].is_dir;
            return true;
        }
    }
    outIsDir = false;
    return false;
}

Error DeckBackendCommanderVfs::ListDir(
    StringRef dirPath,
    Array<cmdeck::commander::CommanderDirEntry>& out
) {
    out.clear();
    Array<DeckDirEntry> raw{};
    const Error e = m_backend.listDir(dirPath, raw);
    if (e.is_err()) {
        return e;
    }
    out.reserve(raw.size());
    for (usize i = 0u; i < raw.size(); ++i) {
        cmdeck::commander::CommanderDirEntry ce{};
        ce.name.assign(raw[i].name.as_ref());
        ce.isDir = raw[i].is_dir;
        ce.size = raw[i].size;
        ce.mtimeNs = raw[i].mtime_ns;
        out.push_back(ce);
    }
    return Error::ok();
}

Error DeckBackendCommanderVfs::ReadTextPreview(StringRef path, usize maxBytes, String& out) {
    return m_backend.readTextPreview(path, maxBytes, out);
}

Error DeckBackendCommanderVfs::ReadEditableText(
    StringRef path,
    usize maxBytes,
    String& out,
    bool& outIsBinary,
    bool& outTooLarge
) {
    outTooLarge = false;
    const String host = m_backend.resolveIdeHostPath(path);
    if (!host.empty()) {
        if (auto st = fs_stat(host.as_ref()); st.is_ok() && st.value().size > as<u64>(maxBytes)) {
            outTooLarge = true;
            out.clear();
            outIsBinary = false;
            return Error::ok();
        }
    }
    const Error e = m_backend.readEditableText(path, maxBytes, out, outIsBinary);
    if (e.code == ErrorCode::InvalidArgument && out.empty()) {
        // Fallback when backend rejected strictly because size > maxBytes
        String probe{};
        if (m_backend.readTextPreview(path, 64u, probe).is_ok()) {
            outTooLarge = true;
            return Error::ok();
        }
    }
    return e;
}

Error DeckBackendCommanderVfs::WriteTextFile(StringRef path, StringRef content) {
    return m_backend.writeTextConfig(path, content);
}

Error DeckBackendCommanderVfs::MakeDir(StringRef dirPath) {
    return m_backend.makeDir(dirPath);
}

Error DeckBackendCommanderVfs::RemoveSingle(StringRef path, bool isDir) {
    discard(isDir);
    return m_backend.removePath(path);
}

Error DeckBackendCommanderVfs::RenamePath(StringRef oldPath, StringRef newPath) {
    return m_backend.renamePath(oldPath, newPath);
}

Error DeckBackendCommanderVfs::CopyFileChunked(
    StringRef srcPath,
    StringRef dstPath,
    FunctionRef<bool(u64 chunkBytes)> onProgress
) {
    if (onProgress && !onProgress(0u)) {
        return Error{ErrorCode::Cancelled, 0};
    }
    if (m_backend.isHostPreview()) {
        const String hostSrc = m_backend.resolveIdeHostPath(srcPath);
        const String hostDst = m_backend.resolveIdeHostPath(dstPath);
        if (!hostSrc.empty() && !hostDst.empty() && fs_exists(hostSrc.as_ref())) {
            auto inRes = File::open(hostSrc.as_ref(), FileMode::Read);
            if (inRes.is_ok()) {
                const StringRef parentDir = path_dirname(hostDst.as_ref());
                if (!parentDir.empty()) {
                    discard(fs_create_dirs(parentDir));
                }
                auto outRes = File::open(hostDst.as_ref(), FileMode::Write);
                if (outRes.is_err()) {
                    return outRes.error();
                }
                constexpr usize kChunkBytes = 256u * 1024u;
                Array<u8> chunk{};
                chunk.resize(kChunkBytes);
                for (;;) {
                    auto nRes = inRes.value().read(MutByteRef(chunk.data(), chunk.size()));
                    if (nRes.is_err()) {
                        discard(outRes.value().close());
                        discard(fs_remove(hostDst.as_ref()));
                        return nRes.error();
                    }
                    const usize n = nRes.value();
                    if (n == 0u) {
                        break;
                    }
                    outRes.value().write(ByteRef(chunk.data(), n));
                    if (outRes.value().sticky_error().is_err()) {
                        const Error err = outRes.value().sticky_error();
                        discard(outRes.value().close());
                        discard(fs_remove(hostDst.as_ref()));
                        return err;
                    }
                    if (onProgress && !onProgress(as<u64>(n))) {
                        discard(outRes.value().close());
                        discard(fs_remove(hostDst.as_ref()));
                        return Error{ErrorCode::Cancelled, 0};
                    }
                }
                return outRes.value().close();
            }
        }
    }

    const Error e = m_backend.copyFile(srcPath, dstPath);
    if (e.is_ok() && onProgress) {
        u64 fileBytes = 0u;
        const String hostDst = m_backend.resolveIdeHostPath(dstPath);
        if (!hostDst.empty()) {
            if (auto st = fs_stat(hostDst.as_ref()); st.is_ok()) {
                fileBytes = st.value().size;
            }
        }
        if (!onProgress(fileBytes)) {
            return Error{ErrorCode::Cancelled, 0};
        }
    }
    return e;
}

String DeckBackendCommanderVfs::ResolveHostInspectPath(StringRef path) const {
    return m_backend.resolveIdeHostPath(path);
}

// ============================================================================
// CommanderPage
// ============================================================================

CommanderPage::CommanderPage(IDeckSystemBackend& backend)
    : m_vfs(backend)
    , m_workbench(&m_vfs, cmdeck::commander::CommanderWorkbenchConfig{
          .asyncFileJobs = true,
          .asyncInspectorWorker = true,
          .showPinButton = true,
      }) {
    m_workbench.SetDeferOverlayModals(true);
}

void CommanderPage::SetPanePath(IDeckSystemBackend& backend, usize paneIdx, StringRef path, StringRef selectEntry) {
    discard(backend);
    m_workbench.SetPanePath(paneIdx, path, selectEntry);
}

void CommanderPage::ReloadPane(IDeckSystemBackend& backend, usize paneIdx, StringRef selectEntry) {
    discard(backend);
    m_workbench.ReloadPane(paneIdx, selectEntry);
}

void CommanderPage::ReloadDirtyPanes(IDeckSystemBackend& backend, bool dataMounted) {
    discard(backend);
    if (!m_initialReloadDone || (dataMounted && !m_wasDataMounted)) {
        m_initialReloadDone = true;
        m_wasDataMounted = dataMounted;
        m_workbench.RefreshVolumes();
        m_workbench.ReloadAllPanes();
    } else {
        m_wasDataMounted = dataMounted;
    }
}

void CommanderPage::RebuildAllPaneViews(IDeckSystemBackend& backend) {
    discard(backend);
    m_workbench.ReloadAllPanes();
}

void CommanderPage::SetQuickView(IDeckSystemBackend& backend, bool enabled) {
    discard(backend);
    m_workbench.SetQuickView(enabled);
}

bool CommanderPage::OpenViewer(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    discard(backend);
    return m_workbench.OpenViewer(vfsPath, onStatus);
}

bool CommanderPage::OpenEditor(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    bool allowCreateNew,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    discard(backend);
    return m_workbench.OpenEditor(vfsPath, allowCreateNew, onStatus);
}

void CommanderPage::OpenInspector(StringRef vfsPath) {
    m_workbench.OpenInspector(vfsPath);
}

void CommanderPage::NavigateEditorTo(usize line1, usize col1) {
    m_workbench.NavigateEditorTo(line1, col1);
}

void CommanderPage::CloseSubView() noexcept {
    m_workbench.CloseAllModals();
}

CommanderMode CommanderPage::ActiveMode() const noexcept {
    switch (m_workbench.ActiveMode()) {
        case cmdeck::commander::CommanderMode::Viewer:
            return CommanderMode::Viewer;
        case cmdeck::commander::CommanderMode::Editor:
            return CommanderMode::Editor;
        case cmdeck::commander::CommanderMode::Inspector:
            return CommanderMode::Inspector;
        case cmdeck::commander::CommanderMode::Panels:
        default:
            return CommanderMode::Panels;
    }
}

void CommanderPage::ApplyConfigLine(StringRef line) {
    m_workbench.ApplyConfigLine(line);
}

void CommanderPage::AppendConfig(String& outCfg) const {
    m_workbench.AppendConfig(outCfg);
}

void CommanderPage::PopulateHooks(
    IDeckSystemBackend& backend,
    const CommanderPageCallbacks& cbs,
    Array<guikit::inspector::InspectHostAction>& outActions,
    cmdeck::commander::CommanderHostHooks& outHooks
) {
    outActions.clear();
    if (cbs.onStatus) {
        outHooks.onStatus = [&cbs](StringRef msg, bool isErr) { cbs.onStatus(msg, isErr); };
    }
    if (cbs.onSaveUiConfig) {
        outHooks.onSaveUiConfig = [&cbs]() { cbs.onSaveUiConfig(); };
    }
    outHooks.canRunFile = [](StringRef path) -> bool {
        return is_m_script_path(path) || is_app_path(path) || is_drv_path(path);
    };
    outHooks.runActionLabel = [](StringRef path) -> StringRef {
        if (is_m_script_path(path)) return "Run Script";
        if (is_drv_path(path)) return "Load Driver";
        return "Launch App";
    };
    outHooks.onRunFile = [&backend, &cbs](StringRef fullPath, StringRef cwd) {
        if (is_m_script_path(fullPath)) {
            if (cbs.onRunScript) {
                cbs.onRunScript(fullPath);
            }
            return;
        }
        String msg{};
        const StringRef baseName = path_basename(fullPath);
        if (is_app_path(fullPath)) {
            const bool ok = backend.launchApp(fullPath, {}, cwd, msg);
            if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
            if (cbs.onRecordLaunch) cbs.onRecordLaunch(baseName, msg.as_ref(), !ok);
            if (cbs.onForceSnapshot) cbs.onForceSnapshot();
            return;
        }
        if (is_drv_path(fullPath)) {
            const bool ok = backend.loadDriver(fullPath, msg);
            if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
            if (cbs.onRecordLaunch) cbs.onRecordLaunch(baseName, msg.as_ref(), !ok);
            if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        }
    };
    if (cbs.onOpenInIde) {
        outHooks.onOpenInIde = [&cbs](StringRef p, usize ln, usize col) {
            cbs.onOpenInIde(p, ln, col);
        };
    }
    outHooks.onPinShortcut = [&cbs](StringRef fullPath, bool isDir, StringRef cwd) {
        if (!cbs.onPinShortcut) return;
        const StringRef name = path_basename(fullPath);
        DeckShortcut sc{};
        sc.title.assign(name.empty() ? fullPath : name);
        sc.target.assign(fullPath);
        if (isDir) {
            sc.kind = DeckShortcutKind::Folder;
        } else if (is_m_script_path(fullPath)) {
            sc.kind = DeckShortcutKind::Script;
            sc.cwd.assign(cwd);
        } else if (is_drv_path(fullPath)) {
            sc.kind = DeckShortcutKind::Driver;
        } else {
            sc.kind = DeckShortcutKind::App;
            sc.cwd.assign(cwd);
        }
        cbs.onPinShortcut(sc);
    };

    if (cbs.onOpenInInspector) {
        guikit::inspector::InspectHostAction openInsp{};
        openInsp.id = String::from("open_inspector");
        openInsp.label = String::from("Open in Inspector");
        openInsp.tooltip = String::from("Open in multi-tab Inspector Workbench");
        openInsp.primary = true;
        outActions.push_back(keel::move(openInsp));

        guikit::inspector::InspectHostAction cmpInsp{};
        cmpInsp.id = String::from("compare_inspector");
        cmpInsp.label = String::from("Split Compare");
        cmpInsp.tooltip = String::from("Compare side-by-side in Inspector Workbench");
        cmpInsp.primary = false;
        outActions.push_back(keel::move(cmpInsp));
    }
    if (cbs.onOpenInIde) {
        guikit::inspector::InspectHostAction ideAct{};
        ideAct.id = String::from("open_ide");
        ideAct.label = String::from("Open in IDE");
        ideAct.tooltip = String::from("Open this file in NumKit IDE");
        ideAct.primary = false;
        outActions.push_back(keel::move(ideAct));
    }
    if (!outActions.empty()) {
        outHooks.inspectorHostActions = outActions.as_ref();
        outHooks.onInspectorHostAction = [this, &backend, &cbs](const guikit::inspector::InspectActionContext& ctx) {
            const String vfsPath = backend.toDeckVfsPath(ctx.rootUri);
            if (ctx.actionId == "open_inspector" && cbs.onOpenInInspector) {
                CloseSubView();
                cbs.onOpenInInspector(vfsPath.as_ref(), false);
            } else if (ctx.actionId == "compare_inspector" && cbs.onOpenInInspector) {
                CloseSubView();
                cbs.onOpenInInspector(vfsPath.as_ref(), true);
            } else if (ctx.actionId == "open_ide" && cbs.onOpenInIde) {
                CloseSubView();
                cbs.onOpenInIde(vfsPath.as_ref(), 1u, 1u);
            }
        };
    }
}

void CommanderPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOpen,
    const CommanderPageCallbacks& cbs
) {
    Array<guikit::inspector::InspectHostAction> actions{};
    cmdeck::commander::CommanderHostHooks hooks{};
    PopulateHooks(backend, cbs, actions, hooks);
    m_workbench.Render(ui, externalModalOpen, hooks);
}

void CommanderPage::RenderEditorModal(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOnTop,
    const CommanderPageCallbacks& cbs
) {
    Array<guikit::inspector::InspectHostAction> actions{};
    cmdeck::commander::CommanderHostHooks hooks{};
    PopulateHooks(backend, cbs, actions, hooks);
    m_workbench.RenderOverlayModals(ui, externalModalOnTop, hooks);
}

} // namespace cmdeck::shell
