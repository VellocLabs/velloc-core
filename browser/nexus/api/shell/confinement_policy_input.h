#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_CONFINEMENT_POLICY_INPUT_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_CONFINEMENT_POLICY_INPUT_H_

#include <optional>
#include <string>
#include <string_view>

#include "base/values.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"

namespace nexus {

// The `confinement` input of exec.bash, exec.powerShell and shell.spawn
// (F-44), read into the policy the shell service is handed.
struct ConfinementPolicyInput {
  // False: the input is malformed and the call must be refused; `error`
  // says what is wrong.
  bool ok = false;
  // Null with `ok`: level "none", the call is not confined.
  mojom::ConfinementPolicyPtr policy;
  std::string error;
};

// The wire ids of a confinement shape: "fence", "relaxed", "strict".
std::optional<mojom::ConfinementShape> ConfinementShapeFromId(
    std::string_view id);
const char* ConfinementShapeWireId(mojom::ConfinementShape shape);

// Contract: `input` is `{ level, workspace_root, session_id, shape? }`.
//  - `level`: "none", "read-only" or "workspace-write".
//  - `workspace_root`: an absolute path; required unless the level is "none".
//  - `session_id`: non-empty, at most 256 bytes; required unless the level
//    is "none".
//  - `shape`: a shape id; omitted means "fence".
// Security: the input comes from the guest. Anything else, an unknown key
// included, is refused rather than run with a weaker policy or with none.
ConfinementPolicyInput ReadConfinementPolicyInput(const base::DictValue& input);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_CONFINEMENT_POLICY_INPUT_H_
