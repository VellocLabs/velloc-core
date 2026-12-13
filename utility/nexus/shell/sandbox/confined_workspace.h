// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_

#include <cstdint>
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

  // `~/.velloc/sandbox` and the user's temp directory.
  static ConfinedWorkspaceSettings ForCurrentUser();

  base::FilePath state_dir;
  base::FilePath temp_root;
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

// True when `workspace` is prepared. Blocking; reads, never writes.
bool IsWorkspacePrepared(const base::FilePath& workspace);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_H_
