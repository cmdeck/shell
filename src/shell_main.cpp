#include "cmdeck/abi/extensions.h"
#include "cmdeck/shell/deck_workbench.hpp"

#if defined(KEEL_FREESTANDING)

#include "cmdeck/drivers/boot_drivers.h"
#include "cmdeck/kernel/arch.h"
#include "cmdeck/kernel/console_log.h"
#include "cmdeck/kernel/cpu.h"
#include "cmdeck/kernel/device_manager.h"
#include "cmdeck/kernel/driver_loader.h"
#include "cmdeck/kernel/fb_console.h"
#include "cmdeck/kernel/fb_console_font.h"
#include "cmdeck/kernel/framebuffer.h"
#include "cmdeck/kernel/laptop_power.h"
#include "cmdeck/kernel/page_alloc.h"
#include "cmdeck/kernel/process.h"
#include "cmdeck/kernel/sched.h"
#include "cmdeck/kernel/vfs.h"
#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/shell/ring0_platform_window.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/sw.hpp"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/smart_ptr.h"
#include "keel/static_array.h"
#include "keel/string.h"
#include "keel/time.h"

namespace {

constexpr keel::usize kMainThreadStackPages = 512u; // 2 MiB MMU-guarded stack

cmdeck::FramebufferConsole g_tty1Console{};
cmdeck::DeviceManager* g_dmRef = nullptr;
guikit::MainWindow* g_mainWinRef = nullptr;

// Minimal live kernel log TTY1 console (Ctrl+Alt+F1 -> TTY1 | Ctrl+Alt+F2 -> GUI Deck).
struct Tty1LogState {
    keel::u64 lastLogSeq = 0u;
    bool bannerDrawn = false;
    bool clearRequested = false;

    void resetScreen() noexcept {
        if (!g_tty1Console.is_initialized()) return;
        g_tty1Console.clear();
        g_tty1Console.write("=== cmdeck TTY1 Kernel Log (Ctrl+Alt+F2 -> GUI Workbench | Ctrl+L -> Clear) ===\n");
        bannerDrawn = true;
    }

    void pumpLogs() noexcept {
        if (!g_tty1Console.is_initialized()) return;
        if (clearRequested) {
            clearRequested = false;
            resetScreen();
        } else if (!bannerDrawn) {
            resetScreen();
        }
        char logBuf[1024]{};
        keel::u64 startSeq = 0u;
        keel::u64 nextSeq = 0u;
        const keel::usize got = cmdeck::console_log_read_since(
            lastLogSeq, keel::MutArrayRef<char>(logBuf, sizeof(logBuf)), startSeq, nextSeq
        );
        if (got > 0u) {
            lastLogSeq = nextSeq;
            g_tty1Console.write(keel::StringRef(logBuf, got));
            if (logBuf[got - 1u] != '\n') g_tty1Console.write("\n");
        }
        g_tty1Console.flush();
    }
};

Tty1LogState g_tty1Log{};

void init_tty1_console(cmdeck::DeviceManager& dm) noexcept {
    if (!dm.has_framebuffer() || g_tty1Console.is_initialized()) return;
    auto font_r = cmdeck::build_builtin_ttf_glyph_atlas(16.0f);
    if (font_r.is_ok()) {
        keel::discard(g_tty1Console.init(dm.framebuffer_info(), dm.vram_wc(), keel::move(font_r.value())));
    }
}

void on_tty_key(guikit::Key key, guikit::KeyModifiers mods, bool pressed) noexcept {
    if (!pressed) return;
    if (mods.ctrl && key == guikit::Key::L) {
        g_tty1Log.clearRequested = true;
    }
}

void on_tty_switch(keel::u32 ttyIndex) noexcept {
    if (ttyIndex != 1u && ttyIndex != 2u) return;
    if (ttyIndex == 1u && g_dmRef) {
        init_tty1_console(*g_dmRef);
        g_tty1Log.bannerDrawn = false;
        g_tty1Log.resetScreen();
        if (g_tty1Console.is_initialized()) {
            g_tty1Console.flush();
        }
    } else if (ttyIndex == 2u && g_mainWinRef) {
        g_mainWinRef->GetUi().RequestRepaint(3);
    }
}

keel::UniquePtr<guikit::IPlatformWindow> create_cmdeck_window() {
    return keel::make_unique<cmdeck::shell::Ring0PlatformWindow>(cmdeck::shell::GetActiveDeviceManager());
}

void register_cmdeck_platform() noexcept {
    guikit::sw::RegisterSwVectorBackend();
    guikit::RegisterDefaultPlatform(guikit::PlatformRegistration{
        .createWindow = &create_cmdeck_window,
        .createCanvas = nullptr,
        .graphicsApi = guikit::GraphicsApi::None,
    });
}

class BareDeckBackend final : public cmdeck::shell::IDeckSystemBackend {
public:
    static constexpr keel::usize kMaxRetainedExitedProcs = 256u;

