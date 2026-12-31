#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

class SettingsPage {
public:
    void OnSnapshotRefreshed(const DeckSystemSnapshot& snap);
    void SyncFromWindow(const guikit::MainWindow* win);
    void ApplyConfigLine(keel::StringRef line, guikit::MainWindow* win);
    void AppendConfig(keel::String& outCfg) const;
    void ApplyToWindow(guikit::MainWindow* win) const;

    [[nodiscard]] bool IsModalOpen() const noexcept { return m_rollbackModalOpen; }
    [[nodiscard]] keel::i32 ThemePresetIndex() const noexcept { return m_themePresetIdx; }
    [[nodiscard]] keel::i32 UiScaleIndex() const noexcept { return m_uiScaleIdx; }

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        const DeckSystemSnapshot& snap,
        guikit::MainWindow* win,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus,
        keel::FunctionRef<void(guikit::MainWindow*)> onSaveUiConfig,
        keel::FunctionRef<void()> onForceSnapshot
    );

private:
    keel::String m_ipInput{};
    bool m_ipInputSeeded = false;
    keel::i32 m_themePresetIdx = 0;
    keel::i32 m_uiScaleIdx = 2;
    bool m_rollbackModalOpen = false;
};

} // namespace cmdeck::shell
