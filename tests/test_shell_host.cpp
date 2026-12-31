#include "cmdeck/shell/deck_workbench.hpp"
#include "cmdeck/shell/input_keymap.hpp"
#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/shell/wc_presenter.hpp"
#include "guikit/sw.hpp"
#if defined(CMDECK_SHELL_HAS_M)
#include "cmdeck/shell/m_session_host.hpp"
#include "keel/ipc.h"
#endif
#include "keel/array.h"
#include "keel/core.h"
#include "keel/exception.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/time.h"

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
    check(MakeAppMonogram("Signal Monitor").as_ref() == "SM", "workbench.monogram_sm");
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

    // Terminal session ordinal reuse, symmetric persistence across restarts, and legacy stale-tab pruning.
    {
        struct MockCfgBackend final : IDeckSystemBackend {
            keel::String uiCfg{};
            keel::String shortcutsCfg{};
            keel::String mHistoryCfg{};
            keel::u64 nextSid = 2u;

            keel::Error listDir(keel::StringRef, keel::Array<DeckDirEntry>& out) override { out.clear(); return keel::Error::ok(); }
            keel::Error readTextPreview(keel::StringRef, keel::usize, keel::String& out) override { out.clear(); return keel::Error::ok(); }
            keel::Error readEditableText(keel::StringRef, keel::usize, keel::String& out, bool& bin) override { out.clear(); bin = false; return keel::Error::ok(); }
            keel::Error readTextConfig(keel::StringRef p, keel::String& out) override {
                if (p == "/data/etc/ui.cfg" && !uiCfg.empty()) { out = uiCfg.clone(); return keel::Error::ok(); }
                if (p == "/data/etc/shortcuts.cfg" && !shortcutsCfg.empty()) { out = shortcutsCfg.clone(); return keel::Error::ok(); }
                if (p == "/data/etc/m_history.cfg" && !mHistoryCfg.empty()) { out = mHistoryCfg.clone(); return keel::Error::ok(); }
                return keel::Error{keel::ErrorCode::NotFound, 0};
            }
            keel::Error writeTextConfig(keel::StringRef p, keel::StringRef c) override {
                if (p == "/data/etc/ui.cfg") uiCfg = keel::String::from(c);
                else if (p == "/data/etc/shortcuts.cfg") shortcutsCfg = keel::String::from(c);
                else if (p == "/data/etc/m_history.cfg") mHistoryCfg = keel::String::from(c);
                return keel::Error::ok();
            }
            keel::Error makeDir(keel::StringRef) override { return keel::Error::ok(); }
            keel::Error removePath(keel::StringRef) override { return keel::Error::ok(); }
            keel::Error renamePath(keel::StringRef, keel::StringRef) override { return keel::Error::ok(); }
            keel::Error copyFile(keel::StringRef, keel::StringRef) override { return keel::Error::ok(); }
            bool launchApp(keel::StringRef, keel::StringRef, keel::StringRef, keel::String&) override { return false; }
            bool runMScript(keel::StringRef, keel::String&, keel::u64) override { return false; }
            bool loadDriver(keel::StringRef, keel::String&) override { return false; }
            bool evalMRepl(keel::StringRef, keel::String& out, bool& err, bool& cleared) override {
                out.assign("ok");
                err = false;
                cleared = false;
                return true;
            }
            void resetMRepl() override {}
            bool isMRuntimeAvailable() const noexcept override { return true; }
            keel::u64 createMSession(keel::StringRef) override { return nextSid++; }
            void listRunningUiApps(keel::Array<DeckRunningUiAppInfo>& out) const override { out.clear(); }
            void renderRunningUiApp(keel::u64, guikit::Context&) override {}
            void closeRunningUiApp(keel::u64) override {}
            void pollAndSnapshot(DeckSystemSnapshot& out) override {
                out = DeckSystemSnapshot{};
                out.data_mounted = true;
                out.m_available = true;
            }
            bool killProcess(keel::u64, keel::String&) override { return false; }
            void clearFinishedProcesses() override {}
            void readProcessOutput(keel::u64, keel::String&, keel::String&) override {}
            void readKernelLog(keel::String&) override {}
            bool rescanUsbHotplug(keel::String&) override { return true; }
            bool applyNetworkIpv4(keel::StringRef, keel::String&) override { return true; }
            bool armBootNext(keel::String&) override { return true; }
            bool clearBootNext(keel::String&) override { return true; }
            bool rollbackOtaEfi(keel::String&) override { return false; }
            void requestPowerAction(DeckPowerAction) noexcept override {}
            bool isHostPreview() const noexcept override { return true; }
        };

        MockCfgBackend mock;
        {
            DeckWorkbench wb1(mock);
            wb1.RefreshAll();
            check(wb1.TerminalSessionCount() == 1u && wb1.TerminalSessionOrdinal(0u) == 1u, "term.init_session_1");
            keel::discard(wb1.CreateTerminalSession("/data/scripts"));
            keel::discard(wb1.CreateTerminalSession("/boot/EFI/BOOT"));
            check(wb1.TerminalSessionCount() == 3u, "term.three_sessions_created");
            check(wb1.TerminalSessionOrdinal(1u) == 2u && wb1.TerminalSessionOrdinal(2u) == 3u, "term.ordinals_1_2_3");

            // Close Session 2 -> next created session must reuse ordinal 2 (not jump to 4).
            wb1.CloseTerminalSession(1u);
            check(wb1.TerminalSessionCount() == 2u, "term.after_close_2");
            keel::discard(wb1.CreateTerminalSession("/data/apps"));
            check(wb1.TerminalSessionCount() == 3u && wb1.TerminalSessionOrdinal(2u) == 2u, "term.reuses_lowest_free_ordinal");
            wb1.SetTerminalSessionTitle(1u, "Boot Ops");
            wb1.SetTerminalSessionTitle(2u, "Plots & Signals");
            check(wb1.TerminalSessionTitle(1u) == "Boot Ops", "term.custom_title_applied");
            wb1.SubmitTerminalLine("x = linspace(0, 1, 64);");
            wb1.SubmitTerminalLine("function y = dbl(v)\n  y = v * 2;\nend");
            wb1.SetActiveTerminalSession(1u); // Session 3 (`/boot/EFI/BOOT`, `"Boot Ops"`)
        }

        // Restart workbench against saved `mock.uiCfg` & `mock.mHistoryCfg` -> sessions, titles, cwds, active tab, and REPL history restore!
        {
            DeckWorkbench wb2(mock);
            wb2.RefreshAll();
            check(wb2.TerminalSessionCount() == 3u, "term.persist_restores_count");
            check(wb2.TerminalSessionOrdinal(0u) == 1u && wb2.TerminalSessionCwd(0u) == "/data", "term.persist_s1_cwd");
            check(wb2.TerminalSessionOrdinal(1u) == 3u && wb2.TerminalSessionCwd(1u) == "/boot/EFI/BOOT", "term.persist_s3_cwd");
            check(wb2.TerminalSessionOrdinal(2u) == 2u && wb2.TerminalSessionCwd(2u) == "/data/apps", "term.persist_s2_cwd");
            check(wb2.TerminalSessionTitle(0u) == "Session 1", "term.persist_s1_default_title");
            check(wb2.TerminalSessionTitle(1u) == "Boot Ops", "term.persist_s3_custom_title");
            check(wb2.TerminalSessionTitle(2u) == "Plots & Signals", "term.persist_s2_custom_title");
            check(wb2.ActiveTerminalSession() == 1u, "term.persist_active_tab");
            check(wb2.TerminalReplHistory().size() == 2u &&
                  wb2.TerminalReplHistory()[0].as_ref() == "x = linspace(0, 1, 64);" &&
                  wb2.TerminalReplHistory()[1].as_ref() == "function y = dbl(v)\n  y = v * 2;\nend",
                  "term.persist_multiline_repl_history");

            // Reset custom title back to default
            wb2.SetTerminalSessionTitle(1u, "");
            check(wb2.TerminalSessionTitle(1u) == "Session 3", "term.reset_custom_title_to_default");

            // Split `term_sess_2` to the right of `term_sess_1`, focus `term_sess_2`, and press `+ New` ->
            // new `term_sess_4` must dock into `term_sess_2`'s right split (not `term_sess_1`'s left split)!
            auto& dl = wb2.TerminalDockLayout();
            const keel::u32 s1NodeBefore = dl.FindPanelNode("term_sess_1");
            check(s1NodeBefore != guikit::kDockInvalidNode, "term.split_s1_exists");
            check(dl.MovePanelToNode("term_sess_2", s1NodeBefore, guikit::DockSide::Right, 0.5f), "term.split_s2_right");
            wb2.SetActiveTerminalSession(2u); // focus `term_sess_2` in right split
            keel::discard(wb2.CreateTerminalSession("/data/m/packages"));
            check(wb2.TerminalSessionCount() == 4u && wb2.TerminalSessionOrdinal(3u) == 4u, "term.split_new_s4");
            check(dl.FindPanelNode("term_sess_4") == dl.FindPanelNode("term_sess_2") &&
                  dl.FindPanelNode("term_sess_4") != dl.FindPanelNode("term_sess_1"),
                  "term.split_new_anchors_to_active_split");
        }

        // Legacy / corrupted `ui.cfg` with orphaned `term_sess_7,term_sess_8` and no `term_sess=` entries -> pruned cleanly!
        mock.uiCfg.assign("term_dock=H(0.23,TC(0;term_workspace),H(0.72,T(2;term_sess_1,term_sess_7,term_sess_8),TC(0;term_figures)))\n");
        {
            DeckWorkbench wb3(mock);
            wb3.RefreshAll();
            check(wb3.TerminalSessionCount() == 1u && wb3.TerminalSessionOrdinal(0u) == 1u, "term.legacy_single_live_session");
            check(!wb3.TerminalDockLayout().HasPanel("term_figures"), "term.figures_removed_from_terminal_dock");
            check(mock.uiCfg.as_ref().find("term_sess_7") == keel::kInvalidIndex &&
                  mock.uiCfg.as_ref().find("term_sess_8") == keel::kInvalidIndex &&
                  mock.uiCfg.as_ref().find("term_figures") == keel::kInvalidIndex,
                  "term.legacy_orphans_and_figures_pruned_and_resaved");
        }

        // Embedded `cmdeck::commander::CommanderWorkbench` + `guikit::inspector::InspectorModal` inside `DeckWorkbench`
        auto cmdTmp = keel::fs_create_temp_dir("cmdeck_cmd_test_");
        if (cmdTmp.is_ok()) {
            const keel::String csvHost = keel::path_join(cmdTmp.value().as_ref(), "telemetry.csv");
            keel::discard(keel::fs_write_text(csvHost.as_ref(), "time_s,voltage_v\n0.0,3.31\n0.5,3.29\n"));

            struct CmdInspBackend final : IDeckSystemBackend {
                keel::String hostCsv{};
                keel::String scriptBody{"x = 1 + 2;\n"};

                keel::Error listDir(keel::StringRef p, keel::Array<DeckDirEntry>& out) override {
                    out.clear();
                    if (p == "/data") {
                        DeckDirEntry e1{};
                        e1.name.assign("demo.m");
                        e1.size = scriptBody.size();
                        out.push_back(e1);
                        DeckDirEntry e2{};
                        e2.name.assign("telemetry.csv");
                        e2.size = 38u;
                        out.push_back(e2);
                    }
                    return keel::Error::ok();
                }
                keel::Error readTextPreview(keel::StringRef, keel::usize, keel::String& out) override {
                    out = scriptBody.clone();
                    return keel::Error::ok();
                }
                keel::Error readEditableText(keel::StringRef p, keel::usize, keel::String& out, bool& bin) override {
                    bin = false;
                    if (p == "/data/demo.m") {
                        out = scriptBody.clone();
                        return keel::Error::ok();
                    }
                    return keel::Error{keel::ErrorCode::NotFound, 0};
                }
                keel::Error readTextConfig(keel::StringRef, keel::String&) override {
                    return keel::Error{keel::ErrorCode::NotFound, 0};
                }
                keel::Error writeTextConfig(keel::StringRef p, keel::StringRef c) override {
                    if (p == "/data/demo.m") scriptBody = keel::String::from(c);
                    return keel::Error::ok();
                }
                keel::Error makeDir(keel::StringRef) override { return keel::Error::ok(); }
                keel::Error removePath(keel::StringRef) override { return keel::Error::ok(); }
                keel::Error renamePath(keel::StringRef, keel::StringRef) override { return keel::Error::ok(); }
                keel::Error copyFile(keel::StringRef, keel::StringRef) override { return keel::Error::ok(); }
                bool launchApp(keel::StringRef, keel::StringRef, keel::StringRef, keel::String&) override { return false; }
                bool runMScript(keel::StringRef, keel::String&, keel::u64) override { return false; }
                bool loadDriver(keel::StringRef, keel::String&) override { return false; }
                bool evalMRepl(keel::StringRef, keel::String&, bool&, bool&) override { return false; }
                void resetMRepl() override {}
                bool isMRuntimeAvailable() const noexcept override { return false; }
                void listRunningUiApps(keel::Array<DeckRunningUiAppInfo>& out) const override { out.clear(); }
                void renderRunningUiApp(keel::u64, guikit::Context&) override {}
                void closeRunningUiApp(keel::u64) override {}
                void pollAndSnapshot(DeckSystemSnapshot& out) override {
                    out = DeckSystemSnapshot{};
                    out.data_mounted = true;
                }
                bool killProcess(keel::u64, keel::String&) override { return false; }
                void clearFinishedProcesses() override {}
                void readProcessOutput(keel::u64, keel::String&, keel::String&) override {}
                void readKernelLog(keel::String&) override {}
                bool rescanUsbHotplug(keel::String&) override { return true; }
                bool applyNetworkIpv4(keel::StringRef, keel::String&) override { return true; }
                bool armBootNext(keel::String&) override { return true; }
                bool clearBootNext(keel::String&) override { return true; }
                bool rollbackOtaEfi(keel::String&) override { return false; }
                void requestPowerAction(DeckPowerAction) noexcept override {}
                bool isHostPreview() const noexcept override { return true; }
                keel::String resolveIdeHostPath(keel::StringRef vfsPath) const override {
                    if (vfsPath == "/data/telemetry.csv") return hostCsv.clone();
                    return keel::String::from(vfsPath);
                }
            };

            CmdInspBackend cb;
            cb.hostCsv = csvHost.clone();
            DeckWorkbench cwb(cb);
            cwb.RefreshAll();

            check(cwb.OpenCommanderEditor("/data/demo.m"), "commander.open_editor_modal");
            check(cwb.Section() == DeckSection::Commander && cwb.ActiveCommanderMode() == CommanderMode::Editor,
                  "commander.mode_editor");
            cwb.CloseCommanderSubView();
            check(cwb.ActiveCommanderMode() == CommanderMode::Panels, "commander.close_subview_to_panels");

            // Engine-free inspection via `guikit::inspector::InspectorModal` (`isMRuntimeAvailable() == false`!)
            cwb.OpenCommanderInspector("/data/telemetry.csv");
            check(cwb.ActiveCommanderMode() == CommanderMode::Inspector, "commander.mode_inspector_without_numkit");

            guikit::Context ui;
            auto canvas = guikit::sw::CreateSwCanvas();
            for (keel::u32 f = 0u; f < 4u; ++f) {
                ui.BeginFrame({1280.0f, 720.0f}, 1.0f);
                cwb.Render(ui, nullptr);
                ui.EndFrame(*canvas);
                keel::sleep_ns(8000000ULL);
            }
            ui.ClearCanvas();
            cwb.CloseCommanderSubView();
            check(cwb.ActiveCommanderMode() == CommanderMode::Panels, "commander.close_inspector_to_panels");

            // Multi-tab `InspectorPage` (`DeckSection::Inspector`) + side-by-side Split Compare without NumKit!
            const keel::String csvHost2 = keel::path_join(cmdTmp.value().as_ref(), "telemetry_b.csv");
            keel::discard(keel::fs_write_text(csvHost2.as_ref(), "time_s,voltage_v\n0.0,3.35\n0.5,3.33\n"));
            cwb.OpenFileInInspector("/data/telemetry.csv", false);
            check(cwb.Section() == DeckSection::Inspector && cwb.Inspector().TabCount() == 1u,
                  "inspector_page.open_tab_1");
            cwb.Inspector().Workbench().OpenCompareFile(csvHost2.as_ref());
            check(cwb.Inspector().IsSplitCompare(), "inspector_page.split_compare_active");
            for (keel::u32 f = 0u; f < 3u; ++f) {
                ui.BeginFrame({1280.0f, 720.0f}, 1.0f);
                cwb.Render(ui, nullptr);
                ui.EndFrame(*canvas);
            }
            ui.ClearCanvas();

            keel::discard(keel::fs_remove_all(cmdTmp.value().as_ref()));
        }
    }

