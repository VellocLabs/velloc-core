// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_SAMPLER_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_SAMPLER_H_

namespace nexus {

// Starts logging, every few seconds for the browser's lifetime, the priority
// of the "nexus" partition's renderers (the runtime group's one marked
// "runtime"), the shell service process and its descendants. A no-op unless
// `IsPriorityTraceOnFor` the current command line. UI thread. (P-2)
void StartNexusPriorityTrace();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PRIORITY_TRACE_SAMPLER_H_
