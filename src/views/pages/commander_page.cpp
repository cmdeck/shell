#include "cmdeck/shell/views/pages/commander_page.hpp"

#include "cmdeck/abi/extensions.h"
#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/display/separator.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/address_bar.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/split_view.hpp"
#include "guikit/overlays/context_menu.hpp"
#include "guikit/surfaces/status_bar.hpp"
#include "guikit/surfaces/toolbar.hpp"
#include "keel/format.h"
#include "keel/fs.h"

namespace cmdeck::shell {
using namespace keel;

CommanderPage::CommanderPage() {
    m_panes[0].path.assign("/data");
    m_panes[0].pathInput.assign("/data");
    RecordPaneHistory(0u, "/data");
    m_panes[1].path.assign("/boot");
    m_panes[1].pathInput.assign("/boot");
    RecordPaneHistory(1u, "/boot");
}

void CommanderPage::RecordPaneHistory(usize paneIdx, StringRef path) {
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

void CommanderPage::SetPanePath(IDeckSystemBackend& backend, usize paneIdx, StringRef path, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    const String norm = NormalizeVfsInput("/", path);
    m_panes[paneIdx].path.assign(norm.as_ref());
    m_panes[paneIdx].pathInput.assign(norm.as_ref());
    m_panes[paneIdx].needsReload = true;
    RecordPaneHistory(paneIdx, norm.as_ref());
    ReloadPane(backend, paneIdx, selectEntry);
}

void CommanderPage::ReloadDirtyPanes(IDeckSystemBackend& backend) {
    if (m_panes[0].needsReload) ReloadPane(backend, 0u);
    if (m_panes[1].needsReload) ReloadPane(backend, 1u);
}

void CommanderPage::RebuildAllPaneViews(IDeckSystemBackend& backend) {
    RebuildPaneView(backend, 0u);
    RebuildPaneView(backend, 1u);
}

void CommanderPage::SetQuickView(IDeckSystemBackend& backend, bool enabled) {
    m_quickView = enabled;
    if (enabled) UpdateQuickView(backend);
}

bool CommanderPage::OpenViewer(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    return m_editorModal.OpenViewer(backend, vfsPath, onStatus);
}

bool CommanderPage::OpenEditor(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    bool allowCreateNew,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    return m_editorModal.OpenEditor(backend, vfsPath, allowCreateNew, onStatus);
}

void CommanderPage::NavigateEditorTo(usize line1, usize col1) {
    m_editorModal.NavigateTo(line1, col1);
}

void CommanderPage::CloseSubView() noexcept {
    m_editorModal.Close();
}

void CommanderPage::ApplyConfigLine(StringRef line) {
    if (!line.starts_with("pane0_") && !line.starts_with("pane1_")) return;
    const usize pIdx = (line[4u] == '1') ? 1u : 0u;
    auto& pn = m_panes[pIdx];
    const StringRef kv = line.substr(6u);
    if (kv.starts_with("date=")) pn.showDateModified = (TrimWs(kv.substr(5u)) == "1");
    else if (kv.starts_with("type=")) pn.showType = (TrimWs(kv.substr(5u)) != "0");
    else if (kv.starts_with("size=")) pn.showSize = (TrimWs(kv.substr(5u)) != "0");
    else if (kv.starts_with("hidden=")) pn.showHiddenFiles = (TrimWs(kv.substr(7u)) != "0");
    else if (kv.starts_with("sort=")) pn.sortKey = ParseCommanderSortKeyCfg(TrimWs(kv.substr(5u)));
    else if (kv.starts_with("asc=")) pn.sortAsc = (TrimWs(kv.substr(4u)) != "0");
    ClampHiddenCommanderSortKey(pn.showDateModified, pn.showType, pn.showSize, pn.sortKey);
}

void CommanderPage::AppendConfig(String& outCfg) const {
    char buf[160]{};
    for (usize p = 0u; p < 2u; ++p) {
        const auto& pn = m_panes[p];
        outCfg.append(format_buf(
            buf,
            "pane{}_date={}\npane{}_type={}\npane{}_size={}\npane{}_hidden={}\npane{}_sort={}\npane{}_asc={}\n",
            p, pn.showDateModified ? 1 : 0,
            p, pn.showType ? 1 : 0,
            p, pn.showSize ? 1 : 0,
            p, pn.showHiddenFiles ? 1 : 0,
            p, CommanderSortKeyToCfg(pn.sortKey),
            p, pn.sortAsc ? 1 : 0
        ));
    }
}

void CommanderPage::RebuildPaneView(IDeckSystemBackend& backend, usize paneIdx, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];

    FixedString<128> keepName{};
    if (!selectEntry.empty()) {
        keepName.assign(selectEntry);
    } else if (const DeckDirEntry* curSel = SelectedEntry(paneIdx)) {
        keepName = curSel->name;
    }
    const bool wasParentSelected = selectEntry.empty() && IsParentRowSelected(paneIdx);

    pane.entries.clear();
    pane.dirCount = 0u;
    pane.fileCount = 0u;
    pane.totalFileBytes = 0u;

    for (usize i = 0u; i < pane.rawEntries.size(); ++i) {
        const DeckDirEntry& re = pane.rawEntries[i];
        if (!pane.showHiddenFiles && IsHiddenEntryName(re.name.as_ref())) {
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
    SortDirEntries(pane.entries, pane.sortKey, pane.sortAsc);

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
        UpdateQuickView(backend);
    }
}

void CommanderPage::ReloadPane(IDeckSystemBackend& backend, usize paneIdx, StringRef selectEntry) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];
    pane.needsReload = false;
    pane.errorMsg.clear();
    pane.rawEntries.clear();
    pane.pathInput.assign(pane.path.as_ref());

