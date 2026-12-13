// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINEMENT_BRIDGE_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINEMENT_BRIDGE_H_

#include <cstdint>
#include <string>
#include <map>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// The backend description the bridge reports (F-44 R5), in neutral terms:
// no platform mechanism appears here (F-44 R2). Ids, never prose (R7).
struct BridgeConfinementBackend {
  BridgeConfinementBackend();
  BridgeConfinementBackend(const BridgeConfinementBackend&);
  BridgeConfinementBackend& operator=(const BridgeConfinementBackend&);
  ~BridgeConfinementBackend();

  std::string id;
  bool available = false;
  // Set only when `available` is false.
  std::string unavailable_reason;
  std::vector<ConfinementLevel> levels;
  std::vector<std::string> unsupported_shells;
  // "full" or "partial".
  std::string enforcement;
  bool confines_writes = false;
  bool confines_reads = false;
  bool confines_network = false;
  // "persistent" or "instant".
  std::string preparation;
  // The default shape's; per shape in `gaps_by_shape`.
  std::vector<std::string> gaps;
  std::vector<std::string> denial_signatures;
  // The default shape's; per shape in `model_notes_by_shape`.
  std::vector<std::string> model_notes;
  std::vector<std::string> temp_variables;
  // Shape ids a call or a prepare may name, and the one used when none is
  // named. Empty on a backend that has none to choose from.
  std::vector<std::string> shapes;
  std::string default_shape;
  // Option ids a prepare may name.
  std::vector<std::string> options;
  std::map<std::string, std::vector<std::string>> gaps_by_shape;
  std::map<std::string, std::vector<std::string>> model_notes_by_shape;
};

// Contract: answers on every platform. A platform with no backend reports
// `available` false with the reason id "no-backend-for-platform" (R6).
BridgeConfinementBackend DescribeBridgeBackend();

// The outcome of one prepare or revoke, as the bridge reports it.
struct BridgePrepareOutcome {
  BridgePrepareOutcome();
  BridgePrepareOutcome(const BridgePrepareOutcome&);
  BridgePrepareOutcome& operator=(const BridgePrepareOutcome&);
  ~BridgePrepareOutcome();

  bool ready = false;
  std::string reason;
  int64_t system_error = 0;
  bool changed = false;
  uint64_t objects_done = 0;
  uint64_t objects_failed = 0;
  std::vector<base::FilePath> failed_objects;
};

// Contract: both run the backend's whole operation and block for its
// duration; call them only from a sequence that may block. `progress` is
// called as objects are done, `cancelled` is asked between objects.
// `shape` and `deny_local_low` as in `WorkspacePrepareOptions`.
BridgePrepareOutcome PrepareWorkspaceForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    ConfinementShape shape,
    bool deny_local_low,
    const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
    const base::RepeatingCallback<bool()>& cancelled);

BridgePrepareOutcome RevokeWorkspaceForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const base::RepeatingCallback<void(uint64_t, uint64_t)>& progress,
    const base::RepeatingCallback<bool()>& cancelled);

// Takes back a prepare that wrote and was then cancelled: revokes
// `workspace` and answers `prepared` as cancelled (F-44 R39). A revoke that
// fails is logged and leaves the root no longer counted as prepared; the
// answer is cancelled all the same.
// Contract: blocks for the revoke's duration; never asks to stop.
BridgePrepareOutcome UndoCancelledPrepareForBridge(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    BridgePrepareOutcome prepared);

// Contract: blocks; reads only. A workspace that was prepared and has since
// been edited by another tool is logged.
WorkspaceReadiness ReadinessForBridge(const base::FilePath& workspace,
                                      ConfinementShape shape,
                                      const ConfinedWorkspaceSettings& settings);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINEMENT_BRIDGE_H_
