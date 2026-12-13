// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SESSION_TEMP_DIR_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SESSION_TEMP_DIR_H_

#include <cstddef>
#include <optional>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// Every private temp directory is named with this prefix, directly below
// the temp root.
inline constexpr base::FilePath::StringViewType kSessionTempDirPrefix =
    FILE_PATH_LITERAL("velloc-sbx-");

struct CreatedSessionTempDir;

// Contract: one session's private temp directory, freshly and randomly
// named, prepared by the platform's backend on its own (F-44). `Create`
// and `Release` block; call them only from a sequence that may block.
// While the object lives it holds a lock on a marker file next to the
// directory; `RemoveAbandonedSessionTempDirs` leaves a directory alone for
// as long as its marker is locked. Destroying the object without `Release`
// leaves the directory behind for that sweep.
class SessionTempDir {
 public:
  // Creates and prepares a new directory below `settings.temp_root`.
  // Security: fails with reason "temp-root-inside-workspace", creating
  // nothing, when `workspace` equals or holds the temp root.
  static CreatedSessionTempDir Create(const ConfinedWorkspaceSettings& settings,
                                      const base::FilePath& workspace);

  SessionTempDir(SessionTempDir&&);
  SessionTempDir& operator=(SessionTempDir&&);
  SessionTempDir(const SessionTempDir&) = delete;
  SessionTempDir& operator=(const SessionTempDir&) = delete;
  ~SessionTempDir();

  const base::FilePath& path() const { return path_; }
  // What the backend prepared, for the confined launch.
  const scoped_refptr<PreparedWriteRoot>& write_root() const {
    return write_root_;
  }

  // Revokes the preparation and deletes the directory with its contents.
  // The object is spent afterwards. Reason "temp-dir-not-removed" when
  // something in it could not be deleted; the next sweep tries again.
  WorkspacePrepareResult Release(const ConfinedWorkspaceSettings& settings);

 private:
  SessionTempDir(base::FilePath path,
                 scoped_refptr<PreparedWriteRoot> write_root,
                 base::File marker);

  base::FilePath path_;
  scoped_refptr<PreparedWriteRoot> write_root_;
  base::File marker_;
};

struct CreatedSessionTempDir {
  CreatedSessionTempDir();
  CreatedSessionTempDir(CreatedSessionTempDir&&);
  CreatedSessionTempDir& operator=(CreatedSessionTempDir&&);
  ~CreatedSessionTempDir();

  WorkspacePrepareResult result;
  // Set when `result.ready()`.
  std::optional<SessionTempDir> dir;
};

struct TempSweepResult {
  size_t removed = 0;
  size_t in_use = 0;
  size_t failed = 0;
};

// Deletes the private temp directories below `temp_root` whose owner is
// gone: a process that exited, or an object destroyed without `Release`.
// Only directories carrying `kSessionTempDirPrefix` are considered.
// Blocking; meant to run once at start.
TempSweepResult RemoveAbandonedSessionTempDirs(const base::FilePath& temp_root);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SESSION_TEMP_DIR_H_
