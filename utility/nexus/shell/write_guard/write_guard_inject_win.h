// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Puts the write guard DLL and its configuration into a process created
// suspended (F-45). Shared by the guard DLL (for children) and the shell
// service (for the first process); no C runtime calls.
//
// Same bitness: Detours adds the DLL to the child's import table, so it
// loads before the child's own code, and the configuration is copied in as a
// Detours payload. Other bitness: rundll32 of the child's bitness runs the
// twin DLL's GuardHelper export (safe_code32.dll and
// safe_code64.dll sit side by side), which reads the configuration
// file and does the same from the child's side.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_INJECT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_INJECT_WIN_H_

#include <windows.h>

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_text_win.h"
#include "detours.h"

namespace write_guard {

// {6c1f3c3e-8a51-4c4e-9b2c-5f2f0d8e7a41}
constexpr GUID kConfigGuid = {
    0x6c1f3c3e,
    0x8a51,
    0x4c4e,
    {0x9b, 0x2c, 0x5f, 0x2f, 0x0d, 0x8e, 0x7a, 0x41}};

// True when |process| is a 32-bit process.
inline bool IsProcess32(HANDLE process) {
  USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  if (!::IsWow64Process2(process, &process_machine, &native_machine)) {
    return sizeof(void*) == 4;
  }
  return process_machine == IMAGE_FILE_MACHINE_I386;
}

// The guard DLL for the other bitness: "...64.dll" <-> "...32.dll".
inline bool OtherBitnessDll(const wchar_t* dll, wchar_t* out, size_t capacity) {
  const size_t length = Length(dll);
  if (length < 6 || length >= capacity) {
    return false;
  }
  CopyChars(out, dll, length + 1);
  wchar_t* digits = out + length - 6;  // "64.dll"
  if (digits[0] == L'6' && digits[1] == L'4') {
    digits[0] = L'3';
    digits[1] = L'2';
    return true;
  }
  if (digits[0] == L'3' && digits[1] == L'2') {
    digits[0] = L'6';
    digits[1] = L'4';
    return true;
  }
  return false;
}

// The import table holds an ANSI name: the short path stands in when the long
// one does not survive the ANSI code page.
inline bool AnsiPath(const wchar_t* path, char* out, int capacity) {
  BOOL lossy = FALSE;
  int bytes = ::WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, path, -1,
                                    out, capacity, nullptr, &lossy);
  if (bytes > 0 && !lossy) {
    return true;
  }
  wchar_t short_path[MAX_PATH];
  if (!::GetShortPathNameW(path, short_path, MAX_PATH)) {
    return false;
  }
  lossy = FALSE;
  bytes = ::WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, short_path, -1,
                                out, capacity, nullptr, &lossy);
  return bytes > 0 && !lossy;
}

// Same bitness: import-table entry plus configuration payload.
inline bool UpdateSameBitness(HANDLE process,
                              const wchar_t* dll,
                              const wchar_t* config) {
  char ansi[MAX_PATH * 2];
  if (!AnsiPath(dll, ansi, sizeof(ansi))) {
    ::SetLastError(ERROR_BAD_PATHNAME);
    return false;
  }
  LPCSTR dlls[] = {ansi};
  if (!::DetourUpdateProcessWithDll(process, dlls, 1)) {
    return false;
  }
  return ::DetourCopyPayloadToProcess(
             process, kConfigGuid, const_cast<wchar_t*>(config),
             static_cast<DWORD>((Length(config) + 1) * sizeof(wchar_t))) !=
         FALSE;
}

// Starts a helper process (not guarded) and fills |info|.
using CreateHelperFn = BOOL (*)(const wchar_t* application,
                                wchar_t* command_line,
                                PROCESS_INFORMATION* info);

// How long the helper gets to update a child. It only reads a small file and
// patches one suspended process.
constexpr DWORD kHelperWaitMs = 10000;

