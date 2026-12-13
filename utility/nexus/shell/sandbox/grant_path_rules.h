// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_RULES_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_RULES_H_

#include "base/files/file_path.h"

namespace nexus {

// The comparison form of a directory path: separators normalized, trailing
// separators dropped and, on Windows, upper-cased with the invariant locale.
// Empty when `path` is empty or cannot be folded.
base::FilePath::StringType FoldGrantPath(const base::FilePath& path);

// True when `parent` and `child` fold to the same path or `child` lies below
// `parent`. Both are compared as folded text; neither is resolved on disk.
bool GrantPathEqualsOrContains(const base::FilePath& parent,
                               const base::FilePath& child);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_PATH_RULES_H_
