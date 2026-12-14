// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: starts a command with the guard DLL loaded, or runs
// one file operation and prints its Win32 or NT result.
//
//   launch [--nohook] [--verbose] --dll <spike_hook_guard64.dll>
//          --roots <a;b> [--log <path>] -- <command line>
//   launch --op <name> <args...>
//
// Launch mode prints "[guard-launch] exit=<code> elapsed_ms=<ms>" to stderr.

#include <windows.h>

#include <winternl.h>

#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_inject_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_text_win.h"

namespace {

using spike_hook_guard::CopyBytes;
using spike_hook_guard::Equal;
using spike_hook_guard::Length;
using spike_hook_guard::Text;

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
  Text()
      .Add(L"op=")
      .Add(op)
      .Add(L" result=")
      .Dec(code)
      .Add(L"\n")
      .WriteTo(::GetStdHandle(STD_OUTPUT_HANDLE));
}

void Error(const wchar_t* message, unsigned long code) {
  Text()
      .Add(L"[guard-launch] ")
      .Add(message)
      .Dec(code)
      .Add(L"\n")
      .WriteTo(::GetStdHandle(STD_ERROR_HANDLE));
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
      static_cast<USHORT>(Length(name) * sizeof(wchar_t));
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
    if (spike_hook_guard::EqualAscii(reinterpret_cast<char*>(base + names[i]),
                                     "NtCreateFile")) {
      BYTE* stub = base + functions[ordinals[i]];
      if (stub[3] == 0xB8) {
        CopyBytes(&service, stub + 4, sizeof(service));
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
  CopyBytes(code, kHead, sizeof(kHead));
  CopyBytes(code + 4, &service, sizeof(service));
  CopyBytes(code + 8, kTail, sizeof(kTail));
  DWORD old = 0;
  ::VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old);
  auto create = reinterpret_cast<NtCreateFileFn>(code);

  Text nt_path;
  nt_path.Add(L"\\??\\").Add(path);
  UNICODE_STRING string;
  string.Buffer = const_cast<wchar_t*>(nt_path.get());
  string.Length = string.MaximumLength =
      static_cast<USHORT>(nt_path.length() * sizeof(wchar_t));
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
  if (Equal(op, L"write")) {
    code = WriteFileAt(a);
  } else if (Equal(op, L"read")) {
    HANDLE file =
        ::CreateFileW(a, GENERIC_READ, FILE_SHARE_READ, nullptr,
                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    code = file == INVALID_HANDLE_VALUE ? ::GetLastError() : 0;
    if (file != INVALID_HANDLE_VALUE) {
      ::CloseHandle(file);
    }
  } else if (Equal(op, L"mkdir")) {
    code = ::CreateDirectoryW(a, nullptr) ? 0 : ::GetLastError();
  } else if (Equal(op, L"delete")) {
    code = ::DeleteFileW(a) ? 0 : ::GetLastError();
  } else if (Equal(op, L"rmdir")) {
    code = ::RemoveDirectoryW(a) ? 0 : ::GetLastError();
  } else if (Equal(op, L"rename")) {
    code = ::MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 0
                                                           : ::GetLastError();
  } else if (Equal(op, L"copy")) {
    code = ::CopyFileW(a, b, FALSE) ? 0 : ::GetLastError();
  } else if (Equal(op, L"hardlink")) {
    code = ::CreateHardLinkW(a, b, nullptr) ? 0 : ::GetLastError();
  } else if (Equal(op, L"symlink")) {
    code = ::CreateSymbolicLinkW(
               a, b, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)
               ? 0
               : ::GetLastError();
  } else if (Equal(op, L"setattr")) {
    code = ::SetFileAttributesW(a, FILE_ATTRIBUTE_ARCHIVE) ? 0
                                                           : ::GetLastError();
  } else if (Equal(op, L"rootrel")) {
    code = RootRelativeCreate(a, b);
  } else if (Equal(op, L"rawsyscall")) {
    code = DirectSyscallCreate(a);
  } else if (Equal(op, L"spawn")) {
    // Runs |a| (a command line) as a child and reports its exit code.
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION info = {};
    wchar_t command[4096] = {};
    spike_hook_guard::CopyChars(command, a, Length(a) < 4095 ? Length(a) : 4095);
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
  } else if (Equal(op, L"guarded")) {
    // Prints whether the guard DLL is loaded here.
    code = ::GetModuleHandleW(L"spike_hook_guard64.dll") ? 1 : 0;
  } else {
    return 2;
  }
  Report(op, code);
  return 0;
}

BOOL CreateHelper(const wchar_t* application,
                  wchar_t* command_line,
                  PROCESS_INFORMATION* info) {
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  return ::CreateProcessW(application, command_line, nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, info);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc >= 2 && Equal(argv[1], L"--op")) {
    return RunOp(argc, argv);
  }
  const wchar_t* dll = nullptr;
  const wchar_t* roots = L"";
  const wchar_t* log = nullptr;
  bool hook = true;
  bool verbose = false;
  for (int i = 1; i < argc; ++i) {
    if (Equal(argv[i], L"--")) {
      break;
    } else if (Equal(argv[i], L"--nohook")) {
      hook = false;
    } else if (Equal(argv[i], L"--verbose")) {
      verbose = true;
    } else if (Equal(argv[i], L"--dll") && i + 1 < argc) {
      dll = argv[++i];
    } else if (Equal(argv[i], L"--roots") && i + 1 < argc) {
      roots = argv[++i];
    } else if (Equal(argv[i], L"--log") && i + 1 < argc) {
      log = argv[++i];
    }
  }
  const wchar_t* command_line = ::GetCommandLineW();
  const wchar_t* separator = spike_hook_guard::Find(command_line, L" -- ");
  if (!separator || (hook && !dll)) {
    Error(L"usage: see the file header ", 2);
    return 2;
  }
  Text config;
  config.Add(L"roots=").Add(roots).Add(L"\n");
  if (log) {
    config.Add(L"log=").Add(log).Add(L"\n");
  }
  if (verbose) {
    config.Add(L"verbose=1\n");
  }
  const size_t command_chars = Length(separator + 4);
  wchar_t* command = static_cast<wchar_t*>(::HeapAlloc(
      ::GetProcessHeap(), HEAP_ZERO_MEMORY,
      (command_chars + 1) * sizeof(wchar_t)));
  spike_hook_guard::CopyChars(command, separator + 4, command_chars);

  LARGE_INTEGER frequency, start, end;
  ::QueryPerformanceFrequency(&frequency);
  ::QueryPerformanceCounter(&start);
  STARTUPINFOW startup = {sizeof(startup)};
  PROCESS_INFORMATION info = {};
  if (!::CreateProcessW(nullptr, command, nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED, nullptr, nullptr, &startup, &info)) {
    Error(L"CreateProcess failed: ", ::GetLastError());
    return 3;
  }
  if (hook) {
    if (!spike_hook_guard::GuardChild(info.hProcess, dll, config.get(),
                                      &CreateHelper)) {
      Error(L"inject failed: ", ::GetLastError());
      ::TerminateProcess(info.hProcess, 1);
      return 3;
    }
  }
  ::ResumeThread(info.hThread);
  ::WaitForSingleObject(info.hProcess, INFINITE);
  ::QueryPerformanceCounter(&end);
  DWORD exit_code = 0;
  ::GetExitCodeProcess(info.hProcess, &exit_code);
  Text()
      .Add(L"[guard-launch] exit=")
      .Dec(exit_code)
      .Add(L" elapsed_ms=")
      .Dec(static_cast<unsigned long long>((end.QuadPart - start.QuadPart) *
                                           1000 / frequency.QuadPart))
      .Add(L"\n")
      .WriteTo(::GetStdHandle(STD_ERROR_HANDLE));
  return static_cast<int>(exit_code);
}
