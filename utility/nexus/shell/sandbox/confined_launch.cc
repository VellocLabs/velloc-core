// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"

namespace nexus {

ConfinedLaunchState::ConfinedLaunchState() = default;
ConfinedLaunchState::~ConfinedLaunchState() = default;

ConfinedLaunch::ConfinedLaunch() = default;
ConfinedLaunch::ConfinedLaunch(const ConfinedLaunch&) = default;
ConfinedLaunch& ConfinedLaunch::operator=(const ConfinedLaunch&) = default;
ConfinedLaunch::ConfinedLaunch(ConfinedLaunch&&) = default;
ConfinedLaunch& ConfinedLaunch::operator=(ConfinedLaunch&&) = default;
ConfinedLaunch::~ConfinedLaunch() = default;

ConfinementBackendInfo::ConfinementBackendInfo() = default;
ConfinementBackendInfo::ConfinementBackendInfo(const ConfinementBackendInfo&) =
    default;
ConfinementBackendInfo& ConfinementBackendInfo::operator=(
    const ConfinementBackendInfo&) = default;
ConfinementBackendInfo::~ConfinementBackendInfo() = default;

}  // namespace nexus
