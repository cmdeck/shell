#include "cmdeck/shell/remote_server.hpp"
#include "cmdeck/kernel/driver_loader.h"

#include "guikit/app/automation.hpp"
#include "guikit/app/main_window.hpp"
#include "keel/format.h"
#include "keel/json.h"
#include "keel/static_array.h"

#if defined(KEEL_FREESTANDING)
#include "cmdeck/kernel/arch.h"
#include "cmdeck/kernel/console_log.h"
#include "cmdeck/kernel/laptop_power.h"
#include "cmdeck/kernel/net_stack.h"
#include "cmdeck/kernel/process.h"
#include "cmdeck/kernel/sched.h"
#include "cmdeck/kernel/vfs.h"
#endif

namespace cmdeck::shell {
using namespace guikit;

namespace {

[[nodiscard]] keel::u16 ReadLe16(const keel::u8* p) noexcept {
    return keel::as<keel::u16>(p[0]) | keel::as<keel::u16>(keel::as<keel::u16>(p[1]) << 8u);
}

[[nodiscard]] keel::u32 ReadLe32(const keel::u8* p) noexcept {
    return keel::as<keel::u32>(p[0]) |
           (keel::as<keel::u32>(p[1]) << 8u) |
           (keel::as<keel::u32>(p[2]) << 16u) |
           (keel::as<keel::u32>(p[3]) << 24u);
}

[[nodiscard]] keel::String ExtractIdRawJson(const keel::json::Value& root) {
    keel::String out;
    const auto* idVal = root.find("id");
    if (!idVal || idVal->is_null()) {
        out.assign("null");
        return out;
    }
    keel::json::Writer w(out);
    if (idVal->is_string()) w.string_value(idVal->str_or());
    else if (idVal->is_uint()) w.uint_value(idVal->u64_or());
    else if (idVal->is_int()) w.int_value(idVal->i64_or());
    else w.null_value();
    w.finish();
    return out;
}

[[nodiscard]] keel::StringRef CurrentArchName() noexcept {
#if defined(__x86_64__)
    return "x86_64";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__riscv)
    return "riscv64";
#elif defined(__loongarch__)
    return "loongarch64";
#else
    return "unknown";
#endif
}

[[nodiscard]] keel::u16 ExpectedEfiMachine() noexcept {
#if defined(__x86_64__)
    return 0x8664u;
#elif defined(__aarch64__)
    return 0xAA64u;
#elif defined(__riscv)
    return 0x5064u;
#elif defined(__loongarch__)
    return 0x6264u;
#else
    return 0u;
#endif
}

[[nodiscard]] keel::StringRef DefaultBootEfiPath() noexcept {
#if defined(__x86_64__)
    return "/boot/EFI/BOOT/BOOTX64.EFI";
#elif defined(__aarch64__)
    return "/boot/EFI/BOOT/BOOTAA64.EFI";
#elif defined(__riscv)
    return "/boot/EFI/BOOT/BOOTRISCV64.EFI";
#elif defined(__loongarch__)
    return "/boot/EFI/BOOT/BOOTLOONGARCH64.EFI";
#else
    return "/boot/EFI/BOOT/BOOTX64.EFI";
#endif
}

} // namespace

bool ValidatePeEfiBinary(
    keel::ByteRef peBytes,
    keel::u16 expectedMachine,
    keel::String& outError
) noexcept {
    outError.clear();
    if (peBytes.size() < 4096u) {
        outError.assign("EFI image too small (< 4096 bytes)");
        return false;
    }
    if (peBytes[0] != 'M' || peBytes[1] != 'Z') {
        outError.assign("Missing MZ DOS signature");
        return false;
    }
    const keel::u32 peOff = ReadLe32(peBytes.data() + 0x3Cu);
    if (keel::as<keel::usize>(peOff) + 24u > peBytes.size()) {
        outError.assign("Invalid PE header offset");
        return false;
    }
    if (peBytes[peOff] != 'P' || peBytes[peOff + 1u] != 'E' ||
        peBytes[peOff + 2u] != 0u || peBytes[peOff + 3u] != 0u) {
        outError.assign("Missing PE\\0\\0 signature");
        return false;
    }
    const keel::u16 machine = ReadLe16(peBytes.data() + peOff + 4u);
    if (expectedMachine != 0u && machine != expectedMachine) {
        char buf[64]{};
        outError.assign(keel::format_buf(buf, "PE machine mismatch: got 0x{:04x}, expected 0x{:04x}",
                                         machine, expectedMachine));
        return false;
    }
    return true;
}

#if defined(KEEL_FREESTANDING)

