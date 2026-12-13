// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/sandbox_uninstall_win.h"

#include <windows.h>

#include <algorithm>
#include <optional>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/threading/scoped_blocking_call.h"
#include "base/time/time.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"

namespace nexus {

namespace {

bool PastDeadline(base::TimeTicks deadline) {
  return base::TimeTicks::Now() >= deadline;
}

// What is left of the budget, at least a moment so a free lock is still
// taken.
base::TimeDelta Remaining(base::TimeTicks deadline) {
  return std::max(deadline - base::TimeTicks::Now(), base::Milliseconds(1));
}

// The record waits no longer than this for its own lock at uninstall.
constexpr base::TimeDelta kRecordLockWait = base::Seconds(5);

// Where the recorded folder is now: its recorded path while that still names
// the same folder, else wherever its identity is found on that volume (a
// rename, a move, the recycle bin).
std::optional<base::FilePath> CurrentFolderOf(const PreparedRootEntry& entry) {
  if (base::DirectoryExists(entry.root) &&
      (entry.folder_id.empty() || FolderIdOf(entry.root) == entry.folder_id)) {
    return entry.root;
  }
  if (entry.folder_id.empty()) {
    return std::nullopt;
  }
  return FindFolderById(entry.folder_id, entry.root);
}

}  // namespace

SandboxUninstallResult RemoveSandboxPreparation(
    const ConfinedWorkspaceSettings& settings,
    base::TimeDelta budget) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  SandboxUninstallResult result;
  const base::TimeTicks deadline = base::TimeTicks::Now() + budget;

  PreparedRootRecord record(settings.state_dir);
  std::optional<std::vector<PreparedRootEntry>> entries = record.Read();
  if (!entries) {
    result.record_unreadable = true;
    entries.emplace();
  }

  WorkspacePrepareOptions options;
  options.cancelled = base::BindRepeating(&PastDeadline, deadline);
  for (const PreparedRootEntry& entry : *entries) {
    if (PastDeadline(deadline)) {
      result.timed_out = true;
      break;
    }
    record.set_lock_timeout(std::min(Remaining(deadline), kRecordLockWait));
    const std::optional<base::FilePath> folder = CurrentFolderOf(entry);
    if (!folder) {
      ++result.missing;
      if (!record.Remove(entry.root)) {
        LOG(ERROR) << "Could not drop a missing root from the record.";
      }
      continue;
    }
    const WorkspacePrepareResult revoked = RevokeRecordedRoot(
        entry.root, *folder, settings, options, Remaining(deadline));
    if (revoked.ready() && revoked.reason.empty()) {
      ++result.revoked;
      if (!record.Remove(entry.root)) {
        LOG(ERROR) << "Could not drop a revoked root from the record.";
      }
    } else if (revoked.status == WorkspacePrepareStatus::kCancelled) {
      result.timed_out = true;
      LOG(ERROR) << "Uninstall revoke budget ran out in " << folder->value();
      break;
    } else if (revoked.reason == "lock-unavailable" &&
               revoked.system_error == WAIT_TIMEOUT) {
      // The wait was the whole remaining budget.
      result.timed_out = true;
      LOG(ERROR) << "Uninstall revoke budget ran out waiting for "
                 << folder->value();
      break;
    } else {
      ++result.failed;
      LOG(ERROR) << "Uninstall could not revoke " << folder->value() << ": "
                 << revoked.reason << " " << revoked.system_error;
    }
  }

  result.temp = RemoveAbandonedSessionTempDirs(settings.temp_root);
  result.local_low_cleared =
      ClearLocalLowDeny(settings, std::min(Remaining(deadline), kRecordLockWait));
  if (!result.local_low_cleared) {
    LOG(ERROR) << "Uninstall could not take the fence entry off LocalLow.";
  }

  const bool roots_left = result.record_unreadable || result.failed > 0 ||
                          result.timed_out;
  if (!roots_left) {
    result.state_removed = base::DeletePathRecursively(settings.state_dir);
  }
  VLOG(1) << "Sandbox uninstall: revoked " << result.revoked << ", missing "
          << result.missing << ", failed " << result.failed << ", timed out "
          << result.timed_out << ", temp removed " << result.temp.removed;
  return result;
}

}  // namespace nexus
