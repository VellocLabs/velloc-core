// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_

#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// The write capability a prepared root was opened to; the confined token
// carries it. Null for a null `write_root`.
// Contract: on Windows every `PreparedWriteRoot` is made by this backend.
const base::win::Sid* WriteCapabilityOf(const PreparedWriteRoot* write_root);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_WORKSPACE_WIN_H_
