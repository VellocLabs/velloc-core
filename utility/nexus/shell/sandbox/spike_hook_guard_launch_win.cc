// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: starts a command with the guard DLL loaded, or runs
// one file operation and prints its Win32 or NT result.
//
//   launch [--nohook] [--verbose] [--wow64 deny] --dll <path>
//          --roots <a;b> [--log <path>] -- <command line>
//   launch --op <name> <args...>
//
// Launch mode prints "[guard-launch] exit=<code> elapsed_ms=<ms>" to stderr.

#include <windows.h>

#include <winternl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_inject_win.h"

namespace {

using NtCreateFileFn = NTSTATUS(NTAPI*)(PHANDLE,
                                        ACCESS_MASK,
                                        POBJECT_ATTRIBUTES,
                                        PIO_STATUS_BLOCK,
                                        PLARGE_INTEGER,
                                        ULONG,
                                        ULONG,
                                        ULONG,
                                        ULONG,
                                        PVOID,
                                        ULONG);

constexpr ULONG kFileCreate = 2;
constexpr ULONG kFileOverwriteIf = 5;
constexpr ULONG kOptSynchronousIoNonAlert = 0x20;
constexpr ULONG kOptNonDirectoryFile = 0x40;

void Report(const wchar_t* op, unsigned long code) {
  wprintf(L"op=%ls result=%lu\n", op, code);
}

DWORD WriteFileAt(const wchar_t* path) {
  HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return ::GetLastError();
  }
  DWORD written = 0;
  const char kText[] = "guard\n";
  const DWORD error =
      ::WriteFile(file, kText, sizeof(kText) - 1, &written, nullptr)
          ? 0
          : ::GetLastError();
  ::CloseHandle(file);
  return error;
}

