// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_MANAGED_SETTINGS_DIR_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_MANAGED_SETTINGS_DIR_H_

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "build/build_config.h"

namespace nexus {

// The managed settings file inside the managed settings folder (F-13).
inline constexpr base::FilePath::CharType kManagedSettingsFileName[] =
    FILE_PATH_LITERAL("managed-settings.json");

// Security: the managed settings folder outranks every other settings file
// (F-13), so the runtime may read it only when no one but an administrator
// could have written it. True when `path` is an existing directory that is
// not a reparse point, owned by Administrators, SYSTEM or TrustedInstaller,
// whose DACL grants write, delete or permission-change rights to those
// accounts alone (an inherit-only CREATOR OWNER entry is allowed). Blocking.
bool IsAdminOnlyDirectory(const base::FilePath& path);

// `%ProgramData%\Velloc` when it passes `IsAdminOnlyDirectory` and its
// `kManagedSettingsFileName`, if present, is a plain file that passes the
// same owner and DACL check; else nullopt: missing, unsafe, or not on
// Windows all mean "no managed layer". Blocking.
std::optional<base::FilePath> TrustedManagedSettingsDir();

#if BUILDFLAG(IS_WIN)
// The owner and DACL half of the check, on a security descriptor in SDDL.
bool IsAdminOnlySddlForTesting(const std::wstring& sddl);
#endif

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_MANAGED_SETTINGS_DIR_H_
