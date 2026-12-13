// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"

#include <aclapi.h>

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/test/bind.h"
#include "base/files/important_file_writer.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/win/scoped_handle.h"
#include "base/win/security_descriptor.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

constexpr BYTE kToAll = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
constexpr BYTE kToDirectories = CONTAINER_INHERIT_ACE;
constexpr DWORD kNoWriteUp = SYSTEM_MANDATORY_LABEL_NO_WRITE_UP;
// Modify, as the security tab of a data-drive folder shows it.
constexpr DWORD kModify = 0x1301BF;

// Everything a revoke is expected to put back, whatever the order.
struct Snapshot {
  bool operator==(const Snapshot&) const = default;

  std::vector<TestAce> dacl;
  std::vector<TestAce> label;
  bool dacl_protected = false;
};

Snapshot Capture(const base::FilePath& path) {
  Snapshot snapshot;
  snapshot.dacl = ReadDaclEntries(path);
  std::ranges::sort(snapshot.dacl);
  snapshot.label = ReadLabelEntries(path);
  snapshot.dacl_protected = IsDaclProtected(path);
  return snapshot;
}

class AclGrantTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    const base::FilePath base = ResolvedDirectory(scratch_.GetPath());
    root_ = base.AppendASCII("workspace");
    sub_dir_ = root_.AppendASCII("sub");
    file_ = root_.AppendASCII("file.txt");
    nested_file_ = sub_dir_.AppendASCII("inner.txt");
    // The scratch parent may withhold WRITE_OWNER from its owner, which
    // would send every grant through the owner repair.
    ASSERT_TRUE(base::CreateDirectory(root_));
    SetProtectedDacl(root_, TestWorkspaceDacl());
    ASSERT_TRUE(base::CreateDirectory(sub_dir_));
    ASSERT_TRUE(base::WriteFile(file_, "a"));
    ASSERT_TRUE(base::WriteFile(nested_file_, "b"));
    options_.lock_dir = base.AppendASCII("locks");
    options_.lock_timeout = base::Seconds(30);
    capability_ = WorkspaceCapabilitySid(root_);
    other_capability_ = TempCapabilitySid(root_);
    ASSERT_TRUE(capability_.has_value());
    ASSERT_TRUE(other_capability_.has_value());
  }

  const base::win::Sid& capability() const { return *capability_; }
  const base::win::Sid& other_capability() const { return *other_capability_; }

  bool HasAllow(const base::FilePath& path,
                BYTE flags,
                const base::win::Sid& sid) {
    return HasAce(ReadDaclEntries(path), ACCESS_ALLOWED_ACE_TYPE, flags,
                  kWriteGrantAccessMask, sid);
  }

  bool HasGuard(const base::FilePath& path, BYTE flags) {
    return HasAce(ReadDaclEntries(path), ACCESS_DENIED_ACE_TYPE, flags,
                  FILE_DELETE_CHILD, EveryoneSid());
  }

  bool HasLabel(const base::FilePath& path, BYTE flags) {
    return HasAce(ReadLabelEntries(path), SYSTEM_MANDATORY_LABEL_ACE_TYPE,
                  flags, kNoWriteUp, LowLabelSid());
  }

  // Replaces the access list of `path` with `sddl`, cutting inheritance.
  void SetProtectedDacl(const base::FilePath& path, const std::wstring& sddl) {
    std::optional<base::win::SecurityDescriptor> descriptor =
        base::win::SecurityDescriptor::FromSddl(sddl);
    ASSERT_TRUE(descriptor.has_value()) << sddl;
    ASSERT_TRUE(descriptor->WriteToFile(
        path, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION));
  }

  base::ScopedTempDir scratch_;
  base::FilePath root_;
  base::FilePath sub_dir_;
  base::FilePath file_;
  base::FilePath nested_file_;
  GrantOptions options_;
  std::optional<base::win::Sid> capability_;
  std::optional<base::win::Sid> other_capability_;
};

