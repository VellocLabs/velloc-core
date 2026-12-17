// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_LAUNCH_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_LAUNCH_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

namespace nexus {

// What one guarded call reports (F-45). Fails open: `applied` false means
// the command ran unguarded and `reason` says why.
struct WriteGuardReport {
  WriteGuardReport();
  ~WriteGuardReport();
  WriteGuardReport(const WriteGuardReport&);
  WriteGuardReport& operator=(const WriteGuardReport&);
  WriteGuardReport(WriteGuardReport&&);
  WriteGuardReport& operator=(WriteGuardReport&&);

  bool applied = false;
  // Empty, or one of the kWriteGuard*Reason values below.
  std::string reason;
  // Up to kMaxReportedRefusals distinct refused paths, DOS form where the
  // volume has a drive letter, in the order first refused.
  std::vector<base::FilePath> refused;
  // Every refused write, repeats included, up to the log's size cap; past
  // it a lower bound.
  uint32_t refused_count = 0;
  // Writes the guard let through because it could not tell where they land.
  // A lower bound: each guarded process logs only its first few.
  uint32_t unresolved_count = 0;
  // Allow rules the guard left out because their folder gave no final path.
  uint32_t dropped_rule_count = 0;
  // Up to kMaxReportedNotes distinct log lines behind the two counts above,
  // for the host's own log. None of the three reaches the caller's facts.
  std::vector<std::string> notes;
};

inline constexpr char kWriteGuardDllMissingReason[] = "dll-missing";
inline constexpr char kWriteGuardSetupFailedReason[] = "setup-failed";
inline constexpr char kWriteGuardInjectFailedReason[] = "inject-failed";
inline constexpr char kWriteGuardChildInjectFailedReason[] =
    "child-inject-failed";
inline constexpr char kWriteGuardUnsupportedReason[] = "unsupported";
inline constexpr size_t kMaxReportedRefusals = 20;
inline constexpr size_t kMaxReportedNotes = 5;

// One guarded call: a private folder holding the configuration (the allow
// rules) and the log the guard DLL appends refusals to. Blocking file work;
// construct, launch and Finish() on worker threads.
class WriteGuardCall {
 public:
  // `allow`: the folders the call may write in (F-45 rule form).
  // `dll_dir`: the folder holding safe_code64.dll and
  // safe_code32.dll.
  WriteGuardCall(const std::vector<base::FilePath>& allow,
                 const base::FilePath& dll_dir);
  WriteGuardCall(const WriteGuardCall&) = delete;
  WriteGuardCall& operator=(const WriteGuardCall&) = delete;
  // Deletes the private folder.
  ~WriteGuardCall();

  // The DLL folder of this build: chrome.dll's own.
  static base::FilePath DefaultDllDir();
  // Replaces DefaultDllDir() until called again with an empty path.
  static void SetDllDirForTesting(const base::FilePath& dir);

#if BUILDFLAG(IS_WIN)
  // Starts `command_line` windowless with the three stdio handles (and only
  // those) inherited, inside `job` when it is set, with the guard put in
  // before its first instruction runs. When the guard cannot be set up or
  // put in, the child still starts, unguarded, and Finish() says why.
  // `*job_assigned` says whether the child joined `job`. Invalid on a
  // launch failure.
  base::Process Launch(std::wstring command_line,
                       const base::FilePath& cwd,
                       const base::EnvironmentMap& env,
                       bool inherit_environment,
                       HANDLE stdin_handle,
                       HANDLE stdout_handle,
                       HANDLE stderr_handle,
                       HANDLE job,
                       bool* job_assigned);
#endif

  // Reads the log into the report. Call once, after the child exits and,
  // where the call can end them, after the processes it started have ended:
  // a process still running may refuse a write the report then misses.
  WriteGuardReport Finish();

 private:
  base::FilePath dir_;
  base::FilePath dll_;
  base::FilePath log_;
  base::FilePath config_path_;
  std::wstring config_;
  bool applied_ = false;
  std::string reason_;
};

// Folds the guard DLL's log text into `report`: one line per event,
// "<pid> <exe>\t<EVENT> ..."; a refusal ends in " path=<NT path>", and a
// line that did not fit ends in "\tcut". A line with no tab is skipped.
// Exposed for tests.
void AddWriteGuardLogToReport(const std::string& log, WriteGuardReport* report);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_LAUNCH_H_
