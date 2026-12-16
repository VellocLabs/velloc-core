// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// The write guard's hook DLL (F-45): loaded into every process of a guarded
// shell call, it refuses file writes outside the allowed folders it was
// given, and puts itself (or its 32-bit twin) into every child.
//
// Contract: the configuration arrives as a Detours payload written by the
// parent, one "key=value" per line: "allow=" (repeated, one rule each),
// "protect=" (repeated, one name of one or two components each),
// "exempt=" (repeated, a name pattern written below a protected name),
// "log=" (where refusals are appended) and "config=" (the same text as a
// file, for the other-bitness helper). With no payload the DLL stays inert.
// Security: an accident guard, not a boundary; a program that means to
// escape can (direct system calls, out-of-tree processes).

#include <windows.h>

#include <winternl.h>

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_inject_win.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_text_win.h"

namespace {

using write_guard::CopyChars;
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
using NtQueryInformationFileFn =
    NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);

constexpr NTSTATUS kStatusAccessDenied = static_cast<NTSTATUS>(0xC0000022L);
constexpr NTSTATUS kStatusNoSuchFile = static_cast<NTSTATUS>(0xC000000FL);
constexpr NTSTATUS kStatusNameNotFound = static_cast<NTSTATUS>(0xC0000034L);

constexpr ULONG kFileOpen = 1;
constexpr ULONG kFileCreate = 2;
constexpr ULONG kFileOpenIf = 3;
constexpr ULONG kOptDirectoryFile = 0x00000001;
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
constexpr size_t kConfigChars = 65536;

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

constexpr size_t kMaxRules = 256;
constexpr size_t kMaxSegments = 16;
constexpr DWORD kPathChars = 32768;
constexpr ULONG kFileStandardInformation = 5;

// One allow rule after load: |prefix| is the final NT path of its fixed part
// (for a folder that does not exist yet, its nearest existing ancestor's
// final path plus the missing components as written); |segments| are the
// wildcard segments that follow it, each matching one path component.
struct Rule {
  wchar_t* prefix;
  size_t prefix_length;
  const wchar_t* segments[kMaxSegments];
  size_t segment_lengths[kMaxSegments];
  size_t segment_count;
};

NtCreateFileFn g_create_file;
NtOpenFileFn g_open_file;
NtSetInformationFileFn g_set_information_file;
NtDeleteFileFn g_delete_file;
NtCreateUserProcessFn g_create_user_process;
NtQueryVolumeInformationFileFn g_query_volume;
NtCloseFn g_close;
NtQueryInformationFileFn g_query_information;

Rule g_rules[kMaxRules];
size_t g_rule_count;

constexpr size_t kMaxProtected = 64;

// One protected name after load: one component, or two consecutive ones
// (|second_length| 0 for one), compared case-insensitively.
struct Protected {
  wchar_t* first;
  size_t first_length;
  wchar_t* second;
  size_t second_length;
};

Protected g_protected[kMaxProtected];
size_t g_protected_count;

// "exempt=" name patterns: a last component matching one is not refused for
// a protected name above it.
constexpr size_t kMaxExempt = 8;
const wchar_t* g_exempt[kMaxExempt];
size_t g_exempt_lengths[kMaxExempt];
size_t g_exempt_count;
wchar_t g_log_path[1024];
wchar_t g_config_path[1024];
wchar_t g_dll_path[1024];
wchar_t g_exe_name[MAX_PATH];
bool g_verbose;
wchar_t g_config[kConfigChars];

thread_local int t_depth;

// Bypasses the hooks for the guard's own file work on this thread.
class Reentry {
 public:
  Reentry() { ++t_depth; }
  ~Reentry() { --t_depth; }
};

// Appends "<pid> <exe> <line>" to the log file.
// Refusals stop being logged past this size, so a command refused in a
// tight loop cannot fill the disk; other events are always logged.
constexpr LONGLONG kMaxDenyLogBytes = 8 * 1024 * 1024;

void Log(const Text& line, bool always = false) {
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
    LARGE_INTEGER size = {};
    if (always || (::GetFileSizeEx(file, &size) &&
                   size.QuadPart < kMaxDenyLogBytes)) {
      full.WriteTo(file);
    }
    ::CloseHandle(file);
  }
  ::SetLastError(last_error);
}

