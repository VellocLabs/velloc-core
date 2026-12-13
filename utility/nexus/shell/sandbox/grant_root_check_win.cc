// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"

#include <string>
#include <string_view>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/win/scoped_handle.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

namespace nexus {

namespace {

constexpr std::wstring_view kExtendedPrefix = L"\\\\?\\";
constexpr std::wstring_view kExtendedUncPrefix = L"\\\\?\\UNC\\";

bool IsVolumeRoot(const base::FilePath& directory) {
  const std::vector<std::wstring> parts =
      directory.NormalizePathSeparators().StripTrailingSeparators()
          .GetComponents();
  if (parts.empty()) {
    return true;
  }
  const std::wstring& head = parts.front();
  if (head.size() == 2 && head.back() == L':') {
    // "C:", "\", then the first directory.
    return parts.size() <= 2 || parts.at(1) != L"\\";
  }
  if (head == L"\\\\") {
    // "\\", server, share, then the first directory.
    return parts.size() <= 3;
  }
  return true;
}

}  // namespace

GrantRootRules::GrantRootRules() = default;
GrantRootRules::GrantRootRules(const GrantRootRules&) = default;
GrantRootRules& GrantRootRules::operator=(const GrantRootRules&) = default;
GrantRootRules::~GrantRootRules() = default;

// static
GrantRootRules GrantRootRules::ForCurrentUser() {
  GrantRootRules rules;
  DWORD ignored = ERROR_SUCCESS;
  const base::FilePath home = base::GetHomeDir();
  if (!home.empty()) {
    rules.held_directories.push_back(
        ResolveGrantDirectory(home, &ignored).value_or(home));
  }
  base::FilePath windows;
  if (base::PathService::Get(base::DIR_WINDOWS, &windows)) {
    rules.system_trees.push_back(
        ResolveGrantDirectory(windows, &ignored).value_or(windows));
  }
  return rules;
}

GrantRootVerdict JudgeGrantRoot(const base::FilePath& directory,
                                const GrantRootRules& rules) {
  if (IsVolumeRoot(directory)) {
    return GrantRootVerdict::kVolumeRoot;
  }
  for (const base::FilePath& held : rules.held_directories) {
    if (GrantPathEqualsOrContains(directory, held)) {
      return GrantRootVerdict::kHoldsProtectedDirectory;
    }
  }
  for (const base::FilePath& tree : rules.system_trees) {
    if (GrantPathEqualsOrContains(directory, tree) ||
        GrantPathEqualsOrContains(tree, directory)) {
      return GrantRootVerdict::kSystemTree;
    }
  }
  return GrantRootVerdict::kAcceptable;
}

std::optional<base::FilePath> ResolveGrantDirectory(
    const base::FilePath& directory,
    DWORD* error) {
  *error = ERROR_SUCCESS;
  if (!directory.IsAbsolute()) {
    *error = ERROR_BAD_PATHNAME;
    return std::nullopt;
  }
  base::win::ScopedHandle handle(::CreateFileW(
      directory.value().c_str(), 0,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!handle.is_valid()) {
    *error = ::GetLastError();
    return std::nullopt;
  }
  BY_HANDLE_FILE_INFORMATION info = {};
  if (!::GetFileInformationByHandle(handle.get(), &info)) {
    *error = ::GetLastError();
    return std::nullopt;
  }
  if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
    *error = ERROR_DIRECTORY;
    return std::nullopt;
  }
  const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
  const DWORD needed =
      ::GetFinalPathNameByHandleW(handle.get(), nullptr, 0, flags);
  if (needed == 0) {
    *error = ::GetLastError();
    return std::nullopt;
  }
  std::wstring resolved(needed, L'\0');
  const DWORD written = ::GetFinalPathNameByHandleW(
      handle.get(), resolved.data(), needed, flags);
  if (written == 0 || written >= needed) {
    *error = written == 0 ? ::GetLastError() : ERROR_INSUFFICIENT_BUFFER;
    return std::nullopt;
  }
  resolved.resize(written);
  if (resolved.starts_with(kExtendedUncPrefix)) {
    resolved = L"\\\\" + resolved.substr(kExtendedUncPrefix.size());
  } else if (resolved.starts_with(kExtendedPrefix)) {
    resolved = resolved.substr(kExtendedPrefix.size());
  }
  return base::FilePath(resolved);
}

}  // namespace nexus
