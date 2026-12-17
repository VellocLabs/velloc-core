// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// The write guard (F-45) end to end: a guarded child started through the
// shell service's runner, over a temporary project/outside pair.

#include <windows.h>

#include <string>
#include <vector>

#include "base/base_paths.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/test/task_environment.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

constexpr unsigned long kDenied = ERROR_ACCESS_DENIED;

class WriteGuardTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_.CreateUniqueTempDir());
    // Long paths: ScopedTempDir may hand back an 8.3 form.
    wchar_t long_path[MAX_PATH * 2] = {};
    ::GetLongPathNameW(temp_.GetPath().value().c_str(), long_path,
                       MAX_PATH * 2);
    base_ = base::FilePath(long_path);
    project_ = base_.Append(L"project dir");
    outside_ = base_.Append(L"outside dir");
    ASSERT_TRUE(base::CreateDirectory(project_));
    ASSERT_TRUE(base::CreateDirectory(outside_));
    ASSERT_TRUE(base::WriteFile(outside_.Append(L"existing.txt"), "x"));
    ASSERT_TRUE(base::WriteFile(project_.Append(L"inside.txt"), "x"));
    base::FilePath exe_dir;
    ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
    ops_ = exe_dir.Append(L"write_guard_test_ops.exe");
    ASSERT_TRUE(base::PathExists(ops_));
    ASSERT_TRUE(base::PathExists(exe_dir.Append(L"safe_code64.dll")));
    ASSERT_TRUE(base::PathExists(exe_dir.Append(L"safe_code32.dll")));
    WriteGuardCall::SetDllDirForTesting(exe_dir);
    allow_ = {project_};
  }

  void TearDown() override {
    WriteGuardCall::SetDllDirForTesting(base::FilePath());
  }

  // Runs `command_line` guarded; returns the outcome.
  ChildProcessOutcome Run(const std::wstring& command_line) {
    ChildProcessRequest request;
    request.command_line = command_line;
    request.exe = base::FilePath(command_line.substr(0, command_line.find(L' ')));
    request.cwd = project_;
    request.inherit_environment = true;
    request.timeout = base::Seconds(60);
    request.max_output_bytes = 64 * 1024;
    request.write_guard_allow = allow_;
    return RunChildProcess(request);
  }

  std::wstring Quoted(const base::FilePath& path) {
    return L"\"" + path.value() + L"\"";
  }

  // Runs one write_guard_test_ops operation guarded; returns its result
  // code, or ~0 when it printed none.
  unsigned long Op(const std::wstring& op,
                   const std::vector<std::wstring>& args,
                   ChildProcessOutcome* out = nullptr) {
    std::wstring line = Quoted(ops_) + L" --op " + op;
    for (const std::wstring& arg : args) {
      line += L" \"" + arg + L"\"";
    }
    ChildProcessOutcome outcome = Run(line);
    const std::string output(outcome.stdout_bytes.begin(),
                             outcome.stdout_bytes.end());
    if (out) {
      *out = std::move(outcome);
    }
    const size_t at = output.find("result=");
    if (at == std::string::npos) {
      return ~0UL;
    }
    unsigned value = 0;
    base::StringToUint(
        base::TrimWhitespaceASCII(output.substr(at + 7), base::TRIM_ALL),
        &value);
    return value;
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir temp_;
  base::FilePath base_;
  base::FilePath project_;
  base::FilePath outside_;
  base::FilePath ops_;
  std::vector<base::FilePath> allow_;
};

TEST_F(WriteGuardTest, RefusesWritesOutsideAndReportsThem) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();
  EXPECT_EQ(0UL, Op(L"write", {in + L"\\new.txt"}));
  EXPECT_EQ(0UL, Op(L"read", {out + L"\\existing.txt"}));
  EXPECT_EQ(kDenied, Op(L"mkdir", {out + L"\\dir"}));
  EXPECT_EQ(kDenied, Op(L"delete", {out + L"\\existing.txt"}));
  EXPECT_EQ(kDenied, Op(L"rename", {in + L"\\inside.txt", out + L"\\m.txt"}));
  EXPECT_EQ(0UL, Op(L"copy", {out + L"\\existing.txt", in + L"\\c.txt"}));
  EXPECT_EQ(kDenied, Op(L"write", {in + L"\\..\\outside dir\\dots.txt"}));
  EXPECT_EQ(0UL, Op(L"write", {L"NUL"}));

  ChildProcessOutcome outcome;
  EXPECT_EQ(kDenied, Op(L"write", {out + L"\\new.txt"}, &outcome));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"new.txt")));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_TRUE(outcome.write_guard->applied);
  EXPECT_TRUE(outcome.write_guard->reason.empty());
  EXPECT_GE(outcome.write_guard->refused_count, 1u);
  ASSERT_FALSE(outcome.write_guard->refused.empty());
  EXPECT_TRUE(base::FilePath::CompareEqualIgnoreCase(
      outcome.write_guard->refused[0].value(),
      outside_.Append(L"new.txt").value()));
}

