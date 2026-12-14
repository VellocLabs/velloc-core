// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_facts.h"

namespace nexus {

mojom::ShellWriteGuardFactsPtr WriteGuardFactsToMojom(
    const WriteGuardReport& report) {
  auto facts = mojom::ShellWriteGuardFacts::New();
  facts->applied = report.applied;
  facts->reason = report.reason;
  facts->refused = report.refused;
  facts->refused_count = report.refused_count;
  return facts;
}

}  // namespace nexus
