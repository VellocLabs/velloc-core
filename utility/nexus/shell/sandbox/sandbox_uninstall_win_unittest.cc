// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/sandbox_uninstall_win.h"

#include <windows.h>

#include <optional>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/time/time.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/session_temp_dir.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

class SandboxUninstallTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    settings_.state_dir = base_.AppendASCII("state");
    settings_.temp_root = base_.AppendASCII("temp");
    ASSERT_TRUE(base::CreateDirectory(settings_.temp_root));
  }

  // A prepared workspace with a file and a folder in it.
  base::FilePath Prepared(const char* name) {
    const base::FilePath dir = base_.AppendASCII(name);
    EXPECT_TRUE(base::CreateDirectory(dir.AppendASCII("sub")));
    EXPECT_TRUE(base::WriteFile(dir.AppendASCII("sub").AppendASCII("f"), "x"));
    EXPECT_TRUE(PrepareWorkspace(dir, settings_, {}).ready());
    return dir;
  }

  // True when nothing below `dir` carries a label any more.
  static bool Unlabelled(const base::FilePath& dir) {
    return ReadLabelEntries(dir).empty() &&
           ReadLabelEntries(dir.AppendASCII("sub")).empty() &&
           ReadLabelEntries(dir.AppendASCII("sub").AppendASCII("f")).empty();
  }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  ConfinedWorkspaceSettings settings_;
};

TEST_F(SandboxUninstallTest, NothingPreparedIsAQuietSuccess) {
  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.revoked, 0u);
  EXPECT_EQ(result.failed, 0u);
  EXPECT_FALSE(result.timed_out);
  EXPECT_FALSE(result.record_unreadable);
  EXPECT_TRUE(result.state_removed);
}

TEST_F(SandboxUninstallTest, RevokesEveryRecordedRootAndRemovesTheState) {
  const base::FilePath one = Prepared("one");
  const base::FilePath two = Prepared("two");
  ASSERT_FALSE(Unlabelled(one));
  ASSERT_FALSE(Unlabelled(two));
  ASSERT_TRUE(base::PathExists(PreparedRootRecord::FileFor(settings_.state_dir)));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.revoked, 2u);
  EXPECT_EQ(result.failed, 0u);
  EXPECT_FALSE(result.timed_out);
  for (const base::FilePath& dir : {one, two}) {
    EXPECT_FALSE(IsWorkspacePrepared(dir)) << dir;
    EXPECT_TRUE(Unlabelled(dir)) << dir;
    EXPECT_TRUE(base::PathExists(dir.AppendASCII("sub").AppendASCII("f")));
  }
  // The record and the lock files go with the state directory.
  EXPECT_TRUE(result.state_removed);
  EXPECT_FALSE(base::PathExists(settings_.state_dir));
}

TEST_F(SandboxUninstallTest, MissingAndAlreadyRevokedRootsAreSkipped) {
  const base::FilePath gone = Prepared("gone");
  const base::FilePath revoked = Prepared("revoked");
  const base::FilePath kept = Prepared("kept");
  ASSERT_TRUE(base::DeletePathRecursively(gone));
  // Revoked once already, yet listed again: nothing is left to undo.
  ASSERT_TRUE(RevokeWorkspace(revoked, settings_, {}).ready());
  bool added = false;
  ASSERT_TRUE(PreparedRootRecord(settings_.state_dir).Add(revoked, &added));
  ASSERT_EQ(PreparedRootRecord(settings_.state_dir).Read()->size(), 3u);

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.missing, 1u);
  EXPECT_EQ(result.revoked, 2u);
  EXPECT_EQ(result.failed, 0u);
  EXPECT_TRUE(Unlabelled(kept));
  EXPECT_TRUE(result.state_removed);
}

// A fenced root keeps no entry for its capability or the fence marker, on
// the root or below it.
TEST_F(SandboxUninstallTest, AFencedRootLosesEveryFenceEntry) {
  const base::FilePath dir = Prepared("fenced");
  const std::optional<base::win::Sid> capability = WorkspaceCapabilitySid(dir);
  ASSERT_TRUE(capability);
  ASSERT_TRUE(NamesSid(ReadDaclEntries(dir), FenceMarkerSid()));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.revoked, 1u);
  EXPECT_TRUE(Unlabelled(dir));
  for (const base::FilePath& path :
       {dir, dir.AppendASCII("sub"), dir.AppendASCII("sub").AppendASCII("f")}) {
    EXPECT_FALSE(NamesSid(ReadDaclEntries(path), FenceMarkerSid())) << path;
    EXPECT_FALSE(NamesSid(ReadDaclEntries(path), *capability)) << path;
  }
  EXPECT_TRUE(result.local_low_cleared);
}

// The deny-local-low entry goes too; a stand-in folder takes the place of
// the real LocalLow.
TEST_F(SandboxUninstallTest, TheLocalLowEntryIsTakenOff) {
  settings_.local_low_dir = base_.AppendASCII("local-low");
  const base::FilePath inner = settings_.local_low_dir.AppendASCII("app");
  ASSERT_TRUE(base::CreateDirectory(inner));
  const base::FilePath dir = base_.AppendASCII("fenced");
  ASSERT_TRUE(base::CreateDirectory(dir));
  WorkspacePrepareOptions options;
  options.shape = ConfinementShape::kFence;
  options.deny_local_low = true;
  ASSERT_TRUE(PrepareWorkspace(dir, settings_, options).ready());
  ASSERT_TRUE(HasFenceMarkerDeny(settings_.local_low_dir));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.revoked, 1u);
  EXPECT_TRUE(result.local_low_cleared);
  EXPECT_FALSE(HasFenceMarkerDeny(settings_.local_low_dir));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(settings_.local_low_dir),
                        FenceMarkerSid()));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(inner), FenceMarkerSid()));
}