TEST_F(AclGrantTest, GrantPutsAllThreeOnTheDirectoryAndWhatItHolds) {
  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(outcome.ok()) << outcome.win32_error;
  EXPECT_TRUE(outcome.wrote);
  EXPECT_FALSE(outcome.owner_entry_added);
  EXPECT_EQ(outcome.objects_failed, 0u);
  EXPECT_TRUE(outcome.failed_objects.empty());

  EXPECT_TRUE(HasAllow(root_, kToAll, capability()));
  EXPECT_TRUE(HasGuard(root_, kToDirectories));
  EXPECT_TRUE(HasLabel(root_, kToAll));

  EXPECT_TRUE(HasAllow(sub_dir_, kToAll | INHERITED_ACE, capability()));
  EXPECT_TRUE(HasGuard(sub_dir_, kToDirectories | INHERITED_ACE));
  EXPECT_TRUE(HasLabel(sub_dir_, kToAll | INHERITED_ACE));

  for (const base::FilePath& file : {file_, nested_file_}) {
    EXPECT_TRUE(HasAllow(file, INHERITED_ACE, capability())) << file;
    EXPECT_TRUE(HasLabel(file, INHERITED_ACE)) << file;
  }

  const std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence.has_value());
  EXPECT_TRUE(presence->complete());
}

TEST_F(AclGrantTest, DeleteGuardReachesDirectoriesOnly) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  for (const base::FilePath& file : {file_, nested_file_}) {
    EXPECT_FALSE(NamesSid(ReadDaclEntries(file), EveryoneSid())) << file;
  }
  EXPECT_TRUE(HasGuard(sub_dir_, kToDirectories | INHERITED_ACE));
}

TEST_F(AclGrantTest, ObjectsCreatedLaterInherit) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  const base::FilePath late_dir = root_.AppendASCII("late");
  const base::FilePath late_file = late_dir.AppendASCII("late.txt");
  ASSERT_TRUE(base::CreateDirectory(late_dir));
  ASSERT_TRUE(base::WriteFile(late_file, "c"));

  EXPECT_TRUE(HasAllow(late_dir, kToAll | INHERITED_ACE, capability()));
  EXPECT_TRUE(HasGuard(late_dir, kToDirectories | INHERITED_ACE));
  EXPECT_TRUE(HasLabel(late_dir, kToAll | INHERITED_ACE));
  EXPECT_TRUE(HasAllow(late_file, INHERITED_ACE, capability()));
  EXPECT_TRUE(HasLabel(late_file, INHERITED_ACE));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(late_file), EveryoneSid()));
}

TEST_F(AclGrantTest, AllowEntryCarriesNoDescriptorRights) {
  EXPECT_EQ(kWriteGrantAccessMask & (WRITE_DAC | WRITE_OWNER), 0u);
  EXPECT_NE(kWriteGrantAccessMask & DELETE, 0u);
  EXPECT_NE(kWriteGrantAccessMask & FILE_DELETE_CHILD, 0u);
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  for (const TestAce& entry : ReadDaclEntries(root_)) {
    if (entry.sid == capability().ToSddlString()) {
      EXPECT_EQ(entry.mask, kWriteGrantAccessMask);
    }
  }
}

TEST_F(AclGrantTest, SecondGrantWritesNothing) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  const Snapshot before = Capture(root_);

  int reported = 0;
  options_.progress = base::BindRepeating(
      [](int* count, const base::FilePath&, DWORD) { ++*count; }, &reported);
  const GrantOutcome again =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(again.ok());
  EXPECT_FALSE(again.wrote);
  EXPECT_EQ(again.objects_visited, 0u);
  EXPECT_EQ(reported, 0);
  EXPECT_EQ(Capture(root_), before);
}

TEST_F(AclGrantTest, IncompleteGrantIsWrittenAgain) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  // Take the label away behind the grant's back.
  ACL empty = {};
  ASSERT_TRUE(::InitializeAcl(&empty, sizeof(empty), ACL_REVISION));
  std::wstring name = root_.value();
  ASSERT_EQ(::SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
                                    LABEL_SECURITY_INFORMATION, nullptr,
                                    nullptr, nullptr, &empty),
            static_cast<DWORD>(ERROR_SUCCESS));
  ASSERT_FALSE(HasLabel(root_, kToAll));

  const GrantOutcome again =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(again.ok());
  EXPECT_TRUE(again.wrote);
  EXPECT_TRUE(HasLabel(root_, kToAll));
  // The entries are replaced, not doubled.
  const std::vector<TestAce> entries = ReadDaclEntries(root_);
  EXPECT_EQ(std::ranges::count_if(entries,
                                  [&](const TestAce& entry) {
                                    return entry.sid ==
                                           capability().ToSddlString();
                                  }),
            1);
  EXPECT_EQ(std::ranges::count_if(entries,
                                  [&](const TestAce& entry) {
                                    return entry.type ==
                                           ACCESS_DENIED_ACE_TYPE;
                                  }),
            1);
}

