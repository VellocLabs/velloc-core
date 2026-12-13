// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

#include <cstdint>
#include <optional>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/strings/string_util.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

class ConfinedWorkspaceTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    workspace_ = base_.AppendASCII("workspace");
    ASSERT_TRUE(base::CreateDirectory(workspace_.AppendASCII("a")));
    ASSERT_TRUE(base::WriteFile(workspace_.AppendASCII("a").AppendASCII("f"),
                                "x"));
    ASSERT_TRUE(base::WriteFile(workspace_.AppendASCII("g"), "y"));
    settings_.state_dir = base_.AppendASCII("state");
    settings_.temp_root = base_.AppendASCII("temp");
    ASSERT_TRUE(base::CreateDirectory(settings_.temp_root));
  }

  // The recorded roots; `base_` alone when the record cannot be read.
  std::vector<base::FilePath> Recorded() const {
    const std::optional<std::vector<PreparedRootEntry>> entries =
        PreparedRootRecord(settings_.state_dir).Read();
    if (!entries) {
      return {base_};
    }
    std::vector<base::FilePath> roots;
    for (const PreparedRootEntry& entry : *entries) {
      roots.push_back(entry.root);
    }
    return roots;
  }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  base::FilePath workspace_;
  ConfinedWorkspaceSettings settings_;
};

TEST_F(ConfinedWorkspaceTest, PrepareMakesTheWorkspaceReadyOnce) {
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));
  uint64_t last_done = 0;
  WorkspacePrepareOptions options;
  options.progress = base::BindRepeating(
      [](uint64_t* last, uint64_t done, uint64_t failed) {
        EXPECT_EQ(done, *last + 1);
        EXPECT_EQ(failed, 0u);
        *last = done;
      },
      &last_done);
  const WorkspacePrepareResult result =
      PrepareWorkspace(workspace_, settings_, options);
  ASSERT_TRUE(result.ready()) << result.reason;
  EXPECT_TRUE(result.changed);
  EXPECT_EQ(result.root, workspace_);
  EXPECT_EQ(result.objects_done, 4u);
  // An owner repair walks the tree once more before the grant.
  EXPECT_GE(last_done, 4u);
  const uint64_t reported = last_done;
  ASSERT_TRUE(result.write_root);
  EXPECT_EQ(*WriteCapabilityOf(result.write_root.get()),
            *WorkspaceCapabilitySid(workspace_));
  EXPECT_TRUE(IsWorkspacePrepared(workspace_));

  const WorkspacePrepareResult again =
      PrepareWorkspace(workspace_, settings_, options);
  EXPECT_TRUE(again.ready());
  EXPECT_FALSE(again.changed);
  ASSERT_TRUE(again.write_root);
  EXPECT_EQ(last_done, reported);
}

TEST_F(ConfinedWorkspaceTest, FileMadeLaterByAnOrdinaryProcessIsOpen) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  const base::FilePath late = workspace_.AppendASCII("a").AppendASCII("late");
  ASSERT_TRUE(base::WriteFile(late, "z"));
  EXPECT_TRUE(HasAce(ReadLabelEntries(late), SYSTEM_MANDATORY_LABEL_ACE_TYPE,
                     INHERITED_ACE, SYSTEM_MANDATORY_LABEL_NO_WRITE_UP,
                     LowLabelSid()));
}

TEST_F(ConfinedWorkspaceTest, CancelStopsAndALaterPrepareStartsOver) {
  WorkspacePrepareOptions options;
  options.cancelled = base::BindRepeating([] { return true; });
  const WorkspacePrepareResult cancelled =
      PrepareWorkspace(workspace_, settings_, options);
  EXPECT_EQ(cancelled.status, WorkspacePrepareStatus::kCancelled);
  EXPECT_FALSE(cancelled.write_root);
  EXPECT_LT(cancelled.objects_done, 4u);
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));

  const WorkspacePrepareResult ready =
      PrepareWorkspace(workspace_, settings_, {});
  EXPECT_TRUE(ready.ready());
  EXPECT_TRUE(ready.changed);
}

