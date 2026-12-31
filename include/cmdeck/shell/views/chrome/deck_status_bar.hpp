#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct DeckStatusBarCallbacks {
    keel::Function<void(DeckSection)> onSelectSection{};
    keel::Function<void(keel::i32)> onSelectHardwareTab{};
};

class DeckStatusBar {
public:
    void SetStatus(keel::StringRef msg, bool isError = false) noexcept;
    [[nodiscard]] keel::StringRef StatusText() const noexcept { return m_statusMsg.as_ref(); }
    [[nodiscard]] bool IsError() const noexcept { return m_statusIsError; }

    void Render(
        guikit::Context& ui,
        const DeckSystemSnapshot& snap,
        bool showIdeSection,
        const DeckStatusBarCallbacks& cbs
    );

private:
    keel::FixedString<160> m_statusMsg{"Ready"};
    bool m_statusIsError = false;
};

} // namespace cmdeck::shell
