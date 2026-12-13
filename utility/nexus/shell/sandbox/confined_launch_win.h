// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_WIN_H_

#include <windows.h>

#include <string>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/process/process.h"
#include "base/win/scoped_handle.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"

namespace nexus {

// The Windows backend's part of a `ConfinedLaunch`: the token the child
// runs under.
scoped_refptr<const ConfinedLaunchState> MakeConfinedLaunchState(
    scoped_refptr<ConfinedToken> token);

// The token `launch` was prepared with, or null when it carries none.
scoped_refptr<ConfinedToken> ConfinedTokenOf(const ConfinedLaunch& launch);

// A job object that kills every process in it when its last handle closes.
// Invalid on failure, with the Win32 last error set.
base::win::ScopedHandle CreateConfinedChildJob();

// Launches a windowless child under `token` whose std handles are the three
// given ones (F-44).
//
// Contract: the child inherits those three handles and no other. `env` is
// its whole environment unless `inherit_environment`, which passes this
// process's own. The child is created suspended, placed in `job` and only
// then resumed, so nothing it starts can outlive the job. Blocking.
//
// Security: the child never runs outside `token` or outside `job`. On any
// failure a child that was created is terminated before its first
// instruction, an invalid Process is returned and `*win32_error` (optional)
// holds the code.
base::Process LaunchConfinedStdioChild(const ConfinedToken& token,
                                       std::wstring command_line,
                                       const base::FilePath& cwd,
                                       const base::EnvironmentMap& env,
                                       bool inherit_environment,
                                       HANDLE stdin_handle,
                                       HANDLE stdout_handle,
                                       HANDLE stderr_handle,
                                       HANDLE job,
                                       DWORD* win32_error = nullptr);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_WIN_H_
