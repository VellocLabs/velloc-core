// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: puts the guard DLL and its configuration into a
// process that was created suspended. Shared by the guard DLL (children) and
// the launcher (the first process).
//
// Same bitness: Detours adds the DLL to the child's import table, so it loads
// before any of the child's code runs, and the configuration is copied in as
// a Detours payload. Other bitness: a rundll32 of the child's bitness loads
// the twin guard DLL (spike_hook_guard32.dll / spike_hook_guard64.dll, next
// to this one) and runs its GuardHelper export, which does the same from the
// child's side.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_

#include <windows.h>

#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_text_win.h"
#include "detours.h"

namespace spike_hook_guard {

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

// Other bitness: runs "rundll32 <twin dll>,GuardHelper <pid> <hex config>" of the
// child's bitness and waits for it.
inline bool UpdateViaHelper(DWORD pid,
                            bool child_is_32,
                            const wchar_t* dll,
                            const wchar_t* config,
                            CreateHelperFn create) {
  wchar_t twin[MAX_PATH * 2];
  if (!OtherBitnessDll(dll, twin, MAX_PATH * 2)) {
    ::SetLastError(ERROR_BAD_PATHNAME);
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
  const size_t config_chars = Length(config);
  const size_t capacity = 64 + Length(twin) + config_chars * 4;
  wchar_t* command = static_cast<wchar_t*>(::HeapAlloc(
      ::GetProcessHeap(), HEAP_ZERO_MEMORY, capacity * sizeof(wchar_t)));
  if (!command) {
    return false;
  }
  size_t at = 0;
  auto put = [&](const wchar_t* text) {
    const size_t n = Length(text);
    CopyChars(command + at, text, n);
    at += n;
  };
  put(L"rundll32.exe \"");
  put(twin);
  put(L"\",GuardHelper ");
  Text pid_text;
  pid_text.Dec(pid);
  put(pid_text.get());
  put(L" ");
  static const wchar_t kHex[] = L"0123456789abcdef";
  for (size_t i = 0; i < config_chars; ++i) {
    const unsigned value = config[i];
    command[at++] = kHex[(value >> 12) & 0xF];
    command[at++] = kHex[(value >> 8) & 0xF];
    command[at++] = kHex[(value >> 4) & 0xF];
    command[at++] = kHex[value & 0xF];
  }
  command[at] = 0;

  PROCESS_INFORMATION info = {};
  const BOOL started = create(application.get(), command, &info);
  ::HeapFree(::GetProcessHeap(), 0, command);
  if (!started) {
    return false;
  }
  ::WaitForSingleObject(info.hProcess, INFINITE);
  DWORD exit_code = 1;
  ::GetExitCodeProcess(info.hProcess, &exit_code);
  ::CloseHandle(info.hThread);
  ::CloseHandle(info.hProcess);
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
                       CreateHelperFn create) {
  const bool self_is_32 = sizeof(void*) == 4;
  const bool child_is_32 = IsProcess32(process);
  if (child_is_32 == self_is_32) {
    return UpdateSameBitness(process, dll, config);
  }
  return UpdateViaHelper(::GetProcessId(process), child_is_32, dll, config,
                         create);
}

// Decodes the helper's hex configuration into |out|.
inline bool DecodeHex(const char* hex, wchar_t* out, size_t capacity) {
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    return -1;
  };
  size_t chars = 0;
  while (hex[0] && hex[1] && hex[2] && hex[3]) {
    if (chars + 1 >= capacity) {
      return false;
    }
    int value = 0;
    for (int i = 0; i < 4; ++i) {
      const int n = nibble(hex[i]);
      if (n < 0) {
        return false;
      }
      value = (value << 4) | n;
    }
    out[chars++] = static_cast<wchar_t>(value);
    hex += 4;
  }
  out[chars] = 0;
  return true;
}

}  // namespace spike_hook_guard

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_
