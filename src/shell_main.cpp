#include "cmdeck/abi/extensions.h"
#include "cmdeck/shell/command_engine.hpp"

#if defined(KEEL_FREESTANDING)

#include "cmdeck/drivers/boot_drivers.h"
#include "cmdeck/kernel/arch.h"
#include "cmdeck/kernel/console_log.h"
#include "cmdeck/kernel/device_manager.h"
#include "cmdeck/kernel/fb_console.h"
#include "cmdeck/kernel/fb_console_font.h"
#include "cmdeck/kernel/framebuffer.h"
#include "cmdeck/kernel/kmod.h"
#include "cmdeck/kernel/laptop_power.h"
#include "cmdeck/kernel/page_alloc.h"
#include "cmdeck/kernel/process.h"
#include "cmdeck/kernel/sched.h"
#include "cmdeck/kernel/vfs.h"
#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/shell/ring0_platform_window.hpp"
#include "guikit/guikit.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/sw.hpp"
#include "keel/atomic.h"
#include "keel/format.h"
#include "keel/smart_ptr.h"
#include "keel/static_array.h"
#include "keel/string.h"

namespace {

constexpr keel::usize kMainThreadStackPages = 512u; // 2 MiB MMU-guarded stack

cmdeck::FramebufferConsole g_tty1Console{};
cmdeck::DeviceManager* g_dmRef = nullptr;
guikit::MainWindow* g_mainWinRef = nullptr;

char key_to_tty_ascii(guikit::Key key, bool shift) noexcept {
    using guikit::Key;
    const keel::u16 kv = keel::as<keel::u16>(key);
    const keel::u16 aVal = keel::as<keel::u16>(Key::A);
    const keel::u16 zVal = keel::as<keel::u16>(Key::Z);
    if (kv >= aVal && kv <= zVal) {
        const char base = shift ? 'A' : 'a';
        return keel::as<char>(base + keel::as<char>(kv - aVal));
    }
    switch (key) {
        case Key::Digit0: return shift ? ')' : '0';
        case Key::Digit1: return shift ? '!' : '1';
        case Key::Digit2: return shift ? '@' : '2';
        case Key::Digit3: return shift ? '#' : '3';
        case Key::Digit4: return shift ? '$' : '4';
        case Key::Digit5: return shift ? '%' : '5';
        case Key::Digit6: return shift ? '^' : '6';
        case Key::Digit7: return shift ? '&' : '7';
        case Key::Digit8: return shift ? '*' : '8';
        case Key::Digit9: return shift ? '(' : '9';
        case Key::Space: return ' ';
        case Key::Minus: return shift ? '_' : '-';
        case Key::Equal: return shift ? '+' : '=';
        case Key::LeftBracket: return shift ? '{' : '[';
        case Key::RightBracket: return shift ? '}' : ']';
        case Key::Backslash: return shift ? '|' : '\\';
        case Key::Semicolon: return shift ? ':' : ';';
        case Key::Apostrophe: return shift ? '"' : '\'';
        case Key::Grave: return shift ? '~' : '`';
        case Key::Comma: return shift ? '<' : ',';
        case Key::Period: return shift ? '>' : '.';
        case Key::Slash: return shift ? '?' : '/';
        case Key::Numpad0: return '0';
        case Key::Numpad1: return '1';
        case Key::Numpad2: return '2';
        case Key::Numpad3: return '3';
        case Key::Numpad4: return '4';
        case Key::Numpad5: return '5';
        case Key::Numpad6: return '6';
        case Key::Numpad7: return '7';
        case Key::Numpad8: return '8';
        case Key::Numpad9: return '9';
        case Key::NumpadAdd: return '+';
        case Key::NumpadSubtract: return '-';
        case Key::NumpadMultiply: return '*';
        case Key::NumpadDivide: return '/';
        case Key::NumpadDecimal: return '.';
        default: return '\0';
    }
}

struct Tty1QueuedKey {
    guikit::Key key = guikit::Key::None;
    guikit::KeyModifiers mods{};
};

struct Tty1ShellState {
    static constexpr keel::usize kKeyCap = 64u;
    static constexpr keel::usize kHistCap = 8u;

    cmdeck::IrqSpinLock keyLock{};
    keel::StaticArray<Tty1QueuedKey, kKeyCap> keyRing{};
    keel::usize keyHead = 0u;
    keel::usize keyCount = 0u;