TEST_F(SandboxUninstallTest, ARenamedRootIsRevokedWhereItIsNow) {
  const base::FilePath before = Prepared("before");
  const base::FilePath after = base_.AppendASCII("after");
  ASSERT_TRUE(base::Move(before, after));
  ASSERT_FALSE(Unlabelled(after));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.revoked, 1u);
  EXPECT_EQ(result.missing, 0u);
  EXPECT_TRUE(Unlabelled(after));
  EXPECT_FALSE(
      NamesSid(ReadDaclEntries(after), *WorkspaceCapabilitySid(before)));
  EXPECT_TRUE(result.state_removed);
}

TEST_F(SandboxUninstallTest, ABudgetThatRanOutKeepsTheRecord) {
  const base::FilePath one = Prepared("one");
  const SandboxUninstallResult result =
      RemoveSandboxPreparation(settings_, base::TimeDelta());
  EXPECT_TRUE(result.timed_out);
  EXPECT_EQ(result.revoked, 0u);
  EXPECT_FALSE(result.state_removed);
  const std::optional<std::vector<PreparedRootEntry>> left =
      PreparedRootRecord(settings_.state_dir).Read();
  ASSERT_TRUE(left);
  ASSERT_EQ(left->size(), 1u);
  EXPECT_EQ(left->front().root, one);
  EXPECT_TRUE(IsWorkspacePrepared(one));

  // A later run with time to spare finishes the job.
  EXPECT_EQ(RemoveSandboxPreparation(settings_).revoked, 1u);
  EXPECT_TRUE(Unlabelled(one));
}

TEST_F(SandboxUninstallTest, AForgedLineLeavesAForeignLabelAlone) {
  // A directory labelled Low by someone else, for another capability.
  const base::FilePath foreign = base_.AppendASCII("foreign");
  ASSERT_TRUE(base::CreateDirectory(foreign));
  GrantOptions options;
  options.lock_dir = base_.AppendASCII("other-locks");
  ASSERT_TRUE(GrantWriteCapability(foreign, base::win::Sid::GenerateRandomSid(),
                                   options)
                  .ok());
  const std::vector<TestAce> before = ReadDaclEntries(foreign);
  bool added = false;
  ASSERT_TRUE(PreparedRootRecord(settings_.state_dir).Add(foreign, &added));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.failed, 0u);
  EXPECT_EQ(ReadDaclEntries(foreign), before);
  EXPECT_FALSE(ReadLabelEntries(foreign).empty());
}

TEST_F(SandboxUninstallTest, AnUnreadableRecordRevokesNothingAndKeepsState) {
  const base::FilePath one = Prepared("one");
  const base::FilePath file = PreparedRootRecord::FileFor(settings_.state_dir);
  ASSERT_TRUE(base::DeleteFile(file));
  ASSERT_TRUE(base::CreateDirectory(file));
  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_TRUE(result.record_unreadable);
  EXPECT_EQ(result.revoked, 0u);
  EXPECT_TRUE(IsWorkspacePrepared(one));
  EXPECT_FALSE(result.state_removed);
  EXPECT_TRUE(base::PathExists(settings_.state_dir));
}

TEST_F(SandboxUninstallTest, AHeldDirectoryLockCannotOutlastTheBudget) {
  const base::FilePath one = Prepared("one");
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> held =
      GrantPathLock::Acquire(settings_.state_dir.AppendASCII("locks"), one,
                             base::Seconds(5), &error);
  ASSERT_TRUE(held) << error;

  const base::TimeTicks start = base::TimeTicks::Now();
  const SandboxUninstallResult result =
      RemoveSandboxPreparation(settings_, base::Milliseconds(300));
  EXPECT_LT(base::TimeTicks::Now() - start, base::Seconds(5));
  EXPECT_TRUE(result.timed_out);
  EXPECT_FALSE(result.state_removed);
  EXPECT_TRUE(IsWorkspacePrepared(one));
}

TEST_F(SandboxUninstallTest, ARenamedRootRevokedByItsOldNameStaysListed) {
  const base::FilePath before = Prepared("before");
  const base::FilePath after = base_.AppendASCII("after");
  ASSERT_TRUE(base::Move(before, after));
  EXPECT_EQ(RevokeWorkspace(before, settings_, {}).reason, "not-a-directory");

  EXPECT_EQ(RemoveSandboxPreparation(settings_).revoked, 1u);
  EXPECT_TRUE(Unlabelled(after));
}

TEST_F(SandboxUninstallTest, AbandonedSessionTempDirectoriesAreRemoved) {
  const base::FilePath workspace = base_.AppendASCII("workspace");
  ASSERT_TRUE(base::CreateDirectory(workspace));
  base::FilePath abandoned;
  {
    CreatedSessionTempDir created = SessionTempDir::Create(settings_, workspace);
    ASSERT_TRUE(created.result.ready()) << created.result.reason;
    abandoned = created.dir->path();
  }
  ASSERT_TRUE(base::DirectoryExists(abandoned));

  const SandboxUninstallResult result = RemoveSandboxPreparation(settings_);
  EXPECT_EQ(result.temp.removed, 1u);
  EXPECT_FALSE(base::PathExists(abandoned));
}

}  // namespace

}  // namespace nexus
