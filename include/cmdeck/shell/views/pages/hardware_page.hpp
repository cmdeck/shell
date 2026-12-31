#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "guikit/views/table.hpp"
#include "keel/core.h"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

class HardwarePage {
public:
    void SetTab(IDeckSystemBackend& backend, keel::i32 tabIdx);
    [[nodiscard]] keel::i32 Tab() const noexcept { return m_hardwareTab; }
    void RefreshDmesg(IDeckSystemBackend& backend);
    void EnsureDmesgIfVisible(IDeckSystemBackend& backend);

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        const DeckSystemSnapshot& snap,
        keel::FunctionRef<void(keel::StringRef msg, bool isError)> onStatus,
        keel::FunctionRef<void()> onForceSnapshot
    );

private:
    keel::i32 m_hardwareTab = 0;
    guikit::TableViewState m_diskTableState{};
    guikit::TableViewState m_drvTableState{};
    guikit::TableViewState m_usbTableState{};
    guikit::TableViewState m_pcieTableState{};
    keel::String m_dmesgText{};
};

} // namespace cmdeck::shell
