#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/function_ref.h"

namespace cmdeck::shell {

class RunningAppPage {
public:
    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        keel::u64 activeUiAppId,
        keel::Array<DeckRunningUiAppInfo>& runningApps,
        keel::FunctionRef<void()> onReturnToShell,
        keel::FunctionRef<void()> onSyncRunningApps
    );
};

} // namespace cmdeck::shell