    struct TrackedProc {
        bool exited = false;
        bool killRequested = false;
        keel::i32 exitCode = -1;
        keel::u64 pid = 0u;
        keel::u64 startMs = 0u;
        keel::u64 endMs = 0u;
        keel::FixedString<64> name{};
        keel::FixedString<128> cwd{};
        keel::String stdoutBuf{};
        keel::String stderrBuf{};
        void* handle = nullptr;

        TrackedProc() noexcept = default;
        ~TrackedProc() noexcept {
            if (handle != nullptr) {
                cmdeck::process_close_handle(handle);
                handle = nullptr;
            }
        }

        TrackedProc(const TrackedProc&) = delete;
        TrackedProc& operator=(const TrackedProc&) = delete;

        TrackedProc(TrackedProc&& other) noexcept
            : exited(other.exited),
              killRequested(other.killRequested),
              exitCode(other.exitCode),
              pid(other.pid),
              startMs(other.startMs),
              endMs(other.endMs),
              name(other.name),
              cwd(other.cwd),
              stdoutBuf(keel::move(other.stdoutBuf)),
              stderrBuf(keel::move(other.stderrBuf)),
              handle(other.handle) {
            other.handle = nullptr;
        }

        TrackedProc& operator=(TrackedProc&& other) noexcept {
            if (this != &other) {
                if (handle != nullptr) {
                    cmdeck::process_close_handle(handle);
                }
                exited = other.exited;
                killRequested = other.killRequested;
                exitCode = other.exitCode;
                pid = other.pid;
                startMs = other.startMs;
                endMs = other.endMs;
                name = other.name;
                cwd = other.cwd;
                stdoutBuf = keel::move(other.stdoutBuf);
                stderrBuf = keel::move(other.stderrBuf);
                handle = other.handle;
                other.handle = nullptr;
            }
            return *this;
        }
    };

    explicit BareDeckBackend(cmdeck::DeviceManager& dm) noexcept : m_dm(dm) {}
    ~BareDeckBackend() noexcept override = default;

    cmdeck::Error listDir(keel::StringRef vfsPath, keel::Array<cmdeck::shell::DeckDirEntry>& out) override {
        out.clear();
        const cmdeck::Error re = cmdeck::kernel_vfs().read_dir(vfsPath, [&](const cmdeck::FsDirItem& item) -> bool {
            cmdeck::shell::DeckDirEntry e{};
            e.name.assign(item.name);
            e.size = item.size;
            e.mtime_ns = item.mtime_ns;
            e.is_dir = item.is_dir;
            out.push_back(e);
            return true;
        });
        return re;
    }

    cmdeck::Error readTextPreview(keel::StringRef vfsPath, keel::usize maxBytes, keel::String& out) override {
        auto fr = keel::fs_read_file(vfsPath);
        if (fr.is_err()) return fr.error();
        out = cmdeck::shell::FormatPreviewTextOrHex(fr.value().as_ref(), maxBytes, 512u);
        return cmdeck::Error::ok();
    }