namespace {
CmdeckRemoteServer* g_activeServer = nullptr;

[[nodiscard]] bool IsAllowedFsPath(keel::StringRef path) noexcept {
    if (path.empty() || path[0] != '/') return false;
    if (path.find("..") != keel::kInvalidIndex) return false;
    return path == "/data" || path.starts_with("/data/") ||
           path == "/boot" || path.starts_with("/boot/");
}

bool WriteAllTcp(cmdeck::NetStack& net, keel::u64 handle, keel::ByteRef data) noexcept {
    keel::usize sent = 0u;
    while (sent < data.size()) {
        auto r = net.tcp_write(handle, keel::ByteRef(data.data() + sent, data.size() - sent), 8000u);
        if (r.is_err() || r.value() == 0u) return false;
        sent += r.value();
    }
    return true;
}

bool ReadVfsFileAll(keel::StringRef path, keel::Array<keel::u8>& outBytes) noexcept {
    outBytes.clear();
    auto& vfs = cmdeck::kernel_vfs();
    auto st = vfs.stat(path);
    if (st.is_err() || !st.value().is_file) return false;
    const keel::u64 sz = st.value().size;
    if (sz > 64ULL * 1024ULL * 1024ULL) return false;
    auto fh = vfs.open(path, cmdeck::FsOpenFlags{.read = true});
    if (fh.is_err()) return false;
    outBytes.resize(keel::as<keel::usize>(sz), 0u);
    keel::u64 off = 0u;
    while (off < sz) {
        const keel::usize rem = keel::as<keel::usize>(sz - off);
        auto rr = vfs.pread(fh.value(), off, keel::MutByteRef(outBytes.data() + off, rem));
        if (rr.is_err() || rr.value() == 0u) {
            keel::discard(vfs.close(fh.value()));
            return false;
        }
        off += rr.value();
    }
    keel::discard(vfs.close(fh.value()));
    return true;
}

bool WriteVfsFileAll(keel::StringRef path, keel::ByteRef data) noexcept {
    auto& vfs = cmdeck::kernel_vfs();
    auto fh = vfs.open(path, cmdeck::FsOpenFlags{.write = true, .create = true, .truncate = true});
    if (fh.is_err()) return false;
    keel::u64 off = 0u;
    while (off < data.size()) {
        const keel::usize rem = data.size() - keel::as<keel::usize>(off);
        auto wr = vfs.pwrite(fh.value(), off, keel::ByteRef(data.data() + off, rem));
        if (wr.is_err() || wr.value() == 0u) {
            keel::discard(vfs.close(fh.value()));
            return false;
        }
        off += wr.value();
    }
    keel::discard(vfs.flush(fh.value()));
    keel::discard(vfs.close(fh.value()));
    return true;
}

void DeployEfiAtomic(
    cmdeck::DeviceManager* session,
    const keel::json::Value* p,
    keel::StringRef idRaw,
    keel::Atomic<keel::u8>& pendingPowerAction,
    keel::String& out
) {
    if (!session || !session->is_boot_esp_mounted()) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32020, "/boot ESP is not mounted", out);
        return;
    }

    const keel::StringRef dstPath = (p && p->is_object() && p->find("dstPath") && p->find("dstPath")->is_string())
        ? p->find("dstPath")->str_or()
        : DefaultBootEfiPath();
    if (!IsAllowedFsPath(dstPath) || !dstPath.starts_with("/boot/")) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Invalid destination path (must be inside /boot)", out);
        return;
    }

    keel::Array<keel::u8> img;
    bool removeStagedOnBoot = false;
    keel::StringRef stagedPath{};

    const auto* b64Val = (p && p->is_object()) ? p->find("dataBase64") : nullptr;
    if (b64Val && b64Val->is_string() && !b64Val->str_or().empty()) {
        if (!AutomationBase64Decode(b64Val->str_or(), img)) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Invalid dataBase64", out);
            return;
        }
    } else {
        if (p && p->is_object()) {
            if (const auto* sp = p->find("srcPath"); sp && sp->is_string() && !sp->str_or().empty()) {
                stagedPath = sp->str_or();
            } else if (const auto* pp = p->find("path"); pp && pp->is_string() && !pp->str_or().empty()) {
                stagedPath = pp->str_or();
            }
        }
        if (stagedPath.empty()) {
            stagedPath = "/data/staging/update.efi";
        }
        if (!IsAllowedFsPath(stagedPath)) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Invalid staging path", out);
            return;
        }
        if (!ReadVfsFileAll(stagedPath, img)) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32021, "Failed to read staged EFI binary", out);
            return;
        }
        removeStagedOnBoot = stagedPath.starts_with("/boot/") && (stagedPath != dstPath);
    }

    const bool hasCrc = (p && p->is_object() && p->find("crc32") != nullptr);
    const keel::u32 expectedCrc = hasCrc ? keel::as<keel::u32>(p->find("crc32")->u64_or(0u)) : 0u;
    const keel::u32 actualCrc = AutomationCrc32(keel::ByteRef(img.data(), img.size()));
    if (hasCrc && actualCrc != expectedCrc) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32022, "CRC32 mismatch on staged EFI binary", out);
        return;
    }

    keel::String peErr;
    if (!ValidatePeEfiBinary(keel::ByteRef(img.data(), img.size()), ExpectedEfiMachine(), peErr)) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32023, peErr.as_ref(), out);
        return;
    }

    auto& vfs = cmdeck::kernel_vfs();
    keel::discard(vfs.create_dir("/boot/EFI"));
    keel::discard(vfs.create_dir("/boot/EFI/BOOT"));
    keel::String tmpPath = keel::String::from(dstPath);
    tmpPath.append(".NEW");
    keel::String bakPath = keel::String::from(dstPath);
    bakPath.append(".BAK");

    const bool hadExisting = vfs.stat(dstPath).is_ok();
    // Remove stale `.NEW` / `.BAK` before writing `.NEW` so a 48 MiB ESP only needs room for
    // 2 images (`BOOTX64.EFI` + `BOOTX64.EFI.NEW`) during staging instead of 3 simultaneously.
    keel::discard(vfs.remove(tmpPath.as_ref()));
    if (hadExisting) {
        keel::discard(vfs.remove(bakPath.as_ref()));
    }

    if (!WriteVfsFileAll(tmpPath.as_ref(), keel::ByteRef(img.data(), img.size()))) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32024, "Failed to write temporary .NEW EFI binary", out);
        return;
    }
    session->sync_storage();

    keel::Array<keel::u8> verifyImg;
    if (!ReadVfsFileAll(tmpPath.as_ref(), verifyImg) ||
        verifyImg.size() != img.size() ||
        AutomationCrc32(keel::ByteRef(verifyImg.data(), verifyImg.size())) != actualCrc) {
        keel::discard(vfs.remove(tmpPath.as_ref()));
        session->sync_storage();
        RemoteRpcSession::FormatErrorLine(idRaw, -32025, "Read-back CRC32 verification failed for .NEW EFI", out);
        return;
    }

    if (hadExisting) {
        keel::discard(vfs.rename(dstPath, bakPath.as_ref()));
    }
    if (vfs.rename(tmpPath.as_ref(), dstPath).is_err()) {
        if (hadExisting) keel::discard(vfs.rename(bakPath.as_ref(), dstPath));
        session->sync_storage();
        RemoteRpcSession::FormatErrorLine(idRaw, -32026, "Atomic rename to target EFI failed (restored .BAK)", out);
        return;
    }
    if (removeStagedOnBoot) {
        keel::discard(vfs.remove(stagedPath));
    }
    session->sync_storage();

    const bool doReboot = p && p->is_object() && p->find("reboot") && p->find("reboot")->bool_or(false);
    if (doReboot) {
        session->flush_boot_log();
        session->sync_storage();
        pendingPowerAction.store(1u, keel::MemoryOrder::Release);
    }

    keel::String res;
    keel::json::Writer w(res);
    w.begin_object();
    w.field("ok", true);
    w.field("dstPath", dstPath);
    w.field("backupPath", hadExisting ? bakPath.as_ref() : keel::StringRef(""));
    w.field("bytes", img.size());
    w.field("crc32", actualCrc);
    w.field("rebooting", doReboot);
    w.end_object();
    w.finish();
    RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
}

} // namespace

CmdeckRemoteServer* GetActiveRemoteServer() noexcept {
    return g_activeServer;
}

void SetActiveRemoteServer(CmdeckRemoteServer* server) noexcept {
    g_activeServer = server;
}

