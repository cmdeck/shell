#include "cmdeck/shell/views/pages/terminal_page.hpp"

#include "cmdeck/shell/shell_utils.hpp"
#include "guikit/actions/button.hpp"
#include "guikit/actions/tab_bar.hpp"
#include "guikit/display/heading.hpp"
#include "guikit/display/tag.hpp"
#include "guikit/fields/address_bar.hpp"
#include "guikit/fields/input_field.hpp"
#include "guikit/fields/text_area.hpp"
#include "guikit/graphics/icon.hpp"
#include "guikit/layout/row.hpp"
#include "guikit/layout/spacer.hpp"
#include "guikit/overlays/context_menu.hpp"
#include "guikit/overlays/modal.hpp"
#include "guikit/surfaces/card.hpp"
#include "guikit/surfaces/status_bar.hpp"
#include "guikit/surfaces/toolbar.hpp"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/number.h"

namespace cmdeck::shell {
using namespace keel;

namespace {

inline constexpr StringRef kDefaultTerminalBookmarks[] = {
    "/",
    "/data",
    "/data/scripts",
    "/data/apps",
    "/data/drivers",
    "/data/numkit/packages",
    "/boot",
};

void SortDirEntriesByName(Array<DeckDirEntry>& items) noexcept {
    for (usize i = 1u; i < items.size(); ++i) {
        DeckDirEntry key = keel::move(items[i]);
        usize j = i;
        while (j > 0u) {
            const DeckDirEntry& prev = items[j - 1u];
            bool before = false;
            if (key.is_dir != prev.is_dir) {
                before = key.is_dir;
            } else {
                before = (CompareAsciiIcase(key.name.as_ref(), prev.name.as_ref()) < 0);
            }
            if (!before) break;
            items[j] = keel::move(items[j - 1u]);
            --j;
        }
        items[j] = keel::move(key);
    }
}

} // namespace

TerminalPage::TerminalPage(IDeckSystemBackend& backend)
    : m_backend(backend) {
    keel::discard(CreateSession("/data"));
    EnsureDefaultLayout();
}

void TerminalPage::LoadHistoryIfNeeded(bool dataMounted) {
    m_dataMountedCached = dataMounted;
    if (!dataMounted || m_replHistoryLoaded) return;
    m_replHistoryLoaded = true;
    String histText;
    if (m_backend.readTextConfig(kMHistoryCfgPath, histText).is_ok() && !histText.empty()) {
        m_replHistory.clear();
        StringRef hRest = histText.as_ref();
        while (!hRest.empty()) {
            const usize nl = hRest.find('\n');
            StringRef rawLine = (nl == kInvalidIndex) ? hRest : hRest.substr(0u, nl);
            hRest = (nl == kInvalidIndex) ? StringRef{} : hRest.substr(nl + 1u);
            if (!rawLine.empty() && rawLine.back() == '\r') {
                rawLine.remove_suffix(1u);
            }
            if (TrimWs(rawLine).empty()) continue;
            String decoded = DecodeHistoryLine(rawLine);
            if (TrimWs(decoded.as_ref()).empty()) continue;
            if (!m_replHistory.empty() && m_replHistory.back().as_ref() == decoded.as_ref()) {
                continue;
            }
            m_replHistory.push_back(keel::move(decoded));
        }
        if (m_replHistory.size() > kMaxPersistedReplHistory) {
            const usize drop = m_replHistory.size() - kMaxPersistedReplHistory;
            for (usize i = 0u; i < kMaxPersistedReplHistory; ++i) {
                m_replHistory[i] = keel::move(m_replHistory[i + drop]);
            }
            while (m_replHistory.size() > kMaxPersistedReplHistory) {
                m_replHistory.pop_back();
            }
        }
        for (usize s = 0u; s < m_termSessions.size(); ++s) {
            m_termSessions[s]->consoleBuf.ClearHistory();
            for (usize h = 0u; h < m_replHistory.size(); ++h) {
                m_termSessions[s]->consoleBuf.PushHistory(m_replHistory[h].as_ref());
            }
        }
    }
}

void TerminalPage::SaveReplHistory(bool dataMounted) {
    if (!dataMounted) return;
    String out;
    for (usize i = 0u; i < m_replHistory.size(); ++i) {
        EncodeHistoryLine(out, m_replHistory[i].as_ref());
        out.push_back('\n');
    }
    keel::discard(m_backend.writeTextConfig(kMHistoryCfgPath, out.as_ref()));
}

void TerminalPage::PushReplHistory(StringRef cmd, bool dataMounted) {
    const StringRef trimmed = TrimWs(cmd);
    if (trimmed.empty()) return;
    if (m_replHistory.empty() || m_replHistory.back().as_ref() != trimmed) {
        if (m_replHistory.size() >= kMaxPersistedReplHistory) {
            const usize drop = (m_replHistory.size() - kMaxPersistedReplHistory) + 1u;
            for (usize i = 0u; i + drop < m_replHistory.size(); ++i) {
                m_replHistory[i] = keel::move(m_replHistory[i + drop]);
            }
            while (m_replHistory.size() >= kMaxPersistedReplHistory) {
                m_replHistory.pop_back();
            }
        }
        m_replHistory.push_back(String::from(trimmed));
    }
    for (usize s = 0u; s < m_termSessions.size(); ++s) {
        m_termSessions[s]->consoleBuf.PushHistory(trimmed);
    }
    if (m_uiConfigLoaded) {
        SaveReplHistory(dataMounted);
    }
}

void TerminalPage::ClearReplHistory(bool dataMounted) {
    m_replHistory.clear();
    for (usize s = 0u; s < m_termSessions.size(); ++s) {
        m_termSessions[s]->consoleBuf.ClearHistory();
    }
    if (m_uiConfigLoaded) {
        SaveReplHistory(dataMounted);
    }
}

void TerminalPage::ApplyConfigLine(StringRef line, Array<SavedTermSessionSpec>& outSavedSessions) {
    if (line.starts_with("ws_")) {
        const StringRef kv = line.substr(3u);
        if (kv.starts_with("val=")) m_wsShowValue = (TrimWs(kv.substr(4u)) != "0");
        else if (kv.starts_with("type=")) m_wsShowType = (TrimWs(kv.substr(5u)) != "0");
        else if (kv.starts_with("size=")) m_wsShowSize = (TrimWs(kv.substr(5u)) == "1");
        else if (kv.starts_with("bytes=")) m_wsShowBytes = (TrimWs(kv.substr(6u)) == "1");
        else if (kv.starts_with("sort=")) m_wsSortKey = ParseWorkspaceSortKeyCfg(TrimWs(kv.substr(5u)));
        else if (kv.starts_with("asc=")) m_wsSortAsc = (TrimWs(kv.substr(4u)) != "0");
        ClampHiddenWorkspaceSortKey(m_wsShowType, m_wsShowSize, m_wsShowBytes, m_wsSortKey);
    } else if (line.starts_with("term_sess=")) {
        StringRef spec = line.substr(10u);
        const StringRef ordTok = TrimWs(PopPipeToken(spec));
        const StringRef wrapTok = TrimWs(PopPipeToken(spec));
        const StringRef filtTok = TrimWs(PopPipeToken(spec));
        const StringRef cwdTok = TrimWs(PopPipeToken(spec));
        const StringRef titleTok = TrimWs(spec);
        auto ordRes = parse_u64(ordTok, 10);
        if (ordRes.is_ok() && ordRes.value() >= 1u && ordRes.value() <= 999u) {
            const u32 ord = as<u32>(ordRes.value());
            bool dup = false;
            for (usize k = 0u; k < outSavedSessions.size(); ++k) {
                if (outSavedSessions[k].ordinal == ord) { dup = true; break; }
            }
            if (!dup && outSavedSessions.size() < 32u) {
                SavedTermSessionSpec ss{};
                ss.ordinal = ord;
                ss.wordWrap = (wrapTok != "0");
                if (auto fr = parse_u64(filtTok, 10); fr.is_ok() && fr.value() <= 2u) {
                    ss.filterMode = as<u8>(fr.value());
                }
                ss.cwd = NormalizeVfsInput("/data", cwdTok.empty() ? StringRef("/data") : cwdTok);
                ss.customTitle = SanitizeSessionCustomTitle(titleTok);
                outSavedSessions.push_back(keel::move(ss));
            }
        }
    } else if (line.starts_with("term_active=")) {
        if (auto ar = parse_u64(TrimWs(line.substr(12u)), 10); ar.is_ok() && ar.value() >= 1u) {
            m_loadedActiveTermOrdinal = as<u32>(ar.value());
        }
    } else if (line.starts_with("term_dock=")) {
        m_loadedTermDockLayout = String::from(TrimWs(line.substr(10u)));
    }
}

void TerminalPage::FinalizeLoadedConfig(ArrayRef<SavedTermSessionSpec> savedSessions, bool uiConfigLoaded) {
    m_uiConfigLoaded = uiConfigLoaded;
    if (!savedSessions.empty()) {
        if (!m_termSessions.empty() && m_termSessions[0]->backendId == 1u) {
            for (usize i = 1u; i < m_termSessions.size(); ++i) {
                m_backend.closeMSession(m_termSessions[i]->backendId);
            }
            m_primaryBackendSessionUsed = false;
        } else {
            for (usize i = 0u; i < m_termSessions.size(); ++i) {
                m_backend.closeMSession(m_termSessions[i]->backendId);
            }
        }
        m_termSessions.clear();
        m_terminalDockSeeded = false;
        for (usize i = 0u; i < savedSessions.size(); ++i) {
            const auto& ss = savedSessions[i];
            keel::discard(CreateSessionInternal(
                ss.cwd.as_ref(), ss.ordinal, ss.wordWrap, ss.filterMode, ss.customTitle.as_ref(), false));
        }
    }
    if (!m_loadedTermDockLayout.empty() || !savedSessions.empty()) {
        m_terminalDockSeeded = false;
        EnsureDefaultLayout([this]() {
            if (m_saveUiCfgHook) m_saveUiCfgHook();
        });
    }
    m_wsDirty = true;
    RebuildWorkspaceVarsView();
}

void TerminalPage::AppendConfig(String& outCfg) {
    char buf[160]{};
    outCfg.append(format_buf(
        buf,
        "ws_val={}\nws_type={}\nws_size={}\nws_bytes={}\nws_sort={}\nws_asc={}\n",
        m_wsShowValue ? 1 : 0,
        m_wsShowType ? 1 : 0,
        m_wsShowSize ? 1 : 0,
        m_wsShowBytes ? 1 : 0,
        WorkspaceSortKeyToCfg(m_wsSortKey),
        m_wsSortAsc ? 1 : 0
    ));
    for (usize i = 0u; i < m_termSessions.size(); ++i) {
        const auto& ts = *m_termSessions[i];
        outCfg.append(format_buf(
            buf,
            "term_sess={}|{}|{}|",
            ts.ordinal,
            ts.wordWrap ? 1 : 0,
            as<u32>(ts.filterMode)
        ));
        AppendSanitizedPipeText(outCfg, ts.cwd.as_ref());
        if (!ts.customTitle.empty()) {
            outCfg.push_back('|');
            AppendSanitizedPipeText(outCfg, ts.customTitle.as_ref());
        }
        outCfg.push_back('\n');
    }
    if (!m_termSessions.empty()) {
        const usize actIdx = ActiveSessionIndex();
        m_lastSavedActiveTermOrdinal = m_termSessions[actIdx]->ordinal;
        outCfg.append(format_buf(buf, "term_active={}\n", m_lastSavedActiveTermOrdinal));
    }
    if (!m_terminalDock.IsEmpty()) {
        const String dockStr = m_terminalDock.SaveLayout();
        if (!dockStr.empty()) {
            outCfg.append("term_dock=");
            outCfg.append(dockStr.as_ref());
            outCfg.push_back('\n');
            m_lastSavedTermDockRev = m_terminalDock.PersistentRevision();
        }
    }
}

void TerminalPage::EnsureDefaultLayout(const Function<void()>& onSaveCfg) {
    if (m_termSessions.empty()) {
        keel::discard(CreateSessionInternal("/data", 0u, true, 0u, {}, false));
    }
    if (m_terminalDockSeeded && !m_terminalDock.IsEmpty()) {
        return;
    }
    m_terminalDockSeeded = true;

    const StringRef firstId = m_termSessions[0]->panelId.as_ref();
    auto isKnownLivePanel = [this](StringRef pid) noexcept -> bool {
        if (pid == "term_workspace") return true;
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->panelId.as_ref() == pid) return true;
        }
        return false;
    };

    bool loadedOk = false;
    bool prunedStaleOnLoad = false;
    if (!m_loadedTermDockLayout.empty()) {
        m_terminalDock.Clear();
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            m_terminalDock.SetPanelGroup(m_termSessions[i]->panelId.as_ref(), "term_sessions");
        }
        m_terminalDock.SetPanelDefaultDock("term_workspace", guikit::DockSide::Left, {}, 0.23f, "term_sessions");

        if (m_terminalDock.LoadLayout(m_loadedTermDockLayout.as_ref()) &&
            m_terminalDock.HasDockedPanel("term_workspace")) {
            Array<FixedString<64>> staleIds;
            const auto nodes = m_terminalDock.Nodes();
            for (usize ni = 0u; ni < nodes.size(); ++ni) {
                if (nodes[ni].kind != guikit::DockNodeKind::Tabs || nodes[ni].placeholder) continue;
                for (usize pi = 0u; pi < nodes[ni].panelIds.size(); ++pi) {
                    const StringRef pid = nodes[ni].panelIds[pi].as_ref();
                    if (pid.starts_with("term_sess_")) {
                        m_terminalDock.SetPanelGroup(pid, "term_sessions");
                    }
                    if (!isKnownLivePanel(pid)) {
                        staleIds.push_back(nodes[ni].panelIds[pi]);
                    }
                }
            }
            const auto floats = m_terminalDock.FloatingCards();
            for (usize fi = 0u; fi < floats.size(); ++fi) {
                const StringRef pid = floats[fi].panelId.as_ref();
                if (!isKnownLivePanel(pid)) {
                    staleIds.push_back(floats[fi].panelId);
                }
            }

            for (usize i = 0u; i < m_termSessions.size(); ++i) {
                const StringRef pid = m_termSessions[i]->panelId.as_ref();
                m_terminalDock.SetPanelGroup(pid, "term_sessions");
                if (!m_terminalDock.HasPanel(pid)) {
                    keel::discard(m_terminalDock.DockPanelInGroup(
                        pid, "term_sessions", guikit::DockSide::Center, firstId));
                }
            }
            for (usize i = 0u; i < staleIds.size(); ++i) {
                if (m_terminalDock.RemovePanel(staleIds[i].as_ref())) {
                    prunedStaleOnLoad = true;
                }
            }

            bool anySessionDocked = false;
            for (usize i = 0u; i < m_termSessions.size(); ++i) {
                if (m_terminalDock.HasDockedPanel(m_termSessions[i]->panelId.as_ref())) {
                    anySessionDocked = true;
                    break;
                }
            }
            if (anySessionDocked &&
                m_terminalDock.HasDockedPanel("term_workspace")) {
                loadedOk = true;
            }
        }
    }

    if (!loadedOk) {
        m_terminalDock.Clear();
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            m_terminalDock.SetPanelGroup(m_termSessions[i]->panelId.as_ref(), "term_sessions");
        }
        m_terminalDock.SetPanelDefaultDock("term_workspace", guikit::DockSide::Left, {}, 0.23f, "term_sessions");
        keel::discard(m_terminalDock.DockPanel(firstId, guikit::DockSide::Center));
        for (usize i = 1u; i < m_termSessions.size(); ++i) {
            keel::discard(m_terminalDock.DockPanelInGroup(
                m_termSessions[i]->panelId.as_ref(), "term_sessions", guikit::DockSide::Center, firstId));
        }
        keel::discard(m_terminalDock.DockPanelToRoot("term_workspace", guikit::DockSide::Left, 0.23f));
        keel::discard(m_terminalDock.SetActivePanel(firstId));
    } else if (m_loadedActiveTermOrdinal > 0u) {
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->ordinal == m_loadedActiveTermOrdinal) {
                m_activeTermSessIdx = i;
                keel::discard(m_terminalDock.SetActivePanel(m_termSessions[i]->panelId.as_ref()));
                break;
            }
        }
        m_loadedActiveTermOrdinal = 0u;
    }

    m_lastSavedTermDockRev = m_terminalDock.PersistentRevision();
    if (!m_termSessions.empty()) {
        m_lastSavedActiveTermOrdinal = m_termSessions[ActiveSessionIndex()]->ordinal;
    }
    if (prunedStaleOnLoad && m_uiConfigLoaded) {
        if (onSaveCfg) onSaveCfg();
        else if (m_saveUiCfgHook) m_saveUiCfgHook();
    }
}

