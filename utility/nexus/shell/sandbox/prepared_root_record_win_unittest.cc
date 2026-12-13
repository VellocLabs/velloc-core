// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"

#include <windows.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/threading/simple_thread.h"
#include "base/time/time.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

using Roots = std::vector<base::FilePath>;

std::optional<Roots> Paths(const PreparedRootRecord& record) {
  std::optional<std::vector<PreparedRootEntry>> entries = record.Read();
  if (!entries) {
    return std::nullopt;
  }
  Roots roots;
  for (const PreparedRootEntry& entry : *entries) {
    roots.push_back(entry.root);
  }
  return roots;
}

class PreparedRootRecordTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(scratch_.CreateUniqueTempDir());
    state_dir_ = scratch_.GetPath().AppendASCII("state");
  }

  base::FilePath Root(const std::string& name) const {
    return scratch_.GetPath().AppendASCII(name);
  }

  base::ScopedTempDir scratch_;
  base::FilePath state_dir_;
};

TEST_F(PreparedRootRecordTest, NoRecordReadsAsEmpty) {
  PreparedRootRecord record(state_dir_);
  EXPECT_EQ(Paths(record), Roots());
  EXPECT_TRUE(record.Remove(Root("never")));
  EXPECT_FALSE(base::PathExists(state_dir_));
}

TEST_F(PreparedRootRecordTest, AddListsEachRootOnceInOrder) {
  PreparedRootRecord record(state_dir_);
  bool added = false;
  ASSERT_TRUE(record.Add(Root("one"), &added));
  EXPECT_TRUE(added);
  ASSERT_TRUE(record.Add(Root("two"), &added));
  EXPECT_TRUE(added);
  // Paths compare without regard to letter case.
  ASSERT_TRUE(record.Add(Root("ONE"), &added));
  EXPECT_FALSE(added);
  EXPECT_EQ(Paths(record), (Roots{Root("one"), Root("two")}));
  EXPECT_TRUE(base::PathExists(PreparedRootRecord::FileFor(state_dir_)));
}

TEST_F(PreparedRootRecordTest, RemoveDropsOnlyThatRoot) {
  PreparedRootRecord record(state_dir_);
  bool added = false;
  ASSERT_TRUE(record.Add(Root("one"), &added));
  ASSERT_TRUE(record.Add(Root("two"), &added));
  EXPECT_TRUE(record.Remove(Root("Two")));
  EXPECT_EQ(Paths(record), Roots{Root("one")});
  EXPECT_TRUE(record.Remove(Root("absent")));
  EXPECT_EQ(Paths(record), Roots{Root("one")});
}

TEST_F(PreparedRootRecordTest, BlankAndRelativeLinesAreSkipped) {
  ASSERT_TRUE(base::CreateDirectory(state_dir_));
  const std::string root = Root("kept").AsUTF8Unsafe();
  ASSERT_TRUE(base::WriteFile(PreparedRootRecord::FileFor(state_dir_),
                              "relative\\dir\r\n\r\n" + root + "\r\n"));
  EXPECT_EQ(Paths(PreparedRootRecord(state_dir_)), Roots{Root("kept")});
}

TEST_F(PreparedRootRecordTest, AnExistingRootIsListedWithItsFolderId) {
  const base::FilePath root = Root("real");
  ASSERT_TRUE(base::CreateDirectory(root));
  PreparedRootRecord record(state_dir_);
  bool added = false;
  ASSERT_TRUE(record.Add(root, &added));
  const std::string id = FolderIdOf(root);
  ASSERT_FALSE(id.empty());
  EXPECT_EQ(record.Read(),
            (std::vector<PreparedRootEntry>{{root, id}}));

  // Another folder in its place takes over the line.
  ASSERT_TRUE(base::DeletePathRecursively(root));
  ASSERT_TRUE(base::CreateDirectory(root));
  const std::string replaced = FolderIdOf(root);
  ASSERT_NE(replaced, id);
  ASSERT_TRUE(record.Add(root, &added));
  EXPECT_FALSE(added);
  EXPECT_EQ(record.Read(),
            (std::vector<PreparedRootEntry>{{root, replaced}}));
}

