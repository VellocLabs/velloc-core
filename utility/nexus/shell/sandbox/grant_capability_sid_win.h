// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_CAPABILITY_SID_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_CAPABILITY_SID_WIN_H_

#include <windows.h>

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"

namespace nexus {

// The write capability of a workspace: a SID computed from the folded path
// alone, so every process and every run names the same workspace the same
// way. Contract: `canonical_workspace` is the resolved directory path; an
// unresolved alias of the same directory yields a different SID.
// Security: the SID is not a secret. It carries authority only through the
// access entries that name it and the tokens built with it.
std::optional<base::win::Sid> WorkspaceCapabilitySid(
    const base::FilePath& canonical_workspace);

// The write capability of one private temp directory. Computed the same way
// from the directory path, in a separate domain: no path yields the same SID
// from both functions.
std::optional<base::win::Sid> TempCapabilitySid(const base::FilePath& temp_dir);

// True when `sid` has the shape either function above produces.
bool IsWriteCapabilitySid(PSID sid);

// The fence marker: one fixed SID on the restricting list of every fenced
// token, and the trustee of the deny entry that follows a root's own allow
// entry (F-44). It is not a write capability.
// Security: like a capability SID it is not a secret; it only ever denies.
const base::win::Sid& FenceMarkerSid();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_CAPABILITY_SID_WIN_H_
