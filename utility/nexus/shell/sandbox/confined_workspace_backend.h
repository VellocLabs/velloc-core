// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_BACKEND_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_BACKEND_H_

#include "base/files/file_path.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// What each platform's backend does to one private temp directory. The
// directory exists and is the caller's own; the rules around it are the
// caller's. Blocking.
WorkspacePrepareResult PrepareSessionTempRoot(
    const base::FilePath& dir,
    const ConfinedWorkspaceSettings& settings);

WorkspacePrepareResult RevokeSessionTempRoot(
    const base::FilePath& dir,
    const PreparedWriteRoot* write_root,
    const ConfinedWorkspaceSettings& settings);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_BACKEND_H_