TEST_F(PreparedRootRecordTest, FindFolderByIdFollowsARename) {
  const base::FilePath before = Root("before");
  const base::FilePath after = Root("after");
  ASSERT_TRUE(base::CreateDirectory(before));
  const std::string id = FolderIdOf(before);
  ASSERT_FALSE(id.empty());
  ASSERT_TRUE(base::Move(before, after));

  const std::optional<base::FilePath> found = FindFolderById(id, before);
  ASSERT_TRUE(found);
  EXPECT_EQ(base::ToLowerASCII(found->BaseName().value()), L"after");
  EXPECT_EQ(FolderIdOf(*found), id);

  ASSERT_TRUE(base::DeletePathRecursively(after));
  EXPECT_EQ(FindFolderById(id, before), std::nullopt);
  EXPECT_EQ(FindFolderById("not-an-id", before), std::nullopt);
}

TEST_F(PreparedRootRecordTest, ARecordThatCannotBeReadIsReported) {
  // A directory where the file belongs cannot be read as one.
  ASSERT_TRUE(
      base::CreateDirectory(PreparedRootRecord::FileFor(state_dir_)));
  PreparedRootRecord record(state_dir_);
  EXPECT_EQ(record.Read(), std::nullopt);
  bool added = true;
  EXPECT_FALSE(record.Add(Root("one"), &added));
  EXPECT_FALSE(added);
}

TEST_F(PreparedRootRecordTest, AddWaitsForAnotherHolderAndGivesUp) {
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> held = GrantPathLock::Acquire(
      state_dir_.AppendASCII("locks"), PreparedRootRecord::FileFor(state_dir_),
      base::Seconds(5), &error);
  ASSERT_TRUE(held) << error;

  PreparedRootRecord record(state_dir_);
  record.set_lock_timeout(base::Milliseconds(50));
  bool added = true;
  EXPECT_FALSE(record.Add(Root("one"), &added));
  EXPECT_FALSE(added);

  held.reset();
  EXPECT_TRUE(record.Add(Root("one"), &added));
  EXPECT_TRUE(added);
}

class Adder : public base::DelegateSimpleThread::Delegate {
 public:
  Adder(const base::FilePath& state_dir, base::FilePath root)
      : state_dir_(state_dir), root_(std::move(root)) {}

  void Run() override {
    PreparedRootRecord record(state_dir_);
    bool added = false;
    ok_ = record.Add(root_, &added) && added;
  }

  bool ok() const { return ok_; }

 private:
  const base::FilePath state_dir_;
  const base::FilePath root_;
  bool ok_ = false;
};

TEST_F(PreparedRootRecordTest, ConcurrentAddsAllLand) {
  constexpr int kThreads = 8;
  std::vector<std::unique_ptr<Adder>> adders;
  std::vector<std::unique_ptr<base::DelegateSimpleThread>> threads;
  for (int i = 0; i < kThreads; ++i) {
    adders.push_back(std::make_unique<Adder>(
        state_dir_, Root("root" + base::NumberToString(i))));
    threads.push_back(std::make_unique<base::DelegateSimpleThread>(
        adders.back().get(), "adder"));
  }
  for (auto& thread : threads) {
    thread->Start();
  }
  for (auto& thread : threads) {
    thread->Join();
  }
  for (const auto& adder : adders) {
    EXPECT_TRUE(adder->ok());
  }
  const std::optional<Roots> roots = Paths(PreparedRootRecord(state_dir_));
  ASSERT_TRUE(roots);
  EXPECT_EQ(roots->size(), static_cast<size_t>(kThreads));
}

}  // namespace

}  // namespace nexus
