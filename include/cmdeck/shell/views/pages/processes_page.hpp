#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "guikit/views/table.hpp"
#include "keel/core.h"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

class ProcessesPage {
public:
    void SetTab(keel::i32 tabIdx) noexcept { m_processesTab = tabIdx; }
    void SetSelectedPid(IDeckSystemBackend& backend, keel::u64 pid);
    void RefreshSelectedProcessOutput(IDeckSystemBackend& backend);
    void PollIfActive(IDeckSystemBackend& backend, const DeckSystemSnapshot& snap, keel::u64 nowMs);
    void OnSnapshotRefreshed(IDeckSystemBackend& backend, const DeckSystemSnapshot& snap);

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        const DeckSystemSnapshot& snap,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus,
        keel::FunctionRef<void()> onForceSnapshot
    );

private:
    keel::i32 m_processesTab = 0;
    keel::f32 m_processesSplit = 0.58f;
    guikit::TableViewState m_procTableState{};
    guikit::TableViewState m_threadTableState{};
    keel::u64 m_selectedPid = 0u;
    keel::String m_selectedProcOut{};
    keel::u64 m_lastProcOutPollMs = 0u;
};

} // namespace cmdeck::shell
