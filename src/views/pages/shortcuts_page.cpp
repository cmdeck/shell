#include "cmdeck/shell/views/pages/shortcuts_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/inspector/inspect_source.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/display/text.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/scroll_area.hpp"
#include "guikit/layout/spacer.hpp"
#include "guikit/layout/wrap.hpp"
#include "guikit/surfaces/card.hpp"
#include "keel/format.h"

namespace cmdeck::shell {
using namespace keel;

ShortcutsPage::ShortcutsPage() {
    BuildDefaultShortcuts(m_shortcuts);
}

void ShortcutsPage::LoadIfNeeded(IDeckSystemBackend& backend, bool dataMounted) {
    if (!dataMounted || m_loaded) return;
    m_loaded = true;
    String text;
    if (backend.readTextConfig(kShortcutsCfgPath, text).is_ok() && !text.empty()) {
        Array<DeckShortcut> loaded;
        ParseShortcutsConfig(text.as_ref(), loaded);
        if (!loaded.empty()) {
            m_shortcuts = keel::move(loaded);
        }
    } else {
        BuildDefaultShortcuts(m_shortcuts);
        Save(backend, dataMounted);
    }
}

void ShortcutsPage::Save(
    IDeckSystemBackend& backend,
    bool dataMounted,
    FunctionRef<void(StringRef msg, bool isError)> onStatus
) {
    if (!dataMounted) return;
    const String cfg = SerializeShortcutsConfig(m_shortcuts.as_ref());
    if (backend.writeTextConfig(kShortcutsCfgPath, cfg.as_ref()).is_err()) {
        if (onStatus) onStatus("Failed to save /data/etc/shortcuts.cfg", true);
    }
}

void ShortcutsPage::PinShortcut(
    IDeckSystemBackend& backend,
    bool dataMounted,
    const DeckShortcut& sc,
    FunctionRef<void(StringRef msg, bool isError)> onStatus
) {
    m_shortcuts.push_back(sc);
    Save(backend, dataMounted, onStatus);
    if (onStatus) {
        char buf[160]{};
        onStatus(format_buf(buf, "Pinned '{}' to Shortcuts", sc.title.as_ref()), false);
    }
}

void ShortcutsPage::RecordExternalLaunch(StringRef title, StringRef output, bool isError) {
    m_lastLaunchTitle.assign(title);
    m_lastLaunchOutput.assign(output);
    m_lastLaunchError = isError;
}

void ShortcutsPage::LaunchAt(
    usize idx,
    IDeckSystemBackend& backend,
    const ShortcutsPageCallbacks& cbs
) {
    if (idx >= m_shortcuts.size()) return;
    const auto& s = m_shortcuts[idx];
    if (s.kind == DeckShortcutKind::Folder) {
        if (cbs.onOpenFolderInCommander) cbs.onOpenFolderInCommander(s.target.as_ref());
        char buf[160]{};
        if (cbs.onStatus) cbs.onStatus(format_buf(buf, "Opened {}", s.target.as_ref()), false);
        return;
    }
    if (s.kind == DeckShortcutKind::Script && cbs.onRunScript) {
        cbs.onRunScript(s.target.as_ref());
        m_lastLaunchTitle.assign(s.title.as_ref());
        m_lastLaunchOutput = format("Running {}...", s.target.as_ref());
        m_lastLaunchError = false;
        return;
    }
    if (s.target.as_ref() == "@inspector") {
        if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Inspector);
        if (cbs.onStatus) cbs.onStatus("Opened Data & Media Inspector", false);
        return;
    }
    if (s.kind == DeckShortcutKind::App &&
        cbs.onOpenInInspector &&
        guikit::inspector::FileInspectSource::IsRichInspectableFile(s.target.as_ref())) {
        cbs.onOpenInInspector(s.target.as_ref());
        m_lastLaunchTitle.assign(s.title.as_ref());
        m_lastLaunchOutput = format("Inspected {}", s.target.as_ref());
        m_lastLaunchError = false;
        return;
    }

    String msg;
    bool ok = false;
    if (s.kind == DeckShortcutKind::App) {
        ok = backend.launchApp(s.target.as_ref(), s.args.as_ref(), s.cwd.as_ref(), msg);
    } else if (s.kind == DeckShortcutKind::Driver) {
        ok = backend.loadDriver(s.target.as_ref(), msg);
    } else {
        ok = backend.runMScript(s.target.as_ref(), msg);
    }
    m_lastLaunchTitle.assign(s.title.as_ref());
    m_lastLaunchOutput.assign(msg.as_ref());
    m_lastLaunchError = !ok;
    if (cbs.onStatus) {
        cbs.onStatus(msg.empty() ? StringRef(ok ? "Launched" : "Launch failed") : msg.as_ref(), !ok);
    }
    if (cbs.onForceSnapshot) cbs.onForceSnapshot();
}

