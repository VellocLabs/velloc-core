// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/workspace_grant_win.h"

#include <utility>

#include "base/files/file_util.h"
#include "base/location.h"
#include "base/threading/scoped_blocking_call.h"
#include "custom_browser/common/nexus_runtime_paths.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

namespace nexus {

namespace {

// Resolves the workspace and its capability into `grant`. False, with the
// failing status in `grant->outcome`, when there is nothing to edit.
bool ResolveWorkspace(const base::FilePath& workspace, WorkspaceGrant* grant) {
  DWORD error = ERROR_SUCCESS;
  std::optional<base::FilePath> root = ResolveGrantDirectory(workspace, &error);
  if (!root) {
    grant->outcome.status = GrantStatus::kNotADirectory;
    grant->outcome.win32_error = error;
    return false;
  }
  grant->root = *root;
  grant->capability = WorkspaceCapabilitySid(*root);
  if (!grant->capability) {
    grant->outcome.status = GrantStatus::kApplyFailed;
    grant->outcome.win32_error = ERROR_INVALID_SID;
    return false;
  }
  return true;
}

}  // namespace

GrantEnvironment::GrantEnvironment() = default;
GrantEnvironment::GrantEnvironment(const GrantEnvironment&) = default;
GrantEnvironment& GrantEnvironment::operator=(const GrantEnvironment&) =
    default;
GrantEnvironment::~GrantEnvironment() = default;

// static
GrantEnvironment GrantEnvironment::ForCurrentUser() {
  GrantEnvironment environment;
  environment.lock_dir = custom_browser::GetNexusRuntimeDir()
                             .Append(FILE_PATH_LITERAL("sandbox"))
                             .Append(FILE_PATH_LITERAL("locks"));
  base::GetTempDir(&environment.temp_root);
  environment.root_rules = GrantRootRules::ForCurrentUser();
  return environment;
}

GrantOptions GrantEnvironment::MakeOptions(
    GrantProgressCallback progress) const {
  GrantOptions options;
  options.lock_dir = lock_dir;
  options.lock_timeout = lock_timeout;
  options.progress = std::move(progress);
  options.shape = shape;
  return options;
}

WorkspaceGrant::WorkspaceGrant() = default;
WorkspaceGrant::WorkspaceGrant(WorkspaceGrant&&) = default;
WorkspaceGrant& WorkspaceGrant::operator=(WorkspaceGrant&&) = default;
WorkspaceGrant::~WorkspaceGrant() = default;

WorkspaceGrant GrantWorkspaceWrite(const base::FilePath& workspace,
                                   const GrantEnvironment& environment,
                                   GrantProgressCallback progress,
                                   base::RepeatingCallback<bool()> cancelled) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  WorkspaceGrant grant;
  if (!ResolveWorkspace(workspace, &grant)) {
    return grant;
  }
  if (JudgeGrantRoot(grant.root, environment.root_rules) !=
      GrantRootVerdict::kAcceptable) {
    grant.outcome.status = GrantStatus::kRootTooWide;
    return grant;
  }
  DWORD ignored = ERROR_SUCCESS;
  const base::FilePath temp_root =
      ResolveGrantDirectory(environment.temp_root, &ignored)
          .value_or(environment.temp_root);
  if (GrantPathEqualsOrContains(grant.root, temp_root)) {
    grant.outcome.status = GrantStatus::kTempRootInWorkspace;
    return grant;
  }
  GrantOptions options = environment.MakeOptions(std::move(progress));
  options.cancelled = std::move(cancelled);
  grant.outcome = GrantWriteCapability(grant.root, *grant.capability, options);
  return grant;
}

WorkspaceGrant RevokeWorkspaceWrite(
    const base::FilePath& workspace,
    const GrantEnvironment& environment,
    GrantProgressCallback progress,
    base::RepeatingCallback<bool()> cancelled) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  WorkspaceGrant grant;
  if (!ResolveWorkspace(workspace, &grant)) {
    return grant;
  }
  GrantOptions options = environment.MakeOptions(std::move(progress));
  options.cancelled = std::move(cancelled);
  grant.outcome = RevokeWriteCapability(grant.root, *grant.capability, options);
  return grant;
}

}  // namespace nexus