TEST_F(AclGrantTest, RevokeRestoresTheDescriptors) {
  std::map<base::FilePath, Snapshot> before;
  for (const base::FilePath& path : {root_, sub_dir_, file_, nested_file_}) {
    before[path] = Capture(path);
  }
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  ASSERT_NE(Capture(root_), before[root_]);

  const GrantOutcome revoked =
      RevokeWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(revoked.ok()) << revoked.win32_error;
  EXPECT_TRUE(revoked.wrote);
  for (const auto& [path, snapshot] : before) {
    EXPECT_EQ(Capture(path), snapshot) << path;
  }
  const std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence.has_value());
  EXPECT_FALSE(presence->allow_entry);
  EXPECT_FALSE(presence->delete_guard);
  EXPECT_FALSE(presence->low_label);
}

TEST_F(AclGrantTest, RevokeWithoutGrantWritesNothing) {
  const Snapshot before = Capture(root_);
  const GrantOutcome revoked =
      RevokeWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(revoked.ok());
  EXPECT_FALSE(revoked.wrote);
  EXPECT_EQ(Capture(root_), before);
}

TEST_F(AclGrantTest, RevokingOneOfTwoKeepsTheSharedParts) {
  const Snapshot before = Capture(root_);
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  ASSERT_TRUE(GrantWriteCapability(root_, other_capability(), options_).ok());
  EXPECT_TRUE(HasAllow(root_, kToAll, capability()));
  EXPECT_TRUE(HasAllow(root_, kToAll, other_capability()));
  // One guard serves both.
  const std::vector<TestAce> both = ReadDaclEntries(root_);
  EXPECT_EQ(std::ranges::count_if(both,
                                  [](const TestAce& entry) {
                                    return entry.type ==
                                           ACCESS_DENIED_ACE_TYPE;
                                  }),
            1);

  ASSERT_TRUE(RevokeWriteCapability(root_, capability(), options_).ok());
  EXPECT_FALSE(NamesSid(ReadDaclEntries(root_), capability()));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(file_), capability()));
  EXPECT_TRUE(HasAllow(root_, kToAll, other_capability()));
  EXPECT_TRUE(HasAllow(file_, INHERITED_ACE, other_capability()));
  EXPECT_TRUE(HasGuard(root_, kToDirectories));
  EXPECT_TRUE(HasLabel(root_, kToAll));
  EXPECT_TRUE(HasLabel(file_, INHERITED_ACE));

  ASSERT_TRUE(RevokeWriteCapability(root_, other_capability(), options_).ok());
  EXPECT_EQ(Capture(root_), before);
  EXPECT_TRUE(ReadLabelEntries(file_).empty());
}

TEST_F(AclGrantTest, EntriesAlreadyThereSurviveGrantAndRevoke) {
  const base::win::Sid users(base::win::WellKnownSid::kBuiltinUsers);
  std::optional<base::win::SecurityDescriptor> descriptor =
      base::win::SecurityDescriptor::FromFile(root_, DACL_SECURITY_INFORMATION);
  ASSERT_TRUE(descriptor.has_value());
  ASSERT_TRUE(descriptor->SetDaclEntry(
      users, base::win::SecurityAccessMode::kGrant, FILE_GENERIC_READ, kToAll));
  // An explicit full-control entry for Everyone must come through with its
  // delete-child bit intact.
  ASSERT_TRUE(descriptor->SetDaclEntry(EveryoneSid(),
                                       base::win::SecurityAccessMode::kGrant,
                                       FILE_ALL_ACCESS, 0));
  ASSERT_TRUE(descriptor->WriteToFile(root_, DACL_SECURITY_INFORMATION));
  const Snapshot before = Capture(root_);
  ASSERT_TRUE(HasAce(before.dacl, ACCESS_ALLOWED_ACE_TYPE, kToAll,
                     FILE_GENERIC_READ, users));
  ASSERT_TRUE(HasAce(before.dacl, ACCESS_ALLOWED_ACE_TYPE, 0, FILE_ALL_ACCESS,
                     EveryoneSid()));

  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  const std::vector<TestAce> granted = ReadDaclEntries(root_);
  EXPECT_TRUE(HasAce(granted, ACCESS_ALLOWED_ACE_TYPE, kToAll,
                     FILE_GENERIC_READ, users));
  EXPECT_TRUE(HasAce(granted, ACCESS_ALLOWED_ACE_TYPE, 0, FILE_ALL_ACCESS,
                     EveryoneSid()));
  // The guard leads the list, where a deny entry takes effect.
  ASSERT_FALSE(granted.empty());
  EXPECT_EQ(granted.front().type, ACCESS_DENIED_ACE_TYPE);

  ASSERT_TRUE(RevokeWriteCapability(root_, capability(), options_).ok());
  EXPECT_EQ(Capture(root_), before);
}