#if defined(CMDECK_SHELL_HAS_M)
    try {
    auto tmpDir = keel::fs_create_temp_dir("cmdeck_m_test_");
    if (tmpDir.is_ok()) {
        struct TestOsProvider final : IMOsProvider {
            keel::Optional<keel::i32> temp = 42;
            keel::String uname() const override { return keel::String::from("cmdeck-test-os"); }
            keel::Optional<keel::i32> cpuTempC() const noexcept override { return temp; }
        };
        TestOsProvider osProv;
        keel::discard(keel::fs_create_dirs(keel::path_join(tmpDir.value().as_ref(), "data").as_ref()));
        MSessionHost mh(tmpDir.value().as_ref(), osProv);

        const keel::String pkgDir = keel::path_join(tmpDir.value().as_ref(), "data/m/packages");
        keel::discard(keel::fs_create_dirs(pkgDir.as_ref()));
        keel::discard(keel::fs_write_text(
            keel::path_join(pkgDir.as_ref(), "deck_greet.m").as_ref(),
            "function s = deck_greet()\n    s = 'hello-from-m-pkg';\nend\n"));

        keel::String out;
        bool isErr = false;
        bool cleared = false;

        // Basic expressions, `;` suppression, `ans`, dynamic retyping, functions, and structs.
        check(mh.evalReplLine("x = 21;", out, isErr, cleared) && !isErr && out.empty(), "m.repl_assign_suppressed");
        check(mh.evalReplLine("x * 2", out, isErr, cleared) && !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "m.repl_persists_x");
        check(mh.evalReplLine("ans + 8", out, isErr, cleared) && !isErr && out.as_ref().find("50") != keel::kInvalidIndex,
              "m.repl_ans_updates");
        check(mh.evalReplLine("x = 'ok'", out, isErr, cleared) && !isErr && out.as_ref().find("ok") != keel::kInvalidIndex,
              "m.repl_retype_x");
        check(mh.evalReplLine("p = struct('a', 10, 'b', 32); p.a + p.b", out, isErr, cleared) &&
              !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "m.repl_struct_fields");
        check(mh.evalReplLine("function y = add_two(v)\n    y = v + 2;\nend\nadd_two(40)", out, isErr, cleared) &&
              !isErr && out.as_ref().find("42") != keel::kInvalidIndex,
              "m.repl_local_function");

        // OS telemetry & process validation (both command-style and function-style).
        check(mh.evalReplLine("uname", out, isErr, cleared) && !isErr &&
              out.as_ref().find("cmdeck-test-os") != keel::kInvalidIndex,
              "m.repl_os_uname");
        check(mh.evalReplLine("sprintf('OS: %s', uname)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("OS: cmdeck-test-os") != keel::kInvalidIndex,
              "m.repl_os_uname_sprintf_str");
        check(mh.evalReplLine("[u_str, u_info] = uname('-a'); isstruct(u_info) && isstruct(sysinfo)", out, isErr, cleared) &&
              !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
              "m.repl_os_uname_two_out_and_sysinfo");
        check(mh.evalReplLine("cputemp", out, isErr, cleared) && !isErr &&
              out.as_ref().find("42") != keel::kInvalidIndex,
              "m.repl_os_temp");
        osProv.temp = keel::kNullOpt;
        check(mh.evalReplLine("isempty(cputemp)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.repl_os_temp_empty");
        check(mh.evalReplLine("m = mem; m.totalMib >= 0", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.repl_os_mem_struct");
        check(mh.evalReplLine("n = net; n.up == false", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.repl_os_net_struct");
        check(mh.evalReplLine("kill 101", out, isErr, cleared) && !isErr, "m.repl_kill_command_syntax");
        check(mh.evalReplLine("kill(101);", out, isErr, cleared) && !isErr, "m.repl_kill_fn_syntax");
        check(!mh.evalReplLine("kill('bad')", out, isErr, cleared) && isErr, "m.repl_kill_reject_bad_pid");

        // Multi-line incomplete input scanner (`function ... end`, `[1, 2`, `...`, `%{`).
        check(MSessionHost::isIncompleteInput("function y = f(x)"), "m.incomplete_function");
        check(MSessionHost::isIncompleteInput("A = [1, 2,"), "m.incomplete_bracket");
        check(MSessionHost::isIncompleteInput("y = 1 + ..."), "m.incomplete_ellipsis");
        check(!MSessionHost::isIncompleteInput("function y = f(x)\n  y = x + 1;\nend"), "m.complete_function");

        // Drop-in `.m` package lookup in `/data/m/packages` and `clc` clear-screen hook.
        check(mh.evalReplLine("deck_greet()", out, isErr, cleared) && !isErr &&
              out.as_ref().find("hello-from-m-pkg") != keel::kInvalidIndex,
              "m.repl_pkg_call");
        check(mh.evalReplLine("clc", out, isErr, cleared) && !isErr && cleared, "m.repl_clc_clears_screen");

        mh.resetRepl();
        check(!mh.evalReplLine("x + 1", out, isErr, cleared) && isErr, "m.repl_reset_clears_vars");

        // Multi-session isolation, command-syntax VFS navigation (`pwd`, `mkdir`, `cd`, `cat`, `cp`, `mv`, `rm`), Workspace, and Figures.
        const keel::u64 s2 = mh.createSession("/data");
        check(s2 > 1u, "m.multi_session_id");
        keel::Array<DeckWorkspaceVar> wsVars;
        mh.listSessionVariables(s2, wsVars);
        check(wsVars.empty(), "m.workspace_clean_on_init");

        check(mh.evalSessionLine(1u, "alpha = 100;", out, isErr, cleared) && !isErr, "m.s1_set_alpha");
        check(!mh.evalSessionLine(s2, "alpha + 1", out, isErr, cleared) && isErr, "m.s2_isolated_from_s1");

        check(mh.evalSessionLine(s2, "pwd", out, isErr, cleared) && !isErr &&
              out.as_ref().find("/data") != keel::kInvalidIndex,
              "m.s2_pwd_default");
        check(mh.evalSessionLine(s2, "mkdir work", out, isErr, cleared) && !isErr, "m.s2_mkdir_cmd");
        check(mh.evalSessionLine(s2, "cd work", out, isErr, cleared) && !isErr, "m.s2_cd_cmd");
        check(mh.getSessionCwd(s2).as_ref() == "/data/work", "m.s2_cwd_updated");
        check(mh.getSessionCwd(1u).as_ref() == "/data", "m.s1_cwd_independent");
        check(mh.evalSessionLine(s2, "writefile('note.txt', 'hello-m-vfs');", out, isErr, cleared) && !isErr, "m.s2_writefile");
        check(mh.evalSessionLine(s2, "cat note.txt", out, isErr, cleared) && !isErr &&
              out.as_ref().find("hello-m-vfs") != keel::kInvalidIndex,
              "m.s2_cat_cmd");
        check(mh.evalSessionLine(s2, "cp note.txt copy.txt", out, isErr, cleared) && !isErr, "m.s2_cp_cmd");
        check(mh.evalSessionLine(s2, "mv copy.txt moved.txt", out, isErr, cleared) && !isErr, "m.s2_mv_cmd");
        check(mh.evalSessionLine(s2, "items = dir('*.txt'); numel(items)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("2") != keel::kInvalidIndex,
              "m.s2_dir_glob_filter");
        check(mh.evalSessionLine(s2, "ls *.txt", out, isErr, cleared) && !isErr &&
              out.as_ref().find("note.txt") != keel::kInvalidIndex &&
              out.as_ref().find("moved.txt") != keel::kInvalidIndex,
              "m.s2_ls_glob_cmd");
        check(mh.evalSessionLine(s2, "rm moved.txt", out, isErr, cleared) && !isErr, "m.s2_rm_cmd");
        check(mh.evalSessionLine(s2, "cd ~", out, isErr, cleared) && !isErr &&
              mh.getSessionCwd(s2).as_ref() == "/data",
              "m.s2_cd_tilde_home");
        check(mh.evalSessionLine(s2, "cd work", out, isErr, cleared) && !isErr, "m.s2_cd_back_to_work");
        check(mh.evalSessionLine(s2, "cat(2, [1 2], [3 4])", out, isErr, cleared) && !isErr &&
              out.as_ref().find("4") != keel::kInvalidIndex,
              "m.s2_cat_matrix_concat_preserved");

        // Built-in `help` integration for cmdeck `os` and `graphics` categories.
        check(mh.evalSessionLine(s2, "h_os = help('os'); h_os", out, isErr, cleared) && !isErr &&
              out.as_ref().find("loaddrv") != keel::kInvalidIndex,
              "m.s2_help_topic_os");
        check(mh.evalSessionLine(s2, "h_gfx = help('graphics'); h_gfx", out, isErr, cleared) && !isErr &&
              out.as_ref().find("imagesc") != keel::kInvalidIndex,
              "m.s2_help_topic_graphics");
        check(mh.evalSessionLine(s2, "h_ls = help('ls'); h_ls", out, isErr, cleared) && !isErr &&
              out.as_ref().find("wildcards") != keel::kInvalidIndex,
              "m.s2_help_item_ls");
        check(mh.evalSessionLine(s2, "h_pl = help('plot'); h_pl", out, isErr, cleared) && !isErr &&
              out.as_ref().find("LineSpec") != keel::kInvalidIndex,
              "m.s2_help_item_plot");

        // Numerical computing, linear algebra, plotting (`plot` LineSpecs, multi-series, 2D matrix columns, `view`, `zlim`), and Workspace introspection.
        check(mh.evalSessionLine(s2, "clear; t = linspace(0, 1, 64); w = sin(2 * pi * t); M = eye(4);", out, isErr, cleared) && !isErr,
              "m.s2_compute_wave_and_eye");
        mh.listSessionVariables(s2, wsVars);
        check(wsVars.size() == 3u, "m.s2_workspace_var_count");
        bool foundPlot1d = false;
        bool foundPlot2d = false;
        for (keel::usize i = 0u; i < wsVars.size(); ++i) {
            if (wsVars[i].name.as_ref() == "w" && wsVars[i].is_plottable_1d) foundPlot1d = true;
            if (wsVars[i].name.as_ref() == "M" && wsVars[i].is_plottable_2d) foundPlot2d = true;
        }
        check(foundPlot1d, "m.s2_workspace_plottable_1d");
        check(foundPlot2d, "m.s2_workspace_plottable_2d");

        auto* fh = mh.sessionFigureHost(s2);
        check(fh != nullptr && fh->FigureCount() == 0u, "m.s2_fig_empty_before_plot");
        check(mh.evalSessionLine(s2, "plot(t, w, '--r', t, cos(2 * pi * t), 'bo:', 'LineWidth', 2.0); title('Test Plot');",
                                 out, isErr, cleared) && !isErr,
              "m.s2_plot_linespec_multiseries");
        check(fh != nullptr && fh->FigureCount() == 1u, "m.s2_fig_created");
        check(mh.evalSessionLine(s2, "figure; plot(M); zlim([-1 2]); view(45, 25); [az, el] = view;", out, isErr, cleared) &&
              !isErr && fh->FigureCount() == 2u,
              "m.s2_plot_matrix_cols_and_view");
        check(mh.evalSessionLine(s2, "az == 45 && el == 25", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_view_query_az_el");
        check(mh.removeSessionVariable(s2, "M"), "m.s2_remove_single_var_M");
        check(!mh.evalSessionLine(s2, "M", out, isErr, cleared) && isErr, "m.s2_removed_var_gone");
        check(mh.evalSessionLine(s2, "numel(w) == 64", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_other_vars_preserved_after_single_delete");
        check(mh.evalSessionLine(s2, "close all", out, isErr, cleared) && !isErr &&
              fh->FigureCount() == 0u,
              "m.s2_close_all_cmd");

        // Tab-completion on builtins, struct fields, and command-syntax VFS paths (`cat no<Tab>`).
        keel::Array<keel::String> cands;
        keel::usize repS = 0u;
        keel::usize repE = 0u;
        mh.completeSessionInput(s2, "linsp", 5u, cands, repS, repE);
        check(!cands.empty() && cands[0].as_ref() == "linspace", "m.s2_complete_builtin");

        mh.completeSessionInput(s2, "cat no", 6u, cands, repS, repE);
        check(!cands.empty() && cands[0].as_ref() == "note.txt", "m.s2_complete_cmd_vfs_path");

        // Script execution via `runScriptFile`.
        const keel::String scriptHost = keel::path_join(tmpDir.value().as_ref(), "data/work/demo.m");
        keel::discard(keel::fs_write_text(scriptHost.as_ref(), "res_val = 7 * 6;\ndisp('demo-ran');\n"));
        keel::String runMsg;
        check(mh.runScriptFile("/data/work/demo.m", runMsg, s2) &&
              runMsg.as_ref().find("demo-ran") != keel::kInvalidIndex,
              "m.s2_run_script_file");
        check(mh.evalSessionLine(s2, "res_val", out, isErr, cleared) && !isErr &&
              out.as_ref().find("42") != keel::kInvalidIndex,
              "m.s2_script_var_in_session");

        // Cross-platform `numkit::os` commands operating through `CmdeckVirtualFS` and `CmdeckSystemProvider`.
        check(mh.evalSessionLine(s2, "touch touched.log", out, isErr, cleared) && !isErr,
              "m.s2_os_touch_cmd");
        check(mh.evalSessionLine(s2, "st = stat('note.txt'); st.isfile && st.bytes > 0", out, isErr, cleared) &&
              !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_stat_struct");
        check(mh.evalSessionLine(s2, "writefile('lines.txt', sprintf('alpha\\nbeta\\ngamma\\n'));", out, isErr, cleared) &&
              !isErr, "m.s2_os_write_lines");
        check(mh.evalSessionLine(s2, "fhead('lines.txt', 1)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("alpha") != keel::kInvalidIndex,
              "m.s2_os_fhead");
        check(mh.evalSessionLine(s2, "ftail('lines.txt', 1)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("gamma") != keel::kInvalidIndex,
              "m.s2_os_ftail");
        check(mh.evalSessionLine(s2, "gh = grep('beta', '/data/work'); gh.line == 2", out, isErr, cleared) &&
              !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_grep");
        check(mh.evalSessionLine(s2, "ff = findfiles('/data/work', '*.txt'); numel(ff) >= 2", out, isErr, cleared) &&
              !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_findfiles");
        check(mh.evalSessionLine(s2, "length(sha256sum('note.txt')) == 64 && length(crc32sum('note.txt')) == 8",
                                 out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_checksums");
        check(mh.evalSessionLine(s2, "du('/data/work') > 0", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_du");
        check(mh.evalSessionLine(s2, "cpu = lscpu; cpu.logicalCores >= 1", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_lscpu");
        check(mh.evalSessionLine(s2, "pw = powerinfo; islogical(pw.acOnline)", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_power");
        check(mh.evalSessionLine(s2, "lspci; lsdrv; ps; disks; ifconfig;", out, isErr, cleared) && !isErr,
              "m.s2_os_hw_proc_console_tables");
        check(mh.evalSessionLine(s2, "mkdir -p deep/nested", out, isErr, cleared) && !isErr,
              "m.s2_os_mkdir_p_flag");
        check(mh.evalSessionLine(s2, "cp *.txt deep/nested", out, isErr, cleared) && !isErr &&
              mh.evalSessionLine(s2, "isfile('deep/nested/note.txt')", out, isErr, cleared) &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_cp_glob");
        check(mh.evalSessionLine(s2, "mv -f deep/nested/note.txt deep/nested/renamed.txt", out, isErr, cleared) &&
              !isErr && mh.evalSessionLine(s2, "isfile('deep/nested/renamed.txt')", out, isErr, cleared) &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_mv_f_flag");
        check(mh.evalSessionLine(s2, "rm -rf deep", out, isErr, cleared) && !isErr &&
              mh.evalSessionLine(s2, "~isfolder('deep')", out, isErr, cleared) &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_os_rm_rf_flag");
        check(mh.evalSessionLine(s2, "rm -rf deep_already_gone", out, isErr, cleared) && !isErr,
              "m.s2_os_rm_rf_idempotent");

        // Async background evaluation, streaming output, and live `cancelSessionEval` interruption of an infinite loop.
        check(mh.startSessionEvalAsync(s2, "disp('async-hello'); async_x = 99;"), "m.s2_async_start_normal");
        keel::String aStream;
        keel::String aChunk;
        keel::String aErrTxt;
        bool aCleared = false;
        bool aDone = false;
        bool aErr = false;
        for (keel::u32 spin = 0u; spin < 500u && !aDone; ++spin) {
            keel::discard(mh.pollSessionAsync(s2, aChunk, aCleared, aDone, aErr, aErrTxt));
            aStream.append(aChunk.as_ref());
            if (!aDone) keel::sleep_ns(2000000ULL);
        }
        check(aDone && !aErr && aStream.as_ref().find("async-hello") != keel::kInvalidIndex, "m.s2_async_normal_output");
        check(mh.evalSessionLine(s2, "async_x", out, isErr, cleared) && !isErr &&
              out.as_ref().find("99") != keel::kInvalidIndex,
              "m.s2_async_var_persisted");

        check(mh.startSessionEvalAsync(s2, "k_inf = 0; while true, k_inf = k_inf + 1; end"), "m.s2_async_start_infinite");
        keel::sleep_ns(25000000ULL);
        check(mh.isSessionBusy(s2), "m.s2_async_infinite_busy");
        mh.cancelSessionEval(s2);
        aDone = false;
        aErr = false;
        aErrTxt.clear();
        for (keel::u32 spin = 0u; spin < 500u && !aDone; ++spin) {
            keel::discard(mh.pollSessionAsync(s2, aChunk, aCleared, aDone, aErr, aErrTxt));
            if (!aDone) keel::sleep_ns(2000000ULL);
        }
        check(aDone && aErr && !mh.isSessionBusy(s2), "m.s2_async_infinite_cancelled");
        check(mh.evalSessionLine(s2, "k_inf > 0", out, isErr, cleared) && !isErr &&
              out.as_ref().find("1") != keel::kInvalidIndex,
              "m.s2_async_session_recovers_after_cancel");

        // DSP / Signal Processing (`fft`, `hann`) & In-process `IdeSession` worker channel spawning.
        if (mh.supportsEmbeddedIde()) {
            check(mh.evalSessionLine(s2, "Xf = fft([1 0 1 0]); abs(Xf(1) - 2) < 1e-9 && abs(Xf(3) - 2) < 1e-9",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_dsp_fft_installed");
            check(mh.evalSessionLine(s2, "win_h = hann(16); numel(win_h) == 16",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_signal_hann_installed");
            check(mh.evalSessionLine(s2,
                                     "adev = audiodevinfo('Driver', 'Dummy'); "
                                     "numel(adev.input) >= 1 && numel(adev.output) >= 1",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_audio_devinfo_dummy");
            check(mh.evalSessionLine(s2,
                                     "adr = audioDeviceReader(48000, 64, 'Driver', 'Dummy', 'NumChannels', 2, 'DummyRealtimeThread', false); "
                                     "injectDummyInput(adr, ones(64, 2) * 0.25); "
                                     "[x_in, ov] = adr(); release(adr); "
                                     "size(x_in, 1) == 64 && size(x_in, 2) == 2 && abs(x_in(1, 1) - 0.25) < 1e-5",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_audio_reader_dummy_roundtrip");
            check(mh.evalSessionLine(s2,
                                     "adw = audioDeviceWriter(48000, 'Driver', 'Dummy', 'BufferSize', 64, 'DummyRealtimeThread', false); "
                                     "adw(ones(64, 2) * 0.5); "
                                     "y_out = captureDummyOutput(adw, 64); release(adw); "
                                     "size(y_out, 1) == 64 && size(y_out, 2) == 2 && abs(y_out(1, 1) - 0.5) < 1e-5",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_audio_writer_dummy_roundtrip");
            check(mh.evalSessionLine(s2,
                                     "adr_map = audioDeviceReader(48000, 32, 'Driver', 'Dummy', 'Device', 'dummy:pro16', "
                                     "'ChannelMappingSource', 'Property', 'ChannelMapping', [4 2], 'DummyRealtimeThread', false); "
                                     "inj4 = [ones(32,1)*0.1, ones(32,1)*0.2, ones(32,1)*0.3, ones(32,1)*0.4]; "
                                     "injectDummyInput(adr_map, inj4); "
                                     "xm = adr_map(); release(adr_map); "
                                     "size(xm, 2) == 2 && abs(xm(1, 1) - 0.4) < 1e-5 && abs(xm(1, 2) - 0.2) < 1e-5",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_audio_reader_noncontiguous_channel_mapping");
            check(mh.evalSessionLine(s2,
                                     "adw_map = audioDeviceWriter(48000, 'Driver', 'Dummy', 'Device', 'dummy:pro16', "
                                     "'BufferSize', 32, 'ChannelMappingSource', 'Property', 'ChannelMapping', [4 2], 'DummyRealtimeThread', false); "
                                     "adw_map([ones(32,1)*0.75, ones(32,1)*(-0.25)]); "
                                     "ym = captureDummyOutput(adw_map, 32); release(adw_map); "
                                     "size(ym, 2) == 4 && abs(ym(1, 1)) < 1e-6 && abs(ym(1, 2) + 0.25) < 1e-5 && "
                                     "abs(ym(1, 3)) < 1e-6 && abs(ym(1, 4) - 0.75) < 1e-5",
                                     out, isErr, cleared) && !isErr && out.as_ref().find("1") != keel::kInvalidIndex,
                  "m.s2_audio_writer_noncontiguous_channel_mapping");

            keel::ipc::IpcChannel clientChan{};
            const keel::u64 wid = mh.spawnIdeWorkerChannel(clientChan);
            check(wid != 0u && clientChan.is_open(), "m.ide_worker_channel_spawned");
            mh.stopIdeWorkerChannel(wid);
        }

        mh.closeSession(s2);
        keel::discard(keel::fs_remove_all(tmpDir.value().as_ref()));
    } else {
        check(false, "m.temp_dir");
    }
    } catch (const keel::Exception& ex) {
        keel::println("[UNCAUGHT keel::Exception] {}", ex.what());
        ++failed;
    } catch (...) {
        keel::println("[UNCAUGHT unknown exception]");
        ++failed;
    }
#endif

    keel::println("cmdeck test_shell_host: passed={} failed={}", passed, failed);
    return (failed == 0u) ? 0 : 1;
}
