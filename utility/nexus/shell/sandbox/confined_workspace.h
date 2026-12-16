// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"

namespace nexus {

// What a backend prepared on one root, for a confined launch to use. Opaque
// here; only the platform's backend and launcher look inside (F-44).
class PreparedWriteRoot : public base::RefCountedThreadSafe<PreparedWriteRoot> {
 public:
  PreparedWriteRoot(const PreparedWriteRoot&) = delete;
  PreparedWriteRoot& operator=(const PreparedWriteRoot&) = delete;

 protected:
  PreparedWriteRoot();
  virtual ~PreparedWriteRoot();

 private:
  friend class base::RefCountedThreadSafe<PreparedWriteRoot>;
};

// How a workspace-write call is confined, as the runtime picks it per call
// (F-44). A backend maps each to its own mechanism; one with a single
// mechanism treats them alike.
enum class ConfinementShape {
  // Each prepared root admits its own call and no other one.
  kFence,
  // Every prepared root is writable to every call.
  kRelaxed,
  // Like the fence, at the cost of named pipes.
  kStrict,
};

inline constexpr ConfinementShape kDefaultConfinementShape =
    ConfinementShape::kFence;

// The id of a shape on the bridge: "fence", "relaxed" or "strict".
const char* ConfinementShapeId(ConfinementShape shape);

enum class WorkspacePrepareStatus {
  kReady,
  // See `WorkspacePrepareResult::reason`.
  kFailed,
  // A volume root, a directory holding the user's home, or part of the
  // system tree. Nothing was changed.
  kTooWide,
  // This platform has no confinement backend.
  kUnavailable,
  // `WorkspacePrepareOptions::cancelled` answered true. A later prepare
  // starts over.
  kCancelled,
};

// Where preparation keeps its own state, and where private temp directories
// are made.
struct ConfinedWorkspaceSettings {
  ConfinedWorkspaceSettings();
  ConfinedWorkspaceSettings(const ConfinedWorkspaceSettings&);
  ConfinedWorkspaceSettings& operator=(const ConfinedWorkspaceSettings&);
  ~ConfinedWorkspaceSettings();

  // `~/.velloc/sandbox`, the user's temp directory and, on Windows, the
  // user's `AppData\LocalLow`.
  static ConfinedWorkspaceSettings ForCurrentUser();

  // Replaces `ForCurrentUser`'s `state_dir` in this process; nullopt restores
  // the user's own. Call on the main thread before any service reads it.
  static void SetStateDirForTesting(std::optional<base::FilePath> dir);

  base::FilePath state_dir;
  base::FilePath temp_root;
  // Where `WorkspacePrepareOptions::deny_local_low` applies; empty where the
  // platform has no such folder.
  base::FilePath local_low_dir;
};

struct WorkspacePrepareOptions {
  WorkspacePrepareOptions();
  WorkspacePrepareOptions(const WorkspacePrepareOptions&);
  WorkspacePrepareOptions& operator=(const WorkspacePrepareOptions&);
  ~WorkspacePrepareOptions();

  // Called as objects of the tree are done; `failed` of them could not be
  // changed. A backend that has to walk the tree twice counts on past the
  // number of objects.
  base::RepeatingCallback<void(uint64_t done, uint64_t failed)> progress;
  // Asked between objects; true stops the work.
  base::RepeatingCallback<bool()> cancelled;
  // The shape the workspace is prepared for. A workspace prepared for
  // another shape is switched in the same walk.
  ConfinementShape shape = kDefaultConfinementShape;
  // With `kFence` only: also close `local_low_dir` to fenced calls; false
  // opens it again. Other shapes leave it as it is.
  bool deny_local_low = false;
};

struct WorkspacePrepareResult {
  WorkspacePrepareResult();
  WorkspacePrepareResult(WorkspacePrepareResult&&);
  WorkspacePrepareResult& operator=(WorkspacePrepareResult&&);
  ~WorkspacePrepareResult();

  bool ready() const { return status == WorkspacePrepareStatus::kReady; }

  WorkspacePrepareStatus status = WorkspacePrepareStatus::kFailed;
  // A stable id for a failure, or "partial" for a ready root some objects
  // below which were left unchanged. Empty otherwise.
  std::string reason;
  // The platform's error code behind `reason`, 0 when there is none.
  int64_t system_error = 0;
  // False when the root was already prepared and nothing was written.
  bool changed = false;
  // The resolved root; empty when it could not be resolved.
  base::FilePath root;
  // Set when ready.
  scoped_refptr<PreparedWriteRoot> write_root;
  uint64_t objects_done = 0;
  uint64_t objects_failed = 0;
  // The first objects that could not be changed.
  std::vector<base::FilePath> failed_objects;
};

// Contract: prepares `workspace` so that a confined child may write inside
// it, for good: a later call finds it prepared and returns at once. A
// backend with no persistent step (Linux, macOS) returns kReady at once.
// Blocking, in proportion to the size of the tree: call it only from a
// sequence that may block.
// Security: refuses, before any change, a root that is too wide and one that
// equals or holds `settings.temp_root`.
WorkspacePrepareResult PrepareWorkspace(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options);

// Undoes `PrepareWorkspace`. Same contract.
WorkspacePrepareResult RevokeWorkspace(
    const base::FilePath& workspace,
    const ConfinedWorkspaceSettings& settings,
    const WorkspacePrepareOptions& options);

// What a workspace is prepared for now.
struct WorkspaceReadiness {
  WorkspaceReadiness();
  WorkspaceReadiness(WorkspaceReadiness&&);
  WorkspaceReadiness& operator=(WorkspaceReadiness&&);
  ~WorkspaceReadiness();

  // Prepared for the shape asked about.
  bool prepared = false;
  // Empty when prepared; else "not-prepared", "acl-reordered" (what
  // preparation wrote was moved by another tool) or
  // "workspace-shape-mismatch" (prepared for another shape). A prepare for
  // the asked shape repairs any of them.
  std::string reason;
  // The shapes a call may use on the workspace now.
  std::vector<ConfinementShape> prepared_shapes;
  // `local_low_dir` is closed to fenced calls now.
  bool deny_local_low = false;
};

// Contract: reads, never writes. Blocking.
WorkspaceReadiness ReadWorkspaceReadiness(
    const base::FilePath& workspace,
    ConfinementShape shape,
    const ConfinedWorkspaceSettings& settings);

// True when `workspace` is prepared for `shape`. Blocking; reads only.
bool IsWorkspacePrepared(const base::FilePath& workspace,
                         ConfinementShape shape = kDefaultConfinementShape);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_
