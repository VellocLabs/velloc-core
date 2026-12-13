// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_LOCK_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_LOCK_WIN_H_

#include <windows.h>

#include <optional>

#include "base/files/file_path.h"
#include "base/time/time.h"
#include "base/win/scoped_handle.h"

namespace nexus {

// Exclusion between every thread and process of this user that edits the
// security descriptor of one directory: a byte-range lock on a file named
// after the folded directory path, kept in `lock_dir`.
// Contract: `Acquire` blocks up to `timeout` and must run where blocking is
// allowed. The lock ends when the object is destroyed or its process exits.
// Security: `lock_dir` must not be writable by a confined child, or the
// child could hold a lock and stall grants until they time out.
class GrantPathLock {
 public:
  // Returns the held lock, or nullopt with the Win32 code in `error`
  // (WAIT_TIMEOUT when another holder kept it for the whole `timeout`).
  static std::optional<GrantPathLock> Acquire(const base::FilePath& lock_dir,
                                              const base::FilePath& directory,
                                              base::TimeDelta timeout,
                                              DWORD* error);

  // The lock file `Acquire` uses for `directory`.
  static base::FilePath LockFileFor(const base::FilePath& lock_dir,
                                    const base::FilePath& directory);

  GrantPathLock(GrantPathLock&&);
  GrantPathLock& operator=(GrantPathLock&&);
  GrantPathLock(const GrantPathLock&) = delete;
  GrantPathLock& operator=(const GrantPathLock&) = delete;
  ~GrantPathLock();

 private:
  explicit GrantPathLock(base::win::ScopedHandle file);

  void Unlock();

  base::win::ScopedHandle file_;
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_LOCK_WIN_H_
