// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"

#include <aclapi.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

#include "base/files/file_util.h"
#include "base/win/access_token.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

std::vector<TestAce> ReadEntries(const base::FilePath& path, bool label) {
  std::vector<TestAce> entries;
  PACL dacl = nullptr;
  PACL sacl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  const DWORD result = ::GetNamedSecurityInfoW(
      path.value().c_str(), SE_FILE_OBJECT,
      label ? LABEL_SECURITY_INFORMATION : DACL_SECURITY_INFORMATION, nullptr,
      nullptr, label ? nullptr : &dacl, label ? &sacl : nullptr, &descriptor);
  EXPECT_EQ(result, static_cast<DWORD>(ERROR_SUCCESS)) << path;
  if (result != ERROR_SUCCESS) {
    return entries;
  }
  PACL list = label ? sacl : dacl;
  for (DWORD index = 0; list && index < list->AceCount; ++index) {
    void* raw = nullptr;
    if (!::GetAce(list, index, &raw)) {
      ADD_FAILURE() << "GetAce " << index << " on " << path;
      break;
    }
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    TestAce entry;
    entry.type = ace->Header.AceType;
    entry.flags = ace->Header.AceFlags;
    entry.mask = ace->Mask;
    std::optional<base::win::Sid> sid = base::win::Sid::FromPSID(&ace->SidStart);
    if (sid) {
      entry.sid = sid->ToSddlString().value_or(L"");
    }
    entries.push_back(std::move(entry));
  }
  ::LocalFree(descriptor);
  return entries;
}

}  // namespace

std::vector<TestAce> ReadDaclEntries(const base::FilePath& path) {
  return ReadEntries(path, /*label=*/false);
}

std::vector<TestAce> ReadLabelEntries(const base::FilePath& path) {
  return ReadEntries(path, /*label=*/true);
}

bool IsDaclProtected(const base::FilePath& path) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::GetNamedSecurityInfoW(path.value().c_str(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              nullptr, nullptr,
                              &descriptor) != ERROR_SUCCESS) {
    ADD_FAILURE() << "cannot read " << path;
    return false;
  }
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  const bool read =
      ::GetSecurityDescriptorControl(descriptor, &control, &revision) != FALSE;
  ::LocalFree(descriptor);
  EXPECT_TRUE(read);
  return read && (control & SE_DACL_PROTECTED) != 0;
}

bool HasAce(const std::vector<TestAce>& entries,
            BYTE type,
            BYTE flags,
            DWORD mask,
            const base::win::Sid& sid) {
  const TestAce wanted = {type, flags, mask,
                          sid.ToSddlString().value_or(L"")};
  return std::ranges::find(entries, wanted) != entries.end();
}

bool NamesSid(const std::vector<TestAce>& entries, const base::win::Sid& sid) {
  const std::wstring text = sid.ToSddlString().value_or(L"");
  return std::ranges::any_of(
      entries, [&](const TestAce& entry) { return entry.sid == text; });
}

base::win::Sid EveryoneSid() {
  return base::win::Sid(base::win::WellKnownSid::kWorld);
}

base::win::Sid LowLabelSid() {
  return base::win::Sid::FromIntegrityLevel(SECURITY_MANDATORY_LOW_RID);
}

base::win::Sid CurrentUserSid() {
  return base::win::AccessToken::FromCurrentProcess()->User();
}

base::FilePath ResolvedDirectory(const base::FilePath& directory) {
  DWORD error = ERROR_SUCCESS;
  std::optional<base::FilePath> resolved =
      ResolveGrantDirectory(directory, &error);
  EXPECT_TRUE(resolved.has_value()) << directory << " error " << error;
  return resolved.value_or(directory);
}

std::optional<base::test::FilePathReparsePoint> CreateJunction(
    const base::FilePath& link,
    const base::FilePath& target) {
  if (!base::CreateDirectory(link)) {
    return std::nullopt;
  }
  return base::test::FilePathReparsePoint::Create(link, target);
}

bool ReorderDaclCanonically(const base::FilePath& path) {
  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::GetNamedSecurityInfoW(path.value().c_str(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              &dacl, nullptr, &descriptor) != ERROR_SUCCESS) {
    return false;
  }
  std::unique_ptr<void, decltype(&::LocalFree)> owned(descriptor,
                                                      &::LocalFree);
  std::vector<ACE_HEADER*> denies;
  std::vector<ACE_HEADER*> allows;
  std::vector<ACE_HEADER*> inherited_entries;
  for (DWORD index = 0; dacl && index < dacl->AceCount; ++index) {
    void* raw = nullptr;
    if (!::GetAce(dacl, index, &raw)) {
      return false;
    }
    auto* header = static_cast<ACE_HEADER*>(raw);
    const bool inherited = header->AceFlags & INHERITED_ACE;
    const bool deny = header->AceType == ACCESS_DENIED_ACE_TYPE;
    (inherited ? inherited_entries : deny ? denies : allows).push_back(header);
  }
  std::vector<uint8_t> buffer(dacl->AclSize);
  PACL reordered = reinterpret_cast<PACL>(buffer.data());
  if (!::InitializeAcl(reordered, dacl->AclSize, dacl->AclRevision)) {
    return false;
  }
  for (const auto* group : {&denies, &allows, &inherited_entries}) {
    for (ACE_HEADER* header : *group) {
      if (!::AddAce(reordered, dacl->AclRevision, MAXDWORD, header,
                    header->AceSize)) {
        return false;
      }
    }
  }
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  if (!::GetSecurityDescriptorControl(descriptor, &control, &revision)) {
    return false;
  }
  SECURITY_DESCRIPTOR written = {};
  return ::InitializeSecurityDescriptor(&written,
                                        SECURITY_DESCRIPTOR_REVISION) &&
         ::SetSecurityDescriptorDacl(&written, TRUE, reordered, FALSE) &&
         ::SetSecurityDescriptorControl(&written, SE_DACL_PROTECTED,
                                        control & SE_DACL_PROTECTED) &&
         ::SetFileSecurityW(path.value().c_str(), DACL_SECURITY_INFORMATION,
                            &written);
}

bool CreateScratchDir(base::ScopedTempDir& dir) {
  base::FilePath temp;
  return base::GetTempDir(&temp) && dir.CreateUniqueTempDirUnderPath(temp);
}

std::wstring TestWorkspaceDacl() {
  return L"D:P(A;OICI;FA;;;" + CurrentUserSid().ToSddlString().value() +
         L")(A;OICI;FA;;;SY)";
}

}  // namespace nexus
