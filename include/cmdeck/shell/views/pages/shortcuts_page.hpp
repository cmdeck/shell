#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "cmdeck/shell/views/modals/shortcut_editor_modal.hpp"
#include "guikit/context.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/function_ref.h"
#include "keel/ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct ShortcutsPageCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void(DeckSection)> onSelectSection{};
    keel::Function<void(keel::StringRef folderPath)> onOpenFolderInCommander{};
    keel::Function<void(keel::StringRef filePath)> onOpenInInspector{};
    keel::Function<void(keel::StringRef scriptPath)> onRunScript{};
    keel::Function<void()> onForceSnapshot{};
};

class ShortcutsPage {
public:
    ShortcutsPage();

    void LoadIfNeeded(IDeckSystemBackend& backend, bool dataMounted);
    void Save(
        IDeckSystemBackend& backend,
        bool dataMounted,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus = {}
    );
    void PinShortcut(
        IDeckSystemBackend& backend,
        bool dataMounted,
        const DeckShortcut& sc,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus = {}
    );
    void LaunchAt(
        keel::usize idx,
        IDeckSystemBackend& backend,
        const ShortcutsPageCallbacks& cbs
    );
    void RecordExternalLaunch(keel::StringRef title, keel::StringRef output, bool isError);

    [[nodiscard]] bool IsModalOpen() const noexcept { return m_editorModal.IsOpen(); }
    [[nodiscard]] keel::ArrayRef<DeckShortcut> Items() const noexcept { return m_shortcuts.as_ref(); }

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool dataMounted,
        const ShortcutsPageCallbacks& cbs
    );

private:
    bool m_loaded = false;
    keel::Array<DeckShortcut> m_shortcuts{};
    ShortcutEditorModal m_editorModal{};
    keel::String m_lastLaunchTitle{};
    keel::String m_lastLaunchOutput{};
    bool m_lastLaunchError = false;
};

} // namespace cmdeck::shell
