# cmdeck/shell

Graphical and console shell for the **cmdeck** minimal bare-metal OS, combining a **[`guikit`](https://github.com/guikit)** immediate-mode Command Deck on `TTY2`, an interactive `FramebufferConsole` text shell on `TTY1` (`Ctrl+Alt+F1` / `Ctrl+Alt+F2`), and a multiplexed `:7777` JSON-RPC & atomic OTA server.

## SAST Tools

[![PVS-Studio](https://img.shields.io/badge/PVS--Studio-SAST%20Verified-01a8e5?style=for-the-badge)](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source)

[PVS-Studio](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) - static code analyzer for Enterprise (C, C++, C#, Go, and Java) and Web (JS and TS) development.

## Highlights

- **Dual-TTY Experience (`TTY1` ↔ `TTY2`)**: Seamless switching via `Ctrl+Alt+F1`/`F2` with cursor suppression, input isolation, live `console_log` streaming, line editing, command history (`Up`/`Down`), `Ctrl+L`, `Ctrl+C`, and forced full redraw on return to the GUI deck.
- **Command & M Console Engine (`*.drv` / `*.app` / `*.m`)**: Interactive [`numkit`](https://github.com/numkit) `m_lang` terminal (`m>`) with command-style OS/VFS builtins (`pwd`, `cd`, `ls`, `cat`, `uname`, `mem`, `disks`, `lspci`, `lsusb`, `lsdrv`, `loaddrv`, `ps`, `run`, `dmesg`, `reboot`, `poweroff`), live Workspace inspector, and 2D/3D `guikit::plot` Figures.
- **Write-Combining Presenter (`BareWcPresenter`)**: Dirty-rect framebuffer presenter with optional Highway SIMD row conversion and non-destructive software/hardware cursor support.
- **Remote JSON-RPC & Atomic OTA (`:7777`)**: Multi-client TCP JSON-RPC 2.0 + UDP discovery (`CMDECK_DISCOVER_V1` / `GUIKIT_DISCOVER_V1`), `hw.*` (including `hw.all`), `fs.*`, `drv.*`, `shell.exec`, UI automation forwarding, and multi-arch atomic EFI deployment (`DeployEfiAtomic`: `.NEW` → `sync_storage()` → read-back `CRC32` → `.BAK` rotation → atomic `rename` with rollback).

## License

BSD Zero Clause License (`0BSD`). See [LICENSE](LICENSE) for details.