    const Error e = backend.listDir(pane.path.as_ref(), pane.rawEntries);
    if (e.is_err()) {
        char buf[128]{};
        pane.errorMsg.assign(format_buf(buf, "Cannot open {} (error {})", pane.path.as_ref(), as<i32>(e.code)));
    }
    RebuildPaneView(backend, paneIdx, selectEntry);
}

bool CommanderPage::HasParentRow(usize paneIdx) const noexcept {
    if (paneIdx >= 2u) return false;
    const StringRef p = m_panes[paneIdx].path.as_ref();
    return !p.empty() && p != "/";
}

bool CommanderPage::IsParentRowSelected(usize paneIdx) const noexcept {
    if (!HasParentRow(paneIdx)) return false;
    return m_panes[paneIdx].tableState.selectedRow == 0;
}

const DeckDirEntry* CommanderPage::SelectedEntry(usize paneIdx) const noexcept {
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

void CommanderPage::NavigateUp(IDeckSystemBackend& backend, usize paneIdx) {
    if (!HasParentRow(paneIdx)) return;
    const String cur = String::from(m_panes[paneIdx].path.as_ref());
    const String childName = String::from(path_basename(cur.as_ref()));
    const String par = ParentVfsPath(cur.as_ref());
    SetPanePath(backend, paneIdx, par.as_ref(), childName.as_ref());
}

void CommanderPage::SwapPanes(IDeckSystemBackend& backend) {
    const FixedString<192> p0 = m_panes[0].path;
    const FixedString<192> p1 = m_panes[1].path;
    const i32 sel0 = m_panes[0].tableState.selectedRow;
    const i32 sel1 = m_panes[1].tableState.selectedRow;
    SetPanePath(backend, 0u, p1.as_ref());
    SetPanePath(backend, 1u, p0.as_ref());
    m_panes[0].tableState.selectedRow = sel1;
    m_panes[1].tableState.selectedRow = sel0;
    m_activePane = 1u - m_activePane;
    if (m_quickView) UpdateQuickView(backend);
}

void CommanderPage::UpdateQuickView(IDeckSystemBackend& backend) {
    const auto& pane = m_panes[m_activePane];
    if (IsParentRowSelected(m_activePane)) {
        const String par = ParentVfsPath(pane.path.as_ref());
        m_quickViewPath.assign(par.as_ref());
        m_quickViewText.assign("Parent directory: ");
        m_quickViewText.append(par.as_ref());
        return;
    }
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) {
        m_quickViewPath.clear();
        m_quickViewText.assign("(no item selected)");
        return;
    }
    const String full = JoinVfsPath(pane.path.as_ref(), entry->name.as_ref());
    if (entry->is_dir) {
        m_quickViewPath.assign(full.as_ref());
        Array<DeckDirEntry> sub;
        if (backend.listDir(full.as_ref(), sub).is_ok()) {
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
                FormatBytesShort(fBytes, szBuf, sizeof(szBuf))
            ));
        } else {
            m_quickViewText.assign("Directory: ");
            m_quickViewText.append(full.as_ref());
        }
        return;
    }
    m_quickViewPath.assign(full.as_ref());
    if (backend.readTextPreview(full.as_ref(), 16384u, m_quickViewText).is_err()) {
        m_quickViewText.assign("(cannot read file)");
    }
}