    cmdeck::Error readEditableText(keel::StringRef vfsPath,
                                   keel::usize maxBytes,
                                   keel::String& out,
                                   bool& outIsBinary) override {
        out.clear();
        outIsBinary = false;
        auto fr = keel::fs_read_file(vfsPath);
        if (fr.is_err()) return fr.error();
        const keel::ByteRef bytes = fr.value().as_ref();
        if (bytes.size() > maxBytes) return cmdeck::Error{keel::ErrorCode::InvalidArgument, 0};
        if (cmdeck::shell::IsLikelyBinaryData(bytes)) {
            outIsBinary = true;
            return cmdeck::Error::ok();
        }
        out = keel::String::from(keel::StringRef(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        return cmdeck::Error::ok();
    }

    cmdeck::Error readTextConfig(keel::StringRef vfsPath, keel::String& out) override {
        auto tr = keel::fs_read_text(vfsPath);
        if (tr.is_err()) return tr.error();
        out = keel::move(tr.value());
        return cmdeck::Error::ok();
    }

    cmdeck::Error writeTextConfig(keel::StringRef vfsPath, keel::StringRef content) override {
        const keel::StringRef dir = keel::path_dirname(vfsPath);
        if (!dir.empty() && dir != "/") {
            keel::discard(keel::fs_create_dirs(dir));
        }
        const cmdeck::Error e = keel::fs_write_text(vfsPath, content);
        if (e.is_ok()) m_dm.sync_storage();
        return e;
    }

    cmdeck::Error makeDir(keel::StringRef vfsPath) override {
        const cmdeck::Error e = keel::fs_create_dirs(vfsPath);
        if (e.is_ok()) m_dm.sync_storage();
        return e;
    }

    cmdeck::Error removePath(keel::StringRef vfsPath) override {
        const cmdeck::Error e = keel::fs_remove(vfsPath);
        if (e.is_ok()) m_dm.sync_storage();
        return e;
    }

    cmdeck::Error renamePath(keel::StringRef oldPath, keel::StringRef newPath) override {
        const cmdeck::Error e = keel::fs_rename(oldPath, newPath);
        if (e.is_ok()) m_dm.sync_storage();
        return e;
    }

    cmdeck::Error copyFile(keel::StringRef srcPath, keel::StringRef dstPath) override {
        const cmdeck::Error e = keel::fs_copy_file(srcPath, dstPath);
        if (e.is_ok()) m_dm.sync_storage();
        return e;
    }

    bool launchApp(keel::StringRef vfsPath, keel::StringRef, keel::StringRef cwd, keel::String& outMsg) override {
        keel::StringRef argvBuf[1] = {vfsPath};
        cmdeck::UserProcessSpawnOptions sopts{};
        sopts.cwd = cwd.empty() ? keel::path_dirname(vfsPath) : cwd;
        auto sp = cmdeck::process_spawn_file(vfsPath, keel::ArrayRef<keel::StringRef>(argvBuf, 1u), sopts);
        if (sp.is_err()) {
            char b[128]{};
            outMsg.assign(keel::format_buf(b, "Failed to launch {} (code {})", vfsPath, keel::as<keel::i32>(sp.error().code)));
            return false;
        }
        void* ph = sp.value();
        const keel::u64 pid = cmdeck::process_handle_pid(ph);
        pruneExcessExitedProcs();

        TrackedProc tp{};
        tp.pid = pid;
        tp.startMs = keel::as<keel::u64>(keel::monotonic_ns() / 1000000ULL);
        tp.name.assign(keel::path_basename(vfsPath));
        tp.cwd.assign(sopts.cwd);
        tp.handle = ph;

        char b[128]{};
        outMsg.assign(keel::format_buf(b, "Started {} (PID {})", tp.name.as_ref(), pid));
        m_procs.push_back(keel::move(tp));
        return true;
    }

    bool runNkScript(keel::StringRef vfsPath, keel::String& outMsg, keel::u64& outOpenedUiAppId) override {
        outOpenedUiAppId = 0u;
        if (keel::fs_exists("/data/apps/nk.app")) {
            return launchApp("/data/apps/nk.app", vfsPath, keel::path_dirname(vfsPath), outMsg);
        }
        outMsg.assign("NumKit runtime (/data/apps/nk.app) is not installed yet on this USB image.");
        return false;
    }

    bool loadDriver(keel::StringRef vfsPath, keel::String& outMsg) override {
        auto lr = cmdeck::drv_load_file(vfsPath, cmdeck::kDrvFlagGlobal);
        char b[160]{};
        if (lr.is_err()) {
            outMsg.assign(keel::format_buf(b, "loaddrv {} failed (code {})", vfsPath, keel::as<keel::i32>(lr.error().code)));
            return false;
        }
        outMsg.assign(keel::format_buf(b, "Loaded signed driver {}", vfsPath));
        return true;
    }

    bool evalNkRepl(keel::StringRef, keel::String& outText, bool& outIsError, keel::u64& outOpenedUiAppId) override {
        outOpenedUiAppId = 0u;
        outIsError = true;
        outText.assign("Ring-3 /data/apps/nk.app is not yet installed on this image. All OS tools are available in the ActivityBar.");
        return false;
    }

    void resetNkRepl() override {}

    bool isNkRuntimeAvailable() const noexcept override {
        return keel::fs_exists("/data/apps/nk.app");
    }

    void listRunningUiApps(keel::Array<cmdeck::shell::DeckRunningUiAppInfo>& out) const override {
        out.clear();
    }
    void renderRunningUiApp(keel::u64, guikit::Context&) override {}
    void closeRunningUiApp(keel::u64) override {}

    void pollAndSnapshot(cmdeck::shell::DeckSystemSnapshot& out) override {
        pollTrackedProcs();

        out.arch.assign("x86_64");
        out.gpu_name.assign(m_dm.active_gpu_name());
        out.audio_name.assign(m_dm.audio_name());
        out.nic_name.assign(m_dm.nic_name());
        out.ip_addr.assign(m_dm.ip_string());
        out.mac_addr.assign(m_dm.mac_string());
        out.net_endpoint = m_dm.network_endpoint_summary(cmdeck::shell::CmdeckRemoteServer::kDefaultPort);
        out.net_up = m_dm.is_network_up();
        out.boot_mounted = m_dm.is_boot_esp_mounted();
        out.data_mounted = m_dm.is_data_mounted();
        out.fb_width = m_dm.framebuffer_info().width;
        out.fb_height = m_dm.framebuffer_info().height;
        out.online_cpus = cmdeck::online_cpu_count();
        const auto ss = cmdeck::sched_stats();
        out.active_threads = ss.active_threads;
        out.ready_threads = ss.ready_threads;
        out.context_switches = ss.context_switches;
        const auto tel = m_dm.laptop_telemetry();
        out.cpu_temp_c = tel.cpu_temp_c;
        out.battery_pct = tel.battery_percent;
        out.ac_online = tel.ac_online;
        out.uptime_ms = keel::as<keel::u64>(keel::monotonic_ns() / 1000000ULL);
        if (const auto* pg = m_dm.pages()) {
            out.total_ram_bytes = keel::as<keel::u64>(pg->total_pages()) * 4096ULL;
            out.used_ram_bytes = keel::as<keel::u64>(pg->used_pages()) * 4096ULL;
        }
        out.nk_available = isNkRuntimeAvailable();

        const auto bn = cmdeck::query_boot_next_status();
        out.bootnext_supported = bn.supported;
        out.has_boot_current = bn.has_boot_current;
        out.boot_current = bn.boot_current;
        out.has_boot_next = bn.has_boot_next;
        out.boot_next = bn.boot_next;
        out.bootnext_efi_status = bn.last_efi_status;

        out.ota_efi_present = false;
        out.ota_efi_bytes = 0u;
        out.ota_bak_present = false;
        out.ota_bak_bytes = 0u;
        if (out.boot_mounted) {
            if (auto st = keel::fs_stat("/boot/EFI/BOOT/BOOTX64.EFI"); st.is_ok()) {
                out.ota_efi_present = true;
                out.ota_efi_bytes = st.value().size;
            }
            if (auto st = keel::fs_stat("/boot/EFI/BOOT/BOOTX64.EFI.BAK"); st.is_ok()) {
                out.ota_bak_present = true;
                out.ota_bak_bytes = st.value().size;
            }
        }

        out.disks.clear();
        for (keel::usize i = 0u; i < m_dm.disk_count(); ++i) {
            if (const auto* d = m_dm.disk_info(i)) {
                cmdeck::shell::DeckDiskInfo di{};
                di.name = d->name;
                di.block_count = d->block_count;
                di.block_size = d->block_size;
                di.removable = d->removable;
                di.write_protected = d->write_protected;
                di.mounted_data = d->mounted_data;
                di.mounted_boot = d->mounted_boot;
                out.disks.push_back(di);
            }
        }

        out.drivers.clear();
        keel::StaticArray<cmdeck::DrvModuleInfo, 16> drvs{};
        const keel::usize nm = cmdeck::drv_list_loaded(drvs.as_mut_ref());
        for (keel::usize i = 0u; i < nm; ++i) {
            cmdeck::shell::DeckDriverInfo mi{};
            mi.name = drvs[i].name;
            mi.path = drvs[i].path;
            mi.mapped_pages = drvs[i].mapped_pages;
            mi.ref_count = drvs[i].ref_count;
            out.drivers.push_back(mi);
        }

        out.usb_devices.clear();
        keel::StaticArray<cmdeck::UsbDeviceTelemetry, 32> usb{};
        keel::u64 irqs = 0u;
        const keel::usize nu = m_dm.usb_devices(usb.as_mut_ref(), irqs);
        out.usb_irqs = irqs;
        for (keel::usize i = 0u; i < nu; ++i) {
            cmdeck::shell::DeckUsbInfo ui{};
            ui.bus_id = usb[i].bus_id;
            ui.slot_id = usb[i].slot_id;
            ui.root_port = usb[i].root_port;
            ui.speed = usb[i].speed;
            ui.vendor_id = usb[i].vendor_id;
            ui.product_id = usb[i].product_id;
            ui.dev_class = usb[i].dev_class;
            ui.manufacturer = usb[i].manufacturer;
            ui.product = usb[i].product;
            out.usb_devices.push_back(ui);
        }

        out.pcie_devices.clear();
        const auto pdevs = m_dm.pcie_bus().devices();
        for (keel::usize i = 0u; i < pdevs.size(); ++i) {
            cmdeck::shell::DeckPcieInfo pi{};
            pi.bus = pdevs[i].bdf.bus;
            pi.device = pdevs[i].bdf.device;
            pi.function = pdevs[i].bdf.function;
            pi.vendor_id = pdevs[i].vendor_id;
            pi.device_id = pdevs[i].device_id;
            pi.class_code = pdevs[i].class_code;
            pi.subclass = pdevs[i].subclass;
            pi.prog_if = pdevs[i].prog_if;
            out.pcie_devices.push_back(pi);
        }

        out.processes.clear();
        keel::Array<cmdeck::UserProcessInfo> kprocs;
        cmdeck::process_list_all(kprocs);
        const keel::u64 nowMs = keel::as<keel::u64>(keel::monotonic_ns() / 1000000ULL);
        out.processes.reserve(m_procs.size() + kprocs.size());
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            const auto& tp = m_procs[i];
            cmdeck::shell::DeckProcInfo pi{};
            pi.pid = tp.pid;
            pi.name = tp.name;
            pi.cwd = tp.cwd;
            pi.exited = tp.exited;
            pi.kill_requested = tp.killRequested;
            pi.exit_code = tp.exitCode;
            pi.elapsed_ms = (tp.exited ? tp.endMs : nowMs) - tp.startMs;
            pi.stdout_bytes = tp.stdoutBuf.size();
            pi.stderr_bytes = tp.stderrBuf.size();
            for (keel::usize k = 0u; k < kprocs.size(); ++k) {
                if (kprocs[k].pid == tp.pid) {
                    pi.mapped_pages = kprocs[k].mapped_pages;
                    if (!tp.exited) {
                        pi.stdout_bytes = kprocs[k].stdout_bytes;
                        pi.stderr_bytes = kprocs[k].stderr_bytes;
                    }
                    break;
                }
            }
            out.processes.push_back(pi);
        }
        // Include any active Ring-3 processes spawned outside BareDeckBackend (e.g. via remote RPC).
        for (keel::usize k = 0u; k < kprocs.size(); ++k) {
            bool alreadyTracked = false;
            for (keel::usize i = 0u; i < m_procs.size(); ++i) {
                if (m_procs[i].pid == kprocs[k].pid) {
                    alreadyTracked = true;
                    break;
                }
            }
            if (alreadyTracked) continue;
            const auto& kp = kprocs[k];
            cmdeck::shell::DeckProcInfo pi{};
            pi.pid = kp.pid;
            pi.name.assign(keel::path_basename(kp.name.as_ref()));
            pi.cwd = kp.cwd;
            pi.exited = kp.exited;
            pi.kill_requested = kp.kill_requested;
            pi.exit_code = kp.exit_code;
            const keel::u64 startMs = kp.start_ns / 1000000ULL;
            const keel::u64 endMs = kp.exited ? (kp.end_ns / 1000000ULL) : nowMs;
            pi.elapsed_ms = (endMs >= startMs) ? (endMs - startMs) : 0u;
            pi.mapped_pages = kp.mapped_pages;
            pi.stdout_bytes = kp.stdout_bytes;
            pi.stderr_bytes = kp.stderr_bytes;
            out.processes.push_back(pi);
        }

        out.threads.clear();
        keel::Array<cmdeck::SchedThreadInfo> ths;
        cmdeck::sched_list_threads(ths);
        out.threads.reserve(ths.size());
        for (keel::usize i = 0u; i < ths.size(); ++i) {
            cmdeck::shell::DeckThreadInfo ti{};
            ti.tid = ths[i].tid;
            ti.name = ths[i].name;
            switch (ths[i].state) {
                case cmdeck::SchedThreadState::Ready:   ti.state.assign("Ready"); break;
                case cmdeck::SchedThreadState::Running: ti.state.assign("Running"); break;
                case cmdeck::SchedThreadState::Blocked: ti.state.assign("Blocked"); break;
                case cmdeck::SchedThreadState::Dying:   ti.state.assign("Dying"); break;
                case cmdeck::SchedThreadState::Exited:  ti.state.assign("Exited"); break;
            }
            switch (ths[i].priority) {
                case cmdeck::SchedPriority::Idle:     ti.priority.assign("Idle"); break;
                case cmdeck::SchedPriority::Normal:   ti.priority.assign("Normal"); break;
                case cmdeck::SchedPriority::RealTime: ti.priority.assign("RealTime"); break;
            }
            ti.is_idle = ths[i].is_idle;
            ti.affinity_mask = ths[i].affinity_mask;
            ti.stack_pages = ths[i].stack_pages;
            ti.user_pid = ths[i].user_pid;
            out.threads.push_back(ti);
        }
    }

    bool killProcess(keel::u64 pid, keel::String& outMsg) override {
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            if (m_procs[i].pid == pid && !m_procs[i].exited) {
                m_procs[i].killRequested = true;
                break;
            }
        }
        const cmdeck::Error e = cmdeck::process_kill_pid(pid);
        char b[96]{};
        if (e.is_ok()) {
            outMsg.assign(keel::format_buf(b, "Kill signal sent to PID {}", pid));
            return true;
        }
        outMsg.assign(keel::format_buf(b, "PID {} not active", pid));
        return false;
    }