TEST_F(AclGrantTest, ExplicitEntriesBelowTheRootSurvive) {
  const base::win::Sid users(base::win::WellKnownSid::kBuiltinUsers);
  for (const base::FilePath& object : {sub_dir_, nested_file_}) {
    std::optional<base::win::SecurityDescriptor> descriptor =
        base::win::SecurityDescriptor::FromFile(object,
                                                DACL_SECURITY_INFORMATION);
    ASSERT_TRUE(descriptor.has_value());
    ASSERT_TRUE(descriptor->SetDaclEntry(users,
                                         base::win::SecurityAccessMode::kGrant,
                                         FILE_GENERIC_READ, 0));
    ASSERT_TRUE(descriptor->WriteToFile(object, DACL_SECURITY_INFORMATION));
  }
  const Snapshot sub_before = Capture(sub_dir_);
  const Snapshot file_before = Capture(nested_file_);

  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  for (const base::FilePath& object : {sub_dir_, nested_file_}) {
    EXPECT_TRUE(HasAce(ReadDaclEntries(object), ACCESS_ALLOWED_ACE_TYPE, 0,
                       FILE_GENERIC_READ, users))
        << object;
  }
  EXPECT_TRUE(HasAllow(nested_file_, INHERITED_ACE, capability()));

  ASSERT_TRUE(RevokeWriteCapability(root_, capability(), options_).ok());
  EXPECT_EQ(Capture(sub_dir_), sub_before);
  EXPECT_EQ(Capture(nested_file_), file_before);
}

TEST_F(AclGrantTest, CancelledGrantClosesWhatItOpened) {
  const Snapshot root_before = Capture(root_);
  const Snapshot sub_before = Capture(sub_dir_);
  const Snapshot file_before = Capture(nested_file_);
  int asked = 0;
  GrantOptions options = options_;
  options.cancelled = base::BindLambdaForTesting([&] { return ++asked >= 2; });

  const GrantOutcome cancelled =
      GrantWriteCapability(root_, capability(), options);
  EXPECT_EQ(cancelled.status, GrantStatus::kCancelled);
  EXPECT_EQ(asked, 2);
  EXPECT_EQ(Capture(root_), root_before);
  EXPECT_EQ(Capture(sub_dir_), sub_before);
  EXPECT_EQ(Capture(nested_file_), file_before);
  const std::optional<GrantPresence> presence =
      ReadGrantPresence(root_, capability());
  ASSERT_TRUE(presence.has_value());
  EXPECT_FALSE(presence->complete());
}

