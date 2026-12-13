// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confinement_bridge.h"

#include <utility>

#include "build/build_config.h"

namespace nexus {

namespace {

// The neutral id of the only backend built so far. The backend's own
// internal id is a diagnostic and does not cross the bridge.
constexpr char kWindowsBackendId[] = "windows-native";
constexpr char kNoBackendReason[] = "no-backend-for-platform";

BridgePrepareOutcome ToBridgeOutcome(WorkspacePrepareResult result) {
  BridgePrepareOutcome outcome;
  outcome.ready = result.ready();
  outcome.reason = std::move(result.reason);
  outcome.system_error = result.system_error;
  outcome.changed = result.changed;
  outcome.objects_done = result.objects_done;
  outcome.objects_failed = result.objects_failed;
  outcome.failed_objects = std::move(result.failed_objects);
  return outcome;
}

}  // namespace

BridgeConfinementBackend::BridgeConfinementBackend() = default;
BridgeConfinementBackend::BridgeConfinementBackend(
    const BridgeConfinementBackend&) = default;
BridgeConfinementBackend& BridgeConfinementBackend::operator=(
    const BridgeConfinementBackend&) = default;
BridgeConfinementBackend::~BridgeConfinementBackend() = default;

BridgePrepareOutcome::BridgePrepareOutcome() = default;
BridgePrepareOutcome::BridgePrepareOutcome(const BridgePrepareOutcome&) =
    default;
BridgePrepareOutcome& BridgePrepareOutcome::operator=(
    const BridgePrepareOutcome&) = default;
BridgePrepareOutcome::~BridgePrepareOutcome() = default;

BridgeConfinementBackend DescribeBridgeBackend() {
  const ConfinementBackendInfo info = DescribeConfinementBackend();

  BridgeConfinementBackend backend;
  backend.available = info.available;
  backend.unsupported_shells = info.unconfinable_shells;
  backend.enforcement =
      info.enforcement == ConfinementEnforcement::kFull ? "full" : "partial";
  if (!info.available) {
    backend.id = "none";
    backend.unavailable_reason = kNoBackendReason;
    return backend;
  }

#if BUILDFLAG(IS_WIN)
  backend.id = kWindowsBackendId;
  backend.levels = {ConfinementLevel::kWorkspaceWrite};
  backend.confines_writes = true;
  backend.preparation = "persistent";
  // (F-44)
  backend.gaps = {"other-prepared-workspaces", "shared-low-trust-folders",
                  "hard-links"};
  backend.denial_signatures = {
      "Access is denied",
      "Access to the path … is denied",
      "spawn EPERM",
      "EPERM: operation not permitted",
      "EACCES: permission denied",
      "Permission denied$",
      "[Errno 13] Permission denied",
      "UnauthorizedAccessException",
  };
  backend.temp_variables = {"TMP", "TEMP"};
#else
  // A backend for another platform would fill these in; none is built.
  backend.id = "none";
  backend.unavailable_reason = kNoBackendReason;
  backend.available = false;
#endif
  return backend;
}

BridgePrepareOutcome PrepareWorkspaceForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
    const base::RepeatingCallback<bool()>& cancelled) {
  WorkspacePrepareOptions options;
  options.progress = progress;
  options.cancelled = cancelled;
  return ToBridgeOutcome(PrepareWorkspace(workspace, settings, options));
}

BridgePrepareOutcome RevokeWorkspaceForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
    const base::RepeatingCallback<bool()>& cancelled) {
  WorkspacePrepareOptions options;
  options.progress = progress;
  options.cancelled = cancelled;
  return ToBridgeOutcome(RevokeWorkspace(workspace, settings, options));
}

bool IsWorkspacePreparedForBridge(const base::FilePath& workspace) {
  return IsWorkspacePrepared(workspace);
}

}  // namespace nexus
