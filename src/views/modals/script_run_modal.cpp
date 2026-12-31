#include "cmdeck/shell/views/modals/script_run_modal.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/app/main_window.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/guikit.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/header_bar.hpp"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"

#if defined(CMDECK_SHELL_HAS_IDE)
#include "keel/array.h"
#include "keel/ipc.h"
#include "keel/string.h"
#include "numkit/ide/engine_session.hpp"
#include "numkit/ide/views/widgets/figure/figures_view.hpp"
#include "numkit/ide/views/widgets/inspector_view.hpp"
#include "numkit/ide/views/widgets/terminal_console_widget.hpp"
#endif

namespace cmdeck::shell {
using namespace keel;

struct ScriptRunModal::Impl {
    bool open = false;
    bool fullscreen = false;
    ScriptRunTab activeTab = ScriptRunTab::Console;
    FixedString<192> vfsPath{};
    FixedString<96> scriptTitle{};

#if defined(CMDECK_SHELL_HAS_IDE)
    numkit::ide::EngineSession session{};
    numkit::ide::TerminalConsoleWidget consoleWidget{};
    numkit::ide::FiguresView figuresView{};
    numkit::ide::InspectorView inspectorView{};
    guikit::MainWindow* activeWin = nullptr;
    u64 workerId = 0u;
    u64 runStartMs = 0u;
    u64 lastDurationMs = 0u;
    u64 observedEvalDoneGen = 0u;
    bool wasBusy = false;
    bool hadRunCompleted = false;
    bool lastRunHadError = false;
    bool lastRunCancelled = false;
    bool pendingRecordCompletion = false;

    void stopWorker(IDeckSystemBackend& backend) noexcept {
        session.stop();
        if (workerId != 0u) {
            backend.stopIdeWorkerChannel(workerId);
            workerId = 0u;
        }
    }

    bool ensureWorkerConnected(IDeckSystemBackend& backend, guikit::MainWindow* win) {
        activeWin = win;
        if (session.isConnected() && workerId != 0u) {
            return true;
        }
        stopWorker(backend);

        const String initDir = backend.defaultIdeWorkingDir();
        if (!initDir.empty()) {
            session.setInitialCwd(initDir.as_ref());
        }
        Array<String> sp;
        backend.getDefaultIdeSearchPaths(sp);
        if (!sp.empty()) {
            session.setConfiguredSearchPaths(sp.as_ref());
        }

        ipc::IpcChannel clientChan{};
        const u64 wid = backend.spawnIdeWorkerChannel(clientChan);
        if (wid == 0u) {
            return false;
        }
        workerId = wid;
        Impl* self = this;
        if (session.startOwnedChannel(keel::move(clientChan), [self]() {
            if (self->activeWin != nullptr) {
                self->activeWin->WakeUp();
            }
        }).is_err()) {
            backend.stopIdeWorkerChannel(workerId);
            workerId = 0u;
            return false;
        }
        return true;
    }

