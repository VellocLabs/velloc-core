// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_ACL_GRANT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_ACL_GRANT_WIN_H_

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/time/time.h"
#include "base/win/sid.h"

namespace nexus {

// What the capability entry allows on a granted tree: create, write, rename
// and delete. It never allows changing the descriptor or the owner.
inline constexpr DWORD kWriteGrantAccessMask =
    FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
    FILE_WRITE_ATTRIBUTES | SYNCHRONIZE | DELETE | FILE_DELETE_CHILD;

// What the fence's deny entry refuses a token carrying the fence marker:
// every write the capability entry allows, and changing the descriptor or
// the owner. SYNCHRONIZE stays out, so the entry never touches a read.
inline constexpr DWORD kFenceDenyAccessMask =
    (kWriteGrantAccessMask & ~static_cast<DWORD>(SYNCHRONIZE)) | WRITE_DAC |
    WRITE_OWNER;

// What the fence's OWNER RIGHTS entry gives the owner: what an owner has
// without one. Security: with the entry present the owner's rights come from
// the access list in order, so the marker's deny before it also refuses a
// fenced token the owner's implicit WRITE_DAC; without it a fenced child
// could rewrite another root's list and take the fence down.
inline constexpr DWORD kOwnerRightsAccessMask = READ_CONTROL | WRITE_DAC;

// The layout of the entries a grant writes (F-44).
enum class GrantShape {
  // The delete guard first, the capability's allow entry behind the explicit
  // entries already there. The layout of the relaxed and the strict shapes.
  kPlain,
  // At the very front, in this order: the capability's allow entry, the
  // deny of `kFenceDenyAccessMask` for `FenceMarkerSid()`, the OWNER RIGHTS
  // entry, the delete guard. A token carrying the marker writes only the
  // roots whose own allow entry it passes before the deny.
  kFence,
};

// At most this many failed objects are listed in a `GrantOutcome`; the count
// keeps running past it.
inline constexpr size_t kMaxListedGrantFailures = 64;

enum class GrantStatus {
  kOk,
  // The descriptor of the directory itself was edited; one or more objects
  // below it were not. See `failed_objects`.
  kPartiallyApplied,
  // Missing, or not a directory.
  kNotADirectory,
  // A volume root, a directory holding the user profile, or part of the
  // system tree. Nothing was edited.
  kRootTooWide,
  // The workspace equals or holds the temp root. Nothing was edited.
  kTempRootInWorkspace,
  // The directory has no access list to merge into.
  kUnsupportedDescriptor,
  // The caller may not set the label, and giving the owner full control
  // would not change that: the caller is not the owner, or the owner already
  // has that entry.
  kOwnerRightsMissing,
  // The caller owns the directory, but giving the owner full control failed.
  kOwnerRepairFailed,
  // Another editor held the directory for the whole lock timeout.
  kLockUnavailable,
  kReadFailed,
  kApplyFailed,
  // A private temp directory could not be created.
  kTempDirUnavailable,
  // A private temp directory could not be removed.
  kTempDirNotRemoved,
  // `GrantOptions::cancelled` answered true during the walk. After a grant
  // the directory no longer carries the label, so a later grant walks the
  // tree again; a stopped revoke may leave objects below it unchanged.
  kCancelled,
};

struct GrantFailedObject {
  base::FilePath path;
  DWORD error = ERROR_SUCCESS;
};

struct GrantOutcome {
  GrantOutcome();
  GrantOutcome(GrantOutcome&&);
  GrantOutcome& operator=(GrantOutcome&&);
  ~GrantOutcome();

  bool ok() const { return status == GrantStatus::kOk; }

  GrantStatus status = GrantStatus::kOk;
  // The Win32 code behind a failing status.
  DWORD win32_error = ERROR_SUCCESS;
  // False when the descriptor already had the requested shape and nothing
  // was written.
  bool wrote = false;
  // True when the owner was given a full-control entry so that the label
  // could be set on the directory or below it. The entry stays after a
  // revoke.
  bool owner_entry_added = false;
  // Objects the edit reached, the directory itself included.
  uint64_t objects_visited = 0;
  uint64_t objects_failed = 0;
  std::vector<GrantFailedObject> failed_objects;
};

// Called once per object as an edit walks the tree, on the calling sequence.
// `error` is ERROR_SUCCESS when the object was updated. A grant that has to
// give the owner full control after a first walk walks the tree again and
// reports every object again.
using GrantProgressCallback =
    base::RepeatingCallback<void(const base::FilePath& object, DWORD error)>;

struct GrantOptions {
  GrantOptions();
  GrantOptions(const GrantOptions&);
  GrantOptions& operator=(const GrantOptions&);
  ~GrantOptions();