void CommanderPage::ActivateRow(
    IDeckSystemBackend& backend,
    usize paneIdx,
    usize tableRowIdx,
    const CommanderPageCallbacks& cbs
) {
    if (paneIdx >= 2u) return;
    auto& pane = m_panes[paneIdx];
    m_activePane = paneIdx;
    if (HasParentRow(paneIdx) && tableRowIdx == 0u) {
        NavigateUp(backend, paneIdx);
        return;
    }
    const usize parentOffset = HasParentRow(paneIdx) ? 1u : 0u;
    if (tableRowIdx < parentOffset) return;
    const usize entryIdx = tableRowIdx - parentOffset;
    if (entryIdx >= pane.entries.size()) return;
    const auto& entry = pane.entries[entryIdx];
    const String full = JoinVfsPath(pane.path.as_ref(), entry.name.as_ref());
    if (entry.is_dir) {
        pane.tableState.selectedRow = 0;
        SetPanePath(backend, paneIdx, full.as_ref());
        return;
    }

    String msg;
    if (is_app_path(entry.name.as_ref())) {
        const bool ok = backend.launchApp(full.as_ref(), {}, pane.path.as_ref(), msg);
        if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
        if (cbs.onRecordLaunch) cbs.onRecordLaunch(entry.name.as_ref(), msg.as_ref(), !ok);
        if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        return;
    }
    if (is_drv_path(entry.name.as_ref())) {
        const bool ok = backend.loadDriver(full.as_ref(), msg);
        if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
        if (cbs.onRecordLaunch) cbs.onRecordLaunch(entry.name.as_ref(), msg.as_ref(), !ok);
        if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        return;
    }
    // Inspectable data/audio files -> InspectorModal!
    if (cbs.isInspectableDataFile && cbs.onInspectDataFile && cbs.isInspectableDataFile(full.as_ref())) {
        cbs.onInspectDataFile(full.as_ref());
        return;
    }
    // `.m` scripts and editable text/config files -> simple modal CodeEditor (binary falls back to Viewer)!
    keel::discard(OpenEditor(backend, full.as_ref(), false, cbs.onStatus));
}

void CommanderPage::TriggerRunSelected(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry || entry->is_dir) {
        if (cbs.onStatus) cbs.onStatus("Select a script (*.m), app (*.app), or driver (*.drv) to run (F9)", false);
        return;
    }
    const auto& pane = m_panes[m_activePane];
    const String full = JoinVfsPath(pane.path.as_ref(), entry->name.as_ref());
    if (is_m_script_path(entry->name.as_ref())) {
        if (cbs.onRunScript) {
            cbs.onRunScript(full.as_ref());
        }
        return;
    }
    String msg;
    if (is_app_path(entry->name.as_ref())) {
        const bool ok = backend.launchApp(full.as_ref(), {}, pane.path.as_ref(), msg);
        if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
        if (cbs.onRecordLaunch) cbs.onRecordLaunch(entry->name.as_ref(), msg.as_ref(), !ok);
        if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        return;
    }
    if (is_drv_path(entry->name.as_ref())) {
        const bool ok = backend.loadDriver(full.as_ref(), msg);
        if (cbs.onStatus) cbs.onStatus(msg.as_ref(), !ok);
        if (cbs.onRecordLaunch) cbs.onRecordLaunch(entry->name.as_ref(), msg.as_ref(), !ok);
        if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        return;
    }
    if (cbs.onStatus) cbs.onStatus("Selected file is not executable (*.m / *.app / *.drv)", true);
}

void CommanderPage::TriggerView(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) {
        if (cbs.onStatus) cbs.onStatus("Select a file to view (F3)", false);
        return;
    }
    if (entry->is_dir) {
        SetQuickView(backend, !m_quickView);
        return;
    }
    const String full = JoinVfsPath(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    if (cbs.isInspectableDataFile && cbs.onInspectDataFile && cbs.isInspectableDataFile(full.as_ref())) {
        cbs.onInspectDataFile(full.as_ref());
        return;
    }
    keel::discard(OpenViewer(backend, full.as_ref(), cbs.onStatus));
}

void CommanderPage::TriggerEdit(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry || entry->is_dir) {
        if (cbs.onStatus) cbs.onStatus("Select a file to edit (F4) or press Shift+F4 for a new file", false);
        return;
    }
    const String full = JoinVfsPath(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    keel::discard(OpenEditor(backend, full.as_ref(), false, cbs.onStatus));
}

void CommanderPage::TriggerNewFile() {
    m_opsModals.OpenNewFile("script.m");
}

void CommanderPage::TriggerCopy(const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) {
        if (cbs.onStatus) cbs.onStatus("Select an item to copy (F5)", false);
        return;
    }
    const usize dstPane = 1u - m_activePane;
    const String srcPath = JoinVfsPath(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    const String dstDefault = JoinVfsPath(m_panes[dstPane].path.as_ref(), entry->name.as_ref());
    m_opsModals.OpenCopy(entry->name.as_ref(), srcPath.as_ref(), entry->is_dir, dstDefault.as_ref());
}