bool CmdeckRemoteServer::Start(
    cmdeck::DeviceManager& session,
    keel::StringRef appName,
    keel::u16 port
) noexcept {
    if (m_running.load(keel::MemoryOrder::Acquire)) return true;
    m_session = &session;
    m_appName.assign(appName.empty() ? "guikit_bare" : appName);
    m_port = (port == 0u) ? kDefaultPort : port;
    m_stop.store(false, keel::MemoryOrder::Release);
    if (!cmdeck::sched_is_active()) return false;

    m_running.store(true, keel::MemoryOrder::Release);
    const auto spawned = cmdeck::sched_spawn_thread_ex(
        &CmdeckRemoteServer::ServerThreadEntry,
        this,
        cmdeck::SchedThreadOptions{
            .name = "guikit_remote",
            .stack_pages = 128u,
            .priority = cmdeck::SchedPriority::Normal
        }
    );
    if (spawned.is_err()) {
        m_running.store(false, keel::MemoryOrder::Release);
        return false;
    }
    m_threadHandle = spawned.value();
    SetActiveRemoteServer(this);
    return true;
}

void CmdeckRemoteServer::Stop() noexcept {
    if (!m_running.load(keel::MemoryOrder::Acquire)) return;
    m_stop.store(true, keel::MemoryOrder::Release);
    if (m_wakeWriteHandle != cmdeck::kInvalidNetHandle) {
        keel::discard(cmdeck::kernel_net_stack().wake_pipe_notify(m_wakeWriteHandle));
    }
    if (m_threadHandle != 0u) {
        keel::discard(cmdeck::sched_join_thread(m_threadHandle));
        m_threadHandle = 0u;
    }
    if (GetActiveRemoteServer() == this) {
        SetActiveRemoteServer(nullptr);
    }
    m_running.store(false, keel::MemoryOrder::Release);
}

void CmdeckRemoteServer::BindMainWindow(MainWindow* window) noexcept {
    keel::LockGuard<keel::Mutex> lk(m_winMu);
    m_window = window;
}

void CmdeckRemoteServer::ServerThreadEntry(void* arg) noexcept {
    if (arg) {
        static_cast<CmdeckRemoteServer*>(arg)->ServerLoop();
    }
}

void CmdeckRemoteServer::HandleDiscoveryPacket(
    keel::u64 udpHandle,
    const cmdeck::NetEndpoint& src,
    keel::ByteRef payload
) noexcept {
    const keel::StringRef msg(reinterpret_cast<const char*>(payload.data()), payload.size());
    const bool isCmdeck = (msg.find("CMDECK_DISCOVER_V1") != keel::kInvalidIndex);
    const bool isGuikit = (msg.find("GUIKIT_DISCOVER_V1") != keel::kInvalidIndex);
    if (!isCmdeck && !isGuikit) return;

    keel::String reply;
    keel::json::Writer w(reply);
    w.begin_object();
    w.field("magic", isCmdeck ? "CMDECK_OS_V1" : "GUIKIT_BARE_V1");
    w.field("arch", CurrentArchName());
    w.field("app", m_appName.as_ref());
    if (m_session) {
        w.field("ip", m_session->ip_string());
        w.field("port", m_port);
        w.field("renderer", m_session->active_gpu_name());
        w.key("fb");
        w.begin_array();
        w.uint_value(m_session->framebuffer_info().width);
        w.uint_value(m_session->framebuffer_info().height);
        w.end_array();
        w.field("espMounted", m_session->is_boot_esp_mounted());
        w.field("dataMounted", m_session->is_data_mounted());
    }
    w.end_object();
    w.finish();

    keel::discard(cmdeck::kernel_net_stack().udp_send_to(
        udpHandle,
        src,
        keel::ByteRef(reinterpret_cast<const keel::u8*>(reply.data()), reply.size())
    ));
}