void TerminalPage::RecordCwdHistory(TerminalSession& sess, StringRef path) {
    if (path.empty()) return;
    for (usize i = 0u; i < sess.cwdHistory.size(); ++i) {
        if (sess.cwdHistory[i].as_ref() == path) {
            sess.cwdHistory.erase(i);
            break;
        }
    }
    FixedString<192> item{};
    item.assign(path);
    if (sess.cwdHistory.size() < kMaxPaneHistoryEntries) {
        sess.cwdHistory.push_back(item);
    }
    for (usize i = sess.cwdHistory.size() - 1u; i > 0u; --i) {
        sess.cwdHistory[i] = sess.cwdHistory[i - 1u];
    }
    sess.cwdHistory[0] = item;
}

void TerminalPage::SyncSessionCwd(TerminalSession& sess, const Function<void()>& onSaveCfg) {
    const String backendCwd = m_backend.getMSessionCwd(sess.backendId);
    if (!backendCwd.empty() && sess.cwd.as_ref() != backendCwd.as_ref()) {
        sess.cwd.assign(backendCwd.as_ref());
        if (!sess.isEditingCwd) {
            sess.cwdInput.assign(backendCwd.as_ref());
        }
        RecordCwdHistory(sess, backendCwd.as_ref());
        if (m_uiConfigLoaded) {
            if (onSaveCfg) onSaveCfg();
            else if (m_saveUiCfgHook) m_saveUiCfgHook();
        }
    }
}

