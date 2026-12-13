// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

#include "base/files/file_util.h"
#include "custom_browser/common/nexus_runtime_paths.h"

namespace nexus {

PreparedWriteRoot::PreparedWriteRoot() = default;
PreparedWriteRoot::~PreparedWriteRoot() = default;

ConfinedWorkspaceSettings::ConfinedWorkspaceSettings() = default;
ConfinedWorkspaceSettings::ConfinedWorkspaceSettings(
    const ConfinedWorkspaceSettings&) = default;
ConfinedWorkspaceSettings& ConfinedWorkspaceSettings::operator=(
    const ConfinedWorkspaceSettings&) = default;
ConfinedWorkspaceSettings::~ConfinedWorkspaceSettings() = default;

// static
ConfinedWorkspaceSettings ConfinedWorkspaceSettings::ForCurrentUser() {
  ConfinedWorkspaceSettings settings;
  settings.state_dir =
      custom_browser::GetNexusRuntimeDir().Append(FILE_PATH_LITERAL("sandbox"));
  base::GetTempDir(&settings.temp_root);
  return settings;
}

WorkspacePrepareOptions::WorkspacePrepareOptions() = default;
WorkspacePrepareOptions::WorkspacePrepareOptions(
    const WorkspacePrepareOptions&) = default;
WorkspacePrepareOptions& WorkspacePrepareOptions::operator=(
    const WorkspacePrepareOptions&) = default;
WorkspacePrepareOptions::~WorkspacePrepareOptions() = default;

WorkspacePrepareResult::WorkspacePrepareResult() = default;
WorkspacePrepareResult::WorkspacePrepareResult(WorkspacePrepareResult&&) =
    default;
WorkspacePrepareResult& WorkspacePrepareResult::operator=(
    WorkspacePrepareResult&&) = default;
WorkspacePrepareResult::~WorkspacePrepareResult() = default;

}  // namespace nexus
