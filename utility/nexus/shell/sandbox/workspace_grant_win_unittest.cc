// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/workspace_grant_win.h"

#include <optional>
#include <string>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

base::FilePath Path(const wchar_t* text) {
  return base::FilePath(text);
}

GrantRootRules SampleRules() {
  GrantRootRules rules;
  rules.held_directories.push_back(Path(L"C:\\Users\\dana"));
  rules.system_trees.push_back(Path(L"C:\\Windows"));
  return rules;
}

TEST(GrantRootCheckTest, VolumeRootsAreTooWide) {
  const GrantRootRules rules = SampleRules();
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\"), rules),
            GrantRootVerdict::kVolumeRoot);
  EXPECT_EQ(JudgeGrantRoot(Path(L"d:"), rules), GrantRootVerdict::kVolumeRoot);
  EXPECT_EQ(JudgeGrantRoot(Path(L"\\\\server\\share"), rules),
            GrantRootVerdict::kVolumeRoot);
  EXPECT_EQ(JudgeGrantRoot(Path(L"\\\\server\\share\\"), rules),
            GrantRootVerdict::kVolumeRoot);
  EXPECT_EQ(JudgeGrantRoot(Path(L"relative\\dir"), rules),
            GrantRootVerdict::kVolumeRoot);
  EXPECT_EQ(JudgeGrantRoot(base::FilePath(), rules),
            GrantRootVerdict::kVolumeRoot);

  EXPECT_EQ(JudgeGrantRoot(Path(L"D:\\work"), rules),
            GrantRootVerdict::kAcceptable);
  EXPECT_EQ(JudgeGrantRoot(Path(L"\\\\server\\share\\work"), rules),
            GrantRootVerdict::kAcceptable);
}

TEST(GrantRootCheckTest, ProfileAndWhatHoldsItAreTooWide) {
  const GrantRootRules rules = SampleRules();
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\Users\\dana"), rules),
            GrantRootVerdict::kHoldsProtectedDirectory);
  EXPECT_EQ(JudgeGrantRoot(Path(L"c:\\users\\DANA\\"), rules),
            GrantRootVerdict::kHoldsProtectedDirectory);
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\Users"), rules),
            GrantRootVerdict::kHoldsProtectedDirectory);

  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\Users\\dana\\code\\app"), rules),
            GrantRootVerdict::kAcceptable);
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\Users\\danake"), rules),
            GrantRootVerdict::kAcceptable);
}

TEST(GrantRootCheckTest, SystemTreeIsTooWideAtEveryDepth) {
  const GrantRootRules rules = SampleRules();
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\Windows"), rules),
            GrantRootVerdict::kSystemTree);
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\WINDOWS\\System32\\drivers"), rules),
            GrantRootVerdict::kSystemTree);
  EXPECT_EQ(JudgeGrantRoot(Path(L"C:\\WindowsApps"), rules),
            GrantRootVerdict::kAcceptable);
}

TEST(GrantRootCheckTest, CurrentUserRulesCoverTheRealDirectories) {
  const GrantRootRules rules = GrantRootRules::ForCurrentUser();
  EXPECT_EQ(JudgeGrantRoot(ResolvedDirectory(base::GetHomeDir()), rules),
            GrantRootVerdict::kHoldsProtectedDirectory);
  base::FilePath windows;
  ASSERT_TRUE(base::PathService::Get(base::DIR_WINDOWS, &windows));
  EXPECT_EQ(JudgeGrantRoot(ResolvedDirectory(windows), rules),
            GrantRootVerdict::kSystemTree);
}

class WorkspaceGrantTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    workspace_ = base_.AppendASCII("Workspace");
    ASSERT_TRUE(base::CreateDirectory(workspace_));
    environment_.lock_dir = base_.AppendASCII("locks");
    environment_.temp_root = base_.AppendASCII("temp");
    ASSERT_TRUE(base::CreateDirectory(environment_.temp_root));
    environment_.lock_timeout = base::Seconds(30);
  }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  base::FilePath workspace_;
  GrantEnvironment environment_;
};

TEST_F(WorkspaceGrantTest, GrantsTheDerivedCapability) {
  const WorkspaceGrant grant =
      GrantWorkspaceWrite(workspace_, environment_, {});
  ASSERT_TRUE(grant.outcome.ok()) << grant.outcome.win32_error;
  EXPECT_TRUE(grant.outcome.wrote);
  EXPECT_EQ(grant.root, workspace_);
  ASSERT_TRUE(grant.capability.has_value());
  EXPECT_EQ(*grant.capability, *WorkspaceCapabilitySid(workspace_));
  const std::optional<GrantPresence> presence =
      ReadGrantPresence(workspace_, *grant.capability);
  ASSERT_TRUE(presence.has_value());
  EXPECT_TRUE(presence->complete());
}