u32 TerminalPage::AllocateOrdinal() const noexcept {
    u32 candidate = 1u;
    for (;;) {
        bool used = false;
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->ordinal == candidate) {
                used = true;
                break;
            }
        }
        if (!used) return candidate;
        ++candidate;
    }
}

u64 TerminalPage::CreateSessionInternal(
    StringRef initialCwd,
    u32 requestedOrdinal,
    bool wordWrap,
    u8 filterMode,
    StringRef customTitle,
    bool persistCfg
) {
    const String normCwd = NormalizeVfsInput("/data", initialCwd);
    FixedString<32> anchorPanelId{};
    if (!m_termSessions.empty()) {
        const usize curActIdx = ActiveSessionIndex();
        anchorPanelId = m_termSessions[curActIdx]->panelId;
    }

    u32 ord = requestedOrdinal;
    if (ord == 0u) {
        ord = AllocateOrdinal();
    } else {
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->ordinal == ord) {
                ord = AllocateOrdinal();
                break;
            }
        }
    }

    u64 backendId = 1u;
    if (!m_primaryBackendSessionUsed) {
        m_primaryBackendSessionUsed = true;
        backendId = 1u;
        m_backend.resetMSession(backendId);
        m_backend.setMSessionCwd(backendId, normCwd.as_ref());
    } else {
        backendId = m_backend.createMSession(normCwd.as_ref());
    }

    auto sess = keel::make_unique<TerminalSession>();
    sess->backendId = backendId;
    sess->ordinal = ord;
    sess->wordWrap = wordWrap;
    sess->filterMode = (filterMode <= 2u) ? filterMode : 0u;
    sess->customTitle = SanitizeSessionCustomTitle(customTitle);
    char idBuf[32]{};
    char titleBuf[48]{};
    sess->panelId.assign(format_buf(idBuf, "term_sess_{}", ord));
    if (!sess->customTitle.empty()) {
        sess->title = sess->customTitle;
    } else {
        sess->title.assign(format_buf(titleBuf, "Session {}", ord));
    }
    sess->cwd.assign(normCwd.as_ref());
    sess->cwdInput.assign(normCwd.as_ref());
    RecordCwdHistory(*sess, normCwd.as_ref());
    for (usize h = 0u; h < m_replHistory.size(); ++h) {
        sess->consoleBuf.PushHistory(m_replHistory[h].as_ref());
    }

    sess->consoleBuf.AppendInfo("cmdeck Terminal (m>) — unified OS & numerical command shell.");
    sess->consoleBuf.AppendMuted("Try: ls  ·  cd /data/scripts  ·  mem  ·  lscpu");

    const FixedString<32> pid = sess->panelId;
    m_termSessions.push_back(keel::move(sess));
    m_activeTermSessIdx = m_termSessions.size() - 1u;
    m_wsDirty = true;

    if (m_terminalDockSeeded && !m_terminalDock.IsEmpty()) {
        m_terminalDock.SetPanelGroup(pid.as_ref(), "term_sessions");
        const StringRef anchor = !anchorPanelId.empty()
            ? anchorPanelId.as_ref()
            : m_termSessions[0]->panelId.as_ref();
        keel::discard(m_terminalDock.DockPanelInGroup(pid.as_ref(), "term_sessions", guikit::DockSide::Center, anchor));
        keel::discard(m_terminalDock.SetActivePanel(pid.as_ref()));
    }
    if (persistCfg && m_uiConfigLoaded && m_saveUiCfgHook) {
        m_saveUiCfgHook();
    }
    return backendId;
}

u64 TerminalPage::CreateSession(StringRef initialCwd) {
    return CreateSessionInternal(initialCwd, 0u, true, 0u, {}, true);
}

void TerminalPage::CloseSession(usize idx) {
    if (idx >= m_termSessions.size() || m_termSessions.size() <= 1u) return;
    const u64 backendId = m_termSessions[idx]->backendId;
    const FixedString<32> panelId = m_termSessions[idx]->panelId;
    m_backend.closeMSession(backendId);
    keel::discard(m_terminalDock.RemovePanel(panelId.as_ref()));
    m_termSessions.erase(idx);
    if (m_activeTermSessIdx >= m_termSessions.size()) {
        m_activeTermSessIdx = m_termSessions.size() - 1u;
    }
    keel::discard(m_terminalDock.SetActivePanel(m_termSessions[m_activeTermSessIdx]->panelId.as_ref()));
    m_wsDirty = true;
    if (m_uiConfigLoaded && m_saveUiCfgHook) {
        m_saveUiCfgHook();
    }
}

u32 TerminalPage::SessionOrdinal(usize idx) const noexcept {
    return (idx < m_termSessions.size()) ? m_termSessions[idx]->ordinal : 0u;
}

StringRef TerminalPage::SessionCwd(usize idx) const noexcept {
    return (idx < m_termSessions.size()) ? m_termSessions[idx]->cwd.as_ref() : StringRef{};
}

StringRef TerminalPage::SessionTitle(usize idx) const noexcept {
    return (idx < m_termSessions.size()) ? m_termSessions[idx]->title.as_ref() : StringRef{};
}

StringRef TerminalPage::SessionCustomTitle(usize idx) const noexcept {
    return (idx < m_termSessions.size()) ? m_termSessions[idx]->customTitle.as_ref() : StringRef{};
}

void TerminalPage::SetSessionTitle(usize idx, StringRef customTitle) {
    if (idx >= m_termSessions.size()) return;
    auto& sess = *m_termSessions[idx];
    sess.customTitle = SanitizeSessionCustomTitle(customTitle);
    if (!sess.customTitle.empty()) {
        sess.title = sess.customTitle;
    } else {
        char tb[48]{};
        sess.title.assign(format_buf(tb, "Session {}", sess.ordinal));
    }
    if (m_uiConfigLoaded && m_saveUiCfgHook) {
        m_saveUiCfgHook();
    }
}

void TerminalPage::SetActiveSession(usize idx) {
    if (idx >= m_termSessions.size()) return;
    m_activeTermSessIdx = idx;
    EnsureDefaultLayout();
    keel::discard(m_terminalDock.SetActivePanel(m_termSessions[idx]->panelId.as_ref()));
    m_wsDirty = true;
    if (m_uiConfigLoaded && m_saveUiCfgHook) {
        m_saveUiCfgHook();
    }
}

usize TerminalPage::ActiveSessionIndex() const noexcept {
    if (m_termSessions.empty()) return 0u;
    const StringRef activeId = m_terminalDock.ActivePanelInGroup("term_sessions");
    if (!activeId.empty()) {
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->panelId.as_ref() == activeId) return i;
        }
    }
    return (m_activeTermSessIdx < m_termSessions.size()) ? m_activeTermSessIdx : 0u;
}

void TerminalPage::RefreshWorkspaceVars(u64 sessionId, bool force) {
    if (!force && !m_wsDirty && m_wsSyncedSessionId == sessionId) {
        return;
    }
    if (m_backend.isMSessionBusy(sessionId)) {
        m_wsDirty = true;
        return;
    }
    m_wsSyncedSessionId = sessionId;
    m_wsDirty = false;
    m_backend.listMSessionVars(sessionId, m_wsRawVars);
    RebuildWorkspaceVarsView();
}

void TerminalPage::RebuildWorkspaceVarsView() {
    FixedString<96> keepName{};
    if (m_wsTableState.selectedRow >= 0 && as<usize>(m_wsTableState.selectedRow) < m_wsVars.size()) {
        keepName = m_wsVars[as<usize>(m_wsTableState.selectedRow)].name;
    }

    const StringRef filt = TrimWs(m_wsFilterInput.as_ref());
    m_wsVars.clear();
    m_wsVars.reserve(m_wsRawVars.size());
    for (usize i = 0u; i < m_wsRawVars.size(); ++i) {
        const auto& v = m_wsRawVars[i];
        if (!filt.empty() &&
            !ContainsIcase(v.name.as_ref(), filt) &&
            !ContainsIcase(v.type_text.as_ref(), filt) &&
            !ContainsIcase(v.preview.as_ref(), filt)) {
            continue;
        }
        DeckWorkspaceVar copy{};
        copy.name = v.name;
        copy.type_text = v.type_text;
        copy.dims_text = v.dims_text;
        copy.elem_count = v.elem_count;
        copy.byte_size = v.byte_size;
        copy.is_plottable_1d = v.is_plottable_1d;
        copy.is_plottable_2d = v.is_plottable_2d;
        copy.preview = v.preview.clone();
        copy.full_value = v.full_value.clone();
        m_wsVars.push_back(keel::move(copy));
    }
    SortWorkspaceVars(m_wsVars, m_wsSortKey, m_wsSortAsc);

    if (!keepName.empty()) {
        m_wsTableState.selectedRow = -1;
        for (usize i = 0u; i < m_wsVars.size(); ++i) {
            if (m_wsVars[i].name.as_ref() == keepName.as_ref()) {
                m_wsTableState.selectedRow = as<i32>(i);
                break;
            }
        }
    } else if (m_wsTableState.selectedRow >= as<i32>(m_wsVars.size())) {
        m_wsTableState.selectedRow = m_wsVars.empty() ? -1 : as<i32>(m_wsVars.size() - 1u);
    }
}

