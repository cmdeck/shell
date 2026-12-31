#include "cmdeck/shell/views/modals/shortcut_editor_modal.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/fields/select.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/card.hpp"

namespace cmdeck::shell {
using namespace keel;

void ShortcutEditorModal::Open(i32 editIndex, const DeckShortcut& seed) {
    m_editIdx = editIndex;
    m_kindIdx = as<i32>(to_underlying(seed.kind));
    m_titleInput.assign(seed.title.as_ref());
    m_targetInput.assign(seed.target.as_ref());
    m_argsInput.assign(seed.args.as_ref());
    m_cwdInput.assign(seed.cwd.as_ref());
    m_open = true;
}

void ShortcutEditorModal::Render(
    guikit::Context& ui,
    FunctionRef<void(i32 editIndex, const DeckShortcut& saved)> onSave
) {
    using namespace guikit;
    if (auto modal = Modal(ui, m_open)) {
        auto card = Card(ui, CardOptions{
            .gap = 10.0f,
            .padding = Padding::All(18.0f),
            .width = AxisSize::Fixed(460.0f),
            .height = SizeMode::Fit,
            .surface = SurfaceRole::Popup,
        });
        Heading(ui, HeadingOptions{
            .label = (m_editIdx >= 0) ? "Edit Shortcut" : "Add Shortcut",
            .level = HeadingLevel::H3,
        });
        static constexpr StringRef kKindLabels[4] = {"App (*.app)", "Script (*.m)", "Driver (*.drv)", "Folder"};
        Select(ui, m_kindIdx, ArrayRef<StringRef>(kKindLabels, 4u), SelectOptions{.placeholder = "Type"});
        InputField(ui, m_titleInput, InputFieldOptions{.placeholder = "Title (e.g. Signal Demo)"});
        InputField(ui, m_targetInput, InputFieldOptions{.placeholder = "Path (e.g. /data/scripts/signals.m)"});
        InputField(ui, m_argsInput, InputFieldOptions{.placeholder = "Arguments (optional)"});
        InputField(ui, m_cwdInput, InputFieldOptions{.placeholder = "Working directory (optional)"});
        {
            auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) {
                modal.Close();
            }
            if (Button(ui, ButtonOptions{.text = "Save", .variant = UiVariant::Primary}).clicked) {
                if (!TrimWs(m_titleInput.as_ref()).empty() && !TrimWs(m_targetInput.as_ref()).empty()) {
                    DeckShortcut sc{};
                    sc.kind = from_underlying<DeckShortcutKind>(clamp<i32>(m_kindIdx, 0, 3));
                    sc.title.assign(TrimWs(m_titleInput.as_ref()));
                    sc.target.assign(TrimWs(m_targetInput.as_ref()));
                    sc.args.assign(TrimWs(m_argsInput.as_ref()));
                    sc.cwd.assign(TrimWs(m_cwdInput.as_ref()));
                    if (onSave) onSave(m_editIdx, sc);
                    modal.Close();
                }
            }
        }
    }
}

} // namespace cmdeck::shell