void CmdeckRemoteServer::ServerLoop() noexcept {
    // Wait until async network stack finishes initialization.
    while (!m_stop.load(keel::MemoryOrder::Acquire)) {
        if (m_session && m_session->is_network_up()) break;
        cmdeck::sched_sleep_ns(50000000ULL);
    }
    if (m_stop.load(keel::MemoryOrder::Acquire)) {
        m_running.store(false, keel::MemoryOrder::Release);
        return;
    }

    auto& net = cmdeck::kernel_net_stack();
    keel::u64 wakeRead = cmdeck::kInvalidNetHandle;
    keel::u64 wakeWrite = cmdeck::kInvalidNetHandle;
    keel::discard(net.wake_pipe_create(wakeRead, wakeWrite));
    m_wakeWriteHandle = wakeWrite;

    auto tcpRes = net.tcp_listen(cmdeck::NetIpv4::any(), m_port, 8u);
    auto udpRes = net.udp_open(cmdeck::NetIpv4::any(), m_port);
    if (tcpRes.is_err()) {
        keel::println("[CMDECK] RemoteDebug TCP listen :{} failed", m_port);
        if (udpRes.is_ok()) keel::discard(net.udp_close(udpRes.value()));
        if (wakeRead != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeRead));
        if (wakeWrite != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeWrite));
        m_wakeWriteHandle = cmdeck::kInvalidNetHandle;
        m_running.store(false, keel::MemoryOrder::Release);
        return;
    }
    const keel::u64 listener = tcpRes.value();
    const keel::u64 udp = udpRes.is_ok() ? udpRes.value() : cmdeck::kInvalidNetHandle;
    keel::println("[CMDECK] RemoteDebug listening on {}:{}", m_session->ip_string(), m_port);

    constexpr keel::usize kMaxClients = 4u;
    struct ClientSlot {
        keel::u64 handle{cmdeck::kInvalidNetHandle};
        RemoteRpcSession rpc{};
        keel::u64 lastActiveSeq{0u};
    };
    ClientSlot clients[kMaxClients]{};
    keel::u64 nextSeq = 1u;

    auto closeClientSlot = [&](ClientSlot& slot) noexcept {
        if (slot.handle != cmdeck::kInvalidNetHandle) {
            keel::discard(net.tcp_close(slot.handle));
            slot.handle = cmdeck::kInvalidNetHandle;
            slot.rpc.Reset();
            slot.lastActiveSeq = 0u;
        }
    };

    auto closeAllAndShutdownPower = [&](keel::u8 powerAct) noexcept {
        // Allow the final JSON-RPC response packet to flush onto the wire before closing TCP.
        cmdeck::sched_sleep_ns(150000000ULL);
        for (keel::usize ci = 0u; ci < kMaxClients; ++ci) {
            closeClientSlot(clients[ci]);
        }
        keel::discard(net.tcp_close(listener));
        if (udp != cmdeck::kInvalidNetHandle) keel::discard(net.udp_close(udp));
        if (wakeRead != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeRead));
        if (wakeWrite != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeWrite));
        m_wakeWriteHandle = cmdeck::kInvalidNetHandle;
        cmdeck::sched_sleep_ns(50000000ULL);
        if (powerAct == 1u) {
            cmdeck::system_reboot_to_self();
        } else if (powerAct == 3u) {
            cmdeck::system_reboot_to_host();
        } else {
            cmdeck::system_power_off();
        }
        m_running.store(false, keel::MemoryOrder::Release);
    };

    keel::Array<keel::String> lines;
    keel::u8 rx[4096]{};
    keel::String resp;

    while (!m_stop.load(keel::MemoryOrder::Acquire)) {
        cmdeck::NetPollItem items[3u + kMaxClients]{};
        keel::usize clientItemIdx[kMaxClients]{};
        keel::usize nItems = 0u;

        const keel::usize listenerItem = nItems++;
        items[listenerItem] = {listener, cmdeck::NetPollEvents::Readable, cmdeck::NetPollEvents::None};

        keel::usize udpItem = 3u + kMaxClients;
        if (udp != cmdeck::kInvalidNetHandle) {
            udpItem = nItems++;
            items[udpItem] = {udp, cmdeck::NetPollEvents::Readable, cmdeck::NetPollEvents::None};
        }

        keel::usize wakeItem = 3u + kMaxClients;
        if (wakeRead != cmdeck::kInvalidNetHandle) {
            wakeItem = nItems++;
            items[wakeItem] = {wakeRead, cmdeck::NetPollEvents::Readable, cmdeck::NetPollEvents::None};
        }

        for (keel::usize ci = 0u; ci < kMaxClients; ++ci) {
            if (clients[ci].handle != cmdeck::kInvalidNetHandle) {
                clientItemIdx[ci] = nItems++;
                items[clientItemIdx[ci]] = {
                    clients[ci].handle,
                    cmdeck::NetPollEvents::Readable,
                    cmdeck::NetPollEvents::None
                };
            } else {
                clientItemIdx[ci] = 3u + kMaxClients;
            }
        }

        const auto pr = net.poll(keel::MutArrayRef<cmdeck::NetPollItem>(items, nItems), 500u, &m_stop);
        if (pr.is_err()) continue;

        if (udpItem < nItems) {
            keel::u8 ubuf[256]{};
            cmdeck::NetEndpoint src{};
            for (keel::usize up = 0u; up < 8u; ++up) {
                auto ur = net.udp_recv_from(udp, keel::MutByteRef(ubuf, sizeof(ubuf)), src, 0u);
                if (ur.is_err() || ur.value() == 0u) break;
                HandleDiscoveryPacket(udp, src, keel::ByteRef(ubuf, ur.value()));
            }
        }

        if (cmdeck::has_net_event(items[listenerItem].revents, cmdeck::NetPollEvents::Readable)) {
            for (keel::usize ai = 0u; ai < kMaxClients; ++ai) {
                auto acc = net.tcp_accept(listener, 0u, wakeRead, &m_stop);
                if (acc.is_err()) break;
                keel::usize chosen = kMaxClients;
                for (keel::usize ci = 0u; ci < kMaxClients; ++ci) {
                    if (clients[ci].handle == cmdeck::kInvalidNetHandle) {
                        chosen = ci;
                        break;
                    }
                }
                if (chosen == kMaxClients) {
                    // Evict the oldest idle client slot so new connections are never blocked.
                    chosen = 0u;
                    for (keel::usize ci = 1u; ci < kMaxClients; ++ci) {
                        if (clients[ci].lastActiveSeq < clients[chosen].lastActiveSeq) {
                            chosen = ci;
                        }
                    }
                    closeClientSlot(clients[chosen]);
                }
                clients[chosen].handle = acc.value();
                clients[chosen].rpc.Reset();
                clients[chosen].lastActiveSeq = nextSeq++;
            }
        }

        for (keel::usize ci = 0u; ci < kMaxClients; ++ci) {
            const keel::usize itemIdx = clientItemIdx[ci];
            if (itemIdx >= nItems || clients[ci].handle == cmdeck::kInvalidNetHandle) continue;
            const auto ev = items[itemIdx].revents;
            if (!cmdeck::has_net_event(ev, cmdeck::NetPollEvents::Readable) &&
                !cmdeck::has_net_event(ev, cmdeck::NetPollEvents::Hangup) &&
                !cmdeck::has_net_event(ev, cmdeck::NetPollEvents::Error)) {
                continue;
            }

            bool closeSlot = false;
            for (;;) {
                auto rr = net.tcp_read(clients[ci].handle, keel::MutByteRef(rx, sizeof(rx)), 0u, &m_stop);
                if (rr.is_err()) {
                    const auto code = rr.error().code;
                    if (code != keel::ErrorCode::WouldBlock && code != keel::ErrorCode::TimedOut) {
                        closeSlot = true;
                    }
                    break;
                }
                if (rr.value() == 0u) {
                    closeSlot = true;
                    break;
                }
                clients[ci].lastActiveSeq = nextSeq++;
                lines.clear();
                if (!clients[ci].rpc.FeedBytes(keel::ByteRef(rx, rr.value()), lines)) {
                    closeSlot = true;
                    break;
                }
                for (keel::usize li = 0u; li < lines.size(); ++li) {
                    resp.clear();
                    DispatchRequest(lines[li].as_ref(), resp);
                    if (!resp.empty() &&
                        !WriteAllTcp(net, clients[ci].handle,
                                     keel::ByteRef(reinterpret_cast<const keel::u8*>(resp.data()), resp.size()))) {
                        closeSlot = true;
                        break;
                    }
                    const keel::u8 powerAct = m_pendingPowerAction.exchange(0u, keel::MemoryOrder::AcqRel);
                    if (powerAct != 0u) {
                        closeAllAndShutdownPower(powerAct);
                        return;
                    }
                }
                if (closeSlot) break;
            }
            if (closeSlot) {
                closeClientSlot(clients[ci]);
            }
        }

        if (wakeItem < nItems &&
            cmdeck::has_net_event(items[wakeItem].revents, cmdeck::NetPollEvents::Readable)) {
            net.wake_pipe_drain(wakeRead);
        }
    }

    for (keel::usize ci = 0u; ci < kMaxClients; ++ci) {
        closeClientSlot(clients[ci]);
    }
    keel::discard(net.tcp_close(listener));
    if (udp != cmdeck::kInvalidNetHandle) keel::discard(net.udp_close(udp));
    if (wakeRead != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeRead));
    if (wakeWrite != cmdeck::kInvalidNetHandle) keel::discard(net.wake_pipe_close(wakeWrite));
    m_wakeWriteHandle = cmdeck::kInvalidNetHandle;
    m_running.store(false, keel::MemoryOrder::Release);
}