void TerminalPage::PollAsyncSessions(
    guikit::Context& ui,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    m_dataMountedCached = dataMounted;
    if (!m_backend.supportsAsyncMEval()) return;

    const usize actIdx = ActiveSessionIndex();
    for (usize i = 0u; i < m_termSessions.size(); ++i) {
        auto& sess = *m_termSessions[i];
        String chunk;
        String errTxt;
        bool clearedScreen = false;
        bool finished = false;
        bool hadErr = false;
        const bool anyAct = m_backend.pollMSessionAsync(
            sess.backendId, chunk, clearedScreen, finished, hadErr, errTxt);
        const bool stillBusy = m_backend.isMSessionBusy(sess.backendId);

        if (clearedScreen) {
            sess.consoleBuf.Clear();
        }
        if (!chunk.empty()) {
            sess.consoleBuf.AppendStream(chunk.as_ref());
            sess.consoleBuf.ScrollToBottom();
        }

        if (finished) {
            if (hadErr && !errTxt.empty()) {
                sess.consoleBuf.AppendError(errTxt.as_ref());
                if (cbs.onStatus) cbs.onStatus(errTxt.as_ref(), true);
            } else if (!sess.runningScriptName.empty()) {
                char sb[128]{};
                if (cbs.onStatus) cbs.onStatus(format_buf(sb, "Finished {}", sess.runningScriptName.as_ref()), false);
            }
            sess.runningScriptName.clear();
            sess.consoleBuf.ScrollToBottom();
            SyncSessionCwd(sess, cbs.onSaveUiConfig);
            m_wsDirty = true;
            if (i == actIdx) {
                RefreshWorkspaceVars(sess.backendId, true);
            }
            if (cbs.onForceSnapshot) cbs.onForceSnapshot();
        }

        if (anyAct || stillBusy) {
            ui.RequestRepaint(2);
        }
    }
}

void TerminalPage::SubmitSessionLineSync(
    usize sessIdx,
    StringRef code,
    bool echoCommand,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    if (sessIdx >= m_termSessions.size()) return;
    const StringRef trimmed = TrimWs(code);
    if (trimmed.empty()) return;

    auto& sess = *m_termSessions[sessIdx];
    if (echoCommand) {
        sess.consoleBuf.AppendCommand("m> ", code, guikit::UiVariant::Primary, {}, "..> ");
        PushReplHistory(trimmed, dataMounted);
    }

    String outText;
    bool isErr = false;
    bool clearedScreen = false;
    const bool ok = m_backend.evalMSession(sess.backendId, code, outText, isErr, clearedScreen);
    if (clearedScreen) {
        sess.consoleBuf.Clear();
    }
    if (!outText.empty()) {
        if (isErr || !ok) {
            sess.consoleBuf.AppendError(outText.as_ref());
        } else {
            sess.consoleBuf.AppendOutput(outText.as_ref());
        }
    }
    sess.consoleBuf.ScrollToBottom();
    SyncSessionCwd(sess, cbs.onSaveUiConfig);

    m_wsDirty = true;
    RefreshWorkspaceVars(sess.backendId, true);
    if (cbs.onForceSnapshot) cbs.onForceSnapshot();
}

void TerminalPage::SubmitSessionLine(
    usize sessIdx,
    StringRef code,
    bool echoCommand,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    if (sessIdx >= m_termSessions.size()) return;
    const StringRef trimmed = TrimWs(code);
    if (trimmed.empty()) return;

    if (!m_backend.supportsAsyncMEval()) {
        SubmitSessionLineSync(sessIdx, code, echoCommand, dataMounted, cbs);
        return;
    }

    auto& sess = *m_termSessions[sessIdx];
    if (m_backend.isMSessionBusy(sess.backendId)) {
        if (cbs.onStatus) cbs.onStatus("Terminal session is busy (press Stop or Ctrl+C)", true);
        return;
    }

    if (echoCommand) {
        sess.consoleBuf.AppendCommand("m> ", code, guikit::UiVariant::Primary, {}, "..> ");
        PushReplHistory(trimmed, dataMounted);
    }

    sess.runningScriptName.clear();

    if (!m_backend.startMSessionEvalAsync(sess.backendId, code)) {
        SubmitSessionLineSync(sessIdx, code, false, dataMounted, cbs);
        return;
    }
    sess.consoleBuf.ScrollToBottom();
}

void TerminalPage::SubmitLine(StringRef line) {
    EnsureDefaultLayout();
    const usize idx = ActiveSessionIndex();
    SubmitSessionLineSync(idx, line, true, m_dataMountedCached, {});
}

void TerminalPage::AppendInfo(StringRef text) {
    if (text.empty()) return;
    EnsureDefaultLayout();
    const usize idx = ActiveSessionIndex();
    if (idx < m_termSessions.size()) {
        m_termSessions[idx]->consoleBuf.AppendInfo(text);
        m_termSessions[idx]->consoleBuf.ScrollToBottom();
    }
}

bool TerminalPage::RunScriptInActiveSession(
    StringRef vfsPath,
    String& outMsg,
    const TerminalPageCallbacks& cbs
) {
    EnsureDefaultLayout(cbs.onSaveUiConfig);
    const usize actIdx = ActiveSessionIndex();
    auto& sess = *m_termSessions[actIdx];

    if (m_backend.supportsAsyncMEval()) {
        if (m_backend.isMSessionBusy(sess.backendId)) {
            outMsg.assign("Terminal session is busy (press Stop or Ctrl+C first)");
            return false;
        }
        const String echoCmd = format("run('{}')", vfsPath);
        sess.consoleBuf.AppendCommand("m> ", echoCmd.as_ref(), guikit::UiVariant::Primary, {}, "..> ");
        sess.runningScriptName.assign(path_basename(vfsPath));
        if (m_backend.startMSessionScriptAsync(sess.backendId, vfsPath)) {
            sess.consoleBuf.ScrollToBottom();
            if (cbs.onSelectSection) cbs.onSelectSection(DeckSection::Terminal);
            outMsg = format("Running {}...", path_basename(vfsPath));
            return true;
        }
        sess.runningScriptName.clear();
    } else {
        const String echoCmd = format("run('{}')", vfsPath);
        sess.consoleBuf.AppendCommand("m> ", echoCmd.as_ref(), guikit::UiVariant::Primary, {}, "..> ");
    }

    const bool ok = m_backend.runMScript(vfsPath, outMsg, sess.backendId);
    if (!outMsg.empty()) {
        if (ok) sess.consoleBuf.AppendOutput(outMsg.as_ref());
        else sess.consoleBuf.AppendError(outMsg.as_ref());
    }
    sess.consoleBuf.ScrollToBottom();
    SyncSessionCwd(sess, cbs.onSaveUiConfig);
    m_wsDirty = true;
    RefreshWorkspaceVars(sess.backendId, true);
    return ok;
}

