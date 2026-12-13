// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/installer/uninstall_data.h"

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "custom_browser/common/nexus_runtime_paths.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/sandbox_uninstall_win.h"

namespace custom_browser::installer {

bool DeleteNexusRuntimeData() {
  const base::FilePath dir = GetNexusRuntimeDir();
  if (dir.empty()) {
    LOG(ERROR) << "No home directory; leaving the Nexus runtime data alone.";
    return false;
  }

  // base::DeletePathRecursively never traverses a link
  // (base::features::kPreventReparsePointTraversal, enabled by default): a
  // junction, inside ~/.velloc or ~/.velloc itself, goes as a link and its
  // target stays. uninstall_data_unittest.cc pins both cases.
  VLOG(1) << "Deleting the Nexus runtime data " << dir.value();
  if (!base::DeletePathRecursively(dir)) {
    LOG(ERROR) << "Failed to delete " << dir.value();
    return false;
  }
  return true;
}

bool RemoveShellSandboxPreparation() {
  if (GetNexusRuntimeDir().empty()) {
    LOG(ERROR) << "No home directory; no sandbox record to read.";
    return false;
  }
  const nexus::SandboxUninstallResult result = nexus::RemoveSandboxPreparation(
      nexus::ConfinedWorkspaceSettings::ForCurrentUser());
  if (!result.state_removed) {
    LOG(ERROR) << "Sandbox preparation left behind: " << result.failed
               << " failed, timed out " << result.timed_out
               << ", record unreadable " << result.record_unreadable;
  }
  return result.state_removed;
}

}  // namespace custom_browser::installer
