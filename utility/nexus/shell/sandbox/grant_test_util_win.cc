// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"

#include <aclapi.h>

#include <algorithm>
#include <optional>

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

std::wstring TestWorkspaceDacl() {
  return L"D:P(A;OICI;FA;;;" + CurrentUserSid().ToSddlString().value() +
         L")(A;OICI;FA;;;SY)";
}

}  // namespace nexus
