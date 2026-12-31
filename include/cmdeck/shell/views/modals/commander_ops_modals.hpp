#pragma once

#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct CommanderOpsCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void(keel::StringRef selectLeft, keel::StringRef selectRight)> onReloadPanes{};
    keel::Function<void(keel::StringRef vfsPath)> onCreateAndEditFile{};
};

class CommanderOpsModals {
public:
    void OpenCopy(keel::StringRef srcName, keel::StringRef srcPath, bool isDir, keel::StringRef dstDefault);
    void OpenRenMov(keel::StringRef srcName, keel::StringRef oldPath, bool isDir, keel::StringRef dstDefault);
    void OpenMkdir();
    void OpenNewFile(keel::StringRef defaultName = "script.m");
    void OpenDelete(keel::StringRef targetName, keel::StringRef targetPath, bool isDir);

    [[nodiscard]] bool IsAnyOpen() const noexcept {
        return m_copyOpen || m_renameOpen || m_mkdirOpen || m_newFileOpen || m_deleteOpen;
    }

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        keel::StringRef activePanePath,
        keel::StringRef oppositePanePath,
        keel::StringRef leftPanePath,
        keel::StringRef rightPanePath,
        const CommanderOpsCallbacks& cbs
    );

private:
    bool m_copyOpen = false;
    keel::String m_copySrcPath{};
    keel::String m_copySrcName{};
    bool m_copyIsDir = false;
    keel::String m_copyDstInput{};

    bool m_mkdirOpen = false;
    keel::String m_mkdirNameInput{};

    bool m_newFileOpen = false;
    keel::String m_newFileNameInput{};

    bool m_renameOpen = false;
    keel::String m_renameOldPath{};
    keel::String m_renameSrcName{};
    bool m_renameIsDir = false;
    keel::String m_renameNewInput{};

    bool m_deleteOpen = false;
    keel::String m_deleteTargetPath{};
    keel::String m_deleteTargetName{};
    bool m_deleteIsDir = false;
};

} // namespace cmdeck::shell
