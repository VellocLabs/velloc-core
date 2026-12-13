// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"

namespace nexus {

bool CanLaunchConfined(const ConfinedLaunch& launch) {
  return false;
}

base::expected<ConfinedLaunch, std::string> PrepareConfinedLaunch(
    ConfinementLevel level,
    const base::FilePath& workspace_root,
    const base::FilePath& temp_dir,
    ConfinementShape shape) {
  return base::unexpected("no confinement backend on this platform");
}

ConfinementBackendInfo DescribeConfinementBackend() {
  ConfinementBackendInfo info;
  info.id = "none";
  info.available = false;
  return info;
}

}  // namespace nexus