void CmdeckRemoteServer::DispatchRequest(keel::StringRef line, keel::String& outLine) noexcept {
    auto parsed = keel::json::parse_value(line);
    if (parsed.is_err() || !parsed.value().is_object()) {
        RemoteRpcSession::FormatErrorLine("null", -32700, "Invalid JSON", outLine);
        return;
    }
    const auto& root = parsed.value();
    const keel::String idRaw = ExtractIdRawJson(root);
    const auto* mVal = root.find("method");
    if (!mVal || !mVal->is_string()) {
        RemoteRpcSession::FormatErrorLine(idRaw.as_ref(), -32600, "Missing method", outLine);
        return;
    }
    const keel::StringRef method = mVal->str_or();
    const auto* params = root.find("params");

    if (method.starts_with("sys.")) {
        HandleSys(idRaw.as_ref(), method, params, outLine);
        return;
    }
    if (method.starts_with("hw.") || method == "gpu.diag") {
        HandleHw(idRaw.as_ref(), method, params, outLine);
        return;
    }
    if (method.starts_with("fs.")) {
        HandleFs(idRaw.as_ref(), method, params, outLine);
        return;
    }
    if (method.starts_with("ota.")) {
        HandleOta(idRaw.as_ref(), method, params, outLine);
        return;
    }
    if (method.starts_with("drv.")) {
        HandleDrv(idRaw.as_ref(), method, params, outLine);
        return;
    }
    if (method.starts_with("proc.")) {
        HandleProc(idRaw.as_ref(), method, params, outLine);
        return;
    }

    MainWindow* win = nullptr;
    {
        keel::LockGuard<keel::Mutex> lk(m_winMu);
        win = m_window;
    }
    if (!win) {
        RemoteRpcSession::FormatErrorLine(idRaw.as_ref(), -32010, "MainWindow not yet bound", outLine);
        return;
    }
    outLine = win->GetAutomation().ExecuteRpcBlocking(line, 4000u);
    if (!outLine.empty() && outLine.back() != '\n') {
        outLine.push_back('\n');
    }
}

void CmdeckRemoteServer::HandleSys(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    if (method == "sys.ping") {
        RemoteRpcSession::FormatResultLine(idRaw, "{\"pong\":true}", out);
        return;
    }
    if (method == "sys.info") {
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("app", m_appName.as_ref());
        w.field("arch", CurrentArchName());
        w.field("platform", "bare");
        if (m_session) {
            w.field("gpu", m_session->active_gpu_name());
            w.field("audio", m_session->audio_name());
            w.field("blk", m_session->block_device_name());
            w.field("dataMounted", m_session->is_data_mounted());
            w.field("espMounted", m_session->is_boot_esp_mounted());
            w.field("nic", m_session->nic_name());
            w.field("ip", m_session->ip_string());
            w.field("mac", m_session->mac_string());
            w.field("fbW", m_session->framebuffer_info().width);
            w.field("fbH", m_session->framebuffer_info().height);
            w.field("dpi", m_session->framebuffer_info().effective_dpi());
            w.field("touchpads", m_session->i2c_touchpad_count());
            w.field("pcieCount", m_session->pcie_device_count());
        }
        w.field("logWriteSeq", cmdeck::console_log_write_seq());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "sys.logs") {
        const keel::u64 sinceSeq = (p && p->is_object() && p->find("sinceSeq")) ? p->find("sinceSeq")->u64_or(0u) : 0u;
        const keel::usize maxBytes = (p && p->is_object() && p->find("maxBytes"))
            ? keel::clamp<keel::usize>(keel::as<keel::usize>(p->find("maxBytes")->u64_or(16384u)), 1u, cmdeck::kConsoleLogCapacity)
            : 16384u;
        keel::Array<char> buf;
        buf.resize(maxBytes, '\0');
        keel::u64 startSeq = 0u;
        keel::u64 nextSeq = 0u;
        const keel::usize got = cmdeck::console_log_read_since(
            sinceSeq, keel::MutArrayRef<char>(buf.data(), buf.size()), startSeq, nextSeq
        );
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("startSeq", startSeq);
        w.field("nextSeq", nextSeq);
        w.field("writeSeq", cmdeck::console_log_write_seq());
        w.field("text", keel::StringRef(buf.data(), got));
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "sys.deploy_efi") {
        DeployEfiAtomic(m_session, p, idRaw, m_pendingPowerAction, out);
        return;
    }
    if (method == "sys.bootnext") {
        keel::StringRef action = "status";
        if (p && p->is_object()) {
            if (const auto* av = p->find("action"); av && av->is_string() && !av->str_or().empty()) {
                action = av->str_or();
            }
        }
        bool ok = true;
        keel::u64 est = 0u;
        if (action == "arm") {
            ok = cmdeck::arm_boot_next_self(&est).is_ok();
        } else if (action == "clear") {
            ok = cmdeck::clear_boot_next(&est).is_ok();
        } else if (action != "status") {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "action must be status, arm, or clear", out);
            return;
        }
        const auto st = cmdeck::query_boot_next_status();
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("ok", ok);
        w.field("action", action);
        w.field("supported", st.supported);
        w.field("hasBootCurrent", st.has_boot_current);
        w.field("bootCurrent", keel::as<keel::u64>(st.boot_current));
        w.field("hasBootNext", st.has_boot_next);
        w.field("bootNext", keel::as<keel::u64>(st.boot_next));
        w.field("efiStatus", (action == "status") ? st.last_efi_status : est);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "sys.reboot" || method == "sys.reboot_host" || method == "sys.power_off") {
        if (m_session) {
            m_session->flush_boot_log();
            m_session->sync_storage();
        }
        const keel::u8 act = (method == "sys.reboot") ? keel::u8{1u}
                           : (method == "sys.reboot_host") ? keel::u8{3u}
                                                           : keel::u8{2u};
        m_pendingPowerAction.store(act, keel::MemoryOrder::Release);
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown sys.* method", out);
}

