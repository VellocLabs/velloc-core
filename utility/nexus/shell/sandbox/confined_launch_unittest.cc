// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "build/build_config.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

TEST(ConfinementBackendTest, DescribesThePlatformsBackend) {
  const ConfinementBackendInfo info = DescribeConfinementBackend();
#if BUILDFLAG(IS_WIN)
  EXPECT_EQ(info.id, "windows-native");
  EXPECT_TRUE(info.available);
  EXPECT_EQ(info.enforcement, ConfinementEnforcement::kPartial);
  EXPECT_EQ(info.unconfinable_shells, std::vector<std::string>{"bash"});
#else
  EXPECT_EQ(info.id, "none");
  EXPECT_FALSE(info.available);
  EXPECT_TRUE(info.unconfinable_shells.empty());
#endif
}

TEST(ConfinementBackendTest, TheReadOnlyLevelIsNotAvailable) {
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  const base::expected<ConfinedLaunch, std::string> launch =
      PrepareConfinedLaunch(ConfinementLevel::kReadOnly, tmp.GetPath(),
                            base::FilePath(), kDefaultConfinementShape);
  ASSERT_FALSE(launch.has_value());
  EXPECT_FALSE(launch.error().empty());
}

TEST(ConfinementBackendTest, WorkspaceWriteIsPreparedWhereThereIsABackend) {
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  const base::FilePath temp_dir = tmp.GetPath().AppendASCII("temp");
  const base::expected<ConfinedLaunch, std::string> launch =
      PrepareConfinedLaunch(ConfinementLevel::kWorkspaceWrite, tmp.GetPath(),
                            temp_dir, ConfinementShape::kRelaxed);
  ASSERT_EQ(launch.has_value(), DescribeConfinementBackend().available);
  if (launch.has_value()) {
    EXPECT_EQ(launch->level, ConfinementLevel::kWorkspaceWrite);
    EXPECT_EQ(launch->workspace_root, tmp.GetPath());
    EXPECT_EQ(launch->temp_dir, temp_dir);
    EXPECT_TRUE(CanLaunchConfined(*launch));
  } else {
    EXPECT_FALSE(launch.error().empty());
  }
}

TEST(ConfinementBackendTest, ALaunchNoBackendPreparedCannotBeCarriedOut) {
  ConfinedLaunch launch;
  launch.level = ConfinementLevel::kWorkspaceWrite;
  EXPECT_FALSE(CanLaunchConfined(launch));
}

// A confined request nothing can carry out is refused before any process
// starts, whatever the platform.
TEST(ConfinementBackendTest, TheRunnerRefusesALaunchNoBackendPrepared) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  const base::FilePath marker = tmp.GetPath().AppendASCII("ran.txt");

  ChildProcessRequest request;
  request.cwd = tmp.GetPath();
  request.timeout = base::Seconds(10);
  request.max_output_bytes = 1024;
  request.inherit_environment = true;
#if BUILDFLAG(IS_WIN)
  request.exe =
      base::FilePath(FILE_PATH_LITERAL("C:\\Windows\\System32\\cmd.exe"));
  request.args = {"/C", "echo x> ran.txt"};
#else
  request.exe = base::FilePath("/bin/sh");
  request.args = {"-c", "echo x > ran.txt"};
#endif
  request.confinement = ConfinedLaunch();

  const ChildProcessOutcome outcome = RunChildProcess(request);
  EXPECT_FALSE(outcome.launched);
  EXPECT_EQ(outcome.launch_error_code, kConfinementUnavailableCode);
  EXPECT_FALSE(outcome.launch_error_message.empty());
  EXPECT_FALSE(base::PathExists(marker));
}

}  // namespace
}  // namespace nexus
