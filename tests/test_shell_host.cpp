#include "cmdeck/shell/deck_workbench.hpp"
#include "cmdeck/shell/input_keymap.hpp"
#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/shell/wc_presenter.hpp"
#if defined(CMDECK_SHELL_HAS_NK)
#include "cmdeck/shell/nk_session_host.hpp"
#endif
#include "keel/array.h"
#include "keel/core.h"
#include "keel/format.h"
#include "keel/fs.h"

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

    // Shortcuts persistence round-trip & defaults.
    keel::Array<DeckShortcut> defaults;
    BuildDefaultShortcuts(defaults);
    check(defaults.size() >= 4u, "shortcuts.defaults_nonempty");
    const keel::String ser = SerializeShortcutsConfig(defaults.as_ref());
    keel::Array<DeckShortcut> parsed;
    ParseShortcutsConfig(ser.as_ref(), parsed);
    check(parsed.size() == defaults.size(), "shortcuts.roundtrip_count");
    check(parsed[0].title.as_ref() == defaults[0].title.as_ref(), "shortcuts.roundtrip_title");
    check(parsed[0].target.as_ref() == defaults[0].target.as_ref(), "shortcuts.roundtrip_target");

    // Monogram & PCIe class helpers.
    check(MakeAppMonogram("Spectrum Monitor").as_ref() == "SM", "workbench.monogram_sm");
    check(ClassifyPcieClass(0x01u, 0x08u) == "NVMe Storage", "workbench.pcie_nvme");
    check(ClassifyPcieClass(0x02u, 0x00u) == "Ethernet NIC", "workbench.pcie_nic");

    // Binary hex vs text preview helper.
    const keel::StringRef sampleTxt = "hello cmdeck";
    const keel::String pvTxt = FormatPreviewTextOrHex(
        keel::ByteRef(reinterpret_cast<const keel::u8*>(sampleTxt.data()), sampleTxt.size()));
    check(pvTxt.as_ref() == sampleTxt, "preview.text");
    const keel::u8 binSample[4] = {0x7Fu, 'E', 'L', 'F'};
    const keel::String pvBin = FormatPreviewTextOrHex(keel::ByteRef(binSample, 4u));
    check(pvBin.as_ref().find("7f 45 4c 46") != keel::kInvalidIndex, "preview.hex");

    // Keymap checks.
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

#if defined(CMDECK_SHELL_HAS_NK)
    auto tmpDir = keel::fs_create_temp_dir("cmdeck_nk_test_");
    if (tmpDir.is_ok()) {
        struct TestOsProvider final : INkOsProvider {
            keel::Optional<keel::i32> temp = 42;
            keel::String uname() const override { return keel::String::from("cmdeck-test-os"); }
            keel::Optional<keel::i32> cpuTempC() const noexcept override { return temp; }
        };
        TestOsProvider osProv;
        NkSessionHost nk(tmpDir.value().as_ref(), osProv);

        const keel::String pkgDir = keel::path_join(tmpDir.value().as_ref(), "data/numkit/packages/deck_test_pkg");
        keel::discard(keel::fs_create_dirs(pkgDir.as_ref()));
        keel::discard(keel::fs_write_text(
            keel::path_join(pkgDir.as_ref(), "mod.nk").as_ref(),
            "pub greet = fn() str { return \"hello-from-pkg\"; }\n"));

        keel::String out;
        bool isErr = false;
        keel::u64 appId = 0u;
        check(nk.evalReplLine("x = 21", out, isErr, appId) && !isErr, "nk.repl_assign_x");
        check(nk.evalReplLine("x * 2", out, isErr, appId) && !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "nk.repl_persists_x");
        check(nk.evalReplLine("x = \"ok\"", out, isErr, appId) && !isErr && out.as_ref().find("ok") != keel::kInvalidIndex,
              "nk.repl_retype_x");
        check(nk.evalReplLine("Pt = struct { a: f64; b: f64; sum = fn(self) f64 { return self.a + self.b; } }", out, isErr, appId) && !isErr,
              "nk.repl_define_struct");
        check(nk.evalReplLine("p = Pt(10.0, 32.0)", out, isErr, appId) && !isErr, "nk.repl_construct_struct");
        check(nk.evalReplLine("p.sum()", out, isErr, appId) && !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "nk.repl_struct_method");
        check(nk.evalReplLine("os = use(\"os\")", out, isErr, appId) && !isErr, "nk.repl_use_os");
        check(nk.evalReplLine("os.uname()", out, isErr, appId) && !isErr && out.as_ref().find("cmdeck-test-os") != keel::kInvalidIndex,
              "nk.repl_os_uname");
        check(nk.evalReplLine("os.cpuTempC()", out, isErr, appId) && !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "nk.repl_os_temp");
        osProv.temp = keel::kNullOpt;
        check(nk.evalReplLine("os.cpuTempC() == none", out, isErr, appId) && !isErr && out.as_ref().find("true") != keel::kInvalidIndex,
              "nk.repl_os_temp_none");
        check(nk.evalReplLine("mem = os.memory()", out, isErr, appId) && !isErr, "nk.repl_os_memory_struct");
        check(nk.evalReplLine("mem.totalMib >= 0", out, isErr, appId) && !isErr && out.as_ref().find("true") != keel::kInvalidIndex,
              "nk.repl_os_memory_field");
        check(nk.evalReplLine("net = os.network()", out, isErr, appId) && !isErr, "nk.repl_os_network_struct");
        check(nk.evalReplLine("net.up == false", out, isErr, appId) && !isErr && out.as_ref().find("true") != keel::kInvalidIndex,
              "nk.repl_os_network_field");
        check(nk.evalReplLine("os.kill(.pid = 101)", out, isErr, appId) && !isErr, "nk.repl_os_named_arg");
        check(!nk.evalReplLine("os.kill(.bad = 101)", out, isErr, appId) && isErr, "nk.repl_os_unknown_named_arg");
        check(!nk.evalReplLine("os.kill(\"bad\")", out, isErr, appId) && isErr, "nk.repl_os_static_typecheck");
        check(NkSessionHost::isIncompleteInput("add2 = fn(x: i64) i64 {"), "nk.repl_incomplete_open_brace");
        check(!NkSessionHost::isIncompleteInput("add2 = fn(x: i64) i64 { return x + 2; }"), "nk.repl_complete_fn");
        check(nk.evalReplLine("d = use(\"deck_test_pkg\")", out, isErr, appId) && !isErr, "nk.repl_use_pkg");
        check(nk.evalReplLine("d.greet()", out, isErr, appId) && !isErr && out.as_ref().find("hello-from-pkg") != keel::kInvalidIndex,
              "nk.repl_pkg_call");
        nk.resetRepl();
        check(!nk.evalReplLine("x + 1", out, isErr, appId) && isErr, "nk.repl_reset_clears_vars");
        keel::discard(keel::fs_remove_all(tmpDir.value().as_ref()));
    } else {
        check(false, "nk.temp_dir");
    }
#endif

    keel::println("cmdeck test_shell_host: passed={} failed={}", passed, failed);
    return (failed == 0u) ? 0 : 1;
}