void CmdeckRemoteServer::HandleHw(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    if (!m_session) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32011, "SystemSession unavailable", out);
        return;
    }
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    keel::String res;
    keel::json::Writer w(res);

    if (method == "hw.all") {
        const auto tel = m_session->laptop_telemetry();
        const auto& fb = m_session->framebuffer_info();
        auto* ad = m_session->audio_driver();
        w.begin_object();
        w.key("telemetry");
        w.begin_object();
        w.field("cpuTempC", tel.cpu_temp_c);
        w.field("cpuFreqMhz", tel.cpu_freq_mhz);
        w.field("batteryPercent", tel.battery_percent);
        w.field("batteryPresent", tel.battery_present);
        w.field("acOnline", tel.ac_online);
        w.field("backlightPercent", keel::as<keel::u32>(tel.backlight_percent));
        w.end_object();
        w.key("net");
        w.begin_object();
        w.field("up", m_session->is_network_up());
        w.field("nic", m_session->nic_name());
        w.field("ip", m_session->ip_string());
        w.field("mac", m_session->mac_string());
        w.field("mtu", m_session->network_mtu());
        if (const auto* nic = m_session->active_nic()) {
            w.field("maxMtu", nic->max_mtu());
            w.field("msiActive", nic->has_rx_irq());
        }
        w.end_object();
        w.key("storage");
        w.begin_object();
        w.field("device", m_session->block_device_name());
        w.field("dataMounted", m_session->is_data_mounted());
        w.field("espMounted", m_session->is_boot_esp_mounted());
        w.field("diskCount", m_session->disk_count());
        w.end_object();
        w.key("gpu");
        w.begin_object();
        w.field("name", m_session->active_gpu_name());
        w.field("gles3Active", m_session->gles3_driver() != nullptr);
        w.field("width", fb.width);
        w.field("height", fb.height);
        w.field("dpi", fb.effective_dpi());
        w.end_object();
        w.key("audio");
        w.begin_object();
        w.field("name", m_session->audio_name());
        w.field("active", ad != nullptr);
        w.field("running", ad ? ad->is_running() : false);
        w.field("sampleRate", ad ? ad->sample_rate() : 0u);
        w.end_object();
        w.field("touchpads", m_session->i2c_touchpad_count());
        w.field("pcieCount", m_session->pcie_device_count());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.telemetry") {
        const auto tel = m_session->laptop_telemetry();
        w.begin_object();
        w.field("cpuTempC", tel.cpu_temp_c);
        w.field("cpuFreqMhz", tel.cpu_freq_mhz);
        w.field("batteryPercent", tel.battery_percent);
        w.field("batteryPresent", tel.battery_present);
        w.field("acOnline", tel.ac_online);
        w.field("backlightPercent", keel::as<keel::u32>(tel.backlight_percent));
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.set_backlight") {
        const keel::u32 pct = (p && p->is_object() && p->find("percent"))
            ? keel::clamp<keel::u32>(keel::as<keel::u32>(p->find("percent")->u64_or(100u)), 1u, 100u)
            : 100u;
        bool ok = false;
        if (auto* disp = m_session->display_driver()) {
            ok = disp->display_set_backlight_percent(keel::as<keel::u8>(pct)).is_ok();
        }
        w.begin_object();
        w.field("ok", ok);
        w.field("backlightPercent", pct);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.pcie") {
        w.begin_object();
        w.key("devices");
        w.begin_array();
        const auto devs = m_session->pcie_bus().devices();
        for (keel::usize i = 0u; i < devs.size(); ++i) {
            const auto& d = devs[i];
            char bdf[16]{};
            w.begin_object();
            w.field("bdf", keel::format_buf(bdf, "{:02x}:{:02x}.{:x}", d.bdf.bus, d.bdf.device, d.bdf.function));
            w.field("vendorId", d.vendor_id);
            w.field("deviceId", d.device_id);
            w.field("classCode", d.class_code);
            w.field("subclass", d.subclass);
            w.field("progIf", d.prog_if);
            w.end_object();
        }
        w.end_array();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.usb" || method == "hw.usb_rescan") {
        cmdeck::HotplugSummary hp{};
        if (method == "hw.usb_rescan") {
            hp = m_session->poll_usb_hotplug();
        }
        keel::StaticArray<cmdeck::UsbDeviceTelemetry, 32> list{};
        keel::u64 irqs = 0u;
        const keel::usize n = m_session->usb_devices(list.as_mut_ref(), irqs);
        w.begin_object();
        w.field("buses", keel::u32{1u});
        w.field("irqs", irqs);
        w.field("added", hp.added);
        w.field("removed", hp.removed);
        w.key("devices");
        w.begin_array();
        for (keel::usize i = 0u; i < n; ++i) {
            const auto& u = list[i];
            w.begin_object();
            w.field("busId", keel::as<keel::u32>(u.bus_id));
            w.field("slotId", keel::as<keel::u32>(u.slot_id));
            w.field("rootPort", keel::as<keel::u32>(u.root_port));
            w.field("speed", keel::as<keel::u32>(u.speed));
            w.field("vendorId", u.vendor_id);
            w.field("productId", u.product_id);
            w.field("devClass", keel::as<keel::u32>(u.dev_class));
            w.field("manufacturer", u.manufacturer.as_ref());
            w.field("product", u.product.as_ref());
            w.end_object();
        }
        w.end_array();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.i2c") {
        w.begin_object();
        w.field("touchpads", m_session->i2c_touchpad_count());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.audio") {
        auto* ad = m_session->audio_driver();
        w.begin_object();
        w.field("name", m_session->audio_name());
        w.field("active", ad != nullptr);
        w.field("running", ad ? ad->is_running() : false);
        w.field("sampleRate", ad ? ad->sample_rate() : 0u);
        w.field("playbackChannels", ad ? ad->playback_channels() : 0u);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.net") {
        const auto* nic = m_session->active_nic();
        const cmdeck::NetDeviceStats ds = nic ? nic->stats() : cmdeck::NetDeviceStats{};
        const cmdeck::NetStackStats ss = cmdeck::kernel_net_stack().stack_stats();
        w.begin_object();
        w.field("up", m_session->is_network_up());
        w.field("linkUp", nic ? nic->is_link_up() : false);
        w.field("nic", m_session->nic_name());
        w.field("ip", m_session->ip_string());
        w.field("mac", m_session->mac_string());
        w.field("mtu", m_session->network_mtu());
        w.field("maxMtu", nic ? nic->max_mtu() : 1500u);
        w.field("msiActive", nic ? nic->has_rx_irq() : false);
        w.key("nicStats");
        w.begin_object();
        w.field("rxPackets", ds.rx_packets);
        w.field("txPackets", ds.tx_packets);
        w.field("rxBytes", ds.rx_bytes);
        w.field("txBytes", ds.tx_bytes);
        w.field("rxFifoOverruns", ds.rx_fifo_overruns);
        w.field("rxDescOverruns", ds.rx_desc_overruns);
        w.field("rxCrcErrors", ds.rx_crc_errors);
        w.field("irqCount", ds.irq_count);
        w.end_object();
        w.key("stackStats");
        w.begin_object();
        w.field("rxFrames", ss.rx_frames);
        w.field("txFrames", ss.tx_frames);
        w.field("txDrops", ss.tx_drops);
        w.field("rxCsumHwVerified", ss.rx_csum_hw_verified);
        w.field("ipv4FragmentsRx", ss.ipv4_fragments_rx);
        w.field("ipv4Reassembled", ss.ipv4_reassembled);
        w.field("ipv4FragmentsTx", ss.ipv4_fragments_tx);
        w.field("pmtudEvents", ss.pmtud_events);
        w.end_object();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.set_mtu") {
        const keel::u32 req_mtu = (p && p->is_object() && p->find("mtu"))
            ? keel::as<keel::u32>(p->find("mtu")->u64_or(0u))
            : 0u;
        const keel::Error me = m_session->reconfigure_network_mtu(req_mtu);
        if (me.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Failed to set MTU (unsupported or invalid range)", out);
            return;
        }
        w.begin_object();
        w.field("ok", true);
        w.field("mtu", m_session->network_mtu());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.storage") {
        w.begin_object();
        w.field("device", m_session->block_device_name());
        w.field("dataMounted", m_session->is_data_mounted());
        w.field("espMounted", m_session->is_boot_esp_mounted());
        w.key("disks");
        w.begin_array();
        for (keel::usize i = 0u; i < m_session->disk_count(); ++i) {
            if (const auto* d = m_session->disk_info(i)) {
                w.begin_object();
                w.field("name", d->name.as_ref());
                w.field("blocks", d->block_count);
                w.field("blockSize", d->block_size);
                w.field("removable", d->removable);
                w.field("writeProtected", d->write_protected);
                w.field("mountedData", d->mounted_data);
                w.field("mountedBoot", d->mounted_boot);
                w.end_object();
            }
        }
        w.end_array();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "hw.edid" || method == "gpu.diag") {
        const auto& fb = m_session->framebuffer_info();
        w.begin_object();
        w.field("gpu", m_session->active_gpu_name());
        w.field("gles3Active", m_session->gles3_driver() != nullptr);
        w.field("width", fb.width);
        w.field("height", fb.height);
        w.field("pitch", fb.pitch_bytes);
        w.field("dpi", fb.effective_dpi());
        w.field("widthMm", fb.width_mm);
        w.field("heightMm", fb.height_mm);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown hw.* method", out);
}

