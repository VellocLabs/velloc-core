// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"

namespace nexus {

WriteGuardCall::WriteGuardCall(const std::vector<base::FilePath>& allow,
                               const base::FilePath& dll_dir,
                               const std::vector<std::string>& protect,
                               const std::vector<std::string>& exempt)
    : reason_(kWriteGuardUnsupportedReason) {}

WriteGuardCall::~WriteGuardCall() = default;

// static
base::FilePath WriteGuardCall::DefaultDllDir() {
  return base::FilePath();
}

// static
void WriteGuardCall::SetDllDirForTesting(const base::FilePath& dir) {}

WriteGuardReport WriteGuardCall::Finish() {
  WriteGuardReport report;
  report.reason = reason_;
  return report;
}

}  // namespace nexus
