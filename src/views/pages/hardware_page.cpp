#include "cmdeck/shell/views/pages/hardware_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/actions/tab_bar.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/spacer.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/format.h"

namespace cmdeck::shell {
using namespace keel;

void HardwarePage::SetTab(IDeckSystemBackend& backend, i32 tabIdx) {
    m_hardwareTab = tabIdx;
    if (tabIdx == 4) RefreshDmesg(backend);
}

void HardwarePage::RefreshDmesg(IDeckSystemBackend& backend) {
    backend.readKernelLog(m_dmesgText);
}

void HardwarePage::EnsureDmesgIfVisible(IDeckSystemBackend& backend) {
    if (m_hardwareTab == 4 && m_dmesgText.empty()) {
        RefreshDmesg(backend);
    }
}

void HardwarePage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    const DeckSystemSnapshot& snap,
    FunctionRef<void(StringRef msg, bool isError)> onStatus,
    FunctionRef<void()> onForceSnapshot
) {
    using namespace guikit;
    char buf[128]{};
    Heading(ui, HeadingOptions{.label = "Hardware", .level = HeadingLevel::H2});

    {
        auto row = Row(ui, RowOptions{.gap = 10.0f, .height = AxisSize::Fit()});
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "CPU & Thermal", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            char tBuf[40]{};
            Text(ui, (snap.cpu_temp_c >= 0) ? format_buf(buf, "{} C · {} CPUs", snap.cpu_temp_c, snap.online_cpus)
                                            : format_buf(buf, "{} CPUs", snap.online_cpus),
                 TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "Uptime: {}", FormatUptimeShort(snap.uptime_ms, tBuf, sizeof(tBuf))),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Display & GPU", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, snap.gpu_name.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "{} x {} ({})", snap.fb_width, snap.fb_height, snap.arch.as_ref()),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Network", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, snap.ip_addr.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, format_buf(buf, "{} · {}", snap.nic_name.as_ref(), snap.net_up ? "UP" : "DOWN"),
                 TextOptions{.role = TextRole::CodeSmall, .variant = snap.net_up ? UiVariant::Success : UiVariant::Warning});
        }
        {
            auto c = Card(ui, CardOptions{.gap = 4.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Raised});
            Text(ui, "Audio & Power", TextOptions{.role = TextRole::LabelMedium, .variant = UiVariant::Muted});
            Text(ui, snap.audio_name.as_ref(), TextOptions{.role = TextRole::TitleSmall});
            Text(ui, (snap.battery_pct >= 0)
                         ? format_buf(buf, "BAT {}% · {}", snap.battery_pct, snap.ac_online ? "AC" : "DC")
                         : StringRef(snap.ac_online ? "AC Power" : "Battery"),
                 TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
        }
    }

    if (auto bar = TabBar(ui, m_hardwareTab, TabBarOptions{.style = TabBarStyle::Underline})) {
        if (auto tab = bar.Tab("Storage & Write-Protection")) {
            static constexpr TableColumn kCols[5] = {
                TableColumn{.title = "Device", .flex = 2.0f, .minWidth = 140.0f},
                TableColumn{.title = "Capacity", .width = 110.0f, .minWidth = 90.0f, .align = Alignment::End},
                TableColumn{.title = "Type", .width = 120.0f, .minWidth = 96.0f, .align = Alignment::Center},
                TableColumn{.title = "Protection", .width = 150.0f, .minWidth = 120.0f, .align = Alignment::Center},
                TableColumn{.title = "Mounts", .flex = 1.2f, .minWidth = 100.0f},
            };
            auto tbl = Table(ui, m_diskTableState, ArrayRef<TableColumn>(kCols, 5u), TableOptions{
                .totalRows = snap.disks.size(),
                .emptyText = "No block devices registered.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& d = snap.disks[r.Index()];
                char capBuf[40]{};
                FixedString<48> mnts{};
                if (d.mounted_boot) mnts.append("/boot ");
                if (d.mounted_data) mnts.append("/data");
                tbl.TextCell(d.name.as_ref());
                tbl.TextCell(FormatBytesShort(d.block_count * as<u64>(d.block_size), capBuf, sizeof(capBuf)));
                tbl.TextCell(d.removable ? "REMOVABLE" : "FIXED SSD");
                tbl.TextCell(d.write_protected ? "WRITE-PROTECTED" : "READ-WRITE");
                tbl.TextCell(mnts.empty() ? StringRef("-") : mnts.as_ref());
            }
        }
        if (auto tab = bar.Tab("Drivers (*.drv)")) {
            static constexpr TableColumn kCols[4] = {
                TableColumn{.title = "Name", .flex = 1.5f, .minWidth = 120.0f},
                TableColumn{.title = "Path", .flex = 2.5f, .minWidth = 180.0f},
                TableColumn{.title = "Pages", .width = 90.0f, .minWidth = 72.0f, .align = Alignment::End},
                TableColumn{.title = "Refs", .width = 80.0f, .minWidth = 64.0f, .align = Alignment::End},
            };
            auto tbl = Table(ui, m_drvTableState, ArrayRef<TableColumn>(kCols, 4u), TableOptions{
                .totalRows = snap.drivers.size(),
                .emptyText = "No signed .drv modules loaded.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& m = snap.drivers[r.Index()];
                char bP[24]{}, bR[24]{};
                tbl.TextCell(m.name.as_ref());
                tbl.TextCell(m.path.as_ref());
                tbl.TextCell(format_buf(bP, "{}", m.mapped_pages));
                tbl.TextCell(format_buf(bR, "{}", m.ref_count));
            }
        }
        if (auto tab = bar.Tab("USB Bus (xHCI)")) {
            auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            {
                auto rHdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                Text(ui, format_buf(buf, "Devices: {} · xHCI IRQs: {}", snap.usb_devices.size(), snap.usb_irqs),
                     TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
                Spacer(ui);
                if (Button(ui, ButtonOptions{.text = "Rescan USB", .icon = Icon::Refresh(), .size = UiSize::Sm}).clicked) {
                    String msg;
                    const bool ok = backend.rescanUsbHotplug(msg);
                    if (onStatus) onStatus(msg.as_ref(), !ok);
                    if (onForceSnapshot) onForceSnapshot();
                }
            }
            static constexpr TableColumn kCols[5] = {
                TableColumn{.title = "Slot/Port", .width = 96.0f, .minWidth = 80.0f, .align = Alignment::Center},
                TableColumn{.title = "VID:PID", .width = 104.0f, .minWidth = 88.0f, .align = Alignment::Center},
                TableColumn{.title = "Speed", .width = 86.0f, .minWidth = 68.0f, .align = Alignment::Center},
                TableColumn{.title = "Vendor", .flex = 1.3f, .minWidth = 100.0f},
                TableColumn{.title = "Product", .flex = 2.0f, .minWidth = 140.0f},
            };
            auto tbl = Table(ui, m_usbTableState, ArrayRef<TableColumn>(kCols, 5u), TableOptions{
                .totalRows = snap.usb_devices.size(),
                .emptyText = "No USB devices enumerated.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& u = snap.usb_devices[r.Index()];
                char bSp[32]{}, bId[24]{};
                const StringRef spd = (u.speed >= 4u) ? "SS" : (u.speed == 3u) ? "HS" : (u.speed == 2u) ? "LS" : "FS";
                tbl.TextCell(format_buf(bSp, "s{}/p{}", u.slot_id, u.root_port));
                tbl.TextCell(format_buf(bId, "{:04x}:{:04x}", u.vendor_id, u.product_id));
                tbl.TextCell(spd);
                tbl.TextCell(u.manufacturer.as_ref());
                tbl.TextCell(u.product.as_ref());
            }
        }
        if (auto tab = bar.Tab("PCIe Bus")) {
            static constexpr TableColumn kCols[4] = {
                TableColumn{.title = "BDF", .width = 96.0f, .minWidth = 80.0f, .align = Alignment::Center},
                TableColumn{.title = "VID:PID", .width = 108.0f, .minWidth = 92.0f, .align = Alignment::Center},
                TableColumn{.title = "Class", .width = 92.0f, .minWidth = 76.0f, .align = Alignment::Center},
                TableColumn{.title = "Description", .flex = 2.2f, .minWidth = 160.0f},
            };
            auto tbl = Table(ui, m_pcieTableState, ArrayRef<TableColumn>(kCols, 4u), TableOptions{
                .totalRows = snap.pcie_devices.size(),
                .emptyText = "No PCIe devices discovered.",
                .size = UiSize::Sm,
                .height = SizeMode::Stretch,
            });
            while (auto r = tbl.NextRow()) {
                const auto& d = snap.pcie_devices[r.Index()];
                char bBdf[24]{}, bId[24]{}, bCls[24]{};
                tbl.TextCell(format_buf(bBdf, "{:02x}:{:02x}.{:x}", d.bus, d.device, d.function));
                tbl.TextCell(format_buf(bId, "{:04x}:{:04x}", d.vendor_id, d.device_id));
                tbl.TextCell(format_buf(bCls, "{:02x}:{:02x}", d.class_code, d.subclass));
                tbl.TextCell(ClassifyPcieClass(d.class_code, d.subclass));
            }
        }
        if (auto tab = bar.Tab("Kernel Log (dmesg)")) {
            auto tabCol = Column(ui, ColumnOptions{.gap = 8.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
            {
                auto rHdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                Text(ui, "Live ring-buffer boot and driver diagnostics", TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
                Spacer(ui);
                if (Button(ui, ButtonOptions{.text = "Refresh Log", .icon = Icon::Refresh(), .size = UiSize::Sm}).clicked) {
                    RefreshDmesg(backend);
                }
            }
            TextArea(ui, StringRef(m_dmesgText.as_ref()), TextAreaOptions{.readOnly = true, .showLineNumbers = true, .wordWrap = true, .height = SizeMode::Stretch});
        }
    }
}

} // namespace cmdeck::shell
