// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_

#include "base/time/time.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// The write capability a prepared root was opened to; the confined token
// carries it. Null for a null `write_root`.
// Contract: on Windows every `PreparedWriteRoot` is made by this backend.
const base::win::Sid* WriteCapabilityOf(const PreparedWriteRoot* write_root);

// Takes the capability of `recorded_root`, a root as `PreparedRootRecord`
// lists it, off `directory`, where that folder is now. Waits at most
// `lock_timeout` for another editor of `directory`. Leaves the record to the
// caller. Otherwise the contract of `RevokeWorkspace`.
WorkspacePrepareResult RevokeRecordedRoot(
    const base::FilePath& recorded_root,
    const base::FilePath& directory,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options,
    base::TimeDelta lock_timeout);

// Undoes a prepare of `workspace` that wrote and was then cancelled: the
// contract of `RevokeWorkspace`, waiting at most `lock_timeout` for another
// editor, never asking to stop. When the revoke fails, the label comes off
// the root alone, so the root no longer counts as prepared; the record keeps
// it for uninstall.
WorkspacePrepareResult UndoWorkspacePrepare(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    base::TimeDelta lock_timeout);

// Takes the fence marker's deny entry off `settings.local_low_dir` and the
// objects below it, if it is there. True when none is left; an empty
// `local_low_dir` has nothing to take. Waits at most `lock_timeout`.
bool ClearLocalLowDeny(const ConfinedWorkspaceSettings& settings,
                       base::TimeDelta lock_timeout);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_
