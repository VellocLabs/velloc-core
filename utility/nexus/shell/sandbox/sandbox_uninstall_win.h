// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_UNINSTALL_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_UNINSTALL_WIN_H_

#include <cstddef>

#include "base/time/time.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/session_temp_dir.h"

namespace nexus {

// How long uninstall spends revoking recorded roots, all of them together.
// A tree of a million objects takes about a minute.
inline constexpr base::TimeDelta kUninstallRevokeBudget = base::Minutes(3);

struct SandboxUninstallResult {
  // Recorded roots whose preparation was removed.
  size_t revoked = 0;
  // Recorded roots found nowhere any more; nothing to undo.
  size_t missing = 0;
  // Recorded roots a revoke could not finish; they stay on the record.
  size_t failed = 0;
  // The budget ran out; the roots not reached stay on the record.
  bool timed_out = false;
  // The record exists but could not be read; no root was revoked.
  bool record_unreadable = false;
  TempSweepResult temp;
  // `settings.state_dir` was deleted: the record and every lock file.
  bool state_removed = false;
  // The fence marker's deny entry is off `settings.local_low_dir`, or was
  // never there.
  bool local_low_cleared = false;
};

// Contract: undoes what preparation left on disk for the current user
// (F-44): revokes every recorded root as `RevokeWorkspace` does, following
// a folder renamed or moved on its volume, deletes the private temp
// directories no live session holds, takes the deny-local-low entry off
// `settings.local_low_dir`, then deletes `settings.state_dir` when
// no recorded root is left. A root found nowhere is skipped. Revokes stop once `budget` has passed; a root stopped part way
// may keep the label on objects the walk had not reached. Never fails as a
// whole: the result says what was left. Blocking; meant for the uninstaller.
SandboxUninstallResult RemoveSandboxPreparation(
    const ConfinedWorkspaceSettings& settings,
    base::TimeDelta budget = kUninstallRevokeBudget);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SANDBOX_UNINSTALL_WIN_H_
