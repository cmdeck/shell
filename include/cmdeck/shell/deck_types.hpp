#pragma once

#include "cmdeck/abi/prelude.h"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/string.h"

namespace cmdeck::shell {

enum class DeckSection : keel::u8 {
    Shortcuts = 0u,
    Commander = 1u,
    Terminal = 2u,
    Processes = 3u,
    Hardware = 4u,
    Settings = 5u,
    RunningApp = 6u,
    Ide = 7u,
};

enum class CommanderMode : keel::u8 {
    Panels = 0u,
    Viewer = 1u,
    Editor = 2u,
};

enum class CommanderSortKey : keel::u8 {
    Name = 0u,
    DateModified = 1u,
    Type = 2u,
    Size = 3u,
};

enum class WorkspaceSortKey : keel::u8 {
    Name = 0u,
    Type = 1u,
    Size = 2u,
    Bytes = 3u,
};

struct DeckWorkspaceVar {
    keel::FixedString<96> name{};
    keel::FixedString<64> type_text{};
    keel::FixedString<48> dims_text{};
    keel::u64 elem_count = 0u;
    keel::u64 byte_size = 0u;
    bool is_plottable_1d = false;
    bool is_plottable_2d = false;
    keel::String preview{};
    keel::String full_value{};
};

struct DeckRunResult {
    keel::u64 pid = 0u;
    keel::i32 exit_code = -1;
    keel::String stdout_text{};
    keel::String stderr_text{};
};

enum class DeckShortcutKind : keel::u8 {
    App = 0u,
    Script = 1u,
    Driver = 2u,
    Folder = 3u,
};

enum class DeckPowerAction : keel::u8 {
    None = 0u,
    RebootSelf = 1u,
    RebootHost = 2u,
    PowerOff = 3u,
    ExitPreview = 4u,
};

struct DeckShortcut {
    DeckShortcutKind kind = DeckShortcutKind::App;
    keel::FixedString<64> title{};
    keel::FixedString<160> target{};
    keel::FixedString<128> args{};
    keel::FixedString<128> cwd{};
};

struct DeckDirEntry {
    keel::FixedString<128> name{};
    keel::u64 size = 0u;
    keel::i64 mtime_ns = 0;
    bool is_dir = false;
};

struct DeckDiskInfo {
    keel::FixedString<32> name{};
    keel::u64 block_count = 0u;
    keel::u32 block_size = 0u;
    bool removable = false;
    bool write_protected = true;
    bool mounted_data = false;
    bool mounted_boot = false;
};

struct DeckDriverInfo {
    keel::FixedString<48> name{};
    keel::FixedString<128> path{};
    keel::usize mapped_pages = 0u;
    keel::u32 ref_count = 0u;
};

struct DeckUsbInfo {
    keel::u8 bus_id = 0u;
    keel::u8 slot_id = 0u;
    keel::u8 root_port = 0u;
    keel::u8 speed = 0u;
    keel::u16 vendor_id = 0u;
    keel::u16 product_id = 0u;
    keel::u8 dev_class = 0u;
    keel::FixedString<48> manufacturer{};
    keel::FixedString<48> product{};
};

struct DeckPcieInfo {
    keel::u8 bus = 0u;
    keel::u8 device = 0u;
    keel::u8 function = 0u;
    keel::u16 vendor_id = 0u;
    keel::u16 device_id = 0u;
    keel::u8 class_code = 0u;
    keel::u8 subclass = 0u;
    keel::u8 prog_if = 0u;
};

struct DeckProcInfo {
    keel::u64 pid = 0u;
    keel::FixedString<64> name{};
    keel::FixedString<128> cwd{};
    bool exited = false;
    bool kill_requested = false;
    keel::i32 exit_code = -1;
    keel::u64 elapsed_ms = 0u;
    keel::usize mapped_pages = 0u;
    keel::usize stdout_bytes = 0u;
    keel::usize stderr_bytes = 0u;
};

struct DeckThreadInfo {
    keel::u64 tid = 0u;
    keel::FixedString<32> name{};
    keel::FixedString<16> state{};
    keel::FixedString<16> priority{};
    bool is_idle = false;
    keel::u64 affinity_mask = 0u;
    keel::usize stack_pages = 0u;
    keel::u64 user_pid = 0u;
};

struct DeckRunningUiAppInfo {
    keel::u64 app_id = 0u;
    keel::u64 pid = 0u;
    keel::FixedString<64> title{};
    keel::FixedString<8> monogram{};
    keel::FixedString<160> source_path{};
    bool fullscreen = false;
};

struct DeckSystemSnapshot {
    keel::FixedString<32> arch{"x86_64"};
    keel::FixedString<48> gpu_name{"SwCanvas"};
    keel::FixedString<48> audio_name{"none"};
    keel::FixedString<32> nic_name{"none"};
    keel::FixedString<32> ip_addr{"0.0.0.0"};
    keel::FixedString<32> mac_addr{"00:00:00:00:00:00"};
    keel::FixedString<64> net_endpoint{"offline"};
    bool net_up = false;
    bool boot_mounted = false;
    bool data_mounted = false;
    keel::u64 boot_total_bytes = 0u;
    keel::u64 boot_free_bytes = 0u;
    keel::u64 data_total_bytes = 0u;
    keel::u64 data_free_bytes = 0u;
    keel::u32 fb_width = 1280u;
    keel::u32 fb_height = 800u;
    keel::u32 online_cpus = 1u;
    keel::u32 active_threads = 0u;
    keel::u32 ready_threads = 0u;
    keel::u64 context_switches = 0u;
    keel::i32 cpu_temp_c = -1;
    keel::i32 battery_pct = -1;
    bool ac_online = true;
    keel::u64 uptime_ms = 0u;
    keel::u64 total_ram_bytes = 0u;
    keel::u64 used_ram_bytes = 0u;
    keel::u64 usb_irqs = 0u;
    bool bootnext_supported = false;
    bool has_boot_current = false;
    keel::u16 boot_current = 0u;
    bool has_boot_next = false;
    keel::u16 boot_next = 0u;
    keel::u64 bootnext_efi_status = 0u;
    bool ota_efi_present = false;
    keel::u64 ota_efi_bytes = 0u;
    bool ota_bak_present = false;
    keel::u64 ota_bak_bytes = 0u;
    bool m_available = false;

    keel::Array<DeckDiskInfo> disks{};
    keel::Array<DeckDriverInfo> drivers{};
    keel::Array<DeckUsbInfo> usb_devices{};
    keel::Array<DeckPcieInfo> pcie_devices{};
    keel::Array<DeckProcInfo> processes{};
    keel::Array<DeckThreadInfo> threads{};
};

} // namespace cmdeck::shell
