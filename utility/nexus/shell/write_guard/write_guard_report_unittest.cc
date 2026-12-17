// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <string>

#include "base/files/file_path.h"
#include "build/build_config.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

TEST(WriteGuardReportTest, CountsEveryRefusalAndKeepsDistinctPaths) {
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "10 node.exe\tDENY NtCreateFile access=0x40000000 disp=2 options=0x60 "
      "path=\\??\\C:\\out\\a.txt\n"
      "10 node.exe\tDENY NtCreateFile access=0x40000000 disp=2 options=0x60 "
      "path=\\??\\C:\\out\\a.txt\n"
      "11 my tool.exe\tDENY NtDeleteFile dangling-link access=0x10000 "
      "path=\\??\\C:\\out\\b.txt\n"
      "12 git.exe\tDOWNGRADE NtOpenFile access=0x2000000 "
      "path=\\??\\C:\\out\\c.txt\n",
      &report);
  EXPECT_EQ(report.refused_count, 3u);
  ASSERT_EQ(report.refused.size(), 2u);
  EXPECT_EQ(report.refused[0],
            base::FilePath(FILE_PATH_LITERAL("C:\\out\\a.txt")));
  EXPECT_EQ(report.refused[1],
            base::FilePath(FILE_PATH_LITERAL("C:\\out\\b.txt")));
  EXPECT_TRUE(report.reason.empty());
}

TEST(WriteGuardReportTest, KeepsAtMostTwentyPathsButCountsAll) {
  WriteGuardReport report;
  std::string log;
  for (int i = 0; i < 30; ++i) {
    log += "1 a.exe\tDENY NtCreateFile path=\\??\\C:\\out\\" +
           std::to_string(i) + "\n";
  }
  AddWriteGuardLogToReport(log, &report);
  EXPECT_EQ(report.refused_count, 30u);
  EXPECT_EQ(report.refused.size(), kMaxReportedRefusals);
}

TEST(WriteGuardReportTest, AChildTheGuardCouldNotEnterIsReported) {
  WriteGuardReport report;
  report.applied = true;
  AddWriteGuardLogToReport("7 cmd.exe\tINJECT-FAIL pid=9 32-bit error=5\n",
                           &report);
  EXPECT_TRUE(report.applied);
  EXPECT_EQ(report.reason, kWriteGuardChildInjectFailedReason);
  EXPECT_EQ(report.refused_count, 0u);
}

TEST(WriteGuardReportTest, ARepeatedPathIsReportedOnce) {
  WriteGuardReport report;
  std::string log;
  for (int i = 0; i < 50; ++i) {
    log += "1 a.exe\tDENY NtCreateFile path=C:\\out\\lock\n";
  }
  AddWriteGuardLogToReport(log, &report);
  EXPECT_EQ(report.refused_count, 50u);
  ASSERT_EQ(report.refused.size(), 1u);
}

// An exe name or a path may hold an event's name or the path marker.
TEST(WriteGuardReportTest, TheEventIsTheWordAfterTheTab) {
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "5 a DENY b.exe\tDOWNGRADE NtOpenFile access=0x2000000 "
      "path=C:\\out\\c.txt\n"
      "6 x INJECT-FAIL y.exe\tDENY NtCreateFile access=0x40000000 disp=2 "
      "options=0x60 path=C:\\out\\x path=y DENY z.txt\n"
      "7 cmd.exe\tUNRESOLVED NtCreateFile status=0xc0000022 access=0x40000000 "
      "disp=2 name=C:\\out\\ DENY path=C:\\out\\u.txt\n",
      &report);
  EXPECT_TRUE(report.reason.empty());
  EXPECT_EQ(report.refused_count, 1u);
  ASSERT_EQ(report.refused.size(), 1u);
  EXPECT_EQ(report.refused[0], base::FilePath(FILE_PATH_LITERAL(
                                   "C:\\out\\x path=y DENY z.txt")));
}

TEST(WriteGuardReportTest, ALineThatDidNotFitIsCountedWithoutItsPath) {
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "1 a.exe\tDENY NtCreateFile path=C:\\out\\long\tcut\n"
      "1 a.exe\tDENY NtCreateFile path=C:\\out\\whole.txt\n",
      &report);
  EXPECT_EQ(report.refused_count, 2u);
  ASSERT_EQ(report.refused.size(), 1u);
  EXPECT_EQ(report.refused[0],
            base::FilePath(FILE_PATH_LITERAL("C:\\out\\whole.txt")));
}

TEST(WriteGuardReportTest, ALineWithoutATabIsSkipped) {
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "1 a.exe DENY NtCreateFile path=C:\\out\\a.txt\n"
      "1 a.exe INJECT-FAIL pid=9 32-bit error=5\n",
      &report);
  EXPECT_EQ(report.refused_count, 0u);
  EXPECT_TRUE(report.refused.empty());
  EXPECT_TRUE(report.reason.empty());
}

// Writes let through unchecked and rules left out are counted apart from
// refusals; a rule every process reports is one rule.
TEST(WriteGuardReportTest, UnresolvedWritesAndDroppedRulesAreNotRefusals) {
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "3 cmd.exe\tRULE-DROPPED rule=Q:\\cache\n"
      "3 cmd.exe\tUNRESOLVED NtCreateFile status=0xc0000022 access=0x40000000 "
      "disp=2 name=\\??\\C:\\locked\\a.txt\n"
      "4 node.exe\tRULE-DROPPED rule=Q:\\cache\n"
      "4 node.exe\tUNRESOLVED NtSetInformationFile(delete) handle\n"
      "4 node.exe\tUNRESOLVED NtSetInformationFile(delete) handle\n",
      &report);
  EXPECT_EQ(report.unresolved_count, 3u);
  EXPECT_EQ(report.dropped_rule_count, 1u);
  EXPECT_EQ(report.refused_count, 0u);
  EXPECT_TRUE(report.refused.empty());
  EXPECT_TRUE(report.reason.empty());
  ASSERT_EQ(report.notes.size(), 3u);
  EXPECT_EQ(report.notes[0], "RULE-DROPPED rule=Q:\\cache");
}

TEST(WriteGuardReportTest, KeepsAtMostFiveNotes) {
  WriteGuardReport report;
  std::string log;
  for (int i = 0; i < 12; ++i) {
    log += "1 a.exe\tUNRESOLVED NtCreateFile status=0xc0000022 access=0x2 "
           "disp=1 name=C:\\locked\\" +
           std::to_string(i) + "\n";
  }
  AddWriteGuardLogToReport(log, &report);
  EXPECT_EQ(report.unresolved_count, 12u);
  EXPECT_EQ(report.notes.size(), kMaxReportedNotes);
}

#if BUILDFLAG(IS_WIN)
TEST(WriteGuardReportTest, DevicePathsBecomeDrivePaths) {
  wchar_t windows[MAX_PATH] = {};
  ASSERT_GT(::GetWindowsDirectoryW(windows, MAX_PATH), 2u);
  const std::wstring drive(windows, 2);
  wchar_t device[MAX_PATH] = {};
  ASSERT_TRUE(::QueryDosDeviceW(drive.c_str(), device, MAX_PATH));
  WriteGuardReport report;
  AddWriteGuardLogToReport(
      "1 a.exe\tDENY NtCreateFile path=" +
          base::FilePath(std::wstring(device) + L"\\x\\y.txt").AsUTF8Unsafe(),
      &report);
  ASSERT_EQ(report.refused.size(), 1u);
  EXPECT_EQ(report.refused[0], base::FilePath(drive + L"\\x\\y.txt"));
}
#endif

}  // namespace
}  // namespace nexus
