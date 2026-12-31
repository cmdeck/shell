#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

class PowerModal {
public:
    void SetOpen(bool open) noexcept { m_open = open; }
    [[nodiscard]] bool IsOpen() const noexcept { return m_open; }

    [[nodiscard]] DeckPowerAction PendingAction() const noexcept { return m_pendingAction; }
    void ClearPendingAction() noexcept { m_pendingAction = DeckPowerAction::None; }

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        guikit::MainWindow* win,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus
    );

private:
    bool m_open = false;
    DeckPowerAction m_pendingAction = DeckPowerAction::None;
};

} // namespace cmdeck::shell
