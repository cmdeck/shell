#include "cmdeck/shell/command_engine.hpp"

#include "cmdeck/abi/extensions.h"
#include "cmdeck/kernel/laptop_power.h"
#include "keel/format.h"
#include "keel/static_array.h"

#if defined(KEEL_FREESTANDING)
#include "cmdeck/kernel/console_log.h"
#include "cmdeck/kernel/device_manager.h"
#include "cmdeck/kernel/driver_loader.h"
#include "cmdeck/kernel/process.h"
#include "cmdeck/kernel/vfs.h"
#include "keel/fs.h"
#endif

namespace cmdeck::shell {
using keel::format_buf;
using keel::fs_read_file;

namespace {

[[nodiscard]] StringRef trim_spaces(StringRef s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1u);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1u);
    }
    return s;
}

[[nodiscard]] StringRef pop_token(StringRef& rest) noexcept {
    rest = trim_spaces(rest);
    if (rest.empty()) return {};
    usize end = 0u;
    while (end < rest.size() && rest[end] != ' ' && rest[end] != '\t') {
        ++end;
    }
    const StringRef tok = rest.substr(0u, end);
    rest.remove_prefix(end);
    rest = trim_spaces(rest);
    return tok;
}

} // namespace

ShellExecResult execute_shell_command(DeviceManager* dm, StringRef cmdline) {
    ShellExecResult res{};
    StringRef rest = trim_spaces(cmdline);
    const StringRef cmd = pop_token(rest);
    if (cmd.empty()) {
        return res;
    }

    if (cmd == "help") {
        res.output.assign(
            "cmdeck shell commands:\n"
            "  help              Show this help\n"
            "  uname             Show OS and architecture\n"
            "  mounts            Show /boot and /data mount state & disk write-protect\n"
            "  ls [path]         List directory (default /data)\n"
            "  cat <path>        Print text file contents\n"
            "  lspci             List PCIe devices\n"
            "  lsusb             List USB devices\n"
            "  lsdrv             List loaded signed .drv drivers\n"
            "  loaddrv <drv>     Load signed .drv driver\n"
            "  dmesg             Show kernel boot & hardware log\n"
            "  clear             Clear console output\n"
            "  ip [cidr|dhcp]    Show or configure IPv4 address\n"
            "  run <app|script>  Run Ring-3 .app or inspect .nk script\n"
            "  bootnext [arm|clear] Show, arm, or clear UEFI BootNext\n"
            "  reboot            Reboot back into cmdeck (arms BootNext)\n"
            "  bootwin           Reboot into default BIOS OS / Windows\n"
            "  poweroff          Power off machine\n"
        );
        return res;
    }

    if (cmd == "clear") {
        res.request_clear = true;
        return res;
    }

    if (cmd == "bootwin") {
        res.request_reboot_host = true;
        res.output.assign("Rebooting into default host OS...\n");
        return res;
    }

    if (cmd == "bootnext") {
        char buf[256]{};
        const StringRef sub = pop_token(rest);
        if (sub.empty() || sub == "status") {
            const auto st = cmdeck::query_boot_next_status();
            res.output.append(format_buf(
                buf,
                "supported={} BootCurrent=0x{:04x} (valid={}) BootNext=0x{:04x} (armed={}) efi_status=0x{:x}\n",
                st.supported ? "yes" : "no",
                st.boot_current,
                st.has_boot_current ? "yes" : "no",
                st.boot_next,
                st.has_boot_next ? "yes" : "no",
                st.last_efi_status
            ));
            return res;
        }
        if (sub == "arm") {
            u64 est = 0u;
            const Error e = cmdeck::arm_boot_next_self(&est);
            if (e.is_err()) {
                res.ok = false;
                res.output.append(format_buf(buf, "bootnext arm failed: code={} efi_status=0x{:x}\n",
                                             as<i32>(e.code), est));
                return res;
            }
            const auto rb = cmdeck::query_boot_next_status();
            res.output.append(format_buf(
                buf,
                "Armed BootNext=0x{:04x} (readback armed={}, val=0x{:04x}, efi_status=0x{:x})\n",
                rb.boot_current,
                rb.has_boot_next ? "yes" : "no",
                rb.boot_next,
                est
            ));
            return res;
        }
        if (sub == "clear") {
            u64 est = 0u;
            const Error e = cmdeck::clear_boot_next(&est);
            if (e.is_err()) {
                res.ok = false;
                res.output.append(format_buf(buf, "bootnext clear failed: code={} efi_status=0x{:x}\n",
                                             as<i32>(e.code), est));
                return res;
            }
            res.output.append(format_buf(buf, "BootNext cleared (efi_status=0x{:x})\n", est));
            return res;
        }
        res.ok = false;
        res.output.assign("usage: bootnext [status|arm|clear]\n");
        return res;
    }

    if (cmd == "dmesg" || cmd == "logs") {
#if defined(KEEL_FREESTANDING)
        Array<char> lbuf{};
        lbuf.resize(kConsoleLogCapacity, '\0');
        u64 start_seq = 0u;
        u64 next_seq = 0u;
        const usize n = console_log_read_since(0u, lbuf.as_mut_ref(), start_seq, next_seq);
        if (n > 0u) {
            res.output.assign(StringRef(lbuf.data(), n));
            if (res.output.back() != '\n') res.output.push_back('\n');
        } else {
            res.output.assign("(kernel log empty)\n");
        }
#else
        res.output.assign("dmesg: host build\n");
#endif
        return res;
    }

    if (cmd == "uname") {
        res.output.assign("cmdeck 0.1.0 ");
#if defined(__x86_64__) || defined(_M_X64)
        res.output.append("x86_64");
#elif defined(__aarch64__) || defined(_M_ARM64)
        res.output.append("aarch64");
#elif defined(__riscv)
        res.output.append("riscv64");
#elif defined(__loongarch__)
        res.output.append("loongarch64");
#else
        res.output.append("host");
#endif
        res.output.append(" (*.drv / *.app / *.nk)\n");
        return res;
    }

#if !defined(KEEL_FREESTANDING)
    if (cmd == "run" && is_nk_script_path(rest)) {
        res.output.assign("NumKit script recognized (.nk); VM runtime attaches in Stage 4.\n");
        return res;
    }
    if (cmd == "reboot") {
        res.request_reboot = true;
        res.output.assign("reboot requested\n");
        return res;
    }
    if (cmd == "poweroff") {
        res.request_poweroff = true;
        res.output.assign("poweroff requested\n");
        return res;
    }
    keel::discard(dm);
    res.ok = false;
    res.output.assign("command requires bare-metal DeviceManager: ");
    res.output.append(cmd);
    res.output.push_back('\n');
    return res;
#else
    char buf[256]{};
    if (cmd == "mounts") {
        if (!dm) {
            res.ok = false;
            res.output.assign("DeviceManager unavailable\n");
            return res;
        }
        res.output.append(format_buf(buf, "/boot (FAT32 ESP): {}\n/data (exFAT):     {}\n",
                                     dm->is_boot_esp_mounted() ? "mounted" : "not mounted",
                                     dm->is_data_mounted() ? "mounted" : "not mounted"));
        for (usize i = 0u; i < dm->disk_count(); ++i) {
            if (const auto* d = dm->disk_info(i)) {
                res.output.append(format_buf(buf, "  disk[{}] {} blocks={} bs={} {} {}\n",
                                             i, d->name.as_ref(), d->block_count, d->block_size,
                                             d->removable ? "REMOVABLE" : "FIXED",
                                             d->write_protected ? "WRITE-PROTECTED" : "RW"));
            }
        }
        return res;
    }

    if (cmd == "ls") {
        const StringRef path = rest.empty() ? StringRef("/data") : rest;
        const Error re = kernel_vfs().read_dir(path, [&](const FsDirItem& e) -> bool {
            res.output.append(format_buf(buf, "{} {:10} {}\n",
                                         e.is_dir ? "d" : "-",
                                         e.size,
                                         e.name));
            return true;
        });
        if (re.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "ls {}: error {}\n", path, as<i32>(re.code)));
        }
        return res;
    }

    if (cmd == "cat") {
        if (rest.empty()) {
            res.ok = false;
            res.output.assign("usage: cat <path>\n");
            return res;
        }
        auto fr = fs_read_file(rest);
        if (fr.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "cat {}: error {}\n", rest, as<i32>(fr.error().code)));
            return res;
        }
        const usize take = (fr.value().size() < 4096u) ? fr.value().size() : 4096u;
        res.output.append(StringRef(reinterpret_cast<const char*>(fr.value().data()), take));
        if (take > 0u && res.output.back() != '\n') res.output.push_back('\n');
        return res;
    }

    if (cmd == "lspci") {
        if (!dm) { res.ok = false; return res; }
        const auto devs = dm->pcie_bus().devices();
        for (usize i = 0u; i < devs.size(); ++i) {
            const auto& d = devs[i];
            res.output.append(format_buf(buf, "{:02x}:{:02x}.{:x} {:04x}:{:04x} class {:02x}:{:02x}:{:02x}\n",
                                         d.bdf.bus, d.bdf.device, d.bdf.function,
                                         d.vendor_id, d.device_id,
                                         d.class_code, d.subclass, d.prog_if));
        }
        return res;
    }

    if (cmd == "lsusb") {
        if (!dm) { res.ok = false; return res; }
        StaticArray<UsbDeviceTelemetry, 32> list{};
        u64 irqs = 0u;
        const usize n = dm->usb_devices(list.as_mut_ref(), irqs);
        res.output.append(format_buf(buf, "USB devices: {} (xHCI IRQs: {})\n", n, irqs));
        for (usize i = 0u; i < n; ++i) {
            const auto& u = list[i];
            res.output.append(format_buf(buf, "  bus={} slot={} port={} {:04x}:{:04x} {} {}\n",
                                         u.bus_id, u.slot_id, u.root_port,
                                         u.vendor_id, u.product_id,
                                         u.manufacturer.as_ref(), u.product.as_ref()));
        }
        return res;
    }

    if (cmd == "lsdrv") {
        StaticArray<DrvModuleInfo, 16> drvs{};
        const usize n = drv_list_loaded(drvs.as_mut_ref());
        res.output.append(format_buf(buf, "Loaded drivers: {}\n", n));
        for (usize i = 0u; i < n; ++i) {
            const auto& m = drvs[i];
            res.output.append(format_buf(buf, "  {} path={} pages={} refs={}\n",
                                         m.name.as_ref(), m.path.as_ref(), m.mapped_pages, m.ref_count));
        }
        return res;
    }

    if (cmd == "loaddrv") {
        const StringRef target = pop_token(rest);
        if (target.empty()) {
            res.ok = false;
            res.output.assign("usage: loaddrv <path.drv>\n");
            return res;
        }
        String resolved{};
        if (target.starts_with("/")) {
            resolved.assign(target);
        } else {
            resolved.assign("/data/drivers/");
            resolved.append(target);
            if (!is_drv_path(target)) resolved.append(kExtDriver);
        }
        auto lr = drv_load_file(resolved.as_ref(), kDrvFlagGlobal);
        if (lr.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "loaddrv {} failed: code={} os={}\n",
                                         resolved.as_ref(), as<i32>(lr.error().code), lr.error().os_error));
            return res;
        }
        res.output.append(format_buf(buf, "loaddrv {} OK\n", resolved.as_ref()));
        return res;
    }

    if (cmd == "ip") {
        if (!dm) { res.ok = false; return res; }
        const StringRef spec = pop_token(rest);
        if (spec.empty()) {
            const auto sum = dm->network_endpoint_summary(7777u);
            res.output.append(format_buf(buf, "ip={} mac={} nic={} up={}\n",
                                         dm->ip_string(), dm->mac_string(), dm->nic_name(),
                                         dm->is_network_up() ? "yes" : "no"));
            res.output.append(format_buf(buf, "endpoint: {}\n", sum.as_ref()));
            return res;
        }
        const Error e = dm->reconfigure_network_ipv4(spec, 3000u);
        if (e.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "ip {}: failed code={}\n", spec, as<i32>(e.code)));
            return res;
        }
        res.output.append(format_buf(buf, "ip updated: {}\n", dm->ip_string()));
        return res;
    }

    if (cmd == "run") {
        const StringRef target = pop_token(rest);
        if (target.empty()) {
            res.ok = false;
            res.output.assign("usage: run <name|path.app|path.nk>\n");
            return res;
        }
        String resolved{};
        if (target.starts_with("/")) {
            resolved.assign(target);
        } else {
            resolved.assign(is_nk_script_path(target) ? "/data/scripts/" : "/data/apps/");
            resolved.append(target);
            if (!is_app_path(target) && !is_nk_script_path(target)) resolved.append(kExtApp);
        }
        if (is_nk_script_path(resolved.as_ref())) {
            res.output.append(format_buf(buf, "NumKit script recognized ({}); VM runtime attaches in Stage 4.\n",
                                         resolved.as_ref()));
            auto fr = fs_read_file(resolved.as_ref());
            if (fr.is_ok()) {
                const usize take = (fr.value().size() < 512u) ? fr.value().size() : 512u;
                res.output.append(StringRef(reinterpret_cast<const char*>(fr.value().data()), take));
                if (take > 0u && res.output.back() != '\n') res.output.push_back('\n');
            }
            return res;
        }
        StringRef argv_buf[1] = {resolved.as_ref()};
        auto sp = process_spawn_file(resolved.as_ref(), ArrayRef<StringRef>(argv_buf, 1u));
        if (sp.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "run {} failed: code={}\n", resolved.as_ref(), as<i32>(sp.error().code)));
            return res;
        }
        void* ph = sp.value();
        auto wr = process_wait_for_ms(ph, 5000u);
        auto out_r = process_collect_output(ph);
        process_close_handle(ph);
        if (out_r.is_ok()) {
            res.output.append(out_r.value().stdout_text.as_ref());
            res.output.append(out_r.value().stderr_text.as_ref());
            res.output.append(format_buf(buf, "[exit {}]\n", out_r.value().exit_code));
            res.ok = (out_r.value().exit_code == 0);
        } else if (wr.is_err()) {
            res.ok = false;
            res.output.append(format_buf(buf, "wait failed: code={}\n", as<i32>(wr.error().code)));
        }
        return res;
    }

    if (cmd == "reboot") {
        res.request_reboot = true;
        res.output.assign("Rebooting...\n");
        return res;
    }
    if (cmd == "poweroff") {
        res.request_poweroff = true;
        res.output.assign("Powering off...\n");
        return res;
    }

    res.ok = false;
    res.output.append(format_buf(buf, "unknown command '{}' (type 'help')\n", cmd));
    return res;
#endif
}

} // namespace cmdeck::shell
