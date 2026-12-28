#pragma once

#include "keel/core.h"
#include "keel/ref.h"
#include "keel/string.h"

#if defined(KEEL_FREESTANDING)
#include "keel/atomic.h"
#include "cmdeck/kernel/net_stack.h"
#include "cmdeck/kernel/device_manager.h"
#include "keel/sync.h"
#endif

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

/// Validates that `peBytes` is a well-formed PE32+ EFI executable matching the target machine.
[[nodiscard]] bool ValidatePeEfiBinary(
    keel::ByteRef peBytes,
    keel::u16 expectedMachine,
    keel::String& outError
) noexcept;

#if defined(KEEL_FREESTANDING)

/// Bare-metal TCP + UDP network debug & GUI automation server (default port 7777).
/// Serves NDJSON JSON-RPC 2.0 requests for `sys.*`, `hw.*`, `gpu.*`, `fs.*`, `ota.*`, `kmod.*`, `shell.exec`, and
/// forwards `ui.*`, `input.*`, `action.*`, `app.*`, `gpu.compare_sw` to the bound `guikit::MainWindow`.
class CmdeckRemoteServer {
public:
    static constexpr keel::u16 kDefaultPort = 7777u;

    CmdeckRemoteServer() noexcept = default;
    ~CmdeckRemoteServer() noexcept { Stop(); }

    CmdeckRemoteServer(const CmdeckRemoteServer&) = delete;
    CmdeckRemoteServer& operator=(const CmdeckRemoteServer&) = delete;

    [[nodiscard]] bool Start(
        cmdeck::DeviceManager& session,
        keel::StringRef appName,
        keel::u16 port = kDefaultPort
    ) noexcept;
    void Stop() noexcept;

    void BindMainWindow(guikit::MainWindow* window) noexcept;
    [[nodiscard]] bool IsRunning() const noexcept { return m_running.load(keel::MemoryOrder::Acquire); }
    [[nodiscard]] keel::u16 Port() const noexcept { return m_port; }

private:
    static void ServerThreadEntry(void* arg) noexcept;
    void ServerLoop() noexcept;
    void HandleDiscoveryPacket(keel::u64 udpHandle, const cmdeck::NetEndpoint& src, keel::ByteRef payload) noexcept;
    void DispatchRequest(keel::StringRef line, keel::String& outLine) noexcept;

    void HandleSys(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);
    void HandleHw(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);
    void HandleFs(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);
    void HandleOta(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);
    void HandleKmod(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);
    void HandleShell(keel::StringRef idRaw, keel::StringRef method, const void* paramsPtr, keel::String& out);

    cmdeck::DeviceManager* m_session{nullptr};
    keel::FixedString<48> m_appName{"guikit_bare"};
    keel::u16 m_port{kDefaultPort};
    keel::Atomic<bool> m_running{false};
    keel::Atomic<bool> m_stop{false};
    keel::Atomic<keel::u8> m_pendingPowerAction{0u}; // 0=none, 1=reboot, 2=poweroff
    keel::u64 m_threadHandle{0u};
    keel::u64 m_wakeWriteHandle{cmdeck::kInvalidNetHandle};

    mutable keel::Mutex m_winMu{};
    guikit::MainWindow* m_window{nullptr};
};

[[nodiscard]] CmdeckRemoteServer* GetActiveRemoteServer() noexcept;
void SetActiveRemoteServer(CmdeckRemoteServer* server) noexcept;

#endif // KEEL_FREESTANDING

} // namespace cmdeck::shell
