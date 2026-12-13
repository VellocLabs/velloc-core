// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_PREPARED_ROOT_RECORD_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_PREPARED_ROOT_RECORD_WIN_H_

#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/time/time.h"

namespace nexus {

struct PreparedRootEntry {
  bool operator==(const PreparedRootEntry&) const = default;

  // The resolved root as preparation saw it; its capability derives from it.
  base::FilePath root;
  // `FolderIdOf(root)` when it was recorded, empty when unknown. Finds the
  // folder again after a rename or a move on the same volume.
  std::string folder_id;
};

// The volume and file identity of `directory`, as text; empty when it cannot
// be read. Blocking.
std::string FolderIdOf(const base::FilePath& directory);

// The resolved path of the directory whose identity is `folder_id`, looked
// up on the volume that holds `hint`; nullopt when there is none. Blocking.
std::optional<base::FilePath> FindFolderById(const std::string& folder_id,
                                             const base::FilePath& hint);

// Contract: the list of workspace roots preparation may have changed, kept
// in `<state_dir>/prepared-roots`: one line per root, its resolved path and
// its folder identity, tab-separated, UTF-8. Uninstall revokes every root on
// it (F-44). Every method blocks; call them only where blocking is allowed.
// Edits are serialized across threads and processes by the `GrantPathLock`
// of the record file, in `<state_dir>/locks`, and replace the file whole.
// Paths compare as `FoldGrantPath` folds them.
// Security: `state_dir` must not be writable by a confined child; preparation
// refuses a workspace that equals or holds it. A forged line is harmless to
// uninstall, since a revoke removes only entries preparation itself wrote.
class PreparedRootRecord {
 public:
  explicit PreparedRootRecord(const base::FilePath& state_dir);
  PreparedRootRecord(const PreparedRootRecord&) = delete;
  PreparedRootRecord& operator=(const PreparedRootRecord&) = delete;
  ~PreparedRootRecord();

  // The record file below `state_dir`.
  static base::FilePath FileFor(const base::FilePath& state_dir);

  // Adds `root` with its folder identity unless it is listed already (a
  // listed root takes the identity it has now); `added` says whether it was
  // new. False when the record could not be locked, read or written.
  [[nodiscard]] bool Add(const base::FilePath& root, bool* added);

  // Removes `root`. True when it is not listed afterwards.
  [[nodiscard]] bool Remove(const base::FilePath& root);

  // The listed roots, oldest first; empty when there is no record. nullopt
  // when the record exists but cannot be read.
  std::optional<std::vector<PreparedRootEntry>> Read() const;

  // How long an edit waits for another holder of the record's lock.
  void set_lock_timeout(base::TimeDelta timeout) { lock_timeout_ = timeout; }

 private:
  // Runs `edit` on the listed roots under the lock and writes the result
  // when `edit` returns true.
  template <typename Edit>
  bool Update(Edit edit);

  const base::FilePath state_dir_;
  base::TimeDelta lock_timeout_ = base::Seconds(30);
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_PREPARED_ROOT_RECORD_WIN_H_
