// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

#include <optional>
#include <utility>

#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "custom_browser/common/nexus_runtime_paths.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

#include "base/win/scoped_co_mem.h"
#endif

namespace nexus {

namespace {

std::optional<base::FilePath>& StateDirOverride() {
  static base::NoDestructor<std::optional<base::FilePath>> dir;
  return *dir;
}

base::FilePath LocalLowDir() {
#if BUILDFLAG(IS_WIN)
  base::win::ScopedCoMem<wchar_t> path;
  if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, 0, nullptr,
                                       &path))) {
    return base::FilePath(path.get());
  }
#endif
  return base::FilePath();
}

}  // namespace

const char* ConfinementShapeId(ConfinementShape shape) {
  switch (shape) {
    case ConfinementShape::kFence:
      return "fence";
    case ConfinementShape::kRelaxed:
      return "relaxed";
    case ConfinementShape::kStrict:
      return "strict";
  }
  return "fence";
}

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
      StateDirOverride().has_value()
          ? *StateDirOverride()
          : custom_browser::GetNexusRuntimeDir().Append(
                FILE_PATH_LITERAL("sandbox"));
  base::GetTempDir(&settings.temp_root);
  settings.local_low_dir = LocalLowDir();
  return settings;
}

// static
void ConfinedWorkspaceSettings::SetStateDirForTesting(
    std::optional<base::FilePath> dir) {
  StateDirOverride() = std::move(dir);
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

WorkspaceReadiness::WorkspaceReadiness() = default;
WorkspaceReadiness::WorkspaceReadiness(WorkspaceReadiness&&) = default;
WorkspaceReadiness& WorkspaceReadiness::operator=(WorkspaceReadiness&&) =
    default;
WorkspaceReadiness::~WorkspaceReadiness() = default;

}  // namespace nexus