TEST_F(AclGrantTest, OwnerWithoutLabelRightsIsRepaired) {
  const base::win::Sid user = CurrentUserSid();
  SetProtectedDacl(root_, L"D:P(A;OICI;0x1301bf;;;" +
                              user.ToSddlString().value() + L")");
  ASSERT_TRUE(IsDaclProtected(root_));
  {
    base::win::ScopedHandle probe(::CreateFileW(
        root_.value().c_str(), WRITE_OWNER,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    ASSERT_FALSE(probe.is_valid())
        << "the directory still lets its owner set a label";
    ASSERT_EQ(::GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  }

  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(outcome.ok()) << outcome.win32_error;
  EXPECT_TRUE(outcome.wrote);
  EXPECT_TRUE(outcome.owner_entry_added);
  EXPECT_EQ(outcome.objects_failed, 0u);

  const std::vector<TestAce> entries = ReadDaclEntries(root_);
  EXPECT_TRUE(
      HasAce(entries, ACCESS_ALLOWED_ACE_TYPE, kToAll, FILE_ALL_ACCESS, user));
  EXPECT_TRUE(HasAce(entries, ACCESS_ALLOWED_ACE_TYPE, kToAll, kModify, user));
  EXPECT_TRUE(HasAllow(root_, kToAll, capability()));
  EXPECT_TRUE(HasGuard(root_, kToDirectories));
  EXPECT_TRUE(HasLabel(root_, kToAll));
  EXPECT_TRUE(HasLabel(nested_file_, INHERITED_ACE));
  EXPECT_TRUE(HasAllow(nested_file_, INHERITED_ACE, capability()));
  // The directory still does not inherit from its parent.
  EXPECT_TRUE(IsDaclProtected(root_));

  const GrantOutcome again =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(again.ok());
  EXPECT_FALSE(again.wrote);
  EXPECT_FALSE(again.owner_entry_added);
}

TEST_F(AclGrantTest, ChildrenWithoutLabelRightsAreRepaired) {
  const std::wstring user = CurrentUserSid().ToSddlString().value();
  // Full control on the directory itself, Modify for what it holds.
  SetProtectedDacl(root_, L"D:P(A;;FA;;;" + user + L")(A;OICI;0x1301bf;;;" +
                              user + L")");
  ASSERT_FALSE(HasAce(ReadDaclEntries(nested_file_), ACCESS_ALLOWED_ACE_TYPE,
                      INHERITED_ACE, FILE_ALL_ACCESS, CurrentUserSid()));

  int reported = 0;
  options_.progress = base::BindRepeating(
      [](int* count, const base::FilePath&, DWORD) { ++*count; }, &reported);
  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(outcome.ok()) << outcome.win32_error;
  EXPECT_TRUE(outcome.owner_entry_added);
  EXPECT_EQ(outcome.objects_failed, 0u);
  EXPECT_EQ(outcome.objects_visited, 4u);
  // A failed walk, then the full one.
  EXPECT_GT(reported, 4);
  for (const base::FilePath& path : {sub_dir_, file_, nested_file_}) {
    EXPECT_TRUE(HasLabel(path, path == sub_dir_ ? kToAll | INHERITED_ACE
                                                : INHERITED_ACE))
        << path;
    EXPECT_TRUE(HasAllow(path,
                         path == sub_dir_ ? kToAll | INHERITED_ACE
                                          : INHERITED_ACE,
                         capability()))
        << path;
  }
}

TEST_F(AclGrantTest, UnwritableObjectIsListed) {
  // OWNER RIGHTS replaces what an owner may always do, so the descriptor of
  // this file cannot be changed by its owner.
  SetProtectedDacl(file_, L"D:P(A;;FR;;;OW)(A;;FR;;;" +
                              CurrentUserSid().ToSddlString().value() + L")");
  // Only a revoke takes the delete guard off again, and only then can the
  // scratch directory remove a file its owner may not touch.
  base::ScopedClosureRunner revoke_at_exit(base::BindOnce(
      [](const base::FilePath& root, const base::win::Sid* sid,
         const GrantOptions* options) {
        RevokeWriteCapability(root, *sid, *options);
      },
      root_, base::Unretained(&capability()), base::Unretained(&options_)));
  std::vector<std::pair<base::FilePath, DWORD>> reports;
  options_.progress = base::BindRepeating(
      [](std::vector<std::pair<base::FilePath, DWORD>>* seen,
         const base::FilePath& object, DWORD error) {
        seen->emplace_back(object, error);
      },
      &reports);

  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_EQ(outcome.status, GrantStatus::kPartiallyApplied);
  EXPECT_EQ(outcome.win32_error, static_cast<DWORD>(ERROR_ACCESS_DENIED));
  EXPECT_TRUE(outcome.wrote);
  // The owner already has full control here: there is nothing to repair.
  EXPECT_FALSE(outcome.owner_entry_added);
  EXPECT_EQ(outcome.objects_visited, 4u);
  EXPECT_EQ(outcome.objects_failed, 1u);
  ASSERT_EQ(outcome.failed_objects.size(), 1u);
  EXPECT_EQ(FoldGrantPath(outcome.failed_objects[0].path),
            FoldGrantPath(file_));
  EXPECT_EQ(outcome.failed_objects[0].error,
            static_cast<DWORD>(ERROR_ACCESS_DENIED));
  EXPECT_EQ(std::ranges::count_if(reports,
                                  [&](const auto& report) {
                                    return report.second != ERROR_SUCCESS;
                                  }),
            1);
  EXPECT_EQ(reports.size(), 4u);
  EXPECT_TRUE(HasLabel(nested_file_, INHERITED_ACE));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(file_), capability()));

  // The directory carries all three, so the next grant does not walk again.
  EXPECT_FALSE(GrantWriteCapability(root_, capability(), options_).wrote);

  options_.progress = GrantProgressCallback();
  EXPECT_EQ(RevokeWriteCapability(root_, capability(), options_).status,
            GrantStatus::kPartiallyApplied);
}

TEST_F(AclGrantTest, DirectoryWithoutAccessListIsRefused) {
  std::wstring name = root_.value();
  ASSERT_EQ(::SetNamedSecurityInfoW(
                name.data(), SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                nullptr, nullptr, nullptr, nullptr),
            static_cast<DWORD>(ERROR_SUCCESS));
  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_EQ(outcome.status, GrantStatus::kUnsupportedDescriptor);
  EXPECT_FALSE(outcome.wrote);
  EXPECT_TRUE(ReadDaclEntries(root_).empty());
  EXPECT_TRUE(ReadLabelEntries(root_).empty());
  // The refusal let go of the directory lock.
  DWORD error = ERROR_SUCCESS;
  EXPECT_TRUE(GrantPathLock::Acquire(options_.lock_dir, root_,
                                     base::TimeDelta(), &error)
                  .has_value())
      << error;
}

TEST_F(AclGrantTest, MissingDirectoryAndPlainFileAreRefused) {
  EXPECT_EQ(GrantWriteCapability(root_.AppendASCII("absent"), capability(),
                                 options_)
                .status,
            GrantStatus::kNotADirectory);
  EXPECT_EQ(GrantWriteCapability(file_, capability(), options_).status,
            GrantStatus::kNotADirectory);
  EXPECT_EQ(RevokeWriteCapability(file_, capability(), options_).status,
            GrantStatus::kNotADirectory);
  EXPECT_FALSE(NamesSid(ReadDaclEntries(file_), capability()));
}

TEST_F(AclGrantTest, ProgressReportsEveryObjectOnce) {
  std::multiset<std::wstring> seen;
  options_.progress = base::BindRepeating(
      [](std::multiset<std::wstring>* names, const base::FilePath& object,
         DWORD error) {
        EXPECT_EQ(error, static_cast<DWORD>(ERROR_SUCCESS)) << object;
        names->insert(FoldGrantPath(object));
      },
      &seen);
  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(outcome.ok());

  // The root is written last, after everything it holds.
  const std::multiset<std::wstring> expected = {
      FoldGrantPath(root_), FoldGrantPath(sub_dir_), FoldGrantPath(file_),
      FoldGrantPath(nested_file_)};
  EXPECT_EQ(seen, expected);
  EXPECT_EQ(outcome.objects_visited, 4u);

  seen.clear();
  const GrantOutcome revoked =
      RevokeWriteCapability(root_, capability(), options_);
  ASSERT_TRUE(revoked.ok());
  EXPECT_EQ(seen, expected);
}

TEST_F(AclGrantTest, GrantWaitsForTheDirectoryLockAndGivesUp) {
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> held = GrantPathLock::Acquire(
      options_.lock_dir, root_, base::Seconds(5), &error);
  ASSERT_TRUE(held.has_value()) << error;

  options_.lock_timeout = base::Milliseconds(100);
  const GrantOutcome blocked =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_EQ(blocked.status, GrantStatus::kLockUnavailable);
  EXPECT_EQ(blocked.win32_error, static_cast<DWORD>(WAIT_TIMEOUT));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(root_), capability()));
  EXPECT_EQ(RevokeWriteCapability(root_, capability(), options_).status,
            GrantStatus::kLockUnavailable);

  held.reset();
  EXPECT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
}

