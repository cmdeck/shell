#include "cmdeck/shell/views/pages/inspector_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "keel/string.h"

namespace cmdeck::shell {
using namespace keel;

InspectorPage::InspectorPage(IDeckSystemBackend& backend)
    : m_backend(backend)
    , m_workbench(cmdeck::inspector::InspectorWorkbenchConfig{
          .asyncFileWorker = true,
          .persistRecentFiles = false,
      }) {}

void InspectorPage::EnsureMountedPaths(bool dataMounted) {
    if (!dataMounted || m_pathsConfigured) {
        return;
    }
    m_pathsConfigured = true;
    const String dataRoot = m_backend.resolveIdeHostPath("/data");
    if (!dataRoot.empty()) {
        m_workbench.SetDefaultOpenDirectory(dataRoot.as_ref());
    }
    const String recentStore = m_backend.resolveIdeHostPath("/data/etc/inspector_recent.txt");
    if (!recentStore.empty()) {
        m_workbench.SetRecentFilesStorePath(recentStore.as_ref());
    }
}

void InspectorPage::OpenFile(bool dataMounted, StringRef vfsPath, bool splitCompare) {
    if (vfsPath.empty()) {
        return;
    }
    EnsureMountedPaths(dataMounted);
    const String normVfs = NormalizeVfsInput("/data", vfsPath);
    const String hostPath = m_backend.resolveIdeHostPath(normVfs.as_ref());
    const StringRef target = hostPath.empty() ? normVfs.as_ref() : hostPath.as_ref();
    if (splitCompare) {
        m_workbench.OpenCompareFile(target);
    } else {
        m_workbench.OpenFile(target);
    }
}

void InspectorPage::Render(guikit::Context& ui, bool dataMounted) {
    EnsureMountedPaths(dataMounted);
    m_workbench.Render(ui);
}

} // namespace cmdeck::shell