// Creating a name that already exists writes nothing: a failed
// CreateDirectory or an open-always for reading is not a refusal (G8a).
TEST_F(WriteGuardTest, CreatingANameThatExistsIsNotARefusal) {
  const std::wstring out = outside_.value();
  ChildProcessOutcome outcome;
  EXPECT_EQ(static_cast<unsigned long>(ERROR_ALREADY_EXISTS),
            Op(L"mkdir", {out}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(0u, outcome.write_guard->refused_count);
  EXPECT_EQ(0UL, Op(L"openif", {out + L"\\existing.txt"}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(0u, outcome.write_guard->refused_count);

  EXPECT_EQ(kDenied, Op(L"openif", {out + L"\\created.txt"}, &outcome));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"created.txt")));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(1u, outcome.write_guard->refused_count);
  EXPECT_EQ(kDenied, Op(L"mkdir", {out + L"\\new dir"}));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"new dir")));
  // Replacing an existing file writes, whatever access it asks for.
  EXPECT_EQ(kDenied, Op(L"overwrite", {out + L"\\existing.txt"}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(1u, outcome.write_guard->refused_count);
  std::string content;
  ASSERT_TRUE(base::ReadFileToString(outside_.Append(L"existing.txt"), &content));
  EXPECT_EQ("x", content);
  // Open-always with write access writes to an existing file.
  EXPECT_EQ(kDenied, Op(L"openif-write", {out + L"\\existing.txt"}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(1u, outcome.write_guard->refused_count);
  ASSERT_TRUE(base::ReadFileToString(outside_.Append(L"existing.txt"), &content));
  EXPECT_EQ("x", content);
}

// An open-always for MAXIMUM_ALLOWED on a name that already exists only
// reads it, so outside the folders it is downgraded to read, not refused;
// a name that does not exist would be created, so it stays refused (G8).
TEST_F(WriteGuardTest, MaximumAllowedOpenAlwaysExistingIsDowngraded) {
  const std::wstring out = outside_.value();
  ChildProcessOutcome outcome;
  EXPECT_EQ(0UL, Op(L"openif-max", {out + L"\\existing.txt"}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(0u, outcome.write_guard->refused_count);
  std::string content;
  ASSERT_TRUE(base::ReadFileToString(outside_.Append(L"existing.txt"), &content));
  EXPECT_EQ("x", content);

  EXPECT_EQ(kDenied, Op(L"openif-max", {out + L"\\created-max.txt"}, &outcome));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"created-max.txt")));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_EQ(1u, outcome.write_guard->refused_count);
}

// A pre-existing hard link inside that names a file outside: writing
// through it would change the outside file.
TEST_F(WriteGuardTest, RefusesADataWriteThroughAHardLinkToOutside) {
  ASSERT_TRUE(::CreateHardLinkW(
      project_.Append(L"store-link.txt").value().c_str(),
      outside_.Append(L"existing.txt").value().c_str(), nullptr));
  EXPECT_EQ(kDenied,
            Op(L"write", {project_.Append(L"store-link.txt").value()}));
  std::string content;
  base::ReadFileToString(outside_.Append(L"existing.txt"), &content);
  EXPECT_EQ("x", content);
  // A link whose every name is inside is an ordinary file.
  ASSERT_TRUE(::CreateHardLinkW(project_.Append(L"twin.txt").value().c_str(),
                                project_.Append(L"inside.txt").value().c_str(),
                                nullptr));
  EXPECT_EQ(0UL, Op(L"write", {project_.Append(L"twin.txt").value()}));
}

TEST_F(WriteGuardTest, AWildcardRuleMatchesOneComponent) {
  ASSERT_TRUE(base::CreateDirectory(outside_.Append(L"cache-a").Append(L"x")));
  ASSERT_TRUE(base::CreateDirectory(outside_.Append(L"other")));
  allow_.push_back(outside_.Append(L"cache-*"));
  const std::wstring out = outside_.value();
  EXPECT_EQ(0UL, Op(L"write", {out + L"\\cache-a\\x\\f.txt"}));
  EXPECT_EQ(kDenied, Op(L"write", {out + L"\\other\\f.txt"}));
  EXPECT_EQ(kDenied, Op(L"write", {out + L"\\cache.txt"}));
}

// The rule is read when the process starts, before the folder exists; the
// process then makes the folder and writes in it.
TEST_F(WriteGuardTest, AFolderThatDoesNotExistYetCanBeAllowed) {
  ASSERT_TRUE(base::CreateDirectory(outside_.Append(L"later")));
  const base::FilePath later = outside_.Append(L"later").Append(L"deeper");
  allow_.push_back(later);
  Run(L"cmd.exe /d /c \"mkdir \"" + later.value() + L"\" && echo x> \"" +
      later.Append(L"f.txt").value() + L"\" & echo x> \"" +
      outside_.Append(L"later").Append(L"g.txt").value() + L"\"\"");
  EXPECT_TRUE(base::PathExists(later.Append(L"f.txt")));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"later").Append(L"g.txt")));
}

