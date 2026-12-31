#pragma once

#include "cmdeck/inspector/inspector_workbench.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/ref.h"

namespace cmdeck::shell {

/// Multi-tab scientific Data, Signal, Image & DICOM Inspector Page inside `cmdeck/shell`,
/// supporting side-by-side Split Compare, Recent Files on `/data/etc/inspector_recent.txt`,
/// and 2D slice CSV export — completely independent of `numkit`.
class InspectorPage {
public:
    explicit InspectorPage(IDeckSystemBackend& backend);

    void EnsureMountedPaths(bool dataMounted);
    void OpenFile(bool dataMounted, keel::StringRef vfsPath, bool splitCompare = false);

    [[nodiscard]] keel::usize TabCount() const noexcept { return m_workbench.TabCount(); }
    [[nodiscard]] bool IsSplitCompare() const noexcept { return m_workbench.IsSplitCompare(); }
    [[nodiscard]] cmdeck::inspector::InspectorWorkbench& Workbench() noexcept { return m_workbench; }
    [[nodiscard]] const cmdeck::inspector::InspectorWorkbench& Workbench() const noexcept { return m_workbench; }

    void Render(guikit::Context& ui, bool dataMounted);

private:
    IDeckSystemBackend& m_backend;
    cmdeck::inspector::InspectorWorkbench m_workbench;
    bool m_pathsConfigured = false;
};

} // namespace cmdeck::shell