// The undo of a cancelled prepare that cannot revoke, here because another
// editor holds the root, still leaves the root no longer prepared.
TEST_F(ConfinedWorkspaceTest, UndoThatCannotRevokeStillUnmarksTheRoot) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> held = GrantPathLock::Acquire(
      settings_.state_dir.AppendASCII("locks"), workspace_, base::Seconds(5),
      &error);
  ASSERT_TRUE(held) << error;

  const WorkspacePrepareResult undone =
      UndoWorkspacePrepare(workspace_, settings_, base::TimeDelta());
  EXPECT_FALSE(undone.ready());
  EXPECT_EQ(undone.reason, "lock-unavailable");
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));

  held.reset();
  EXPECT_TRUE(RevokeWorkspace(workspace_, settings_, {}).ready());
}

TEST_F(ConfinedWorkspaceTest, UndoRevokesThePreparation) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  EXPECT_TRUE(UndoWorkspacePrepare(workspace_, settings_, base::Seconds(5))
                  .ready());
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));
}

TEST_F(ConfinedWorkspaceTest, RevokeUndoesThePreparation) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  const WorkspacePrepareResult revoked =
      RevokeWorkspace(workspace_, settings_, {});
  EXPECT_TRUE(revoked.ready()) << revoked.reason;
  EXPECT_TRUE(revoked.changed);
  EXPECT_FALSE(revoked.write_root);
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
}

TEST_F(ConfinedWorkspaceTest, RefusalsChangeNothing) {
  const WorkspacePrepareResult volume =
      PrepareWorkspace(base::FilePath(FILE_PATH_LITERAL("C:\\")), settings_, {});
  EXPECT_EQ(volume.status, WorkspacePrepareStatus::kTooWide);
  EXPECT_FALSE(volume.write_root);

  settings_.temp_root = workspace_.AppendASCII("a");
  const WorkspacePrepareResult inside =
      PrepareWorkspace(workspace_, settings_, {});
  EXPECT_EQ(inside.status, WorkspacePrepareStatus::kFailed);
  EXPECT_EQ(inside.reason, "temp-root-inside-workspace");
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());

  const WorkspacePrepareResult missing =
      PrepareWorkspace(base_.AppendASCII("absent"), settings_, {});
  EXPECT_EQ(missing.reason, "not-a-directory");
  EXPECT_FALSE(IsWorkspacePrepared(base_.AppendASCII("absent")));

  EXPECT_EQ(Recorded(), std::vector<base::FilePath>());
}

TEST_F(ConfinedWorkspaceTest, PrepareRecordsTheRootAndRevokeDropsIt) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  EXPECT_EQ(Recorded(), std::vector<base::FilePath>{workspace_});

  // Preparing again, under another spelling, lists the root once.
  ASSERT_TRUE(PrepareWorkspace(base::FilePath(base::ToUpperASCII(
                                   workspace_.value())),
                               settings_, {})
                  .ready());
  EXPECT_EQ(Recorded(), std::vector<base::FilePath>{workspace_});

  ASSERT_TRUE(RevokeWorkspace(workspace_, settings_, {}).ready());
  EXPECT_EQ(Recorded(), std::vector<base::FilePath>());
}

TEST_F(ConfinedWorkspaceTest, PrepareOfAPreparedRootListsItAgain) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  ASSERT_TRUE(PreparedRootRecord(settings_.state_dir).Remove(workspace_));
  const WorkspacePrepareResult again =
      PrepareWorkspace(workspace_, settings_, {});
  ASSERT_TRUE(again.ready());
  EXPECT_FALSE(again.changed);
  EXPECT_EQ(Recorded(), std::vector<base::FilePath>{workspace_});
}

TEST_F(ConfinedWorkspaceTest, RevokeOfAVanishedRootDropsIt) {
  ASSERT_TRUE(PrepareWorkspace(workspace_, settings_, {}).ready());
  ASSERT_TRUE(base::DeletePathRecursively(workspace_));
  EXPECT_EQ(RevokeWorkspace(workspace_, settings_, {}).reason,
            "not-a-directory");
  EXPECT_EQ(Recorded(), std::vector<base::FilePath>());
}

TEST_F(ConfinedWorkspaceTest, WorkspaceHoldingTheStateDirectoryIsRefused) {
  settings_.state_dir = workspace_.AppendASCII("a").AppendASCII("state");
  const WorkspacePrepareResult result =
      PrepareWorkspace(workspace_, settings_, {});
  EXPECT_EQ(result.status, WorkspacePrepareStatus::kFailed);
  EXPECT_EQ(result.reason, "state-dir-inside-workspace");
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
  EXPECT_FALSE(base::PathExists(settings_.state_dir));
}

}  // namespace

}  // namespace nexus