    void clearFinishedProcesses() override {
        keel::usize writeIdx = 0u;
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            if (!m_procs[i].exited) {
                if (writeIdx != i) {
                    m_procs[writeIdx] = keel::move(m_procs[i]);
                }
                ++writeIdx;
            }
        }
        m_procs.resize(writeIdx);
    }

    void readProcessOutput(keel::u64 pid, keel::String& outStdout, keel::String& outStderr) override {
        outStdout.clear();
        outStderr.clear();
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            auto& tp = m_procs[i];
            if (tp.pid != pid) continue;
            if (tp.handle) {
                if (auto out_r = cmdeck::process_collect_output(tp.handle); out_r.is_ok()) {
                    tp.stdoutBuf = keel::move(out_r.value().stdout_text);
                    tp.stderrBuf = keel::move(out_r.value().stderr_text);
                }
            }
            outStdout = tp.stdoutBuf.clone();
            outStderr = tp.stderrBuf.clone();
            return;
        }
    }

    void readKernelLog(keel::String& outLog) override {
        keel::Array<char> lbuf;
        lbuf.resize(cmdeck::kConsoleLogCapacity, '\0');
        keel::u64 startSeq = 0u;
        keel::u64 nextSeq = 0u;
        const keel::usize n = cmdeck::console_log_read_since(0u, lbuf.as_mut_ref(), startSeq, nextSeq);
        outLog.assign(keel::StringRef(lbuf.data(), n));
    }

    bool rescanUsbHotplug(keel::String& outMsg) override {
        const auto s = m_dm.poll_usb_hotplug();
        char b[96]{};
        outMsg.assign(keel::format_buf(b, "USB rescan done (added={}, removed={})", s.added, s.removed));
        return true;
    }

    bool applyNetworkIpv4(keel::StringRef spec, keel::String& outMsg) override {
        const cmdeck::Error e = m_dm.reconfigure_network_ipv4(spec, 3000u);
        char b[128]{};
        if (e.is_ok()) {
            outMsg.assign(keel::format_buf(b, "Network updated: {}", m_dm.ip_string()));
            return true;
        }
        outMsg.assign(keel::format_buf(b, "Network config '{}' failed (code {})", spec, keel::as<keel::i32>(e.code)));
        return false;
    }

    bool armBootNext(keel::String& outMsg) override {
        keel::u64 est = 0u;
        const cmdeck::Error e = cmdeck::arm_boot_next_self(&est);
        char b[128]{};
        if (e.is_ok()) {
            outMsg.assign(keel::format_buf(b, "BootNext armed (efi_status=0x{:x})", est));
            return true;
        }
        outMsg.assign(keel::format_buf(b, "BootNext arm failed (efi_status=0x{:x})", est));
        return false;
    }

    bool clearBootNext(keel::String& outMsg) override {
        keel::u64 est = 0u;
        const cmdeck::Error e = cmdeck::clear_boot_next(&est);
        char b[128]{};
        if (e.is_ok()) {
            outMsg.assign(keel::format_buf(b, "BootNext cleared (efi_status=0x{:x})", est));
            return true;
        }
        outMsg.assign(keel::format_buf(b, "BootNext clear failed (efi_status=0x{:x})", est));
        return false;
    }

    bool rollbackOtaEfi(keel::String& outMsg) override {
        auto bak = keel::fs_read_file("/boot/EFI/BOOT/BOOTX64.EFI.BAK");
        if (bak.is_err()) {
            outMsg.assign("BOOTX64.EFI.BAK not found");
            return false;
        }
        keel::String peErr;
        if (!cmdeck::shell::ValidatePeEfiBinary(bak.value().as_ref(), 0x8664u, peErr)) {
            outMsg = keel::move(peErr);
            return false;
        }
        const cmdeck::Error we = keel::fs_write_file("/boot/EFI/BOOT/BOOTX64.EFI", bak.value().as_ref());
        if (we.is_err()) {
            outMsg.assign("Failed to write BOOTX64.EFI");
            return false;
        }
        m_dm.sync_storage();
        outMsg.assign("Rolled back BOOTX64.EFI from verified .BAK");
        return true;
    }

    void requestPowerAction(cmdeck::shell::DeckPowerAction act) noexcept override {
        m_power = act;
    }

    bool isHostPreview() const noexcept override { return false; }

    cmdeck::shell::DeckPowerAction pendingPower() const noexcept { return m_power; }

