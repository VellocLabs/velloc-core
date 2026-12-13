// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/time/time.h"
#include "base/win/security_descriptor.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

constexpr BYTE kToAll = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

// The first two entries of `path` are the fence of `capability`, with
// `flags` on both.
void ExpectFenceInFront(const base::FilePath& path,
                        const base::win::Sid& capability,
                        BYTE flags) {
  const std::vector<TestAce> entries = ReadDaclEntries(path);
  ASSERT_GE(entries.size(), 2u) << path;
  const TestAce allow = {ACCESS_ALLOWED_ACE_TYPE, flags, kWriteGrantAccessMask,
                         capability.ToSddlString().value()};
  const TestAce deny = {ACCESS_DENIED_ACE_TYPE, flags, kFenceDenyAccessMask,
                        FenceMarkerSid().ToSddlString().value()};
  EXPECT_EQ(entries[0], allow) << path;
  EXPECT_EQ(entries[1], deny) << path;
}

size_t CountNaming(const base::FilePath& path, const base::win::Sid& sid) {
  const std::wstring text = sid.ToSddlString().value();
  size_t count = 0;
  for (const TestAce& entry : ReadDaclEntries(path)) {
    count += entry.sid == text;
  }
  return count;
}

class FenceGrantTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    root_ = base_.AppendASCII("workspace");
    ASSERT_TRUE(base::CreateDirectory(root_));
    std::optional<base::win::SecurityDescriptor> descriptor =
        base::win::SecurityDescriptor::FromSddl(TestWorkspaceDacl());
    ASSERT_TRUE(descriptor.has_value());
    ASSERT_TRUE(descriptor->WriteToFile(
        root_, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION));
    ASSERT_TRUE(base::CreateDirectory(root_.AppendASCII("old-dir")));
    ASSERT_TRUE(base::WriteFile(root_.AppendASCII("old-file.txt"), "a"));
    options_.lock_dir = base_.AppendASCII("locks");
    options_.lock_timeout = base::Seconds(30);
    options_.shape = GrantShape::kFence;
    capability_ = WorkspaceCapabilitySid(root_);
    ASSERT_TRUE(capability_.has_value());
  }

  const base::win::Sid& capability() const { return *capability_; }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  base::FilePath root_;
  GrantOptions options_;
  std::optional<base::win::Sid> capability_;
};

TEST_F(FenceGrantTest, TheFenceLeadsTheRootInOrder) {
  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(outcome.ok()) << outcome.win32_error;
  ExpectFenceInFront(root_, capability(), kToAll);
  const std::vector<TestAce> entries = ReadDaclEntries(root_);
  ASSERT_GE(entries.size(), 4u);
  // The owner keeps reading and changing the list, and nothing more: the
  // implicit owner rights would otherwise let a fenced child rewrite it.
  const TestAce owner_rights = {ACCESS_ALLOWED_ACE_TYPE, kToAll,
                                kOwnerRightsAccessMask, L"S-1-3-4"};
  EXPECT_EQ(entries[2], owner_rights);
  const TestAce guard = {ACCESS_DENIED_ACE_TYPE, CONTAINER_INHERIT_ACE,
                         FILE_DELETE_CHILD,
                         EveryoneSid().ToSddlString().value()};
  EXPECT_EQ(entries[3], guard);
  EXPECT_EQ(CountNaming(root_, capability()), 1u);
  EXPECT_EQ(CountNaming(root_, FenceMarkerSid()), 1u);

  const std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence);
  EXPECT_TRUE(presence->CompleteFor(GrantShape::kFence));
  EXPECT_FALSE(presence->CompleteFor(GrantShape::kPlain));

  // Already in place: nothing is written.
  const GrantOutcome again = GrantWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(again.ok());
  EXPECT_FALSE(again.wrote);
}

TEST_F(FenceGrantTest, ObjectsBelowKeepTheOrder) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  constexpr BYTE kInheritedFile = INHERITED_ACE;
  constexpr BYTE kInheritedDir = INHERITED_ACE | kToAll;
  // Reached by the grant's walk.
  ExpectFenceInFront(root_.AppendASCII("old-file.txt"), capability(),
                     kInheritedFile);
  ExpectFenceInFront(root_.AppendASCII("old-dir"), capability(),
                     kInheritedDir);
  // Created after it.
  const base::FilePath dir = root_.AppendASCII("new-dir");
  const base::FilePath deep = dir.AppendASCII("deeper");
  ASSERT_TRUE(base::CreateDirectory(deep));
  ASSERT_TRUE(base::WriteFile(root_.AppendASCII("new-file.txt"), "b"));
  ASSERT_TRUE(base::WriteFile(deep.AppendASCII("leaf.txt"), "c"));
  ExpectFenceInFront(root_.AppendASCII("new-file.txt"), capability(),
                     kInheritedFile);
  ExpectFenceInFront(dir, capability(), kInheritedDir);
  ExpectFenceInFront(deep, capability(), kInheritedDir);
  ExpectFenceInFront(deep.AppendASCII("leaf.txt"), capability(),
                     kInheritedFile);
}

