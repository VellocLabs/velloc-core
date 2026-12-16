// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/test_state_dir_environment.h"

#include <optional>
#include <tuple>

#include "base/check.h"
#include "base/files/scoped_temp_dir.h"
#include "base/no_destructor.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

base::ScopedTempDir& StateRoot() {
  static base::NoDestructor<base::ScopedTempDir> dir;
  return *dir;
}

// Points `ConfinedWorkspaceSettings::ForCurrentUser` at a temporary
// directory for the whole test binary, so no test reads or writes the
// user's own record of prepared roots.
class TestStateDirEnvironment : public testing::Environment {
 public:
  void SetUp() override {
    CHECK(StateRoot().CreateUniqueTempDir());
    ConfinedWorkspaceSettings::SetStateDirForTesting(TestStateDir());
  }

  void TearDown() override {
    ConfinedWorkspaceSettings::SetStateDirForTesting(std::nullopt);
    // A root a test left prepared keeps its lock files; leave them to the
    // temp directory's own cleanup rather than fail the run.
    std::ignore = StateRoot().Delete();
  }
};

[[maybe_unused]] testing::Environment* const g_test_state_dir_environment =
    testing::AddGlobalTestEnvironment(new TestStateDirEnvironment);

}  // namespace

base::FilePath TestStateDir() {
  CHECK(StateRoot().IsValid());
  return StateRoot().GetPath().Append(FILE_PATH_LITERAL("sandbox"));
}

}  // namespace nexus