void CmdeckRemoteServer::HandleFs(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    auto& vfs = cmdeck::kernel_vfs();

    if (method == "fs.sync") {
        if (m_session) m_session->sync_storage();
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    const keel::StringRef path = (p && p->is_object() && p->find("path")) ? p->find("path")->str_or() : keel::StringRef{};
    if (!IsAllowedFsPath(path)) {
        RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Path must be inside /data or /boot without '..'", out);
        return;
    }

    if (method == "fs.list") {
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("path", path);
        w.key("entries");
        w.begin_array();
        const keel::Error e = vfs.read_dir(path, [&](const cmdeck::FsDirItem& item) noexcept {
            w.begin_object();
            w.field("name", item.name);
            w.field("isDir", item.is_dir);
            w.field("size", item.size);
            w.end_object();
            return true;
        });
        w.end_array();
        w.end_object();
        w.finish();
        if (e.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32030, "fs.list failed", out);
            return;
        }
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "fs.stat") {
        auto st = vfs.stat(path);
        if (st.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32031, "Not found", out);
            return;
        }
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("path", path);
        w.field("isDir", st.value().is_dir);
        w.field("isFile", st.value().is_file);
        w.field("size", st.value().size);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "fs.mkdir") {
        if (vfs.create_dir(path).is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32032, "mkdir failed", out);
            return;
        }
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    if (method == "fs.remove") {
        if (vfs.remove(path).is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32033, "remove failed", out);
            return;
        }
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    if (method == "fs.rename") {
        const keel::StringRef dst = (p && p->find("to")) ? p->find("to")->str_or() : keel::StringRef{};
        if (!IsAllowedFsPath(dst) || vfs.rename(path, dst).is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32034, "rename failed", out);
            return;
        }
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    if (method == "fs.read_chunk") {
        const keel::u64 offset = (p && p->find("offset")) ? p->find("offset")->u64_or(0u) : 0u;
        const keel::usize length = (p && p->find("length"))
            ? keel::clamp<keel::usize>(keel::as<keel::usize>(p->find("length")->u64_or(16384u)), 1u, 65536u)
            : 16384u;
        auto fh = vfs.open(path, cmdeck::FsOpenFlags{.read = true});
        if (fh.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32035, "open failed", out);
            return;
        }
        keel::Array<keel::u8> buf;
        buf.resize(length, 0u);
        auto rr = vfs.pread(fh.value(), offset, keel::MutByteRef(buf.data(), buf.size()));
        keel::discard(vfs.close(fh.value()));
        if (rr.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32036, "pread failed", out);
            return;
        }
        keel::String b64;
        AutomationBase64Encode(keel::ByteRef(buf.data(), rr.value()), b64);
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("offset", offset);
        w.field("length", rr.value());
        w.field("eof", rr.value() < length);
        w.field("dataBase64", b64.as_ref());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "fs.write_chunk") {
        const keel::u64 offset = (p && p->find("offset")) ? p->find("offset")->u64_or(0u) : 0u;
        const bool truncate = (p && p->find("truncate")) ? p->find("truncate")->bool_or(false) : false;
        const keel::StringRef b64 = (p && p->find("dataBase64")) ? p->find("dataBase64")->str_or() : keel::StringRef{};
        keel::Array<keel::u8> data;
        if (!AutomationBase64Decode(b64, data)) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Invalid base64 payload", out);
            return;
        }
        auto fh = vfs.open(path, cmdeck::FsOpenFlags{.write = true, .create = true, .truncate = truncate});
        if (fh.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32037, "open for write failed", out);
            return;
        }
        auto wr = vfs.pwrite(fh.value(), offset, keel::ByteRef(data.data(), data.size()));
        keel::discard(vfs.close(fh.value()));
        if (wr.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32038, "pwrite failed", out);
            return;
        }
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("ok", true);
        w.field("written", wr.value());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "fs.verify_crc32") {
        if (m_session) m_session->sync_storage();
        auto fh = vfs.open(path, cmdeck::FsOpenFlags{.read = true});
        if (fh.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32035, "open failed", out);
            return;
        }
        keel::Array<keel::u8> buf;
        buf.resize(1024u * 1024u, 0u);
        keel::u64 off = 0u;
        keel::u32 crc = 0u;
        for (;;) {
            auto rr = vfs.pread(fh.value(), off, keel::MutByteRef(buf.data(), buf.size()));
            if (rr.is_err() || rr.value() == 0u) break;
            crc = AutomationCrc32(keel::ByteRef(buf.data(), rr.value()), crc);
            off += rr.value();
        }
        keel::discard(vfs.close(fh.value()));
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("path", path);
        w.field("size", off);
        w.field("crc32", crc);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown fs.* method", out);
}

