// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_ENTER_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_ENTER_WIN_H_

#include <windows.h>

namespace nexus {

// Puts the guard DLL `dll` (or its twin of the other bitness, beside it) into
// `process`, created suspended, with `config`; `config_path` is the same
// text as a file for the other-bitness helper. False, with the last error
// set, when it could not (F-45).
bool EnterWriteGuard(HANDLE process,
                     const wchar_t* dll,
                     const wchar_t* config,
                     const wchar_t* config_path);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_ENTER_WIN_H_
