// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Test helper for the write guard's unit tests: runs one file operation
// and prints its Win32 or NT result as "op=<name> result=<code>".
//
//   write_guard_test_ops --op <name> <args...>

#include <windows.h>

#include <winternl.h>

#include <cstdio>
#include <cstdlib>

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_text_win.h"

namespace {

using write_guard::Equal;
using write_guard::Length;
using write_guard::Text;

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
constexpr ULONG kOptSynchronousIoNonAlert = 0x20;
constexpr ULONG kOptNonDirectoryFile = 0x40;
constexpr ULONG kOptDirectoryFile = 0x1;

void Report(const wchar_t* op, unsigned long code) {
  Text()
      .Add(L"op=")
      .Add(op)
      .Add(L" result=")
      .Dec(code)
      .Add(L"\n")
      .WriteTo(::GetStdHandle(STD_OUTPUT_HANDLE));
}

unsigned long OpenFile(const wchar_t* path,
                       DWORD access,
                       DWORD disposition) {
  HANDLE file = ::CreateFileW(path, access, FILE_SHARE_READ, nullptr,
                              disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return ::GetLastError();
  }
  ::CloseHandle(file);
  return 0;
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

// NtCreateFile relative to an open directory handle: a file for writing,
// or with |folder| a folder asking to write its attributes.
unsigned long RootRelativeCreate(const wchar_t* directory,
                                 const wchar_t* name,
                                 bool folder = false) {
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
  const NTSTATUS status =
      folder ? create(&file,
                      FILE_LIST_DIRECTORY | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE,
                      &object, &io, nullptr, FILE_ATTRIBUTE_NORMAL, 0,
                      kFileCreate, kOptSynchronousIoNonAlert | kOptDirectoryFile,
                      nullptr, 0)
             : create(&file, FILE_GENERIC_WRITE, &object, &io, nullptr,
                      FILE_ATTRIBUTE_NORMAL, 0, kFileCreate,
                      kOptSynchronousIoNonAlert | kOptNonDirectoryFile,
                      nullptr, 0);
  if (status >= 0) {
    ::CloseHandle(file);
  }
  ::CloseHandle(root);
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
  } else if (Equal(op, L"openif")) {
    code = OpenFile(a, GENERIC_READ, OPEN_ALWAYS);
  } else if (Equal(op, L"openif-write")) {
    code = OpenFile(a, GENERIC_WRITE, OPEN_ALWAYS);
  } else if (Equal(op, L"openif-max")) {
    code = OpenFile(a, MAXIMUM_ALLOWED, OPEN_ALWAYS);
  } else if (Equal(op, L"overwrite")) {
    code = OpenFile(a, GENERIC_WRITE, CREATE_ALWAYS);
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
  } else if (Equal(op, L"setattr")) {
    code = ::SetFileAttributesW(a, FILE_ATTRIBUTE_ARCHIVE) ? 0
                                                           : ::GetLastError();
  } else if (Equal(op, L"write-many")) {
    // N guarded write-opens of distinct files in the one process; the
    // per-open time is the interception, free of the launch.
    const int n = b[0] ? ::_wtoi(b) : 1000;
    wchar_t path[MAX_PATH];
    ::swprintf(path, MAX_PATH, L"%s\\m", a);
    wchar_t* const end = path + ::lstrlenW(path);
    const unsigned long long start = ::GetTickCount64();
    for (int i = 0; i < n; ++i) {
      ::swprintf(end, MAX_PATH - (end - path), L"%d.tmp", i);
      HANDLE h = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h != INVALID_HANDLE_VALUE) {
        ::CloseHandle(h);
      }
    }
    const unsigned long long total_ms = ::GetTickCount64() - start;
    Report(op, 0);
    printf("%.1f us/open (%d)\n",
           total_ms * 1000.0 / static_cast<double>(n), n);
    return 0;
  } else if (Equal(op, L"rootrel")) {
    code = RootRelativeCreate(a, b);
  } else if (Equal(op, L"rootrel-folder-wa")) {
    code = RootRelativeCreate(a, b, /*folder=*/true);
  } else {
    return 2;
  }
  Report(op, code);
  return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2 || !Equal(argv[1], L"--op")) {
    return 2;
  }
  return RunOp(argc, argv);
}
