// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/session_temp_dir.h"

#include <optional>
#include <utility>

#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/win/scoped_handle.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

class SessionTempDirTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    workspace_ = base_.AppendASCII("workspace");
    ASSERT_TRUE(base::CreateDirectory(workspace_));
    environment_.state_dir = base_.AppendASCII("state");
    environment_.temp_root = base_.AppendASCII("temp");
    ASSERT_TRUE(base::CreateDirectory(environment_.temp_root));
  }

  int EntriesInTempRoot() {
    int count = 0;
    base::FileEnumerator all(environment_.temp_root, false,
                             base::FileEnumerator::FILES |
                                 base::FileEnumerator::DIRECTORIES);
    for (base::FilePath entry = all.Next(); !entry.empty();
         entry = all.Next()) {
      ++count;
    }
    return count;
  }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  base::FilePath workspace_;
  ConfinedWorkspaceSettings environment_;
};

TEST_F(SessionTempDirTest, CreateMakesAGrantedDirectoryOfItsOwn) {
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(created.result.ready()) << created.result.reason;
  ASSERT_TRUE(created.dir.has_value());
  const SessionTempDir& dir = *created.dir;

  EXPECT_TRUE(base::DirectoryExists(dir.path()));
  EXPECT_EQ(dir.path().DirName(), environment_.temp_root);
  EXPECT_TRUE(dir.path().BaseName().value().starts_with(kSessionTempDirPrefix));
  const base::win::Sid* capability = WriteCapabilityOf(dir.write_root().get());
  ASSERT_TRUE(capability);
  EXPECT_EQ(*capability, *TempCapabilitySid(dir.path()));
  EXPECT_NE(*capability, *WorkspaceCapabilitySid(dir.path()));
  const std::optional<GrantPresence> presence =
      ReadGrantPresence(dir.path(), *capability);
  ASSERT_TRUE(presence.has_value());
  EXPECT_TRUE(presence->complete());
  // Nothing was granted on the temp root itself.
  EXPECT_FALSE(NamesSid(ReadDaclEntries(environment_.temp_root),
                        *capability));
  EXPECT_TRUE(ReadLabelEntries(environment_.temp_root).empty());
}

TEST_F(SessionTempDirTest, EverySessionGetsAnotherDirectoryAndCapability) {
  CreatedSessionTempDir first =
      SessionTempDir::Create(environment_, workspace_);
  CreatedSessionTempDir second =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(first.dir.has_value());
  ASSERT_TRUE(second.dir.has_value());
  EXPECT_NE(first.dir->path(), second.dir->path());
  const base::win::Sid* first_sid =
      WriteCapabilityOf(first.dir->write_root().get());
  EXPECT_NE(*first_sid, *WriteCapabilityOf(second.dir->write_root().get()));
  // One session's capability is not on the other's directory.
  EXPECT_FALSE(NamesSid(ReadDaclEntries(second.dir->path()), *first_sid));
}

TEST_F(SessionTempDirTest, ReleaseRemovesTheDirectoryAndItsContents) {
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(created.dir.has_value());
  const base::FilePath path = created.dir->path();
  ASSERT_TRUE(base::CreateDirectory(path.AppendASCII("cache")));
  ASSERT_TRUE(
      base::WriteFile(path.AppendASCII("cache").AppendASCII("f"), "x"));

  const WorkspacePrepareResult released = created.dir->Release(environment_);
  EXPECT_TRUE(released.ready()) << released.reason;
  EXPECT_FALSE(base::PathExists(path));
  EXPECT_EQ(EntriesInTempRoot(), 0);
  // A second release has nothing left to do.
  EXPECT_TRUE(created.dir->Release(environment_).ready());
}

TEST_F(SessionTempDirTest, ReleaseOfADirectoryRemovedFromOutsideSucceeds) {
  CreatedSessionTempDir second =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(second.dir.has_value());
  ASSERT_TRUE(base::DeletePathRecursively(second.dir->path()));
  const WorkspacePrepareResult released = second.dir->Release(environment_);
  EXPECT_TRUE(released.ready()) << released.reason;
  EXPECT_EQ(EntriesInTempRoot(), 0);
}

TEST_F(SessionTempDirTest, SweepRemovesAMarkerWithoutItsDirectory) {
  const base::FilePath orphan =
      environment_.temp_root.Append(L"velloc-sbx-0123456789abcdef.live");
  ASSERT_TRUE(base::WriteFile(orphan, ""));
  CreatedSessionTempDir live =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(live.dir.has_value());

  RemoveAbandonedSessionTempDirs(environment_.temp_root);
  EXPECT_FALSE(base::PathExists(orphan));
  EXPECT_TRUE(base::DirectoryExists(live.dir->path()));
  EXPECT_EQ(EntriesInTempRoot(), 2);
}

TEST_F(SessionTempDirTest, WorkspaceHoldingTheTempRootIsRefused) {
  for (const base::FilePath& workspace : {environment_.temp_root, base_}) {
    CreatedSessionTempDir created =
        SessionTempDir::Create(environment_, workspace);
    EXPECT_EQ(created.result.reason, "temp-root-inside-workspace") << workspace;
    EXPECT_FALSE(created.dir.has_value());
  }
  EXPECT_EQ(EntriesInTempRoot(), 0);
  EXPECT_FALSE(base::PathExists(environment_.state_dir));
}

