// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/managed_settings_dir.h"

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_WIN)
#include "base/base_paths_win.h"
#endif

namespace nexus {
namespace {

TEST(ManagedSettingsDirTest, MissingDirectoryIsNotTrusted) {
  base::ScopedTempDir temp;
  ASSERT_TRUE(temp.CreateUniqueTempDir());
  EXPECT_FALSE(
      IsAdminOnlyDirectory(temp.GetPath().Append(FILE_PATH_LITERAL("none"))));
}

TEST(ManagedSettingsDirTest, DirectoryTheUserCreatedIsNotTrusted) {
  // Created by the account running the test, which owns it.
  base::ScopedTempDir temp;
  ASSERT_TRUE(temp.CreateUniqueTempDir());
  EXPECT_FALSE(IsAdminOnlyDirectory(temp.GetPath()));
}

TEST(ManagedSettingsDirTest, FileIsNotTrusted) {
  base::ScopedTempDir temp;
  ASSERT_TRUE(temp.CreateUniqueTempDir());
  const base::FilePath file = temp.GetPath().Append(FILE_PATH_LITERAL("f"));
  ASSERT_TRUE(base::WriteFile(file, "{}"));
  EXPECT_FALSE(IsAdminOnlyDirectory(file));
}

#if BUILDFLAG(IS_WIN)
TEST(ManagedSettingsDirTest, SystemDirectoryIsTrusted) {
  // System32: owned by TrustedInstaller, users may only read and run.
  base::FilePath system;
  ASSERT_TRUE(base::PathService::Get(base::DIR_SYSTEM, &system));
  EXPECT_TRUE(IsAdminOnlyDirectory(system));
}

TEST(ManagedSettingsDirTest, DirectoryUsersMayAddFilesToIsNotTrusted) {
  // The common app data root: users may create folders and files in it.
  base::FilePath common_app_data;
  ASSERT_TRUE(
      base::PathService::Get(base::DIR_COMMON_APP_DATA, &common_app_data));
  EXPECT_FALSE(IsAdminOnlyDirectory(common_app_data));
}

struct SddlCase {
  const wchar_t* sddl;
  bool admin_only;
};

TEST(ManagedSettingsDirTest, OwnerAndDaclRules) {
  const SddlCase cases[] = {
      // What a system install sets: SYSTEM and Administrators full, Users
      // read and run.
      {L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)", true},
      // Users may write.
      {L"O:BAD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;BU)", false},
      // Users may only add files.
      {L"O:BAD:P(A;OICI;FA;;;BA)(A;;0x2;;;BU)", false},
      // Owned by Users.
      {L"O:BUD:P(A;OICI;FA;;;BA)", false},
      // No DACL at all, and a null DACL: everyone may do anything.
      {L"O:BA", false},
      {L"O:BAD:NO_ACCESS_CONTROL", false},
      // A deny entry only takes rights away.
      {L"O:BAD:P(D;;FA;;;BU)(A;;FA;;;BA)", true},
      // An allow entry of an unread kind.
      {L"O:BAD:P(OA;;FA;bf967aba-0de6-11d0-a285-00aa003049e2;;BA)", false},
      // CREATOR OWNER: inherit-only is allowed, effective on the item is not.
      {L"O:BAD:P(A;OICIIO;FA;;;CO)(A;;FA;;;BA)", true},
      {L"O:BAD:P(A;;FA;;;CO)(A;;FA;;;BA)", false},
  };
  for (const SddlCase& c : cases) {
    EXPECT_EQ(IsAdminOnlySddlForTesting(c.sddl), c.admin_only) << c.sddl;
  }
}

TEST(ManagedSettingsDirTest, TrustedDirIsVellocUnderCommonAppData) {
  base::FilePath common_app_data;
  ASSERT_TRUE(
      base::PathService::Get(base::DIR_COMMON_APP_DATA, &common_app_data));
  const base::FilePath expected =
      common_app_data.Append(FILE_PATH_LITERAL("Velloc"));
  const std::optional<base::FilePath> dir = TrustedManagedSettingsDir();
  EXPECT_EQ(dir.has_value(), IsAdminOnlyDirectory(expected));
  if (dir) {
    EXPECT_EQ(*dir, expected);
  }
}
#else
TEST(ManagedSettingsDirTest, NoManagedLayerOffWindows) {
  EXPECT_FALSE(TrustedManagedSettingsDir().has_value());
}
#endif

}  // namespace
}  // namespace nexus
