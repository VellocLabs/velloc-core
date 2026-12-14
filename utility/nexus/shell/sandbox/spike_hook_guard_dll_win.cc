// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: a hook DLL that refuses file writes outside an
// allow-list of roots in the process it is loaded into, and loads itself into
// every child that process creates. It guards against accidents, not against
// a program that means to escape.
//
// Configuration, read from the environment at load:
//   VELLOC_GUARD_ROOTS    allowed roots, separated by ';'
//   VELLOC_GUARD_LOG      file each decision line is appended to
//   VELLOC_GUARD_VERBOSE  "1": also log allowed writes and unresolved names
//   VELLOC_GUARD_WOW64    "deny": refuse to start 32-bit children
//
// A write is an open asking for a write, delete or security right, any
// create disposition other than FILE_OPEN, or delete-on-close; plus the
// destination of a rename or hard link and a delete by disposition. The
// target is resolved by opening it (or its parent) for FILE_READ_ATTRIBUTES
// with the caller's own root handle and name, then reading the handle's final
// NT path; so short names, \\?\ prefixes, junctions, symbolic links, subst
// drives and root-relative names all resolve as the real open would.

#include <windows.h>

#include <winternl.h>

#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_inject_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/spike_hook_guard_text_win.h"

namespace {

using spike_hook_guard::CopyBytes;
using spike_hook_guard::CopyChars;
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
using NtOpenFileFn = NTSTATUS(NTAPI*)(PHANDLE,
                                      ACCESS_MASK,
                                      POBJECT_ATTRIBUTES,
                                      PIO_STATUS_BLOCK,
                                      ULONG,
                                      ULONG);
using NtSetInformationFileFn =
    NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
using NtDeleteFileFn = NTSTATUS(NTAPI*)(POBJECT_ATTRIBUTES);
using NtCreateUserProcessFn = NTSTATUS(NTAPI*)(PHANDLE,
                                               PHANDLE,
                                               ACCESS_MASK,
                                               ACCESS_MASK,
                                               PVOID,
                                               PVOID,
                                               ULONG,
                                               ULONG,
                                               PVOID,
                                               PVOID,
                                               PVOID);
using NtQueryVolumeInformationFileFn =
    NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
using NtCloseFn = NTSTATUS(NTAPI*)(HANDLE);

constexpr NTSTATUS kStatusAccessDenied = static_cast<NTSTATUS>(0xC0000022L);
constexpr NTSTATUS kStatusNoSuchFile = static_cast<NTSTATUS>(0xC000000FL);
constexpr NTSTATUS kStatusNameNotFound = static_cast<NTSTATUS>(0xC0000034L);

constexpr ULONG kFileOpen = 1;
constexpr ULONG kOptSynchronousIoNonAlert = 0x00000020;
constexpr ULONG kOptDeleteOnClose = 0x00001000;
constexpr ULONG kOptBackupIntent = 0x00004000;
constexpr ULONG kOptOpenReparsePoint = 0x00200000;

constexpr ULONG kFileRenameInformation = 10;
constexpr ULONG kFileLinkInformation = 11;
constexpr ULONG kFileDispositionInformation = 13;
constexpr ULONG kFileDispositionInformationEx = 64;
constexpr ULONG kFileRenameInformationEx = 65;
constexpr ULONG kFileLinkInformationEx = 72;
constexpr ULONG kFileFsDeviceInformation = 4;
constexpr ULONG kThreadCreateSuspended = 1;

constexpr ACCESS_MASK kWriteAccess =
    FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
    FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE | WRITE_DAC |
    WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED |
    ACCESS_SYSTEM_SECURITY;

// FILE_RENAME_INFORMATION and FILE_LINK_INFORMATION share this layout.
struct NameInformation {
  union {
    BOOLEAN replace_if_exists;
    ULONG flags;
  };
  HANDLE root_directory;
  ULONG file_name_length;
  WCHAR file_name[1];
};

struct DeviceInformation {
  ULONG device_type;
  ULONG characteristics;
};

constexpr size_t kMaxRoots = 16;
constexpr DWORD kPathChars = 32768;

NtCreateFileFn g_create_file;
NtOpenFileFn g_open_file;
NtSetInformationFileFn g_set_information_file;
NtDeleteFileFn g_delete_file;
NtCreateUserProcessFn g_create_user_process;
NtQueryVolumeInformationFileFn g_query_volume;
NtCloseFn g_close;

wchar_t g_roots[kMaxRoots][1024];
size_t g_root_lengths[kMaxRoots];
size_t g_root_count;
wchar_t g_log_path[1024];
wchar_t g_dll_path[1024];
wchar_t g_exe_name[MAX_PATH];
bool g_verbose;
bool g_wow64_deny;

thread_local int t_depth;

// Bypasses the hooks for the guard's own file work on this thread.
class Reentry {
 public:
  Reentry() { ++t_depth; }
  ~Reentry() { --t_depth; }
};

// Appends "<pid> <exe> <line>" to the log file.
void Log(const Text& line) {
  if (!g_log_path[0]) {
    return;
  }
  Reentry reentry;
  const DWORD last_error = ::GetLastError();
  Text full;
  full.Dec(::GetCurrentProcessId()).Add(L" ").Add(g_exe_name).Add(L" ");
  full.AddN(line.get(), line.length()).Add(L"\n");
  HANDLE file = ::CreateFileW(
      g_log_path, FILE_APPEND_DATA,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    full.WriteTo(file);
    ::CloseHandle(file);
  }
  ::SetLastError(last_error);
}

void Log(const wchar_t* text) {
  Log(Text().Add(text));
}

bool StartsWithI(const wchar_t* text, size_t length, const wchar_t* prefix) {
  const size_t prefix_length = spike_hook_guard::Length(prefix);
  return length >= prefix_length &&
         ::CompareStringOrdinal(text, static_cast<int>(prefix_length), prefix,
                                static_cast<int>(prefix_length),
                                TRUE) == CSTR_EQUAL;
}

// Names that never reach a file system: opening them to resolve would
// connect a pipe instance or touch a device.
bool IsNonFileName(const wchar_t* name, size_t length) {
  static const wchar_t* const kPrefixes[] = {
      L"\\??\\pipe\\",          L"\\Device\\NamedPipe",
      L"\\??\\MAILSLOT\\",      L"\\Device\\Mailslot",
      L"\\Device\\ConDrv",      L"\\??\\CON",
      L"\\??\\NUL",             L"\\Device\\Null",
      L"\\??\\GLOBALROOT\\Device\\NamedPipe",
      L"\\??\\GLOBALROOT\\Device\\ConDrv",
      L"\\Device\\DeviceApi",   L"\\Device\\KsecDD",
      L"\\Device\\CNG",         L"\\Device\\Afd",
      L"\\Device\\Nsi",
  };
  for (const wchar_t* prefix : kPrefixes) {
    if (StartsWithI(name, length, prefix)) {
      return true;
    }
  }
  return false;
}

bool IsFileSystemDevice(ULONG type) {
  switch (type) {
    case 0x02:  // CD_ROM
    case 0x03:  // CD_ROM_FILE_SYSTEM
    case 0x06:  // DFS
    case 0x07:  // DISK
    case 0x08:  // DISK_FILE_SYSTEM
    case 0x12:  // NETWORK
    case 0x14:  // NETWORK_FILE_SYSTEM
    case 0x24:  // VIRTUAL_DISK
    case 0x35:  // DFS_FILE_SYSTEM
    case 0x36:  // DFS_VOLUME
      return true;
    default:
      return false;
  }
}

bool QueryDeviceType(HANDLE handle, ULONG* type) {
  IO_STATUS_BLOCK io = {};
  DeviceInformation info = {};
  if (g_query_volume(handle, &io, &info, sizeof(info),
                     kFileFsDeviceInformation) < 0) {
    return false;
  }
  *type = info.device_type;
  return true;
}

DWORD FinalPath(HANDLE handle, wchar_t* out, DWORD capacity) {
  DWORD length = ::GetFinalPathNameByHandleW(
      handle, out, capacity, FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
  if (length == 0 || length >= capacity) {
    length = ::GetFinalPathNameByHandleW(handle, out, capacity,
                                         FILE_NAME_OPENED | VOLUME_NAME_NT);
  }
  return length < capacity ? length : 0;
}

bool InsideRoots(const wchar_t* path, size_t length) {
  for (size_t i = 0; i < g_root_count; ++i) {
    const size_t root_length = g_root_lengths[i];
    if (length < root_length) {
      continue;
    }
    if (::CompareStringOrdinal(path, static_cast<int>(root_length),
                               g_roots[i], static_cast<int>(root_length),
                               TRUE) != CSTR_EQUAL) {
      continue;
    }
    if (length == root_length || path[root_length] == L'\\') {
      return true;
    }
  }
  return false;
}

NTSTATUS ProbeOpen(HANDLE root,
                   const wchar_t* name,
                   size_t chars,
                   ULONG attributes,
                   ULONG extra_options,
                   HANDLE* out) {
  UNICODE_STRING string;
  string.Buffer = const_cast<wchar_t*>(name);
  string.Length = string.MaximumLength =
      static_cast<USHORT>(chars * sizeof(wchar_t));
  OBJECT_ATTRIBUTES object;
  InitializeObjectAttributes(&object, &string, attributes & ~OBJ_INHERIT,
                             root, nullptr);
  IO_STATUS_BLOCK io = {};
  return g_create_file(
      out, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &object, &io, nullptr, 0,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, kFileOpen,
      kOptSynchronousIoNonAlert | kOptBackupIntent | extra_options, nullptr,
      0);
}

enum class Target {
  kNotFile,     // A pipe, console or other device: not guarded.
  kResolved,    // |path| holds the final NT path the write would reach.
  kUnresolved,  // Neither the name nor its parent opens: the write fails too.
  kDangling,    // The leaf is a link whose target does not exist.
};

Target Resolve(HANDLE root,
               const wchar_t* name,
               size_t chars,
               ULONG attributes,
               ULONG caller_options,
               bool name_only,
               wchar_t* path,
               DWORD* path_length) {
  ULONG type = 0;
  if (root) {
    if (!QueryDeviceType(root, &type) || !IsFileSystemDevice(type)) {
      return Target::kNotFile;
    }
  } else if (IsNonFileName(name, chars)) {
    return Target::kNotFile;
  }
  const ULONG reparse = name_only ? kOptOpenReparsePoint
                                  : (caller_options & kOptOpenReparsePoint);
  HANDLE handle = nullptr;
  NTSTATUS status =
      ProbeOpen(root, name, chars, attributes, reparse, &handle);
  if (status >= 0) {
    Target result = Target::kResolved;
    if (QueryDeviceType(handle, &type) && !IsFileSystemDevice(type)) {
      result = Target::kNotFile;
    } else {
      *path_length = FinalPath(handle, path, kPathChars);
      if (*path_length == 0) {
        result = Target::kUnresolved;
      }
    }
    g_close(handle);
    return result;
  }
  if (status != kStatusNameNotFound && status != kStatusNoSuchFile) {
    return Target::kUnresolved;
  }
  if (!reparse && ProbeOpen(root, name, chars, attributes,
                            kOptOpenReparsePoint, &handle) >= 0) {
    g_close(handle);
    return Target::kDangling;
  }
  size_t slash = chars;
  while (slash > 0 && name[slash - 1] != L'\\') {
    --slash;
  }
  const wchar_t* leaf = name + slash;
  const size_t leaf_chars = chars - slash;
  if (slash > 0) {
    // Keep the separator of a drive root ("\??\D:\"): without it the parent
    // names the volume device.
    size_t parent_chars = slash - 1;
    if (parent_chars > 0 && name[parent_chars - 1] == L':') {
      ++parent_chars;
    }
    status = ProbeOpen(root, name, parent_chars, attributes, 0, &handle);
    if (status < 0) {
      return Target::kUnresolved;
    }
  } else if (root) {
    handle = nullptr;
  } else {
    return Target::kUnresolved;
  }
  DWORD length = FinalPath(handle ? handle : root, path, kPathChars);
  if (handle) {
    g_close(handle);
  }
  if (length == 0 || length + 1 + leaf_chars >= kPathChars) {
    return Target::kUnresolved;
  }
  if (path[length - 1] != L'\\') {
    path[length++] = L'\\';
  }
  CopyChars(path + length, leaf, leaf_chars);
  length += static_cast<DWORD>(leaf_chars);
  path[length] = 0;
  *path_length = length;
  return Target::kResolved;
}

enum class Decision { kAllow, kDeny, kDowngrade };

class PathBuffer {
 public:
  PathBuffer()
      : data_(static_cast<wchar_t*>(::HeapAlloc(
            ::GetProcessHeap(), 0, kPathChars * sizeof(wchar_t)))) {}
  ~PathBuffer() {
    if (data_) {
      ::HeapFree(::GetProcessHeap(), 0, data_);
    }
  }
  wchar_t* get() { return data_; }

 private:
  wchar_t* data_;
};

// Decides a write-intent name. |api| and the access/disposition are only
// logged.
Decision CheckName(const wchar_t* api,
                   HANDLE root,
                   const wchar_t* name,
                   size_t chars,
                   ULONG attributes,
                   ULONG options,
                   bool name_only,
                   ACCESS_MASK access,
                   ULONG disposition,
                   bool downgradable) {
  Reentry reentry;
  PathBuffer path;
  if (!path.get()) {
    return Decision::kAllow;
  }
  DWORD length = 0;
  const Target target = Resolve(root, name, chars, attributes, options,
                                name_only, path.get(), &length);
  switch (target) {
    case Target::kNotFile:
      return Decision::kAllow;
    case Target::kUnresolved:
      if (g_verbose) {
        Log(Text()
                .Add(L"UNRESOLVED ")
                .Add(api)
                .Add(L" access=")
                .Hex(access)
                .Add(L" disp=")
                .Dec(disposition)
                .Add(L" name=")
                .AddN(name, chars));
      }
      return Decision::kAllow;
    case Target::kDangling:
      Log(Text()
              .Add(L"DENY ")
              .Add(api)
              .Add(L" dangling-link access=")
              .Hex(access)
              .Add(L" disp=")
              .Dec(disposition)
              .Add(L" name=")
              .AddN(name, chars));
      return Decision::kDeny;
    case Target::kResolved:
      break;
  }
  if (InsideRoots(path.get(), length)) {
    if (g_verbose) {
      Log(Text()
              .Add(L"ALLOW ")
              .Add(api)
              .Add(L" access=")
              .Hex(access)
              .Add(L" disp=")
              .Dec(disposition)
              .Add(L" path=")
              .Add(path.get()));
    }
    return Decision::kAllow;
  }
  if (downgradable) {
    Log(Text()
            .Add(L"DOWNGRADE ")
            .Add(api)
            .Add(L" access=")
            .Hex(access)
            .Add(L" path=")
            .Add(path.get()));
    return Decision::kDowngrade;
  }
  Log(Text()
          .Add(L"DENY ")
          .Add(api)
          .Add(L" access=")
          .Hex(access)
          .Add(L" disp=")
          .Dec(disposition)
          .Add(L" options=")
          .Hex(options)
          .Add(L" path=")
          .Add(path.get()));
  return Decision::kDeny;
}

Decision CheckOpen(const wchar_t* api,
                   ACCESS_MASK access,
                   POBJECT_ATTRIBUTES object,
                   ULONG disposition,
                   ULONG options) {
  if (t_depth > 0 || !object || !object->ObjectName) {
    return Decision::kAllow;
  }
  const bool writes = (access & kWriteAccess) != 0 ||
                      disposition != kFileOpen ||
                      (options & kOptDeleteOnClose) != 0;
  if (!writes) {
    return Decision::kAllow;
  }
  // An open for MAXIMUM_ALLOWED with no other write right is usually a
  // reader: outside the roots it is narrowed to read instead of refused.
  const bool downgradable =
      (access & kWriteAccess) == MAXIMUM_ALLOWED &&
      disposition == kFileOpen && (options & kOptDeleteOnClose) == 0;
  const UNICODE_STRING* name = object->ObjectName;
  return CheckName(api, object->RootDirectory, name->Buffer,
                   name->Length / sizeof(wchar_t), object->Attributes, options,
                   /*name_only=*/(options & kOptOpenReparsePoint) != 0,
                   access, disposition, downgradable);
}

// Checks an already open handle: its final path must be inside the roots.
bool HandleInside(const wchar_t* api, HANDLE handle) {
  Reentry reentry;
  ULONG type = 0;
  if (QueryDeviceType(handle, &type) && !IsFileSystemDevice(type)) {
    return true;
  }
  PathBuffer path;
  if (!path.get()) {
    return true;
  }
  const DWORD length = FinalPath(handle, path.get(), kPathChars);
  if (length == 0 || InsideRoots(path.get(), length)) {
    return true;
  }
  Log(Text().Add(L"DENY ").Add(api).Add(L" handle path=").Add(path.get()));
  return false;
}

NTSTATUS NTAPI HookNtCreateFile(PHANDLE handle,
                                ACCESS_MASK access,
                                POBJECT_ATTRIBUTES object,
                                PIO_STATUS_BLOCK io,
                                PLARGE_INTEGER allocation,
                                ULONG file_attributes,
                                ULONG share,
                                ULONG disposition,
                                ULONG options,
                                PVOID ea,
                                ULONG ea_length) {
  switch (CheckOpen(L"NtCreateFile", access, object, disposition, options)) {
    case Decision::kDeny:
      return kStatusAccessDenied;
    case Decision::kDowngrade:
      access = (access & ~MAXIMUM_ALLOWED) | GENERIC_READ;
      break;
    case Decision::kAllow:
      break;
  }
  return g_create_file(handle, access, object, io, allocation,
                       file_attributes, share, disposition, options, ea,
                       ea_length);
}

NTSTATUS NTAPI HookNtOpenFile(PHANDLE handle,
                              ACCESS_MASK access,
                              POBJECT_ATTRIBUTES object,
                              PIO_STATUS_BLOCK io,
                              ULONG share,
                              ULONG options) {
  switch (CheckOpen(L"NtOpenFile", access, object, kFileOpen, options)) {
    case Decision::kDeny:
      return kStatusAccessDenied;
    case Decision::kDowngrade:
      access = (access & ~MAXIMUM_ALLOWED) | GENERIC_READ;
      break;
    case Decision::kAllow:
      break;
  }
  return g_open_file(handle, access, object, io, share, options);
}

NTSTATUS NTAPI HookNtDeleteFile(POBJECT_ATTRIBUTES object) {
  if (CheckOpen(L"NtDeleteFile", DELETE, object, kFileOpen,
                kOptOpenReparsePoint) == Decision::kDeny) {
    return kStatusAccessDenied;
  }
  return g_delete_file(object);
}

NTSTATUS NTAPI HookNtSetInformationFile(HANDLE handle,
                                        PIO_STATUS_BLOCK io,
                                        PVOID information,
                                        ULONG length,
                                        ULONG info_class) {
  if (t_depth > 0) {
    return g_set_information_file(handle, io, information, length,
                                  info_class);
  }
  const bool is_rename = info_class == kFileRenameInformation ||
                         info_class == kFileRenameInformationEx;
  const bool is_link = info_class == kFileLinkInformation ||
                       info_class == kFileLinkInformationEx;
  if ((is_rename || is_link) && information &&
      length >= FIELD_OFFSET(NameInformation, file_name)) {
    const wchar_t* api = is_rename ? L"NtSetInformationFile(rename)"
                                   : L"NtSetInformationFile(link)";
    if (is_rename && !HandleInside(api, handle)) {
      return kStatusAccessDenied;
    }
    const auto* info = static_cast<const NameInformation*>(information);
    const size_t chars = info->file_name_length / sizeof(wchar_t);
    // A bare name with no root renames within the source's directory, which
    // the source check above already covers.
    const bool same_directory =
        !info->root_directory && (chars == 0 || info->file_name[0] != L'\\');
    if (!same_directory &&
        CheckName(api, info->root_directory, info->file_name, chars,
                  OBJ_CASE_INSENSITIVE, 0, /*name_only=*/true, DELETE, 0,
                  false) == Decision::kDeny) {
      return kStatusAccessDenied;
    }
  } else if ((info_class == kFileDispositionInformation ||
              info_class == kFileDispositionInformationEx) &&
             information && length >= 1) {
    const bool deleting = info_class == kFileDispositionInformation
                              ? *static_cast<const BOOLEAN*>(information) != 0
                              : (*static_cast<const ULONG*>(information) & 1);
    if (deleting && !HandleInside(L"NtSetInformationFile(delete)", handle)) {
      return kStatusAccessDenied;
    }
  }
  return g_set_information_file(handle, io, information, length, info_class);
}

NTSTATUS NTAPI HookNtCreateUserProcess(PHANDLE process,
                                       PHANDLE thread,
                                       ACCESS_MASK process_access,
                                       ACCESS_MASK thread_access,
                                       PVOID process_object,
                                       PVOID thread_object,
                                       ULONG process_flags,
                                       ULONG thread_flags,
                                       PVOID parameters,
                                       PVOID create_info,
                                       PVOID attributes) {
  if (t_depth > 0) {
    return g_create_user_process(process, thread, process_access,
                                 thread_access, process_object, thread_object,
                                 process_flags, thread_flags, parameters,
                                 create_info, attributes);
  }
  const bool caller_suspended = (thread_flags & kThreadCreateSuspended) != 0;
  const NTSTATUS status = g_create_user_process(
      process, thread, process_access, thread_access, process_object,
      thread_object, process_flags, thread_flags | kThreadCreateSuspended,
      parameters, create_info, attributes);
  if (status < 0) {
    return status;
  }
  Reentry reentry;
  bool refuse = false;
  if (spike_hook_guard::IsWow64Process32(*process)) {
    Log(Text()
            .Add(L"WOW64-CHILD pid=")
            .Dec(::GetProcessId(*process))
            .Add(g_wow64_deny ? L" refused" : L" unguarded"));
    refuse = g_wow64_deny;
  } else if (!spike_hook_guard::InjectGuard(*process, *thread, g_dll_path)) {
    Log(Text()
            .Add(L"INJECT-FAIL pid=")
            .Dec(::GetProcessId(*process))
            .Add(L" error=")
            .Dec(::GetLastError()));
    refuse = true;
  } else if (g_verbose) {
    Log(Text().Add(L"CHILD pid=").Dec(::GetProcessId(*process)));
  }
  if (refuse) {
    ::TerminateProcess(*process, ERROR_ACCESS_DENIED);
    g_close(*thread);
    g_close(*process);
    *thread = nullptr;
    *process = nullptr;
    return kStatusAccessDenied;
  }
  if (!caller_suspended) {
    ::ResumeThread(*thread);
  }
  return status;
}

void ReadConfig() {
  wchar_t value[8192];
  constexpr DWORD kValueChars = sizeof(value) / sizeof(value[0]);
  constexpr DWORD kLogChars = sizeof(g_log_path) / sizeof(g_log_path[0]);
  if (::GetEnvironmentVariableW(L"VELLOC_GUARD_LOG", g_log_path, kLogChars) ==
      0) {
    g_log_path[0] = 0;
  }
  g_verbose = ::GetEnvironmentVariableW(L"VELLOC_GUARD_VERBOSE", value,
                                        kValueChars) > 0 &&
              value[0] == L'1';
  g_wow64_deny = ::GetEnvironmentVariableW(L"VELLOC_GUARD_WOW64", value,
                                           kValueChars) > 0 &&
                 spike_hook_guard::Equal(value, L"deny");
  wchar_t exe[MAX_PATH] = {};
  const DWORD exe_length = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
  DWORD start = exe_length;
  while (start > 0 && exe[start - 1] != L'\\') {
    --start;
  }
  CopyChars(g_exe_name, exe + start, exe_length - start);
  g_exe_name[exe_length - start] = 0;

  const DWORD length =
      ::GetEnvironmentVariableW(L"VELLOC_GUARD_ROOTS", value, kValueChars);
  if (length == 0 || length >= kValueChars) {
    return;
  }
  DWORD begin = 0;
  for (DWORD i = 0; i <= length && g_root_count < kMaxRoots; ++i) {
    if (i < length && value[i] != L';') {
      continue;
    }
    value[i] = 0;
    const wchar_t* root = value + begin;
    begin = i + 1;
    if (!root[0]) {
      continue;
    }
    HANDLE file = ::CreateFileW(
        root, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      continue;
    }
    wchar_t* slot = g_roots[g_root_count];
    DWORD final_length = ::GetFinalPathNameByHandleW(
        file, slot, 1024, FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
    ::CloseHandle(file);
    if (final_length == 0 || final_length >= 1024) {
      continue;
    }
    while (final_length > 0 && slot[final_length - 1] == L'\\') {
      slot[--final_length] = 0;
    }
    g_root_lengths[g_root_count++] = final_length;
  }
}

void Install(HMODULE self) {
  ::GetModuleFileNameW(self, g_dll_path,
                       sizeof(g_dll_path) / sizeof(g_dll_path[0]));
  ReadConfig();
  HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  g_query_volume = reinterpret_cast<NtQueryVolumeInformationFileFn>(
      ::GetProcAddress(ntdll, "NtQueryVolumeInformationFile"));
  g_close = reinterpret_cast<NtCloseFn>(::GetProcAddress(ntdll, "NtClose"));
  BYTE* pool = static_cast<BYTE*>(::VirtualAlloc(
      nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!pool) {
    Log(L"HOOK-FAIL pool");
    return;
  }
  BYTE* cursor = pool;
  // Each trampoline repeats its stub's system call: mov r10, rcx ;
  // mov eax, <n> ; syscall ; ret. All are written, then the pool is made
  // executable, then the stubs are patched to jump to the detours.
  struct Entry {
    const char* name;
    const wchar_t* label;
    void* detour;
    void** original;
  };
  const Entry entries[] = {
      {"NtCreateFile", L"NtCreateFile", reinterpret_cast<void*>(&HookNtCreateFile),
       reinterpret_cast<void**>(&g_create_file)},
      {"NtOpenFile", L"NtOpenFile", reinterpret_cast<void*>(&HookNtOpenFile),
       reinterpret_cast<void**>(&g_open_file)},
      {"NtSetInformationFile", L"NtSetInformationFile",
       reinterpret_cast<void*>(&HookNtSetInformationFile),
       reinterpret_cast<void**>(&g_set_information_file)},
      {"NtDeleteFile", L"NtDeleteFile", reinterpret_cast<void*>(&HookNtDeleteFile),
       reinterpret_cast<void**>(&g_delete_file)},
      {"NtCreateUserProcess", L"NtCreateUserProcess",
       reinterpret_cast<void*>(&HookNtCreateUserProcess),
       reinterpret_cast<void**>(&g_create_user_process)},
  };
  // Every stub must be the plain x64 form: mov r10, rcx ; mov eax, <n>.
  for (const Entry& entry : entries) {
    BYTE* stub =
        reinterpret_cast<BYTE*>(::GetProcAddress(ntdll, entry.name));
    if (!stub || stub[0] != 0x4C || stub[1] != 0x8B || stub[2] != 0xD1 ||
        stub[3] != 0xB8) {
      Log(Text().Add(L"HOOK-FAIL ").Add(entry.label).Add(L" unexpected stub"));
      return;
    }
  }
  DWORD old = 0;
  for (const Entry& entry : entries) {
    BYTE* trampoline = cursor;
    DWORD service = 0;
    CopyBytes(&service,
           reinterpret_cast<BYTE*>(::GetProcAddress(ntdll, entry.name)) + 4,
           sizeof(service));
    const BYTE kHead[] = {0x4C, 0x8B, 0xD1, 0xB8};
    const BYTE kTail[] = {0x0F, 0x05, 0xC3};
    CopyBytes(trampoline, kHead, sizeof(kHead));
    CopyBytes(trampoline + 4, &service, sizeof(service));
    CopyBytes(trampoline + 8, kTail, sizeof(kTail));
    *entry.original = trampoline;
    cursor += 16;
  }
  ::VirtualProtect(pool, 4096, PAGE_EXECUTE_READ, &old);
  for (const Entry& entry : entries) {
    BYTE* stub =
        reinterpret_cast<BYTE*>(::GetProcAddress(ntdll, entry.name));
    BYTE patch[12] = {0x48, 0xB8};
    void* detour = entry.detour;
    CopyBytes(patch + 2, &detour, sizeof(detour));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    if (!::VirtualProtect(stub, sizeof(patch), PAGE_EXECUTE_READWRITE,
                          &old)) {
      Log(Text().Add(L"HOOK-FAIL ").Add(entry.label).Add(L" protect"));
      continue;
    }
    CopyBytes(stub, patch, sizeof(patch));
    ::VirtualProtect(stub, sizeof(patch), old, &old);
  }
  ::FlushInstructionCache(::GetCurrentProcess(), nullptr, 0);
  if (g_verbose) {
    Log(Text().Add(L"LOADED roots=").Dec(g_root_count));
  }
  if (g_root_count == 0) {
    Log(L"NO-ROOTS every write outside is refused");
  }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    ::DisableThreadLibraryCalls(instance);
    Install(instance);
  }
  return TRUE;
}