  // Where the per-directory lock files live.
  base::FilePath lock_dir;
  base::TimeDelta lock_timeout = base::Minutes(10);
  GrantProgressCallback progress;
  // Asked between objects; true stops the walk.
  base::RepeatingCallback<bool()> cancelled;
  GrantShape shape = GrantShape::kPlain;
};

// Which of the edits the directory itself carries for `capability`.
struct GrantPresence {
  // The entries both layouts share are all there.
  bool complete() const { return allow_entry && delete_guard && low_label; }
  // The layout `shape` is there, and nothing of the other one: the fence's
  // entries in their place, or no fence deny at all.
  bool CompleteFor(GrantShape shape) const {
    if (!complete()) {
      return false;
    }
    return shape == GrantShape::kFence ? fence_in_front && owner_rights
                                       : !fence_deny;
  }

  // The inheritable allow entry for the capability, with exactly
  // `kWriteGrantAccessMask`.
  bool allow_entry = false;
  // The deny of FILE_DELETE_CHILD for Everyone, inherited by directories.
  bool delete_guard = false;
  // The inheritable Low no-write-up label.
  bool low_label = false;
  // The fence's explicit deny entry for the marker, anywhere in the list.
  bool fence_deny = false;
  // The first two entries are the allow entry, then the fence's deny entry.
  // False after a tool rewrote the list in canonical order (denies first).
  bool fence_in_front = false;
  // The fence's OWNER RIGHTS entry, anywhere in the list.
  bool owner_rights = false;
};

// Contract: makes `directory` and everything below it writable to processes
// whose token carries `capability`: one write of the entries of
// `options.shape` and the Low label, merged into the entries already there.
// A directory that already carries them, in their place, is left untouched;
// one whose fence entries were moved gets them in front again. Blocking, in
// proportion to the size of the tree; call it only from a sequence that may
// block. `directory` must be the resolved path.
// Serialized per directory across processes through `options.lock_dir`.
// When the caller owns the directory but may not set a label on it or on
// what it holds, the owner receives an inheritable full-control entry and
// the edit is tried once more.
// Security: the caller decides that `directory` is safe to open up; this
// function does not judge the path. See `GrantWorkspaceWrite`.
GrantOutcome GrantWriteCapability(const base::FilePath& directory,
                                  const base::win::Sid& capability,
                                  const GrantOptions& options);

// Removes every entry for `capability` from `directory` and its tree,
// whichever shape wrote them. The delete guard, the fence's deny entry and
// the Low label go too, unless another write capability is still granted on
// the directory. Same contract as `GrantWriteCapability`.
GrantOutcome RevokeWriteCapability(const base::FilePath& directory,
                                   const base::win::Sid& capability,
                                   const GrantOptions& options);

// Takes the low label off `directory` alone, nothing below it, so that the
// directory no longer counts as granted. Best effort; takes no lock.
void ClearGrantRootLabel(const base::FilePath& directory);

// Puts the marker's inheritable deny, followed by the fence's OWNER RIGHTS
// entry, at the front of `directory` and its tree (`present`), or takes both
// away. For a directory the grant does not prepare, so that fenced tokens
// cannot write there either (F-44). Same contract as
// `GrantWriteCapability`; nothing is written when the directory is already
// as asked.
GrantOutcome SetFenceMarkerDeny(const base::FilePath& directory,
                                bool present,
                                const GrantOptions& options);

// True when `directory` itself carries an explicit deny for the marker,
// wherever it stands in the list.
bool HasFenceMarkerDeny(const base::FilePath& directory);

// Reads the descriptor of `directory` without taking the lock. nullopt when
// it cannot be read.
std::optional<GrantPresence> ReadGrantPresence(
    const base::FilePath& directory,
    const base::win::Sid& capability);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_ACL_GRANT_WIN_H_
