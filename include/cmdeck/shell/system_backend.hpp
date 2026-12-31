#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "guikit/context.hpp"
#include "guikit/plot/i_figure_host.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/ref.h"
#include "keel/string.h"

namespace keel::ipc {
class IpcChannel;
} // namespace keel::ipc

namespace cmdeck::shell {

class IDeckSystemBackend {
public:
    virtual ~IDeckSystemBackend() noexcept = default;

    // --- VFS / Storage ---
    [[nodiscard]] virtual keel::Error listDir(keel::StringRef vfsPath, keel::Array<DeckDirEntry>& out) = 0;
    [[nodiscard]] virtual keel::Error readTextPreview(keel::StringRef vfsPath, keel::usize maxBytes, keel::String& out) = 0;
    [[nodiscard]] virtual keel::Error readEditableText(keel::StringRef vfsPath, keel::usize maxBytes, keel::String& out, bool& outIsBinary) = 0;
    [[nodiscard]] virtual keel::Error readTextConfig(keel::StringRef vfsPath, keel::String& out) = 0;
    [[nodiscard]] virtual keel::Error writeTextConfig(keel::StringRef vfsPath, keel::StringRef content) = 0;
    [[nodiscard]] virtual keel::Error makeDir(keel::StringRef vfsPath) = 0;
    [[nodiscard]] virtual keel::Error removePath(keel::StringRef vfsPath) = 0;
    [[nodiscard]] virtual keel::Error renamePath(keel::StringRef oldPath, keel::StringRef newPath) = 0;
    [[nodiscard]] virtual keel::Error copyFile(keel::StringRef srcPath, keel::StringRef dstPath) = 0;

    // --- Execution / M Runtime ---
    [[nodiscard]] virtual bool launchApp(keel::StringRef vfsPath, keel::StringRef args, keel::StringRef cwd, keel::String& outMsg) = 0;
    [[nodiscard]] virtual bool runMScript(keel::StringRef vfsPath, keel::String& outMsg, keel::u64 sessionId = 1u) = 0;
    [[nodiscard]] virtual bool loadDriver(keel::StringRef vfsPath, keel::String& outMsg) = 0;
    [[nodiscard]] virtual bool evalMRepl(keel::StringRef line, keel::String& outText, bool& outIsError, bool& outClearedScreen) = 0;
    [[nodiscard]] virtual bool isMReplIncomplete(keel::StringRef code) const noexcept {
        keel::discard(code);
        return false;
    }
    virtual void resetMRepl() = 0;
    [[nodiscard]] virtual bool isMRuntimeAvailable() const noexcept = 0;

    // --- Multi-Session M Terminal, Workspace & Figures ---
    [[nodiscard]] virtual keel::u64 createMSession(keel::StringRef initialCwd = "/data") {
        keel::discard(initialCwd);
        return 1u;
    }
    virtual void closeMSession(keel::u64 sessionId) {
        keel::discard(sessionId);
    }
    virtual void resetMSession(keel::u64 sessionId) {
        if (sessionId <= 1u) resetMRepl();
    }
    [[nodiscard]] virtual keel::String getMSessionCwd(keel::u64 sessionId) const {
        keel::discard(sessionId);
        return keel::String{};
    }
    virtual void setMSessionCwd(keel::u64 sessionId, keel::StringRef vfsPath) {
        keel::discard(sessionId);
        keel::discard(vfsPath);
    }
    [[nodiscard]] virtual bool evalMSession(keel::u64 sessionId,
                                            keel::StringRef line,
                                            keel::String& outText,
                                            bool& outIsError,
                                            bool& outClearedScreen) {
        keel::discard(sessionId);
        return evalMRepl(line, outText, outIsError, outClearedScreen);
    }
    virtual void listMSessionVars(keel::u64 sessionId, keel::Array<DeckWorkspaceVar>& out) const {
        keel::discard(sessionId);
        out.clear();
    }
    virtual bool removeMSessionVar(keel::u64 sessionId, keel::StringRef varName) {
        keel::discard(sessionId);
        keel::discard(varName);
        return false;
    }
    virtual void clearMSessionVars(keel::u64 sessionId) {
        resetMSession(sessionId);
    }
    virtual void completeMSession(keel::u64 sessionId,
                                  keel::StringRef input,
                                  keel::usize cursorByte,
                                  keel::Array<keel::String>& outCandidates,
                                  keel::usize& outReplaceStart,
                                  keel::usize& outReplaceEnd) const {
        keel::discard(sessionId);
        keel::discard(input);
        outCandidates.clear();
        outReplaceStart = cursorByte;
        outReplaceEnd = cursorByte;
    }
    [[nodiscard]] virtual guikit::plot::IFigureHost* getMFigureHost(keel::u64 sessionId) noexcept {
        keel::discard(sessionId);
        return nullptr;
    }
    virtual void lockMFigures(keel::u64 sessionId) const noexcept {
        keel::discard(sessionId);
    }
    virtual void unlockMFigures(keel::u64 sessionId) const noexcept {
        keel::discard(sessionId);
    }
    [[nodiscard]] virtual bool supportsAsyncMEval() const noexcept {
        return false;
    }
    [[nodiscard]] virtual bool startMSessionEvalAsync(keel::u64 sessionId, keel::StringRef line) {
        keel::discard(sessionId);
        keel::discard(line);
        return false;
    }
    [[nodiscard]] virtual bool startMSessionScriptAsync(keel::u64 sessionId, keel::StringRef vfsPath) {
        keel::discard(sessionId);
        keel::discard(vfsPath);
        return false;
    }
    [[nodiscard]] virtual bool isMSessionBusy(keel::u64 sessionId) const noexcept {
        keel::discard(sessionId);
        return false;
    }
    virtual void cancelMSessionEval(keel::u64 sessionId) noexcept {
        keel::discard(sessionId);
    }
    [[nodiscard]] virtual bool pollMSessionAsync(keel::u64 sessionId,
                                                 keel::String& outStreamChunk,
                                                 bool& outClearedScreen,
                                                 bool& outFinished,
                                                 bool& outHadError,
                                                 keel::String& outErrorText) {
        keel::discard(sessionId);
        outStreamChunk.clear();
        outClearedScreen = false;
        outFinished = false;
        outHadError = false;
        outErrorText.clear();
        return false;
    }

