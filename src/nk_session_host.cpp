#include "cmdeck/shell/nk_session_host.hpp"

#include "keel/format.h"
#include "keel/fs.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"
#include "numkit/engine/engine.hpp"
#include "numkit/engine/plugin_loader.hpp"
#include "numkit/nk_lang/lang.hpp"
#include "numkit/nk_lang/native_module.hpp"
#include "numkit/nk_lang/repl_session.hpp"
#include "numkit/nk_lang/runtime.hpp"
#include "numkit/nk_ui/embedded_ui_manager.hpp"

namespace cmdeck::shell {
namespace {

using numkit::Value;
using numkit::nk_lang::NativeFieldValue;
using numkit::nk_lang::NativeModuleBuilder;
using numkit::nk_lang::NativeStructFieldDef;
using numkit::nk_lang::makeNativeList;
using numkit::nk_lang::makeNativeStruct;

[[nodiscard]] NativeStructFieldDef makeField(keel::StringRef name, keel::StringRef ty) {
    return NativeStructFieldDef{keel::String::from(name), keel::String::from(ty)};
}

void install_cmdeck_os_module(numkit::Engine& eng, INkOsProvider& os) {
    INkOsProvider* osp = &os;
    NativeModuleBuilder b("os");

    const NativeStructFieldDef memFields[6]{
        makeField("usedBytes", "i64"), makeField("totalBytes", "i64"), makeField("freeBytes", "i64"),
        makeField("usedMib", "i64"), makeField("totalMib", "i64"), makeField("freeMib", "i64"),
    };
    const NativeStructFieldDef diskFields[6]{
        makeField("name", "str"), makeField("removable", "bool"), makeField("writeProtected", "bool"),
        makeField("mountedBoot", "bool"), makeField("mountedData", "bool"), makeField("totalBytes", "i64"),
    };
    const NativeStructFieldDef usbFields[6]{
        makeField("slotId", "i64"), makeField("rootPort", "i64"), makeField("vendorId", "i64"),
        makeField("productId", "i64"), makeField("manufacturer", "str"), makeField("product", "str"),
    };
    const NativeStructFieldDef pciFields[6]{
        makeField("bus", "i64"), makeField("device", "i64"), makeField("function", "i64"),
        makeField("vendorId", "i64"), makeField("deviceId", "i64"), makeField("category", "str"),
    };
    const NativeStructFieldDef drvFields[3]{
        makeField("name", "str"), makeField("path", "str"), makeField("mappedPages", "i64"),
    };
    const NativeStructFieldDef procFields[4]{
        makeField("pid", "i64"), makeField("name", "str"), makeField("running", "bool"), makeField("exitCode", "i64"),
    };
    const NativeStructFieldDef netFields[4]{
        makeField("ip", "str"), makeField("nic", "str"), makeField("mac", "str"), makeField("up", "bool"),
    };
    const NativeStructFieldDef bootFields[4]{
        makeField("supported", "bool"), makeField("bootCurrent", "i64"), makeField("bootNext", "i64"), makeField("armed", "bool"),
    };

    b.structType("MemoryInfo", keel::ArrayRef<NativeStructFieldDef>(memFields, 6u));
    b.structType("DiskInfo", keel::ArrayRef<NativeStructFieldDef>(diskFields, 6u));
    b.structType("UsbDeviceInfo", keel::ArrayRef<NativeStructFieldDef>(usbFields, 6u));
    b.structType("PciDeviceInfo", keel::ArrayRef<NativeStructFieldDef>(pciFields, 6u));
    b.structType("DriverInfo", keel::ArrayRef<NativeStructFieldDef>(drvFields, 3u));
    b.structType("ProcessInfo", keel::ArrayRef<NativeStructFieldDef>(procFields, 4u));
    b.structType("NetworkInfo", keel::ArrayRef<NativeStructFieldDef>(netFields, 4u));
    b.structType("BootNextInfo", keel::ArrayRef<NativeStructFieldDef>(bootFields, 4u));

    b.fn("uname", "str", [osp](keel::ArrayRef<Value>) -> Value {
        return Value::fromString(osp->uname().as_ref());
    });
    b.fn("uptimeMs", "i64", [osp](keel::ArrayRef<Value>) -> Value {
        return Value::intScalar(keel::as<keel::i64>(osp->uptimeMs()));
    });
    b.fn("cpuTempC", "opt<i64>", [osp](keel::ArrayRef<Value>) -> Value {
        const keel::Optional<keel::i32> t = osp->cpuTempC();
        return t.has_value() ? Value::intScalar(keel::as<keel::i64>(*t)) : Value::none();
    });
    b.fn("memory", "MemoryInfo", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        const keel::u64 freeBytes = (sn.total_ram_bytes >= sn.used_ram_bytes)
            ? (sn.total_ram_bytes - sn.used_ram_bytes)
            : 0ULL;
        const NativeFieldValue fv[6]{
            {"usedBytes", Value::intScalar(keel::as<keel::i64>(sn.used_ram_bytes))},
            {"totalBytes", Value::intScalar(keel::as<keel::i64>(sn.total_ram_bytes))},
            {"freeBytes", Value::intScalar(keel::as<keel::i64>(freeBytes))},
            {"usedMib", Value::intScalar(keel::as<keel::i64>(sn.used_ram_bytes / (1024ULL * 1024ULL)))},
            {"totalMib", Value::intScalar(keel::as<keel::i64>(sn.total_ram_bytes / (1024ULL * 1024ULL)))},
            {"freeMib", Value::intScalar(keel::as<keel::i64>(freeBytes / (1024ULL * 1024ULL)))},
        };
        return makeNativeStruct("MemoryInfo", keel::ArrayRef<NativeFieldValue>(fv, 6u));
    });
    b.fn("disks", "list<DiskInfo>", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        keel::Array<Value> items;
        items.reserve(sn.disks.size());
        for (keel::usize i = 0u; i < sn.disks.size(); ++i) {
            const auto& d = sn.disks[i];
            const keel::u64 totalBytes = d.block_count * keel::as<keel::u64>(d.block_size);
            const NativeFieldValue fv[6]{
                {"name", Value::fromString(d.name.as_ref())},
                {"removable", Value::logicalScalar(d.removable)},
                {"writeProtected", Value::logicalScalar(d.write_protected)},
                {"mountedBoot", Value::logicalScalar(d.mounted_boot)},
                {"mountedData", Value::logicalScalar(d.mounted_data)},
                {"totalBytes", Value::intScalar(keel::as<keel::i64>(totalBytes))},
            };
            items.push_back(makeNativeStruct("DiskInfo", keel::ArrayRef<NativeFieldValue>(fv, 6u)));
        }
        return makeNativeList(keel::move(items));
    });
    b.fn("usbDevices", "list<UsbDeviceInfo>", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        keel::Array<Value> items;
        items.reserve(sn.usb_devices.size());
        for (keel::usize i = 0u; i < sn.usb_devices.size(); ++i) {
            const auto& u = sn.usb_devices[i];
            const NativeFieldValue fv[6]{
                {"slotId", Value::intScalar(keel::as<keel::i64>(u.slot_id))},
                {"rootPort", Value::intScalar(keel::as<keel::i64>(u.root_port))},
                {"vendorId", Value::intScalar(keel::as<keel::i64>(u.vendor_id))},
                {"productId", Value::intScalar(keel::as<keel::i64>(u.product_id))},
                {"manufacturer", Value::fromString(u.manufacturer.as_ref())},
                {"product", Value::fromString(u.product.as_ref())},
            };
            items.push_back(makeNativeStruct("UsbDeviceInfo", keel::ArrayRef<NativeFieldValue>(fv, 6u)));
        }
        return makeNativeList(keel::move(items));
    });
    b.fn("pciDevices", "list<PciDeviceInfo>", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        keel::Array<Value> items;
        items.reserve(sn.pcie_devices.size());
        for (keel::usize i = 0u; i < sn.pcie_devices.size(); ++i) {
            const auto& d = sn.pcie_devices[i];
            const NativeFieldValue fv[6]{
                {"bus", Value::intScalar(keel::as<keel::i64>(d.bus))},
                {"device", Value::intScalar(keel::as<keel::i64>(d.device))},
                {"function", Value::intScalar(keel::as<keel::i64>(d.function))},
                {"vendorId", Value::intScalar(keel::as<keel::i64>(d.vendor_id))},
                {"deviceId", Value::intScalar(keel::as<keel::i64>(d.device_id))},
                {"category", Value::fromString(ClassifyPcieClass(d.class_code, d.subclass))},
            };
            items.push_back(makeNativeStruct("PciDeviceInfo", keel::ArrayRef<NativeFieldValue>(fv, 6u)));
        }
        return makeNativeList(keel::move(items));
    });
    b.fn("drivers", "list<DriverInfo>", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        keel::Array<Value> items;
        items.reserve(sn.drivers.size());
        for (keel::usize i = 0u; i < sn.drivers.size(); ++i) {
            const auto& m = sn.drivers[i];
            const NativeFieldValue fv[3]{
                {"name", Value::fromString(m.name.as_ref())},
                {"path", Value::fromString(m.path.as_ref())},
                {"mappedPages", Value::intScalar(keel::as<keel::i64>(m.mapped_pages))},
            };
            items.push_back(makeNativeStruct("DriverInfo", keel::ArrayRef<NativeFieldValue>(fv, 3u)));
        }
        return makeNativeList(keel::move(items));
    });
    b.fn1("loadDriver", "path", "str", "str", [osp](keel::ArrayRef<Value> args) -> Value {
        const keel::String p = args[0].toString();
        keel::String msg;
        keel::discard(osp->loadDriver(p.as_ref(), msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn("processes", "list<ProcessInfo>", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        keel::Array<Value> items;
        items.reserve(sn.processes.size());
        for (keel::usize i = 0u; i < sn.processes.size(); ++i) {
            const auto& pr = sn.processes[i];
            const NativeFieldValue fv[4]{
                {"pid", Value::intScalar(keel::as<keel::i64>(pr.pid))},
                {"name", Value::fromString(pr.name.as_ref())},
                {"running", Value::logicalScalar(!pr.exited)},
                {"exitCode", Value::intScalar(keel::as<keel::i64>(pr.exit_code))},
            };
            items.push_back(makeNativeStruct("ProcessInfo", keel::ArrayRef<NativeFieldValue>(fv, 4u)));
        }
        return makeNativeList(keel::move(items));
    });
    b.fn1("spawn", "path", "str", "str", [osp](keel::ArrayRef<Value> args) -> Value {
        const keel::String p = args[0].toString();
        keel::String msg;
        keel::discard(osp->launchApp(p.as_ref(), {}, "/data/apps", msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn1("kill", "pid", "i64", "str", [osp](keel::ArrayRef<Value> args) -> Value {
        const keel::u64 pid = keel::as<keel::u64>(args[0].toScalar());
        keel::String msg;
        keel::discard(osp->killProcess(pid, msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn("network", "NetworkInfo", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        const NativeFieldValue fv[4]{
            {"ip", Value::fromString(sn.ip_addr.as_ref())},
            {"nic", Value::fromString(sn.nic_name.as_ref())},
            {"mac", Value::fromString(sn.mac_addr.as_ref())},
            {"up", Value::logicalScalar(sn.net_up)},
        };
        return makeNativeStruct("NetworkInfo", keel::ArrayRef<NativeFieldValue>(fv, 4u));
    });
    b.fn1("setIpv4", "spec", "str", "str", [osp](keel::ArrayRef<Value> args) -> Value {
        const keel::String spec = args[0].toString();
        keel::String msg;
        keel::discard(osp->applyNetworkIpv4(spec.as_ref(), msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn("bootNext", "BootNextInfo", [osp](keel::ArrayRef<Value>) -> Value {
        DeckSystemSnapshot sn{};
        osp->pollAndSnapshot(sn);
        const NativeFieldValue fv[4]{
            {"supported", Value::logicalScalar(sn.bootnext_supported)},
            {"bootCurrent", Value::intScalar(keel::as<keel::i64>(sn.boot_current))},
            {"bootNext", Value::intScalar(keel::as<keel::i64>(sn.boot_next))},
            {"armed", Value::logicalScalar(sn.has_boot_next)},
        };
        return makeNativeStruct("BootNextInfo", keel::ArrayRef<NativeFieldValue>(fv, 4u));
    });
    b.fn("armBootNext", "str", [osp](keel::ArrayRef<Value>) -> Value {
        keel::String msg;
        keel::discard(osp->armBootNext(msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn("clearBootNext", "str", [osp](keel::ArrayRef<Value>) -> Value {
        keel::String msg;
        keel::discard(osp->clearBootNext(msg));
        return Value::fromString(msg.as_ref());
    });
    b.fn("dmesg", "str", [osp](keel::ArrayRef<Value>) -> Value {
        keel::String log;
        osp->readKernelLog(log);
        return Value::fromString(log.as_ref());
    });
    b.fn("reboot", "str", [osp](keel::ArrayRef<Value>) -> Value {
        osp->requestPowerAction(DeckPowerAction::RebootSelf);
        return Value::fromString("reboot requested");
    });
    b.fn("bootHost", "str", [osp](keel::ArrayRef<Value>) -> Value {
        osp->requestPowerAction(DeckPowerAction::RebootHost);
        return Value::fromString("host reboot requested");
    });
    b.fn("powerOff", "str", [osp](keel::ArrayRef<Value>) -> Value {
        osp->requestPowerAction(DeckPowerAction::PowerOff);
        return Value::fromString("power off requested");
    });

    numkit::nk_lang::registerNativeModule(eng, b.build());
}

} // namespace

struct NkSessionHost::Impl {
    INkOsProvider& osProvider;
    keel::String packagesDir{};
    numkit::Engine engine{};
    numkit::nk_lang::ReplSession repl;
    numkit::nk_ui::EmbeddedUiAppManager uiApps;

    Impl(keel::StringRef sandboxRoot, INkOsProvider& os)
        : osProvider(os),
          packagesDir(keel::path_join(sandboxRoot, "data/numkit/packages")),
          repl(engine, keel::path_join(sandboxRoot, "data/numkit/packages/__cmdeck_repl__.nk").as_ref()),
          uiApps([this](numkit::Engine& appEngine) {
              appEngine.pluginLoader().addSearchPath(packagesDir.as_ref());
              install_cmdeck_os_module(appEngine, osProvider);
          }, 200u) {
        numkit::nk_lang::install(engine);
        engine.pluginLoader().addSearchPath(packagesDir.as_ref());
        install_cmdeck_os_module(engine, osProvider);
    }
};

NkSessionHost::NkSessionHost(keel::StringRef sandboxRoot, INkOsProvider& osProvider)
    : m_impl(keel::make_unique<Impl>(sandboxRoot, osProvider)),
      m_sandboxRoot(keel::String::from(sandboxRoot)),
      m_packagesDir(keel::path_join(sandboxRoot, "data/numkit/packages")) {}

NkSessionHost::~NkSessionHost() noexcept = default;

bool NkSessionHost::isIncompleteInput(keel::StringRef code) noexcept {
    return numkit::nk_lang::isIncompleteReplInput(code);
}

bool NkSessionHost::evalReplLine(keel::StringRef line,
                                 keel::String& outText,
                                 bool& outIsError,
                                 keel::u64& outOpenedUiAppId) {
    outOpenedUiAppId = 0u;
    if (numkit::nk_ui::EmbeddedUiAppManager::snippetCallsUiRun(line, "ui")) {
        keel::String src;
        if (!numkit::nk_ui::EmbeddedUiAppManager::scriptCallsUiRun(line)) {
            src.append("ui = use(\"ui\");\n");
        }
        if (line.find("use(\"os\")") == keel::kInvalidIndex && line.find("os.") != keel::kInvalidIndex) {
            src.append("os = use(\"os\");\n");
        }
        src.append(line);
        const bool ok = m_impl->uiApps.launchSource(
            src.as_ref(), "<repl-ui>.nk", "REPL UI App", outText, outOpenedUiAppId);
        outIsError = !ok;
        return ok;
    }
    const auto r = m_impl->repl.eval(line);
    if (!r.ok) {
        outIsError = true;
        outText = r.errorMessage.clone();
        return false;
    }
    outIsError = false;
    outText = r.combinedOutput.clone();
    return true;
}

void NkSessionHost::resetRepl() {
    m_impl->repl.reset();
}

bool NkSessionHost::runScriptFile(keel::StringRef vfsPath, keel::String& outMsg, keel::u64& outOpenedUiAppId) {
    outMsg.clear();
    outOpenedUiAppId = 0u;
    keel::String rel = keel::String::from(vfsPath);
    while (!rel.empty() && rel.front() == '/') rel.erase(0u);
    const keel::String hostPath = keel::path_join(m_sandboxRoot.as_ref(), rel.as_ref());

    auto textRes = keel::fs_read_text(hostPath.as_ref());
    if (textRes.is_err()) {
        outMsg.assign("Cannot read script file");
        return false;
    }
    const keel::String src = keel::move(textRes.value());
    if (numkit::nk_ui::EmbeddedUiAppManager::scriptCallsUiRun(src.as_ref())) {
        return m_impl->uiApps.launchSource(src.as_ref(), hostPath.as_ref(), vfsPath, outMsg, outOpenedUiAppId);
    }

    numkit::nk_lang::ExecOptions eopts{};
    eopts.entryVirtualPath = hostPath.clone();
    keel::String printed;
    auto prevOut = m_impl->engine.swapOutputFunc([&printed](keel::StringRef s) { printed.append(s); });
    const auto res = numkit::nk_lang::evalSourceSafe(m_impl->engine, src.as_ref(), eopts);
    m_impl->engine.swapOutputFunc(keel::move(prevOut));
    if (!res.ok) {
        outMsg.assign(res.errorMessage.as_ref());
        return false;
    }
    outMsg = printed.empty() ? keel::String::from("Script finished (exit 0)") : keel::move(printed);
    return true;
}

void NkSessionHost::listRunningApps(keel::Array<DeckRunningUiAppInfo>& out) const {
    out.clear();
    keel::Array<numkit::nk_ui::EmbeddedUiAppInfo> tmp;
    keel::usize cap = 16u;
    keel::usize n = 0u;
    for (;;) {
        tmp.resize(cap);
        n = m_impl->uiApps.listRunningApps(tmp.as_mut_ref());
        if (n < cap) break;
        cap *= 2u;
    }
    out.reserve(n);
    for (keel::usize i = 0u; i < n; ++i) {
        DeckRunningUiAppInfo dst{};
        dst.app_id = tmp[i].appId;
        dst.pid = tmp[i].slotPid;
        dst.title = tmp[i].title;
        dst.monogram = MakeAppMonogram(tmp[i].title.as_ref());
        dst.source_path = tmp[i].sourcePath;
        dst.fullscreen = false;
        out.push_back(dst);
    }
}

void NkSessionHost::renderRunningApp(keel::u64 appId, guikit::Context& ui) {
    m_impl->uiApps.renderApp(appId, ui);
}

void NkSessionHost::closeRunningApp(keel::u64 appId) {
    m_impl->uiApps.closeApp(appId);
}

void NkSessionHost::closeAllApps() noexcept {
    m_impl->uiApps.closeAll();
}

} // namespace cmdeck::shell
