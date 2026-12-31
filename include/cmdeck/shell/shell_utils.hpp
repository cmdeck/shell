#pragma once

#include "cmdeck/shell/deck_types.hpp"
#include "cmdeck/shell/system_backend.hpp"
#include "guikit/fields/text_area.hpp"
#include "keel/array.h"
#include "keel/core.h"
#include "keel/error.h"
#include "keel/optional.h"
#include "keel/ref.h"
#include "keel/string.h"

namespace cmdeck::shell {

inline constexpr keel::StringRef kShortcutsCfgPath = "/data/etc/shortcuts.cfg";
inline constexpr keel::StringRef kUiCfgPath = "/data/etc/ui.cfg";
inline constexpr keel::StringRef kMHistoryCfgPath = "/data/etc/m_history.cfg";
inline constexpr keel::usize kMaxPersistedReplHistory = 200u;
inline constexpr keel::usize kMaxEditableFileBytes = 512u * 1024u;
inline constexpr keel::usize kMaxViewerPreviewBytes = 64u * 1024u;
inline constexpr keel::usize kMaxPaneHistoryEntries = 8u;

// Pure public helpers (unit-tested on host).
void BuildDefaultShortcuts(keel::Array<DeckShortcut>& out);
void ParseShortcutsConfig(keel::StringRef text, keel::Array<DeckShortcut>& out);
[[nodiscard]] keel::String SerializeShortcutsConfig(keel::ArrayRef<DeckShortcut> items);
[[nodiscard]] bool IsLikelyBinaryData(keel::ByteRef bytes) noexcept;
[[nodiscard]] keel::String FormatPreviewTextOrHex(
    keel::ByteRef bytes,
    keel::usize maxTextBytes = 16384u,
    keel::usize maxHexBytes = 512u
);
[[nodiscard]] keel::StringRef ClassifyPcieClass(keel::u8 classCode, keel::u8 subclass) noexcept;
[[nodiscard]] keel::FixedString<8> MakeAppMonogram(keel::StringRef title) noexcept;

// Internal shell string, VFS, sorting & syntax utilities.
[[nodiscard]] keel::StringRef TrimWs(keel::StringRef s) noexcept;
[[nodiscard]] keel::StringRef PopPipeToken(keel::StringRef& rest) noexcept;
void AppendSanitizedPipeText(keel::String& dst, keel::StringRef s);
[[nodiscard]] keel::FixedString<48> SanitizeSessionCustomTitle(keel::StringRef raw) noexcept;
void EncodeHistoryLine(keel::String& dst, keel::StringRef cmd);
[[nodiscard]] keel::String DecodeHistoryLine(keel::StringRef line);

[[nodiscard]] keel::StringRef ShortcutKindToBadge(DeckShortcutKind k) noexcept;
[[nodiscard]] guikit::UiVariant ShortcutKindToVariant(DeckShortcutKind k) noexcept;

[[nodiscard]] keel::String JoinVfsPath(keel::StringRef dir, keel::StringRef name);
[[nodiscard]] keel::String ParentVfsPath(keel::StringRef path);
[[nodiscard]] keel::String NormalizeVfsInput(keel::StringRef baseDir, keel::StringRef rawInput);
[[nodiscard]] keel::ArrayRef<keel::StringRef> DefaultCommanderBookmarks() noexcept;

[[nodiscard]] keel::StringRef FormatBytesShort(keel::u64 bytes, char* buf, keel::usize cap) noexcept;
[[nodiscard]] keel::StringRef FormatUptimeShort(keel::u64 ms, char* buf, keel::usize cap) noexcept;
[[nodiscard]] keel::StringRef FormatMtimeUtc(keel::i64 mtimeNs, char* buf, keel::usize cap) noexcept;
[[nodiscard]] keel::u64 MonotonicMsSafe() noexcept;

[[nodiscard]] keel::i32 CompareAsciiIcase(keel::StringRef a, keel::StringRef b) noexcept;
[[nodiscard]] bool StartsWithIcase(keel::StringRef text, keel::StringRef prefix) noexcept;
[[nodiscard]] bool ContainsIcase(keel::StringRef haystack, keel::StringRef needle) noexcept;
[[nodiscard]] bool IsHiddenEntryName(keel::StringRef name) noexcept;
[[nodiscard]] keel::StringRef ClassifyDirEntryKind(const DeckDirEntry& e) noexcept;

void SortDirEntries(
    keel::Array<DeckDirEntry>& entries,
    CommanderSortKey sortKey = CommanderSortKey::Name,
    bool sortAsc = true
) noexcept;
[[nodiscard]] keel::StringRef CommanderSortKeyToCfg(CommanderSortKey k) noexcept;
[[nodiscard]] CommanderSortKey ParseCommanderSortKeyCfg(keel::StringRef s) noexcept;
void ClampHiddenCommanderSortKey(
    bool showDateModified,
    bool showType,
    bool showSize,
    CommanderSortKey& sortKey
) noexcept;
void EnsureCommanderSortColumnVisible(
    CommanderSortKey sortKey,
    bool& showDateModified,
    bool& showType,
    bool& showSize
) noexcept;

[[nodiscard]] keel::StringRef WorkspaceSortKeyToCfg(WorkspaceSortKey k) noexcept;
[[nodiscard]] WorkspaceSortKey ParseWorkspaceSortKeyCfg(keel::StringRef s) noexcept;
void ClampHiddenWorkspaceSortKey(
    bool showType,
    bool showSize,
    bool showBytes,
    WorkspaceSortKey& sortKey
) noexcept;
void EnsureWorkspaceSortColumnVisible(
    WorkspaceSortKey sortKey,
    bool& showType,
    bool& showSize,
    bool& showBytes
) noexcept;
void SortWorkspaceVars(
    keel::Array<DeckWorkspaceVar>& vars,
    WorkspaceSortKey sortKey,
    bool sortAsc
) noexcept;

[[nodiscard]] guikit::SyntaxConfig MakeMSyntaxConfig() noexcept;
[[nodiscard]] keel::Optional<guikit::SyntaxConfig> SyntaxForVfsPath(keel::StringRef vfsPath) noexcept;

[[nodiscard]] keel::Error CopyVfsRecursive(
    IDeckSystemBackend& backend,
    keel::StringRef srcPath,
    keel::StringRef dstPath,
    keel::usize depth = 0u
);
[[nodiscard]] keel::Error RemoveVfsRecursive(
    IDeckSystemBackend& backend,
    keel::StringRef targetPath,
    bool isDir,
    keel::usize depth = 0u
);
[[nodiscard]] keel::Error MoveOrRenameVfs(
    IDeckSystemBackend& backend,
    keel::StringRef srcPath,
    keel::StringRef dstPath,
    bool isDir
);

} // namespace cmdeck::shell