bool StartsWithI(const wchar_t* text, size_t length, const wchar_t* prefix) {
  const size_t prefix_length = write_guard::Length(prefix);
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

bool EqualI(const wchar_t* a, size_t a_length, const wchar_t* b,
            size_t b_length) {
  return ::CompareStringOrdinal(a, static_cast<int>(a_length), b,
                                static_cast<int>(b_length),
                                TRUE) == CSTR_EQUAL;
}

// Whether |name| matches |pattern|, where "*" matches any run of characters,
// case-insensitively.
bool MatchSegment(const wchar_t* pattern, size_t pattern_length,
                  const wchar_t* name, size_t name_length) {
  size_t p = 0;
  size_t n = 0;
  size_t star = static_cast<size_t>(-1);
  size_t resume = 0;
  while (n < name_length) {
    if (p < pattern_length && pattern[p] == L'*') {
      star = p++;
      resume = n;
    } else if (p < pattern_length && EqualI(pattern + p, 1, name + n, 1)) {
      ++p;
      ++n;
    } else if (star != static_cast<size_t>(-1)) {
      p = star + 1;
      n = ++resume;
    } else {
      return false;
    }
  }
  while (p < pattern_length && pattern[p] == L'*') {
    ++p;
  }
  return p == pattern_length;
}

// |matched_end|, when set, receives where the part the rule matched ends.
bool MatchesRule(const Rule& rule,
                 const wchar_t* path,
                 size_t length,
                 size_t* matched_end = nullptr) {
  if (length < rule.prefix_length ||
      !EqualI(path, rule.prefix_length, rule.prefix, rule.prefix_length)) {
    return false;
  }
  size_t at = rule.prefix_length;
  if (at < length && path[at] != L'\\') {
    return false;
  }
  for (size_t i = 0; i < rule.segment_count; ++i) {
    if (at >= length) {
      return false;
    }
    ++at;  // The separator.
    size_t end = at;
    while (end < length && path[end] != L'\\') {
      ++end;
    }
    if (!MatchSegment(rule.segments[i], rule.segment_lengths[i], path + at,
                      end - at)) {
      return false;
    }
    at = end;
  }
  if (matched_end) {
    *matched_end = at;
  }
  return true;
}

// The end of the path component starting at |at|.
size_t ComponentEnd(const wchar_t* path, size_t length, size_t at) {
  while (at < length && path[at] != L'\\') {
    ++at;
  }
  return at;
}

// Where the first protected name in |path| ends, looking only at whole
// components that start past |from| (the end of the part an allow rule
// matched); 0 when there is none (F-45).
size_t ProtectedRunEnd(const wchar_t* path, size_t length, size_t from) {
  size_t at = from;
  while (at < length) {
    if (path[at] == L'\\') {
      ++at;
      continue;
    }
    const size_t end = ComponentEnd(path, length, at);
    for (size_t i = 0; i < g_protected_count; ++i) {
      const Protected& name = g_protected[i];
      if (!EqualI(path + at, end - at, name.first, name.first_length)) {
        continue;
      }
      if (name.second_length == 0) {
        return end;
      }
      if (end < length) {
        const size_t next = end + 1;
        const size_t next_end = ComponentEnd(path, length, next);
        if (EqualI(path + next, next_end - next, name.second,
                   name.second_length)) {
          return next_end;
        }
      }
    }
    at = end;
  }
  return 0;
}

// Whether the last component of |path| matches an "exempt=" pattern.
bool ExemptName(const wchar_t* path, size_t length) {
  size_t start = length;
  while (start > 0 && path[start - 1] != L'\\') {
    --start;
  }
  for (size_t i = 0; i < g_exempt_count; ++i) {
    if (MatchSegment(g_exempt[i], g_exempt_lengths[i], path + start,
                     length - start)) {
      return true;
    }
  }
  return false;
}

// True when |path| is a folder on the way to an allowed rule: above its
// fixed part, that fixed part itself, or a folder matched by the rule's
// leading wildcard segments (a default folder whose parents do not exist
// yet).
bool AboveARule(const wchar_t* path, size_t length) {
  for (size_t i = 0; i < g_rule_count; ++i) {
    const Rule& rule = g_rules[i];
    if (rule.prefix_length > length) {
      if (rule.prefix[length] == L'\\' &&
          EqualI(path, length, rule.prefix, length)) {
        return true;
      }
      continue;
    }
    if (!EqualI(path, rule.prefix_length, rule.prefix, rule.prefix_length)) {
      continue;
    }
    if (rule.prefix_length == length) {
      if (rule.segment_count > 0) {
        return true;
      }
      continue;
    }
    if (path[rule.prefix_length] != L'\\') {
      continue;
    }
    size_t at = rule.prefix_length;
    size_t segment = 0;
    while (segment < rule.segment_count && at < length) {
      const size_t start = at + 1;
      size_t end = start;
      while (end < length && path[end] != L'\\') {
        ++end;
      }
      if (!MatchSegment(rule.segments[segment], rule.segment_lengths[segment],
                        path + start, end - start)) {
        break;
      }
      at = end;
      ++segment;
    }
    if (at == length && segment > 0) {
      return true;
    }
  }
  return false;
}

// Inside an allow rule and not under a protected name below that rule's
// matched part: a rule that names the protected folder itself lifts it. A
// name below a protected name that matches an "exempt=" pattern stays
// writable. |*protected_itself|, when set, says whether a refusal came only
// from a protected name that is |path|'s own last component.
bool InsideRoots(const wchar_t* path,
                 size_t length,
                 bool* protected_itself = nullptr) {
  bool itself = false;
  for (size_t i = 0; i < g_rule_count; ++i) {
    size_t matched_end = 0;
    if (!MatchesRule(g_rules[i], path, length, &matched_end)) {
      continue;
    }
    const size_t run_end = ProtectedRunEnd(path, length, matched_end);
    if (run_end == 0 || (run_end < length && ExemptName(path, length))) {
      return true;
    }
    itself = itself || run_end == length;
  }
  if (protected_itself) {
    *protected_itself = itself;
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
               DWORD* path_length,
               HANDLE* existing) {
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
    if (result == Target::kResolved && existing) {
      *existing = handle;
    } else {
      g_close(handle);
    }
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

struct StandardInformation {
  LARGE_INTEGER allocation_size;
  LARGE_INTEGER end_of_file;
  ULONG number_of_links;
  BOOLEAN delete_pending;
  BOOLEAN directory;
};

// Whether every name of the file open as |handle| (final NT path |path|) is
// inside the allowed folders; a file with one name is.
bool AllLinksInside(HANDLE handle, const wchar_t* path, size_t length) {
  IO_STATUS_BLOCK io = {};
  StandardInformation info = {};
  if (g_query_information(handle, &io, &info, sizeof(info),
                          kFileStandardInformation) < 0 ||
      info.directory || info.number_of_links <= 1) {
    return true;
  }
  // A link name comes back relative to its volume; the volume's NT prefix is
  // what the DOS form of this path does not share with the NT form.
  PathBuffer dos;
  PathBuffer link;
  if (!dos.get() || !link.get()) {
    return true;
  }
  const DWORD dos_length = ::GetFinalPathNameByHandleW(
      handle, dos.get(), kPathChars, FILE_NAME_NORMALIZED | VOLUME_NAME_NONE);
  if (dos_length == 0 || dos_length >= kPathChars || dos_length > length) {
    return true;
  }
  const size_t volume_length = length - dos_length;
  DWORD full_length = ::GetFinalPathNameByHandleW(
      handle, dos.get(), kPathChars, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (full_length == 0 || full_length >= kPathChars) {
    return true;
  }
  bool inside = true;
  DWORD link_length = kPathChars;
  HANDLE find = ::FindFirstFileNameW(dos.get(), 0, &link_length, link.get());
  if (find == INVALID_HANDLE_VALUE) {
    return true;
  }
  PathBuffer full;
  do {
    const size_t name_length = write_guard::Length(link.get());
    if (!full.get() || volume_length + name_length >= kPathChars) {
      break;
    }
    CopyChars(full.get(), path, volume_length);
    CopyChars(full.get() + volume_length, link.get(), name_length);
    full.get()[volume_length + name_length] = 0;
    if (!InsideRoots(full.get(), volume_length + name_length)) {
      Log(Text().Add(L"DENY hard-link path=").Add(full.get()));
      inside = false;
      break;
    }
    link_length = kPathChars;
  } while (::FindNextFileNameW(find, &link_length, link.get()));
  ::FindClose(find);
  return inside;
}

// Decides a write-intent name. |api| and the access/disposition are only
// logged. |create_only|: the open writes only by creating the name, so an
// existing name makes it a plain open or a failed create, and it is allowed.
Decision CheckName(const wchar_t* api,
                   HANDLE root,
                   const wchar_t* name,
                   size_t chars,
                   ULONG attributes,
                   ULONG options,
                   bool name_only,
                   ACCESS_MASK access,
                   ULONG disposition,
                   bool downgradable,
                   bool downgrade_if_existing = false,
                   bool create_only = false,
                   bool folder_create = false) {
  Reentry reentry;
  PathBuffer path;
  if (!path.get()) {
    return Decision::kAllow;
  }
  DWORD length = 0;
  HANDLE existing = nullptr;
  const Target target = Resolve(root, name, chars, attributes, options,
                                name_only, path.get(), &length, &existing);
  // Closed on every return below.
  struct Closer {
    HANDLE* handle;
    ~Closer() {
      if (*handle) {
        g_close(*handle);
      }
    }
  } closer{&existing};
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
              .Add(L" path=")
              .AddN(name, chars));
      return Decision::kDeny;
    case Target::kResolved:
      break;
  }
  if (create_only && existing) {
    return Decision::kAllow;
  }
  bool protected_itself = false;
  if (InsideRoots(path.get(), length, &protected_itself)) {
    // A data write through a name inside reaches every other name of the
    // same file.
    if (existing && !name_only &&
        (access & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE |
                   GENERIC_ALL)) != 0 &&
        !AllLinksInside(existing, path.get(), length)) {
      return Decision::kDeny;
    }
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
  // An empty folder on the way to an allowed folder writes nothing else (G18),
  // nor does an empty folder of a protected name (git init's hooks folder).
  if (folder_create && (protected_itself || AboveARule(path.get(), length))) {
    if (g_verbose) {
      Log(Text().Add(L"ALLOW-PARENT ").Add(api).Add(L" path=").Add(path.get()));
    }
    return Decision::kAllow;
  }
  if (downgradable || (downgrade_if_existing && existing)) {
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
  // An open-always is narrowed only when the name already exists, since a
  // new name would be created by the narrowed open too.
  const bool downgradable =
      (access & kWriteAccess) == MAXIMUM_ALLOWED &&
      disposition == kFileOpen && (options & kOptDeleteOnClose) == 0;
  const bool downgrade_if_existing =
      (access & kWriteAccess) == MAXIMUM_ALLOWED &&
      disposition == kFileOpenIf && (options & kOptDeleteOnClose) == 0;
  // CreateDirectory, or an open-always for reading: nothing is written when
  // the name already exists (mkdir -p walks every existing ancestor).
  const bool create_only =
      (access & kWriteAccess) == 0 &&
      (disposition == kFileCreate || disposition == kFileOpenIf) &&
      (options & kOptDeleteOnClose) == 0;
  const bool folder_create =
      (access & kWriteAccess) == 0 && (options & kOptDirectoryFile) != 0 &&
      (disposition == kFileCreate || disposition == kFileOpenIf) &&
      (options & kOptDeleteOnClose) == 0;
  const UNICODE_STRING* name = object->ObjectName;
  return CheckName(api, object->RootDirectory, name->Buffer,
                   name->Length / sizeof(wchar_t), object->Attributes, options,
                   /*name_only=*/(options & kOptOpenReparsePoint) != 0,
                   access, disposition, downgradable, downgrade_if_existing,
                   create_only, folder_create);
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
      // The name existed at the check; open only an existing name so a
      // vanished one fails instead of being created.
      disposition = kFileOpen;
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

// Starts the rundll32 helper. Called with the hooks bypassed on this thread.
BOOL CreateHelper(const wchar_t* application,
                  wchar_t* command_line,
                  PROCESS_INFORMATION* info) {
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  return ::CreateProcessW(application, command_line, nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, info);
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
  // Fails open: a child the guard cannot enter runs unguarded, and the log
  // says so for the host to report.
  if (!write_guard::GuardChild(*process, g_dll_path, g_config,
                               g_config_path, &CreateHelper)) {
    Log(Text()
            .Add(L"INJECT-FAIL pid=")
            .Dec(::GetProcessId(*process))
            .Add(write_guard::IsProcess32(*process) ? L" 32-bit" : L" 64-bit")
            .Add(L" error=")
            .Dec(::GetLastError()),
        /*always=*/true);
  }
  if (!caller_suspended) {
    ::ResumeThread(*thread);
  }
  return status;
}

// Copies the value of "<key>=" from the configuration into |out|.
bool ConfigValue(const wchar_t* key, wchar_t* out, size_t capacity) {
  const size_t key_length = write_guard::Length(key);
  const wchar_t* line = g_config;
  while (*line) {
    const wchar_t* end = line;
    while (*end && *end != L'\n') {
      ++end;
    }
    if (static_cast<size_t>(end - line) > key_length &&
        line[key_length] == L'=' &&
        ::CompareStringOrdinal(line, static_cast<int>(key_length), key,
                               static_cast<int>(key_length),
                               FALSE) == CSTR_EQUAL) {
      const size_t value_length = end - line - key_length - 1;
      if (value_length >= capacity) {
        return false;
      }
      CopyChars(out, line + key_length + 1, value_length);
      out[value_length] = 0;
      return true;
    }
    line = *end ? end + 1 : end;
  }
  return false;
}

wchar_t* HeapCopy(const wchar_t* text, size_t length) {
  auto* copy = static_cast<wchar_t*>(
      ::HeapAlloc(::GetProcessHeap(), 0, (length + 1) * sizeof(wchar_t)));
  if (copy) {
    CopyChars(copy, text, length);
    copy[length] = 0;
  }
  return copy;
}

// Length of the root of |path| that is never walked above: "C:\" or
// "\\server\share\" (the whole of a shorter UNC text).
size_t RootLength(const wchar_t* path, size_t length) {
  if (length >= 3 && path[1] == L':' && path[2] == L'\\') {
    return 3;
  }
  if (length >= 2 && path[0] == L'\\' && path[1] == L'\\') {
    size_t separators = 0;
    for (size_t i = 2; i < length; ++i) {
      if (path[i] == L'\\' && ++separators == 2) {
        return i + 1;
      }
    }
  }
  return length;
}

// Final NT path of |dos_path|, or of its nearest existing ancestor followed
// by the missing components as written. The walk stops at the drive or
// share root. Returns the length, 0 on failure.
size_t ResolveFixedPart(wchar_t* dos_path, size_t length, wchar_t* out) {
  const size_t root = RootLength(dos_path, length);
  size_t cut = length;
  while (true) {
    const wchar_t saved = dos_path[cut];
    dos_path[cut] = 0;
    HANDLE file = ::CreateFileW(
        dos_path, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    dos_path[cut] = saved;
    if (file != INVALID_HANDLE_VALUE) {
      DWORD final_length = FinalPath(file, out, kPathChars);
      ::CloseHandle(file);
      if (final_length == 0) {
        return 0;
      }
      while (final_length > 0 && out[final_length - 1] == L'\\') {
        --final_length;
      }
      const size_t rest = length - cut;
      if (final_length + rest + 1 >= kPathChars) {
        return 0;
      }
      if (rest > 0 && dos_path[cut] != L'\\') {
        out[final_length++] = L'\\';
      }
      CopyChars(out + final_length, dos_path + cut, rest);
      final_length += static_cast<DWORD>(rest);
      while (final_length > 0 && out[final_length - 1] == L'\\') {
        --final_length;
      }
      out[final_length] = 0;
      return final_length;
    }
    // Up one component; a root that does not open ends the walk.
    if (cut <= root) {
      return 0;
    }
    size_t up = cut;
    while (up > 0 && dos_path[up - 1] != L'\\') {
      --up;
    }
    cut = up - 1 > root ? up - 1 : root;
  }
}

// Adds one "allow=" rule: an absolute path whose components after the first
// one holding "*" are matched as patterns.
void LoadRule(const wchar_t* text, size_t length) {
  wchar_t* rule_text = HeapCopy(text, length);
  PathBuffer resolved;
  if (!rule_text || !resolved.get()) {
    return;
  }
  size_t fixed = length;
  for (size_t i = 0; i < length; ++i) {
    if (rule_text[i] == L'*') {
      fixed = i;
      while (fixed > 0 && rule_text[fixed - 1] != L'\\') {
        --fixed;
      }
      break;
    }
  }
  // The separator before the wildcard is dropped, except the root's own:
  // "C:" alone would name the current folder on drive C.
  const size_t fixed_length =
      fixed < length && fixed > RootLength(rule_text, length) ? fixed - 1
                                                              : fixed;
  Rule& rule = g_rules[g_rule_count];
  rule.prefix_length = ResolveFixedPart(rule_text, fixed_length, resolved.get());
  if (rule.prefix_length == 0) {
    return;
  }
  rule.prefix = HeapCopy(resolved.get(), rule.prefix_length);
  rule.segment_count = 0;
  size_t at = fixed;
  while (fixed < length && at < length && rule.segment_count < kMaxSegments) {
    size_t end = at;
    while (end < length && rule_text[end] != L'\\') {
      ++end;
    }
    if (end > at) {
      rule.segments[rule.segment_count] = rule_text + at;
      rule.segment_lengths[rule.segment_count++] = end - at;
    }
    at = end + 1;
  }
  if (rule.prefix) {
    ++g_rule_count;
  }
}

// Adds one "protect=" name: one component, or two joined by "\\".
void LoadProtected(const wchar_t* text, size_t length) {
  if (g_protected_count >= kMaxProtected || length == 0) {
    return;
  }
  wchar_t* copy = HeapCopy(text, length);
  if (!copy) {
    return;
  }
  Protected& name = g_protected[g_protected_count];
  const size_t split = ComponentEnd(copy, length, 0);
  name.first = copy;
  name.first_length = split;
  name.second = split < length ? copy + split + 1 : nullptr;
  name.second_length = split < length ? length - split - 1 : 0;
  if (name.first_length == 0 ||
      (split < length && (name.second_length == 0 ||
                          ComponentEnd(copy, length, split + 1) != length))) {
    return;
  }
  ++g_protected_count;
}

// Reads the payload the parent copied in. False when there is none.
bool ReadConfig() {
  DWORD bytes = 0;
  const wchar_t* payload = static_cast<const wchar_t*>(
      ::DetourFindPayloadEx(write_guard::kConfigGuid, &bytes));
  if (!payload || bytes < sizeof(wchar_t)) {
    return false;
  }
  size_t chars = bytes / sizeof(wchar_t);
  if (chars >= kConfigChars) {
    chars = kConfigChars - 1;
  }
  CopyChars(g_config, payload, chars);
  g_config[chars] = 0;

  if (!ConfigValue(L"log", g_log_path,
                   sizeof(g_log_path) / sizeof(g_log_path[0]))) {
    g_log_path[0] = 0;
  }
  wchar_t flag[8];
  g_verbose = ConfigValue(L"verbose", flag, 8) && flag[0] == L'1';
  wchar_t exe[MAX_PATH] = {};
  const DWORD exe_length = ::GetModuleFileNameW(nullptr, exe, MAX_PATH);
  DWORD start = exe_length;
  while (start > 0 && exe[start - 1] != L'\\') {
    --start;
  }
  CopyChars(g_exe_name, exe + start, exe_length - start);
  g_exe_name[exe_length - start] = 0;

  if (!ConfigValue(L"config", g_config_path,
                   sizeof(g_config_path) / sizeof(g_config_path[0]))) {
    g_config_path[0] = 0;
  }
  const wchar_t* line = g_config;
  while (*line) {
    const wchar_t* end = line;
    while (*end && *end != L'\n') {
      ++end;
    }
    if (end - line > 6 && EqualI(line, 6, L"allow=", 6) &&
        g_rule_count < kMaxRules) {
      LoadRule(line + 6, static_cast<size_t>(end - line - 6));
    } else if (end - line > 8 && EqualI(line, 8, L"protect=", 8)) {
      LoadProtected(line + 8, static_cast<size_t>(end - line - 8));
    } else if (end - line > 7 && EqualI(line, 7, L"exempt=", 7) &&
               g_exempt_count < kMaxExempt) {
      wchar_t* pattern = HeapCopy(line + 7, static_cast<size_t>(end - line - 7));
      if (pattern) {
        g_exempt[g_exempt_count] = pattern;
        g_exempt_lengths[g_exempt_count++] = static_cast<size_t>(end - line - 7);
      }
    }
    line = *end ? end + 1 : end;
  }
  return true;
}

void Install(HMODULE self) {
  ::GetModuleFileNameW(self, g_dll_path,
                       sizeof(g_dll_path) / sizeof(g_dll_path[0]));
  ::DetourRestoreAfterWith();
  if (!ReadConfig()) {
    return;
  }
  HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  g_query_volume = reinterpret_cast<NtQueryVolumeInformationFileFn>(
      ::GetProcAddress(ntdll, "NtQueryVolumeInformationFile"));
  g_close = reinterpret_cast<NtCloseFn>(::GetProcAddress(ntdll, "NtClose"));
  g_query_information = reinterpret_cast<NtQueryInformationFileFn>(
      ::GetProcAddress(ntdll, "NtQueryInformationFile"));
  g_create_file = reinterpret_cast<NtCreateFileFn>(
      ::GetProcAddress(ntdll, "NtCreateFile"));
  g_open_file =
      reinterpret_cast<NtOpenFileFn>(::GetProcAddress(ntdll, "NtOpenFile"));
  g_set_information_file = reinterpret_cast<NtSetInformationFileFn>(
      ::GetProcAddress(ntdll, "NtSetInformationFile"));
  g_delete_file =
      reinterpret_cast<NtDeleteFileFn>(::GetProcAddress(ntdll, "NtDeleteFile"));
  g_create_user_process = reinterpret_cast<NtCreateUserProcessFn>(
      ::GetProcAddress(ntdll, "NtCreateUserProcess"));

  ::DetourTransactionBegin();
  ::DetourUpdateThread(::GetCurrentThread());
  ::DetourAttach(reinterpret_cast<PVOID*>(&g_create_file),
                 reinterpret_cast<PVOID>(&HookNtCreateFile));
  ::DetourAttach(reinterpret_cast<PVOID*>(&g_open_file),
                 reinterpret_cast<PVOID>(&HookNtOpenFile));
  ::DetourAttach(reinterpret_cast<PVOID*>(&g_set_information_file),
                 reinterpret_cast<PVOID>(&HookNtSetInformationFile));
  ::DetourAttach(reinterpret_cast<PVOID*>(&g_delete_file),
                 reinterpret_cast<PVOID>(&HookNtDeleteFile));
  ::DetourAttach(reinterpret_cast<PVOID*>(&g_create_user_process),
                 reinterpret_cast<PVOID>(&HookNtCreateUserProcess));
  const LONG error = ::DetourTransactionCommit();
  if (error != NO_ERROR) {
    Log(Text().Add(L"HOOK-FAIL detours error=").Dec(error), /*always=*/true);
    return;
  }
  if (g_verbose) {
    Log(Text().Add(L"LOADED rules=").Dec(g_rule_count));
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

// Ordinal 1 (Detours requires one for import-table loading), and the entry
// rundll32 runs, by name, for a child of this DLL's bitness:
// "<pid> <configuration file>". By ordinal, rundll32 garbles the arguments.
// Exits 0 when the child was updated, otherwise a code naming the step that
// failed: 9001 arguments, 9002 configuration file, 9100+ open, 9500+ update.
extern "C" void CALLBACK GuardHelper(HWND, HINSTANCE, LPSTR command_line, int) {
  DWORD pid = 0;
  const char* at = command_line ? command_line : "";
  while (*at == ' ' || *at == '\t') {
    ++at;
  }
  while (*at >= '0' && *at <= '9') {
    pid = pid * 10 + static_cast<DWORD>(*at++ - '0');
  }
  while (*at == ' ') {
    ++at;
  }
  if (!pid || !*at) {
    ::ExitProcess(9001);
  }
  wchar_t config_path[1024];
  if (!::MultiByteToWideChar(CP_ACP, 0, at, -1, config_path, 1024)) {
    ::ExitProcess(9001);
  }
  if (!write_guard::ReadConfigFile(config_path, g_config, kConfigChars)) {
    ::ExitProcess(9002);
  }
  HANDLE process = ::OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
  if (!process) {
    ::ExitProcess(9100 + (::GetLastError() % 400));
  }
  const bool ok =
      write_guard::UpdateSameBitness(process, g_dll_path, g_config);
  const DWORD error = ok ? 0 : 9500 + (::GetLastError() % 400);
  ::CloseHandle(process);
  ::ExitProcess(error);
}