private:
    void pruneExcessExitedProcs() noexcept {
        keel::usize exitedCount = 0u;
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            if (m_procs[i].exited) ++exitedCount;
        }
        if (exitedCount < kMaxRetainedExitedProcs) return;
        keel::usize toDrop = (exitedCount - kMaxRetainedExitedProcs) + 1u;
        keel::usize writeIdx = 0u;
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            if (m_procs[i].exited && toDrop > 0u) {
                --toDrop;
                continue;
            }
            if (writeIdx != i) {
                m_procs[writeIdx] = keel::move(m_procs[i]);
            }
            ++writeIdx;
        }
        m_procs.resize(writeIdx);
    }

    void pollTrackedProcs() noexcept {
        const keel::u64 nowMs = keel::as<keel::u64>(keel::monotonic_ns() / 1000000ULL);
        for (keel::usize i = 0u; i < m_procs.size(); ++i) {
            auto& tp = m_procs[i];
            if (tp.exited || !tp.handle) continue;
            auto tw = cmdeck::process_try_wait(tp.handle);
            if (tw.is_ok() && tw.value().has_value()) {
                tp.exited = true;
                tp.exitCode = *tw.value();
                tp.endMs = nowMs;
                if (auto out_r = cmdeck::process_collect_output(tp.handle); out_r.is_ok()) {
                    tp.stdoutBuf = keel::move(out_r.value().stdout_text);
                    tp.stderrBuf = keel::move(out_r.value().stderr_text);
                }
            }
        }
    }

    cmdeck::DeviceManager& m_dm;
    keel::Array<TrackedProc> m_procs{};
    cmdeck::shell::DeckPowerAction m_power = cmdeck::shell::DeckPowerAction::None;
};

