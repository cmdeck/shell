#include "cmdeck/shell/views/modals/power_modal.hpp"

#include "guikit/actions/button.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/text.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/card.hpp"

namespace cmdeck::shell {
using namespace keel;

void PowerModal::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    guikit::MainWindow* win,
    FunctionRef<void(StringRef msg, bool isError)> onStatus
) {
    using namespace guikit;
    if (auto modal = Modal(ui, m_open)) {
        auto card = Card(ui, CardOptions{
            .gap = 12.0f,
            .padding = Padding::All(20.0f),
            .width = AxisSize::Fixed(480.0f),
            .height = SizeMode::Fit,
            .surface = SurfaceRole::Popup,
        });
        Heading(ui, HeadingOptions{.label = "Power & Boot", .level = HeadingLevel::H2});
        Text(ui, "Normal boot never modifies BIOS/NVRAM variables.",
             TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        if (Button(ui, ButtonOptions{
            .text = "Reboot into cmdeck (Arm BootNext)",
            .icon = Icon::Refresh(),
            .width = SizeMode::Stretch,
            .variant = UiVariant::Primary,
        }).clicked) {
            m_pendingAction = DeckPowerAction::RebootSelf;
            backend.requestPowerAction(DeckPowerAction::RebootSelf);
            if (onStatus) onStatus("Rebooting into cmdeck...", false);
            modal.Close();
        }
        if (Button(ui, ButtonOptions{
            .text = "Boot Host OS / Windows",
            .icon = Icon::ExternalLink(),
            .width = SizeMode::Stretch,
            .style = ButtonStyle::Soft,
        }).clicked) {
            m_pendingAction = DeckPowerAction::RebootHost;
            backend.requestPowerAction(DeckPowerAction::RebootHost);
            if (onStatus) onStatus("Rebooting into default host OS...", false);
            modal.Close();
        }
        if (Button(ui, ButtonOptions{
            .text = "Power Off",
            .icon = Icon::Stop(),
            .width = SizeMode::Stretch,
            .style = ButtonStyle::Soft,
            .variant = UiVariant::Danger,
        }).clicked) {
            m_pendingAction = DeckPowerAction::PowerOff;
            backend.requestPowerAction(DeckPowerAction::PowerOff);
            if (onStatus) onStatus("Powering off...", false);
            modal.Close();
        }
        if (backend.isHostPreview()) {
            if (Button(ui, ButtonOptions{
                .text = "Exit Desktop Preview",
                .width = SizeMode::Stretch,
                .style = ButtonStyle::Outline,
            }).clicked) {
                m_pendingAction = DeckPowerAction::ExitPreview;
                backend.requestPowerAction(DeckPowerAction::ExitPreview);
                if (win) win->Close();
                modal.Close();
            }
        }
        if (Button(ui, ButtonOptions{
            .text = "Cancel",
            .width = SizeMode::Stretch,
            .style = ButtonStyle::Ghost,
        }).clicked) {
            modal.Close();
        }
    }
}

} // namespace cmdeck::shell
