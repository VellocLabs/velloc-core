// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_FACTS_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_FACTS_H_

#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"

namespace nexus {

// The exit's `write_guard` for a guarded call's report (F-45).
mojom::ShellWriteGuardFactsPtr WriteGuardFactsToMojom(
    const WriteGuardReport& report);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_FACTS_H_
