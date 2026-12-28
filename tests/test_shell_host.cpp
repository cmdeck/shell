#include "cmdeck/shell/command_engine.hpp"
#include "cmdeck/shell/input_keymap.hpp"
#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/shell/wc_presenter.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/format.h"

namespace {

keel::Array<keel::u8> make_fake_pe(keel::u16 machine, keel::usize size = 4096u) {
    keel::Array<keel::u8> buf;
    buf.resize(size, 0u);
    if (size >= 0x100u) {
        buf[0] = 'M';
        buf[1] = 'Z';
        buf[0x3Cu] = 0x80u;
        buf[0x80u] = 'P';
        buf[0x81u] = 'E';
        buf[0x82u] = 0u;
        buf[0x83u] = 0u;
        buf[0x84u] = keel::as<keel::u8>(machine & 0xFFu);
        buf[0x85u] = keel::as<keel::u8>((machine >> 8u) & 0xFFu);
    }
    return buf;
}

} // namespace

keel::i32 main() {
    using namespace cmdeck::shell;
    using guikit::Key;
    keel::u32 passed = 0u;
    keel::u32 failed = 0u;
    auto check = [&](bool cond, const char* name) {
        if (cond) ++passed;
        else { ++failed; keel::println("[FAIL] {}", name); }
    };

    const auto helpRes = execute_shell_command(nullptr, "help");
    check(helpRes.ok && helpRes.output.as_ref().find("loaddrv") != keel::kInvalidIndex, "shell.help");
    check(!execute_shell_command(nullptr, "lsmod").ok, "shell.lsmod_rejected");
    check(!execute_shell_command(nullptr, "insmod diag.drv").ok, "shell.insmod_rejected");
    check(execute_shell_command(nullptr, "clear").request_clear, "shell.clear_flag");
    check(execute_shell_command(nullptr, "dmesg").ok, "shell.dmesg_ok");
    check(execute_shell_command(nullptr, "bootwin").request_reboot_host, "shell.bootwin_flag");
    check(execute_shell_command(nullptr, "bootnext").ok, "shell.bootnext_ok");

    const auto unameRes = execute_shell_command(nullptr, "uname");
    check(unameRes.ok && unameRes.output.as_ref().find("*.drv") != keel::kInvalidIndex, "shell.uname");

    const auto nkRes = execute_shell_command(nullptr, "run /data/scripts/welcome.nk");
    check(nkRes.ok && nkRes.output.as_ref().find("NumKit") != keel::kInvalidIndex, "shell.nk_recognized");

    const auto rebRes = execute_shell_command(nullptr, "reboot");
    check(rebRes.ok && rebRes.request_reboot, "shell.reboot_flag");

    check(BareInputTranslator::MapUsbHidUsageToKey(0x04u) == Key::A, "keymap.usb_a");
    check(BareInputTranslator::MapPs2ScancodeToKey(0x1Eu, false) == Key::A, "keymap.ps2_a");

    // Multi-arch PE32+ EFI validation checks.
    keel::String peErr;
    const auto peX64 = make_fake_pe(0x8664u);
    const auto peAa64 = make_fake_pe(0xAA64u);
    const auto peRv64 = make_fake_pe(0x5064u);
    const auto peLa64 = make_fake_pe(0x6264u);
    const auto peSmall = make_fake_pe(0x8664u, 512u);
    keel::Array<keel::u8> peBadMz;
    peBadMz.resize(4096u, 0u);
    check(ValidatePeEfiBinary(peX64.as_ref(), 0x8664u, peErr), "ota.pe_valid_x64");
    check(ValidatePeEfiBinary(peAa64.as_ref(), 0xAA64u, peErr), "ota.pe_valid_aa64");
    check(ValidatePeEfiBinary(peRv64.as_ref(), 0x5064u, peErr), "ota.pe_valid_rv64");
    check(ValidatePeEfiBinary(peLa64.as_ref(), 0x6264u, peErr), "ota.pe_valid_la64");
    check(!ValidatePeEfiBinary(peX64.as_ref(), 0xAA64u, peErr), "ota.pe_reject_wrong_machine");
    check(!ValidatePeEfiBinary(peSmall.as_ref(), 0x8664u, peErr), "ota.pe_reject_truncated");
    check(!ValidatePeEfiBinary(peBadMz.as_ref(), 0x8664u, peErr), "ota.pe_reject_bad_mz");

    keel::println("cmdeck test_shell_host: passed={} failed={}", passed, failed);
    return (failed == 0u) ? 0 : 1;
}