// Other bitness: runs "rundll32 <twin dll>,GuardHelper <pid> <config file>"
// of the child's bitness and waits for it. Fails without starting the helper
// when the twin DLL is not there (rundll32 would stop on an error box nobody
// sees), and ends a helper that does not finish in |kHelperWaitMs|.
inline bool UpdateViaHelper(DWORD pid,
                            bool child_is_32,
                            const wchar_t* dll,
                            const wchar_t* config_path,
                            CreateHelperFn create) {
  wchar_t twin[MAX_PATH * 2];
  if (!config_path || !config_path[0] ||
      !OtherBitnessDll(dll, twin, MAX_PATH * 2)) {
    ::SetLastError(ERROR_BAD_PATHNAME);
    return false;
  }
  if (::GetFileAttributesW(twin) == INVALID_FILE_ATTRIBUTES) {
    ::SetLastError(ERROR_FILE_NOT_FOUND);
    return false;
  }
  wchar_t windows[MAX_PATH];
  const UINT windows_length = ::GetWindowsDirectoryW(windows, MAX_PATH);
  if (windows_length == 0 || windows_length >= MAX_PATH) {
    return false;
  }
  Text application;
  application.Add(windows).Add(
      child_is_32 ? L"\\SysWOW64\\rundll32.exe"
                  : (sizeof(void*) == 4 ? L"\\Sysnative\\rundll32.exe"
                                        : L"\\System32\\rundll32.exe"));
  Text command;
  command.Add(L"rundll32.exe \"")
      .Add(twin)
      .Add(L"\",GuardHelper ")
      .Dec(pid)
      .Add(L" ")
      .Add(config_path);
  wchar_t line[Text::kCapacity];
  CopyChars(line, command.get(), command.length() + 1);

  PROCESS_INFORMATION info = {};
  if (!create(application.get(), line, &info)) {
    return false;
  }
  const bool finished =
      ::WaitForSingleObject(info.hProcess, kHelperWaitMs) == WAIT_OBJECT_0;
  DWORD exit_code = 1;
  if (finished) {
    ::GetExitCodeProcess(info.hProcess, &exit_code);
  } else {
    ::TerminateProcess(info.hProcess, 1);
  }
  ::CloseHandle(info.hThread);
  ::CloseHandle(info.hProcess);
  if (!finished) {
    ::SetLastError(ERROR_TIMEOUT);
    return false;
  }
  if (exit_code != 0) {
    ::SetLastError(exit_code);
    return false;
  }
  return true;
}

// Puts |dll| (this bitness) or its twin into the suspended |process| with
// |config|. Returns false with the last error set when it could not.
inline bool GuardChild(HANDLE process,
                       const wchar_t* dll,
                       const wchar_t* config,
                       const wchar_t* config_path,
                       CreateHelperFn create) {
  // Fails open on an ARM64 host for a child that is not x86: a native ARM64
  // child cannot load either DLL, and an x64 child cannot be told apart from
  // it here. An x86 child is guarded through the 32-bit twin.
  USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  if (::IsWow64Process2(process, &process_machine, &native_machine) &&
      native_machine == IMAGE_FILE_MACHINE_ARM64 &&
      process_machine != IMAGE_FILE_MACHINE_I386) {
    ::SetLastError(ERROR_NOT_SUPPORTED);
    return false;
  }
  const bool self_is_32 = sizeof(void*) == 4;
  const bool child_is_32 = IsProcess32(process);
  if (child_is_32 == self_is_32) {
    return UpdateSameBitness(process, dll, config);
  }
  return UpdateViaHelper(::GetProcessId(process), child_is_32, dll,
                         config_path, create);
}

// Reads the UTF-16 configuration file the shell service wrote into |out|.
inline bool ReadConfigFile(const wchar_t* path, wchar_t* out, size_t capacity) {
  HANDLE file = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD bytes = 0;
  const BOOL read =
      ::ReadFile(file, out, static_cast<DWORD>((capacity - 1) * sizeof(wchar_t)),
                 &bytes, nullptr);
  ::CloseHandle(file);
  if (!read) {
    return false;
  }
  out[bytes / sizeof(wchar_t)] = 0;
  return true;
}

}  // namespace write_guard

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_WRITE_GUARD_WRITE_GUARD_INJECT_WIN_H_