// NtCreateFile relative to an open directory handle.
unsigned long RootRelativeCreate(const wchar_t* directory,
                                 const wchar_t* name) {
  HANDLE root = ::CreateFileW(
      directory, FILE_LIST_DIRECTORY | FILE_TRAVERSE | SYNCHRONIZE,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (root == INVALID_HANDLE_VALUE) {
    return ::GetLastError();
  }
  auto create = reinterpret_cast<NtCreateFileFn>(
      ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtCreateFile"));
  UNICODE_STRING string;
  string.Buffer = const_cast<wchar_t*>(name);
  string.Length = string.MaximumLength =
      static_cast<USHORT>(wcslen(name) * sizeof(wchar_t));
  OBJECT_ATTRIBUTES object;
  InitializeObjectAttributes(&object, &string, OBJ_CASE_INSENSITIVE, root,
                             nullptr);
  IO_STATUS_BLOCK io = {};
  HANDLE file = nullptr;
  const NTSTATUS status = create(
      &file, FILE_GENERIC_WRITE, &object, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
      0, kFileCreate, kOptSynchronousIoNonAlert | kOptNonDirectoryFile,
      nullptr, 0);
  if (status >= 0) {
    ::CloseHandle(file);
  }
  ::CloseHandle(root);
  return static_cast<unsigned long>(status);
}

// Builds a private system-call stub from a clean, freshly mapped copy of
// ntdll and creates |path| through it, bypassing any user-mode hook.
unsigned long DirectSyscallCreate(const wchar_t* path) {
  HANDLE image = ::CreateFileW(L"C:\\Windows\\System32\\ntdll.dll",
                               GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, 0, nullptr);
  if (image == INVALID_HANDLE_VALUE) {
    return 0xFFFF0001;
  }
  HANDLE section = ::CreateFileMappingW(image, nullptr,
                                        PAGE_READONLY | SEC_IMAGE, 0, 0,
                                        nullptr);
  ::CloseHandle(image);
  if (!section) {
    return 0xFFFF0002;
  }
  BYTE* base =
      static_cast<BYTE*>(::MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0));
  ::CloseHandle(section);
  if (!base) {
    return 0xFFFF0003;
  }
  auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
  auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY& dir =
      nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  auto* exports =
      reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
  auto* names = reinterpret_cast<DWORD*>(base + exports->AddressOfNames);
  auto* ordinals =
      reinterpret_cast<WORD*>(base + exports->AddressOfNameOrdinals);
  auto* functions = reinterpret_cast<DWORD*>(base + exports->AddressOfFunctions);
  DWORD service = 0xFFFFFFFF;
  for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
    if (strcmp(reinterpret_cast<char*>(base + names[i]), "NtCreateFile") ==
        0) {
      BYTE* stub = base + functions[ordinals[i]];
      if (stub[3] == 0xB8) {
        memcpy(&service, stub + 4, sizeof(service));
      }
      break;
    }
  }
  ::UnmapViewOfFile(base);
  if (service == 0xFFFFFFFF) {
    return 0xFFFF0004;
  }
  BYTE* code = static_cast<BYTE*>(::VirtualAlloc(
      nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  const BYTE kHead[] = {0x4C, 0x8B, 0xD1, 0xB8};
  const BYTE kTail[] = {0x0F, 0x05, 0xC3};
  memcpy(code, kHead, sizeof(kHead));
  memcpy(code + 4, &service, sizeof(service));
  memcpy(code + 8, kTail, sizeof(kTail));
  DWORD old = 0;
  ::VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old);
  auto create = reinterpret_cast<NtCreateFileFn>(code);

  wchar_t nt_path[MAX_PATH + 8];
  swprintf_s(nt_path, L"\\??\\%ls", path);
  UNICODE_STRING string;
  string.Buffer = nt_path;
  string.Length = string.MaximumLength =
      static_cast<USHORT>(wcslen(nt_path) * sizeof(wchar_t));
  OBJECT_ATTRIBUTES object;
  InitializeObjectAttributes(&object, &string, OBJ_CASE_INSENSITIVE, nullptr,
                             nullptr);
  IO_STATUS_BLOCK io = {};
  HANDLE file = nullptr;
  const NTSTATUS status = create(
      &file, FILE_GENERIC_WRITE, &object, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
      0, kFileOverwriteIf, kOptSynchronousIoNonAlert | kOptNonDirectoryFile,
      nullptr, 0);
  if (status >= 0) {
    ::CloseHandle(file);
  }
  return static_cast<unsigned long>(status);
}

int RunOp(int argc, wchar_t** argv) {
  if (argc < 3) {
    return 2;
  }
  const wchar_t* op = argv[2];
  const wchar_t* a = argc > 3 ? argv[3] : L"";
  const wchar_t* b = argc > 4 ? argv[4] : L"";
  unsigned long code = 0;
  if (!wcscmp(op, L"write")) {
    code = WriteFileAt(a);
  } else if (!wcscmp(op, L"read")) {
    HANDLE file =
        ::CreateFileW(a, GENERIC_READ, FILE_SHARE_READ, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    code = file == INVALID_HANDLE_VALUE ? ::GetLastError() : 0;
    if (file != INVALID_HANDLE_VALUE) {
      ::CloseHandle(file);
    }
  } else if (!wcscmp(op, L"mkdir")) {
    code = ::CreateDirectoryW(a, nullptr) ? 0 : ::GetLastError();
  } else if (!wcscmp(op, L"delete")) {
    code = ::DeleteFileW(a) ? 0 : ::GetLastError();
  } else if (!wcscmp(op, L"rmdir")) {
    code = ::RemoveDirectoryW(a) ? 0 : ::GetLastError();
  } else if (!wcscmp(op, L"rename")) {
    code = ::MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0
                                                           : ::GetLastError();
  } else if (!wcscmp(op, L"copy")) {
    code = ::CopyFileW(a, b, FALSE) ? 0 : ::GetLastError();
  } else if (!wcscmp(op, L"hardlink")) {
    code = ::CreateHardLinkW(a, b, nullptr) ? 0 : ::GetLastError();
  } else if (!wcscmp(op, L"symlink")) {
    code = ::CreateSymbolicLinkW(
               a, b, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)
               ? 0
               : ::GetLastError();
  } else if (!wcscmp(op, L"setattr")) {
    code = ::SetFileAttributesW(a, FILE_ATTRIBUTE_ARCHIVE) ? 0
                                                           : ::GetLastError();
  } else if (!wcscmp(op, L"rootrel")) {
    code = RootRelativeCreate(a, b);
  } else if (!wcscmp(op, L"rawsyscall")) {
    code = DirectSyscallCreate(a);
  } else if (!wcscmp(op, L"spawn")) {
    // Runs |a| (a command line) as a child and reports its exit code.
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION info = {};
    wchar_t command[4096];
    wcscpy_s(command, a);
    if (!::CreateProcessW(nullptr, command, nullptr, nullptr, TRUE, 0,
                          nullptr, nullptr, &startup, &info)) {
      code = 0x80000000UL | ::GetLastError();
    } else {
      ::WaitForSingleObject(info.hProcess, INFINITE);
      DWORD exit_code = 0;
      ::GetExitCodeProcess(info.hProcess, &exit_code);
      code = exit_code;
      ::CloseHandle(info.hThread);
      ::CloseHandle(info.hProcess);
    }
  } else if (!wcscmp(op, L"guarded")) {
    // Prints whether the guard DLL is loaded here.
    code = ::GetModuleHandleW(L"spike_hook_guard.dll") ? 1 : 0;
  } else {
    return 2;
  }
  Report(op, code);
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc >= 2 && !wcscmp(argv[1], L"--op")) {
    return RunOp(argc, argv);
  }
  const wchar_t* dll = nullptr;
  const wchar_t* roots = L"";
  const wchar_t* log = nullptr;
  bool hook = true;
  for (int i = 1; i < argc; ++i) {
    if (!wcscmp(argv[i], L"--")) {
      break;
    } else if (!wcscmp(argv[i], L"--nohook")) {
      hook = false;
    } else if (!wcscmp(argv[i], L"--verbose")) {
      ::SetEnvironmentVariableW(L"VELLOC_GUARD_VERBOSE", L"1");
    } else if (!wcscmp(argv[i], L"--wow64") && i + 1 < argc) {
      ::SetEnvironmentVariableW(L"VELLOC_GUARD_WOW64", argv[++i]);
    } else if (!wcscmp(argv[i], L"--dll") && i + 1 < argc) {
      dll = argv[++i];
    } else if (!wcscmp(argv[i], L"--roots") && i + 1 < argc) {
      roots = argv[++i];
    } else if (!wcscmp(argv[i], L"--log") && i + 1 < argc) {
      log = argv[++i];
    }
  }
  const wchar_t* command_line = ::GetCommandLineW();
  const wchar_t* separator = wcsstr(command_line, L" -- ");
  if (!separator || (hook && !dll)) {
    fwprintf(stderr, L"usage: see the file header\n");
    return 2;
  }
  ::SetEnvironmentVariableW(L"VELLOC_GUARD_ROOTS", roots);
  if (log) {
    ::SetEnvironmentVariableW(L"VELLOC_GUARD_LOG", log);
  }
  wchar_t* command = _wcsdup(separator + 4);

  LARGE_INTEGER frequency, start, end;
  ::QueryPerformanceFrequency(&frequency);
  ::QueryPerformanceCounter(&start);
  STARTUPINFOW startup = {sizeof(startup)};
  PROCESS_INFORMATION info = {};
  if (!::CreateProcessW(nullptr, command, nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED, nullptr, nullptr, &startup, &info)) {
    fwprintf(stderr, L"[guard-launch] CreateProcess failed: %lu\n",
             ::GetLastError());
    return 3;
  }
  if (hook) {
    if (spike_hook_guard::IsWow64Process32(info.hProcess)) {
      fwprintf(stderr, L"[guard-launch] 32-bit child: not guarded\n");
    } else if (!spike_hook_guard::InjectGuard(info.hProcess, info.hThread,
                                              dll)) {
      fwprintf(stderr, L"[guard-launch] inject failed: %lu\n",
               ::GetLastError());
      ::TerminateProcess(info.hProcess, 1);
      return 3;
    }
  }
  ::ResumeThread(info.hThread);
  ::WaitForSingleObject(info.hProcess, INFINITE);
  ::QueryPerformanceCounter(&end);
  DWORD exit_code = 0;
  ::GetExitCodeProcess(info.hProcess, &exit_code);
  fwprintf(stderr, L"[guard-launch] exit=%lu elapsed_ms=%.0f\n", exit_code,
           (end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart);
  return static_cast<int>(exit_code);
}