keel::i32 run_selftest(cmdeck::DeviceManager& dm) noexcept {
    keel::println("[CMDECK-SELFTEST] Starting automated verification...");
    if (!dm.is_data_mounted()) {
        keel::println("[CMDECK-SELFTEST] FAIL: /data not mounted");
        return 1;
    }
    if (!dm.is_boot_esp_mounted()) {
        keel::println("[CMDECK-SELFTEST] FAIL: /boot ESP not mounted");
        return 2;
    }
    if (cmdeck::drv_loaded_count() < 1u || dm.query_service("diag.drv.version") == nullptr) {
        keel::println("[CMDECK-SELFTEST] FAIL: diag.drv not loaded/initialized (count={})",
                      cmdeck::drv_loaded_count());
        return 3;
    }
    keel::StringRef argv_buf[1] = {"/data/apps/hello.app"};
    auto sp = cmdeck::process_spawn_file("/data/apps/hello.app", keel::ArrayRef<keel::StringRef>(argv_buf, 1u));
    if (sp.is_err()) {
        keel::println("[CMDECK-SELFTEST] FAIL: spawn hello.app code={}", keel::as<keel::i32>(sp.error().code));
        return 4;
    }
    void* ph = sp.value();
    auto wr = cmdeck::process_wait_for_ms(ph, 5000u);
    auto out_r = cmdeck::process_collect_output(ph);
    cmdeck::process_close_handle(ph);
    if (wr.is_err() || wr.value() != 0 || out_r.is_err()) {
        keel::println("[CMDECK-SELFTEST] FAIL: hello.app exit={}", wr.is_ok() ? wr.value() : -999);
        return 5;
    }
    keel::println("[CMDECK-SELFTEST] hello.app stdout: {}", out_r.value().stdout_text.as_ref());
    if (out_r.value().stdout_text.as_ref().find("Hello from cmdeck Ring-3 hello.app!") == keel::kInvalidIndex) {
        keel::println("[CMDECK-SELFTEST] FAIL: unexpected hello.app stdout");
        return 6;
    }
    const auto bn0 = cmdeck::query_boot_next_status();
    if (bn0.supported && bn0.has_boot_current) {
        keel::u64 est = 0u;
        if (cmdeck::arm_boot_next_self(&est).is_err()) {
            keel::println("[CMDECK-SELFTEST] FAIL: arm_boot_next_self efi_status=0x{:x}", est);
            return 7;
        }
        const auto bn1 = cmdeck::query_boot_next_status();
        if (!bn1.has_boot_next || bn1.boot_next != bn0.boot_current) {
            keel::println("[CMDECK-SELFTEST] FAIL: BootNext readback mismatch armed={} got=0x{:04x} want=0x{:04x}",
                          bn1.has_boot_next ? "yes" : "no", bn1.boot_next, bn0.boot_current);
            return 8;
        }
        if (cmdeck::clear_boot_next(&est).is_err()) {
            keel::println("[CMDECK-SELFTEST] FAIL: clear_boot_next efi_status=0x{:x}", est);
            return 9;
        }
        const auto bn2 = cmdeck::query_boot_next_status();
        if (bn2.has_boot_next) {
            keel::println("[CMDECK-SELFTEST] FAIL: BootNext still present after clear");
            return 10;
        }
        keel::println("[CMDECK-SELFTEST] UEFI Runtime BootNext round-trip OK (BootCurrent=0x{:04x})",
                      bn0.boot_current);
    }
    keel::println("[CMDECK-SELFTEST] ALL CHECKS PASSED");
    return 0;
}

