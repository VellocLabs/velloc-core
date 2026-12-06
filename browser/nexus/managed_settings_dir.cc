// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/managed_settings_dir.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include "base/base_paths_win.h"
#include "base/path_service.h"
#endif

namespace nexus {

#if BUILDFLAG(IS_WIN)
namespace {

// The TrustedInstaller service account, which owns the system directories.
constexpr wchar_t kTrustedInstallerSid[] =
    L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";

// Rights that let a holder change what the folder or a file under it says.
constexpr ACCESS_MASK kWriteRights =
    FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
    FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE |
    GENERIC_ALL | MAXIMUM_ALLOWED;

bool IsTrustedInstaller(PSID sid) {
  PSID trusted_installer = nullptr;
  if (!::ConvertStringSidToSidW(kTrustedInstallerSid, &trusted_installer)) {
    return false;
  }
  const bool equal = ::EqualSid(sid, trusted_installer);
  ::LocalFree(trusted_installer);
  return equal;
}

bool IsAdministrative(PSID sid) {
  return ::IsWellKnownSid(sid, WinBuiltinAdministratorsSid) ||
         ::IsWellKnownSid(sid, WinLocalSystemSid) || IsTrustedInstaller(sid);
}

// An inherit-only CREATOR OWNER entry gives a new item's creator rights over
// that item; only someone who may create items in the folder becomes one.
bool IsInheritOnlyCreatorOwner(const ACE_HEADER& header, PSID sid) {
  return (header.AceFlags & INHERIT_ONLY_ACE) &&
         ::IsWellKnownSid(sid, WinCreatorOwnerSid);
}

bool DaclGrantsWriteToAdministratorsOnly(PACL dacl) {
  if (!dacl) {
    return false;  // A null DACL grants everyone everything.
  }
  ACL_SIZE_INFORMATION size = {};
  if (!::GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation)) {
    return false;
  }
  for (DWORD i = 0; i < size.AceCount; ++i) {
    void* raw = nullptr;
    if (!::GetAce(dacl, i, &raw)) {
      return false;
    }
    const auto* header = static_cast<const ACE_HEADER*>(raw);
    if (header->AceType == ACCESS_DENIED_ACE_TYPE) {
      continue;
    }
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
      return false;  // An allow entry of a kind this check does not read.
    }
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    if ((ace->Mask & kWriteRights) == 0) {
      continue;
    }
    PSID sid = reinterpret_cast<PSID>(&ace->SidStart);
    if (!IsAdministrative(sid) && !IsInheritOnlyCreatorOwner(*header, sid)) {
      return false;
    }
  }
  return true;
}

bool IsAdminOnlyDescriptor(PSID owner, PACL dacl) {
  return owner && IsAdministrative(owner) &&
         DaclGrantsWriteToAdministratorsOnly(dacl);
}

// Owner and DACL of an existing item that is not a reparse point, and a
// directory exactly when `directory` says so.
bool IsAdminOnlyItem(const base::FilePath& path, bool directory) {
  const DWORD attributes = ::GetFileAttributesW(path.value().c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES ||
      static_cast<bool>(attributes & FILE_ATTRIBUTE_DIRECTORY) != directory ||
      (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
    return false;
  }
  PSID owner = nullptr;
  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::GetNamedSecurityInfoW(
          path.value().c_str(), SE_FILE_OBJECT,
          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
          nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) {
    return false;
  }
  const bool admin_only = IsAdminOnlyDescriptor(owner, dacl);
  ::LocalFree(descriptor);
  return admin_only;
}

// True when `path` does not exist; false when it does or cannot be told.
bool IsAbsent(const base::FilePath& path) {
  if (::GetFileAttributesW(path.value().c_str()) != INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  const DWORD error = ::GetLastError();
  return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

}  // namespace

bool IsAdminOnlyDirectory(const base::FilePath& path) {
  return IsAdminOnlyItem(path, /*directory=*/true);
}

std::optional<base::FilePath> TrustedManagedSettingsDir() {
  // The known folder, not %ProgramData%: whoever starts the process sets the
  // environment.
  base::FilePath common_app_data;
  if (!base::PathService::Get(base::DIR_COMMON_APP_DATA, &common_app_data)) {
    return std::nullopt;
  }
  base::FilePath dir = common_app_data.Append(FILE_PATH_LITERAL("Velloc"));
  if (!IsAdminOnlyDirectory(dir)) {
    return std::nullopt;
  }
  // A file created through a handle opened before the folder was locked is
  // owned by its creator, whatever it inherits.
  const base::FilePath file = dir.Append(kManagedSettingsFileName);
  if (!IsAbsent(file) && !IsAdminOnlyItem(file, /*directory=*/false)) {
    return std::nullopt;
  }
  return dir;
}

bool IsAdminOnlySddlForTesting(const std::wstring& sddl) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
    return false;
  }
  PSID owner = nullptr;
  BOOL owner_defaulted = FALSE;
  PACL dacl = nullptr;
  BOOL dacl_present = FALSE;
  BOOL dacl_defaulted = FALSE;
  bool admin_only = false;
  if (::GetSecurityDescriptorOwner(descriptor, &owner, &owner_defaulted) &&
      ::GetSecurityDescriptorDacl(descriptor, &dacl_present, &dacl,
                                  &dacl_defaulted)) {
    admin_only = IsAdminOnlyDescriptor(owner, dacl_present ? dacl : nullptr);
  }
  ::LocalFree(descriptor);
  return admin_only;
}

#else

bool IsAdminOnlyDirectory(const base::FilePath& path) {
  return false;
}

std::optional<base::FilePath> TrustedManagedSettingsDir() {
  return std::nullopt;
}

#endif  // BUILDFLAG(IS_WIN)

}  // namespace nexus