void CommanderPage::TriggerRenMov(const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) {
        if (cbs.onStatus) cbs.onStatus("Select an item to rename or move (F6)", false);
        return;
    }
    const usize dstPane = 1u - m_activePane;
    const String oldPath = JoinVfsPath(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    const String dstDefault = (m_panes[dstPane].path.as_ref() != m_panes[m_activePane].path.as_ref())
        ? JoinVfsPath(m_panes[dstPane].path.as_ref(), entry->name.as_ref())
        : String::from(entry->name.as_ref());
    m_opsModals.OpenRenMov(entry->name.as_ref(), oldPath.as_ref(), entry->is_dir, dstDefault.as_ref());
}

void CommanderPage::TriggerMkdir() {
    m_opsModals.OpenMkdir();
}

void CommanderPage::TriggerDelete(const CommanderPageCallbacks& cbs) {
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) {
        if (cbs.onStatus) cbs.onStatus("Select an item to delete (F8)", false);
        return;
    }
    const String full = JoinVfsPath(m_panes[m_activePane].path.as_ref(), entry->name.as_ref());
    m_opsModals.OpenDelete(entry->name.as_ref(), full.as_ref(), entry->is_dir);
}

void CommanderPage::PinSelection(const CommanderPageCallbacks& cbs) {
    const auto& pane = m_panes[m_activePane];
    const DeckDirEntry* entry = SelectedEntry(m_activePane);
    if (!entry) return;
    const String full = JoinVfsPath(pane.path.as_ref(), entry->name.as_ref());
    DeckShortcut sc{};
    sc.title.assign(entry->name.as_ref());
    sc.target.assign(full.as_ref());
    if (entry->is_dir) {
        sc.kind = DeckShortcutKind::Folder;
    } else if (is_m_script_path(entry->name.as_ref())) {
        sc.kind = DeckShortcutKind::Script;
        sc.cwd.assign(pane.path.as_ref());
    } else if (is_drv_path(entry->name.as_ref())) {
        sc.kind = DeckShortcutKind::Driver;
    } else {
        sc.kind = DeckShortcutKind::App;
        sc.cwd.assign(pane.path.as_ref());
    }
    if (cbs.onPinShortcut) cbs.onPinShortcut(sc);
}

void CommanderPage::HandleShortcuts(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOpen,
    const CommanderPageCallbacks& cbs
) {
    if (externalModalOpen || IsAnyModalOpen()) return;
    if (m_panes[0].isEditingAddress || m_panes[1].isEditingAddress) return;

    const auto mods = ui.GetKeyModifiers();
    if (!mods.Any()) {
        if (ui.IsKeyPressed(guikit::Key::Tab)) {
            m_activePane = 1u - m_activePane;
            if (m_quickView) UpdateQuickView(backend);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::Backspace)) {
            NavigateUp(backend, m_activePane);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::Enter) || ui.IsKeyPressed(guikit::Key::NumpadEnter)) {
            const i32 sel = m_panes[m_activePane].tableState.selectedRow;
            if (sel >= 0) ActivateRow(backend, m_activePane, as<usize>(sel), cbs);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::F3)) { TriggerView(backend, cbs); return; }
        if (ui.IsKeyPressed(guikit::Key::F4)) { TriggerEdit(backend, cbs); return; }
        if (ui.IsKeyPressed(guikit::Key::F5)) { TriggerCopy(cbs); return; }
        if (ui.IsKeyPressed(guikit::Key::F6)) { TriggerRenMov(cbs); return; }
        if (ui.IsKeyPressed(guikit::Key::F7)) { TriggerMkdir(); return; }
        if (ui.IsKeyPressed(guikit::Key::F8) || ui.IsKeyPressed(guikit::Key::Delete)) {
            TriggerDelete(cbs);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::F9)) { TriggerRunSelected(backend, cbs); return; }
    } else if (mods.shift && !mods.ctrl && !mods.alt) {
        if (ui.IsKeyPressed(guikit::Key::F4)) {
            TriggerNewFile();
            return;
        }
    } else if (mods.IsPrimary() && !mods.shift && !mods.alt) {
        if (ui.IsKeyPressed(guikit::Key::Q)) {
            SetQuickView(backend, !m_quickView);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::U)) {
            SwapPanes(backend);
            return;
        }
        if (ui.IsKeyPressed(guikit::Key::R)) {
            ReloadPane(backend, 0u);
            ReloadPane(backend, 1u);
            if (cbs.onStatus) cbs.onStatus("Commander refreshed", false);
            return;
        }
    }
}