TEST_F(SessionTempDirTest, MissingTempRootFailsCleanly) {
  environment_.temp_root = base_.AppendASCII("absent");
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  EXPECT_EQ(created.result.reason, "temp-dir-unavailable");
  EXPECT_FALSE(created.dir.has_value());
}

TEST_F(SessionTempDirTest, FailedGrantLeavesNoDirectoryBehind) {
  // A plain file where the lock directory should be makes the grant fail
  // after the directory was created.
  ASSERT_TRUE(base::CreateDirectory(environment_.state_dir));
  ASSERT_TRUE(base::WriteFile(environment_.state_dir.AppendASCII("locks"),
                              "not a directory"));
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  EXPECT_EQ(created.result.reason, "lock-unavailable");
  EXPECT_FALSE(created.dir.has_value());
  EXPECT_EQ(EntriesInTempRoot(), 0);
}

TEST_F(SessionTempDirTest, SweepRemovesAbandonedDirectoriesOnly) {
  CreatedSessionTempDir live =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(live.dir.has_value());
  const base::FilePath live_path = live.dir->path();

  // What a crashed run leaves: the directory, no marker.
  const base::FilePath crashed =
      environment_.temp_root.Append(L"velloc-sbx-0123456789abcdef");
  ASSERT_TRUE(base::CreateDirectory(crashed.AppendASCII("deep")));
  ASSERT_TRUE(base::WriteFile(crashed.AppendASCII("deep").AppendASCII("f"),
                              "x"));
  // Someone else's directory, and a file that merely carries the prefix.
  const base::FilePath foreign = environment_.temp_root.AppendASCII("other");
  const base::FilePath prefixed_file =
      environment_.temp_root.Append(L"velloc-sbx-notes.txt");
  ASSERT_TRUE(base::CreateDirectory(foreign));
  ASSERT_TRUE(base::WriteFile(prefixed_file, "x"));

  const TempSweepResult swept =
      RemoveAbandonedSessionTempDirs(environment_.temp_root);
  EXPECT_EQ(swept.removed, 1u);
  EXPECT_EQ(swept.in_use, 1u);
  EXPECT_EQ(swept.failed, 0u);
  EXPECT_FALSE(base::PathExists(crashed));
  EXPECT_TRUE(base::DirectoryExists(live_path));
  EXPECT_TRUE(base::DirectoryExists(foreign));
  EXPECT_TRUE(base::PathExists(prefixed_file));

  // An owner that goes away without releasing leaves its directory to the
  // next sweep.
  live.dir.reset();
  EXPECT_TRUE(base::DirectoryExists(live_path));
  const TempSweepResult again =
      RemoveAbandonedSessionTempDirs(environment_.temp_root);
  EXPECT_EQ(again.removed, 1u);
  EXPECT_EQ(again.in_use, 0u);
  EXPECT_FALSE(base::PathExists(live_path));
}

TEST_F(SessionTempDirTest, ReleaseLeavesTheWorkspaceGrant) {
  const WorkspacePrepareResult workspace =
      PrepareWorkspace(workspace_, environment_, {});
  ASSERT_TRUE(workspace.ready()) << workspace.reason;
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(created.dir.has_value());
  ASSERT_TRUE(created.dir->Release(environment_).ready());
  EXPECT_TRUE(IsWorkspacePrepared(workspace_));
}

TEST_F(SessionTempDirTest, ReleaseReportsAFileItCannotDelete) {
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(created.dir.has_value());
  const base::FilePath path = created.dir->path();
  const base::FilePath busy = path.AppendASCII("busy.txt");
  ASSERT_TRUE(base::WriteFile(busy, "x"));
  base::win::ScopedHandle held(
      ::CreateFileW(busy.value().c_str(), GENERIC_READ, FILE_SHARE_READ,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(held.is_valid());

  const base::win::Sid capability =
      WriteCapabilityOf(created.dir->write_root().get())->Clone();
  const WorkspacePrepareResult released = created.dir->Release(environment_);
  EXPECT_EQ(released.reason, "temp-dir-not-removed");
  ASSERT_TRUE(base::PathExists(busy));
  // The capability is gone even though the directory is not.
  EXPECT_FALSE(NamesSid(ReadDaclEntries(busy), capability));

  held.Close();
  const TempSweepResult swept =
      RemoveAbandonedSessionTempDirs(environment_.temp_root);
  EXPECT_EQ(swept.removed, 1u);
  EXPECT_FALSE(base::PathExists(path));
}

TEST_F(SessionTempDirTest, MovedObjectKeepsTheDirectoryAlive) {
  CreatedSessionTempDir created =
      SessionTempDir::Create(environment_, workspace_);
  ASSERT_TRUE(created.dir.has_value());
  SessionTempDir moved = std::move(*created.dir);
  created.dir.reset();
  EXPECT_EQ(RemoveAbandonedSessionTempDirs(environment_.temp_root).in_use, 1u);
  EXPECT_TRUE(moved.Release(environment_).ready());
}

}  // namespace

}  // namespace nexus
