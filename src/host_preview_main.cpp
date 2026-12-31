#include "cmdeck/shell/deck_workbench.hpp"
#include "cmdeck/shell/m_session_host.hpp"
#include "cmdeck/shell/remote_server.hpp"

#include "guikit/app/main_window.hpp"
#include "guikit/backend/i_platform_window.hpp"
#include "guikit/native.hpp"
#include "guikit/sw.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/number.h"
#include "keel/static_array.h"
#include "keel/string.h"
#include "keel/sync.h"
#include "keel/time.h"

#if defined(CMDECK_SHELL_HOST_HAS_IMAGEFILE)
#include "keel/imagefile.h"
#endif

namespace {

using namespace cmdeck::shell;
using keel::Array;
using keel::ArrayRef;
using keel::ByteRef;
using keel::Error;
using keel::ErrorCode;
using keel::FixedString;
using keel::MutArrayRef;
using keel::PathBuf;
using keel::String;
using keel::StringRef;
using keel::as;
using keel::f32;
using keel::i32;
using keel::u16;
using keel::u32;
using keel::u64;
using keel::u8;
using keel::usize;

constexpr StringRef kWelcomeMSource =
    "% Welcome script for cmdeck (.m)\n"
    "disp('=== cmdeck welcome.m ===');\n"
    "fprintf('OS:       %s\\n', uname);\n"
    "fprintf('CPU temp: %d C\\n', cputemp);\n"
    "m = mem;\n"
    "fprintf('Memory:   %d / %d MiB\\n', m.usedMib, m.totalMib);\n"
    "fprintf('2 * pi =  %.6f\\n', 2 * pi);\n";

constexpr StringRef kSignalsMSource =
    "% Signal & surface analysis demo for cmdeck (.m)\n"
    "t = linspace(0, 1, 256);\n"
    "sig = 0.65 * sin(2 * pi * 4 * t) + 0.30 * sin(2 * pi * 11 * t + 0.4);\n"
    "env = exp(-3.0 * t);\n"
    "\n"
    "figure('Name', 'Signal Analysis');\n"
    "plot(t, sig .* env, 'DisplayName', 'Damped Signal');\n"
    "hold on;\n"
    "plot(t, env, '--', 'DisplayName', 'Envelope');\n"
    "legend('show');\n"
    "xlabel('Time (s)');\n"
    "ylabel('Amplitude');\n"
    "title('Damped Multi-Harmonic Signal');\n"
    "\n"
    "[X, Y] = meshgrid(linspace(-3, 3, 40), linspace(-3, 3, 40));\n"
    "R = sqrt(X.^2 + Y.^2) + 1e-9;\n"
    "Z = sin(2.2 * R) ./ (0.8 + R);\n"
    "figure('Name', 'Radial Field');\n"
    "surf(X, Y, Z);\n"
    "title('2D Radial Sinc Field');\n"
    "disp('Generated 2 figures (Signal Analysis & Radial Field).');\n";

constexpr StringRef kAudioDevicesMSource =
    "% USB & Host Audio Device Probe (audiodevinfo / audioDeviceReader / audioDeviceWriter)\n"
    "info = audiodevinfo();\n"
    "fprintf('=== Audio Input Devices (%d) ===\\n', numel(info.input));\n"
    "for k = 1:numel(info.input)\n"
    "    d = info.input(k);\n"
    "    fprintf('  [%d] %s (%s) — %d ch @ %.0f Hz\\n', d.ID, d.Name, d.DriverVersion, d.NumChannels, d.PreferredSampleRate);\n"
    "end\n"
    "fprintf('=== Audio Output Devices (%d) ===\\n', numel(info.output));\n"
    "for k = 1:numel(info.output)\n"
    "    d = info.output(k);\n"
    "    fprintf('  [%d] %s (%s) — %d ch @ %.0f Hz\\n', d.ID, d.Name, d.DriverVersion, d.NumChannels, d.PreferredSampleRate);\n"
    "end\n";

[[nodiscard]] bool write_fake_pe_file(StringRef path, u64 sizeBytes) {
    Array<u8> buf;
    buf.resize(as<usize>(sizeBytes), 0u);
    if (buf.size() >= 0x100u) {
        buf[0] = 'M';
        buf[1] = 'Z';
        buf[0x3Cu] = 0x80u;
        buf[0x80u] = 'P';
        buf[0x81u] = 'E';
        buf[0x84u] = 0x64u;
        buf[0x85u] = 0x86u; // x86_64
    }
    return keel::fs_write_file(path, buf.as_ref()).is_ok();
}

[[nodiscard]] bool write_fake_elf_file(StringRef path) {
    Array<u8> buf;
    buf.resize(2048u, 0u);
    buf[0] = 0x7Fu;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 2u; // ELF64
    buf[5] = 1u; // LE
    buf[6] = 1u;
    const StringRef tag = "cmdeck hello.app Ring-3 ELF64 PIE preview stub";
    for (usize i = 0u; i < tag.size() && 64u + i < buf.size(); ++i) {
        buf[64u + i] = as<u8>(tag[i]);
    }
    return keel::fs_write_file(path, buf.as_ref()).is_ok();
}

[[nodiscard]] bool write_fake_drv_file(StringRef path) {
    Array<u8> buf;
    buf.resize(1536u, 0u);
    const StringRef magic = "DRVSIG01";
    for (usize i = 0u; i < magic.size(); ++i) buf[i] = as<u8>(magic[i]);
    const StringRef tag = "cmdeck signed Ring-0 diagnostic driver stub (CMDECK_ABI)";
    for (usize i = 0u; i < tag.size() && 32u + i < buf.size(); ++i) {
        buf[32u + i] = as<u8>(tag[i]);
    }
    return keel::fs_write_file(path, buf.as_ref()).is_ok();
}

[[nodiscard]] bool write_sample_wav_file(StringRef path) {
    constexpr u32 sampleRate = 48000u;
    constexpr u16 numChannels = 2u;
    constexpr u16 bitsPerSample = 16u;
    constexpr u32 frameCount = 4800u; // 100 ms stereo test tone
    const u32 dataBytes = frameCount * as<u32>(numChannels) * 2u;
    const u32 riffSize = 36u + dataBytes;
    const u32 byteRate = sampleRate * as<u32>(numChannels) * 2u;
    const u16 blockAlign = numChannels * 2u;

    Array<u8> buf;
    buf.resize(as<usize>(44u + dataBytes), 0u);
    auto putU16 = [&](usize off, u16 v) noexcept {
        buf[off + 0u] = as<u8>(v & 0xFFu);
        buf[off + 1u] = as<u8>((v >> 8u) & 0xFFu);
    };
    auto putU32 = [&](usize off, u32 v) noexcept {
        buf[off + 0u] = as<u8>(v & 0xFFu);
        buf[off + 1u] = as<u8>((v >> 8u) & 0xFFu);
        buf[off + 2u] = as<u8>((v >> 16u) & 0xFFu);
        buf[off + 3u] = as<u8>((v >> 24u) & 0xFFu);
    };
    buf[0] = 'R'; buf[1] = 'I'; buf[2] = 'F'; buf[3] = 'F';
    putU32(4u, riffSize);
    buf[8] = 'W'; buf[9] = 'A'; buf[10] = 'V'; buf[11] = 'E';
    buf[12] = 'f'; buf[13] = 'm'; buf[14] = 't'; buf[15] = ' ';
    putU32(16u, 16u);
    putU16(20u, 1u); // PCM
    putU16(22u, numChannels);
    putU32(24u, sampleRate);
    putU32(28u, byteRate);
    putU16(32u, blockAlign);
    putU16(34u, bitsPerSample);
    buf[36] = 'd'; buf[37] = 'a'; buf[38] = 't'; buf[39] = 'a';
    putU32(40u, dataBytes);

    constexpr keel::f64 kTwoPi = 6.28318530717958647692;
    for (u32 i = 0u; i < frameCount; ++i) {
        const keel::f64 t = as<keel::f64>(i) / as<keel::f64>(sampleRate);
        const keel::f64 sL = 0.70 * keel::sin(kTwoPi * 440.0 * t);
        const keel::f64 sR = 0.55 * keel::sin(kTwoPi * 880.0 * t);
        const keel::i16 pcmL = as<keel::i16>(sL * 32767.0);
        const keel::i16 pcmR = as<keel::i16>(sR * 32767.0);
        const usize base = 44u + as<usize>(i) * 4u;
        putU16(base + 0u, as<u16>(pcmL));
        putU16(base + 2u, as<u16>(pcmR));
    }
    return keel::fs_write_file(path, buf.as_ref()).is_ok();
}

class HostSandboxDeckBackend final : public IDeckSystemBackend, public IMOsProvider {
public:
    struct SimProc {
        u64 pid = 0u;
        FixedString<64> name{};
        FixedString<128> cwd{};
        u64 startMs = 0u;
        u64 endMs = 0u;
        bool exited = false;
        bool killRequested = false;
        i32 exitCode = 0;
        String stdoutText{};
        String stderrText{};
    };