    keel::u64 lastLogSeq = 0u;
    keel::String line{};
    keel::StaticArray<keel::FixedString<128>, kHistCap> history{};
    keel::usize histCount = 0u;
    keel::usize histPos = 0u;
    bool bannerDrawn = false;

    void enqueueKey(guikit::Key key, guikit::KeyModifiers mods) noexcept {
        cmdeck::IrqSpinLockGuard guard(keyLock);
        if (keyCount >= kKeyCap) return;
        const keel::usize tail = (keyHead + keyCount) % kKeyCap;
        keyRing[tail] = Tty1QueuedKey{key, mods};
        ++keyCount;
    }

    bool popKey(Tty1QueuedKey& out) noexcept {
        cmdeck::IrqSpinLockGuard guard(keyLock);
        if (keyCount == 0u) return false;
        out = keyRing[keyHead];
        keyHead = (keyHead + 1u) % kKeyCap;
        --keyCount;
        return true;
    }

    void resetScreen() noexcept {
        if (!g_tty1Console.is_initialized()) return;
        g_tty1Console.clear();
        g_tty1Console.write("=== cmdeck TTY1 Console (Ctrl+Alt+F2 -> GUI Deck | help for commands) ===\n");
        g_tty1Console.write("cmdeck# ");
        g_tty1Console.write(line.as_ref());
        bannerDrawn = true;
    }

    void redrawPromptLine() noexcept {
        g_tty1Console.write("\r\x1b[2Kcmdeck# ");
        g_tty1Console.write(line.as_ref());
    }

