// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"

#include "base/command_line.h"
#include "base/test/scoped_command_line.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

TEST(NexusReleaseE2eSwitchTest, ReleaseClosedWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  EXPECT_FALSE(IsReleaseE2eOpenFor(/*release_build=*/true, command_line));
}

TEST(NexusReleaseE2eSwitchTest, ReleaseOpenWithTheSwitch) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(kReleaseE2eSwitch);
  EXPECT_TRUE(IsReleaseE2eOpenFor(/*release_build=*/true, command_line));
}

TEST(NexusReleaseE2eSwitchTest, ReleaseClosedByOtherSwitches) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch("velloc-memory-purge-for-testing");
  command_line.AppendSwitchASCII("velloc-release-e2e-x", "1");
  command_line.AppendArg("--velloc-release-e2e-y");
  EXPECT_FALSE(IsReleaseE2eOpenFor(/*release_build=*/true, command_line));
}

TEST(NexusReleaseE2eSwitchTest, DebugBuildOpenWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  EXPECT_TRUE(IsReleaseE2eOpenFor(/*release_build=*/false, command_line));
}

TEST(NexusReleaseE2eSwitchTest, TraceIsErrorOnlyOnReleaseWithTheSwitch) {
  base::CommandLine with_switch(base::CommandLine::NO_PROGRAM);
  with_switch.AppendSwitch(kReleaseE2eSwitch);
  const base::CommandLine without_switch(base::CommandLine::NO_PROGRAM);
  EXPECT_EQ(ReleaseE2eTraceSeverityFor(/*release_build=*/true, with_switch),
            logging::LOGGING_ERROR);
  EXPECT_EQ(ReleaseE2eTraceSeverityFor(/*release_build=*/true, without_switch),
            logging::LOGGING_INFO);
  EXPECT_EQ(ReleaseE2eTraceSeverityFor(/*release_build=*/false, with_switch),
            logging::LOGGING_INFO);
  EXPECT_EQ(
      ReleaseE2eTraceSeverityFor(/*release_build=*/false, without_switch),
      logging::LOGGING_INFO);
}

TEST(NexusReleaseE2eSwitchTest, CurrentProcessFollowsItsCommandLine) {
  base::test::ScopedCommandLine scoped_command_line;
  base::CommandLine* current = scoped_command_line.GetProcessCommandLine();
  current->RemoveSwitch(kReleaseE2eSwitch);
  EXPECT_EQ(IsTopChromeInspectable(), !IsReleaseBuild());
  current->AppendSwitch(kReleaseE2eSwitch);
  EXPECT_TRUE(IsTopChromeInspectable());
}

}  // namespace
}  // namespace nexus
