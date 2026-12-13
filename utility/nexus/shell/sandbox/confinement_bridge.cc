// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confinement_bridge.h"

#include <cstdint>
#include <string>
#include <utility>

#include "base/logging.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/time/time.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"
#endif

namespace nexus {

namespace {

constexpr char kNoBackendReason[] = "no-backend-for-platform";
#if BUILDFLAG(IS_WIN)
constexpr int64_t kCancelledSystemError = ERROR_CANCELLED;
// How long the undo of a cancelled prepare waits for another editor of the
// root; the root stays busy meanwhile.
constexpr base::TimeDelta kUndoLockTimeout = base::Minutes(1);
#else
constexpr int64_t kCancelledSystemError = 0;
#endif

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
  backend.id = info.id;
  backend.levels = {ConfinementLevel::kWorkspaceWrite};
  backend.confines_writes = true;
  backend.preparation = "persistent";
  // (F-44)
  backend.shapes = {ConfinementShapeId(ConfinementShape::kFence),
                    ConfinementShapeId(ConfinementShape::kRelaxed),
                    ConfinementShapeId(ConfinementShape::kStrict)};
  backend.default_shape = ConfinementShapeId(kDefaultConfinementShape);
  backend.options = {"deny-local-low"};
  backend.gaps_by_shape = {
      {"fence",
       {"shared-low-trust-folders", "hard-links",
        "edited-permissions-close-workspace"}},
      {"relaxed",
       {"other-prepared-workspaces", "shared-low-trust-folders",
        "hard-links"}},
      {"strict", {"hard-links"}},
  };
  backend.model_notes_by_shape = {
      {"fence", {}},
      {"relaxed", {}},
      {"strict",
       {"piped-child-processes-fail", "no-system-management-queries"}},
  };
  backend.gaps = backend.gaps_by_shape[backend.default_shape];
  backend.model_notes = backend.model_notes_by_shape[backend.default_shape];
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
    ConfinementShape shape,
    bool deny_local_low,
    const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
    const base::RepeatingCallback<bool()>& cancelled) {
  WorkspacePrepareOptions options;
  options.progress = progress;
  options.cancelled = cancelled;
  options.shape = shape;
  options.deny_local_low = deny_local_low;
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

BridgePrepareOutcome UndoCancelledPrepareForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    BridgePrepareOutcome prepared) {
#if BUILDFLAG(IS_WIN)
  const WorkspacePrepareResult undone =
      UndoWorkspacePrepare(workspace, settings, kUndoLockTimeout);
  if (!undone.ready()) {
    LOG(ERROR) << "Could not undo a cancelled workspace preparation: "
               << undone.reason;
  }
#endif
  prepared.ready = false;
  prepared.reason = "cancelled";
  prepared.system_error = kCancelledSystemError;
  return prepared;
}

WorkspaceReadiness ReadinessForBridge(
    const base::FilePath& workspace,
    ConfinementShape shape,
    const ConfinedWorkspaceSettings& settings) {
  WorkspaceReadiness readiness =
      ReadWorkspaceReadiness(workspace, shape, settings);
  // The next prepare repairs it; until then confined writes there fail.
  if (readiness.reason == "acl-reordered") {
    LOG(WARNING) << "A prepared workspace's permissions were reordered.";
  }
  return readiness;
}

}  // namespace nexus