// A default folder whose parents do not exist yet: the folders on the way
// may be created (empty), nothing else outside may be written (G18).
TEST_F(WriteGuardTest, TheFoldersOnTheWayToAnAllowedFolderCanBeCreated) {
  const base::FilePath top = outside_.Append(L"tool");
  const base::FilePath allowed = top.Append(L"cache").Append(L"data");
  const base::FilePath stamps = outside_.Append(L"stamps");
  allow_.push_back(allowed);
  allow_.push_back(stamps.Append(L"*.sentinel"));
  const std::wstring out = outside_.value();
  // Names compare case-insensitively.
  EXPECT_EQ(0UL, Op(L"mkdir", {outside_.Append(L"TOOL").value()}));
  EXPECT_EQ(0UL, Op(L"mkdir", {top.Append(L"cache").value()}));
  EXPECT_EQ(0UL, Op(L"mkdir", {allowed.value()}));
  EXPECT_EQ(0UL, Op(L"write", {allowed.Append(L"f.txt").value()}));
  // The wildcard rule's fixed part is on the way too.
  EXPECT_EQ(0UL, Op(L"mkdir", {stamps.value()}));
  EXPECT_EQ(0UL, Op(L"write", {stamps.Append(L"a.sentinel").value()}));
  // A file on the way, a folder off the way, and a file in a folder made
  // on the way stay refused.
  EXPECT_EQ(kDenied, Op(L"write", {top.Append(L"f.txt").value()}));
  EXPECT_EQ(kDenied, Op(L"mkdir", {top.Append(L"other").value()}));
  EXPECT_EQ(kDenied, Op(L"write", {stamps.Append(L"b.txt").value()}));
  EXPECT_EQ(kDenied, Op(L"mkdir", {out + L"\\elsewhere"}));
  // A rule with an intermediate wildcard: the folders matched on the way
  // are on the way too.
  const base::FilePath wild = outside_.Append(L"wild");
  allow_.push_back(wild.Append(L"*").Append(L"leaf"));
  EXPECT_EQ(0UL, Op(L"mkdir", {wild.value()}));
  EXPECT_EQ(0UL, Op(L"mkdir", {wild.Append(L"branch").value()}));
  EXPECT_EQ(0UL, Op(L"mkdir", {wild.Append(L"branch").Append(L"leaf").value()}));
  EXPECT_EQ(kDenied, Op(L"mkdir", {wild.Append(L"branch").Append(L"other").value()}));
  // A folder create on the way that asks for a write right is refused.
  allow_.push_back(outside_.Append(L"stamps2").Append(L"*.sentinel"));
  EXPECT_EQ(0xC0000022UL, Op(L"rootrel-folder-wa", {out, L"stamps2"}));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"stamps2")));
  EXPECT_FALSE(base::PathExists(top.Append(L"f.txt")));
  EXPECT_FALSE(base::PathExists(top.Append(L"other")));
}

