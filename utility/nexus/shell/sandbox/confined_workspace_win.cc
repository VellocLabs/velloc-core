// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"

#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/threading/scoped_blocking_call.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_backend.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"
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
  const GrantEnvironment environment = EnvironmentFor(settings);
  ProgressCount count;
  GrantOptions grant_options = OptionsFor(environment, options, &count);
  WorkspaceGrant grant =
      GrantWorkspaceWrite(workspace, environment, grant_options.progress,
                          grant_options.cancelled);
  return ToResult(std::move(grant.outcome), grant.root, grant.capability,
                  /*keep_write_root=*/true);
}

WorkspacePrepareResult RevokeWorkspace(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options) {
  const GrantEnvironment environment = EnvironmentFor(settings);
  ProgressCount count;
  GrantOptions grant_options = OptionsFor(environment, options, &count);
  WorkspaceGrant grant =
      RevokeWorkspaceWrite(workspace, environment, grant_options.progress,
                           grant_options.cancelled);
  return ToResult(std::move(grant.outcome), grant.root, grant.capability,
                  /*keep_write_root=*/false);
}

bool IsWorkspacePrepared(const base::FilePath& workspace) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  DWORD error = ERROR_SUCCESS;
  const std::optional<base::FilePath> root =
      ResolveGrantDirectory(workspace, &error);
  if (!root) {
    return false;
  }
  const std::optional<base::win::Sid> sid = WorkspaceCapabilitySid(*root);
  if (!sid) {
    return false;
  }
  const std::optional<GrantPresence> presence = ReadGrantPresence(*root, *sid);
  return presence && presence->complete();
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

}  // namespace nexus
