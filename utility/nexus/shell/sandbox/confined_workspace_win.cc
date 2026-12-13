// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/threading/scoped_blocking_call.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_backend.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/workspace_grant_win.h"

namespace nexus {

namespace {

class WindowsWriteRoot final : public PreparedWriteRoot {
 public:
  explicit WindowsWriteRoot(base::win::Sid capability)
      : capability_(std::move(capability)) {}

  const base::win::Sid& capability() const { return capability_; }

 private:
  ~WindowsWriteRoot() override = default;

  const base::win::Sid capability_;
};

const char* ReasonFor(GrantStatus status) {
  switch (status) {
    case GrantStatus::kOk:
      return "";
    case GrantStatus::kPartiallyApplied:
      return "partial";
    case GrantStatus::kNotADirectory:
      return "not-a-directory";
    case GrantStatus::kRootTooWide:
      return "too-wide";
    case GrantStatus::kTempRootInWorkspace:
      return "temp-root-inside-workspace";
    case GrantStatus::kUnsupportedDescriptor:
      return "unsupported-descriptor";
    case GrantStatus::kOwnerRightsMissing:
      return "owner-rights-missing";
    case GrantStatus::kOwnerRepairFailed:
      return "owner-repair-failed";
    case GrantStatus::kLockUnavailable:
      return "lock-unavailable";
    case GrantStatus::kReadFailed:
      return "read-failed";
    case GrantStatus::kApplyFailed:
      return "apply-failed";
    case GrantStatus::kTempDirUnavailable:
      return "temp-dir-unavailable";
    case GrantStatus::kTempDirNotRemoved:
      return "temp-dir-not-removed";
    case GrantStatus::kCancelled:
      return "cancelled";
  }
  return "failed";
}

WorkspacePrepareStatus StatusFor(GrantStatus status) {
  switch (status) {
    case GrantStatus::kOk:
    case GrantStatus::kPartiallyApplied:
      return WorkspacePrepareStatus::kReady;
    case GrantStatus::kRootTooWide:
      return WorkspacePrepareStatus::kTooWide;
    case GrantStatus::kCancelled:
      return WorkspacePrepareStatus::kCancelled;
    default:
      return WorkspacePrepareStatus::kFailed;
  }
}

// Relaxed and strict share one layout: the strict token passes the
// capability's entry, the relaxed one needs only the label.
GrantShape LayoutFor(ConfinementShape shape) {
  return shape == ConfinementShape::kFence ? GrantShape::kFence
                                           : GrantShape::kPlain;
}

GrantEnvironment EnvironmentFor(const ConfinedWorkspaceSettings& settings) {
  GrantEnvironment environment = GrantEnvironment::ForCurrentUser();
  environment.lock_dir = settings.state_dir.Append(FILE_PATH_LITERAL("locks"));
  environment.temp_root = settings.temp_root;
  return environment;
}

struct ProgressCount {
  uint64_t done = 0;
  uint64_t failed = 0;
};

GrantOptions OptionsFor(const GrantEnvironment& environment,
                        const WorkspacePrepareOptions& options,
                        ProgressCount* count) {
  GrantOptions grant = environment.MakeOptions(GrantProgressCallback());
  if (options.progress) {
    grant.progress = base::BindRepeating(
        [](ProgressCount* count,
           const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
           const base::FilePath&, DWORD error) {
          ++count->done;
          if (error != ERROR_SUCCESS) {
            ++count->failed;
          }
          progress.Run(count->done, count->failed);
        },
        base::Unretained(count), options.progress);
  }
  grant.cancelled = options.cancelled;
  return grant;
}

WorkspacePrepareResult ToResult(GrantOutcome outcome,
                                base::FilePath root,
                                const std::optional<base::win::Sid>& sid,
                                bool keep_write_root) {
  WorkspacePrepareResult result;
  result.status = StatusFor(outcome.status);
  result.reason = ReasonFor(outcome.status);
  result.system_error = outcome.win32_error;
  result.changed = outcome.wrote;
  result.root = std::move(root);
  result.objects_done = outcome.objects_visited;
  result.objects_failed = outcome.objects_failed;
  for (GrantFailedObject& failed : outcome.failed_objects) {
    result.failed_objects.push_back(std::move(failed.path));
  }
  if (keep_write_root && result.ready() && sid) {
    result.write_root = base::MakeRefCounted<WindowsWriteRoot>(sid->Clone());
  }
  return result;
}

// True when `workspace` is listed with a folder identity that still names a
// folder, renamed or moved: its line is what lets uninstall find it.
bool FolderLivesOn(const PreparedRootRecord& record,
                   const base::FilePath& workspace) {
  const std::optional<std::vector<PreparedRootEntry>> entries = record.Read();
  if (!entries) {
    return true;
  }
  const base::FilePath::StringType folded = FoldGrantPath(workspace);
  for (const PreparedRootEntry& entry : *entries) {
    if (FoldGrantPath(entry.root) == folded && !entry.folder_id.empty() &&
        FindFolderById(entry.folder_id, entry.root)) {
      return true;
    }
  }
  return false;
}

// A refusal made before any grant: nothing was written.
WorkspacePrepareResult Refusal(const char* reason, const base::FilePath& root) {
  WorkspacePrepareResult result;
  result.status = WorkspacePrepareStatus::kFailed;
  result.reason = reason;
  result.root = root;
  return result;
}

}  // namespace

const base::win::Sid* WriteCapabilityOf(const PreparedWriteRoot* write_root) {
  return write_root
             ? &static_cast<const WindowsWriteRoot*>(write_root)->capability()
             : nullptr;
}

WorkspacePrepareResult PrepareWorkspace(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  // The root goes on the record before anything is written, so that an
  // uninstall finds every root a grant may have reached.
  const GrantEnvironment environment = EnvironmentFor(settings);
  PreparedRootRecord record(settings.state_dir);
  bool recorded = false;
  DWORD error = ERROR_SUCCESS;
  const std::optional<base::FilePath> root =
      ResolveGrantDirectory(workspace, &error);
  // A root the grant refuses outright is left to report its own status.
  if (root && JudgeGrantRoot(*root, environment.root_rules) ==
                  GrantRootVerdict::kAcceptable) {
    // Security: a confined child must not reach the record or the locks.
    const base::FilePath state_dir =
        ResolveGrantDirectory(settings.state_dir, &error)
            .value_or(settings.state_dir);
    if (GrantPathEqualsOrContains(*root, state_dir)) {
      return Refusal("state-dir-inside-workspace", *root);
    }
    if (!record.Add(*root, &recorded)) {
      return Refusal("record-unavailable", *root);
    }
    // The LocalLow toggle follows a fenced prepare, both ways. It goes
    // first, so a failure or a cancel leaves the root as it was.
    if (options.shape == ConfinementShape::kFence &&
        !settings.local_low_dir.empty() &&
        (options.deny_local_low ||
         HasFenceMarkerDeny(settings.local_low_dir))) {
      GrantOptions local_low = environment.MakeOptions({});
      local_low.cancelled = options.cancelled;
      const GrantOutcome denied = SetFenceMarkerDeny(
          settings.local_low_dir, options.deny_local_low, local_low);
      if (!denied.ok() && denied.status != GrantStatus::kPartiallyApplied) {
        WorkspacePrepareResult result = Refusal(
            denied.status == GrantStatus::kCancelled ? "cancelled"
                                                     : "local-low-deny-failed",
            *root);
        if (denied.status == GrantStatus::kCancelled) {
          result.status = WorkspacePrepareStatus::kCancelled;
        }
        result.system_error = denied.win32_error;
        return result;
      }
    }
  }
  ProgressCount count;
  GrantEnvironment shaped = environment;
  shaped.shape = LayoutFor(options.shape);
  GrantOptions grant_options = OptionsFor(shaped, options, &count);
  WorkspaceGrant grant =
      GrantWorkspaceWrite(workspace, shaped, grant_options.progress,
                          grant_options.cancelled);
  const bool touched =
      grant.outcome.wrote ||
      StatusFor(grant.outcome.status) == WorkspacePrepareStatus::kReady;
  bool ignored = false;
  if (recorded && !touched && !record.Remove(*root)) {
    LOG(ERROR) << "Could not drop an unprepared root from the record.";
  }
  // Listed again: a revoke of the same root may have dropped the line while
  // this grant waited for the directory.
  if (root && touched && !grant.root.empty() &&
      !record.Add(grant.root, &ignored)) {
    LOG(ERROR) << "Could not keep a prepared root on the record.";
  }
  return ToResult(std::move(grant.outcome), grant.root, grant.capability,
                  /*keep_write_root=*/true);
}

namespace {

WorkspacePrepareResult RevokeWorkspaceIn(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const GrantEnvironment& environment,
    const WorkspacePrepareOptions& options) {
  ProgressCount count;
  GrantOptions grant_options = OptionsFor(environment, options, &count);
  WorkspaceGrant grant =
      RevokeWorkspaceWrite(workspace, environment, grant_options.progress,
                           grant_options.cancelled);
  PreparedRootRecord record(settings.state_dir);
  if (grant.outcome.ok()) {
    if (!record.Remove(grant.root)) {
      LOG(ERROR) << "Could not drop a revoked root from the record.";
    }
    // A prepare of the same root may have run between the walk and the edit.
    bool ignored = false;
    const std::optional<GrantPresence> presence =
        grant.capability ? ReadGrantPresence(grant.root, *grant.capability)
                         : std::nullopt;
    if (presence && presence->allow_entry &&
        !record.Add(grant.root, &ignored)) {
      LOG(ERROR) << "Could not keep a prepared root on the record.";
    }
  } else if (grant.outcome.status == GrantStatus::kNotADirectory &&
             !FolderLivesOn(record, workspace) && !record.Remove(workspace)) {
    LOG(ERROR) << "Could not drop a vanished root from the record.";
  }
  return ToResult(std::move(grant.outcome), grant.root, grant.capability,
                  /*keep_write_root=*/false);
}

}  // namespace

WorkspacePrepareResult RevokeWorkspace(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options) {
  return RevokeWorkspaceIn(workspace, settings, EnvironmentFor(settings),
                           options);
}

WorkspacePrepareResult UndoWorkspacePrepare(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    base::TimeDelta lock_timeout) {
  GrantEnvironment environment = EnvironmentFor(settings);
  environment.lock_timeout = lock_timeout;
  WorkspacePrepareResult undone = RevokeWorkspaceIn(
      workspace, settings, environment, WorkspacePrepareOptions());
  if (!undone.ready()) {
    DWORD error = ERROR_SUCCESS;
    const std::optional<base::FilePath> root =
        ResolveGrantDirectory(workspace, &error);
    if (root) {
      ClearGrantRootLabel(*root);
    }
  }
  return undone;
}

WorkspacePrepareResult RevokeRecordedRoot(
    const base::FilePath& recorded_root,
    const base::FilePath& directory,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options,
    base::TimeDelta lock_timeout) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  DWORD error = ERROR_SUCCESS;
  const std::optional<base::FilePath> resolved =
      ResolveGrantDirectory(directory, &error);
  const std::optional<base::win::Sid> sid =
      WorkspaceCapabilitySid(recorded_root);
  GrantOutcome outcome;
  if (!resolved) {
    outcome.status = GrantStatus::kNotADirectory;
    outcome.win32_error = error;
    return ToResult(std::move(outcome), base::FilePath(), std::nullopt, false);
  }
  if (!sid) {
    outcome.status = GrantStatus::kApplyFailed;
    outcome.win32_error = ERROR_INVALID_SID;
    return ToResult(std::move(outcome), *resolved, std::nullopt, false);
  }
  GrantEnvironment environment = EnvironmentFor(settings);
  environment.lock_timeout = lock_timeout;
  ProgressCount count;
  const GrantOptions grant_options = OptionsFor(environment, options, &count);
  outcome = RevokeWriteCapability(*resolved, *sid, grant_options);
  return ToResult(std::move(outcome), *resolved, std::nullopt, false);
}