// Release-build overhead of a guarded run (F-45). Timed, not asserted: this
// is a measurement, printed for the run log, so it never fails a build.
TEST_F(WriteGuardTest, Perf) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();

  // Per guarded write-open on an allowed path: the hook, rule check and
  // process spawn, averaged over many tiny ops.
  const int writes = 200;
  const base::TimeTicks start_writes = base::TimeTicks::Now();
  for (int i = 0; i < writes; ++i) {
    const std::wstring line = Quoted(ops_) + L" --op write \"" + in +
                              L"\\w" + base::NumberToWString(i) + L".txt\"";
    ChildProcessOutcome outcome = Run(line);
    ASSERT_TRUE(outcome.write_guard);
  }
  const base::TimeDelta guarded_write = base::TimeTicks::Now() - start_writes;

  // The same ops with no guard: the launch and file cost alone.
  allow_.clear();
  const base::TimeTicks start_plain = base::TimeTicks::Now();
  for (int i = 0; i < writes; ++i) {
    const std::wstring line = Quoted(ops_) + L" --op write \"" + in +
                              L"\\p" + base::NumberToWString(i) + L".txt\"";
    ChildProcessOutcome outcome = Run(line);
    (void)outcome;
  }
  const base::TimeDelta plain_write = base::TimeTicks::Now() - start_plain;

  // A write the guard must refuse: interception and the access-denied path.
  allow_ = {project_};
  const int refused = 200;
  const base::TimeTicks start_refused = base::TimeTicks::Now();
  for (int i = 0; i < refused; ++i) {
    const std::wstring line = Quoted(ops_) + L" --op write \"" + out +
                              L"\\r" + base::NumberToWString(i) + L".txt\"";
    Run(line);
  }
  const base::TimeDelta refused_write = base::TimeTicks::Now() - start_refused;

  // Per write-open in one process: `write-many` times each of N opens, so
  // the number is the interception itself, not the process launch.
  const auto many = [&](const std::wstring& folder, const std::wstring& tag) {
    const std::wstring line = Quoted(ops_) + L" --op write-many \"" + folder +
                              L"\" 5000";
    ChildProcessOutcome outcome = Run(line);
    const std::string output(outcome.stdout_bytes.begin(),
                             outcome.stdout_bytes.end());
    // The helper prints "op=... result=N\n" then "X us/open (M)".
    const size_t at = output.find("us/open");
    const size_t line_start = output.rfind('\n', at) == std::string::npos
                                  ? 0
                                  : output.rfind('\n', at) + 1;
    printf("[WriteGuardPerf] %-22ls: %s\n", tag.c_str(),
           output.substr(line_start, at + 7 - line_start).c_str());
  };
  many(in, L"write-open/op in-proc");
  many(out, L"refused/op in-proc");

  // One spawn of a child of the other bitness (the rundll32 helper), twice.
  const std::wstring wow = L"C:\\Windows\\SysWOW64\\cmd.exe";
  base::TimeDelta cross = base::TimeDelta();
  if (base::PathExists(base::FilePath(wow))) {
    const base::TimeTicks start_cross = base::TimeTicks::Now();
    Run(wow + L" /d /c \"echo x> \"" + in + L"\\cross.txt\"\"");
    cross = base::TimeTicks::Now() - start_cross;
  }

  const auto us = [](base::TimeDelta d, int n) {
    return d.InMicroseconds() / static_cast<double>(n);
  };
  printf("[WriteGuardPerf] guarded write-open  : %8.1f us/op (%d)\n",
         us(guarded_write, writes), writes);
  printf("[WriteGuardPerf] plain write-open    : %8.1f us/op (%d)\n",
         us(plain_write, writes), writes);
  printf("[WriteGuardPerf] refused write       : %8.1f us/op (%d)\n",
         us(refused_write, refused), refused);
  if (cross != base::TimeDelta()) {
    printf("[WriteGuardPerf] cross-bitness spawn : %8.1f ms\n",
           cross.InMillisecondsF());
  }
}

TEST_F(WriteGuardTest, ReachesChildrenOfBothBitnesses) {
  const std::wstring out = outside_.value();
  const std::wstring in = project_.value();
  Run(L"cmd.exe /d /c \"echo x> \"" + out + L"\\cmd.txt\"\"");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"cmd.txt")));
  Run(L"cmd.exe /d /c \"echo x> \"" + in + L"\\cmd.txt\"\"");
  EXPECT_TRUE(base::PathExists(project_.Append(L"cmd.txt")));
  Run(L"cmd.exe /d /c cmd.exe /d /c \"echo x> \"" + out + L"\\gc.txt\"\"");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"gc.txt")));

  const std::wstring wow = L"C:\\Windows\\SysWOW64\\cmd.exe";
  if (base::PathExists(base::FilePath(wow))) {
    ChildProcessOutcome outcome =
        Run(L"cmd.exe /d /c " + wow + L" /d /c \"echo x> \"" + out +
            L"\\wow.txt\"\"");
    EXPECT_FALSE(base::PathExists(outside_.Append(L"wow.txt")));
    ASSERT_TRUE(outcome.write_guard);
    EXPECT_TRUE(outcome.write_guard->reason.empty())
        << outcome.write_guard->reason;
    Run(wow + L" /d /c \"echo x> \"" + out + L"\\wow-first.txt\"\"");
    EXPECT_FALSE(base::PathExists(outside_.Append(L"wow-first.txt")));
    Run(wow + L" /d /c \"echo x> \"" + in + L"\\wow.txt\"\"");
    EXPECT_TRUE(base::PathExists(project_.Append(L"wow.txt")));
  }
}