TEST_F(AclGrantTest, LockIsExclusivePerDirectory) {
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> first = GrantPathLock::Acquire(
      options_.lock_dir, root_, base::Seconds(5), &error);
  ASSERT_TRUE(first.has_value()) << error;

  // Another spelling of the same directory is the same lock.
  const base::FilePath shouted(FoldGrantPath(root_));
  EXPECT_EQ(GrantPathLock::LockFileFor(options_.lock_dir, root_),
            GrantPathLock::LockFileFor(options_.lock_dir, shouted));
  EXPECT_FALSE(GrantPathLock::Acquire(options_.lock_dir, shouted,
                                      base::Milliseconds(100), &error)
                   .has_value());
  EXPECT_EQ(error, static_cast<DWORD>(WAIT_TIMEOUT));

  // Another directory is not held.
  EXPECT_TRUE(GrantPathLock::Acquire(options_.lock_dir, sub_dir_,
                                     base::Milliseconds(100), &error)
                  .has_value());

  first.reset();
  EXPECT_TRUE(GrantPathLock::Acquire(options_.lock_dir, root_,
                                     base::Milliseconds(100), &error)
                  .has_value());
}

TEST_F(AclGrantTest, RewrittenAndReplacedFilesKeepTheGrant) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());

  // Truncate and write in place.
  ASSERT_TRUE(base::WriteFile(file_, "rewritten"));
  EXPECT_TRUE(HasAllow(file_, INHERITED_ACE, capability()));
  EXPECT_TRUE(HasLabel(file_, INHERITED_ACE));

  // A temp file beside the target, then a replace.
  ASSERT_TRUE(
      base::ImportantFileWriter::WriteFileAtomically(nested_file_, "replaced"));
  EXPECT_TRUE(HasAllow(nested_file_, INHERITED_ACE, capability()));
  EXPECT_TRUE(HasLabel(nested_file_, INHERITED_ACE));
  EXPECT_FALSE(NamesSid(ReadDaclEntries(nested_file_), EveryoneSid()));

  const base::FilePath fresh = sub_dir_.AppendASCII("fresh.txt");
  ASSERT_TRUE(base::ImportantFileWriter::WriteFileAtomically(fresh, "new"));
  EXPECT_TRUE(HasAllow(fresh, INHERITED_ACE, capability()));
  EXPECT_TRUE(HasLabel(fresh, INHERITED_ACE));
}

