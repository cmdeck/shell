#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/ref.h"

namespace cmdeck::shell {

struct NavRailCallbacks {
    keel::Function<void(DeckSection)> onSelectSection{};
    keel::Function<void(keel::u64)> onOpenUiApp{};
    keel::Function<void()> onOpenPowerModal{};
};

class NavRail {
public:
    void Render(
        guikit::Context& ui,
        DeckSection activeSection,
        bool showIdeSection,
        keel::u64 activeUiAppId,
        keel::ArrayRef<DeckRunningUiAppInfo> runningApps,
        keel::usize activeProcCount,
        const NavRailCallbacks& cbs
    );
};

} // namespace cmdeck::shell