    bool launchCurrentScript(
        IDeckSystemBackend& backend,
        guikit::MainWindow* win,
        const Function<void(StringRef msg, bool isError)>& onStatus
    ) {
        if (!ensureWorkerConnected(backend, win)) {
            if (onStatus) onStatus("Failed to start in-process script runner", true);
            return false;
        }

        String code;
        bool isBinary = false;
        const Error readErr = backend.readEditableText(vfsPath.as_ref(), kMaxEditableFileBytes, code, isBinary);
        if (readErr.is_err() || isBinary) {
            char buf[160]{};
            if (onStatus) onStatus(format_buf(buf, "Cannot read script {}", vfsPath.as_ref()), true);
            return false;
        }

        if (session.isBusy()) {
            session.cancelEval();
        }

        // Fresh clean execution environment per Run / Re-run.
        session.consoleBuffer().Clear();
        figuresView.clear();
        figuresView.openOverview();
        inspectorView.clear();
        inspectorView.openWorkspace();
        keel::discard(session.resetWorkspace());
        keel::discard(session.eval("close('all');", true, {}, {}, false));

        const String hostPath = backend.resolveIdeHostPath(vfsPath.as_ref());
        const String runDir = numkit::ide::EngineSession::resolveScriptRunDirectory(hostPath.as_ref());
        if (!runDir.empty() && fs_is_dir(runDir.as_ref())) {
            keel::discard(session.setCwd(runDir.as_ref()));
        }
        const StringRef scriptDir = path_dirname(hostPath.as_ref());

        observedEvalDoneGen = session.evalCompletionGeneration();
        runStartMs = MonotonicMsSafe();
        lastDurationMs = 0u;
        hadRunCompleted = false;
        lastRunHadError = false;
        lastRunCancelled = false;
        pendingRecordCompletion = true;
        wasBusy = true;

        keel::discard(session.eval(
            code.as_ref(),
            false,
            scriptDir,
            hostPath.as_ref(),
            true
        ));
        return true;
    }
#endif
};

ScriptRunModal::ScriptRunModal(IDeckSystemBackend& backend)
    : m_backend(backend)
    , m_impl(keel::make_unique<Impl>()) {}

ScriptRunModal::~ScriptRunModal() noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (m_impl) {
        m_impl->stopWorker(m_backend);
    }
#endif
}

bool ScriptRunModal::IsAvailable() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_backend.supportsEmbeddedIde();
#else
    return false;
#endif
}

bool ScriptRunModal::IsOpen() const noexcept {
    return m_impl && m_impl->open;
}

bool ScriptRunModal::IsBusy() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_impl && m_impl->open && m_impl->session.isBusy();
#else
    return false;
#endif
}

bool ScriptRunModal::IsFullscreen() const noexcept {
    return m_impl && m_impl->fullscreen;
}

void ScriptRunModal::SetFullscreen(bool fullscreen) noexcept {
    if (m_impl) m_impl->fullscreen = fullscreen;
}

ScriptRunTab ScriptRunModal::ActiveTab() const noexcept {
    return m_impl ? m_impl->activeTab : ScriptRunTab::Console;
}

void ScriptRunModal::SetActiveTab(ScriptRunTab tab) noexcept {
    if (m_impl) m_impl->activeTab = tab;
}

StringRef ScriptRunModal::ScriptVfsPath() const noexcept {
    return m_impl ? m_impl->vfsPath.as_ref() : StringRef{};
}

usize ScriptRunModal::FigureCount() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_impl ? m_impl->session.figures().size() : 0u;
#else
    return 0u;
#endif
}

usize ScriptRunModal::WorkspaceVarCount() const noexcept {
#if defined(CMDECK_SHELL_HAS_IDE)
    return m_impl ? m_impl->session.workspace().size() : 0u;
#else
    return 0u;
#endif
}

bool ScriptRunModal::OpenAndRun(
    guikit::MainWindow* win,
    StringRef vfsPath,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
#if defined(CMDECK_SHELL_HAS_IDE)
    if (!IsAvailable() || vfsPath.empty()) return false;
    const String norm = NormalizeVfsInput("/data", vfsPath);
    m_impl->vfsPath.assign(norm.as_ref());
    m_impl->scriptTitle.assign(path_basename(norm.as_ref()));
    m_impl->activeTab = ScriptRunTab::Console;
    m_impl->open = true;
    if (!m_impl->launchCurrentScript(m_backend, win, onStatus)) {
        m_impl->open = false;
        return false;
    }
    char sb[160]{};
    if (onStatus) onStatus(format_buf(sb, "Running {}...", m_impl->scriptTitle.as_ref()), false);
    return true;
#else
    keel::discard(win);
    keel::discard(vfsPath);
    keel::discard(onStatus);
    return false;
#endif
}