TEST_F(FenceGrantTest, ACanonicalReorderIsSeenAndRepaired) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  ASSERT_TRUE(ReorderDaclCanonically(root_)) << ::GetLastError();
  // Denies first: the marker's deny now comes before the root's own allow.
  const std::vector<TestAce> entries = ReadDaclEntries(root_);
  ASSERT_FALSE(entries.empty());
  EXPECT_EQ(entries[0].type, ACCESS_DENIED_ACE_TYPE);

  std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence);
  EXPECT_TRUE(presence->complete());
  EXPECT_TRUE(presence->fence_deny);
  EXPECT_FALSE(presence->fence_in_front);
  EXPECT_FALSE(presence->CompleteFor(GrantShape::kFence));

  const GrantOutcome repaired =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(repaired.ok()) << repaired.win32_error;
  EXPECT_TRUE(repaired.wrote);
  ExpectFenceInFront(root_, capability(), kToAll);
  EXPECT_EQ(CountNaming(root_, capability()), 1u);
  EXPECT_EQ(CountNaming(root_, FenceMarkerSid()), 1u);
  presence = ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence);
  EXPECT_TRUE(presence->CompleteFor(GrantShape::kFence));
}

TEST_F(FenceGrantTest, EachLayoutReplacesTheOther) {
  GrantOptions relaxed = options_;
  relaxed.shape = GrantShape::kPlain;
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), relaxed).ok());
  std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence);
  EXPECT_FALSE(presence->fence_deny);
  EXPECT_FALSE(presence->CompleteFor(GrantShape::kFence));

  const GrantOutcome fenced =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(fenced.ok());
  EXPECT_TRUE(fenced.wrote);
  ExpectFenceInFront(root_, capability(), kToAll);
  EXPECT_EQ(CountNaming(root_, capability()), 1u);

  // The plain layout takes every fence entry away again.
  const GrantOutcome plain = GrantWriteCapability(root_, capability(), relaxed);
  ASSERT_TRUE(plain.ok());
  EXPECT_TRUE(plain.wrote);
  EXPECT_EQ(CountNaming(root_, capability()), 1u);
  EXPECT_EQ(CountNaming(root_, FenceMarkerSid()), 0u);
  EXPECT_FALSE(NamesSid(ReadDaclEntries(root_.AppendASCII("old-dir")),
                        FenceMarkerSid()));
  presence = ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence);
  EXPECT_FALSE(presence->owner_rights);
  EXPECT_TRUE(presence->CompleteFor(GrantShape::kPlain));
}

TEST_F(FenceGrantTest, RevokeLeavesNoFenceEntryAnywhere) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  const base::FilePath dir = root_.AppendASCII("new-dir");
  ASSERT_TRUE(base::CreateDirectory(dir));
  ASSERT_TRUE(base::WriteFile(dir.AppendASCII("leaf.txt"), "c"));

  // Whichever shape is current, the revoke takes the fence away.
  for (GrantShape shape : {GrantShape::kPlain, GrantShape::kFence}) {
    GrantOptions revoke = options_;
    revoke.shape = shape;
    if (shape == GrantShape::kFence) {
      ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
    }
    ASSERT_TRUE(RevokeWriteCapability(root_, capability(), revoke).ok());
    for (const base::FilePath& path :
         {root_, root_.AppendASCII("old-file.txt"), root_.AppendASCII("old-dir"),
          dir, dir.AppendASCII("leaf.txt")}) {
      EXPECT_FALSE(NamesSid(ReadDaclEntries(path), capability())) << path;
      EXPECT_FALSE(NamesSid(ReadDaclEntries(path), FenceMarkerSid())) << path;
    }
    EXPECT_TRUE(ReadLabelEntries(root_).empty());
  }
}

TEST_F(FenceGrantTest, TheMarkerIsFixedAndNoCapability) {
  EXPECT_EQ(FenceMarkerSid().ToSddlString(), FenceMarkerSid().ToSddlString());
  EXPECT_FALSE(IsWriteCapabilitySid(FenceMarkerSid().GetPSID()));
  EXPECT_FALSE(FenceMarkerSid().Equal(capability().GetPSID()));
  // S-1-4-<kind>-<four words>.
  EXPECT_TRUE(FenceMarkerSid().ToSddlString().value().starts_with(L"S-1-4-"));
}

class FenceReadinessTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(scratch_.GetPath());
    workspace_ = base_.AppendASCII("workspace");
    ASSERT_TRUE(base::CreateDirectory(workspace_.AppendASCII("a")));
    settings_.state_dir = base_.AppendASCII("state");
    settings_.temp_root = base_.AppendASCII("temp");
    ASSERT_TRUE(base::CreateDirectory(settings_.temp_root));
    // A stand-in: no test touches the real LocalLow folder.
    settings_.local_low_dir = base_.AppendASCII("local-low");
    ASSERT_TRUE(base::CreateDirectory(settings_.local_low_dir));
  }

  WorkspacePrepareResult Prepare(ConfinementShape shape,
                                 bool deny_local_low = false) {
    WorkspacePrepareOptions options;
    options.shape = shape;
    options.deny_local_low = deny_local_low;
    return PrepareWorkspace(workspace_, settings_, options);
  }

  WorkspaceReadiness Readiness(ConfinementShape shape) {
    return ReadWorkspaceReadiness(workspace_, shape, settings_);
  }

  base::ScopedTempDir scratch_;
  base::FilePath base_;
  base::FilePath workspace_;
  ConfinedWorkspaceSettings settings_;
};

TEST_F(FenceReadinessTest, AReorderedRootIsNotPreparedUntilPreparedAgain) {
  EXPECT_EQ(Readiness(ConfinementShape::kFence).reason, "not-prepared");
  ASSERT_TRUE(Prepare(ConfinementShape::kFence).ready());
  WorkspaceReadiness readiness = Readiness(ConfinementShape::kFence);
  EXPECT_TRUE(readiness.prepared);
  EXPECT_EQ(readiness.reason, "");
  EXPECT_TRUE(IsWorkspacePrepared(workspace_));

  ASSERT_TRUE(ReorderDaclCanonically(workspace_)) << ::GetLastError();
  readiness = Readiness(ConfinementShape::kFence);
  EXPECT_FALSE(readiness.prepared);
  EXPECT_EQ(readiness.reason, "acl-reordered");
  EXPECT_TRUE(readiness.prepared_shapes.empty());
  EXPECT_FALSE(IsWorkspacePrepared(workspace_));

  const WorkspacePrepareResult repaired = Prepare(ConfinementShape::kFence);
  ASSERT_TRUE(repaired.ready()) << repaired.reason;
  EXPECT_TRUE(repaired.changed);
  EXPECT_TRUE(Readiness(ConfinementShape::kFence).prepared);
  ExpectFenceInFront(workspace_, *WorkspaceCapabilitySid(workspace_), kToAll);
}

// Each prepare leaves the entries of its own shape and no other, and the
// root then serves that shape only.
TEST_F(FenceReadinessTest, SwitchingTheShapeLeavesOnlyTheNewShapesEntries) {
  const base::win::Sid sid = *WorkspaceCapabilitySid(workspace_);
  const base::FilePath child = workspace_.AppendASCII("a");
  for (ConfinementShape shape :
       {ConfinementShape::kRelaxed, ConfinementShape::kFence,
        ConfinementShape::kStrict, ConfinementShape::kFence,
        ConfinementShape::kRelaxed}) {
    SCOPED_TRACE(ConfinementShapeId(shape));
    const WorkspacePrepareResult prepared = Prepare(shape);
    ASSERT_TRUE(prepared.ready()) << prepared.reason;
    const bool fenced = shape == ConfinementShape::kFence;
    EXPECT_EQ(CountNaming(workspace_, sid), 1u);
    EXPECT_EQ(CountNaming(workspace_, FenceMarkerSid()), fenced ? 1u : 0u);
    EXPECT_EQ(NamesSid(ReadDaclEntries(child), FenceMarkerSid()), fenced);
    std::optional<GrantPresence> presence = ReadGrantPresence(workspace_, sid);
    ASSERT_TRUE(presence);
    EXPECT_EQ(presence->owner_rights, fenced);
    if (fenced) {
      ExpectFenceInFront(workspace_, sid, kToAll);
    }

    for (ConfinementShape asked :
         {ConfinementShape::kFence, ConfinementShape::kRelaxed,
          ConfinementShape::kStrict}) {
      const bool serves =
          fenced == (asked == ConfinementShape::kFence);
      const WorkspaceReadiness readiness = Readiness(asked);
      EXPECT_EQ(readiness.prepared, serves) << ConfinementShapeId(asked);
      EXPECT_EQ(readiness.reason, serves ? "" : "workspace-shape-mismatch")
          << ConfinementShapeId(asked);
    }
  }
}

