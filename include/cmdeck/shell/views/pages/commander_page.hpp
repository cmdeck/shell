#pragma once

#include "cmdeck/commander/commander_vfs.hpp"
#include "cmdeck/commander/commander_workbench.hpp"
#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/context.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/function.h"
#include "keel/ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

struct CommanderPageCallbacks {
    keel::Function<void(keel::StringRef msg, bool isError)> onStatus{};
    keel::Function<void()> onSaveUiConfig{};
    keel::Function<void(const DeckShortcut& sc)> onPinShortcut{};
    keel::Function<void(keel::StringRef scriptPath)> onRunScript{};
    keel::Function<void(keel::StringRef filePath, bool splitCompare)> onOpenInInspector{};
    keel::Function<void(keel::StringRef filePath, keel::usize line1, keel::usize col1)> onOpenInIde{};
    keel::Function<void(keel::StringRef title, keel::StringRef output, bool isError)> onRecordLaunch{};
    keel::Function<void()> onForceSnapshot{};
};

/// VFS adapter bridging `cmdeck::shell::IDeckSystemBackend` to standalone `cmdeck::commander::ICommanderVfs`.
class DeckBackendCommanderVfs final : public cmdeck::commander::ICommanderVfs {
public:
    explicit DeckBackendCommanderVfs(IDeckSystemBackend& backend) noexcept
        : m_backend(backend) {}
    ~DeckBackendCommanderVfs() noexcept override = default;

    void ListVolumes(keel::Array<cmdeck::commander::CommanderVolume>& out) override;
    [[nodiscard]] keel::String DefaultLeftPath() override;
    [[nodiscard]] keel::String DefaultRightPath() override;

    [[nodiscard]] bool IsRootPath(keel::StringRef path) const noexcept override;
    [[nodiscard]] keel::String NormalizePath(keel::StringRef baseDir, keel::StringRef rawInput) const override;
    [[nodiscard]] keel::String ParentPath(keel::StringRef path) const override;
    [[nodiscard]] keel::String JoinPath(keel::StringRef dir, keel::StringRef name) const override;

    [[nodiscard]] bool PathExists(keel::StringRef path, bool& outIsDir) override;
    [[nodiscard]] keel::Error ListDir(
        keel::StringRef dirPath,
        keel::Array<cmdeck::commander::CommanderDirEntry>& out
    ) override;

    [[nodiscard]] keel::Error ReadTextPreview(
        keel::StringRef path,
        keel::usize maxBytes,
        keel::String& out
    ) override;
    [[nodiscard]] keel::Error ReadEditableText(
        keel::StringRef path,
        keel::usize maxBytes,
        keel::String& out,
        bool& outIsBinary,
        bool& outTooLarge
    ) override;
    [[nodiscard]] keel::Error WriteTextFile(keel::StringRef path, keel::StringRef content) override;

    [[nodiscard]] keel::Error MakeDir(keel::StringRef dirPath) override;
    [[nodiscard]] keel::Error RemoveSingle(keel::StringRef path, bool isDir) override;
    [[nodiscard]] keel::Error RenamePath(keel::StringRef oldPath, keel::StringRef newPath) override;
    [[nodiscard]] keel::Error CopyFileChunked(
        keel::StringRef srcPath,
        keel::StringRef dstPath,
        keel::FunctionRef<bool(keel::u64 chunkBytes)> onProgress
    ) override;

    [[nodiscard]] keel::String ResolveHostInspectPath(keel::StringRef path) const override;

private:
    IDeckSystemBackend& m_backend;
};

/// `cmdeck/shell` Commander section powered by `cmdeck::commander::CommanderWorkbench` & `guikit::inspector`.
class CommanderPage {
public:
    explicit CommanderPage(IDeckSystemBackend& backend);

    void SetPanePath(IDeckSystemBackend& backend, keel::usize paneIdx, keel::StringRef path, keel::StringRef selectEntry = {});
    void ReloadPane(IDeckSystemBackend& backend, keel::usize paneIdx, keel::StringRef selectEntry = {});
    void ReloadDirtyPanes(IDeckSystemBackend& backend, bool dataMounted = true);
    void RebuildAllPaneViews(IDeckSystemBackend& backend);
    void SetQuickView(IDeckSystemBackend& backend, bool enabled);
    [[nodiscard]] keel::usize ActivePaneIndex() const noexcept { return m_workbench.ActivePaneIndex(); }
    [[nodiscard]] keel::StringRef PanePath(keel::usize paneIdx) const noexcept { return m_workbench.PanePath(paneIdx); }

    [[nodiscard]] bool OpenViewer(
        IDeckSystemBackend& backend,
        keel::StringRef vfsPath,
        const keel::Function<void(keel::StringRef msg, bool isError)>& onStatus = {}
    );
    [[nodiscard]] bool OpenEditor(
        IDeckSystemBackend& backend,
        keel::StringRef vfsPath,
        bool allowCreateNew = false,
        const keel::Function<void(keel::StringRef msg, bool isError)>& onStatus = {}
    );
    void OpenInspector(keel::StringRef vfsPath);
    void NavigateEditorTo(keel::usize line1, keel::usize col1);
    void CloseSubView() noexcept;
    [[nodiscard]] CommanderMode ActiveMode() const noexcept;
    [[nodiscard]] bool IsAnyModalOpen() const noexcept { return m_workbench.IsAnyModalOpen(); }

    [[nodiscard]] cmdeck::commander::CommanderWorkbench& Workbench() noexcept { return m_workbench; }
    [[nodiscard]] const cmdeck::commander::CommanderWorkbench& Workbench() const noexcept { return m_workbench; }

    void ApplyConfigLine(keel::StringRef line);
    void AppendConfig(keel::String& outCfg) const;

    void Render(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOpen,
        const CommanderPageCallbacks& cbs
    );

    void RenderEditorModal(
        guikit::Context& ui,
        IDeckSystemBackend& backend,
        bool externalModalOnTop,
        const CommanderPageCallbacks& cbs
    );

private:
    void PopulateHooks(
        IDeckSystemBackend& backend,
        const CommanderPageCallbacks& cbs,
        keel::Array<guikit::inspector::InspectHostAction>& outActions,
        cmdeck::commander::CommanderHostHooks& outHooks
    );

    DeckBackendCommanderVfs m_vfs;
    cmdeck::commander::CommanderWorkbench m_workbench;
    bool m_initialReloadDone = false;
    bool m_wasDataMounted = false;
};

} // namespace cmdeck::shell
