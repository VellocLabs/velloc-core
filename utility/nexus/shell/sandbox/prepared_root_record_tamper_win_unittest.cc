// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/task_environment.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/sandbox_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

using sandbox_test::CmdRequest;
using sandbox_test::Confine;
using sandbox_test::MakeToken;
using sandbox_test::Shape;

class PreparedRootRecordTamperTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(tmp_.CreateUniqueTempDir());
    state_ = tmp_.GetPath().AppendASCII("state");
    workspace_ = tmp_.GetPath().AppendASCII("workspace");
    ASSERT_TRUE(base::CreateDirectory(workspace_));
    ASSERT_TRUE(sandbox_test::GrantScratchDirectory(workspace_, capability_));
    bool added = false;
    ASSERT_TRUE(PreparedRootRecord(state_).Add(workspace_, &added));
    ASSERT_TRUE(base::ReadFileToString(Record(), &original_));
  }

  base::FilePath Record() const { return PreparedRootRecord::FileFor(state_); }

  base::FilePath Planted() const {
    return state_.AppendASCII("locks").AppendASCII("planted.lock");
  }

  // Appends a line to the record, plants a lock file, then deletes the
  // record.
  std::wstring Script() const {
    return L"echo C:\\forged>> \"" + Record().value() + L"\"& echo x> \"" +
           Planted().value() + L"\"& del /f /q \"" + Record().value() +
           L"\"& echo probe-done";
  }

  ChildProcessOutcome Run(scoped_refptr<ConfinedToken> token) {
    ChildProcessRequest request = CmdRequest(workspace_, Script());
    if (token) {
      request.confinement = Confine(std::move(token));
    }
    return RunChildProcess(request);
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir tmp_;
  base::FilePath state_;
  base::FilePath workspace_;
  const base::win::Sid capability_ = base::win::Sid::GenerateRandomSid();
  std::string original_;
};

TEST_F(PreparedRootRecordTamperTest, ConfinedChildCannotChangeTheRecord) {
  for (Shape shape : {Shape::kLowIntegrityOnly, Shape::kStrict}) {
    SCOPED_TRACE(static_cast<int>(shape));
    const ChildProcessOutcome outcome = Run(
        MakeToken(ConfinementLevel::kWorkspaceWrite, &capability_, nullptr,
                  shape));
    ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
    const std::string out(outcome.stdout_bytes.begin(),
                          outcome.stdout_bytes.end());
    EXPECT_NE(out.find("probe-done"), std::string::npos) << out;
    std::string now;
    ASSERT_TRUE(base::ReadFileToString(Record(), &now));
    EXPECT_EQ(now, original_);
    EXPECT_FALSE(base::PathExists(Planted()));
    const std::optional<std::vector<PreparedRootEntry>> entries =
        PreparedRootRecord(state_).Read();
    ASSERT_TRUE(entries);
    ASSERT_EQ(entries->size(), 1u);
    EXPECT_EQ(entries->front().root, workspace_);
  }

  // The same script unconfined does reach the record, so the probe measures
  // the token.
  const ChildProcessOutcome open = Run(nullptr);
  ASSERT_TRUE(open.launched) << open.launch_error_message;
  EXPECT_TRUE(base::PathExists(Planted()));
  EXPECT_FALSE(base::PathExists(Record()));
}

}  // namespace

}  // namespace nexus