void CommanderPage::RenderPanels(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    const CommanderPageCallbacks& cbs
) {
    using namespace guikit;
    const auto bookmarks = DefaultCommanderBookmarks();

    auto renderPane = [&](usize paneIdx) {
        auto scope = ui.IdScope((paneIdx == 0u) ? "commander_left_pane" : "commander_right_pane");
        auto& pane = m_panes[paneIdx];
        const bool isActive = (m_activePane == paneIdx);
        auto col = Column(ui, ColumnOptions{
            .gap = 0.0f,
            .padding = Padding::All(0.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
        });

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
            accum = JoinVfsPath(accum.as_ref(), part);
            segments.push_back(AddressBarSegment{.text = part, .tooltip = accum.as_ref()});
            segPrefixes.push_back(accum.clone());
            segNames.push_back(part);
        }

        Array<StringRef> histRefs;
        for (usize i = 0u; i < pane.history.size(); ++i) {
            histRefs.push_back(pane.history[i].as_ref());
        }
        for (usize b = 0u; b < bookmarks.size(); ++b) {
            const StringRef bm = bookmarks[b];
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
        addrCbs.onChildren = [&backend, &segPrefixes, &segNames](usize segIdx, Array<AddressBarEntry>& outEntries) {
            outEntries.clear();
            if (segIdx >= segPrefixes.size()) return;
            Array<DeckDirEntry> children;
            if (backend.listDir(segPrefixes[segIdx].as_ref(), children).is_err()) return;
            SortDirEntries(children);
            const StringRef nextSeg = (segIdx + 1u < segNames.size()) ? segNames[segIdx + 1u] : StringRef{};
            for (usize i = 0u; i < children.size(); ++i) {
                if (!children[i].is_dir) continue;
                AddressBarEntry ae{};
                ae.text = String::from(children[i].name.as_ref());
                ae.value = JoinVfsPath(segPrefixes[segIdx].as_ref(), children[i].name.as_ref());
                ae.icon = Icon::Folder();
                ae.active = (!nextSeg.empty() && children[i].name.as_ref() == nextSeg);
                outEntries.push_back(keel::move(ae));
            }
        };
        addrCbs.onComplete = [&backend, &pane](StringRef query, Array<AddressBarEntry>& outCompletions) {
            outCompletions.clear();
            const String fullQuery = query.empty()
                ? String::from(pane.path.as_ref())
                : (query.front() == '/' ? String::from(query) : JoinVfsPath(pane.path.as_ref(), query));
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
            if (backend.listDir(dirPart, items).is_err()) return;
            SortDirEntries(items);
            for (usize i = 0u; i < items.size(); ++i) {
                if (!StartsWithIcase(items[i].name.as_ref(), prefix)) continue;
                const String candidate = JoinVfsPath(dirPart, items[i].name.as_ref());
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

        AddressBarResult addrRes{};
        if (auto tb = Toolbar(ui, ToolbarOptions{
            .style = ToolbarStyle::Header,
            .overflow = ToolbarOverflow::AutoCompact,
            .padding = Padding::Symmetric(6.0f, 4.0f),
            .size = UiSize::Sm,
        })) {
            addrRes = AddressBar(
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
        }
        pane.isEditingAddress = addrRes.isEditing;
        if (addrRes.isEditing || addrRes.response.clicked) {
            m_activePane = paneIdx;
        }
        if (addrRes.clickedSegment.has_value() && *addrRes.clickedSegment < segPrefixes.size()) {
            m_activePane = paneIdx;
            SetPanePath(backend, paneIdx, segPrefixes[*addrRes.clickedSegment].as_ref());
        } else if (addrRes.childSegment.has_value() && !addrRes.selectedChildValue.empty()) {
            m_activePane = paneIdx;
            SetPanePath(backend, paneIdx, addrRes.selectedChildValue);
        } else if (addrRes.selectedHistory.has_value() && *addrRes.selectedHistory < histRefs.size()) {
            m_activePane = paneIdx;
            SetPanePath(backend, paneIdx, histRefs[*addrRes.selectedHistory]);
        } else if (addrRes.submittedText) {
            m_activePane = paneIdx;
            const String dest = NormalizeVfsInput(pane.path.as_ref(), pane.pathInput.as_ref());
            SetPanePath(backend, paneIdx, dest.as_ref());
        }

        if (!pane.errorMsg.empty()) {
            Text(ui, pane.errorMsg.as_ref(), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Danger});
        }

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
            RunRow,
            OpenInIdeRow,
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
                ClampHiddenCommanderSortKey(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
                needRebuildView = true;
            }
            if (menu.Checkbox("Type", pane.showType, {.keepOpen = true})) {
                ClampHiddenCommanderSortKey(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
                needRebuildView = true;
            }
            if (menu.Checkbox("Size", pane.showSize, {.keepOpen = true})) {
                ClampHiddenCommanderSortKey(pane.showDateModified, pane.showType, pane.showSize, pane.sortKey);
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
                EnsureCommanderSortColumnVisible(pane.sortKey, pane.showDateModified, pane.showType, pane.showSize);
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
                .border = Border{.width = 0.0f, .radius = 0.0f},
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
                if (m_quickView) UpdateQuickView(backend);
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
                        if (m_quickView) UpdateQuickView(backend);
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
                    tbl.TextCell(FormatMtimeUtc(e.mtime_ns, dtBuf, sizeof(dtBuf)));
                }
                if (pane.showType) {
                    tbl.TextCell(ClassifyDirEntryKind(e));
                }
                if (pane.showSize) {
                    tbl.TextCell(e.is_dir ? StringRef("<DIR>") : FormatBytesShort(e.size, szBuf, sizeof(szBuf)));
                }

                const Response rowRes = row.GetResponse();
                if (rowRes.rightClicked) {
                    rowRightClicked = true;
                    m_activePane = paneIdx;
                    pane.tableState.selectedRow = as<i32>(rIdx);
                    if (m_quickView) UpdateQuickView(backend);
                }
                if (auto rMenu = ContextMenuOnRightClick(ui, rowRes, {.size = UiSize::Sm})) {
                    tbl.HighlightRow(rIdx);
                    const String fullEntryPath = JoinVfsPath(pane.path.as_ref(), e.name.as_ref());
                    const bool isDataInspect = (!e.is_dir && cbs.isInspectableDataFile && cbs.isInspectableDataFile(fullEntryPath.as_ref()));
                    if (e.is_dir) {
                        if (rMenu.Item("Open Folder", {.shortcut = "Enter", .icon = Icon::Folder()})) {
                            pendingCmd = PaneMenuCmd::ActivateRow;
                            pendingRowIdx = rIdx;
                        }
                    } else {
                        if (isDataInspect) {
                            if (rMenu.Item("Inspect Data / Signal", {.shortcut = "Enter", .icon = Icon::Eye()})) {
                                pendingCmd = PaneMenuCmd::ActivateRow;
                                pendingRowIdx = rIdx;
                            }
                        }
                        if (is_app_path(e.name.as_ref()) || is_m_script_path(e.name.as_ref()) || is_drv_path(e.name.as_ref())) {
                            const StringRef runLbl = is_drv_path(e.name.as_ref()) ? "Load Driver" :
                                                     is_m_script_path(e.name.as_ref()) ? "Run Script" : "Run App";
                            if (rMenu.Item(runLbl, {.shortcut = "F9", .icon = Icon::Play()})) {
                                pendingCmd = PaneMenuCmd::RunRow;
                                pendingRowIdx = rIdx;
                            }
                        }
                        if (rMenu.Item("View", {.shortcut = "F3", .icon = Icon::Eye()})) {
                            pendingCmd = PaneMenuCmd::ViewRow;
                            pendingRowIdx = rIdx;
                        }
                        if (rMenu.Item("Edit", {.shortcut = is_m_script_path(e.name.as_ref()) ? "Enter / F4" : "F4", .icon = Icon::Edit()})) {
                            pendingCmd = PaneMenuCmd::EditRow;
                            pendingRowIdx = rIdx;
                        }
                        if (cbs.onOpenInIde && (is_m_script_path(e.name.as_ref()) || isDataInspect)) {
                            if (rMenu.Item("Open in IDE", {.icon = Icon::ExternalLink()})) {
                                pendingCmd = PaneMenuCmd::OpenInIdeRow;
                                pendingRowIdx = rIdx;
                            }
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
            RebuildPaneView(backend, paneIdx);
            if (cbs.onSaveUiConfig) cbs.onSaveUiConfig();
        }

        switch (pendingCmd) {
            case PaneMenuCmd::ActivateRow:
                ActivateRow(backend, paneIdx, pendingRowIdx, cbs);
                break;
            case PaneMenuCmd::RunRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerRunSelected(backend, cbs);
                break;
            case PaneMenuCmd::OpenInIdeRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                if (const DeckDirEntry* selE = SelectedEntry(paneIdx)) {
                    if (!selE->is_dir && cbs.onOpenInIde) {
                        const String full = JoinVfsPath(pane.path.as_ref(), selE->name.as_ref());
                        cbs.onOpenInIde(full.as_ref(), 1u, 1u);
                    }
                }
                break;
            case PaneMenuCmd::GoParent:
                m_activePane = paneIdx;
                NavigateUp(backend, paneIdx);
                break;
            case PaneMenuCmd::ViewRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerView(backend, cbs);
                break;
            case PaneMenuCmd::EditRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerEdit(backend, cbs);
                break;
            case PaneMenuCmd::CopyRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerCopy(cbs);
                break;
            case PaneMenuCmd::RenMovRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerRenMov(cbs);
                break;
            case PaneMenuCmd::DeleteRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                TriggerDelete(cbs);
                break;
            case PaneMenuCmd::PinRow:
                m_activePane = paneIdx;
                pane.tableState.selectedRow = as<i32>(pendingRowIdx);
                PinSelection(cbs);
                break;
            case PaneMenuCmd::NewFile:
                m_activePane = paneIdx;
                TriggerNewFile();
                break;
            case PaneMenuCmd::NewFolder:
                m_activePane = paneIdx;
                TriggerMkdir();
                break;
            case PaneMenuCmd::Refresh:
                ReloadPane(backend, paneIdx);
                break;
            case PaneMenuCmd::CopyText:
                ui.SetClipboardText(pendingText.as_ref());
                if (cbs.onStatus) cbs.onStatus("Copied to clipboard", false);
                break;
            case PaneMenuCmd::None:
            default:
                break;
        }

        if (auto sb = StatusBar(ui, StatusBarOptions{
            .showResizeGrip = false,
            .size = UiSize::Sm,
        })) {
            char selBuf[160]{};
            char szBuf[40]{};
            StringRef selText = pane.path.as_ref();
            if (IsParentRowSelected(paneIdx)) {
                selText = "..  <Parent directory>";
            } else if (const DeckDirEntry* selEntry = SelectedEntry(paneIdx)) {
                selText = selEntry->is_dir
                    ? format_buf(selBuf, "{}  <DIR>", selEntry->name.as_ref())
                    : format_buf(selBuf, "{}  ({})", selEntry->name.as_ref(),
                                 FormatBytesShort(selEntry->size, szBuf, sizeof(szBuf)));
            }
            sb.Segment(StatusItemOptions{
                .text = selText,
                .dotColor = isActive ? ui.GetTheme().palette.accent : Color::Transparent(),
                .priority = 2,
            });
            sb.Spacer();
            char sumBuf[96]{};
            char totBuf[40]{};
            sb.Segment(StatusItemOptions{
                .text = format_buf(sumBuf, "{} dirs, {} files ({})",
                                   pane.dirCount, pane.fileCount,
                                   FormatBytesShort(pane.totalFileBytes, totBuf, sizeof(totBuf))),
                .priority = 1,
            });
        }
    };

    auto renderQuickViewPane = [&]() {
        auto qcol = Column(ui, ColumnOptions{
            .gap = 0.0f,
            .padding = Padding::All(0.0f),
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
        });
        if (auto tb = Toolbar(ui, ToolbarOptions{
            .style = ToolbarStyle::Header,
            .overflow = ToolbarOverflow::AutoCompact,
            .padding = Padding::Symmetric(8.0f, 4.0f),
            .size = UiSize::Sm,
        })) {
            Tag(ui, "QUICK VIEW", TagOptions{.size = UiSize::Sm, .variant = UiVariant::Info});
            Text(ui, m_quickViewPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
            tb.Spacer();
            if (tb.Action(ToolButtonOptions{.icon = Icon::Close(), .square = true, .tooltip = "Close Quick View (Ctrl+Q)"}).clicked) {
                SetQuickView(backend, false);
            }
        }
        TextAreaOptions qopts{};
        qopts.readOnly = true;
        qopts.showLineNumbers = true;
        qopts.wordWrap = false;
        qopts.syntax = SyntaxForVfsPath(m_quickViewPath.as_ref());
        qopts.height = SizeMode::Stretch;
        qopts.border = Border{.width = 0.0f, .radius = 0.0f};
        TextArea(ui, StringRef(m_quickViewText.as_ref()), qopts);
    };

    {
        auto split = SplitView(ui, m_commanderSplit, SplitViewOptions{
            .orientation = Orientation::Horizontal,
            .defaultRatio = 0.5f,
            .sashSize = 5.0f,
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

    Separator(ui);

    // Far-style full-width flush bottom function key bar (F3..F9).
    {
        auto kb = Row(ui, RowOptions{
            .gap = 6.0f,
            .padding = Padding::Symmetric(6.0f, 5.0f),
            .align = Alignment::Center,
            .width = SizeMode::Stretch,
            .height = AxisSize::Fit(),
        });
        const DeckDirEntry* sel = SelectedEntry(m_activePane);
        const bool hasSel = (sel != nullptr);
        const bool hasFileSel = (sel != nullptr && !sel->is_dir);
        const bool canRunSel = hasFileSel &&
            (is_m_script_path(sel->name.as_ref()) || is_app_path(sel->name.as_ref()) || is_drv_path(sel->name.as_ref()));

        if (Button(ui, ButtonOptions{.text = "View", .badge = "F3", .focusable = false, .tooltip = "Open file in Viewer / Inspector (F3)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerView(backend, cbs);
        }
        if (Button(ui, ButtonOptions{.text = "Edit", .badge = "F4", .focusable = false, .tooltip = "Open file in Modal Editor (F4)", .disabled = !hasFileSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerEdit(backend, cbs);
        }
        if (Button(ui, ButtonOptions{.text = "Quick", .badge = "^Q", .active = m_quickView, .focusable = false, .tooltip = "Toggle Quick View in opposite pane (Ctrl+Q)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            SetQuickView(backend, !m_quickView);
        }
        if (Button(ui, ButtonOptions{.text = "Copy", .badge = "F5", .focusable = false, .tooltip = "Copy to target path (F5)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerCopy(cbs);
        }
        if (Button(ui, ButtonOptions{.text = "RenMov", .badge = "F6", .focusable = false, .tooltip = "Rename or move item (F6)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerRenMov(cbs);
        }
        if (Button(ui, ButtonOptions{.text = "Mkdir", .badge = "F7", .focusable = false, .tooltip = "Create directory (F7)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerMkdir();
        }
        if (Button(ui, ButtonOptions{.text = "Delete", .badge = "F8", .focusable = false, .tooltip = "Delete selected item (F8)", .disabled = !hasSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            TriggerDelete(cbs);
        }
        if (Button(ui, ButtonOptions{.text = "Run", .badge = "F9", .focusable = false, .tooltip = "Run selected script / app / driver (F9)", .disabled = !canRunSel, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = UiVariant::Info}).clicked) {
            TriggerRunSelected(backend, cbs);
        }
        if (Button(ui, ButtonOptions{.text = "New", .badge = "+F4", .focusable = false, .tooltip = "Create & edit new text/script file (Shift+F4)", .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
            TriggerNewFile();
        }
        if (Button(ui, ButtonOptions{.text = "Pin", .icon = Icon::Flash(), .focusable = false, .tooltip = "Pin selected item to Shortcuts", .disabled = !hasSel, .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            PinSelection(cbs);
        }
    }
}

void CommanderPage::RenderEditorModal(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOnTop,
    const CommanderPageCallbacks& cbs
) {
    m_editorModal.Render(ui, backend, externalModalOnTop, FileEditorModalCallbacks{
        .onStatus = [&](StringRef s, bool err) {
            if (cbs.onStatus) cbs.onStatus(s, err);
        },
        .onFileSaved = [&](StringRef savedDir, StringRef savedName) {
            for (usize p = 0u; p < 2u; ++p) {
                if (m_panes[p].path.as_ref() == savedDir) {
                    ReloadPane(backend, p, savedName);
                }
            }
        },
        .onRunScript = cbs.onRunScript
            ? Function<void(StringRef)>([&](StringRef p) { cbs.onRunScript(p); })
            : Function<void(StringRef)>{},
        .onOpenInIde = cbs.onOpenInIde
            ? Function<void(StringRef, usize, usize)>([&](StringRef p, usize l, usize c) { cbs.onOpenInIde(p, l, c); })
            : Function<void(StringRef, usize, usize)>{},
    });
}

void CommanderPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOpen,
    const CommanderPageCallbacks& cbs
) {
    HandleShortcuts(ui, backend, externalModalOpen, cbs);
    RenderPanels(ui, backend, cbs);

    const usize oppPane = 1u - m_activePane;
    m_opsModals.Render(
        ui,
        backend,
        m_panes[m_activePane].path.as_ref(),
        m_panes[oppPane].path.as_ref(),
        m_panes[0].path.as_ref(),
        m_panes[1].path.as_ref(),
        CommanderOpsCallbacks{
            .onStatus = [&](StringRef s, bool err) {
                if (cbs.onStatus) cbs.onStatus(s, err);
            },
            .onReloadPanes = [&](StringRef selLeft, StringRef selRight) {
                ReloadPane(backend, 0u, selLeft);
                ReloadPane(backend, 1u, selRight);
            },
            .onCreateAndEditFile = [&](StringRef vfsPath) {
                keel::discard(OpenEditor(backend, vfsPath, true, cbs.onStatus));
            },
        }
    );
}

} // namespace cmdeck::shell
