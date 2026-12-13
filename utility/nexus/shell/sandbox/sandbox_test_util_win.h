// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_TEST_UTIL_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_TEST_UTIL_WIN_H_

#include <string>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"

namespace nexus::sandbox_test {

// %SystemRoot%\System32\<name>.
base::FilePath System32Path(const std::string& name);

// A request that runs `script` through `cmd.exe /d /s /c "<script>"` in
// `cwd`, with a 15 s timeout and an environment holding SystemRoot only.
ChildProcessRequest CmdRequest(const base::FilePath& cwd,
                               const std::wstring& script);

// Which `ConfinedTokenShape` a test token takes.
enum class Shape { kStrict, kStrictWithUser, kLowIntegrityOnly, kFence };

// A confined token of `shape` for `level`, or null with a test failure
// recorded.
scoped_refptr<ConfinedToken> MakeToken(
    ConfinementLevel level,
    const base::win::Sid* workspace_sid = nullptr,
    const base::win::Sid* temp_sid = nullptr,
    Shape shape = Shape::kStrict);

// A confined launch carried out with `token`. A null token makes one no
// backend can launch.
ConfinedLaunch Confine(scoped_refptr<ConfinedToken> token);

// Gives a scratch directory what a write grant for `capability` consists of:
// an inherited allow entry for it, a deny of FILE_DELETE_CHILD for Everyone
// inherited by directories, and an inherited Low no-write-up label. False,
// with the Win32 last error set, when a step fails.
[[nodiscard]] bool GrantScratchDirectory(const base::FilePath& dir,
                                         const base::win::Sid& capability);

// Lets Everyone modify a scratch directory, with no label change.
[[nodiscard]] bool LetEveryoneModify(const base::FilePath& dir);

}  // namespace nexus::sandbox_test

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_TEST_UTIL_WIN_H_