    explicit HostSandboxDeckBackend(StringRef sandboxRoot)
        : m_root(keel::path_normalize(sandboxRoot)),
          m_startMs(as<u64>(keel::monotonic_ns() / 1000000ULL)) {
        seedSandbox();
        m_m = keel::make_unique<MSessionHost>(m_root.as_ref(), *this);
    }

    ~HostSandboxDeckBackend() noexcept override = default;

    // --- IMOsProvider telemetry ---
    [[nodiscard]] String uname() const override {
        return String::from("cmdeck 0.2.0 x86_64 (desktop preview)");
    }
    [[nodiscard]] u64 uptimeMs() const noexcept override {
        return as<u64>(keel::monotonic_ns() / 1000000ULL) - m_startMs + 42000u;
    }
    [[nodiscard]] keel::Optional<i32> cpuTempC() const noexcept override {
        return 47;
    }
    [[nodiscard]] bool hasCustomVfs() const noexcept override { return true; }
    [[nodiscard]] bool isDirectory(StringRef vfsPath) const override {
        String host;
        return resolveSafe(vfsPath, host) && keel::fs_is_dir(host.as_ref());
    }
    [[nodiscard]] bool queryDiskSpace(StringRef vfsPath,
                                      u64& outTotal,
                                      u64& outFree,
                                      u64& outAvail) const noexcept override {
        String host;
        if (!resolveSafe(vfsPath, host)) return false;
        if (auto sp = keel::fs_disk_space(host.as_ref()); sp.is_ok()) {
            outTotal = sp->total_bytes;
            outFree = sp->free_bytes;
            outAvail = sp->available_bytes;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool resolveSafe(StringRef vfsPath, String& outHost) const {
        PathBuf norm;
        keel::path_normalize_into(vfsPath.empty() ? StringRef("/") : vfsPath, norm);
        StringRef rel = norm.as_ref();
        if (rel == "/") {
            outHost = m_root.clone();
            return true;
        }
        while (!rel.empty() && rel.front() == '/') rel.remove_prefix(1u);
        if (rel.starts_with("..") || rel.find("/../") != keel::kInvalidIndex) {
            return false;
        }
        outHost = keel::path_join(m_root.as_ref(), rel);
        return true;
    }

    void seedSandbox() {
        const String d1 = keel::path_join(m_root.as_ref(), "data/apps");
        const String d2 = keel::path_join(m_root.as_ref(), "data/drivers");
        const String d3 = keel::path_join(m_root.as_ref(), "data/scripts");
        const String d4 = keel::path_join(m_root.as_ref(), "data/etc");
        const String d5 = keel::path_join(m_root.as_ref(), "data/logs");
        const String d6 = keel::path_join(m_root.as_ref(), "data/m/packages");
        const String d7 = keel::path_join(m_root.as_ref(), "boot/EFI/BOOT");
        keel::discard(keel::fs_create_dirs(d1.as_ref()));
        keel::discard(keel::fs_create_dirs(d2.as_ref()));
        keel::discard(keel::fs_create_dirs(d3.as_ref()));
        keel::discard(keel::fs_create_dirs(d4.as_ref()));
        keel::discard(keel::fs_create_dirs(d5.as_ref()));
        keel::discard(keel::fs_create_dirs(d6.as_ref()));
        keel::discard(keel::fs_create_dirs(d7.as_ref()));

        const String helloPath = keel::path_join(d1.as_ref(), "hello.app");
        if (!keel::fs_exists(helloPath.as_ref())) keel::discard(write_fake_elf_file(helloPath.as_ref()));

        const String drvPath = keel::path_join(d2.as_ref(), "diag.drv");
        if (!keel::fs_exists(drvPath.as_ref())) keel::discard(write_fake_drv_file(drvPath.as_ref()));

        const String welcomePath = keel::path_join(d3.as_ref(), "welcome.m");
        keel::discard(keel::fs_write_text(welcomePath.as_ref(), kWelcomeMSource));

        const String sigPath = keel::path_join(d3.as_ref(), "signals.m");
        keel::discard(keel::fs_write_text(sigPath.as_ref(), kSignalsMSource));

        const String audioScriptPath = keel::path_join(d3.as_ref(), "audio_devices.m");
        keel::discard(keel::fs_write_text(audioScriptPath.as_ref(), kAudioDevicesMSource));

        const String wavPath = keel::path_join(d3.as_ref(), "test_tone.wav");
        if (!keel::fs_exists(wavPath.as_ref())) keel::discard(write_sample_wav_file(wavPath.as_ref()));

        const String pkgModPath = keel::path_join(d6.as_ref(), "deck_banner.m");
        keel::discard(keel::fs_write_text(pkgModPath.as_ref(),
            "% Sample drop-in M package function in /data/m/packages\n"
            "function s = deck_banner()\n"
            "    s = sprintf('cmdeck :: %s', uname);\n"
            "end\n"));

        const String logPath = keel::path_join(d5.as_ref(), "boot.log");
        keel::discard(keel::fs_write_text(logPath.as_ref(),
            "[CMDECK-UEFI] BootCurrent=0x0002 (efi_rt=yes)\n"
            "[CMDECK-ACPI] Dream Machines Intel Core i7-11800H (16 GiB RAM)\n"
            "[CMDECK-PCIe] 0000:01:00.0 10ec:8168 Realtek RTL8168H Ethernet\n"
            "[CMDECK-USB-MSC] slot=3 8564:1000 epIn=0x82 epOut=0x01 blocks=118110208 bs=512 OK\n"
            "[CMDECK-VFS] /boot (FAT32 ESP) RW, /data (exFAT) RW\n"
            "[CMDECK-VFS] NVMe Kingston FIXED SSD WRITE-PROTECTED\n"
            "[CMDECK-DRV] diag.drv initialized via CMDECK_ABI!\n"
            "[CMDECK-NET] 192.168.1.77:7777 (realtek-r8168 UP)\n"));

        const String efiCur = keel::path_join(d7.as_ref(), "BOOTX64.EFI");
        if (!keel::fs_exists(efiCur.as_ref())) keel::discard(write_fake_pe_file(efiCur.as_ref(), 5167104u));
        const String efiBak = keel::path_join(d7.as_ref(), "BOOTX64.EFI.BAK");
        if (!keel::fs_exists(efiBak.as_ref())) keel::discard(write_fake_pe_file(efiBak.as_ref(), 5168640u));

        // Seed one completed hello.app run so Processes view looks alive right away.
        SimProc sp{};
        sp.pid = 100u;
        sp.name.assign("hello.app");
        sp.cwd.assign("/data/apps");
        sp.startMs = m_startMs;
        sp.endMs = m_startMs + 14u;
        sp.exited = true;
        sp.exitCode = 0;
        sp.stdoutText.assign("Hello from cmdeck Ring-3 hello.app! pid=100 uptime_ms=42014\n");
        m_procs.push_back(keel::move(sp));
        m_nextPid = 101u;
    }

    Error listDir(StringRef vfsPath, Array<DeckDirEntry>& out) override {
        out.clear();
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        return keel::fs_read_dir(host.as_ref(), [&](const keel::DirEntry& e) -> bool {
            DeckDirEntry d{};
            d.name.assign(e.name);
            d.is_dir = e.is_dir;
            if (auto st = keel::fs_stat(e.full_path); st.is_ok()) {
                if (!e.is_dir) d.size = st.value().size;
                d.mtime_ns = st.value().mtime_ns;
            }
            out.push_back(d);
            return true;
        });
    }

    Error readTextPreview(StringRef vfsPath, usize maxBytes, String& out) override {
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        auto fr = keel::fs_read_file(host.as_ref());
        if (fr.is_err()) return fr.error();
        out = FormatPreviewTextOrHex(fr.value().as_ref(), maxBytes, 512u);
        return Error::ok();
    }

    Error readEditableText(StringRef vfsPath, usize maxBytes, String& out, bool& outIsBinary) override {
        out.clear();
        outIsBinary = false;
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        auto fr = keel::fs_read_file(host.as_ref());
        if (fr.is_err()) return fr.error();
        const ByteRef bytes = fr.value().as_ref();
        if (bytes.size() > maxBytes) return Error{ErrorCode::InvalidArgument, 0};
        if (IsLikelyBinaryData(bytes)) {
            outIsBinary = true;
            return Error::ok();
        }
        out = String::from(StringRef(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        return Error::ok();
    }

    Error readTextConfig(StringRef vfsPath, String& out) override {
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        auto tr = keel::fs_read_text(host.as_ref());
        if (tr.is_err()) return tr.error();
        out = keel::move(tr.value());
        return Error::ok();
    }

    Error writeTextConfig(StringRef vfsPath, StringRef content) override {
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        const StringRef dir = keel::path_dirname(host.as_ref());
        if (!dir.empty()) keel::discard(keel::fs_create_dirs(dir));
        return keel::fs_write_text(host.as_ref(), content);
    }

    Error makeDir(StringRef vfsPath) override {
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        return keel::fs_create_dirs(host.as_ref());
    }

    Error removePath(StringRef vfsPath) override {
        String host;
        if (!resolveSafe(vfsPath, host)) return Error{ErrorCode::InvalidArgument, 0};
        return keel::fs_remove_all(host.as_ref());
    }

    Error renamePath(StringRef oldPath, StringRef newPath) override {
        String h1, h2;
        if (!resolveSafe(oldPath, h1) || !resolveSafe(newPath, h2)) return Error{ErrorCode::InvalidArgument, 0};
        return keel::fs_rename(h1.as_ref(), h2.as_ref());
    }

    Error copyFile(StringRef srcPath, StringRef dstPath) override {
        String h1, h2;
        if (!resolveSafe(srcPath, h1) || !resolveSafe(dstPath, h2)) return Error{ErrorCode::InvalidArgument, 0};
        return keel::fs_copy_file(h1.as_ref(), h2.as_ref());
    }

    bool launchApp(StringRef vfsPath, StringRef args, StringRef cwd, String& outMsg) override {
        DeckRunResult rr{};
        const bool ok = runAppCapture(vfsPath, args, cwd, rr);
        char mb[128]{};
        if (ok) {
            outMsg.assign(keel::format_buf(mb, "Launched {} (PID {}) -> exit {}",
                                           keel::path_basename(vfsPath), rr.pid, rr.exit_code));
        } else {
            outMsg = rr.stderr_text.empty() ? String::from("Launch failed") : keel::move(rr.stderr_text);
        }
        return ok;
    }

    bool runAppCapture(StringRef vfsPath, StringRef args, StringRef cwd, DeckRunResult& outRes) override {
        outRes = DeckRunResult{};
        if (vfsPath.ends_with(".m")) {
            String scriptOut;
            const bool ok = runMScript(vfsPath, scriptOut, 1u);
            outRes.pid = 0u;
            outRes.exit_code = ok ? 0 : 1;
            if (ok) outRes.stdout_text = keel::move(scriptOut);
            else outRes.stderr_text = keel::move(scriptOut);
            return ok;
        }
        String hostPath;
        if (!resolveSafe(vfsPath, hostPath) || !keel::fs_exists(hostPath.as_ref())) {
            outRes.exit_code = 127;
            outRes.stderr_text = keel::format("Executable not found: {}", vfsPath);
            return false;
        }
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        SimProc sp{};
        sp.pid = m_nextPid++;
        sp.name.assign(keel::path_basename(vfsPath));
        sp.cwd.assign(cwd.empty() ? StringRef("/data/apps") : cwd);
        sp.startMs = as<u64>(keel::monotonic_ns() / 1000000ULL);
        sp.endMs = sp.startMs + 12u;
        sp.exited = true;
        sp.exitCode = 0;
        char ob[256]{};
        sp.stdoutText.assign(keel::format_buf(
            ob, "Hello from cmdeck Ring-3 {}! pid={} cwd='{}' args='{}' uptime_ms={}\n",
            sp.name.as_ref(), sp.pid, sp.cwd.as_ref(), args,
            (sp.startMs - m_startMs) + 42000u
        ));
        outRes.pid = sp.pid;
        outRes.exit_code = sp.exitCode;
        outRes.stdout_text = sp.stdoutText.clone();
        m_procs.push_back(keel::move(sp));
        return true;
    }

    bool runMScript(StringRef vfsPath, String& outMsg, u64 sessionId) override {
        if (!m_m) return false;
        return m_m->runScriptFile(vfsPath, outMsg, sessionId);
    }

    bool loadDriver(StringRef vfsPath, String& outMsg) override {
        char mb[160]{};
        outMsg.assign(keel::format_buf(mb, "Driver {} already loaded (CMDECK_ABI OK, preview)", vfsPath));
        return true;
    }

    bool evalMRepl(StringRef line, String& outText, bool& outIsError, bool& outClearedScreen) override {
        if (!m_m) return false;
        return m_m->evalReplLine(line, outText, outIsError, outClearedScreen);
    }

    bool isMReplIncomplete(StringRef code) const noexcept override {
        return MSessionHost::isIncompleteInput(code);
    }

    void resetMRepl() override {
        if (m_m) m_m->resetRepl();
    }

    u64 createMSession(StringRef initialCwd) override {
        return m_m ? m_m->createSession(initialCwd) : 1u;
    }
    void closeMSession(u64 sessionId) override {
        if (m_m) m_m->closeSession(sessionId);
    }
    void resetMSession(u64 sessionId) override {
        if (m_m) m_m->resetSession(sessionId);
    }
    String getMSessionCwd(u64 sessionId) const override {
        return m_m ? m_m->getSessionCwd(sessionId) : String{};
    }
    void setMSessionCwd(u64 sessionId, StringRef vfsPath) override {
        if (m_m) m_m->setSessionCwd(sessionId, vfsPath);
    }
    bool evalMSession(u64 sessionId, StringRef line, String& outText, bool& outIsError, bool& outClearedScreen) override {
        if (!m_m) return false;
        return m_m->evalSessionLine(sessionId, line, outText, outIsError, outClearedScreen);
    }
    void listMSessionVars(u64 sessionId, Array<DeckWorkspaceVar>& out) const override {
        if (m_m) m_m->listSessionVariables(sessionId, out);
        else out.clear();
    }
    bool removeMSessionVar(u64 sessionId, StringRef varName) override {
        return m_m ? m_m->removeSessionVariable(sessionId, varName) : false;
    }
    void clearMSessionVars(u64 sessionId) override {
        if (m_m) m_m->clearSessionVariables(sessionId);
    }
    void completeMSession(u64 sessionId,
                          StringRef input,
                          usize cursorByte,
                          Array<String>& outCandidates,
                          usize& outReplaceStart,
                          usize& outReplaceEnd) const override {
        if (m_m) {
            m_m->completeSessionInput(sessionId, input, cursorByte, outCandidates, outReplaceStart, outReplaceEnd);
        } else {
            outCandidates.clear();
            outReplaceStart = cursorByte;
            outReplaceEnd = cursorByte;
        }
    }
    guikit::plot::IFigureHost* getMFigureHost(u64 sessionId) noexcept override {
        return m_m ? m_m->sessionFigureHost(sessionId) : nullptr;
    }
    void lockMFigures(u64 sessionId) const noexcept override {
        if (m_m) m_m->lockSessionFigures(sessionId);
    }
    void unlockMFigures(u64 sessionId) const noexcept override {
        if (m_m) m_m->unlockSessionFigures(sessionId);
    }
    bool supportsAsyncMEval() const noexcept override { return m_m != nullptr; }
    bool startMSessionEvalAsync(u64 sessionId, StringRef line) override {
        return m_m ? m_m->startSessionEvalAsync(sessionId, line) : false;
    }
    bool startMSessionScriptAsync(u64 sessionId, StringRef vfsPath) override {
        return m_m ? m_m->startSessionScriptAsync(sessionId, vfsPath) : false;
    }
    bool isMSessionBusy(u64 sessionId) const noexcept override {
        return m_m ? m_m->isSessionBusy(sessionId) : false;
    }
    void cancelMSessionEval(u64 sessionId) noexcept override {
        if (m_m) m_m->cancelSessionEval(sessionId);
    }
    bool pollMSessionAsync(u64 sessionId,
                           String& outStreamChunk,
                           bool& outClearedScreen,
                           bool& outFinished,
                           bool& outHadError,
                           String& outErrorText) override {
        return m_m
            ? m_m->pollSessionAsync(sessionId, outStreamChunk, outClearedScreen, outFinished, outHadError, outErrorText)
            : false;
    }

    bool isMRuntimeAvailable() const noexcept override { return m_m != nullptr; }

    bool supportsEmbeddedIde() const noexcept override {
        return m_m ? m_m->supportsEmbeddedIde() : false;
    }
    u64 spawnIdeWorkerChannel(keel::ipc::IpcChannel& outClientChannel) override {
        return m_m ? m_m->spawnIdeWorkerChannel(outClientChannel) : 0u;
    }
    void stopIdeWorkerChannel(u64 workerId) noexcept override {
        if (m_m) m_m->stopIdeWorkerChannel(workerId);
    }
    String resolveIdeHostPath(StringRef vfsPath) const override {
        return m_m ? m_m->resolveIdeHostPath(vfsPath) : String::from(vfsPath);
    }
    String toDeckVfsPath(StringRef ideOrVfsPath) const override {
        return m_m ? m_m->toDeckVfsPath(ideOrVfsPath) : String::from(ideOrVfsPath);
    }
    String defaultIdeWorkingDir() const override {
        return m_m ? m_m->defaultIdeWorkingDir() : String::from("/data/scripts");
    }
    void getDefaultIdeSearchPaths(Array<String>& outPaths) const override {
        if (m_m) m_m->getDefaultIdeSearchPaths(outPaths);
        else outPaths.clear();
    }

    void listRunningUiApps(Array<DeckRunningUiAppInfo>& out) const override {
        out.clear();
    }

    void renderRunningUiApp(u64, guikit::Context&) override {}

    void closeRunningUiApp(u64) override {}

    void pollAndSnapshot(DeckSystemSnapshot& out) override {
        const u64 nowMs = as<u64>(keel::monotonic_ns() / 1000000ULL);
        FixedString<32> ipSnap{};
        bool bootNextSnap = false;
        {
            keel::LockGuard<keel::Mutex> lk(m_mtx);
            ipSnap = m_ip;
            bootNextSnap = m_bootNextArmed;
        }
        out.arch.assign("x86_64");
        out.gpu_name.assign("Win32 OpenGL 3.3 (Preview)");
        out.audio_name.assign("realtek-alc (HD Audio)");
        out.nic_name.assign("realtek-r8168");
        out.ip_addr = ipSnap;
        out.mac_addr.assign("80:fa:5b:94:22:18");
        char ep[64]{};
        out.net_endpoint.assign(keel::format_buf(ep, "{}:7777 (r8168 up)", ipSnap.as_ref()));
        out.net_up = true;
        out.boot_mounted = true;
        out.data_mounted = true;
        out.fb_width = 1280u;
        out.fb_height = 800u;
        out.online_cpus = 16u;
        out.active_threads = 9u;
        out.ready_threads = 1u;
        out.context_switches = 184210u + (nowMs - m_startMs) * 4u;
        out.cpu_temp_c = 47;
        out.battery_pct = 96;
        out.ac_online = true;
        out.uptime_ms = (nowMs - m_startMs) + 42000u;
        out.total_ram_bytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
        out.used_ram_bytes = 214ULL * 1024ULL * 1024ULL;
        out.usb_irqs = 4281u;
        out.bootnext_supported = true;
        out.has_boot_current = true;
        out.boot_current = 0x0002u;
        out.has_boot_next = bootNextSnap;
        out.boot_next = bootNextSnap ? 0x0002u : 0x0000u;
        out.m_available = true;

        String efiPath, bakPath;
        if (resolveSafe("/boot/EFI/BOOT/BOOTX64.EFI", efiPath)) {
            if (auto st = keel::fs_stat(efiPath.as_ref()); st.is_ok()) {
                out.ota_efi_present = true;
                out.ota_efi_bytes = st.value().size;
            }
        }
        if (resolveSafe("/boot/EFI/BOOT/BOOTX64.EFI.BAK", bakPath)) {
            if (auto st = keel::fs_stat(bakPath.as_ref()); st.is_ok()) {
                out.ota_bak_present = true;
                out.ota_bak_bytes = st.value().size;
            }
        }

        out.disks.clear();
        DeckDiskInfo nvme{};
        nvme.name.assign("nvme0 (Kingston 512G)");
        nvme.block_count = 1000215216ULL;
        nvme.block_size = 512u;
        nvme.removable = false;
        nvme.write_protected = true;
        out.disks.push_back(nvme);

        DeckDiskInfo usb{};
        usb.name.assign("usb-msc0 (JetFlash 64G)");
        usb.block_count = 118110208ULL;
        usb.block_size = 512u;
        usb.removable = true;
        usb.write_protected = false;
        usb.mounted_boot = true;
        usb.mounted_data = true;
        out.disks.push_back(usb);

        out.drivers.clear();
        DeckDriverInfo d1{};
        d1.name.assign("diag_drv");
        d1.path.assign("/data/drivers/diag.drv");
        d1.mapped_pages = 6u;
        d1.ref_count = 1u;
        out.drivers.push_back(d1);

        out.usb_devices.clear();
        DeckUsbInfo u1{};
        u1.slot_id = 1u; u1.root_port = 5u; u1.speed = 2u; u1.vendor_id = 0x04F2u; u1.product_id = 0xB685u;
        u1.manufacturer.assign("Chicony"); u1.product.assign("USB Keyboard HID");
        out.usb_devices.push_back(u1);
        DeckUsbInfo u2{};
        u2.slot_id = 3u; u2.root_port = 20u; u2.speed = 4u; u2.vendor_id = 0x8564u; u2.product_id = 0x1000u;
        u2.manufacturer.assign("JetFlash"); u2.product.assign("Transcend 64GB USB-MSC");
        out.usb_devices.push_back(u2);

        out.pcie_devices.clear();
        out.pcie_devices.push_back(DeckPcieInfo{0x00u, 0x00u, 0x00u, 0x8086u, 0x9A36u, 0x06u, 0x00u, 0x00u});
        out.pcie_devices.push_back(DeckPcieInfo{0x00u, 0x02u, 0x00u, 0x8086u, 0x9A60u, 0x03u, 0x00u, 0x00u});
        out.pcie_devices.push_back(DeckPcieInfo{0x00u, 0x14u, 0x00u, 0x8086u, 0x43EDu, 0x0Cu, 0x03u, 0x30u});
        out.pcie_devices.push_back(DeckPcieInfo{0x00u, 0x1Fu, 0x03u, 0x8086u, 0x43C8u, 0x04u, 0x03u, 0x00u});
        out.pcie_devices.push_back(DeckPcieInfo{0x01u, 0x00u, 0x00u, 0x10ECu, 0x8168u, 0x02u, 0x00u, 0x00u});
        out.pcie_devices.push_back(DeckPcieInfo{0x02u, 0x00u, 0x00u, 0x2646u, 0x500Fu, 0x01u, 0x08u, 0x02u});

        out.processes.clear();
        {
            keel::LockGuard<keel::Mutex> lk(m_mtx);
            for (usize i = 0u; i < m_procs.size(); ++i) {
                const auto& sp = m_procs[i];
                DeckProcInfo pi{};
                pi.pid = sp.pid;
                pi.name = sp.name;
                pi.cwd = sp.cwd;
                pi.exited = sp.exited;
                pi.kill_requested = sp.killRequested;
                pi.exit_code = sp.exitCode;
                pi.elapsed_ms = (sp.exited ? sp.endMs : nowMs) - sp.startMs;
                pi.mapped_pages = 24u;
                pi.stdout_bytes = sp.stdoutText.size();
                pi.stderr_bytes = sp.stderrText.size();
                out.processes.push_back(pi);
            }
        }

        // Also show any active ActivityBar UI app slots inside the Processes list.
        Array<DeckRunningUiAppInfo> rApps{};
        listRunningUiApps(rApps);
        for (usize i = 0u; i < rApps.size(); ++i) {
            DeckProcInfo pi{};
            pi.pid = rApps[i].pid;
            pi.name.assign(rApps[i].title.as_ref());
            pi.cwd.assign("/data/scripts");
            pi.exited = false;
            pi.elapsed_ms = nowMs - m_startMs;
            pi.mapped_pages = 192u;
            out.processes.push_back(pi);
        }

        out.threads.clear();
        out.threads.push_back(DeckThreadInfo{1u, {"main"}, {"Blocked"}, {"Normal"}, false, 1u, 0u, 0u});
        out.threads.push_back(DeckThreadInfo{2u, {"cmdeck_shell"}, {"Running"}, {"Normal"}, false, 1u, 512u, 0u});
        out.threads.push_back(DeckThreadInfo{3u, {"usb_hotplug"}, {"Blocked"}, {"Normal"}, false, 2u, 32u, 0u});
        out.threads.push_back(DeckThreadInfo{4u, {"net_rx_poll"}, {"Ready"}, {"RealTime"}, false, 4u, 64u, 0u});
        out.threads.push_back(DeckThreadInfo{5u, {"remote_rpc"}, {"Blocked"}, {"Normal"}, false, 8u, 64u, 0u});
        out.threads.push_back(DeckThreadInfo{6u, {"idle0"}, {"Ready"}, {"Idle"}, true, 1u, 8u, 0u});
    }

    bool killProcess(u64 pid, String& outMsg) override {
        Array<DeckRunningUiAppInfo> rApps{};
        listRunningUiApps(rApps);
        for (usize i = 0u; i < rApps.size(); ++i) {
            if (rApps[i].pid == pid) {
                closeRunningUiApp(rApps[i].app_id);
                char mb[96]{};
                outMsg.assign(keel::format_buf(mb, "Closed UI app PID {}", pid));
                return true;
            }
        }
        outMsg.assign("Process already exited");
        return false;
    }

    void clearFinishedProcesses() override {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        usize i = 0u;
        while (i < m_procs.size()) {
            if (m_procs[i].exited) m_procs.erase(i);
            else ++i;
        }
    }

    void readProcessOutput(u64 pid, String& outStdout, String& outStderr) override {
        outStdout.clear();
        outStderr.clear();
        {
            keel::LockGuard<keel::Mutex> lk(m_mtx);
            for (usize i = 0u; i < m_procs.size(); ++i) {
                if (m_procs[i].pid == pid) {
                    outStdout = m_procs[i].stdoutText.clone();
                    outStderr = m_procs[i].stderrText.clone();
                    return;
                }
            }
        }
        outStdout.assign("(interactive UI app slot running in ActivityBar)");
    }

    void readKernelLog(String& outLog) override {
        String p;
        if (resolveSafe("/data/logs/boot.log", p)) {
            if (auto tr = keel::fs_read_text(p.as_ref()); tr.is_ok()) {
                outLog = keel::move(tr.value());
                return;
            }
        }
        outLog.assign("(kernel log empty)");
    }

    bool rescanUsbHotplug(String& outMsg) override {
        outMsg.assign("USB hotplug rescan complete (0 added, 0 removed)");
        return true;
    }

    bool applyNetworkIpv4(StringRef spec, String& outMsg) override {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        if (spec == "dhcp") {
            m_ip.assign("192.168.1.77");
            outMsg.assign("DHCP lease applied: 192.168.1.77");
            return true;
        }
        const usize slash = spec.find('/');
        m_ip.assign((slash == keel::kInvalidIndex) ? spec : spec.substr(0u, slash));
        char b[96]{};
        outMsg.assign(keel::format_buf(b, "Static IPv4 updated: {}", m_ip.as_ref()));
        return true;
    }

    bool armBootNext(String& outMsg) override {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        m_bootNextArmed = true;
        outMsg.assign("Armed BootNext=0x0002 (EFI_SUCCESS, preview)");
        return true;
    }

    bool clearBootNext(String& outMsg) override {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        m_bootNextArmed = false;
        outMsg.assign("BootNext cleared (EFI_SUCCESS, preview)");
        return true;
    }

    bool rollbackOtaEfi(String& outMsg) override {
        String curP, bakP;
        if (!resolveSafe("/boot/EFI/BOOT/BOOTX64.EFI", curP) || !resolveSafe("/boot/EFI/BOOT/BOOTX64.EFI.BAK", bakP)) {
            outMsg.assign("Invalid path");
            return false;
        }
        auto bak = keel::fs_read_file(bakP.as_ref());
        if (bak.is_err()) {
            outMsg.assign("BOOTX64.EFI.BAK not found");
            return false;
        }
        String peErr;
        if (!ValidatePeEfiBinary(bak.value().as_ref(), 0x8664u, peErr)) {
            outMsg = keel::move(peErr);
            return false;
        }
        const Error we = keel::fs_write_file(curP.as_ref(), bak.value().as_ref());
        if (we.is_err()) {
            outMsg.assign("Rollback write failed");
            return false;
        }
        outMsg.assign("Rolled back BOOTX64.EFI from verified .BAK");
        return true;
    }

    void requestPowerAction(DeckPowerAction act) noexcept override {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        m_power = act;
    }
    bool isHostPreview() const noexcept override { return true; }
    DeckPowerAction pendingPower() const noexcept {
        keel::LockGuard<keel::Mutex> lk(m_mtx);
        return m_power;
    }

private:
    mutable keel::Mutex m_mtx{};
    String m_root{};
    u64 m_startMs = 0u;
    u64 m_nextPid = 100u;
    FixedString<32> m_ip{"192.168.1.77"};
    bool m_bootNextArmed = false;
    DeckPowerAction m_power = DeckPowerAction::None;
    Array<SimProc> m_procs{};
    keel::UniquePtr<MSessionHost> m_m{};
};

class HeadlessSwWindow final : public guikit::IPlatformWindow {
public:
    HeadlessSwWindow(i32 w, i32 h) noexcept : m_w(w), m_h(h) {}

    bool Create(const guikit::PlatformWindowDesc&, guikit::Context&, guikit::WindowHostCallbacks) override { return true; }
    void Destroy() noexcept override {}
    bool PumpEvents(guikit::Context&, bool, i32) override { return true; }
    keel::UniquePtr<guikit::ICanvas> CreateDefaultCanvas() override { return guikit::sw::CreateSwCanvas(true); }
    i32 GetFramebufferWidth() const noexcept override { return m_w; }
    i32 GetFramebufferHeight() const noexcept override { return m_h; }
    f32 GetDpiScale() const noexcept override { return 1.0f; }
    StringRef GetPlatformName() const noexcept override { return "Headless SwCanvas"; }

private:
    i32 m_w = 1280;
    i32 m_h = 800;
};

#if defined(CMDECK_SHELL_HOST_HAS_IMAGEFILE)
[[nodiscard]] bool save_window_png(guikit::MainWindow& win, StringRef outPath) {
    win.StepRenderFrameNow();
    win.StepRenderFrameNow();
    Array<u32> rgba;
    u32 w = 0u;
    u32 h = 0u;
    if (!win.ReadFramebufferRgba(rgba, w, h) || w == 0u || h == 0u) return false;
    const keel::imagefile::ImageView view{
        .width = w,
        .height = h,
        .channels = 4u,
        .sample_type = keel::imagefile::SampleType::U8,
        .row_stride_bytes = as<usize>(w) * 4u,
        .pixels = ByteRef(reinterpret_cast<const u8*>(rgba.data()), rgba.size() * 4u),
    };
    return keel::imagefile::write_image(outPath, view).is_ok();
}

i32 dump_all_screenshots(StringRef rootDir, StringRef outDir) {
    keel::discard(keel::fs_create_dirs(outDir));
    guikit::sw::RegisterSwVectorBackend();

    HostSandboxDeckBackend backend(rootDir);
    DeckWorkbench wb(backend);

    guikit::MainWindowConfig wcfg{};
    wcfg.title = "cmdeck OS v0.2 — Preview";
    wcfg.width = 1280;
    wcfg.height = 800;
    wcfg.highDpi = false;
    wcfg.vsync = false;
    wcfg.reactiveMode = false;

    guikit::MainWindow win(wcfg, keel::make_unique<HeadlessSwWindow>(1280, 800), guikit::sw::CreateSwCanvas(true));
    if (!win.Initialize()) {
        keel::println("error: failed to initialize headless MainWindow");
        return 1;
    }
    win.SetRenderCallback([&](guikit::Context& ui) { wb.Render(ui, &win); });

    // Pre-populate Terminal with two isolated sessions, OS commands, and Workspace variables.
    wb.RefreshAll(&win);
    keel::discard(wb.CreateTerminalSession("/boot/EFI/BOOT"));
    wb.SetActiveTerminalSession(0u);
    wb.SubmitTerminalLine("cd /data/scripts");
    wb.SubmitTerminalLine("ls");
    wb.SubmitTerminalLine("t = linspace(0, 1, 200);");
    wb.SubmitTerminalLine("sig = sin(2 * pi * 3 * t) + 0.35 * cos(2 * pi * 9 * t);");
    wb.SubmitTerminalLine("gain = 42");
    wb.SubmitTerminalLine("host = uname");
    wb.RefreshAll(&win);

    bool allOk = true;
    auto snap = [&](StringRef file) {
        const String p = keel::path_join(outDir, file);
        const bool ok = save_window_png(win, p.as_ref());
        keel::println("[SHOT] {} -> {}", file, ok ? "OK" : "FAIL");
        if (!ok) allOk = false;
    };

    wb.SetSection(DeckSection::Shortcuts);
    snap("01_shortcuts.png");

    wb.SetSection(DeckSection::Commander);
    wb.SetCommanderPanePath(0u, "/data/scripts", "signals.m");
    wb.SetCommanderPanePath(1u, "/boot/EFI/BOOT");
    wb.SetCommanderQuickView(false);
    snap("02_commander.png");

    keel::discard(wb.OpenCommanderEditor("/data/scripts/signals.m"));
    snap("02b_commander_editor.png");
    wb.CloseCommanderSubView();

    if (wb.RunScriptInModal("/data/scripts/signals.m")) {
        for (u32 spin = 0u; spin < 250u; ++spin) {
            win.StepRenderFrameNow();
            if (!wb.ScriptRunnerModal().IsBusy() && wb.ScriptRunnerModal().FigureCount() >= 2u) {
                break;
            }
            keel::sleep_ns(8000000ULL);
        }
        snap("02c_script_run_console.png");
        wb.ScriptRunnerModal().SetActiveTab(ScriptRunTab::Figures);
        for (u32 k = 0u; k < 10u; ++k) {
            win.StepRenderFrameNow();
            keel::sleep_ns(5000000ULL);
        }
        snap("02d_script_run_figures.png");
        wb.ScriptRunnerModal().SetActiveTab(ScriptRunTab::Workspace);
        for (u32 k = 0u; k < 10u; ++k) {
            win.StepRenderFrameNow();
            keel::sleep_ns(5000000ULL);
        }
        snap("02e_script_run_workspace.png");
        wb.ScriptRunnerModal().Close();
    }

    if (wb.IsIdeAvailable()) {
        keel::discard(wb.OpenFileInIde("/data/scripts/signals.m"));
        for (u32 k = 0u; k < 15u; ++k) {
            win.StepRenderFrameNow();
            keel::sleep_ns(6000000ULL);
        }
        snap("03a_ide.png");
    }

    wb.SetSection(DeckSection::Terminal);
    snap("03b_terminal_m.png");

    wb.SetSection(DeckSection::Processes);
    wb.SetProcessesTab(0);
    wb.SetSelectedPid(100u);
    snap("05_processes.png");

    wb.SetSection(DeckSection::Hardware);
    wb.SetHardwareTab(0);
    snap("06_hardware.png");

    wb.SetSection(DeckSection::Settings);
    snap("07_settings.png");

    wb.SetPowerModalOpen(true);
    snap("08_power_modal.png");

    win.Shutdown();
    return allOk ? 0 : 1;
}
#endif

} // namespace

i32 main(i32 argc, char* argv[]) {
    String rootDir;
    if (auto exe = keel::fs_exe_dir(); exe.is_ok()) {
        rootDir = keel::path_join(exe.value().as_ref(), "cmdeck_host_rootfs");
    } else {
        rootDir.assign("cmdeck_host_rootfs");
    }
    String dumpDir;

    for (i32 i = 1; i < argc; ++i) {
        const StringRef a(argv[i]);
        if (a == "--root" && i + 1 < argc) {
            rootDir.assign(StringRef(argv[++i]));
        } else if (a == "--dump-screenshots" && i + 1 < argc) {
            dumpDir.assign(StringRef(argv[++i]));
        }
    }

    if (!dumpDir.empty()) {
#if defined(CMDECK_SHELL_HOST_HAS_IMAGEFILE)
        return dump_all_screenshots(rootDir.as_ref(), dumpDir.as_ref());
#else
        keel::println("error: keel::imagefile not linked");
        return 1;
#endif
    }

    guikit::native::RegisterNativePlatform();
    HostSandboxDeckBackend backend(rootDir.as_ref());
    DeckWorkbench wb(backend);

    guikit::MainWindowConfig wcfg{};
    wcfg.title = "cmdeck OS v0.2 — Workbench (Native Preview)";
    wcfg.width = 1280;
    wcfg.height = 800;
    wcfg.highDpi = true;
    wcfg.vsync = true;
    wcfg.reactiveMode = false;
    guikit::MainWindow win(wcfg);

    const i32 rc = win.Run([&](guikit::Context& ui) {
        wb.Render(ui, &win);
    });
    return rc;
}
