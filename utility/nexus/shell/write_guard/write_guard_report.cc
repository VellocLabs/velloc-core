// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <algorithm>
#include <set>
#include <string_view>

#include "base/files/file_path.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "build/build_config.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/strings/utf_string_conversions.h"
#endif

namespace nexus {

namespace {

constexpr std::string_view kPathMarker = " path=";

#if BUILDFLAG(IS_WIN)
// "\Device\HarddiskVolume3\x" -> "C:\x"; "\??\C:\x" -> "C:\x". A path on
// a volume with no drive letter stays as it is.
base::FilePath ToDosPath(const std::wstring& nt_path) {
  constexpr std::wstring_view kDosPrefix = L"\\??\\";
  if (std::wstring_view(nt_path).starts_with(kDosPrefix)) {
    return base::FilePath(nt_path.substr(kDosPrefix.size()));
  }
  for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
    const wchar_t drive[] = {letter, L':', 0};
    wchar_t device[MAX_PATH] = {};
    if (!::QueryDosDeviceW(drive, device, MAX_PATH)) {
      continue;
    }
    const std::wstring_view prefix(device);
    if (nt_path.size() > prefix.size() &&
        nt_path[prefix.size()] == L'\\' &&
        base::EqualsCaseInsensitiveASCII(
            std::wstring_view(nt_path).substr(0, prefix.size()), prefix)) {
      return base::FilePath(std::wstring(drive) +
                            nt_path.substr(prefix.size()));
    }
  }
  return base::FilePath(nt_path);
}
#endif

base::FilePath RefusedPath(std::string_view utf8) {
#if BUILDFLAG(IS_WIN)
  return ToDosPath(base::UTF8ToWide(utf8));
#else
  return base::FilePath(std::string(utf8));
#endif
}

}  // namespace

WriteGuardReport::WriteGuardReport() = default;
WriteGuardReport::~WriteGuardReport() = default;
WriteGuardReport::WriteGuardReport(const WriteGuardReport&) = default;
WriteGuardReport& WriteGuardReport::operator=(const WriteGuardReport&) =
    default;
WriteGuardReport::WriteGuardReport(WriteGuardReport&&) = default;
WriteGuardReport& WriteGuardReport::operator=(WriteGuardReport&&) = default;

void AddWriteGuardLogToReport(const std::string& log,
                              WriteGuardReport* report) {
  std::set<std::string_view> seen;
  for (std::string_view line : base::SplitStringPiece(
           log, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    // "<pid> <exe> <EVENT> ...": the exe name may hold spaces, so the event
    // is found by its upper-case name.
    if (line.find(" INJECT-FAIL ") != std::string_view::npos ||
        line.find(" HOOK-FAIL ") != std::string_view::npos) {
      if (report->reason.empty()) {
        report->reason = kWriteGuardChildInjectFailedReason;
      }
      continue;
    }
    if (line.find(" DENY ") == std::string_view::npos) {
      continue;
    }
    ++report->refused_count;
    const size_t at = line.rfind(kPathMarker);
    if (at == std::string_view::npos ||
        report->refused.size() >= kMaxReportedRefusals) {
      continue;
    }
    const std::string_view raw = line.substr(at + kPathMarker.size());
    if (!seen.insert(raw).second) {
      continue;
    }
    const base::FilePath path = RefusedPath(raw);
    if (!std::ranges::contains(report->refused, path)) {
      report->refused.push_back(path);
    }
  }
}

}  // namespace nexus
