// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_priority_trace.h"

#include "base/command_line.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

namespace nexus {
namespace {

TEST(NexusPriorityTraceTest, OffWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  EXPECT_FALSE(IsPriorityTraceOnFor(command_line));
}

TEST(NexusPriorityTraceTest, OnWithTheSwitch) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(kReleaseE2eSwitch);
  EXPECT_TRUE(IsPriorityTraceOnFor(command_line));
}

TEST(NexusPriorityTraceTest, FormatsEveryField) {
  PriorityTraceProcess runtime;
  runtime.role = "runtime";
  runtime.pid = 42;
  runtime.frames = 0;
  runtime.shared_workers = 1;
  runtime.voted = base::Process::Priority::kBestEffort;
#if BUILDFLAG(IS_WIN)
  runtime.os_class = IDLE_PRIORITY_CLASS;
#endif
  runtime.eco_qos = true;
  runtime.cpu = base::Milliseconds(1250);

  PriorityTraceProcess child;
  child.role = "bash.exe";
  child.pid = 7;

  const std::string line =
      FormatPriorityTrace(base::Milliseconds(12340), {runtime, child});
#if BUILDFLAG(IS_WIN)
  EXPECT_EQ(line,
            "[PriorityTrace] t=12.3s "
            "runtime=42/frames:0/workers:1/voted:best-effort/class:idle/"
            "eco:on/cpu:1.25s "
            "bash.exe=7/frames:-/workers:-/voted:-/class:-/eco:-/cpu:-");
#else
  EXPECT_NE(line.find("runtime=42/frames:0/workers:1/voted:best-effort"),
            std::string::npos);
#endif
}

TEST(NexusPriorityTraceTest, FormatsAnEmptySample) {
  EXPECT_EQ(FormatPriorityTrace(base::Seconds(5), {}),
            "[PriorityTrace] t=5.0s none");
}

}  // namespace
}  // namespace nexus