struct ShellMainCtx {
    cmdeck::PageBitmapAllocator* phys_pages = nullptr;
    const cmdeck::FramebufferInfo* fb = nullptr;
    keel::i32 rc = 1;
};

void run_cmdeck_os(ShellMainCtx& ctx) noexcept {
    if (!ctx.phys_pages) {
        ctx.rc = 1;
        return;
    }
    auto dm = keel::make_unique<cmdeck::DeviceManager>();
    if (!dm) {
        ctx.rc = 1;
        return;
    }

    cmdeck::drivers::register_boot_drivers();

    const keel::StringRef cmdline = cmdeck::boot_cmdline();
    cmdeck::DeviceManagerConfig cfg{};
    cfg.map_framebuffer = true;
    cfg.init_3d_gles3 = true;
    cfg.init_input = true;
    cfg.mount_data_vfs = true;
    cfg.autoload_drivers = true;
    cfg.format_blank_data_disk = (cmdline.find("format_blank_data=1") != keel::kInvalidIndex);
    cfg.init_network = false;

    keel::discard(dm->init(*ctx.phys_pages, ctx.fb, cfg));
    g_dmRef = dm.get();
    cmdeck::shell::SetActiveDeviceManager(dm.get());
    cmdeck::shell::SetActiveTtyIndex(2u);
    cmdeck::shell::SetTtySwitchCallback(&on_tty_switch);
    cmdeck::shell::SetTtyKeyEventCallback(&on_tty_key);

    if (cmdline.find("selftest=1") != keel::kInvalidIndex) {
        ctx.rc = run_selftest(*dm);
        dm->sync_storage();
        cmdeck::shell::SetActiveDeviceManager(nullptr);
        g_dmRef = nullptr;
        dm->shutdown();
        return;
    }

    register_cmdeck_platform();

    cmdeck::shell::CmdeckRemoteServer remote{};
    if (cmdline.find("net=0") == keel::kInvalidIndex) {
        dm->start_network_async(cmdline, 2500u);
        keel::discard(remote.Start(*dm, "cmdeck", cmdeck::shell::CmdeckRemoteServer::kDefaultPort));
    }
    dm->write_boot_diagnostics("cmdeck", "SwCanvas");

    BareDeckBackend backend(*dm);
    cmdeck::shell::DeckWorkbench workbench(backend);

    guikit::MainWindowConfig wcfg{};
    wcfg.title = "cmdeck OS v0.2";
    wcfg.width = 1280;
    wcfg.height = 800;
    wcfg.highDpi = true;
    wcfg.vsync = true;
    wcfg.reactiveMode = false;
    guikit::MainWindow win(wcfg);
    g_mainWinRef = &win;
    remote.BindMainWindow(&win);

    ctx.rc = win.Run([&](guikit::Context& ui) {
        if (cmdeck::shell::GetActiveTtyIndex() == 1u) {
            g_tty1Log.pumpLogs();
            return;
        }
        workbench.Render(ui, &win);
        if (backend.pendingPower() != cmdeck::shell::DeckPowerAction::None) {
            win.Close();
        }
    });

    remote.BindMainWindow(nullptr);
    g_mainWinRef = nullptr;
    remote.Stop();
    dm->flush_boot_log();
    dm->sync_storage();
    cmdeck::shell::SetActiveDeviceManager(nullptr);
    g_dmRef = nullptr;
    dm->shutdown();

    switch (backend.pendingPower()) {
        case cmdeck::shell::DeckPowerAction::RebootSelf: cmdeck::system_reboot_to_self(); break;
        case cmdeck::shell::DeckPowerAction::RebootHost: cmdeck::system_reboot_to_host(); break;
        case cmdeck::shell::DeckPowerAction::PowerOff:   cmdeck::system_power_off(); break;
        default: break;
    }
}

