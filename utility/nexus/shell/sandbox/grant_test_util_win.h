// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_TEST_UTIL_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_TEST_UTIL_WIN_H_

#include <windows.h>

#include <compare>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/file_path_reparse_point_win.h"
#include "base/win/sid.h"

namespace nexus {

// One access entry as a test sees it, read straight from the object.
struct TestAce {
  auto operator<=>(const TestAce&) const = default;

  BYTE type = 0;
  BYTE flags = 0;
  DWORD mask = 0;
  std::wstring sid;
};

// The access list of `path`, in stored order.
std::vector<TestAce> ReadDaclEntries(const base::FilePath& path);
// The mandatory label entries of `path` (none, or one).
std::vector<TestAce> ReadLabelEntries(const base::FilePath& path);
// True when the access list of `path` does not inherit from its parent.
bool IsDaclProtected(const base::FilePath& path);

bool HasAce(const std::vector<TestAce>& entries,
            BYTE type,
            BYTE flags,
            DWORD mask,
            const base::win::Sid& sid);
// True when any entry names `sid`.
bool NamesSid(const std::vector<TestAce>& entries, const base::win::Sid& sid);

base::win::Sid EveryoneSid();
base::win::Sid LowLabelSid();
base::win::Sid CurrentUserSid();

// The resolved spelling of an existing directory; fails the test otherwise.
base::FilePath ResolvedDirectory(const base::FilePath& directory);

// Makes `link`, created here, a junction to `target` for as long as the
// returned object lives.
std::optional<base::test::FilePathReparsePoint> CreateJunction(
    const base::FilePath& link,
    const base::FilePath& target);

// Rewrites the access list of `path` alone in the order the security tab of
// Explorer restores: explicit denies, explicit allows, then the inherited
// entries, each group in its stored order. False when the write fails.
[[nodiscard]] bool ReorderDaclCanonically(const base::FilePath& path);

// Makes `dir` a new directory under the user's temp directory. Unlike
// `CreateUniqueTempDir`, it never lands in the system temp tree the built-in
// Administrator gets, which a workspace grant refuses as too wide.
[[nodiscard]] bool CreateScratchDir(base::ScopedTempDir& dir);

// The access list every test workspace starts with: inheritable full control
// for the user and for SYSTEM, nothing inherited from the scratch parent.
std::wstring TestWorkspaceDacl();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_GRANT_TEST_UTIL_WIN_H_