// Without the 32-bit DLL a 32-bit child runs unguarded and the call says so;
// the call still ends, and 64-bit processes stay guarded.
TEST_F(WriteGuardTest, AMissingTwinDllLeavesOnlyTheOtherBitnessUnguarded) {
  const std::wstring wow = L"C:\\Windows\\SysWOW64\\cmd.exe";
  if (!base::PathExists(base::FilePath(wow))) {
    return;
  }
  base::FilePath exe_dir;
  ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
  const base::FilePath dll_dir = base_.Append(L"one dll");
  ASSERT_TRUE(base::CreateDirectory(dll_dir));
  ASSERT_TRUE(base::CopyFile(exe_dir.Append(L"safe_code64.dll"),
                             dll_dir.Append(L"safe_code64.dll")));
  WriteGuardCall::SetDllDirForTesting(dll_dir);

  const std::wstring out = outside_.value();
  ChildProcessOutcome outcome =
      Run(L"cmd.exe /d /c \"echo x> \"" + out + L"\\native.txt\" & " + wow +
          L" /d /c \"echo x> \"" + out + L"\\wow.txt\"\"\"");
  EXPECT_FALSE(outcome.timed_out);
  EXPECT_FALSE(base::PathExists(outside_.Append(L"native.txt")));
  EXPECT_TRUE(base::PathExists(outside_.Append(L"wow.txt")));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_TRUE(outcome.write_guard->applied);
  EXPECT_EQ(outcome.write_guard->reason, kWriteGuardChildInjectFailedReason);
  EXPECT_GE(outcome.write_guard->refused_count, 1u);
}

// A rule whose only existing ancestor is the drive root still holds.
TEST_F(WriteGuardTest, AFolderUnderTheDriveRootCanBeAllowed) {
  const std::wstring drive = base_.value().substr(0, 3);
  const base::FilePath top(drive + L"velloc-guard-test-" +
                           base_.BaseName().value());
  ASSERT_FALSE(base::PathExists(top));
  const base::FilePath later = top.Append(L"deeper");
  allow_.push_back(top);
  const base::FilePath sibling(top.value() + L"-sibling");
  ChildProcessOutcome outcome =
      Run(L"cmd.exe /d /c \"mkdir \"" + later.value() + L"\" && echo x> \"" +
          later.Append(L"f.txt").value() + L"\" & mkdir \"" + sibling.value() +
          L"\"\"");
  const bool written = base::PathExists(later.Append(L"f.txt"));
  const bool sibling_made = base::PathExists(sibling);
  base::DeletePathRecursively(top);
  base::DeletePathRecursively(sibling);
  EXPECT_TRUE(written);
  EXPECT_FALSE(sibling_made);
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_TRUE(outcome.write_guard->applied) << outcome.write_guard->reason;
}

// A wildcard as the first folder matches below the drive root, not below
// the current folder.
TEST_F(WriteGuardTest, AWildcardRightAfterTheDriveMatchesFromTheRoot) {
  const std::wstring path = project_.value();
  const size_t second = path.find(L'\\', 3);
  ASSERT_NE(second, std::wstring::npos);
  allow_ = {base::FilePath(path.substr(0, 3) + L"*" + path.substr(second))};
  EXPECT_EQ(0UL, Op(L"write", {path + L"\\root-wild.txt"}));
  EXPECT_EQ(kDenied, Op(L"write", {outside_.value() + L"\\root-wild.txt"}));
}

// Fails open: without the DLL the command still runs, unguarded, and the
// report says why.
TEST_F(WriteGuardTest, RunsUnguardedWhenTheDllIsMissing) {
  WriteGuardCall::SetDllDirForTesting(base_.Append(L"no-dll-here"));
  ChildProcessOutcome outcome;
  EXPECT_EQ(0UL, Op(L"write", {outside_.Append(L"open.txt").value()},
                    &outcome));
  EXPECT_TRUE(outcome.launched);
  EXPECT_TRUE(base::PathExists(outside_.Append(L"open.txt")));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_FALSE(outcome.write_guard->applied);
  EXPECT_EQ(outcome.write_guard->reason, kWriteGuardDllMissingReason);
}

