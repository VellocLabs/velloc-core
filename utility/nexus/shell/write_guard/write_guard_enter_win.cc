// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_enter_win.h"

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_inject_win.h"

namespace nexus {

namespace {

// The rundll32 helper for a child of the other bitness; not guarded.
BOOL CreateHelper(const wchar_t* application,
                  wchar_t* command_line,
                  PROCESS_INFORMATION* info) {
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  return ::CreateProcessW(application, command_line, nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, info);
}

}  // namespace

bool EnterWriteGuard(HANDLE process,
                     const wchar_t* dll,
                     const wchar_t* config,
                     const wchar_t* config_path) {
  return write_guard::GuardChild(process, dll, config, config_path,
                                 &CreateHelper);
}

}  // namespace nexus
