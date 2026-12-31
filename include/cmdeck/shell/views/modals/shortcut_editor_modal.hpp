#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function_ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

class ShortcutEditorModal {
public:
    void Open(keel::i32 editIndex, const DeckShortcut& seed);
    void Close() noexcept { m_open = false; }
    [[nodiscard]] bool IsOpen() const noexcept { return m_open; }

    void Render(
        guikit::Context& ui,
        keel::FunctionRef<void(keel::i32 editIndex, const DeckShortcut& saved)> onSave
    );

private:
    bool m_open = false;
    keel::i32 m_editIdx = -1;
    keel::i32 m_kindIdx = 0;
    keel::String m_titleInput{};
    keel::String m_targetInput{};
    keel::String m_argsInput{};
    keel::String m_cwdInput{};
};

} // namespace cmdeck::shell
