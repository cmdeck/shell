#include "cmdeck/shell/views/modals/commander_ops_modals.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/text.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/format.h"
#include "keel/fs.h"

namespace cmdeck::shell {
using namespace keel;

void CommanderOpsModals::OpenCopy(StringRef srcName, StringRef srcPath, bool isDir, StringRef dstDefault) {
    m_copySrcName.assign(srcName);
    m_copySrcPath.assign(srcPath);
    m_copyIsDir = isDir;
    m_copyDstInput.assign(dstDefault);
    m_copyOpen = true;
}

void CommanderOpsModals::OpenRenMov(StringRef srcName, StringRef oldPath, bool isDir, StringRef dstDefault) {
    m_renameSrcName.assign(srcName);
    m_renameOldPath.assign(oldPath);
    m_renameIsDir = isDir;
    m_renameNewInput.assign(dstDefault);
    m_renameOpen = true;
}

void CommanderOpsModals::OpenMkdir() {
    m_mkdirNameInput.clear();
    m_mkdirOpen = true;
}

void CommanderOpsModals::OpenNewFile(StringRef defaultName) {
    m_newFileNameInput.assign(defaultName);
    m_newFileOpen = true;
}

void CommanderOpsModals::OpenDelete(StringRef targetName, StringRef targetPath, bool isDir) {
    m_deleteTargetName.assign(targetName);
    m_deleteTargetPath.assign(targetPath);
    m_deleteIsDir = isDir;
    m_deleteOpen = true;
}

void CommanderOpsModals::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    StringRef activePanePath,
    StringRef oppositePanePath,
    StringRef leftPanePath,
    StringRef rightPanePath,
    const CommanderOpsCallbacks& cbs
) {
    using namespace guikit;

    // F5 Copy Modal
    if (auto modal = Modal(ui, m_copyOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(440.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Copy (F5)", .level = HeadingLevel::H3});
        char lbl[220]{};
        Text(ui, format_buf(lbl, "Copy '{}' to:", m_copySrcName.as_ref()), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        const auto inp = InputField(ui, m_copyDstInput, InputFieldOptions{.placeholder = "/data/..."});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Copy", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !TrimWs(m_copyDstInput.as_ref()).empty()) {
            const String dst = NormalizeVfsInput(oppositePanePath, m_copyDstInput.as_ref());
            const Error ce = CopyVfsRecursive(backend, m_copySrcPath.as_ref(), dst.as_ref());
            if (ce.is_ok()) {
                if (cbs.onReloadPanes) cbs.onReloadPanes({}, {});
                char msg[160]{};
                if (cbs.onStatus) cbs.onStatus(format_buf(msg, "Copied to {}", dst.as_ref()), false);
            } else {
                if (cbs.onStatus) cbs.onStatus("Copy failed (check target path / RW mount)", true);
            }
            modal.Close();
        }
    }

    // F6 Rename / Move Modal
    if (auto modal = Modal(ui, m_renameOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(440.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Rename / Move (F6)", .level = HeadingLevel::H3});
        char lbl[220]{};
        Text(ui, format_buf(lbl, "Rename or move '{}' to:", m_renameSrcName.as_ref()), TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        const auto inp = InputField(ui, m_renameNewInput, InputFieldOptions{.placeholder = "New name or destination path"});
        {
            auto presets = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            if (Button(ui, ButtonOptions{.text = "Same Folder (Rename)", .size = UiSize::Xs, .style = ButtonStyle::Soft}).clicked) {
                m_renameNewInput.assign(m_renameSrcName.as_ref());
            }
            if (Button(ui, ButtonOptions{.text = "Opposite Pane (Move)", .size = UiSize::Xs, .style = ButtonStyle::Soft}).clicked) {
                m_renameNewInput = JoinVfsPath(oppositePanePath, m_renameSrcName.as_ref());
            }
        }
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Apply", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !TrimWs(m_renameNewInput.as_ref()).empty()) {
            const String baseDir = ParentVfsPath(m_renameOldPath.as_ref());
            const String newPath = NormalizeVfsInput(baseDir.as_ref(), m_renameNewInput.as_ref());
            const Error e = MoveOrRenameVfs(backend, m_renameOldPath.as_ref(), newPath.as_ref(), m_renameIsDir);
            if (e.is_ok()) {
                const String newName = String::from(path_basename(newPath.as_ref()));
                const String newDir = ParentVfsPath(newPath.as_ref());
                if (cbs.onReloadPanes) {
                    cbs.onReloadPanes(
                        (leftPanePath == newDir.as_ref()) ? newName.as_ref() : StringRef{},
                        (rightPanePath == newDir.as_ref()) ? newName.as_ref() : StringRef{}
                    );
                }
                char msg[160]{};
                if (cbs.onStatus) cbs.onStatus(format_buf(msg, "Moved/renamed to {}", newPath.as_ref()), false);
            } else {
                if (cbs.onStatus) cbs.onStatus("Rename / Move failed", true);
            }
            modal.Close();
        }
    }

    // F7 Mkdir Modal
    if (auto modal = Modal(ui, m_mkdirOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(390.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Create Directory (F7)", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_mkdirNameInput, InputFieldOptions{.placeholder = "Folder name"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Create", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !TrimWs(m_mkdirNameInput.as_ref()).empty()) {
            const String full = NormalizeVfsInput(activePanePath, m_mkdirNameInput.as_ref());
            const Error e = backend.makeDir(full.as_ref());
            if (e.is_ok()) {
                const String createdName = String::from(path_basename(full.as_ref()));
                const String createdDir = ParentVfsPath(full.as_ref());
                if (cbs.onReloadPanes) {
                    cbs.onReloadPanes(
                        (leftPanePath == createdDir.as_ref()) ? createdName.as_ref() : StringRef{},
                        (rightPanePath == createdDir.as_ref()) ? createdName.as_ref() : StringRef{}
                    );
                }
                if (cbs.onStatus) cbs.onStatus("Directory created", false);
            } else {
                if (cbs.onStatus) cbs.onStatus("mkdir failed", true);
            }
            modal.Close();
        }
    }

    // Shift+F4 New File Modal
    if (auto modal = Modal(ui, m_newFileOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(400.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Create & Edit File (Shift+F4)", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_newFileNameInput, InputFieldOptions{.placeholder = "File name (e.g. script.m)"});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if ((Button(ui, ButtonOptions{.text = "Edit", .variant = UiVariant::Primary}).clicked || inp.submitted) &&
            !TrimWs(m_newFileNameInput.as_ref()).empty()) {
            const String full = NormalizeVfsInput(activePanePath, m_newFileNameInput.as_ref());
            modal.Close();
            if (cbs.onCreateAndEditFile) cbs.onCreateAndEditFile(full.as_ref());
        }
    }

    // F8 Delete Modal
    if (auto modal = Modal(ui, m_deleteOpen)) {
        auto card = Card(ui, CardOptions{.gap = 10.0f, .padding = Padding::All(18.0f), .width = AxisSize::Fixed(410.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Popup});
        Heading(ui, HeadingOptions{.label = "Confirm Delete (F8)", .level = HeadingLevel::H3});
        Text(ui, m_deleteTargetPath.as_ref(), TextOptions{.role = TextRole::CodeSmall});
        if (m_deleteIsDir) {
            Text(ui, "Directory and all its contents will be deleted.",
                 TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Warning});
        }
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) modal.Close();
        if (Button(ui, ButtonOptions{.text = "Delete", .variant = UiVariant::Danger}).clicked) {
            const Error e = RemoveVfsRecursive(backend, m_deleteTargetPath.as_ref(), m_deleteIsDir);
            if (e.is_ok()) {
                if (cbs.onReloadPanes) cbs.onReloadPanes({}, {});
                if (cbs.onStatus) cbs.onStatus("Deleted entry", false);
            } else {
                if (cbs.onStatus) cbs.onStatus("Delete failed", true);
            }
            modal.Close();
        }
    }
}

} // namespace cmdeck::shell
