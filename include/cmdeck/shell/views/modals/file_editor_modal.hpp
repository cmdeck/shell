#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "guikit/fields/text_area.hpp"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct FileEditorModalCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void(keel::StringRef savedDir, keel::StringRef savedName)> onFileSaved{};
    keel::Function<void(keel::StringRef vfsPath)> onRunScript{};
    keel::Function<void(keel::StringRef vfsPath, keel::usize line1, keel::usize col1)> onOpenInIde{};
};

class FileEditorModal {
public:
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

    void NavigateTo(keel::usize line1, keel::usize col1);
    void Close() noexcept;

    [[nodiscard]] bool IsOpen() const noexcept { return m_open; }
    [[nodiscard]] bool IsDiscardPromptOpen() const noexcept { return m_discardModalOpen; }
    [[nodiscard]] bool IsFullscreen() const noexcept { return m_fullscreen; }
    void SetFullscreen(bool fs) noexcept { m_fullscreen = fs; }
    [[nodiscard]] CommanderMode Mode() const noexcept {
        if (!m_open) return CommanderMode::Panels;
        return m_isEditor ? CommanderMode::Editor : CommanderMode::Viewer;
    }
    [[nodiscard]] keel::StringRef Path() const noexcept { return m_path.as_ref(); }
    [[nodiscard]] bool IsDirty() const noexcept { return m_isEditor && m_dirty; }

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOnTop,
        const FileEditorModalCallbacks& cbs
    );

private:
    [[nodiscard]] bool Save(IDeckSystemBackend& backend, const FileEditorModalCallbacks& cbs);
    void RequestClose() noexcept;

    bool m_open = false;
    bool m_isEditor = false;
    bool m_fullscreen = false;
    keel::FixedString<192> m_path{};
    keel::String m_text{};
    bool m_isBinary = false;
    bool m_viewerWordWrap = false;
    bool m_dirty = false;
    bool m_discardModalOpen = false;
    guikit::TextAreaController m_viewerCtrl{};
    guikit::TextAreaController m_editorCtrl{};
};

} // namespace cmdeck::shell
