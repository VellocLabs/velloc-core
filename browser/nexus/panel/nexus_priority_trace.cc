// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_priority_trace.h"

#include "base/command_line.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/stringprintf.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

namespace nexus {

namespace {

std::string PriorityText(base::Process::Priority priority) {
  switch (priority) {
    case base::Process::Priority::kBestEffort:
      return "best-effort";
    case base::Process::Priority::kUserVisible:
      return "user-visible";
    case base::Process::Priority::kUserBlocking:
      return "user-blocking";
  }
  return "?";
}

std::string OsClassText(int os_class) {
#if BUILDFLAG(IS_WIN)
  switch (static_cast<DWORD>(os_class)) {
    case IDLE_PRIORITY_CLASS:
      return "idle";
    case BELOW_NORMAL_PRIORITY_CLASS:
      return "below-normal";
    case NORMAL_PRIORITY_CLASS:
      return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS:
      return "above-normal";
    case HIGH_PRIORITY_CLASS:
      return "high";
    case REALTIME_PRIORITY_CLASS:
      return "realtime";
  }
#endif
  return base::NumberToString(os_class);
}

}  // namespace

PriorityTraceProcess::PriorityTraceProcess() = default;
PriorityTraceProcess::PriorityTraceProcess(const PriorityTraceProcess&) =
    default;
PriorityTraceProcess& PriorityTraceProcess::operator=(
    const PriorityTraceProcess&) = default;
PriorityTraceProcess::~PriorityTraceProcess() = default;

bool IsPriorityTraceOnFor(const base::CommandLine& command_line) {
  return command_line.HasSwitch(kReleaseE2eSwitch);
}

std::string FormatPriorityTrace(
    base::TimeDelta uptime,
    const std::vector<PriorityTraceProcess>& procs) {
  std::string line =
      base::StringPrintf("[PriorityTrace] t=%.1fs", uptime.InSecondsF());
  for (const PriorityTraceProcess& proc : procs) {
    base::StrAppend(
        &line,
        {" ", proc.role, "=", base::NumberToString(proc.pid), "/frames:",
         proc.frames ? base::NumberToString(*proc.frames) : "-", "/workers:",
         proc.shared_workers ? base::NumberToString(*proc.shared_workers)
                             : "-",
         "/voted:",
         proc.voted ? PriorityText(*proc.voted) : "-", "/class:",
         proc.os_class ? OsClassText(*proc.os_class) : "-", "/eco:",
         proc.eco_qos ? (*proc.eco_qos ? "on" : "off") : "-", "/cpu:",
         proc.cpu ? base::StringPrintf("%.2fs", proc.cpu->InSecondsF())
                  : "-"});
  }
  if (procs.empty()) {
    line += " none";
  }
  return line;
}

}  // namespace nexus
