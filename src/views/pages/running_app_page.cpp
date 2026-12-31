#include "cmdeck/shell/views/pages/running_app_page.hpp"

#include "guikit/actions/button.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/display/text.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/spacer.hpp"

namespace cmdeck::shell {
using namespace keel;

void RunningAppPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    u64 activeUiAppId,
    Array<DeckRunningUiAppInfo>& runningApps,
    FunctionRef<void()> onReturnToShell,
    FunctionRef<void()> onSyncRunningApps
) {
    using namespace guikit;
    DeckRunningUiAppInfo* activeInfo = nullptr;
    for (usize i = 0u; i < runningApps.size(); ++i) {
        if (runningApps[i].app_id == activeUiAppId) {
            activeInfo = &runningApps[i];
            break;
        }
    }
    if (!activeInfo) {
        if (onReturnToShell) onReturnToShell();
        return;
    }

    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Tag(ui, "APP", TagOptions{.variant = UiVariant::Info});
        Heading(ui, HeadingOptions{.label = activeInfo->title.as_ref(), .level = HeadingLevel::H3, .width = AxisSize::Fit()});
        Text(ui, activeInfo->source_path.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        Spacer(ui);
        if (Button(ui, ButtonOptions{.text = "Shell (Ctrl+Esc)", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
            if (onReturnToShell) onReturnToShell();
            return;
        }
        if (Button(ui, ButtonOptions{
            .text = activeInfo->fullscreen ? "Exit Fullscreen" : "Fullscreen (F11)",
            .icon = activeInfo->fullscreen ? Icon::Collapse() : Icon::Expand(),
            .size = UiSize::Sm,
            .style = ButtonStyle::Soft,
        }).clicked) {
            activeInfo->fullscreen = !activeInfo->fullscreen;
        }
        if (Button(ui, ButtonOptions{
            .text = "Close",
            .icon = Icon::Close(),
            .size = UiSize::Sm,
            .style = ButtonStyle::Soft,
            .variant = UiVariant::Danger,
        }).clicked) {
            const u64 cid = activeInfo->app_id;
            backend.closeRunningUiApp(cid);
            if (onSyncRunningApps) onSyncRunningApps();
            return;
        }
    }

    auto body = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    backend.renderRunningUiApp(activeInfo->app_id, ui);
}

} // namespace cmdeck::shell