void ScriptRunModal::Close() noexcept {
    if (!m_impl) return;
    m_impl->open = false;
    m_impl->fullscreen = false;
#if defined(CMDECK_SHELL_HAS_IDE)
    if (m_impl->session.isBusy()) {
        m_impl->session.cancelEval();
    }
    m_impl->stopWorker(m_backend);
#endif
}

void ScriptRunModal::Render(
    guikit::Context& ui,
    guikit::MainWindow* win,
    const ScriptRunModalCallbacks& cbs
) {
#if defined(CMDECK_SHELL_HAS_IDE)
    using namespace guikit;
    if (!m_impl || !m_impl->open) return;

    m_impl->activeWin = win;
    m_impl->session.poll();
    m_impl->session.servicePendingHostFileDialogs(ui);

    // Sync workspace statistics scope when Workspace tab is active.
    const numkit::ide::VarStatsScope desiredScope =
        (m_impl->activeTab == ScriptRunTab::Workspace)
            ? m_impl->inspectorView.requiredWorkspaceStatsScope()
            : numkit::ide::VarStatsScope::None;
    m_impl->session.setWorkspaceStatsScope(desiredScope);

    const bool isBusy = m_impl->session.isBusy();
    const u64 curDoneGen = m_impl->session.evalCompletionGeneration();
    if (!isBusy && (m_impl->wasBusy || curDoneGen != m_impl->observedEvalDoneGen)) {
        m_impl->wasBusy = false;
        m_impl->observedEvalDoneGen = curDoneGen;
        m_impl->hadRunCompleted = true;
        const auto& lastEv = m_impl->session.lastEvalResponse();
        m_impl->lastRunCancelled = lastEv.cancelled;
        m_impl->lastRunHadError = !lastEv.ok && !lastEv.cancelled;
        m_impl->lastDurationMs = MonotonicMsSafe() - m_impl->runStartMs;

        if (m_impl->pendingRecordCompletion) {
            m_impl->pendingRecordCompletion = false;
            char msgBuf[192]{};
            if (m_impl->lastRunCancelled) {
                const StringRef cancelMsg = "Script interrupted (Ctrl+C)";
                if (cbs.onStatus) cbs.onStatus(cancelMsg, false);
                if (cbs.onRecordLaunch) cbs.onRecordLaunch(m_impl->scriptTitle.as_ref(), cancelMsg, false);
            } else if (m_impl->lastRunHadError) {
                const StringRef errSummary = lastEv.error_msg.empty()
                    ? StringRef("Script execution failed")
                    : lastEv.error_msg.as_ref();
                if (cbs.onStatus) cbs.onStatus(errSummary, true);
                if (cbs.onRecordLaunch) cbs.onRecordLaunch(m_impl->scriptTitle.as_ref(), errSummary, true);
            } else {
                const StringRef okSummary = format_buf(
                    msgBuf,
                    "Finished {} ({} ms · {} fig · {} var)",
                    m_impl->scriptTitle.as_ref(),
                    m_impl->lastDurationMs,
                    m_impl->session.figures().size(),
                    m_impl->session.workspace().size()
                );
                if (cbs.onStatus) cbs.onStatus(okSummary, false);
                if (cbs.onRecordLaunch) cbs.onRecordLaunch(m_impl->scriptTitle.as_ref(), okSummary, false);
            }
            if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        }
    } else if (isBusy) {
        m_impl->wasBusy = true;
        ui.RequestRepaint(2);
    }

    const usize figCount = m_impl->session.figures().size();
    const usize varCount = m_impl->session.workspace().size();

    const bool hasPopup = ui.GetOpenPopupId().IsValid() || ui.HasOpenTransientOverlay();
    const bool consoleSearchOpen = (m_impl->activeTab == ScriptRunTab::Console) && m_impl->consoleWidget.isSearchOpen();
    const bool figSubplotFocused = (m_impl->activeTab == ScriptRunTab::Figures) && m_impl->figuresView.isSubplotFocused();
    const bool inspectorBusy = (m_impl->activeTab == ScriptRunTab::Workspace) && m_impl->inspectorView.isModalBusy();
    const bool editingText = ui.WantsTextInput();

    const Vec2 vp = ui.GetLogicalViewport();
    const f32 maxW = max(280.0f, vp.x - 32.0f);
    const f32 maxH = max(220.0f, vp.y - 32.0f);
    const f32 frameW = m_impl->fullscreen ? vp.x : clamp(vp.x * 0.82f, min(640.0f, maxW), maxW);
    const f32 frameH = m_impl->fullscreen ? vp.y : clamp(vp.y * 0.82f, min(440.0f, maxH), maxH);
    const Border frameBorder = m_impl->fullscreen ? Border{.width = 0.0f, .radius = 0.0f} : Border{.width = 1.0f};

    bool modalOpenFlag = m_impl->open;
    ModalOptions mopts{};
    mopts.backdropOpacity = 0.55f;
    mopts.closeOnBackdrop = !isBusy;
    mopts.closeOnEscape = false;
    mopts.role = ModalRole::Window;

    bool triggerRerun = false;
    bool triggerClose = false;
    bool triggerOpenInIde = false;
    bool triggerJumpLocation = false;
    String jumpVfsPath{};
    usize jumpLine = 1u;
    usize jumpCol = 1u;

    if (auto modal = Modal(ui, modalOpenFlag, mopts)) {
        auto frameCol = Box(ui, BoxOptions{
            .direction = FlexDirection::Column,
            .gap = 0.0f,
            .padding = Padding::All(0.0f),
            .width = AxisSize::Fixed(frameW),
            .height = AxisSize::Fixed(frameH),
            .background = StateColor{ui.GetTheme().palette.surface},
            .border = frameBorder,
        });

        const auto mods = ui.GetKeyModifiers();
        if (!hasPopup && !inspectorBusy) {
            if (mods.IsPrimary() && !mods.shift && !mods.alt) {
                if (ui.ConsumeKey(Key::Digit1)) m_impl->activeTab = ScriptRunTab::Console;
                else if (ui.ConsumeKey(Key::Digit2)) m_impl->activeTab = ScriptRunTab::Figures;
                else if (ui.ConsumeKey(Key::Digit3)) m_impl->activeTab = ScriptRunTab::Workspace;
            } else if (!mods.Any()) {
                if (!isBusy && ui.ConsumeKey(Key::F9)) {
                    triggerRerun = true;
                } else if (!consoleSearchOpen && !figSubplotFocused && !editingText && ui.ConsumeKey(Key::Escape)) {
                    if (m_impl->activeTab == ScriptRunTab::Workspace && m_impl->inspectorView.canGoBack()) {
                        keel::discard(m_impl->inspectorView.goBack(m_impl->session));
                    } else if (m_impl->activeTab == ScriptRunTab::Figures &&
                               !m_impl->figuresView.isOverview() &&
                               figCount > 1u) {
                        m_impl->figuresView.openOverview();
                    } else {
                        triggerClose = true;
                    }
                }
            }
        }

        // Single unified 34 dp HeaderBar with left script status, center [Console | Figures | Workspace], and right controls.
        if (auto hb = HeaderBar(ui, HeaderBarOptions{
            .title = m_impl->scriptTitle.as_ref(),
            .icon = Icon::Play(),
            .showWindowTitle = false,
            .centerTitle = false,
            .showWindowControls = false,
            .bindToWindow = false,
            .allowDrag = false,
            .allowDoubleClickMaximize = true,
            .size = UiSize::Sm,
        })) {
            char statusBuf[48]{};
            if (isBusy) {
                const u64 elapsed = MonotonicMsSafe() - m_impl->runStartMs;
                Tag(ui, format_buf(statusBuf, "RUNNING · {} ms", elapsed), TagOptions{
                    .size = UiSize::Sm,
                    .variant = UiVariant::Info,
                });
            } else if (m_impl->hadRunCompleted && m_impl->lastRunCancelled) {
                Tag(ui, "STOPPED", TagOptions{
                    .size = UiSize::Sm,
                    .variant = UiVariant::Warning,
                });
            } else if (m_impl->hadRunCompleted && m_impl->lastRunHadError) {
                Tag(ui, "ERROR", TagOptions{
                    .size = UiSize::Sm,
                    .variant = UiVariant::Danger,
                });
            } else if (m_impl->hadRunCompleted) {
                Tag(ui, format_buf(statusBuf, "DONE · {} ms", m_impl->lastDurationMs), TagOptions{
                    .size = UiSize::Sm,
                    .variant = UiVariant::Success,
                });
            }

            hb.Spacer();

            char figBadge[24]{};
            char wsBadge[24]{};
            const StringRef figBadgeRef = (figCount > 0u) ? format_buf(figBadge, "{}", figCount) : StringRef{};
            const StringRef wsBadgeRef = (varCount > 0u) ? format_buf(wsBadge, "{}", varCount) : StringRef{};

            const bool isConsole = (m_impl->activeTab == ScriptRunTab::Console);
            const bool isFigures = (m_impl->activeTab == ScriptRunTab::Figures);
            const bool isWorkspace = (m_impl->activeTab == ScriptRunTab::Workspace);

            if (Button(ui, ButtonOptions{
                .text = "Console",
                .icon = Icon::RunSection(),
                .active = isConsole,
                .tooltip = "Console Output & Interactive Prompt (Ctrl+1)",
                .size = UiSize::Sm,
                .style = isConsole ? ButtonStyle::Soft : ButtonStyle::Ghost,
                .variant = isConsole ? UiVariant::Primary : UiVariant::Default,
            }).clicked) {
                m_impl->activeTab = ScriptRunTab::Console;
            }
            if (Button(ui, ButtonOptions{
                .text = "Figures",
                .badge = figBadgeRef,
                .icon = Icon::LineChart(),
                .active = isFigures,
                .tooltip = "Generated Figures & Interactive Plots (Ctrl+2)",
                .size = UiSize::Sm,
                .style = isFigures ? ButtonStyle::Soft : ButtonStyle::Ghost,
                .variant = isFigures ? UiVariant::Primary : UiVariant::Default,
            }).clicked) {
                m_impl->activeTab = ScriptRunTab::Figures;
            }
            if (Button(ui, ButtonOptions{
                .text = "Workspace",
                .badge = wsBadgeRef,
                .icon = Icon::Table(),
                .active = isWorkspace,
                .tooltip = "Script Workspace Variables & Data Inspector (Ctrl+3)",
                .size = UiSize::Sm,
                .style = isWorkspace ? ButtonStyle::Soft : ButtonStyle::Ghost,
                .variant = isWorkspace ? UiVariant::Primary : UiVariant::Default,
            }).clicked) {
                m_impl->activeTab = ScriptRunTab::Workspace;
            }

            hb.Spacer();

            if (isBusy) {
                if (Button(ui, ButtonOptions{
                    .text = "Stop",
                    .badge = "^C",
                    .icon = Icon::Stop(),
                    .tooltip = "Interrupt Script Execution (Ctrl+C)",
                    .size = UiSize::Sm,
                    .style = ButtonStyle::Soft,
                    .variant = UiVariant::Danger,
                }).clicked) {
                    m_impl->session.cancelEval();
                }
            } else {
                if (Button(ui, ButtonOptions{
                    .text = "Re-run",
                    .badge = "F9",
                    .icon = Icon::Play(),
                    .tooltip = "Clear & Re-run Script (F9)",
                    .size = UiSize::Sm,
                    .style = ButtonStyle::Soft,
                    .variant = UiVariant::Info,
                }).clicked) {
                    triggerRerun = true;
                }
            }

            if (cbs.onOpenInIde) {
                if (Button(ui, ButtonOptions{
                    .text = "Open in IDE",
                    .icon = Icon::ExternalLink(),
                    .tooltip = "Open script in NumKit IDE",
                    .size = UiSize::Sm,
                    .style = ButtonStyle::Ghost,
                }).clicked) {
                    triggerOpenInIde = true;
                }
            }

            if (hb.CaptionButton({
                .kind = WindowControlKind::Maximize,
                .tooltip = m_impl->fullscreen ? "Restore modal size" : "Expand to full window",
                .maximized = m_impl->fullscreen,
            })) {
                m_impl->fullscreen = !m_impl->fullscreen;
            }
            if (hb.CaptionButton({
                .kind = WindowControlKind::Close,
                .tooltip = "Close (Esc)",
            })) {
                triggerClose = true;
            }
            if (hb.ConsumeCaptionDoubleClick()) {
                m_impl->fullscreen = !m_impl->fullscreen;
            }
        }

        // Active surface body
        auto restartFn = [this, win, &cbs]() {
            m_impl->stopWorker(m_backend);
            keel::discard(m_impl->launchCurrentScript(m_backend, win, cbs.onStatus));
        };

        switch (m_impl->activeTab) {
            case ScriptRunTab::Console: {
                auto locClickFn = [this, &triggerJumpLocation, &jumpVfsPath, &jumpLine, &jumpCol](
                                      StringRef file,
                                      u32 line,
                                      u32 col) {
                    jumpVfsPath = m_backend.toDeckVfsPath(file);
                    jumpLine = (line > 0u) ? as<usize>(line) : 1u;
                    jumpCol = (col > 0u) ? as<usize>(col) : 1u;
                    triggerJumpLocation = true;
                };
                m_impl->consoleWidget.render(
                    ui,
                    m_impl->session,
                    locClickFn,
                    restartFn,
                    true
                );
                break;
            }
            case ScriptRunTab::Figures: {
                if (figCount == 1u && m_impl->figuresView.isOverview()) {
                    m_impl->figuresView.openFigure(m_impl->session.figures()[0].node_id);
                }
                numkit::ide::FiguresViewOptions fopts{};
                fopts.show_title_bar = false;
                fopts.show_fig_switcher = true;
                fopts.width = SizeMode::Stretch;
                fopts.height = SizeMode::Stretch;
                fopts.on_restart_engine = restartFn;
                m_impl->figuresView.render(ui, m_impl->session, fopts);
                break;
            }
            case ScriptRunTab::Workspace: {
                if (!m_impl->inspectorView.hasTarget()) {
                    m_impl->inspectorView.openWorkspace();
                }
                numkit::ide::InspectorViewOptions iopts{};
                iopts.show_title_bar = false;
                iopts.show_var_switcher = true;
                iopts.width = SizeMode::Stretch;
                iopts.height = SizeMode::Stretch;
                iopts.on_restart_engine = restartFn;
                m_impl->inspectorView.render(ui, m_impl->session, iopts);
                break;
            }
        }
    }

    if (!modalOpenFlag && m_impl->open) {
        triggerClose = true;
    }

    if (triggerRerun) {
        keel::discard(m_impl->launchCurrentScript(m_backend, win, cbs.onStatus));
    } else if (triggerOpenInIde && cbs.onOpenInIde) {
        const FixedString<192> p = m_impl->vfsPath;
        Close();
        cbs.onOpenInIde(p.as_ref(), 1u, 1u);
    } else if (triggerJumpLocation && cbs.onOpenFileLocation) {
        Close();
        cbs.onOpenFileLocation(jumpVfsPath.as_ref(), jumpLine, jumpCol);
    } else if (triggerClose) {
        Close();
    }
#else
    keel::discard(ui);
    keel::discard(win);
    keel::discard(cbs);
#endif
}

} // namespace cmdeck::shell