TEST_F(FenceReadinessTest, DenyLocalLowFollowsTheFencedPrepare) {
  const base::FilePath inner = settings_.local_low_dir.AppendASCII("app");
  ASSERT_TRUE(base::CreateDirectory(inner));
  EXPECT_FALSE(HasFenceMarkerDeny(settings_.local_low_dir));

  ASSERT_TRUE(Prepare(ConfinementShape::kFence, /*deny_local_low=*/true)
                  .ready());
  EXPECT_TRUE(HasFenceMarkerDeny(settings_.local_low_dir));
  EXPECT_TRUE(Readiness(ConfinementShape::kFence).deny_local_low);
  const std::vector<TestAce> entries =
      ReadDaclEntries(settings_.local_low_dir);
  ASSERT_GE(entries.size(), 2u);
  const TestAce deny = {ACCESS_DENIED_ACE_TYPE, kToAll, kFenceDenyAccessMask,
                        FenceMarkerSid().ToSddlString().value()};
  EXPECT_EQ(entries[0], deny);
  EXPECT_TRUE(NamesSid(ReadDaclEntries(inner), FenceMarkerSid()));

  // Asked again without the option, the prepare takes the entry away.
  ASSERT_TRUE(Prepare(ConfinementShape::kFence).ready());
  EXPECT_FALSE(HasFenceMarkerDeny(settings_.local_low_dir));
  EXPECT_FALSE(Readiness(ConfinementShape::kFence).deny_local_low);
  EXPECT_FALSE(NamesSid(ReadDaclEntries(settings_.local_low_dir),
                        FenceMarkerSid()));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(inner), FenceMarkerSid()));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(settings_.local_low_dir),
                        *base::win::Sid::FromSddlString(L"S-1-3-4")));
}

// A LocalLow step that fails ends the prepare before the root is touched.
TEST_F(FenceReadinessTest, AFailedLocalLowStepLeavesTheRootUnprepared) {
  settings_.local_low_dir = base_.AppendASCII("no-such-folder");
  const WorkspacePrepareResult result =
      Prepare(ConfinementShape::kFence, /*deny_local_low=*/true);
  EXPECT_FALSE(result.ready());
  EXPECT_EQ(result.reason, "local-low-deny-failed");
  EXPECT_FALSE(NamesSid(ReadDaclEntries(workspace_),
                        *WorkspaceCapabilitySid(workspace_)));
  EXPECT_TRUE(ReadLabelEntries(workspace_).empty());
  EXPECT_EQ(Readiness(ConfinementShape::kFence).reason, "not-prepared");
}

// The entry is found, and taken off, wherever another tool moved it.
TEST_F(FenceReadinessTest, ALocalLowEntryBehindAnotherDenyIsStillTakenOff) {
  ASSERT_TRUE(Prepare(ConfinementShape::kFence, /*deny_local_low=*/true)
                  .ready());
  std::optional<base::win::SecurityDescriptor> descriptor =
      base::win::SecurityDescriptor::FromFile(settings_.local_low_dir,
                                              DACL_SECURITY_INFORMATION);
  ASSERT_TRUE(descriptor);
  std::wstring sddl =
      descriptor->ToSddl(DACL_SECURITY_INFORMATION).value_or(L"");
  const size_t first_entry = sddl.find(L'(');
  ASSERT_NE(first_entry, std::wstring::npos) << sddl;
  sddl.insert(first_entry, L"(D;OICI;FW;;;S-1-5-21-1-2-3-4)");
  std::optional<base::win::SecurityDescriptor> moved =
      base::win::SecurityDescriptor::FromSddl(sddl);
  ASSERT_TRUE(moved) << sddl;
  ASSERT_TRUE(moved->WriteToFile(settings_.local_low_dir,
                                 DACL_SECURITY_INFORMATION));
  ASSERT_NE(ReadDaclEntries(settings_.local_low_dir)[0].sid,
            FenceMarkerSid().ToSddlString().value());
  EXPECT_TRUE(HasFenceMarkerDeny(settings_.local_low_dir));

  ASSERT_TRUE(Prepare(ConfinementShape::kFence).ready());
  EXPECT_FALSE(NamesSid(ReadDaclEntries(settings_.local_low_dir),
                        FenceMarkerSid()));
  EXPECT_FALSE(HasFenceMarkerDeny(settings_.local_low_dir));
}

}  // namespace

}  // namespace nexus
