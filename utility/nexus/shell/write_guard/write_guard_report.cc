// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <utility>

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

void AddNote(std::string_view text, WriteGuardReport* report) {
  std::string note(text);
  if (report->notes.size() < kMaxReportedNotes &&
      !std::ranges::contains(report->notes, note)) {
    report->notes.push_back(std::move(note));
  }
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
  std::set<std::string_view> dropped_rules;
  for (std::string_view line : base::SplitStringPiece(
           log, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    // "<pid> <exe>\t<EVENT> ...": the exe name and a path may hold spaces
    // and event names, but no tab, so the event is the word after the tab.
    const size_t tab = line.find('\t');
    if (tab == std::string_view::npos) {
      continue;
    }
    std::string_view text = line.substr(tab + 1);
    // A second tab marks a line that did not fit: its last field, the path
    // of a refusal, is cut short.
    const size_t mark = text.find('\t');
    const bool cut = mark != std::string_view::npos;
    text = text.substr(0, mark);
    const std::string_view event = text.substr(0, text.find(' '));
    if (event == "INJECT-FAIL" || event == "HOOK-FAIL") {
      if (report->reason.empty()) {
        report->reason = kWriteGuardChildInjectFailedReason;
      }
      continue;
    }
    if (event == "UNRESOLVED") {
      ++report->unresolved_count;
      AddNote(text, report);
      continue;
    }
    if (event == "RULE-DROPPED") {
      // Every guarded process loads the same rules and says so again.
      if (dropped_rules.insert(text).second) {
        ++report->dropped_rule_count;
        AddNote(text, report);
      }
      continue;
    }
    if (event != "DENY") {
      continue;
    }
    ++report->refused_count;
    // The path is the last field, so the first marker starts it even when
    // the path holds the marker's own text.
    const size_t at = text.find(kPathMarker);
    if (cut || at == std::string_view::npos ||
        report->refused.size() >= kMaxReportedRefusals) {
      continue;
    }
    const std::string_view raw = text.substr(at + kPathMarker.size());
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