void CmdeckRemoteServer::HandleOta(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    if (method != "ota.deploy_efi") {
        RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown ota.* method", out);
        return;
    }
    DeployEfiAtomic(m_session, p, idRaw, m_pendingPowerAction, out);
}

void CmdeckRemoteServer::HandleDrv(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    if (method == "drv.list") {
        keel::StaticArray<cmdeck::DrvModuleInfo, 16> drvs{};
        const keel::usize n = cmdeck::drv_list_loaded(drvs.as_mut_ref());
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.key("drivers");
        w.begin_array();
        for (keel::usize i = 0u; i < n; ++i) {
            w.begin_object();
            w.field("name", drvs[i].name.as_ref());
            w.field("path", drvs[i].path.as_ref());
            w.field("driverClass", keel::as<keel::u32>(drvs[i].driver_class));
            w.field("loadBaseVa", drvs[i].load_base_va);
            w.field("pages", drvs[i].mapped_pages);
            w.field("refs", drvs[i].ref_count);
            w.end_object();
        }
        w.end_array();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "drv.load") {
        keel::StringRef logicalPath = "remote.drv";
        if (p) {
            if (const auto* pv = p->find("path"); pv && pv->is_string()) {
                logicalPath = pv->str_or();
            }
        }
        cmdeck::Result<void*> lr = cmdeck::Error{cmdeck::ErrorCode::InvalidArgument, 0};
        if (p) {
            if (const auto* b64 = p->find("dataBase64"); b64 && b64->is_string()) {
                keel::Array<keel::u8> blob;
                if (!AutomationBase64Decode(b64->str_or(), blob)) {
                    RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Invalid dataBase64", out);
                    return;
                }
                lr = cmdeck::drv_load_from_bytes(blob.as_ref(), logicalPath, cmdeck::kDrvFlagGlobal);
            } else if (const auto* pv = p->find("path"); pv && pv->is_string()) {
                lr = cmdeck::drv_load_file(logicalPath, cmdeck::kDrvFlagGlobal);
            }
        }
        if (lr.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32050, "driver load failed", out);
            return;
        }
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("ok", true);
        w.field("path", logicalPath);
        w.field("loadedCount", cmdeck::drv_loaded_count());
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown drv.* method", out);
}

void CmdeckRemoteServer::HandleProc(
    keel::StringRef idRaw,
    keel::StringRef method,
    const void* paramsPtr,
    keel::String& out
) {
    const auto* p = static_cast<const keel::json::Value*>(paramsPtr);
    if (method == "proc.list") {
        keel::Array<cmdeck::UserProcessInfo> list;
        cmdeck::process_list_all(list);
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.key("processes");
        w.begin_array();
        for (keel::usize i = 0u; i < list.size(); ++i) {
            const auto& pr = list[i];
            w.begin_object();
            w.field("pid", pr.pid);
            w.field("name", pr.name.as_ref());
            w.field("cwd", pr.cwd.as_ref());
            w.field("exited", pr.exited);
            w.field("killRequested", pr.kill_requested);
            w.field("exitCode", pr.exit_code);
            w.field("mappedPages", keel::as<keel::u64>(pr.mapped_pages));
            w.field("stdoutBytes", keel::as<keel::u64>(pr.stdout_bytes));
            w.field("stderrBytes", keel::as<keel::u64>(pr.stderr_bytes));
            w.end_object();
        }
        w.end_array();
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "proc.kill") {
        const keel::u64 pid = (p && p->is_object() && p->find("pid")) ? p->find("pid")->u64_or(0u) : 0u;
        if (pid == 0u) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Missing pid", out);
            return;
        }
        const keel::Error ke = cmdeck::process_kill_pid(pid);
        if (ke.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32040, "Process not found", out);
            return;
        }
        RemoteRpcSession::FormatResultLine(idRaw, "{\"ok\":true}", out);
        return;
    }
    if (method == "proc.spawn") {
        keel::StringRef path{};
        if (p && p->is_object()) {
            if (const auto* pv = p->find("path"); pv && pv->is_string()) path = pv->str_or();
        }
        if (path.empty()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Missing path", out);
            return;
        }
        keel::StringRef argv_buf[1] = {path};
        auto sp = cmdeck::process_spawn_file(path, keel::ArrayRef<keel::StringRef>(argv_buf, 1u));
        if (sp.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32041, "Failed to spawn process", out);
            return;
        }
        void* ph = sp.value();
        const keel::u64 pid = cmdeck::process_handle_pid(ph);
        cmdeck::process_close_handle(ph);
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("ok", true);
        w.field("pid", pid);
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    if (method == "proc.run") {
        keel::StringRef path{};
        keel::u64 timeoutMs = 5000u;
        if (p && p->is_object()) {
            if (const auto* pv = p->find("path"); pv && pv->is_string()) path = pv->str_or();
            if (const auto* tv = p->find("timeoutMs")) timeoutMs = tv->u64_or(5000u);
        }
        if (path.empty()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32602, "Missing path", out);
            return;
        }
        keel::StringRef argv_buf[1] = {path};
        auto sp = cmdeck::process_spawn_file(path, keel::ArrayRef<keel::StringRef>(argv_buf, 1u));
        if (sp.is_err()) {
            RemoteRpcSession::FormatErrorLine(idRaw, -32041, "Failed to spawn process", out);
            return;
        }
        void* ph = sp.value();
        const keel::u64 pid = cmdeck::process_handle_pid(ph);
        auto wr = cmdeck::process_wait_for_ms(ph, timeoutMs);
        auto out_r = cmdeck::process_collect_output(ph);
        cmdeck::process_close_handle(ph);
        keel::String res;
        keel::json::Writer w(res);
        w.begin_object();
        w.field("ok", wr.is_ok() && wr.value() == 0);
        w.field("pid", pid);
        w.field("timedOut", wr.is_err());
        w.field("exitCode", wr.is_ok() ? wr.value() : -1);
        if (out_r.is_ok()) {
            w.field("stdout", out_r.value().stdout_text.as_ref());
            w.field("stderr", out_r.value().stderr_text.as_ref());
        } else {
            w.field("stdout", "");
            w.field("stderr", "");
        }
        w.end_object();
        w.finish();
        RemoteRpcSession::FormatResultLine(idRaw, res.as_ref(), out);
        return;
    }
    RemoteRpcSession::FormatErrorLine(idRaw, -32601, "Unknown proc.* method", out);
}

#endif // KEEL_FREESTANDING

} // namespace cmdeck::shell
