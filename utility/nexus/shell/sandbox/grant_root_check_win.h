// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_ROOT_CHECK_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_ROOT_CHECK_WIN_H_

#include <windows.h>

#include <optional>
#include <vector>

#include "base/files/file_path.h"

namespace nexus {

// The directories a grant root is measured against.
struct GrantRootRules {
  GrantRootRules();
  GrantRootRules(const GrantRootRules&);
  GrantRootRules& operator=(const GrantRootRules&);
  ~GrantRootRules();

  // The user profile, the Windows directory.
  static GrantRootRules ForCurrentUser();

  // A root equal to one of these, or holding one, is too wide.
  std::vector<base::FilePath> held_directories;
  // A root equal to one of these, holding one, or inside one is too wide.
  std::vector<base::FilePath> system_trees;
};

enum class GrantRootVerdict {
  kAcceptable,
  // A drive root, a share root, or a path that is not absolute.
  kVolumeRoot,
  kHoldsProtectedDirectory,
  kSystemTree,
};

// Whether opening `directory` up for writing is obviously too much. Pure:
// compares folded text, touches no disk. Pass resolved paths.
GrantRootVerdict JudgeGrantRoot(const base::FilePath& directory,
                                const GrantRootRules& rules);

// The one spelling of an existing directory: links and short names
// resolved, letter case as stored on disk. nullopt with the Win32 code in
// `error` when `directory` is missing or is not a directory. Blocking.
std::optional<base::FilePath> ResolveGrantDirectory(
    const base::FilePath& directory,
    DWORD* error);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_ROOT_CHECK_WIN_H_
