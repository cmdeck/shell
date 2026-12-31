#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "guikit/surfaces/dock_area.hpp"
#include "guikit/views/console.hpp"
#include "guikit/views/table.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/function_ref.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct SavedTermSessionSpec {
    keel::u32 ordinal = 1u;
    bool wordWrap = true;
    keel::u8 filterMode = 0u;
    keel::String cwd{"/data"};
    keel::FixedString<48> customTitle{};
};

struct TerminalPageCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void()> onSaveUiConfig{};
    keel::Function<void(DeckSection)> onSelectSection{};
    keel::Function<void(keel::StringRef vfsPath, keel::usize line1, keel::usize col1)> onOpenFileLocation{};
    keel::Function<void()> onForceSnapshot{};
};

class TerminalPage {
public:
    explicit TerminalPage(IDeckSystemBackend& backend);

    void LoadHistoryIfNeeded(bool dataMounted);
    void SaveReplHistory(bool dataMounted);
    void ApplyConfigLine(keel::StringRef line, keel::Array<SavedTermSessionSpec>& outSavedSessions);
    void FinalizeLoadedConfig(keel::ArrayRef<SavedTermSessionSpec> savedSessions, bool uiConfigLoaded);
    void AppendConfig(keel::String& outCfg);
    void SetUiConfigLoaded(bool loaded) noexcept { m_uiConfigLoaded = loaded; }
    void SetSaveUiConfigHook(keel::Function<void()> hook) { m_saveUiCfgHook = keel::move(hook); }

    keel::u64 CreateSession(keel::StringRef initialCwd = "/data");
    void CloseSession(keel::usize idx);
    void SetActiveSession(keel::usize idx);
    [[nodiscard]] keel::usize SessionCount() const noexcept { return m_termSessions.size(); }
    [[nodiscard]] keel::usize ActiveSession() const noexcept { return ActiveSessionIndex(); }
    [[nodiscard]] keel::u32 SessionOrdinal(keel::usize idx) const noexcept;
    [[nodiscard]] keel::StringRef SessionCwd(keel::usize idx) const noexcept;
    [[nodiscard]] keel::StringRef SessionTitle(keel::usize idx) const noexcept;
    [[nodiscard]] keel::StringRef SessionCustomTitle(keel::usize idx) const noexcept;
    void SetSessionTitle(keel::usize idx, keel::StringRef customTitle);
    [[nodiscard]] keel::ArrayRef<keel::String> ReplHistory() const noexcept { return m_replHistory.as_ref(); }
    [[nodiscard]] guikit::DockLayout& DockLayout() noexcept { return m_terminalDock; }

    void SubmitLine(keel::StringRef line);
    void AppendInfo(keel::StringRef text);
    [[nodiscard]] bool RunScriptInActiveSession(
        keel::StringRef vfsPath,
        keel::String& outMsg,
        const TerminalPageCallbacks& cbs
    );

    void PollAsyncSessions(
        guikit::Context& ui,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );

    [[nodiscard]] bool IsAnyModalOpen() const noexcept {
        return m_renameTermModalOpen || m_wsInspectModalOpen;
    }

    void Render(
        guikit::Context& ui,
        const DeckSystemSnapshot& snap,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );

private:
    struct TerminalSession {
        keel::u64 backendId = 0u;
        keel::u32 ordinal = 1u;
        keel::FixedString<32> panelId{};
        keel::FixedString<48> title{};
        keel::FixedString<48> customTitle{};
        keel::FixedString<192> cwd{"/data"};
        keel::String cwdInput{"/data"};
        keel::Array<keel::FixedString<192>> cwdHistory{};
        bool isEditingCwd = false;
        keel::u8 filterMode = 0u;
        bool wordWrap = true;
        keel::FixedString<64> runningScriptName{};
        guikit::ConsoleBuffer consoleBuf{};
    };

    void EnsureDefaultLayout(const keel::Function<void()>& onSaveCfg = {});
    [[nodiscard]] keel::u32 AllocateOrdinal() const noexcept;
    keel::u64 CreateSessionInternal(
        keel::StringRef initialCwd,
        keel::u32 requestedOrdinal,
        bool wordWrap,
        keel::u8 filterMode,
        keel::StringRef customTitle,
        bool persistCfg
    );
    [[nodiscard]] keel::usize ActiveSessionIndex() const noexcept;
    void RecordCwdHistory(TerminalSession& sess, keel::StringRef path);
    void SyncSessionCwd(TerminalSession& sess, const keel::Function<void()>& onSaveCfg = {});
    void PushReplHistory(keel::StringRef cmd, bool dataMounted);
    void ClearReplHistory(bool dataMounted);
    void RefreshWorkspaceVars(keel::u64 sessionId, bool force = false);
    void RebuildWorkspaceVarsView();

    void RenderWorkspacePane(
        guikit::Context& ui,
        keel::usize activeSessIdx,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );
    void RenderSessionPane(
        guikit::Context& ui,
        keel::usize sessIdx,
        const DeckSystemSnapshot& snap,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );

    void SubmitSessionLineSync(
        keel::usize sessIdx,
        keel::StringRef code,
        bool echoCommand,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );
    void SubmitSessionLine(
        keel::usize sessIdx,
        keel::StringRef code,
        bool echoCommand,
        bool dataMounted,
        const TerminalPageCallbacks& cbs
    );

    IDeckSystemBackend& m_backend;
    bool m_uiConfigLoaded = false;
    guikit::DockLayout m_terminalDock{};
    bool m_terminalDockSeeded = false;
    bool m_primaryBackendSessionUsed = false;
    keel::u64 m_lastSavedTermDockRev = 0u;
    keel::u32 m_lastSavedActiveTermOrdinal = 0u;
    keel::String m_loadedTermDockLayout{};
    keel::u32 m_loadedActiveTermOrdinal = 0u;
    keel::Array<keel::UniquePtr<TerminalSession>> m_termSessions{};
    keel::usize m_activeTermSessIdx = 0u;
    keel::Array<keel::String> m_replHistory{};
    bool m_replHistoryLoaded = false;
    bool m_renameTermModalOpen = false;
    keel::u32 m_renameTermOrdinal = 0u;
    keel::String m_renameTermInput{};

    keel::String m_wsFilterInput{};
    keel::Array<DeckWorkspaceVar> m_wsRawVars{};
    keel::Array<DeckWorkspaceVar> m_wsVars{};
    keel::u64 m_wsSyncedSessionId = 0u;
    bool m_wsDirty = true;
    guikit::TableViewState m_wsTableState{};
    bool m_wsShowValue = true;
    bool m_wsShowType = true;
    bool m_wsShowSize = false;
    bool m_wsShowBytes = false;
    WorkspaceSortKey m_wsSortKey = WorkspaceSortKey::Name;
    bool m_wsSortAsc = true;
    keel::u32 m_wsTableResetRev = 0u;
    bool m_wsInspectModalOpen = false;
    DeckWorkspaceVar m_wsInspectVar{};

    keel::Function<void()> m_saveUiCfgHook{};
    bool m_dataMountedCached = false;
};

} // namespace cmdeck::shell
