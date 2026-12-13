// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_WORKSPACE_GRANT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_WORKSPACE_GRANT_WIN_H_

#include <optional>

#include "base/files/file_path.h"
#include "base/time/time.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"

namespace nexus {

// Where grants keep their state and what they measure a workspace against.
struct GrantEnvironment {
  GrantEnvironment();
  GrantEnvironment(const GrantEnvironment&);
  GrantEnvironment& operator=(const GrantEnvironment&);
  ~GrantEnvironment();

  // Lock files under the runtime data directory, the user's temp directory,
  // the rules of `GrantRootRules::ForCurrentUser`, the fence layout.
  static GrantEnvironment ForCurrentUser();

  GrantOptions MakeOptions(GrantProgressCallback progress) const;

  base::FilePath lock_dir;
  // Private temp directories are created directly below this directory.
  base::FilePath temp_root;
  GrantRootRules root_rules;
  base::TimeDelta lock_timeout = base::Minutes(10);
  // The layout grants write; callers set it from the call's shape.
  GrantShape shape = GrantShape::kFence;
};

struct WorkspaceGrant {
  WorkspaceGrant();
  WorkspaceGrant(WorkspaceGrant&&);
  WorkspaceGrant& operator=(WorkspaceGrant&&);
  ~WorkspaceGrant();

  GrantOutcome outcome;
  // The resolved workspace directory; empty when it could not be resolved.
  base::FilePath root;
  // The workspace's write capability; set whenever `root` is.
  std::optional<base::win::Sid> capability;
};

// Contract: grants the workspace its own write capability for good, so that
// later calls find the entries and return at once. Blocking, see `GrantWriteCapability`. `workspace` may be any
// spelling of an existing directory.
// Security: refuses, before any edit, a workspace that is too wide
// (`JudgeGrantRoot`) and one that equals or holds `environment.temp_root`,
// since the private temp directories below it would inherit the workspace
// capability.
WorkspaceGrant GrantWorkspaceWrite(
    const base::FilePath& workspace,
    const GrantEnvironment& environment,
    GrantProgressCallback progress,
    base::RepeatingCallback<bool()> cancelled = {});

// Takes the workspace capability off `workspace` again. Same contract.
WorkspaceGrant RevokeWorkspaceWrite(
    const base::FilePath& workspace,
    const GrantEnvironment& environment,
    GrantProgressCallback progress,
    base::RepeatingCallback<bool()> cancelled = {});

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_WORKSPACE_GRANT_WIN_H_