void TerminalPage::RenderWorkspacePane(
    guikit::Context& ui,
    usize activeSessIdx,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    using namespace guikit;
    if (activeSessIdx >= m_termSessions.size()) return;
    auto& sess = *m_termSessions[activeSessIdx];

    if (auto tb = Toolbar(ui, ToolbarOptions{
        .style = ToolbarStyle::Inline,
        .overflow = ToolbarOverflow::AutoCompact,
        .border = Border{.width = 0.0f, .radius = 0.0f},
        .size = UiSize::Sm,
    })) {
        if (InputField(ui, m_wsFilterInput, InputFieldOptions{
            .placeholder = "Filter variables...",
            .prefix = Icon::Search(),
            .clearable = true,
            .size = UiSize::Sm,
            .width = SizeMode::Stretch,
        }).changed) {
            RebuildWorkspaceVarsView();
        }
        if (tb.Action(ToolButtonOptions{
            .icon = Icon::Trash(),
            .square = true,
            .tooltip = "Clear Workspace Variables",
            .disabled = m_wsRawVars.empty(),
        }).clicked) {
            m_backend.clearMSessionVars(sess.backendId);
            sess.consoleBuf.AppendMuted("Workspace variables cleared.");
            RefreshWorkspaceVars(sess.backendId, true);
        }
    }

    const bool hasExtraCols = m_wsShowValue || m_wsShowType || m_wsShowSize || m_wsShowBytes;
    TableColumn cols[5]{};
    Optional<WorkspaceSortKey> colKeys[5]{};
    usize colCount = 0u;

    cols[colCount] = TableColumn{
        .title = "Name",
        .flex = 1.3f,
        .minWidth = 74.0f,
        .sortable = true,
        .resizable = hasExtraCols,
    };
    colKeys[colCount++] = WorkspaceSortKey::Name;

    if (m_wsShowValue) {
        cols[colCount] = TableColumn{
            .title = "Value",
            .flex = 2.0f,
            .minWidth = 84.0f,
            .sortable = false,
            .resizable = true,
        };
        colKeys[colCount++] = kNullOpt;
    }
    if (m_wsShowType) {
        cols[colCount] = TableColumn{
            .title = "Type",
            .width = 88.0f,
            .minWidth = 64.0f,
            .sortable = true,
            .resizable = true,
        };
        colKeys[colCount++] = WorkspaceSortKey::Type;
    }
    if (m_wsShowSize) {
        cols[colCount] = TableColumn{
            .title = "Size",
            .width = 68.0f,
            .minWidth = 54.0f,
            .align = Alignment::End,
            .sortable = true,
            .resizable = true,
        };
        colKeys[colCount++] = WorkspaceSortKey::Size;
    }
    if (m_wsShowBytes) {
        cols[colCount] = TableColumn{
            .title = "Bytes",
            .width = 72.0f,
            .minWidth = 56.0f,
            .align = Alignment::End,
            .sortable = true,
            .resizable = true,
        };
        colKeys[colCount++] = WorkspaceSortKey::Bytes;
    }

    i32 activeSortCol = -1;
    for (usize c = 0u; c < colCount; ++c) {
        if (colKeys[c].has_value() && *colKeys[c] == m_wsSortKey) {
            activeSortCol = as<i32>(c);
            break;
        }
    }
    m_wsTableState.sortColumn = activeSortCol;
    m_wsTableState.sortDirection = (activeSortCol >= 0)
        ? (m_wsSortAsc ? TableSortDirection::Ascending : TableSortDirection::Descending)
        : TableSortDirection::None;

    enum class WsCmd : u8 {
        None = 0u,
        Inspect,
        PrintInTerminal,
        CopyText,
        DeleteVar,
        ClearAll,
    };
    WsCmd pendingCmd = WsCmd::None;
    usize pendingIdx = 0u;
    String pendingText{};
    bool needRebuild = false;

    auto emitWsColChecks = [&](MenuScope& menu) {
        if (menu.Checkbox("Value", m_wsShowValue, {.keepOpen = true})) {
            needRebuild = true;
        }
        if (menu.Checkbox("Type", m_wsShowType, {.keepOpen = true})) {
            ClampHiddenWorkspaceSortKey(m_wsShowType, m_wsShowSize, m_wsShowBytes, m_wsSortKey);
            needRebuild = true;
        }
        if (menu.Checkbox("Size", m_wsShowSize, {.keepOpen = true})) {
            ClampHiddenWorkspaceSortKey(m_wsShowType, m_wsShowSize, m_wsShowBytes, m_wsSortKey);
            needRebuild = true;
        }
        if (menu.Checkbox("Bytes", m_wsShowBytes, {.keepOpen = true})) {
            ClampHiddenWorkspaceSortKey(m_wsShowType, m_wsShowSize, m_wsShowBytes, m_wsSortKey);
            needRebuild = true;
        }
    };

    auto emitWsSortItems = [&](MenuScope& menu) {
        const WorkspaceSortKey prevKey = m_wsSortKey;
        const bool prevAsc = m_wsSortAsc;
        keel::discard(menu.Radio("Name", m_wsSortKey, WorkspaceSortKey::Name));
        keel::discard(menu.Radio("Type", m_wsSortKey, WorkspaceSortKey::Type));
        keel::discard(menu.Radio("Size", m_wsSortKey, WorkspaceSortKey::Size));
        keel::discard(menu.Radio("Bytes", m_wsSortKey, WorkspaceSortKey::Bytes));
        menu.Separator();
        keel::discard(menu.Radio("Ascending", m_wsSortAsc, true));
        keel::discard(menu.Radio("Descending", m_wsSortAsc, false));
        if (m_wsSortKey != prevKey || m_wsSortAsc != prevAsc) {
            EnsureWorkspaceSortColumnVisible(m_wsSortKey, m_wsShowType, m_wsShowSize, m_wsShowBytes);
            needRebuild = true;
        }
    };

    auto resetWsCols = [&]() {
        m_wsShowValue = true;
        m_wsShowType = true;
        m_wsShowSize = false;
        m_wsShowBytes = false;
        m_wsSortKey = WorkspaceSortKey::Name;
        m_wsSortAsc = true;
        m_wsTableState.columnOrder.clear();
        ++m_wsTableResetRev;
        needRebuild = true;
    };

    auto emitWsViewSubmenus = [&](MenuScope& menu) {
        if (auto showSub = menu.SubMenu("Show")) {
            emitWsColChecks(showSub);
            showSub.Separator();
            if (showSub.Item("Reset Default Columns")) resetWsCols();
        }
        if (auto sortSub = menu.SubMenu("Sort By")) {
            emitWsSortItems(sortSub);
        }
    };

    static constexpr f32 kWsHeaderH = 26.0f;
    Rect tblRect{};
    Id tblId = Id::Null();
    bool rowRightClicked = false;

    {
        auto revScope = ui.IdScope(m_wsTableResetRev);
        auto tbl = Table(ui, m_wsTableState, ArrayRef<TableColumn>(cols, colCount), TableOptions{
            .totalRows = m_wsVars.size(),
            .headerHeight = kWsHeaderH,
            .emptyText = m_wsRawVars.empty() ? "No variables in session" : "No matching variables",
            .size = UiSize::Sm,
            .height = SizeMode::Stretch,
        });
        tblRect = tbl.GetResponse().rect;
        tblId = tbl.GetResponse().id;

        if (tbl.SortChanged() && tbl.SortedColumn() >= 0 && as<usize>(tbl.SortedColumn()) < colCount) {
            const auto sk = colKeys[as<usize>(tbl.SortedColumn())];
            if (sk.has_value()) {
                m_wsSortKey = *sk;
                m_wsSortAsc = (tbl.SortDirection() != TableSortDirection::Descending);
                needRebuild = true;
            }
        }
        while (auto row = tbl.NextRow()) {
            const usize rIdx = row.Index();
            const auto& v = m_wsVars[rIdx];
            char szBuf[40]{};
            tbl.TextCell(v.name.as_ref());
            if (m_wsShowValue) tbl.TextCell(v.preview.as_ref());
            if (m_wsShowType)  tbl.TextCell(v.type_text.as_ref());
            if (m_wsShowSize)  tbl.TextCell(v.dims_text.as_ref());
            if (m_wsShowBytes) tbl.TextCell(FormatBytesShort(v.byte_size, szBuf, sizeof(szBuf)));

            const Response rowRes = row.GetResponse();
            if (rowRes.rightClicked) {
                rowRightClicked = true;
                m_wsTableState.selectedRow = as<i32>(rIdx);
            }
            if (auto rMenu = ContextMenuOnRightClick(ui, rowRes, {.size = UiSize::Sm})) {
                tbl.HighlightRow(rIdx);
                if (rMenu.Item("Inspect Value...", {.shortcut = "Enter", .icon = Icon::Eye()})) {
                    pendingCmd = WsCmd::Inspect;
                    pendingIdx = rIdx;
                }
                if (rMenu.Item("Print in Terminal", {.icon = Icon::Play()})) {
                    pendingCmd = WsCmd::PrintInTerminal;
                    pendingIdx = rIdx;
                }
                rMenu.Separator();
                if (rMenu.Item("Copy Name", {.icon = Icon::Copy()})) {
                    pendingCmd = WsCmd::CopyText;
                    pendingText = String::from(v.name.as_ref());
                }
                if (rMenu.Item("Copy Value")) {
                    pendingCmd = WsCmd::CopyText;
                    pendingText = v.full_value.clone();
                }
                rMenu.Separator();
                if (rMenu.Item("Delete Variable", {.icon = Icon::Trash(), .variant = UiVariant::Danger})) {
                    pendingCmd = WsCmd::DeleteVar;
                    pendingIdx = rIdx;
                }
                if (rMenu.Item("Clear Workspace", {.variant = UiVariant::Danger})) {
                    pendingCmd = WsCmd::ClearAll;
                }
                rMenu.Separator();
                emitWsViewSubmenus(rMenu);
            }
        }
        if (tbl.DoubleClickedRow() >= 0 && as<usize>(tbl.DoubleClickedRow()) < m_wsVars.size()) {
            pendingCmd = WsCmd::Inspect;
            pendingIdx = as<usize>(tbl.DoubleClickedRow());
        }
    }

    const f32 hdrH = (kWsHeaderH < tblRect.h) ? kWsHeaderH : tblRect.h;
    const Rect hdrRect{tblRect.x, tblRect.y, tblRect.w, hdrH};
    Response hdrRes{};
    hdrRes.rect = hdrRect;
    hdrRes.rightClicked = !rowRightClicked &&
                          hdrRect.w > 1.0f &&
                          hdrRect.h > 1.0f &&
                          ui.IsRectHovered(tblId, hdrRect) &&
                          ui.IsRightMouseClicked();
    {
        auto hdrScope = ui.IdScope("ws_hdr_menu");
        if (auto hdrMenu = ContextMenuOnRightClick(ui, hdrRes, {.size = UiSize::Sm})) {
            emitWsColChecks(hdrMenu);
            hdrMenu.Separator();
            if (auto sortSub = hdrMenu.SubMenu("Sort By")) {
                emitWsSortItems(sortSub);
            }
            hdrMenu.Separator();
            if (hdrMenu.Item("Reset Default Columns")) resetWsCols();
        }
    }

    const Rect bodyRect{
        tblRect.x,
        tblRect.y + hdrH,
        tblRect.w,
        (tblRect.h > hdrH) ? (tblRect.h - hdrH) : 0.0f
    };
    Response bodyRes{};
    bodyRes.rect = bodyRect;
    bodyRes.rightClicked = !rowRightClicked &&
                           !hdrRes.rightClicked &&
                           bodyRect.w > 1.0f &&
                           bodyRect.h > 1.0f &&
                           ui.IsRectHovered(tblId, bodyRect) &&
                           ui.IsRightMouseClicked();
    {
        auto bgScope = ui.IdScope("ws_bg_menu");
        if (auto bgMenu = ContextMenuOnRightClick(ui, bodyRes, {.size = UiSize::Sm})) {
            if (bgMenu.Item("Refresh", {.icon = Icon::Refresh()})) {
                RefreshWorkspaceVars(sess.backendId, true);
            }
            if (bgMenu.Item("Clear Workspace", {.icon = Icon::Trash(), .variant = UiVariant::Danger, .disabled = m_wsRawVars.empty()})) {
                pendingCmd = WsCmd::ClearAll;
            }
            bgMenu.Separator();
            emitWsViewSubmenus(bgMenu);
        }
    }

    if (needRebuild) {
        RebuildWorkspaceVarsView();
        if (cbs.onSaveUiConfig) cbs.onSaveUiConfig();
    }

    switch (pendingCmd) {
        case WsCmd::Inspect:
            if (pendingIdx < m_wsVars.size()) {
                const auto& src = m_wsVars[pendingIdx];
                m_wsInspectVar.name = src.name;
                m_wsInspectVar.type_text = src.type_text;
                m_wsInspectVar.dims_text = src.dims_text;
                m_wsInspectVar.elem_count = src.elem_count;
                m_wsInspectVar.byte_size = src.byte_size;
                m_wsInspectVar.is_plottable_1d = src.is_plottable_1d;
                m_wsInspectVar.is_plottable_2d = src.is_plottable_2d;
                m_wsInspectVar.preview = src.preview.clone();
                m_wsInspectVar.full_value = src.full_value.clone();
                m_wsInspectModalOpen = true;
            }
            break;
        case WsCmd::PrintInTerminal:
            if (pendingIdx < m_wsVars.size()) {
                SubmitSessionLine(activeSessIdx, m_wsVars[pendingIdx].name.as_ref(), true, dataMounted, cbs);
            }
            break;
        case WsCmd::CopyText:
            ui.SetClipboardText(pendingText.as_ref());
            if (cbs.onStatus) cbs.onStatus("Copied to clipboard", false);
            break;
        case WsCmd::DeleteVar:
            if (pendingIdx < m_wsVars.size()) {
                const FixedString<96> vname = m_wsVars[pendingIdx].name;
                if (m_backend.removeMSessionVar(sess.backendId, vname.as_ref())) {
                    RefreshWorkspaceVars(sess.backendId, true);
                    char sb[128]{};
                    if (cbs.onStatus) cbs.onStatus(format_buf(sb, "Deleted variable '{}'", vname.as_ref()), false);
                }
            }
            break;
        case WsCmd::ClearAll:
            m_backend.clearMSessionVars(sess.backendId);
            sess.consoleBuf.AppendMuted("Workspace variables cleared.");
            RefreshWorkspaceVars(sess.backendId, true);
            break;
        case WsCmd::None:
        default:
            break;
    }
}

