// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RELEASE_E2E_SWITCH_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RELEASE_E2E_SWITCH_H_

#include "base/logging.h"

namespace base {
class CommandLine;
}

namespace nexus {

// Security: on a release build the e2e test surfaces, and DevTools on the
// top-chrome shell page, are opened only by this launch switch, read from
// the process command line; never by a pref, a settings file or a page.
// Whoever sets the launch arguments already controls the machine. A debug
// build always opens them.
inline constexpr char kReleaseE2eSwitch[] = "velloc-release-e2e";

// Whether this binary is a release (NDEBUG) build.
bool IsReleaseBuild();

// Whether the e2e test surfaces and top-chrome DevTools are open: always on
// a debug build, on a release build only when `command_line` carries
// `kReleaseE2eSwitch`.
bool IsReleaseE2eOpenFor(bool release_build,
                         const base::CommandLine& command_line);

// The severity of a diagnostic line that must reach the log of an installed
// release under e2e: ERROR on a release build whose `command_line` carries
// `kReleaseE2eSwitch` (the release log drops INFO), INFO otherwise.
logging::LogSeverity ReleaseE2eTraceSeverityFor(
    bool release_build,
    const base::CommandLine& command_line);

// `ReleaseE2eTraceSeverityFor` for this binary and the current process's
// command line. Browser process, any thread.
logging::LogSeverity ReleaseE2eTraceSeverity();

// Streams one line at `ReleaseE2eTraceSeverity()`; the operands are evaluated
// only when that severity is logged.
#define NEXUS_RELEASE_E2E_TRACE()                                          \
  LAZY_STREAM(                                                             \
      ::logging::LogMessage(__FILE__, __LINE__,                            \
                            ::nexus::ReleaseE2eTraceSeverity())            \
          .stream(),                                                       \
      ::logging::ShouldCreateLogMessage(::nexus::ReleaseE2eTraceSeverity()))

// Whether DevTools may attach to the top-chrome shell page:
// `IsReleaseE2eOpenFor` for this binary and the current process's command
// line. Browser process, any thread.
bool IsTopChromeInspectable();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RELEASE_E2E_SWITCH_H_
