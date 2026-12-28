#pragma once

#include "cmdeck/shell/deck_workbench.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/optional.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"

namespace cmdeck::shell {

// Typed C++20 provider exposing cmdeck OS state/actions to the NumKit `os = use("os")` package.
// Method signatures mirror `IDeckSystemBackend` where they overlap so backends can implement both directly.
class INkOsProvider {
public:
    virtual ~INkOsProvider() noexcept = default;

    [[nodiscard]] virtual String uname() const { return String::from("cmdeck 0.2"); }
    [[nodiscard]] virtual u64 uptimeMs() const noexcept { return 0u; }
    [[nodiscard]] virtual keel::Optional<i32> cpuTempC() const noexcept { return keel::kNullOpt; }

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

// Manages the single unified `numkit::nk_lang` engine (typed `ReplSession`, `/data/numkit/packages`
// plugin search path, typed native `os = use("os")` module, and embedded `use("ui")` app slots
// hosted via `numkit::nk_ui::EmbeddedUiAppManager` on `cmdeck`'s ActivityBar).
class NkSessionHost {
public:
    NkSessionHost(StringRef sandboxRoot, INkOsProvider& osProvider);
    ~NkSessionHost() noexcept;

    NkSessionHost(const NkSessionHost&) = delete;
    NkSessionHost& operator=(const NkSessionHost&) = delete;

    [[nodiscard]] static bool isIncompleteInput(StringRef code) noexcept;

    // Evaluates one line in the persistent `nk>` REPL session (`evalSourceSafe` + preserved imports/defs/vars).
    [[nodiscard]] bool evalReplLine(StringRef line,
                                    String& outText,
                                    bool& outIsError,
                                    u64& outOpenedUiAppId);
    void resetRepl();

    // Runs a `.nk` script file (if it calls `ui.run(...)`, mounts it as a live UI app slot and returns immediately).
    [[nodiscard]] bool runScriptFile(StringRef vfsPath,
                                     String& outMsg,
                                     u64& outOpenedUiAppId);

    // Running UI app slots mounted via `.nk` `use("ui")`.
    [[nodiscard]] usize listRunningApps(MutArrayRef<DeckRunningUiAppInfo> out) const;
    void renderRunningApp(u64 appId, guikit::Context& ui);
    void closeRunningApp(u64 appId);
    void closeAllApps() noexcept;

    [[nodiscard]] StringRef sandboxRoot() const noexcept { return m_sandboxRoot.as_ref(); }
    [[nodiscard]] StringRef packagesDir() const noexcept { return m_packagesDir.as_ref(); }

private:
    struct Impl;
    UniquePtr<Impl> m_impl;
    String m_sandboxRoot{};
    String m_packagesDir{};
};

} // namespace cmdeck::shell