void TerminalPage::RenderSessionPane(
    guikit::Context& ui,
    usize sessIdx,
    const DeckSystemSnapshot& snap,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    using namespace guikit;
    if (sessIdx >= m_termSessions.size()) return;
    auto& sess = *m_termSessions[sessIdx];
    const bool isBusy = m_backend.isMSessionBusy(sess.backendId);
    const ArrayRef<StringRef> bookmarks(kDefaultTerminalBookmarks, 7u);

    bool requestNewSession = false;

    if (auto tb = Toolbar(ui, ToolbarOptions{
        .style = ToolbarStyle::Header,
        .overflow = ToolbarOverflow::AutoCompact,
        .padding = Padding::Symmetric(6.0f, 4.0f),
        .size = UiSize::Sm,
    })) {
        Array<AddressBarSegment> segments;
        Array<String> segPrefixes;
        Array<StringRef> segNames;
        segments.push_back(AddressBarSegment{.text = "/", .icon = Icon::Folder(), .tooltip = "/"});
        segPrefixes.push_back(String::from("/"));
        segNames.push_back("/");

        StringRef rem = sess.cwd.as_ref();
        while (!rem.empty() && rem.front() == '/') rem.remove_prefix(1u);
        String accum = String::from("/");
        while (!rem.empty()) {
            const usize sl = rem.find('/');
            const StringRef part = (sl == kInvalidIndex) ? rem : rem.substr(0u, sl);
            rem = (sl == kInvalidIndex) ? StringRef{} : rem.substr(sl + 1u);
            if (part.empty()) continue;
            accum = JoinVfsPath(accum.as_ref(), part);
            segments.push_back(AddressBarSegment{.text = part, .tooltip = accum.as_ref()});
            segPrefixes.push_back(accum.clone());
            segNames.push_back(part);
        }

        Array<StringRef> histRefs;
        for (usize i = 0u; i < sess.cwdHistory.size(); ++i) {
            histRefs.push_back(sess.cwdHistory[i].as_ref());
        }
        for (usize b = 0u; b < bookmarks.size(); ++b) {
            const StringRef bm = bookmarks[b];
            bool seen = false;
            for (usize i = 0u; i < histRefs.size(); ++i) {
                if (histRefs[i] == bm) { seen = true; break; }
            }
            if (!seen) histRefs.push_back(bm);
        }
        Array<AddressBarHistoryItem> histItems;
        histItems.reserve(histRefs.size());
        for (usize i = 0u; i < histRefs.size(); ++i) {
            histItems.push_back(AddressBarHistoryItem{.text = histRefs[i], .icon = Icon::Folder()});
        }

        AddressBarCallbacks addrCbs{};
        addrCbs.onChildren = [this, &segPrefixes, &segNames](usize segIdx, Array<AddressBarEntry>& outEntries) {
            outEntries.clear();
            if (segIdx >= segPrefixes.size()) return;
            Array<DeckDirEntry> children;
            if (m_backend.listDir(segPrefixes[segIdx].as_ref(), children).is_err()) return;
            SortDirEntriesByName(children);
            const StringRef nextSeg = (segIdx + 1u < segNames.size()) ? segNames[segIdx + 1u] : StringRef{};
            for (usize i = 0u; i < children.size(); ++i) {
                if (!children[i].is_dir) continue;
                AddressBarEntry ae{};
                ae.text = String::from(children[i].name.as_ref());
                ae.value = JoinVfsPath(segPrefixes[segIdx].as_ref(), children[i].name.as_ref());
                ae.icon = Icon::Folder();
                ae.active = (!nextSeg.empty() && children[i].name.as_ref() == nextSeg);
                outEntries.push_back(keel::move(ae));
            }
        };
        addrCbs.onComplete = [this, &sess](StringRef query, Array<AddressBarEntry>& outCompletions) {
            outCompletions.clear();
            const String fullQuery = query.empty()
                ? String::from(sess.cwd.as_ref())
                : (query.front() == '/' ? String::from(query) : JoinVfsPath(sess.cwd.as_ref(), query));
            const StringRef qRef = fullQuery.as_ref();
            usize lastSlash = kInvalidIndex;
            for (usize i = 0u; i < qRef.size(); ++i) {
                if (qRef[i] == '/') lastSlash = i;
            }
            const StringRef dirPart = (lastSlash == kInvalidIndex || lastSlash == 0u)
                ? StringRef("/")
                : qRef.substr(0u, lastSlash);
            const StringRef prefix = (lastSlash == kInvalidIndex)
                ? qRef
                : qRef.substr(lastSlash + 1u);
            Array<DeckDirEntry> items;
            if (m_backend.listDir(dirPart, items).is_err()) return;
            SortDirEntriesByName(items);
            for (usize i = 0u; i < items.size(); ++i) {
                if (!items[i].is_dir || !StartsWithIcase(items[i].name.as_ref(), prefix)) continue;
                const String candidate = JoinVfsPath(dirPart, items[i].name.as_ref());
                AddressBarEntry ce{};
                ce.text = candidate.clone();
                ce.value = candidate.clone();
                ce.tabValue = candidate.clone();
                if (!ce.tabValue.as_ref().ends_with("/")) ce.tabValue.push_back('/');
                ce.suffix = String::from("DIR");
                ce.icon = Icon::Folder();
                outCompletions.push_back(keel::move(ce));
            }
        };

        auto applyNewCwd = [&](StringRef targetPath) {
            const String norm = NormalizeVfsInput(sess.cwd.as_ref(), targetPath);
            Array<DeckDirEntry> probe;
            if (m_backend.listDir(norm.as_ref(), probe).is_err()) {
                sess.cwdInput.assign(sess.cwd.as_ref());
                if (cbs.onStatus) cbs.onStatus("Directory not found", true);
                return;
            }
            m_backend.setMSessionCwd(sess.backendId, norm.as_ref());
            sess.cwd.assign(norm.as_ref());
            sess.cwdInput.assign(norm.as_ref());
            RecordCwdHistory(sess, norm.as_ref());
            if (m_uiConfigLoaded && cbs.onSaveUiConfig) {
                cbs.onSaveUiConfig();
            }
        };

        const AddressBarResult addrRes = AddressBar(
            ui,
            sess.cwdInput,
            segments.as_ref(),
            histItems.as_ref(),
            keel::move(addrCbs),
            AddressBarOptions{
                .placeholder = "/data",
                .emptyChildrenText = "No subdirectories",
                .showTrailingSeparator = true,
                .size = UiSize::Sm,
                .width = SizeMode::Stretch,
            }
        );
        sess.isEditingCwd = addrRes.isEditing;
        if (addrRes.clickedSegment.has_value() && *addrRes.clickedSegment < segPrefixes.size()) {
            applyNewCwd(segPrefixes[*addrRes.clickedSegment].as_ref());
        } else if (addrRes.childSegment.has_value() && !addrRes.selectedChildValue.empty()) {
            applyNewCwd(addrRes.selectedChildValue);
        } else if (addrRes.selectedHistory.has_value() && *addrRes.selectedHistory < histRefs.size()) {
            applyNewCwd(histRefs[*addrRes.selectedHistory]);
        } else if (addrRes.submittedText) {
            applyNewCwd(sess.cwdInput.as_ref());
        }

        tb.Separator();

        if (isBusy) {
            if (tb.Action(ToolButtonOptions{
                .text = "Stop",
                .icon = Icon::Stop(),
                .tooltip = "Interrupt Evaluation (Ctrl+C)",
                .variant = UiVariant::Danger,
            }).clicked) {
                m_backend.cancelMSessionEval(sess.backendId);
                if (cbs.onStatus) cbs.onStatus("Stopping evaluation...", false);
            }
        }
        if (tb.Action(ToolButtonOptions{
            .text = "New",
            .icon = Icon::Plus(),
            .tooltip = "New Isolated Terminal Session Tab",
        }).clicked) {
            requestNewSession = true;
        }
        if (tb.Action(ToolButtonOptions{
            .icon = Icon::Refresh(),
            .square = true,
            .tooltip = "Reset Session (Clear Variables)",
        }).clicked) {
            m_backend.resetMSession(sess.backendId);
            sess.runningScriptName.clear();
            sess.consoleBuf.AppendInfo("M session reset (variables cleared).");
            RefreshWorkspaceVars(sess.backendId, true);
        }
        if (tb.Action(ToolButtonOptions{
            .icon = Icon::Trash(),
            .square = true,
            .tooltip = "Clear Transcript",
        }).clicked) {
            sess.consoleBuf.Clear();
        }
    }

    auto isCompletePred = [this](StringRef code) -> bool {
        return !m_backend.isMReplIncomplete(code);
    };
    auto consoleCtxMenu = [this, &sess, dataMounted, &cbs](MenuScope& menu) {
        const u8 prevFilter = sess.filterMode;
        const bool prevWrap = sess.wordWrap;
        menu.Separator();
        if (auto filtSub = menu.SubMenu("Filter Output")) {
            keel::discard(filtSub.Radio("All Entries", sess.filterMode, as<u8>(0u)));
            keel::discard(filtSub.Radio("Commands Only", sess.filterMode, as<u8>(1u)));
            keel::discard(filtSub.Radio("Warnings & Errors", sess.filterMode, as<u8>(2u)));
        }
        keel::discard(menu.Checkbox("Word Wrap", sess.wordWrap, {.keepOpen = true}));
        if (menu.Item("Clear Command History", {.icon = Icon::Trash(), .disabled = m_replHistory.empty()})) {
            ClearReplHistory(dataMounted);
            if (cbs.onStatus) cbs.onStatus("Cleared REPL command history", false);
        }
        if ((sess.filterMode != prevFilter || sess.wordWrap != prevWrap) && m_uiConfigLoaded && cbs.onSaveUiConfig) {
            cbs.onSaveUiConfig();
        }
    };
    u8 filterMask = kConsoleFilterAll;
    if (sess.filterMode == 1u) {
        filterMask = kConsoleFilterCommand;
    } else if (sess.filterMode == 2u) {
        filterMask = as<u8>(kConsoleFilterError | kConsoleFilterWarning);
    }

    ConsoleOptions copts{};
    copts.prompt = "m> ";
    copts.continuationPrompt = "..> ";
    copts.syntax = SyntaxConfig::Matlab();
    copts.filterMask = filterMask;
    copts.showPrompt = !isBusy;
    copts.busy = isBusy;
    copts.clickableLocations = true;
    copts.wordWrap = sess.wordWrap;
    copts.autoEchoCommand = false;
    copts.multilineMode = ConsoleMultilineMode::Auto;
    copts.pasteMode = ConsolePasteMode::ExecuteCompleteBlocks;
    copts.isInputComplete = isCompletePred;
    copts.contextMenu = consoleCtxMenu;
    copts.size = UiSize::Sm;
    copts.width = SizeMode::Stretch;
    copts.height = SizeMode::Stretch;
    copts.border = Border{.width = 0.0f, .radius = 0.0f};

    const ConsoleResponse cres = Console(ui, sess.consoleBuf, copts);
    if (cres.interruptRequested && isBusy) {
        m_backend.cancelMSessionEval(sess.backendId);
        if (cbs.onStatus) cbs.onStatus("Interrupt requested (Ctrl+C)...", false);
    }
    if (!isBusy && cres.submitted && !TrimWs(cres.submittedCommand).empty()) {
        SubmitSessionLine(sessIdx, cres.submittedCommand, true, dataMounted, cbs);
    }
    if (cres.completionRequested) {
        Array<String> cands;
        usize repStart = cres.completionCursor;
        usize repEnd = cres.completionCursor;
        m_backend.completeMSession(
            sess.backendId, cres.completionInput, cres.completionCursor, cands, repStart, repEnd);
        if (!cands.empty()) {
            sess.consoleBuf.SetCompletions(cands.as_ref(), repStart, repEnd);
        }
    }
    if (cres.locationClicked && !cres.clickedFile.empty() && cbs.onOpenFileLocation) {
        const String targetVfs = NormalizeVfsInput(sess.cwd.as_ref(), cres.clickedFile);
        const usize ln = (cres.clickedLine > 0u) ? as<usize>(cres.clickedLine) : 1u;
        const usize col = (cres.clickedColumn > 0u) ? as<usize>(cres.clickedColumn) : 1u;
        cbs.onOpenFileLocation(targetVfs.as_ref(), ln, col);
    }

    if (auto sb = StatusBar(ui, StatusBarOptions{
        .showResizeGrip = false,
        .size = UiSize::Sm,
    })) {
        sb.Segment(StatusItemOptions{
            .text = isBusy ? "Busy (Ctrl+C to stop)" : (snap.m_available ? "m_lang VM" : "m.app pending"),
            .dotColor = isBusy
                ? Color{59u, 130u, 246u, 255u}
                : (snap.m_available ? Color{34u, 197u, 94u, 255u} : Color{245u, 158u, 11u, 255u}),
            .priority = 2,
        });
        sb.Separator();
        sb.Segment(StatusItemOptions{
            .text = sess.cwd.as_ref(),
            .icon = Icon::Folder(),
            .priority = 1,
        });
        sb.Separator();
        char lnBuf[32]{};
        sb.Segment(StatusItemOptions{
            .text = format_buf(lnBuf, "{} lines", sess.consoleBuf.LineCount()),
            .priority = 0,
        });
        char zmBuf[24]{};
        if (as<i32>(cres.zoom * 100.0f + 0.5f) != 100) {
            sb.Separator();
            if (sb.Action(StatusItemOptions{
                .text = format_buf(zmBuf, "{}%", as<i32>(cres.zoom * 100.0f + 0.5f)),
                .tooltip = "Reset Zoom (100%)",
            }).clicked) {
                sess.consoleBuf.SetZoom(1.0f);
            }
        }
        sb.Spacer();
        sb.Segment(StatusItemOptions{
            .text = "Tab: complete · Shift+Enter: newline",
            .priority = -1,
        });
    }

    if (requestNewSession) {
        const String cwdCopy = String::from(sess.cwd.as_ref());
        keel::discard(CreateSession(cwdCopy.as_ref()));
    }
}