// The report names a refused path whole, whatever words the path holds.
TEST_F(WriteGuardTest, ARefusedPathHoldingLogWordsIsReportedWhole) {
  const base::FilePath target = outside_.Append(L"a DENY path=b.txt");
  ChildProcessOutcome outcome;
  EXPECT_EQ(kDenied, Op(L"write", {target.value()}, &outcome));
  EXPECT_FALSE(base::PathExists(target));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_GE(outcome.write_guard->refused_count, 1u);
  bool named = false;
  for (const base::FilePath& refused : outcome.write_guard->refused) {
    named = named || base::FilePath::CompareEqualIgnoreCase(refused.value(),
                                                            target.value());
  }
  EXPECT_TRUE(named);
}

// A rule on a drive that is not there is left out, and the report says so
// without calling it a refusal.
TEST_F(WriteGuardTest, ARuleThatDoesNotResolveIsReported) {
  std::wstring missing;
  for (wchar_t letter = L'Z'; letter >= L'D' && missing.empty(); --letter) {
    const std::wstring root = std::wstring(1, letter) + L":\\";
    if (::GetDriveTypeW(root.c_str()) == DRIVE_NO_ROOT_DIR) {
      missing = root;
    }
  }
  if (missing.empty()) {
    return;
  }
  allow_.push_back(base::FilePath(missing + L"cache"));
  ChildProcessOutcome outcome;
  EXPECT_EQ(0UL, Op(L"write", {project_.Append(L"ok.txt").value()}, &outcome));
  ASSERT_TRUE(outcome.write_guard);
  EXPECT_TRUE(outcome.write_guard->applied);
  EXPECT_TRUE(outcome.write_guard->reason.empty());
  EXPECT_EQ(outcome.write_guard->refused_count, 0u);
  EXPECT_EQ(outcome.write_guard->dropped_rule_count, 1u);
  const std::string expected =
      "RULE-DROPPED rule=" + base::WideToUTF8(missing) + "cache";
  bool noted = false;
  for (const std::string& note : outcome.write_guard->notes) {
    noted = noted || note == expected;
  }
  EXPECT_TRUE(noted);
}

// The rules travel in the process, not in the environment: a guarded
// child's environment names no allowed folder.
TEST_F(WriteGuardTest, TheEnvironmentDoesNotCarryTheRules) {
  ChildProcessOutcome outcome = Run(L"cmd.exe /d /c set");
  const std::string output(outcome.stdout_bytes.begin(),
                           outcome.stdout_bytes.end());
  ASSERT_NE(base::ToLowerASCII(output).find("path="), std::string::npos) << output;
  EXPECT_EQ(
      base::ToLowerASCII(output).find(base::ToLowerASCII(
          base::WideToUTF8(project_.BaseName().value()))),
      std::string::npos)
      << output;
}

// Rename and link destinations and attribute changes outside are refused
// like writes; a name relative to an open folder outside is resolved first.
TEST_F(WriteGuardTest, RefusesLinksAttributesAndRelativeNamesOutside) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();
  EXPECT_EQ(kDenied,
            Op(L"hardlink", {out + L"\\link.txt", in + L"\\inside.txt"}));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"link.txt")));
  EXPECT_EQ(0UL,
            Op(L"hardlink", {in + L"\\link.txt", in + L"\\inside.txt"}));
  EXPECT_EQ(kDenied, Op(L"setattr", {out + L"\\existing.txt"}));
  EXPECT_EQ(0UL, Op(L"setattr", {in + L"\\inside.txt"}));
  ASSERT_TRUE(base::CreateDirectory(outside_.Append(L"keep")));
  EXPECT_EQ(kDenied, Op(L"rmdir", {out + L"\\keep"}));
  EXPECT_TRUE(base::PathExists(outside_.Append(L"keep")));
  EXPECT_NE(0UL, Op(L"rootrel", {out, L"rel.txt"}));
  EXPECT_FALSE(base::PathExists(outside_.Append(L"rel.txt")));
  EXPECT_EQ(0UL, Op(L"rootrel", {in, L"rel.txt"}));
}

}  // namespace
}  // namespace nexus
