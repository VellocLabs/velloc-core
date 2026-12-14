// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: loads the guard DLL into a process that was created
// suspended, before its entry point runs. Shared by the guard DLL (children)
// and the launcher (the first process).

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_

#include <windows.h>


namespace spike_hook_guard {

using NtQueueApcThreadFn = LONG(NTAPI*)(HANDLE, PVOID, PVOID, PVOID, PVOID);
using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE,
                                                 ULONG,
                                                 PVOID,
                                                 ULONG,
                                                 PULONG);

// True when |process| runs under WOW64 (a 32-bit image on x64).
inline bool IsWow64Process32(HANDLE process) {
  const NtQueryInformationProcessFn query =
      reinterpret_cast<NtQueryInformationProcessFn>(::GetProcAddress(
          ::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
  ULONG_PTR peb32 = 0;
  constexpr ULONG kProcessWow64Information = 26;
  if (query(process, kProcessWow64Information, &peb32, sizeof(peb32),
            nullptr) < 0) {
    return false;
  }
  return peb32 != 0;
}

// Queues LoadLibraryW(|dll|) as an APC on the initial thread of a suspended
// process. The loader delivers it after kernel32 is initialised and before
// the image entry point. Only valid for a same-bitness (x64) process.
inline bool InjectGuard(HANDLE process, HANDLE thread, const wchar_t* dll) {
  SIZE_T chars = 0;
  while (dll[chars]) {
    ++chars;
  }
  const SIZE_T bytes = (chars + 1) * sizeof(wchar_t);
  void* remote = ::VirtualAllocEx(process, nullptr, bytes,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (!remote) {
    return false;
  }
  if (!::WriteProcessMemory(process, remote, dll, bytes, nullptr)) {
    return false;
  }
  HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  auto queue = reinterpret_cast<NtQueueApcThreadFn>(
      ::GetProcAddress(ntdll, "NtQueueApcThread"));
  void* load = reinterpret_cast<void*>(
      ::GetProcAddress(::GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
  return queue && load && queue(thread, load, remote, nullptr, nullptr) >= 0;
}

}  // namespace spike_hook_guard

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_SPIKE_HOOK_GUARD_INJECT_WIN_H_
