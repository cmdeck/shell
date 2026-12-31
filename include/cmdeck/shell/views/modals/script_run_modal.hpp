#pragma once

#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/core.h"
#include "keel/function.h"
#include "keel/ref.h"
#include "keel/smart_ptr.h"

namespace guikit {
class MainWindow;
} // namespace guikit

namespace cmdeck::shell {

enum class ScriptRunTab : keel::u8 {
    Console = 0u,
    Figures = 1u,
    Workspace = 2u,
};

struct ScriptRunModalCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void(keel::StringRef vfsPath, keel::usize line1, keel::usize col1)> onOpenFileLocation{};
    keel::Function<void(keel::StringRef vfsPath, keel::usize line1, keel::usize col1)> onOpenInIde{};
    keel::Function<void(keel::StringRef title, keel::StringRef output, bool isError)> onRecordLaunch{};
    keel::Function<void()> onForceSnapshot{};
};

class ScriptRunModal {
public:
    explicit ScriptRunModal(IDeckSystemBackend& backend);
    ~ScriptRunModal() noexcept;

    ScriptRunModal(const ScriptRunModal&) = delete;
    ScriptRunModal& operator=(const ScriptRunModal&) = delete;

    [[nodiscard]] bool IsAvailable() const noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    [[nodiscard]] bool IsBusy() const noexcept;
    [[nodiscard]] bool IsFullscreen() const noexcept;
    void SetFullscreen(bool fullscreen) noexcept;
    [[nodiscard]] ScriptRunTab ActiveTab() const noexcept;
    void SetActiveTab(ScriptRunTab tab) noexcept;
    [[nodiscard]] keel::StringRef ScriptVfsPath() const noexcept;
    [[nodiscard]] keel::usize FigureCount() const noexcept;
    [[nodiscard]] keel::usize WorkspaceVarCount() const noexcept;

    bool OpenAndRun(
        guikit::MainWindow* win,
        keel::StringRef vfsPath,
        const keel::Function<void(keel::StringRef msg, bool isError)>& onStatus = {}
    );

    void Close() noexcept;

    void Render(
        guikit::Context& ui,
        guikit::MainWindow* win,
        const ScriptRunModalCallbacks& cbs
    );

private:
    struct Impl;
    IDeckSystemBackend& m_backend;
    keel::UniquePtr<Impl> m_impl;
};

} // namespace cmdeck::shell