    template <typename StateT>
    void pumpLogsAndKeys(cmdeck::DeviceManager& dm, StateT& uiState) noexcept {
        if (!g_tty1Console.is_initialized()) return;
        if (!bannerDrawn) {
            resetScreen();
        }

        // Stream newly appended kernel console_log bytes without clobbering user input.
        char logBuf[1024]{};
        keel::u64 startSeq = 0u;
        keel::u64 nextSeq = 0u;
        const keel::usize got = cmdeck::console_log_read_since(
            lastLogSeq, keel::MutArrayRef<char>(logBuf, sizeof(logBuf)), startSeq, nextSeq
        );
        if (got > 0u) {
            lastLogSeq = nextSeq;
            g_tty1Console.write("\r\x1b[2K");
            g_tty1Console.write(keel::StringRef(logBuf, got));
            if (logBuf[got - 1u] != '\n') g_tty1Console.write("\n");
            g_tty1Console.write("cmdeck# ");
            g_tty1Console.write(line.as_ref());
        }

        Tty1QueuedKey qk{};
        while (popKey(qk)) {
            if (qk.mods.ctrl && qk.key == guikit::Key::L) {
                resetScreen();
                continue;
            }
            if (qk.mods.ctrl && qk.key == guikit::Key::C) {
                line.clear();
                g_tty1Console.write("^C\ncmdeck# ");
                continue;
            }
            if (qk.key == guikit::Key::Enter || qk.key == guikit::Key::NumpadEnter) {
                g_tty1Console.write("\n");
                if (!line.empty()) {
                    const keel::usize slot = histCount % kHistCap;
                    history[slot].assign(line.as_ref());
                    ++histCount;
                    histPos = histCount;
                    const auto sr = cmdeck::shell::execute_shell_command(&dm, line.as_ref());
                    uiState.consoleOut.append("cmdeck> ");
                    uiState.consoleOut.append(line.as_ref());
                    uiState.consoleOut.push_back('\n');
                    uiState.consoleOut.append(sr.output.as_ref());
                    if (uiState.consoleOut.size() > 8192u) {
                        const keel::usize drop = uiState.consoleOut.size() - 6144u;
                        keel::String trimmed = keel::String::from(uiState.consoleOut.as_ref().substr(drop));
                        uiState.consoleOut = keel::move(trimmed);
                    }
                    if (!sr.output.empty()) {
                        g_tty1Console.write(sr.output.as_ref());
                        if (sr.output.back() != '\n') g_tty1Console.write("\n");
                    }
                    if (sr.request_reboot) uiState.pendingReboot = true;
                    if (sr.request_poweroff) uiState.pendingPoweroff = true;
                }
                line.clear();
                g_tty1Console.write("cmdeck# ");
                continue;
            }
            if (qk.key == guikit::Key::Backspace) {
                if (!line.empty()) {
                    line.pop_back();
                    g_tty1Console.write("\b \b");
                }
                continue;
            }
            if (qk.key == guikit::Key::Up) {
                const keel::usize minPos = (histCount > kHistCap) ? (histCount - kHistCap) : 0u;
                if (histPos > minPos) {
                    --histPos;
                    line.assign(history[histPos % kHistCap].as_ref());
                    redrawPromptLine();
                }
                continue;
            }
            if (qk.key == guikit::Key::Down) {
                if (histPos < histCount) {
                    ++histPos;
                    if (histPos == histCount) {
                        line.clear();
                    } else {
                        line.assign(history[histPos % kHistCap].as_ref());
                    }
                    redrawPromptLine();
                }
                continue;
            }
            const char ch = key_to_tty_ascii(qk.key, qk.mods.shift);
            if (ch != '\0' && line.size() < 127u) {
                line.push_back(ch);
                g_tty1Console.write(keel::StringRef(&ch, 1u));
            }
        }
        g_tty1Console.flush();
    }
};

Tty1ShellState g_tty1Shell{};

void init_tty1_console(cmdeck::DeviceManager& dm) noexcept {
    if (!dm.has_framebuffer() || g_tty1Console.is_initialized()) return;
    auto font_r = cmdeck::build_builtin_ttf_glyph_atlas(16.0f);
    if (font_r.is_ok()) {
        keel::discard(g_tty1Console.init(dm.framebuffer_info(), dm.vram_wc(), keel::move(font_r.value())));
    }
}

void on_tty_key(guikit::Key key, guikit::KeyModifiers mods, bool pressed) noexcept {
    if (!pressed) return;
    g_tty1Shell.enqueueKey(key, mods);
}

void on_tty_switch(keel::u32 ttyIndex) noexcept {
    if (ttyIndex != 1u && ttyIndex != 2u) return;
    if (ttyIndex == 1u && g_dmRef) {
        init_tty1_console(*g_dmRef);
        g_tty1Shell.bannerDrawn = false;
        g_tty1Shell.resetScreen();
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

struct DeckUiState {
    cmdeck::DeviceManager* dm = nullptr;
    cmdeck::shell::CmdeckRemoteServer* remote = nullptr;
    keel::String cmdInput{};
    keel::String consoleOut{};
    bool pendingReboot = false;
    bool pendingPoweroff = false;

    void runCmd(keel::StringRef cmd) {
        if (cmd.empty()) return;
        consoleOut.append("cmdeck> ");
        consoleOut.append(cmd);
        consoleOut.push_back('\n');
        const auto sr = cmdeck::shell::execute_shell_command(dm, cmd);
        consoleOut.append(sr.output.as_ref());
        if (consoleOut.size() > 8192u) {
            const keel::usize drop = consoleOut.size() - 6144u;
            keel::String trimmed = keel::String::from(consoleOut.as_ref().substr(drop));
            consoleOut = keel::move(trimmed);
        }
        if (sr.request_reboot) pendingReboot = true;
        if (sr.request_poweroff) pendingPoweroff = true;
    }
};

void render_deck_ui(guikit::Context& ui, DeckUiState& st) {
    using namespace guikit;
    auto& dm = *st.dm;
    char buf[192]{};

    auto root = Column(ui, ColumnOptions{.gap = 10.0f, .padding = Padding::All(14.0f)});

    // Header
    {
        auto hdr = Row(ui, RowOptions{.gap = 10.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Heading(ui, HeadingOptions{.label = "cmdeck OS v0.1", .level = HeadingLevel::H1, .width = AxisSize::Fit()});
        Tag(ui, "x86_64", TagOptions{.variant = UiVariant::Primary});
        Tag(ui, dm.is_boot_esp_mounted() ? "/boot: RW" : "/boot: OFF",
            TagOptions{.variant = dm.is_boot_esp_mounted() ? UiVariant::Success : UiVariant::Warning});
        Tag(ui, dm.is_data_mounted() ? "/data: RW" : "/data: OFF",
            TagOptions{.variant = dm.is_data_mounted() ? UiVariant::Success : UiVariant::Warning});
        Spacer(ui);
        Text(ui, "Ctrl+Alt+F1: TTY1  |  *.kmod / *.app / *.nk");
    }

    Separator(ui);

    // Disks & Write-Protect status
    Heading(ui, HeadingOptions{.label = "Storage & Write-Protection", .level = HeadingLevel::H3});
    if (dm.disk_count() == 0u) {
        Text(ui, "No block devices registered.");
    } else {
        for (keel::usize i = 0u; i < dm.disk_count(); ++i) {
            if (const auto* d = dm.disk_info(i)) {
                auto dr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                Text(ui, keel::format_buf(buf, "[{}] {}  {} blocks ({} B)",
                                          i, d->name.as_ref(), d->block_count, d->block_size));
                Tag(ui, d->removable ? "REMOVABLE" : "FIXED SSD");
                Tag(ui, d->write_protected ? "WRITE-PROTECTED" : "READ-WRITE",
                    TagOptions{.variant = d->write_protected ? UiVariant::Warning : UiVariant::Success});
            }
        }
    }

    // Loaded kernel modules & USB summary
    {
        auto sum = Row(ui, RowOptions{.gap = 16.0f, .height = AxisSize::Fit()});
        keel::StaticArray<cmdeck::KmodModuleInfo, 16> mods{};
        const keel::usize nm = cmdeck::kmod_list_modules(mods.as_mut_ref());
        Text(ui, keel::format_buf(buf, "Signed .kmod loaded: {}", nm));

        keel::StaticArray<cmdeck::UsbDeviceTelemetry, 32> usb{};
        keel::u64 irqs = 0u;
        const keel::usize nu = dm.usb_devices(usb.as_mut_ref(), irqs);
        Text(ui, keel::format_buf(buf, "USB devices: {} (xHCI IRQs: {})", nu, irqs));

        const auto tel = dm.laptop_telemetry();
        Text(ui, keel::format_buf(buf, "CPU TEMP: {} C", tel.cpu_temp_c));
    }

    Separator(ui);

    // Quick Action Bar
    {
        auto acts = Row(ui, RowOptions{.gap = 8.0f, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "mounts"}).clicked) st.runCmd("mounts");
        if (Button(ui, ButtonOptions{.text = "lsusb"}).clicked) st.runCmd("lsusb");
        if (Button(ui, ButtonOptions{.text = "lspci"}).clicked) st.runCmd("lspci");
        if (Button(ui, ButtonOptions{.text = "lsmod"}).clicked) st.runCmd("lsmod");
        if (Button(ui, ButtonOptions{.text = "ls /data/apps"}).clicked) st.runCmd("ls /data/apps");
        if (Button(ui, ButtonOptions{.text = "run hello"}).clicked) st.runCmd("run hello");
        if (Button(ui, ButtonOptions{.text = "ip"}).clicked) st.runCmd("ip");
    }

    // Interactive Command Bar
    {
        auto cmdRow = Row(ui, RowOptions{.gap = 8.0f, .height = AxisSize::Fit()});
        const auto inp = InputField(ui, st.cmdInput,
                                    InputFieldOptions{.placeholder = "Enter shell command (help, run hello, insmod ...)"});
        if (Button(ui, ButtonOptions{.text = "Exec", .variant = UiVariant::Primary}).clicked || inp.submitted) {
            keel::String copy = keel::String::from(st.cmdInput.as_ref());
            st.cmdInput.clear();
            st.runCmd(copy.as_ref());
        }
    }

    // Console output
    Text(ui, st.consoleOut.as_ref(), TextOptions{.role = TextRole::BodySmall});

    Spacer(ui);
    Separator(ui);

    // Status bar
    const auto netSum = dm.network_endpoint_summary(cmdeck::shell::CmdeckRemoteServer::kDefaultPort);
    Text(ui, keel::format_buf(buf, "GPU: {}  |  NET: {}  |  PCIe: {}",
                              dm.active_gpu_name(), netSum.as_ref(), dm.pcie_device_count()));
}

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
    if (cmdeck::kmod_loaded_count() < 1u || dm.query_service("diag.kmod.version") == nullptr) {
        keel::println("[CMDECK-SELFTEST] FAIL: diag.kmod not loaded/initialized (count={})",
                      cmdeck::kmod_loaded_count());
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
    cfg.autoload_kmods = true;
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

    DeckUiState state{};
    state.dm = dm.get();
    state.remote = &remote;
    state.consoleOut.assign("cmdeck OS v0.1 ready. Type 'help' or click a quick command.\n");

    guikit::MainWindowConfig wcfg{};
    wcfg.title = "cmdeck OS v0.1";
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
            g_tty1Shell.pumpLogsAndKeys(*dm, state);
            if (state.pendingReboot || state.pendingPoweroff) {
                win.Close();
            }
            return;
        }
        render_deck_ui(ui, state);
        if (state.pendingReboot || state.pendingPoweroff) {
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

    if (state.pendingReboot) {
        cmdeck::system_reboot();
    } else if (state.pendingPoweroff) {
        cmdeck::system_power_off();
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
