#include "custom_browser/browser/nexus/api/shell/confinement_policy_input.h"

#include <optional>
#include <string_view>
#include <utility>

#include "base/files/file_path.h"
#include "base/strings/strcat.h"

namespace nexus {

namespace {

constexpr char kLevelKey[] = "level";
constexpr char kRootKey[] = "workspace_root";
constexpr char kSessionKey[] = "session_id";
constexpr char kShapeKey[] = "shape";
// Longer than any id the guest mints; the service keeps a record per id.
constexpr size_t kMaxSessionIdBytes = 256;

std::optional<mojom::ConfinementLevel> LevelFromName(std::string_view name) {
  if (name == "none") {
    return mojom::ConfinementLevel::kNone;
  }
  if (name == "read-only") {
    return mojom::ConfinementLevel::kReadOnly;
  }
  if (name == "workspace-write") {
    return mojom::ConfinementLevel::kWorkspaceWrite;
  }
  return std::nullopt;
}

ConfinementPolicyInput Refuse(std::string error) {
  ConfinementPolicyInput out;
  out.error = std::move(error);
  return out;
}

}  // namespace

std::optional<mojom::ConfinementShape> ConfinementShapeFromId(
    std::string_view id) {
  if (id == "fence") {
    return mojom::ConfinementShape::kFence;
  }
  if (id == "relaxed") {
    return mojom::ConfinementShape::kRelaxed;
  }
  if (id == "strict") {
    return mojom::ConfinementShape::kStrict;
  }
  return std::nullopt;
}

const char* ConfinementShapeWireId(mojom::ConfinementShape shape) {
  switch (shape) {
    case mojom::ConfinementShape::kFence:
      return "fence";
    case mojom::ConfinementShape::kRelaxed:
      return "relaxed";
    case mojom::ConfinementShape::kStrict:
      return "strict";
  }
  return "fence";
}

ConfinementPolicyInput ReadConfinementPolicyInput(
    const base::DictValue& input) {
  for (const auto [key, value] : input) {
    if (key != kLevelKey && key != kRootKey && key != kSessionKey &&
        key != kShapeKey) {
      return Refuse(base::StrCat({"confinement has no field '", key, "'"}));
    }
    if (!value.is_string()) {
      return Refuse(base::StrCat({"confinement.", key, " must be a string"}));
    }
  }
  const std::string* level_name = input.FindString(kLevelKey);
  const std::optional<mojom::ConfinementLevel> level =
      level_name ? LevelFromName(*level_name) : std::nullopt;
  if (!level) {
    return Refuse(
        "confinement.level must be none, read-only or workspace-write");
  }
  ConfinementPolicyInput out;
  if (*level == mojom::ConfinementLevel::kNone) {
    out.ok = true;
    return out;
  }
  const std::string* root = input.FindString(kRootKey);
  const base::FilePath root_path =
      root ? base::FilePath::FromUTF8Unsafe(*root) : base::FilePath();
  if (root_path.empty() || !root_path.IsAbsolute() ||
      root_path.ReferencesParent()) {
    return Refuse(
        "confinement.workspace_root must be an absolute path without '..'");
  }
  const std::string* session_id = input.FindString(kSessionKey);
  if (!session_id || session_id->empty() ||
      session_id->size() > kMaxSessionIdBytes) {
    return Refuse(
        "confinement.session_id must be a non-empty string of at most 256 "
        "bytes");
  }
  std::optional<mojom::ConfinementShape> shape =
      mojom::ConfinementShape::kFence;
  if (const std::string* shape_id = input.FindString(kShapeKey)) {
    shape = ConfinementShapeFromId(*shape_id);
    if (!shape) {
      // Never downgraded to another shape (F-44).
      return Refuse("confinement.shape must be fence, relaxed or strict");
    }
  }
  out.policy = mojom::ConfinementPolicy::New();
  out.policy->level = *level;
  out.policy->workspace_root = root_path;
  out.policy->session_id = *session_id;
  out.policy->shape = *shape;
  out.ok = true;
  return out;
}

}  // namespace nexus