void TerminalPage::Render(
    guikit::Context& ui,
    const DeckSystemSnapshot& snap,
    bool dataMounted,
    const TerminalPageCallbacks& cbs
) {
    using namespace guikit;
    m_dataMountedCached = dataMounted;
    EnsureDefaultLayout(cbs.onSaveUiConfig);

    m_activeTermSessIdx = ActiveSessionIndex();
    const usize activeIdx = m_activeTermSessIdx;
    auto& activeSess = *m_termSessions[activeIdx];
    RefreshWorkspaceVars(activeSess.backendId, false);

    char wsBadgeBuf[24]{};
    const StringRef wsBadge = !m_wsRawVars.empty()
        ? format_buf(wsBadgeBuf, "{}", m_wsRawVars.size())
        : StringRef{};

    Optional<usize> pendingCloseSess{};
    bool pendingNewSess = false;
    String pendingNewSessCwd{};

    {
        auto dock = DockArea(ui, m_terminalDock, DockAreaOptions{
            .sashSize = 5.0f,
            .minPaneSize = 140.0f,
            .resizable = true,
            .reorderable = true,
            .dockable = true,
            .tearable = false,
            .collapsible = true,
            .collapsedRailSize = 34.0f,
            .expandable = true,
            .showTabBarForSingle = true,
            .tabStyle = TabBarStyle::Underline,
            .size = UiSize::Sm,
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
        });

        if (auto wsPanel = dock.Panel("term_workspace", DockPanelOptions{
            .title = "Workspace",
            .icon = Icon::Table(),
            .badge = wsBadge,
            .dragFlags = DockDragFlags::ToolPane,
            .defaultSide = DockSide::Left,
            .defaultTargetGroup = "term_sessions",
            .defaultRatio = 0.23f,
            .closable = false,
            .expandable = true,
            .collapsible = true,
            .gap = 6.0f,
            .padding = Padding::All(6.0f),
            .tooltip = "Active Terminal Session Variables",
        })) {
            RenderWorkspacePane(ui, activeIdx, dataMounted, cbs);
        }

        const bool canCloseTabs = (m_termSessions.size() > 1u);
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            auto& sess = *m_termSessions[i];
            auto sessPanel = dock.Panel(sess.panelId.as_ref(), DockPanelOptions{
                .title = sess.title.as_ref(),
                .icon = Icon::RunSection(),
                .group = "term_sessions",
                .dragFlags = DockDragFlags::Document,
                .defaultSide = DockSide::Center,
                .defaultTargetGroup = "term_sessions",
                .closable = canCloseTabs,
                .deferClose = true,
                .expandable = true,
                .collapsible = false,
                .gap = 0.0f,
                .padding = Padding::All(0.0f),
                .tooltip = sess.cwd.as_ref(),
            });
            if (sessPanel.Closed() && canCloseTabs) {
                pendingCloseSess = i;
            }
            if (auto tabMenu = ContextMenuOnRightClick(ui, sessPanel.TabResponse(), {.size = UiSize::Sm})) {
                if (tabMenu.Item("New Session", {.icon = Icon::Plus()})) {
                    pendingNewSess = true;
                    pendingNewSessCwd = String::from(sess.cwd.as_ref());
                }
                if (tabMenu.Item("Rename Session...", {.icon = Icon::Edit()})) {
                    m_renameTermModalOpen = true;
                    m_renameTermOrdinal = sess.ordinal;
                    m_renameTermInput = String::from(sess.customTitle.as_ref());
                }
                tabMenu.Separator();
                if (tabMenu.Item("Reset Session", {.icon = Icon::Refresh()})) {
                    m_backend.resetMSession(sess.backendId);
                    sess.consoleBuf.AppendInfo("M session reset (variables cleared).");
                    m_wsDirty = true;
                }
                if (tabMenu.Item("Clear Transcript", {.icon = Icon::Trash()})) {
                    sess.consoleBuf.Clear();
                }
                if (canCloseTabs) {
                    tabMenu.Separator();
                    if (tabMenu.Item("Close Session", {.icon = Icon::Close(), .variant = UiVariant::Danger})) {
                        pendingCloseSess = i;
                    }
                }
            }
            if (sessPanel) {
                RenderSessionPane(ui, i, snap, dataMounted, cbs);
            }
        }
    }

    if (pendingNewSess) {
        keel::discard(CreateSession(pendingNewSessCwd.as_ref()));
    } else if (pendingCloseSess.has_value()) {
        CloseSession(*pendingCloseSess);
    }

    const usize postActIdx = ActiveSessionIndex();
    const u32 postActOrd = (postActIdx < m_termSessions.size()) ? m_termSessions[postActIdx]->ordinal : 0u;
    if (m_uiConfigLoaded &&
        (m_terminalDock.PersistentRevision() != m_lastSavedTermDockRev ||
         postActOrd != m_lastSavedActiveTermOrdinal)) {
        if (cbs.onSaveUiConfig) cbs.onSaveUiConfig();
    }

    if (auto modal = Modal(ui, m_renameTermModalOpen)) {
        auto card = Card(ui, CardOptions{
            .gap = 10.0f,
            .padding = Padding::All(18.0f),
            .width = AxisSize::Fixed(390.0f),
            .height = SizeMode::Fit,
            .surface = SurfaceRole::Popup,
        });
        usize targetIdx = m_termSessions.size();
        for (usize i = 0u; i < m_termSessions.size(); ++i) {
            if (m_termSessions[i]->ordinal == m_renameTermOrdinal) {
                targetIdx = i;
                break;
            }
        }
        char phBuf[64]{};
        const StringRef defTitle = format_buf(phBuf, "Session {} (leave empty for default)", m_renameTermOrdinal);
        Heading(ui, HeadingOptions{.label = "Rename Terminal Session", .level = HeadingLevel::H3});
        const auto inp = InputField(ui, m_renameTermInput, InputFieldOptions{
            .placeholder = defTitle,
            .clearable = true,
        });
        auto btns = Row(ui, RowOptions{.gap = 8.0f, .justify = Justify::End, .height = AxisSize::Fit()});
        if (targetIdx < m_termSessions.size() && !m_termSessions[targetIdx]->customTitle.empty()) {
            if (Button(ui, ButtonOptions{.text = "Reset Default", .style = ButtonStyle::Soft}).clicked) {
                SetSessionTitle(targetIdx, {});
                modal.Close();
            }
        }
        Spacer(ui);
        if (Button(ui, ButtonOptions{.text = "Cancel", .style = ButtonStyle::Ghost}).clicked) {
            modal.Close();
        }
        if (Button(ui, ButtonOptions{.text = "Save", .variant = UiVariant::Primary}).clicked || inp.submitted) {
            if (targetIdx < m_termSessions.size()) {
                SetSessionTitle(targetIdx, m_renameTermInput.as_ref());
            }
            modal.Close();
        }
    }

    if (auto modal = Modal(ui, m_wsInspectModalOpen)) {
        auto card = Card(ui, CardOptions{
            .gap = 10.0f,
            .padding = Padding::All(16.0f),
            .width = AxisSize::Fixed(560.0f),
            .height = AxisSize::Fixed(420.0f),
            .surface = SurfaceRole::Popup,
        });
        {
            auto hdr = Row(ui, RowOptions{.gap = 8.0f, .align = Alignment::Center, .height = AxisSize::Fit()});
            Heading(ui, HeadingOptions{.label = m_wsInspectVar.name.as_ref(), .level = HeadingLevel::H3, .width = AxisSize::Fit()});
            Tag(ui, m_wsInspectVar.type_text.as_ref(), TagOptions{.variant = UiVariant::Info});
            Tag(ui, m_wsInspectVar.dims_text.as_ref(), TagOptions{.variant = UiVariant::Default});
            char szB[40]{};
            Tag(ui, FormatBytesShort(m_wsInspectVar.byte_size, szB, sizeof(szB)), TagOptions{.variant = UiVariant::Default});
            Spacer(ui);
            if (Button(ui, ButtonOptions{.text = "Copy", .icon = Icon::Copy(), .size = UiSize::Xs, .style = ButtonStyle::Soft}).clicked) {
                ui.SetClipboardText(m_wsInspectVar.full_value.as_ref());
                if (cbs.onStatus) cbs.onStatus("Copied variable value", false);
            }
            if (Button(ui, ButtonOptions{.text = "Delete", .icon = Icon::Trash(), .size = UiSize::Xs, .style = ButtonStyle::Soft, .variant = UiVariant::Danger}).clicked) {
                const usize curIdx = ActiveSessionIndex();
                if (curIdx < m_termSessions.size()) {
                    const u64 sid = m_termSessions[curIdx]->backendId;
                    if (m_backend.removeMSessionVar(sid, m_wsInspectVar.name.as_ref())) {
                        RefreshWorkspaceVars(sid, true);
                        char sb[128]{};
                        if (cbs.onStatus) cbs.onStatus(format_buf(sb, "Deleted variable '{}'", m_wsInspectVar.name.as_ref()), false);
                    }
                }
                modal.Close();
            }
            if (Button(ui, ButtonOptions{.icon = Icon::Close(), .size = UiSize::Xs, .style = ButtonStyle::Ghost}).clicked) {
                modal.Close();
            }
        }
        TextArea(ui, StringRef(m_wsInspectVar.full_value.as_ref()), TextAreaOptions{
            .readOnly = true,
            .showLineNumbers = true,
            .wordWrap = false,
            .width = SizeMode::Stretch,
            .height = SizeMode::Stretch,
        });
    }
}

} // namespace cmdeck::shell