void shell_thread_entry(void* arg) noexcept {
    if (auto* ctx = static_cast<ShellMainCtx*>(arg)) {
        run_cmdeck_os(*ctx);
    }
}

} // namespace

extern "C" keel::i32 bare_kernel_main(
    cmdeck::PageBitmapAllocator& phys_pages,
    const cmdeck::FramebufferInfo* fb
) noexcept {
    ShellMainCtx ctx{};
    ctx.phys_pages = &phys_pages;
    ctx.fb = fb;
    if (cmdeck::sched_is_active()) {
        cmdeck::SchedThreadOptions opts{};
        opts.name = "cmdeck_shell";
        opts.stack_pages = kMainThreadStackPages;
        opts.priority = cmdeck::SchedPriority::Normal;
        opts.cpu_affinity_mask = (cmdeck::online_cpu_count() > 1u) ? keel::u64{1u} : keel::u64{0u};
        auto sp = cmdeck::sched_spawn_thread_ex(&shell_thread_entry, &ctx, opts);
        if (sp.is_ok()) {
            const keel::Error je = cmdeck::sched_join_thread(sp.value());
            if (je.is_err()) ctx.rc = 1;
        } else {
            run_cmdeck_os(ctx);
        }
    } else {
        run_cmdeck_os(ctx);
    }
    return ctx.rc;
}

#endif // KEEL_FREESTANDING
