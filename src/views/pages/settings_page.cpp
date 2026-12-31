#include "cmdeck/shell/views/pages/settings_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/separator.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/fields/select.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/scroll_area.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/style/palette.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/format.h"
#include "keel/number.h"

namespace cmdeck::shell {
using namespace keel;

void SettingsPage::OnSnapshotRefreshed(const DeckSystemSnapshot& snap) {
    if (!m_ipInputSeeded && !snap.ip_addr.empty() && snap.ip_addr.as_ref() != "0.0.0.0") {
        m_ipInput.assign(snap.ip_addr.as_ref());
        m_ipInput.append("/24");
        m_ipInputSeeded = true;
    }
}

void SettingsPage::SyncFromWindow(const guikit::MainWindow* win) {
    if (!win) return;
    for (usize i = 0u; i < guikit::kThemePresetCount; ++i) {
        if (from_underlying<guikit::ThemePreset>(i) == win->GetShellThemePreset()) {
            m_themePresetIdx = as<i32>(i);
            break;
        }
    }
    m_uiScaleIdx = as<i32>(win->GetShellScaleIndex());
}

void SettingsPage::ApplyConfigLine(StringRef line, guikit::MainWindow* win) {
    if (line.starts_with("preset=")) {
        const StringRef nm = TrimWs(line.substr(7u));
        for (usize i = 0u; i < guikit::kThemePresetCount; ++i) {
            if (guikit::kThemePresetNames[i] == nm) {
                m_themePresetIdx = as<i32>(i);
                if (win) win->SetShellThemePreset(from_underlying<guikit::ThemePreset>(i));
                break;
            }
        }
    } else if (line.starts_with("scale_idx=")) {
        auto sv = parse_u64(TrimWs(line.substr(10u)), 10);
        if (sv.is_ok() && sv.value() < guikit::MainWindow::kScaleLabels.size()) {
            m_uiScaleIdx = as<i32>(sv.value());
            if (win) win->SetShellScaleIndex(as<usize>(m_uiScaleIdx));
        }
    }
}

void SettingsPage::AppendConfig(String& outCfg) const {
    char buf[160]{};
    const usize pi = clamp<usize>(as<usize>(m_themePresetIdx), 0u, guikit::kThemePresetCount - 1u);
    outCfg.append(format_buf(buf, "preset={}\nscale_idx={}\n", guikit::kThemePresetNames[pi], m_uiScaleIdx));
}

void SettingsPage::ApplyToWindow(guikit::MainWindow* win) const {
    if (!win) return;
    const usize pi = clamp<usize>(as<usize>(m_themePresetIdx), 0u, guikit::kThemePresetCount - 1u);
    win->SetShellThemePreset(from_underlying<guikit::ThemePreset>(pi));
    win->SetShellScaleIndex(clamp<usize>(as<usize>(m_uiScaleIdx), 0u, guikit::MainWindow::kScaleLabels.size() - 1u));
}

void SettingsPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    const DeckSystemSnapshot& snap,
    guikit::MainWindow* win,
    FunctionRef<void(StringRef msg, bool isError)> onStatus,
    FunctionRef<void(guikit::MainWindow*)> onSaveUiConfig,
    FunctionRef<void()> onForceSnapshot
) {
    using namespace guikit;
    char buf[192]{};
    Heading(ui, HeadingOptions{.label = "Settings", .level = HeadingLevel::H2});

    auto sc = ScrollArea(ui, ScrollAreaOptions{.gap = 12.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "Network (IPv4)", .level = HeadingLevel::H4});
        {
            auto infoRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, snap.net_up ? "LINK UP" : "LINK DOWN", TagOptions{.variant = snap.net_up ? UiVariant::Success : UiVariant::Warning});
            Text(ui, format_buf(buf, "NIC: {}   MAC: {}   Endpoint: {}", snap.nic_name.as_ref(), snap.mac_addr.as_ref(), snap.net_endpoint.as_ref()),
                 TextOptions{.role = TextRole::CodeSmall});
        }
        {
            auto editRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            InputField(ui, m_ipInput, InputFieldOptions{.placeholder = "192.168.1.77/24 or dhcp", .width = AxisSize::Fixed(260.0f)});
            if (Button(ui, ButtonOptions{.text = "Apply IPv4", .variant = UiVariant::Primary}).clicked) {
                String msg;
                const bool ok = backend.applyNetworkIpv4(TrimWs(m_ipInput.as_ref()), msg);
                if (onStatus) onStatus(msg.as_ref(), !ok);
                if (onForceSnapshot) onForceSnapshot();
            }
            if (Button(ui, ButtonOptions{.text = "Use DHCP", .style = ButtonStyle::Soft}).clicked) {
                String msg;
                const bool ok = backend.applyNetworkIpv4("dhcp", msg);
                if (onStatus) onStatus(msg.as_ref(), !ok);
                if (onForceSnapshot) onForceSnapshot();
            }
        }
    }

    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "UEFI Boot & Atomic OTA", .level = HeadingLevel::H4});
        {
            auto bnRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, snap.bootnext_supported ? "EFI_RT READY" : "NO EFI_RT", TagOptions{.variant = snap.bootnext_supported ? UiVariant::Success : UiVariant::Warning});
            Text(ui, format_buf(buf, "BootCurrent: 0x{:04x} (valid={})   BootNext: 0x{:04x} (armed={})",
                                snap.boot_current, snap.has_boot_current ? "yes" : "no",
                                snap.boot_next, snap.has_boot_next ? "yes" : "no"),
                 TextOptions{.role = TextRole::CodeSmall});
        }
        {
            auto btnRow = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Arm BootNext (Self)", .variant = UiVariant::Primary}).clicked) {
                String msg;
                const bool ok = backend.armBootNext(msg);
                if (onStatus) onStatus(msg.as_ref(), !ok);
                if (onForceSnapshot) onForceSnapshot();
            }
            if (Button(ui, ButtonOptions{.text = "Clear BootNext", .style = ButtonStyle::Soft}).clicked) {
                String msg;
                const bool ok = backend.clearBootNext(msg);
                if (onStatus) onStatus(msg.as_ref(), !ok);
                if (onForceSnapshot) onForceSnapshot();
            }
        }
        Separator(ui);
        char s1[40]{}, s2[40]{};
        Text(ui, format_buf(buf, "/boot/EFI/BOOT/BOOTX64.EFI: {}   |   BOOTX64.EFI.BAK: {}",
                            snap.ota_efi_present ? FormatBytesShort(snap.ota_efi_bytes, s1, sizeof(s1)) : StringRef("missing"),
                            snap.ota_bak_present ? FormatBytesShort(snap.ota_bak_bytes, s2, sizeof(s2)) : StringRef("missing")),
             TextOptions{.role = TextRole::CodeSmall});
        if (Button(ui, ButtonOptions{.text = "Rollback to BOOTX64.EFI.BAK", .disabled = !snap.ota_bak_present, .style = ButtonStyle::Soft, .variant = UiVariant::Warning}).clicked) {
            m_rollbackModalOpen = true;
        }
    }

    {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(16.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
        Heading(ui, HeadingOptions{.label = "Appearance & Display", .level = HeadingLevel::H4});
        {
            auto row1 = Row(ui, RowOptions{.gap = 12.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Text(ui, "Theme Preset", TextOptions{.role = TextRole::LabelMedium});
            if (Select(ui, m_themePresetIdx, ArrayRef<StringRef>(kThemePresetNames.data(), kThemePresetNames.size()),
                       SelectOptions{.width = AxisSize::Fixed(240.0f)}).changed) {
                if (onSaveUiConfig) onSaveUiConfig(win);
                if (onStatus) onStatus("Theme updated", false);
            }
            Text(ui, "UI Scale", TextOptions{.role = TextRole::LabelMedium});
            if (Select(ui, m_uiScaleIdx, ArrayRef<StringRef>(MainWindow::kScaleLabels.data(), MainWindow::kScaleLabels.size()),
                       SelectOptions{.width = AxisSize::Fixed(120.0f)}).changed) {
                if (onSaveUiConfig) onSaveUiConfig(win);
                if (onStatus) onStatus("UI scale updated", false);
            }
        }
    }

    if (auto modal = Modal(ui, m_rollbackModalOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(420.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Confirm OTA Rollback", .level = HeadingLevel::H3});
        Text(ui, "Restore /boot/EFI/BOOT/BOOTX64.EFI.BAK over the active BOOTX64.EFI image (PE32+ verified).");
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if (Button(ui, ButtonOptions{.text = "Rollback", .variant = UiVariant::Warning}).clicked) {
            String msg;
            const bool ok = backend.rollbackOtaEfi(msg);
            if (onStatus) onStatus(msg.as_ref(), !ok);
            if (onForceSnapshot) onForceSnapshot();
            modal.Close();
        }
    }
}

} // namespace cmdeck::shell