WorkspaceReadiness ReadWorkspaceReadiness(
    const base::FilePath& workspace,
    ConfinementShape shape,
    const ConfinedWorkspaceSettings& settings) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  WorkspaceReadiness readiness;
  readiness.reason = "not-prepared";
  readiness.deny_local_low = !settings.local_low_dir.empty() &&
                             HasFenceMarkerDeny(settings.local_low_dir);
  DWORD error = ERROR_SUCCESS;
  const std::optional<base::FilePath> root =
      ResolveGrantDirectory(workspace, &error);
  const std::optional<base::win::Sid> sid =
      root ? WorkspaceCapabilitySid(*root) : std::nullopt;
  const std::optional<GrantPresence> presence =
      sid ? ReadGrantPresence(*root, *sid) : std::nullopt;
  if (!presence || !presence->complete()) {
    return readiness;
  }
  if (presence->CompleteFor(GrantShape::kFence)) {
    readiness.prepared_shapes = {ConfinementShape::kFence};
  } else if (presence->CompleteFor(GrantShape::kPlain)) {
    readiness.prepared_shapes = {ConfinementShape::kRelaxed,
                                 ConfinementShape::kStrict};
  }
  readiness.prepared = std::ranges::contains(readiness.prepared_shapes, shape);
  if (readiness.prepared) {
    readiness.reason.clear();
  } else if (presence->fence_deny && readiness.prepared_shapes.empty()) {
    // The fence entries are there, out of place.
    readiness.reason = "acl-reordered";
  } else if (!readiness.prepared_shapes.empty()) {
    readiness.reason = "workspace-shape-mismatch";
  }
  return readiness;
}

