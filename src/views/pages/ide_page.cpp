#include "cmdeck/shell/views/pages/ide_page.hpp"

#include "guikit/app/main_window.hpp"

#if defined(CMDECK_SHELL_HAS_IDE)
#include "keel/array.h"
#include "keel/ipc.h"
#include "keel/string.h"
#include "numkit/ide/ide_app.hpp"
#include "numkit/ide/views/modals/inspector_modal.hpp"
#endif

namespace cmdeck::shell {
using namespace keel;

struct IdePage::Impl {
#if defined(CMDECK_SHELL_HAS_IDE)
    numkit::ide::IdeApp app{};
    numkit::ide::InspectorModal standaloneInspector{};
    guikit::MainWindow* activeWin = nullptr;
    u64 workerId = 0u;
    bool starterConfigured = false;
    bool engineStarted = false;
    bool persistenceLoaded = false;

    void configureStarter(IDeckSystemBackend& backend) {
        if (starterConfigured) return;
        starterConfigured = true;
        app.setEmbeddedInHostShell(true);

        const String initDir = backend.defaultIdeWorkingDir();
        if (!initDir.empty()) {
            app.session().setInitialCwd(initDir.as_ref());
        }
        Array<String> searchPaths;
        backend.getDefaultIdeSearchPaths(searchPaths);
        if (!searchPaths.empty()) {
            app.session().setConfiguredSearchPaths(searchPaths.as_ref());
        }

        IDeckSystemBackend* bp = &backend;
        Impl* self = this;
        app.setInProcessEngineStarter([bp, self](numkit::ide::EngineSession& sess,
                                                 numkit::ide::EngineSession::WakeFn wake) -> bool {
            sess.stop();
            if (self->workerId != 0u) {
                bp->stopIdeWorkerChannel(self->workerId);
                self->workerId = 0u;
            }
            if (sess.cwd().empty()) {
                const String defDir = bp->defaultIdeWorkingDir();
                if (!defDir.empty()) sess.setInitialCwd(defDir.as_ref());
            }
            if (sess.configuredSearchPaths().empty()) {
                Array<String> sp;
                bp->getDefaultIdeSearchPaths(sp);
                if (!sp.empty()) sess.setConfiguredSearchPaths(sp.as_ref());
            }
            ipc::IpcChannel clientChan{};
            const u64 wid = bp->spawnIdeWorkerChannel(clientChan);
            if (wid == 0u) {
                return false;
            }
            self->workerId = wid;
            if (sess.startOwnedChannel(keel::move(clientChan), keel::move(wake)).is_err()) {
                bp->stopIdeWorkerChannel(self->workerId);
                self->workerId = 0u;
                return false;
            }
            return true;
        });
    }

    void ensureReady(IDeckSystemBackend& backend, guikit::MainWindow* win, bool dataMounted) {
        activeWin = win;
        configureStarter(backend);

        if (dataMounted && !persistenceLoaded) {
            persistenceLoaded = true;
            const String sessionPath = backend.resolveIdeHostPath("/data/etc/ide_session.json");
            if (!sessionPath.empty()) {
                keel::discard(app.enableSessionPersistence(sessionPath.as_ref()));
            }
        }

        if (!engineStarted) {
            engineStarted = true;
            Impl* self = this;
            keel::discard(app.startEngine({}, [self]() {
                if (self->activeWin != nullptr) {
                    self->activeWin->WakeUp();
                }
            }));
        }
    }

    void shutdown(IDeckSystemBackend& backend) noexcept {
        app.session().stop();
        if (workerId != 0u) {
            backend.stopIdeWorkerChannel(workerId);
            workerId = 0u;
        }
    }
#endif
};

IdePage::IdePage(IDeckSystemBackend& backend)
    : m_backend(backend)
    , m_impl(keel::make_unique<Impl>()) {}

IdePage::~IdePage() noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (m_impl) {
        m_impl->shutdown(m_backend);
    }
#endif
}

bool IdePage::IsAvailable() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_backend.supportsEmbeddedIde();
#else
    return false;
#endif
}

void IdePage::Render(guikit::Context& ui, guikit::MainWindow* win, bool dataMounted) {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!IsAvailable()) return;
    m_impl->ensureReady(m_backend, win, dataMounted);
    m_impl->app.render(ui, nullptr);
#else
    keel::discard(ui);
    keel::discard(win);
    keel::discard(dataMounted);
#endif
}

bool IdePage::OpenFile(
    guikit::MainWindow* win,
    bool dataMounted,
    StringRef vfsOrHostPath,
    u32 line,
    u32 col
) {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!IsAvailable() || vfsOrHostPath.empty()) return false;
    m_impl->ensureReady(m_backend, win, dataMounted);
    const String hostPath = m_backend.resolveIdeHostPath(vfsOrHostPath);
    return m_impl->app.openFile(hostPath.as_ref(), line, col);
#else
    keel::discard(win);
    keel::discard(dataMounted);
    keel::discard(vfsOrHostPath);
    keel::discard(line);
    keel::discard(col);
    return false;
#endif
}

bool IdePage::IsInspectableDataFile(StringRef vfsOrHostPath) const {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!IsAvailable() || vfsOrHostPath.empty()) return false;
    return m_impl->app.session().isInspectableDataFile(vfsOrHostPath);
#else
    keel::discard(vfsOrHostPath);
    return false;
#endif
}

void IdePage::OpenStandaloneInspector(
    guikit::MainWindow* win,
    bool dataMounted,
    StringRef vfsOrHostPath
) {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!IsAvailable() || vfsOrHostPath.empty()) return;
    m_impl->ensureReady(m_backend, win, dataMounted);
    const String hostPath = m_backend.resolveIdeHostPath(vfsOrHostPath);
    m_impl->standaloneInspector.openDataFile(hostPath.as_ref());
#else
    keel::discard(win);
    keel::discard(dataMounted);
    keel::discard(vfsOrHostPath);
#endif
}

void IdePage::RenderStandaloneInspectorModal(guikit::Context& ui, guikit::MainWindow* win, bool isIdeActiveSection) {
#if defined(CMDECK_SHELL_HAS_IDE)
    m_impl->activeWin = win;
    if (!m_impl->standaloneInspector.isOpen()) return;
    if (!isIdeActiveSection) {
        m_impl->app.session().poll();
        m_impl->app.session().servicePendingHostFileDialogs(ui);
    }
    Impl* self = m_impl.get();
    m_impl->standaloneInspector.render(ui, m_impl->app.session(), {}, [self]() {
        keel::discard(self->app.startEngine());
    });
#else
    keel::discard(ui);
    keel::discard(win);
    keel::discard(isIdeActiveSection);
#endif
}

bool IdePage::IsStandaloneInspectorOpen() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_impl && m_impl->standaloneInspector.isOpen();
#else
    return false;
#endif
}

bool IdePage::IsAnyModalOpen() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!m_impl) return false;
    return m_impl->standaloneInspector.isOpen() ||
           m_impl->app.inspectorModal().isOpen() ||
           m_impl->app.figuresModal().isOpen() ||
           m_impl->app.filesystemModal().isOpen() ||
           m_impl->app.terminalModal().isOpen() ||
           m_impl->app.folderPicker().IsOpen() ||
           m_impl->app.isCloseConfirmOpen();
#else
    return false;
#endif
}

} // namespace cmdeck::shell
