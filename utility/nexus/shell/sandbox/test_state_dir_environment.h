// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_TEST_STATE_DIR_ENVIRONMENT_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_TEST_STATE_DIR_ENVIRONMENT_H_

#include "base/files/file_path.h"

namespace nexus {

// The state directory `ConfinedWorkspaceSettings::ForCurrentUser` returns in
// a test binary that links this environment: below a temporary directory
// made for the run, never the user's own `~/.velloc/sandbox`.
base::FilePath TestStateDir();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_TEST_STATE_DIR_ENVIRONMENT_H_
