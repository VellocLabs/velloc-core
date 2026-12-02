// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"

#include "base/command_line.h"

namespace nexus {

bool IsReleaseBuild() {
#if defined(NDEBUG)
  return true;
#else
  return false;
#endif
}

bool IsReleaseE2eOpenFor(bool release_build,
                         const base::CommandLine& command_line) {
  return !release_build || command_line.HasSwitch(kReleaseE2eSwitch);
}

logging::LogSeverity ReleaseE2eTraceSeverityFor(
    bool release_build,
    const base::CommandLine& command_line) {
  return release_build && command_line.HasSwitch(kReleaseE2eSwitch)
             ? logging::LOGGING_ERROR
             : logging::LOGGING_INFO;
}

logging::LogSeverity ReleaseE2eTraceSeverity() {
  return ReleaseE2eTraceSeverityFor(IsReleaseBuild(),
                                    *base::CommandLine::ForCurrentProcess());
}

bool IsTopChromeInspectable() {
  return IsReleaseE2eOpenFor(IsReleaseBuild(),
                             *base::CommandLine::ForCurrentProcess());
}

}  // namespace nexus
