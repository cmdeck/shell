#pragma once

#include "cmdeck/shell/deck_workbench.hpp"
#include "guikit/plot/i_figure_host.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/optional.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"

namespace keel::ipc {
class IpcChannel;
} // namespace keel::ipc

namespace cmdeck::shell {

// Typed C++20 provider exposing cmdeck OS state, VFS, and process actions to M terminal builtins.
// Method signatures intentionally align with `IDeckSystemBackend` so a single backend can implement both.
class IMOsProvider {
public:
    virtual ~IMOsProvider() noexcept = default;

    [[nodiscard]] virtual String uname() const { return String::from("cmdeck 0.2"); }
    [[nodiscard]] virtual u64 uptimeMs() const noexcept { return 0u; }
    [[nodiscard]] virtual keel::Optional<i32> cpuTempC() const noexcept { return keel::kNullOpt; }

    // --- VFS operations (cwd-resolved per terminal session) ---
    [[nodiscard]] virtual bool hasCustomVfs() const noexcept { return false; }
    [[nodiscard]] virtual bool isDirectory(StringRef vfsPath) const {
        keel::discard(vfsPath);
        return false;
    }
    [[nodiscard]] virtual bool queryDiskSpace(StringRef vfsPath,
                                              u64& outTotal,
                                              u64& outFree,
                                              u64& outAvail) const noexcept {
        keel::discard(vfsPath);
        outTotal = 0u;
        outFree = 0u;
        outAvail = 0u;
        return false;
    }
    [[nodiscard]] virtual Error listDir(StringRef vfsPath, Array<DeckDirEntry>& out) {
        keel::discard(vfsPath);
        out.clear();
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error readTextConfig(StringRef vfsPath, String& out) {
        keel::discard(vfsPath);
        out.clear();
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error writeTextConfig(StringRef vfsPath, StringRef content) {
        keel::discard(vfsPath);
        keel::discard(content);
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error makeDir(StringRef vfsPath) {
        keel::discard(vfsPath);
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error removePath(StringRef vfsPath) {
        keel::discard(vfsPath);
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error renamePath(StringRef oldPath, StringRef newPath) {
        keel::discard(oldPath);
        keel::discard(newPath);
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }
    [[nodiscard]] virtual Error copyFile(StringRef srcPath, StringRef dstPath) {
        keel::discard(srcPath);
        keel::discard(dstPath);
        return Error{keel::ErrorCode::InvalidArgument, 0};
    }

    // --- Telemetry & Process Execution ---
    virtual void pollAndSnapshot(DeckSystemSnapshot& out) { out = DeckSystemSnapshot{}; }
    [[nodiscard]] virtual bool loadDriver(StringRef vfsPath, String& outMsg) {
        keel::discard(vfsPath);
        outMsg.assign("Driver loading unavailable");
        return false;
    }
    [[nodiscard]] virtual bool launchApp(StringRef vfsPath, StringRef args, StringRef cwd, String& outMsg) {
        keel::discard(vfsPath);
        keel::discard(args);
        keel::discard(cwd);
        outMsg.assign("Process spawning unavailable");
        return false;
    }
    [[nodiscard]] virtual bool runAppCapture(StringRef vfsPath,
                                             StringRef args,
                                             StringRef cwd,
                                             DeckRunResult& outRes) {
        outRes = DeckRunResult{};
        String msg;
        if (!launchApp(vfsPath, args, cwd, msg)) {
            outRes.exit_code = -1;
            outRes.stderr_text = keel::move(msg);
            return false;
        }
        outRes.exit_code = 0;
        outRes.stdout_text = keel::move(msg);
        return true;
    }
    [[nodiscard]] virtual bool killProcess(u64 pid, String& outMsg) {
        keel::discard(pid);
        outMsg.assign("Process control unavailable");
        return false;
    }
    [[nodiscard]] virtual bool applyNetworkIpv4(StringRef spec, String& outMsg) {
        keel::discard(spec);
        outMsg.assign("Network configuration unavailable");
        return false;
    }
    [[nodiscard]] virtual bool armBootNext(String& outMsg) {
        outMsg.assign("UEFI BootNext unavailable");
        return false;
    }
    [[nodiscard]] virtual bool clearBootNext(String& outMsg) {
        outMsg.assign("UEFI BootNext unavailable");
        return false;
    }
    virtual void readKernelLog(String& outLog) { outLog.clear(); }
    virtual void requestPowerAction(DeckPowerAction act) noexcept { keel::discard(act); }
};

// Manages multiple isolated `numkit::m_lang` terminal sessions (each with its own `Engine`,
// working directory `cwd`, Workspace variables, and `guikit::plot::IFigureHost`),
// plus `/data/scripts` and `/data/m/packages` `.m` search paths.
class MSessionHost {
public:
    MSessionHost(StringRef sandboxRoot, IMOsProvider& osProvider);
    ~MSessionHost() noexcept;

    MSessionHost(const MSessionHost&) = delete;
    MSessionHost& operator=(const MSessionHost&) = delete;

    [[nodiscard]] static bool isIncompleteInput(StringRef code) noexcept;

    // Default session (`sessionId == 1`) convenience wrappers.
    [[nodiscard]] bool evalReplLine(StringRef line,
                                    String& outText,
                                    bool& outIsError,
                                    bool& outClearedScreen);
    void resetRepl();

    // Multi-session REPL lifecycle, `cwd`, Workspace introspection, Tab-completion, and `IFigureHost`.
    [[nodiscard]] u64 createSession(StringRef initialCwd = "/data");
    void closeSession(u64 sessionId);
    void resetSession(u64 sessionId);
    [[nodiscard]] String getSessionCwd(u64 sessionId) const;
    void setSessionCwd(u64 sessionId, StringRef vfsPath);
    [[nodiscard]] bool evalSessionLine(u64 sessionId,
                                       StringRef line,
                                       String& outText,
                                       bool& outIsError,
                                       bool& outClearedScreen);
    void listSessionVariables(u64 sessionId, Array<DeckWorkspaceVar>& out) const;
    bool removeSessionVariable(u64 sessionId, StringRef varName);
    void clearSessionVariables(u64 sessionId);
    void completeSessionInput(u64 sessionId,
                              StringRef input,
                              usize cursorByte,
                              Array<String>& outCandidates,
                              usize& outReplaceStart,
                              usize& outReplaceEnd) const;
    [[nodiscard]] guikit::plot::IFigureHost* sessionFigureHost(u64 sessionId) noexcept;
    void lockSessionFigures(u64 sessionId) const noexcept;
    void unlockSessionFigures(u64 sessionId) const noexcept;

    // Runs a `.m` script file in the active/default session (so variables & figures update live).
    [[nodiscard]] bool runScriptFile(StringRef vfsPath,
                                     String& outMsg,
                                     u64 sessionId = 1u);

    // Non-blocking background evaluation & cancellation (`Ctrl+C` / `Stop`) per terminal session.
    [[nodiscard]] bool startSessionEvalAsync(u64 sessionId, StringRef line);
    [[nodiscard]] bool startSessionScriptAsync(u64 sessionId, StringRef vfsPath);
    [[nodiscard]] bool isSessionBusy(u64 sessionId) const noexcept;
    void cancelSessionEval(u64 sessionId) noexcept;
    [[nodiscard]] bool pollSessionAsync(u64 sessionId,
                                        String& outStreamChunk,
                                        bool& outClearedScreen,
                                        bool& outFinished,
                                        bool& outHadError,
                                        String& outErrorText);

    [[nodiscard]] StringRef sandboxRoot() const noexcept { return m_sandboxRoot.as_ref(); }
    [[nodiscard]] StringRef packagesDir() const noexcept { return m_packagesDir.as_ref(); }

    // Embedded in-process `numkit::ide::IdeSession` worker lifecycle & path mapping.
    [[nodiscard]] bool supportsEmbeddedIde() const noexcept;
    [[nodiscard]] u64 spawnIdeWorkerChannel(keel::ipc::IpcChannel& outClientChannel);
    void stopIdeWorkerChannel(u64 workerId) noexcept;
    [[nodiscard]] String resolveIdeHostPath(StringRef vfsPath) const;
    [[nodiscard]] String toDeckVfsPath(StringRef ideOrVfsPath) const;
    [[nodiscard]] String defaultIdeWorkingDir() const;
    void getDefaultIdeSearchPaths(Array<String>& outPaths) const;

private:
    struct Impl;
    UniquePtr<Impl> m_impl;
    String m_sandboxRoot{};
    String m_packagesDir{};
};

} // namespace cmdeck::shell
