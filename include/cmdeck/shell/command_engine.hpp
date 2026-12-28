#pragma once

#include "cmdeck/abi/prelude.h"
#include "keel/string.h"

namespace cmdeck {
class DeviceManager;
} // namespace cmdeck

namespace cmdeck::shell {

struct ShellExecResult {
    bool ok = true;
    bool request_reboot = false;
    bool request_reboot_host = false;
    bool request_poweroff = false;
    bool request_clear = false;
    String output{};
};

// Unified OS command interpreter shared by TTY1 (FramebufferConsole),
// the graphical Command Deck shell, and remote `cmdeck_ctl exec`.
[[nodiscard]] ShellExecResult execute_shell_command(DeviceManager* dm, StringRef cmdline);

} // namespace cmdeck::shell
