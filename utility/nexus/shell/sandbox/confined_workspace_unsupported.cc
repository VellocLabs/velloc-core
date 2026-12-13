// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_backend.h"

namespace nexus {

namespace {

WorkspacePrepareResult Unavailable() {
  WorkspacePrepareResult result;
  result.status = WorkspacePrepareStatus::kUnavailable;
  result.reason = "unavailable";
  return result;
}

}  // namespace

WorkspacePrepareResult PrepareWorkspace(const base::FilePath&,
                                        const ConfinedWorkspaceSettings&,
                                        const WorkspacePrepareOptions&) {
  return Unavailable();
}

WorkspacePrepareResult RevokeWorkspace(const base::FilePath&,
                                       const ConfinedWorkspaceSettings&,
                                       const WorkspacePrepareOptions&) {
  return Unavailable();
}

WorkspaceReadiness ReadWorkspaceReadiness(const base::FilePath&,
                                          ConfinementShape,
                                          const ConfinedWorkspaceSettings&) {
  WorkspaceReadiness readiness;
  readiness.reason = "not-prepared";
  return readiness;
}

bool IsWorkspacePrepared(const base::FilePath&, ConfinementShape) {
  return false;
}

WorkspacePrepareResult PrepareSessionTempRoot(
    const base::FilePath&,
    const ConfinedWorkspaceSettings&) {
  return Unavailable();
}

WorkspacePrepareResult RevokeSessionTempRoot(
    const base::FilePath&,
    const PreparedWriteRoot*,
    const ConfinedWorkspaceSettings&) {
  return Unavailable();
}

}  // namespace nexus
