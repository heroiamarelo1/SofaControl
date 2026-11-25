#pragma once

// Launch programs as the normal desktop user, even when SofaControl itself runs
// elevated. Games and launchers (Steam especially) misbehave when started as admin.

#include <string>

namespace ShellLaunch {

// Asks Explorer to run `file` (exe, document, folder or URL) on our behalf, so the
// new process gets Explorer's (non-elevated) token. Falls back to a plain
// ShellExecute when Explorer is not available. Returns true on success.
bool LaunchAsDesktopUser(const std::wstring& file,
                         const std::wstring& args = {},
                         const std::wstring& workingDir = {});

}  // namespace ShellLaunch