TEST_F(WorkspaceGrantTest, OtherSpellingsReuseTheStandingGrant) {
  const WorkspaceGrant first =
      GrantWorkspaceWrite(workspace_, environment_, {});
  ASSERT_TRUE(first.outcome.ok());

  const base::FilePath shouted(FoldGrantPath(workspace_));
  const WorkspaceGrant second = GrantWorkspaceWrite(shouted, environment_, {});
  ASSERT_TRUE(second.outcome.ok());
  EXPECT_FALSE(second.outcome.wrote);
  EXPECT_EQ(second.root, workspace_);
  EXPECT_EQ(*second.capability, *first.capability);

  const base::FilePath link = base_.AppendASCII("alias");
  const std::optional<base::test::FilePathReparsePoint> alias =
      CreateJunction(link, workspace_);
  ASSERT_TRUE(alias.has_value());
  const WorkspaceGrant through_link =
      GrantWorkspaceWrite(link, environment_, {});
  ASSERT_TRUE(through_link.outcome.ok());
  EXPECT_FALSE(through_link.outcome.wrote);
  EXPECT_EQ(through_link.root, workspace_);
  EXPECT_EQ(*through_link.capability, *first.capability);
}

TEST_F(WorkspaceGrantTest, TooWideRootIsRefusedBeforeAnyEdit) {
  environment_.root_rules.held_directories.push_back(
      workspace_.AppendASCII("profile"));
  const WorkspaceGrant grant =
      GrantWorkspaceWrite(workspace_, environment_, {});
  EXPECT_EQ(grant.outcome.status, GrantStatus::kRootTooWide);
  EXPECT_FALSE(grant.outcome.wrote);
  ASSERT_TRUE(grant.capability.has_value());
  EXPECT_FALSE(NamesSid(ReadDaclEntries(workspace_), *grant.capability));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
  EXPECT_FALSE(base::PathExists(environment_.lock_dir));
}

TEST_F(WorkspaceGrantTest, WorkspaceHoldingTheTempRootIsRefused) {
  for (const base::FilePath& temp_root :
       {workspace_, workspace_.AppendASCII("build").AppendASCII("tmp")}) {
    ASSERT_TRUE(base::CreateDirectory(temp_root));
    environment_.temp_root = temp_root;
    const WorkspaceGrant grant =
        GrantWorkspaceWrite(workspace_, environment_, {});
    EXPECT_EQ(grant.outcome.status, GrantStatus::kTempRootInWorkspace)
        << temp_root;
    EXPECT_FALSE(grant.outcome.wrote);
    EXPECT_FALSE(NamesSid(ReadDaclEntries(workspace_), *grant.capability));
    EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
  }
}

TEST_F(WorkspaceGrantTest, WorkspaceBelowTheTempRootIsFine) {
  environment_.temp_root = base_;
  EXPECT_TRUE(GrantWorkspaceWrite(workspace_, environment_, {}).outcome.ok());
}

TEST_F(WorkspaceGrantTest, MissingWorkspaceIsRefused) {
  const WorkspaceGrant grant =
      GrantWorkspaceWrite(base_.AppendASCII("absent"), environment_, {});
  EXPECT_EQ(grant.outcome.status, GrantStatus::kNotADirectory);
  EXPECT_FALSE(grant.capability.has_value());
  const base::FilePath file = base_.AppendASCII("plain.txt");
  ASSERT_TRUE(base::WriteFile(file, "x"));
  EXPECT_EQ(GrantWorkspaceWrite(file, environment_, {}).outcome.status,
            GrantStatus::kNotADirectory);
  EXPECT_EQ(GrantWorkspaceWrite(base::FilePath(L"relative"), environment_, {})
                .outcome.status,
            GrantStatus::kNotADirectory);
}

TEST_F(WorkspaceGrantTest, RevokeTakesTheGrantAway) {
  ASSERT_TRUE(GrantWorkspaceWrite(workspace_, environment_, {}).outcome.ok());
  const WorkspaceGrant revoked =
      RevokeWorkspaceWrite(workspace_, environment_, {});
  ASSERT_TRUE(revoked.outcome.ok());
  EXPECT_TRUE(revoked.outcome.wrote);
  EXPECT_FALSE(NamesSid(ReadDaclEntries(workspace_), *revoked.capability));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
}

TEST(GrantEnvironmentTest, CurrentUserEnvironmentIsFilledIn) {
  const GrantEnvironment environment = GrantEnvironment::ForCurrentUser();
  EXPECT_TRUE(environment.lock_dir.IsAbsolute());
  EXPECT_TRUE(base::DirectoryExists(environment.temp_root));
  EXPECT_FALSE(environment.root_rules.held_directories.empty());
  EXPECT_FALSE(environment.root_rules.system_trees.empty());
  // The lock files are out of reach of a grant on the temp root's children.
  EXPECT_FALSE(GrantPathEqualsOrContains(environment.temp_root,
                                         environment.lock_dir));
}

}  // namespace

}  // namespace nexus
