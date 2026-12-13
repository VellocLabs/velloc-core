// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>

#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "crypto/hash.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

namespace nexus {

namespace {

void SetError(DWORD* error, DWORD value) {
  if (error) {
    *error = value;
  }
}

DWORD WaitMilliseconds(base::TimeDelta timeout) {
  if (timeout.is_max()) {
    return INFINITE;
  }
  const int64_t ms = timeout.InMilliseconds();
  if (ms <= 0) {
    return 0;
  }
  return ms >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(ms);
}

}  // namespace

// static
base::FilePath GrantPathLock::LockFileFor(const base::FilePath& lock_dir,
                                          const base::FilePath& directory) {
  const std::array<uint8_t, crypto::hash::kSha256Size> digest =
      crypto::hash::Sha256(base::WideToUTF8(FoldGrantPath(directory)));
  const std::string name =
      base::HexEncodeLower(base::span<const uint8_t>(digest).first(16u));
  return lock_dir.AppendASCII(name + ".lock");
}

// static
std::optional<GrantPathLock> GrantPathLock::Acquire(
    const base::FilePath& lock_dir,
    const base::FilePath& directory,
    base::TimeDelta timeout,
    DWORD* error) {
  SetError(error, ERROR_SUCCESS);
  if (!base::CreateDirectory(lock_dir)) {
    SetError(error, ::GetLastError());
    return std::nullopt;
  }
  const base::FilePath lock_file = LockFileFor(lock_dir, directory);
  // No delete sharing: the file cannot be replaced under a holder.
  base::win::ScopedHandle file(::CreateFileW(
      lock_file.value().c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
  if (!file.is_valid()) {
    SetError(error, ::GetLastError());
    return std::nullopt;
  }
  base::win::ScopedHandle done(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!done.is_valid()) {
    SetError(error, ::GetLastError());
    return std::nullopt;
  }
  OVERLAPPED overlapped = {};
  overlapped.hEvent = done.get();
  if (!::LockFileEx(file.get(), LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0,
                    &overlapped)) {
    const DWORD lock_error = ::GetLastError();
    if (lock_error != ERROR_IO_PENDING) {
      SetError(error, lock_error);
      return std::nullopt;
    }
    const DWORD waited =
        ::WaitForSingleObject(done.get(), WaitMilliseconds(timeout));
    if (waited != WAIT_OBJECT_0) {
      ::CancelIoEx(file.get(), &overlapped);
    }
    // After a cancel this reports whether the request lost the race with
    // the cancel or was granted first.
    DWORD ignored = 0;
    if (!::GetOverlappedResult(file.get(), &overlapped, &ignored, TRUE)) {
      const DWORD result_error = ::GetLastError();
      SetError(error, waited == WAIT_TIMEOUT ? static_cast<DWORD>(WAIT_TIMEOUT)
                                             : result_error);
      return std::nullopt;
    }
  }
  return GrantPathLock(std::move(file));
}

GrantPathLock::GrantPathLock(base::win::ScopedHandle file)
    : file_(std::move(file)) {}

GrantPathLock::GrantPathLock(GrantPathLock&&) = default;

GrantPathLock& GrantPathLock::operator=(GrantPathLock&& other) {
  if (this != &other) {
    Unlock();
    file_ = std::move(other.file_);
  }
  return *this;
}

GrantPathLock::~GrantPathLock() {
  Unlock();
}

void GrantPathLock::Unlock() {
  if (!file_.is_valid()) {
    return;
  }
  OVERLAPPED overlapped = {};
  ::UnlockFileEx(file_.get(), 0, 1, 0, &overlapped);
  file_.Close();
}

}  // namespace nexus