void ShortcutsPage::Render(
    guikit::Context& ui,
    IDeckSystemBackend& backend,
    bool dataMounted,
    const ShortcutsPageCallbacks& cbs
) {
    using namespace guikit;
    {
        auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
        Heading(ui, HeadingOptions{.label = "Shortcuts", .level = HeadingLevel::H2, .width = AxisSize::Fit()});
        Tag(ui, kShortcutsCfgPath, TagOptions{.variant = UiVariant::Default});
        Spacer(ui);
        if (Button(ui, ButtonOptions{.text = "Add Shortcut", .icon = Icon::Plus(), .variant = UiVariant::Primary}).clicked) {
            DeckShortcut blank{};
            blank.kind = DeckShortcutKind::App;
            blank.target.assign("/data/apps/");
            blank.cwd.assign("/data/apps");
            m_editorModal.Open(-1, blank);
        }
        if (Button(ui, ButtonOptions{.text = "Reset Defaults", .style = ButtonStyle::Ghost}).clicked) {
            BuildDefaultShortcuts(m_shortcuts);
            Save(backend, dataMounted, cbs.onStatus);
            if (cbs.onStatus) cbs.onStatus("Shortcuts reset to defaults", false);
        }
    }

    {
        auto sc = ScrollArea(ui, ScrollAreaOptions{.gap = 10.0f, .width = SizeMode::Stretch, .height = SizeMode::Stretch});
        {
            auto grid = Wrap(ui, WrapOptions{.gap = 12.0f, .runGap = 12.0f, .width = SizeMode::Stretch, .height = SizeMode::Fit});
            i32 removeIdx = -1;
            for (usize i = 0u; i < m_shortcuts.size(); ++i) {
                const auto& s = m_shortcuts[i];
                auto card = Card(ui, CardOptions{
                    .gap = 8.0f,
                    .padding = Padding::All(14.0f),
                    .width = AxisSize::Fixed(276.0f),
                    .height = SizeMode::Fit,
                    .surface = SurfaceRole::Raised,
                });
                {
                    auto top = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                    Tag(ui, ShortcutKindToBadge(s.kind), TagOptions{.variant = ShortcutKindToVariant(s.kind)});
                    Text(ui, s.title.as_ref(), TextOptions{.role = TextRole::TitleSmall});
                }
                Text(ui, s.target.as_ref(), TextOptions{.role = TextRole::CodeSmall, .variant = UiVariant::Muted});
                {
                    auto acts = Row(ui, RowOptions{.gap = 6.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
                    const StringRef launchLabel = (s.kind == DeckShortcutKind::Folder) ? "Open" :
                                                  (s.kind == DeckShortcutKind::Driver) ? "Load" :
                                                  (s.kind == DeckShortcutKind::Script) ? "Run" : "Launch";
                    if (Button(ui, ButtonOptions{
                        .text = launchLabel,
                        .icon = (s.kind == DeckShortcutKind::Folder) ? Icon::Folder() : Icon::Play(),
                        .size = UiSize::Sm,
                        .variant = UiVariant::Primary,
                    }).clicked) {
                        LaunchAt(i, backend, cbs);
                    }
                    if (Button(ui, ButtonOptions{.text = "Edit", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                        m_editorModal.Open(as<i32>(i), s);
                    }
                    Spacer(ui);
                    if (Button(ui, ButtonOptions{.icon = Icon::Trash(), .tooltip = "Unpin shortcut", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                        removeIdx = as<i32>(i);
                    }
                }
            }
            if (removeIdx >= 0 && as<usize>(removeIdx) < m_shortcuts.size()) {
                m_shortcuts.erase(as<usize>(removeIdx));
                Save(backend, dataMounted, cbs.onStatus);
                if (cbs.onStatus) cbs.onStatus("Shortcut removed", false);
            }
        }
    }

    if (!m_lastLaunchTitle.empty()) {
        auto last = Card(ui, CardOptions{.gap = 6.0f, .padding = Padding::All(12.0f), .height = SizeMode::Fit, .surface = SurfaceRole::Sunken});
        {
            auto lhdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Tag(ui, m_lastLaunchError ? "ERROR" : "LAST", TagOptions{.variant = m_lastLaunchError ? UiVariant::Danger : UiVariant::Success});
            Text(ui, m_lastLaunchTitle.as_ref(), TextOptions{.role = TextRole::LabelMedium});
            Spacer(ui);
            if (Button(ui, ButtonOptions{.text = "Processes", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Processes);
            }
            if (Button(ui, ButtonOptions{.text = "Terminal", .size = UiSize::Sm, .style = ButtonStyle::Ghost}).clicked) {
                if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Terminal);
            }
        }
        Text(ui, m_lastLaunchOutput.as_ref(), TextOptions{.role = TextRole::CodeSmall});
    }

    m_editorModal.Render(ui, [&](i32 editIdx, const DeckShortcut& saved) {
        if (editIdx >= 0 && as<usize>(editIdx) < m_shortcuts.size()) {
            m_shortcuts[as<usize>(editIdx)] = saved;
        } else {
            m_shortcuts.push_back(saved);
        }
        Save(backend, dataMounted, cbs.onStatus);
        if (cbs.onStatus) cbs.onStatus("Shortcut saved", false);
    });
}

} // namespace cmdeck::shell