TEST_F(AclGrantTest, FileMovedInKeepsTheDescriptorItCameWith) {
  ASSERT_TRUE(GrantWriteCapability(root_, capability(), options_).ok());
  const base::FilePath outside = root_.DirName().AppendASCII("made-outside.txt");
  const base::FilePath inside = root_.AppendASCII("moved-in.txt");
  ASSERT_TRUE(base::WriteFile(outside, "e"));
  ASSERT_TRUE(base::Move(outside, inside));
  // A rename on one volume does not inherit again: the file stays closed to
  // the capability until the next write of the tree.
  EXPECT_FALSE(NamesSid(ReadDaclEntries(inside), capability()));
  EXPECT_TRUE(ReadLabelEntries(inside).empty());
}

TEST_F(AclGrantTest, GrantStopsAtAJunction) {
  const base::FilePath outside = root_.DirName().AppendASCII("outside");
  const base::FilePath outside_file = outside.AppendASCII("kept.txt");
  ASSERT_TRUE(base::CreateDirectory(outside));
  ASSERT_TRUE(base::WriteFile(outside_file, "d"));
  const std::optional<base::test::FilePathReparsePoint> link =
      CreateJunction(root_.AppendASCII("link"), outside);
  ASSERT_TRUE(link.has_value());

  const GrantOutcome outcome =
      GrantWriteCapability(root_, capability(), options_);
  EXPECT_TRUE(outcome.ok()) << outcome.win32_error;
  EXPECT_FALSE(NamesSid(ReadDaclEntries(outside_file), capability()));
  EXPECT_TRUE(ReadLabelEntries(outside_file).empty());
  EXPECT_FALSE(NamesSid(ReadDaclEntries(outside), capability()));
  EXPECT_TRUE(ReadLabelEntries(outside).empty());
}

}  // namespace

}  // namespace nexus
