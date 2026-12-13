// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/session_temp_dir.h"

#include <string>
#include <utility>

#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/location.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/threading/scoped_blocking_call.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_backend.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"

namespace nexus {

namespace {

constexpr base::FilePath::StringViewType kMarkerSuffix =
    FILE_PATH_LITERAL(".live");

base::FilePath MarkerFor(const base::FilePath& dir) {
  return base::FilePath(dir.value() +
                        base::FilePath::StringType(kMarkerSuffix));
}

base::FilePath Resolved(const base::FilePath& path) {
  const base::FilePath resolved = base::MakeAbsoluteFilePath(path);
  return resolved.empty() ? path : resolved;
}

CreatedSessionTempDir CreateFailure(std::string reason, int64_t error) {
  CreatedSessionTempDir created;
  created.result.status = WorkspacePrepareStatus::kFailed;
  created.result.reason = std::move(reason);
  created.result.system_error = error;
  return created;
}

}  // namespace

CreatedSessionTempDir::CreatedSessionTempDir() = default;
CreatedSessionTempDir::CreatedSessionTempDir(CreatedSessionTempDir&&) =
    default;
CreatedSessionTempDir& CreatedSessionTempDir::operator=(
    CreatedSessionTempDir&&) = default;
CreatedSessionTempDir::~CreatedSessionTempDir() = default;

// static
CreatedSessionTempDir SessionTempDir::Create(
    const ConfinedWorkspaceSettings& settings,
    const base::FilePath& workspace) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  if (!base::DirectoryExists(settings.temp_root)) {
    return CreateFailure("temp-dir-unavailable", 0);
  }
  const base::FilePath temp_root = Resolved(settings.temp_root);
  // Anything below the workspace would also be open to the workspace's own
  // preparation.
  if (!workspace.empty() &&
      GrantPathEqualsOrContains(Resolved(workspace), temp_root)) {
    return CreateFailure("temp-root-inside-workspace", 0);
  }

  // 128 random bits: the name is new even next to what a crashed run left.
  const std::string id = base::HexEncodeLower(base::RandBytesAsVector(16));
  const base::FilePath path = temp_root.Append(
      base::FilePath::StringType(kSessionTempDirPrefix) +
      base::FilePath::FromASCII(id).value());
  // The marker is locked before the directory exists, so a sweep never
  // sees the directory of a live owner unlocked.
  base::File marker(MarkerFor(path),
                    base::File::FLAG_CREATE | base::File::FLAG_READ |
                        base::File::FLAG_WRITE);
  if (!marker.IsValid()) {
    return CreateFailure("temp-dir-unavailable", marker.error_details());
  }
  if (marker.Lock(base::File::LockMode::kExclusive) != base::File::FILE_OK) {
    marker.Close();
    base::DeleteFile(MarkerFor(path));
    return CreateFailure("temp-dir-unavailable", 0);
  }
  base::File::Error error = base::File::FILE_OK;
  if (!base::CreateDirectoryAndGetError(path, &error)) {
    marker.Close();
    base::DeleteFile(MarkerFor(path));
    return CreateFailure("temp-dir-unavailable", error);
  }

  CreatedSessionTempDir created;
  created.result = PrepareSessionTempRoot(path, settings);
  if (!created.result.ready()) {
    base::DeletePathRecursively(path);
    marker.Close();
    base::DeleteFile(MarkerFor(path));
    return created;
  }
  created.dir = SessionTempDir(path, created.result.write_root,
                               std::move(marker));
  return created;
}

SessionTempDir::SessionTempDir(base::FilePath path,
                               scoped_refptr<PreparedWriteRoot> write_root,
                               base::File marker)
    : path_(std::move(path)),
      write_root_(std::move(write_root)),
      marker_(std::move(marker)) {}

SessionTempDir::SessionTempDir(SessionTempDir&&) = default;
SessionTempDir& SessionTempDir::operator=(SessionTempDir&&) = default;
SessionTempDir::~SessionTempDir() = default;

WorkspacePrepareResult SessionTempDir::Release(
    const ConfinedWorkspaceSettings& settings) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  WorkspacePrepareResult result;
  result.status = WorkspacePrepareStatus::kReady;
  if (path_.empty()) {
    return result;
  }
  // Removed from outside: nothing is left to revoke or delete.
  if (!base::PathExists(path_)) {
    marker_.Close();
    base::DeleteFile(MarkerFor(path_));
    path_.clear();
    write_root_.reset();
    return result;
  }
  // Revoked first: whatever a failed delete leaves behind is no longer open
  // to confined writes.
  result = RevokeSessionTempRoot(path_, write_root_.get(), settings);
  if (!base::DeletePathRecursively(path_)) {
    if (result.ready()) {
      result.status = WorkspacePrepareStatus::kFailed;
      result.reason = "temp-dir-not-removed";
    }
  } else {
    marker_.Close();
    base::DeleteFile(MarkerFor(path_));
  }
  path_.clear();
  write_root_.reset();
  marker_.Close();
  return result;
}

TempSweepResult RemoveAbandonedSessionTempDirs(
    const base::FilePath& temp_root) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  TempSweepResult result;
  base::FileEnumerator directories(
      temp_root, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
      base::FilePath::StringType(kSessionTempDirPrefix) +
          FILE_PATH_LITERAL("*"));
  for (base::FilePath dir = directories.Next(); !dir.empty();
       dir = directories.Next()) {
    if (!dir.BaseName().value().starts_with(kSessionTempDirPrefix)) {
      continue;
    }
    const base::FilePath marker_path = MarkerFor(dir);
    if (base::PathExists(marker_path)) {
      base::File marker(marker_path, base::File::FLAG_OPEN |
                                         base::File::FLAG_READ |
                                         base::File::FLAG_WRITE);
      if (!marker.IsValid()) {
        ++result.failed;
        continue;
      }
      // A live owner holds the lock.
      if (marker.Lock(base::File::LockMode::kExclusive) !=
          base::File::FILE_OK) {
        ++result.in_use;
        continue;
      }
      marker.Unlock();
      marker.Close();
    }
    if (base::DeletePathRecursively(dir)) {
      base::DeleteFile(marker_path);
      ++result.removed;
    } else {
      ++result.failed;
    }
  }
  // A marker whose directory is gone: left when its delete failed.
  base::FileEnumerator markers(
      temp_root, /*recursive=*/false, base::FileEnumerator::FILES,
      base::FilePath::StringType(kSessionTempDirPrefix) +
          FILE_PATH_LITERAL("*") + base::FilePath::StringType(kMarkerSuffix));
  for (base::FilePath marker_path = markers.Next(); !marker_path.empty();
       marker_path = markers.Next()) {
    if (!marker_path.BaseName().value().starts_with(kSessionTempDirPrefix) ||
        base::PathExists(marker_path.RemoveFinalExtension())) {
      continue;
    }
    base::File marker(marker_path, base::File::FLAG_OPEN |
                                       base::File::FLAG_READ |
                                       base::File::FLAG_WRITE);
    if (!marker.IsValid() ||
        marker.Lock(base::File::LockMode::kExclusive) != base::File::FILE_OK) {
      continue;
    }
    marker.Unlock();
    marker.Close();
    base::DeleteFile(marker_path);
  }
  return result;
}

}  // namespace nexus
