#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "cmdeck/shell/views/modals/commander_ops_modals.hpp"
#include "cmdeck/shell/views/modals/file_editor_modal.hpp"
#include "guikit/context.hpp"
#include "guikit/views/table.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/function_ref.h"
#include "keel/static_array.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct CommanderPageCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void()> onSaveUiConfig{};
    keel::Function<void(const DeckShortcut& sc)> onPinShortcut{};
    keel::Function<void(keel::StringRef scriptPath)> onRunScript{};
    keel::Function<bool(keel::StringRef filePath)> isInspectableDataFile{};
    keel::Function<void(keel::StringRef filePath)> onInspectDataFile{};
    keel::Function<void(keel::StringRef filePath, keel::usize line1, keel::usize col1)> onOpenInIde{};
    keel::Function<void(keel::StringRef title, keel::StringRef output, bool isError)> onRecordLaunch{};
    keel::Function<void()> onForceSnapshot{};
};

class CommanderPage {
public:
    CommanderPage();

    void SetPanePath(IDeckSystemBackend& backend, keel::usize paneIdx, keel::StringRef path, keel::StringRef selectEntry = {});
    void ReloadPane(IDeckSystemBackend& backend, keel::usize paneIdx, keel::StringRef selectEntry = {});
    void ReloadDirtyPanes(IDeckSystemBackend& backend);
    void RebuildAllPaneViews(IDeckSystemBackend& backend);
    void SetQuickView(IDeckSystemBackend& backend, bool enabled);
    [[nodiscard]] keel::usize ActivePaneIndex() const noexcept { return m_activePane; }

    [[nodiscard]] bool OpenViewer(
        IDeckSystemBackend& backend,
        keel::StringRef vfsPath,
        const keel::Function<void(keel::StringRef msg, bool isError)>& onStatus = {}
    );
    [[nodiscard]] bool OpenEditor(
        IDeckSystemBackend& backend,
        keel::StringRef vfsPath,
        bool allowCreateNew = false,
        const keel::Function<void(keel::StringRef msg, bool isError)>& onStatus = {}
    );
    void NavigateEditorTo(keel::usize line1, keel::usize col1);
    void CloseSubView() noexcept;
    [[nodiscard]] CommanderMode ActiveMode() const noexcept { return m_editorModal.Mode(); }
    [[nodiscard]] bool IsAnyModalOpen() const noexcept {
        return m_opsModals.IsAnyOpen() || m_editorModal.IsOpen() || m_editorModal.IsDiscardPromptOpen();
    }

    void ApplyConfigLine(keel::StringRef line);
    void AppendConfig(keel::String& outCfg) const;

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOpen,
        const CommanderPageCallbacks& cbs
    );

    void RenderEditorModal(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOnTop,
        const CommanderPageCallbacks& cbs
    );

private:
    struct Pane {
        keel::FixedString<192> path{"/data"};
        keel::String pathInput{"/data"};
        keel::Array<keel::FixedString<192>> history{};
        keel::Array<DeckDirEntry> rawEntries{};
        keel::Array<DeckDirEntry> entries{};
        guikit::TableViewState tableState{};
        bool showDateModified = false;
        bool showType = true;
        bool showSize = true;
        bool showHiddenFiles = true;
        CommanderSortKey sortKey = CommanderSortKey::Name;
        bool sortAsc = true;
        keel::u32 tableResetRev = 0u;
        bool needsReload = true;
        bool isEditingAddress = false;
        keel::String errorMsg{};
        keel::usize dirCount = 0u;
        keel::usize fileCount = 0u;
        keel::u64 totalFileBytes = 0u;
    };

    void RecordPaneHistory(keel::usize paneIdx, keel::StringRef path);
    void RebuildPaneView(IDeckSystemBackend& backend, keel::usize paneIdx, keel::StringRef selectEntry = {});
    void NavigateUp(IDeckSystemBackend& backend, keel::usize paneIdx);
    void SwapPanes(IDeckSystemBackend& backend);
    [[nodiscard]] bool HasParentRow(keel::usize paneIdx) const noexcept;
    [[nodiscard]] bool IsParentRowSelected(keel::usize paneIdx) const noexcept;
    [[nodiscard]] const DeckDirEntry* SelectedEntry(keel::usize paneIdx) const noexcept;
    void UpdateQuickView(IDeckSystemBackend& backend);

    void ActivateRow(
        IDeckSystemBackend& backend,
        keel::usize paneIdx,
        keel::usize tableRowIdx,
        const CommanderPageCallbacks& cbs
    );
    void TriggerRunSelected(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs);
    void TriggerView(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs);
    void TriggerEdit(IDeckSystemBackend& backend, const CommanderPageCallbacks& cbs);
    void TriggerCopy(const CommanderPageCallbacks& cbs);
    void TriggerRenMov(const CommanderPageCallbacks& cbs);
    void TriggerMkdir();
    void TriggerNewFile();
    void TriggerDelete(const CommanderPageCallbacks& cbs);
    void PinSelection(const CommanderPageCallbacks& cbs);

    void HandleShortcuts(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOpen,
        const CommanderPageCallbacks& cbs
    );
    void RenderPanels(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        const CommanderPageCallbacks& cbs
    );

    keel::StaticArray<Pane, 2> m_panes{};
    keel::usize m_activePane = 0u;
    keel::f32 m_commanderSplit = 0.5f;
    bool m_quickView = false;
    keel::FixedString<192> m_quickViewPath{};
    keel::String m_quickViewText{};

    CommanderOpsModals m_opsModals{};
    FileEditorModal m_editorModal{};
};

} // namespace cmdeck::shell
