#include "cmdeck/shell/views/modals/file_editor_modal.hpp"

#include "cmdeck/abi/extensions.h"
#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/separator.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/display/text.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/guikit.hpp"
#include "guikit/layout/column.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/card.hpp"
#include "guikit/surfaces/header_bar.hpp"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"

namespace cmdeck::shell {
using namespace keel;

bool FileEditorModal::OpenViewer(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    String preview;
    const Error e = backend.readTextPreview(vfsPath, kMaxViewerPreviewBytes, preview);
    if (e.is_err()) {
        char buf[160]{};
        if (onStatus) onStatus(format_buf(buf, "Cannot view {}", vfsPath), true);
        return false;
    }
    m_isBinary = preview.as_ref().starts_with("[Binary preview:");
    m_path.assign(vfsPath);
    m_text = keel::move(preview);
    m_isEditor = false;
    m_dirty = false;
    m_discardModalOpen = false;
    m_open = true;
    m_viewerCtrl.ScrollToTop();
    return true;
}

bool FileEditorModal::OpenEditor(
    IDeckSystemBackend& backend,
    StringRef vfsPath,
    bool allowCreateNew,
    const Function<void(StringRef msg, bool isError)>& onStatus
) {
    String content;
    bool isBinary = false;
    const Error e = backend.readEditableText(vfsPath, kMaxEditableFileBytes, content, isBinary);
    if (e.is_err()) {
        if (allowCreateNew) {
            content.clear();
            if (is_m_script_path(vfsPath)) {
                content.assign("% cmdeck M script\ndisp(uname);\n");
            }
        } else {
            char buf[160]{};
            if (onStatus) onStatus(format_buf(buf, "Cannot edit {} (error {})", vfsPath, as<i32>(e.code)), true);
            return false;
        }
    } else if (isBinary) {
        const bool ok = OpenViewer(backend, vfsPath, onStatus);
        if (ok && onStatus) {
            onStatus("Binary file opened in read-only Viewer (F3)", false);
        }
        return ok;
    }

    m_path.assign(vfsPath);
    m_text = keel::move(content);
    m_isBinary = false;
    m_isEditor = true;
    m_dirty = allowCreateNew && e.is_err();
    m_discardModalOpen = false;
    m_open = true;
    m_editorCtrl.NavigateTo(1u, 1u);
    m_editorCtrl.ScrollToTop();
    m_editorCtrl.RequestFocus();
    return true;
}

void FileEditorModal::NavigateTo(usize line1, usize col1) {
    if (m_isEditor) {
        m_editorCtrl.NavigateTo(line1, col1);
        m_editorCtrl.RequestFocus();
    } else {
        m_viewerCtrl.NavigateTo(line1, col1);
    }
}

void FileEditorModal::Close() noexcept {
    m_open = false;
    m_fullscreen = false;
    m_dirty = false;
    m_discardModalOpen = false;
}

bool FileEditorModal::Save(IDeckSystemBackend& backend, const FileEditorModalCallbacks& cbs) {
    if (m_path.empty()) return false;
    const Error e = backend.writeTextConfig(m_path.as_ref(), m_text.as_ref());
    if (e.is_err()) {
        char buf[160]{};
        if (cbs.onStatus) cbs.onStatus(format_buf(buf, "Save failed for {}", m_path.as_ref()), true);
        return false;
    }
    m_dirty = false;
    const String savedName = String::from(path_basename(m_path.as_ref()));
    const String savedDir = ParentVfsPath(m_path.as_ref());
    if (cbs.onFileSaved) {
        cbs.onFileSaved(savedDir.as_ref(), savedName.as_ref());
    }
    char buf[160]{};
    if (cbs.onStatus) cbs.onStatus(format_buf(buf, "Saved {}", m_path.as_ref()), false);
    return true;
}

void FileEditorModal::RequestClose() noexcept {
    if (m_isEditor && m_dirty) {
        m_discardModalOpen = true;
    } else {
        Close();
    }
}

void FileEditorModal::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool externalModalOnTop,
    const FileEditorModalCallbacks& cbs
) {
    using namespace guikit;
    if (!m_open) return;

    const bool searchOpen = m_isEditor ? m_editorCtrl.IsSearchOpen() : m_viewerCtrl.IsSearchOpen();
    const bool hasPopup = ui.GetOpenPopupId().IsValid() || ui.HasOpenTransientOverlay();
    const Vec2 vp = ui.GetLogicalViewport();
    const f32 maxW = max(280.0f, vp.x - 32.0f);
    const f32 maxH = max(220.0f, vp.y - 32.0f);
    const f32 frameW = m_fullscreen ? vp.x : clamp(vp.x * 0.82f, min(560.0f, maxW), maxW);
    const f32 frameH = m_fullscreen ? vp.y : clamp(vp.y * 0.82f, min(400.0f, maxH), maxH);
    const Border frameBorder = m_fullscreen ? Border{.width = 0.0f, .radius = 0.0f} : Border{.width = 1.0f};

    bool modalOpenFlag = m_open;
    ModalOptions mopts{};
    mopts.backdropOpacity = 0.55f;
    mopts.closeOnBackdrop = !m_dirty && !m_discardModalOpen;
    mopts.closeOnEscape = false;
    mopts.role = ModalRole::Window;

    bool switchToEditor = false;
    bool triggerRun = false;
    bool triggerOpenInIde = false;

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

        const bool isM = is_m_script_path(m_path.as_ref());
        const auto mods = ui.GetKeyModifiers();

        if (!externalModalOnTop && !m_discardModalOpen && !hasPopup) {
            if (m_isEditor) {
                if ((!mods.Any() && ui.ConsumeKey(Key::F2)) ||
                    (mods.IsPrimary() && !mods.shift && !mods.alt && ui.ConsumeKey(Key::S))) {
                    keel::discard(Save(backend, cbs));
                } else if (isM && !mods.Any() && ui.ConsumeKey(Key::F9)) {
                    if (!m_dirty || Save(backend, cbs)) {
                        triggerRun = true;
                    }
                } else if (!searchOpen && !mods.Any() &&
                           (ui.ConsumeKey(Key::Escape) || ui.ConsumeKey(Key::F10))) {
                    RequestClose();
                }
            } else {
                if (!mods.Any() && ui.ConsumeKey(Key::F2)) {
                    m_viewerWordWrap = !m_viewerWordWrap;
                } else if (!m_isBinary && !mods.Any() && ui.ConsumeKey(Key::F4)) {
                    switchToEditor = true;
                } else if (!searchOpen && !mods.Any() &&
                           (ui.ConsumeKey(Key::Escape) || ui.ConsumeKey(Key::F3) || ui.ConsumeKey(Key::F10))) {
                    Close();
                }
            }
        }

        // Top Window HeaderBar (matching NumKit IDE ModalSurfaceFrame)
        if (auto hb = HeaderBar(ui, HeaderBarOptions{
            .title = m_path.as_ref(),
            .icon = m_isEditor ? Icon::Edit() : Icon::Eye(),
            .showWindowTitle = false,
            .centerTitle = false,
            .showWindowControls = false,
            .bindToWindow = false,
            .allowDrag = false,
            .allowDoubleClickMaximize = true,
            .size = UiSize::Sm,
        })) {
            if (m_isEditor) {
                Tag(ui, m_dirty ? "MODIFIED" : "EDIT", TagOptions{
                    .size = UiSize::Sm,
                    .variant = m_dirty ? UiVariant::Warning : UiVariant::Success,
                });
            } else {
                Tag(ui, m_isBinary ? "HEX VIEW" : "VIEW", TagOptions{
                    .size = UiSize::Sm,
                    .variant = UiVariant::Info,
                });
            }

            hb.Spacer();

            if (m_isEditor) {
                if (isM && cbs.onRunScript) {
                    if (Button(ui, ButtonOptions{
                        .text = "Run",
                        .badge = "F9",
                        .icon = Icon::Play(),
                        .tooltip = "Save & Run Script (F9)",
                        .size = UiSize::Sm,
                        .style = ButtonStyle::Soft,
                        .variant = UiVariant::Info,
                    }).clicked) {
                        if (!m_dirty || Save(backend, cbs)) {
                            triggerRun = true;
                        }
                    }
                }
                if (cbs.onOpenInIde && !m_isBinary) {
                    if (Button(ui, ButtonOptions{
                        .text = "Open in IDE",
                        .icon = Icon::ExternalLink(),
                        .tooltip = "Open file in NumKit IDE",
                        .size = UiSize::Sm,
                        .style = ButtonStyle::Ghost,
                    }).clicked) {
                        if (!m_dirty || Save(backend, cbs)) {
                            triggerOpenInIde = true;
                        }
                    }
                }
                if (Button(ui, ButtonOptions{
                    .text = "Save",
                    .badge = "F2",
                    .icon = Icon::Save(),
                    .tooltip = "Save File (F2 / Ctrl+S)",
                    .size = UiSize::Sm,
                    .variant = m_dirty ? UiVariant::Primary : UiVariant::Default,
                }).clicked) {
                    keel::discard(Save(backend, cbs));
                }
            } else {
                if (!m_isBinary) {
                    if (Button(ui, ButtonOptions{
                        .text = "Edit",
                        .badge = "F4",
                        .icon = Icon::Edit(),
                        .size = UiSize::Sm,
                        .style = ButtonStyle::Soft,
                    }).clicked) {
                        switchToEditor = true;
                    }
                    if (cbs.onOpenInIde) {
                        if (Button(ui, ButtonOptions{
                            .text = "Open in IDE",
                            .icon = Icon::ExternalLink(),
                            .size = UiSize::Sm,
                            .style = ButtonStyle::Ghost,
                        }).clicked) {
                            triggerOpenInIde = true;
                        }
                    }
                }
                if (Button(ui, ButtonOptions{
                    .text = "Wrap",
                    .badge = "F2",
                    .active = m_viewerWordWrap,
                    .size = UiSize::Sm,
                    .style = ButtonStyle::Soft,
                }).clicked) {
                    m_viewerWordWrap = !m_viewerWordWrap;
                }
            }

            if (hb.CaptionButton({
                .kind = WindowControlKind::Maximize,
                .tooltip = m_fullscreen ? "Restore modal size" : "Expand to full window",
                .maximized = m_fullscreen,
            })) {
                m_fullscreen = !m_fullscreen;
            }
            if (hb.CaptionButton({
                .kind = WindowControlKind::Close,
                .tooltip = "Close (Esc)",
            })) {
                RequestClose();
            }
            if (hb.ConsumeCaptionDoubleClick()) {
                m_fullscreen = !m_fullscreen;
            }
        }

        if (m_isEditor) {
            CodeEditorOptions eopts{};
            eopts.showLineNumbers = true;
            eopts.showStatusBar = true;
            eopts.showIndentGuides = true;
            eopts.syntax = SyntaxForVfsPath(m_path.as_ref());
            eopts.controller = m_editorCtrl;
            eopts.width = SizeMode::Stretch;
            eopts.height = SizeMode::Stretch;
            eopts.border = Border{.width = 0.0f, .radius = 0.0f};
            const auto eres = CodeEditor(ui, m_text, eopts);
            if (eres.changed) {
                m_dirty = true;
            }

            Separator(ui);
            {
                auto kb = Row(ui, RowOptions{
                    .gap = 6.0f,
                    .padding = Padding::Symmetric(6.0f, 5.0f),
                    .align = Alignment::Center,
                    .width = SizeMode::Stretch,
                    .height = AxisSize::Fit(),
                });
                if (Button(ui, ButtonOptions{.text = "Save", .badge = "F2", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = m_dirty ? UiVariant::Primary : UiVariant::Default}).clicked) {
                    keel::discard(Save(backend, cbs));
                }
                if (Button(ui, ButtonOptions{.text = "Find", .badge = "^F", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    m_editorCtrl.OpenFind();
                }
                if (Button(ui, ButtonOptions{.text = "Replace", .badge = "^H", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    m_editorCtrl.OpenReplace();
                }
                if (Button(ui, ButtonOptions{.text = "Go to Line", .badge = "^G", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    m_editorCtrl.OpenGoToLine();
                }
                if (isM && cbs.onRunScript) {
                    if (Button(ui, ButtonOptions{.text = "Run", .badge = "F9", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft, .variant = UiVariant::Info}).clicked) {
                        if (!m_dirty || Save(backend, cbs)) {
                            triggerRun = true;
                        }
                    }
                }
                if (Button(ui, ButtonOptions{.text = "Close", .badge = "Esc", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    RequestClose();
                }
            }
        } else {
            TextAreaOptions vopts{};
            vopts.readOnly = true;
            vopts.showLineNumbers = !m_isBinary;
            vopts.wordWrap = m_viewerWordWrap;
            vopts.showStatusBar = true;
            vopts.controller = m_viewerCtrl;
            if (!m_isBinary) {
                vopts.syntax = SyntaxForVfsPath(m_path.as_ref());
            }
            vopts.width = SizeMode::Stretch;
            vopts.height = SizeMode::Stretch;
            vopts.border = Border{.width = 0.0f, .radius = 0.0f};
            TextArea(ui, StringRef(m_text.as_ref()), vopts);

            Separator(ui);
            {
                auto kb = Row(ui, RowOptions{
                    .gap = 6.0f,
                    .padding = Padding::Symmetric(6.0f, 5.0f),
                    .align = Alignment::Center,
                    .width = SizeMode::Stretch,
                    .height = AxisSize::Fit(),
                });
                if (Button(ui, ButtonOptions{.text = "Wrap", .badge = "F2", .active = m_viewerWordWrap, .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    m_viewerWordWrap = !m_viewerWordWrap;
                }
                if (Button(ui, ButtonOptions{.text = "Find", .badge = "^F", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    m_viewerCtrl.OpenFind();
                }
                if (Button(ui, ButtonOptions{.text = "Edit", .badge = "F4", .focusable = false, .disabled = m_isBinary, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    switchToEditor = true;
                }
                if (Button(ui, ButtonOptions{.text = "Close", .badge = "Esc", .focusable = false, .size = UiSize::Sm, .width = SizeMode::Stretch, .style = ButtonStyle::Soft}).clicked) {
                    Close();
                }
            }
        }
    }

    if (!modalOpenFlag && m_open) {
        Close();
    }

    if (switchToEditor) {
        const FixedString<192> p = m_path;
        keel::discard(OpenEditor(backend, p.as_ref(), false, cbs.onStatus));
    }
    if (triggerOpenInIde && cbs.onOpenInIde) {
        const FixedString<192> p = m_path;
        Close();
        cbs.onOpenInIde(p.as_ref(), 1u, 1u);
        return;
    }
    if (triggerRun && cbs.onRunScript) {
        cbs.onRunScript(m_path.as_ref());
    }

    // Unsaved Editor Changes Confirmation Sub-Modal
    if (auto dmodal = Modal(ui, m_discardModalOpen)) {
        auto card = Card(ui, CardOptions{
            .gap = 10.0f,
            .padding = Padding::All(18.0f),
            .width = AxisSize::Fixed(420.0f),
            .height = SizeMode::Fit,
            .surface = SurfaceRole::Popup,
        });
        Heading(ui, HeadingOptions{.label = "Unsaved Changes", .level = HeadingLevel::H3});
        Text(ui, m_path.as_ref(), TextOptions{.role = TextRole::CodeSmall});
        Text(ui, "Save changes before closing the editor?",
             TextOptions{.role = TextRole::BodySmall, .variant = UiVariant::Muted});
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) {
            dmodal.Close();
        }
        if (Button(ui, ButtonOptions{.text = "Discard", .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
            dmodal.Close();
            Close();
        }
        if (Button(ui, ButtonOptions{.text = "Save", .variant = UiVariant::Primary}).clicked) {
            if (Save(backend, cbs)) {
                dmodal.Close();
                Close();
            }
        }
    }
}

} // namespace cmdeck::shell
