// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_H_

#include <optional>
#include <string>
#include <vector>

#include "base/process/process.h"
#include "base/process/process_handle.h"
#include "base/time/time.h"

namespace base {
class CommandLine;
}

namespace nexus {

// One process in a priority sample. Fields that could not be read stay
// empty and print as "-".
struct PriorityTraceProcess {
  PriorityTraceProcess();
  PriorityTraceProcess(const PriorityTraceProcess&);
  PriorityTraceProcess& operator=(const PriorityTraceProcess&);
  ~PriorityTraceProcess();

  // "runtime", "guest", "shell" or the child's executable name.
  std::string role;
  // Renderers only: how many frames and SharedWorkers it hosts.
  std::optional<int> frames;
  std::optional<int> shared_workers;
  base::ProcessId pid = base::kNullProcessId;
  // The priority content last set on a renderer; renderers only.
  std::optional<base::Process::Priority> voted;
  // The OS priority class, as GetPriorityClass returns it.
  std::optional<int> os_class;
  std::optional<bool> eco_qos;
  std::optional<base::TimeDelta> cpu;
};

// The process priority trace runs only when the launch command line carries
// the release e2e switch, on any build. (P-2)
bool IsPriorityTraceOnFor(const base::CommandLine& command_line);

// One log line for a sample taken `uptime` after the trace started.
std::string FormatPriorityTrace(base::TimeDelta uptime,
                                const std::vector<PriorityTraceProcess>& procs);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_H_