bool IsWorkspacePrepared(const base::FilePath& workspace,
                         ConfinementShape shape) {
  return ReadWorkspaceReadiness(workspace, shape, ConfinedWorkspaceSettings())
      .prepared;
}

WorkspacePrepareResult PrepareSessionTempRoot(
    const base::FilePath& dir,
    const ConfinedWorkspaceSettings& settings) {
  const std::optional<base::win::Sid> sid = TempCapabilitySid(dir);
  if (!sid) {
    GrantOutcome invalid;
    invalid.status = GrantStatus::kApplyFailed;
    invalid.win32_error = ERROR_INVALID_SID;
    return ToResult(std::move(invalid), dir, sid, false);
  }
  // Always the fence layout: its own entry comes first, so a strict token
  // passes it too, and the label admits a relaxed one.
  const GrantEnvironment environment = EnvironmentFor(settings);
  return ToResult(GrantWriteCapability(dir, *sid, environment.MakeOptions({})),
                  dir, sid, /*keep_write_root=*/true);
}

WorkspacePrepareResult RevokeSessionTempRoot(
    const base::FilePath& dir,
    const PreparedWriteRoot* write_root,
    const ConfinedWorkspaceSettings& settings) {
  const base::win::Sid* sid = WriteCapabilityOf(write_root);
  if (!sid) {
    return ToResult(GrantOutcome(), dir, std::nullopt, false);
  }
  const GrantEnvironment environment = EnvironmentFor(settings);
  return ToResult(
      RevokeWriteCapability(dir, *sid, environment.MakeOptions({})), dir,
      std::nullopt, false);
}

bool ClearLocalLowDeny(const ConfinedWorkspaceSettings& settings,
                       base::TimeDelta lock_timeout) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  if (settings.local_low_dir.empty() ||
      !HasFenceMarkerDeny(settings.local_low_dir)) {
    return true;
  }
  GrantOptions options = EnvironmentFor(settings).MakeOptions({});
  options.lock_timeout = lock_timeout;
  const GrantOutcome cleared =
      SetFenceMarkerDeny(settings.local_low_dir, /*present=*/false, options);
  return cleared.ok() && !HasFenceMarkerDeny(settings.local_low_dir);
}

}  // namespace nexus