    // --- Running UI App Slots ---
    virtual void listRunningUiApps(keel::Array<DeckRunningUiAppInfo>& out) const = 0;
    virtual void renderRunningUiApp(keel::u64 appId, guikit::Context& ui) = 0;
    virtual void closeRunningUiApp(keel::u64 appId) = 0;

    // --- Processes & Telemetry ---
    virtual void pollAndSnapshot(DeckSystemSnapshot& out) = 0;
    [[nodiscard]] virtual bool killProcess(keel::u64 pid, keel::String& outMsg) = 0;
    virtual void clearFinishedProcesses() = 0;
    virtual void readProcessOutput(keel::u64 pid, keel::String& outStdout, keel::String& outStderr) = 0;
    virtual void readKernelLog(keel::String& outLog) = 0;
    [[nodiscard]] virtual bool rescanUsbHotplug(keel::String& outMsg) = 0;

    // --- Settings & Power ---
    [[nodiscard]] virtual bool applyNetworkIpv4(keel::StringRef spec, keel::String& outMsg) = 0;
    [[nodiscard]] virtual bool armBootNext(keel::String& outMsg) = 0;
    [[nodiscard]] virtual bool clearBootNext(keel::String& outMsg) = 0;
    [[nodiscard]] virtual bool rollbackOtaEfi(keel::String& outMsg) = 0;
    virtual void requestPowerAction(DeckPowerAction act) noexcept = 0;
    [[nodiscard]] virtual bool isHostPreview() const noexcept = 0;

    // --- Embedded In-Process NumKit IDE & Isolated Script/Inspector Workers ---
    [[nodiscard]] virtual bool supportsEmbeddedIde() const noexcept { return false; }
    [[nodiscard]] virtual keel::u64 spawnIdeWorkerChannel(keel::ipc::IpcChannel& outClientChannel) {
        keel::discard(outClientChannel);
        return 0u;
    }
    virtual void stopIdeWorkerChannel(keel::u64 workerId) noexcept {
        keel::discard(workerId);
    }
    [[nodiscard]] virtual keel::String resolveIdeHostPath(keel::StringRef vfsPath) const {
        return keel::String::from(vfsPath);
    }
    [[nodiscard]] virtual keel::String toDeckVfsPath(keel::StringRef ideOrVfsPath) const {
        return keel::String::from(ideOrVfsPath);
    }
    [[nodiscard]] virtual keel::String defaultIdeWorkingDir() const {
        return keel::String::from("/data/scripts");
    }
    virtual void getDefaultIdeSearchPaths(keel::Array<keel::String>& outPaths) const {
        outPaths.clear();
    }
};

struct FigureHostLockGuard {
    const IDeckSystemBackend& backend;
    keel::u64 sessionId = 0u;

    FigureHostLockGuard(const IDeckSystemBackend& b, keel::u64 sid) noexcept
        : backend(b), sessionId(sid) {
        backend.lockMFigures(sessionId);
    }
    ~FigureHostLockGuard() noexcept {
        backend.unlockMFigures(sessionId);
    }

    FigureHostLockGuard(const FigureHostLockGuard&) = delete;
    FigureHostLockGuard& operator=(const FigureHostLockGuard&) = delete;
};

} // namespace cmdeck::shell
