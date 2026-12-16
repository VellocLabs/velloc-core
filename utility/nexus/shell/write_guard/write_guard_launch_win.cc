// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_launch.h"

#include <windows.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/process/environment_internal.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/win/scoped_process_information.h"
#include "base/win/startup_information.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_enter_win.h"

namespace nexus {

namespace {

constexpr wchar_t kDllName[] = L"safe_guard64.dll";
constexpr size_t kMaxLogBytes = 16 * 1024 * 1024;

base::FilePath& DllDirOverride() {
  static base::NoDestructor<base::FilePath> dir;
  return *dir;
}

// rundll32 hands its arguments over in the ANSI code page: the short form
// stands in for a path that does not survive it.
std::wstring AnsiSafePath(const base::FilePath& path) {
  BOOL lossy = FALSE;
  ::WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, path.value().c_str(),
                        -1, nullptr, 0, nullptr, &lossy);
  if (!lossy) {
    return path.value();
  }
  wchar_t short_path[MAX_PATH] = {};
  const DWORD length =
      ::GetShortPathNameW(path.value().c_str(), short_path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return std::wstring();
  }
  return std::wstring(short_path, length);
}

// One rule as the guard DLL reads it: backslashes, no trailing separator.
std::wstring RuleText(const base::FilePath& rule) {
  std::wstring text = rule.value();
  std::replace(text.begin(), text.end(), L'/', L'\\');
  while (text.size() > 3 && text.back() == L'\\') {
    text.pop_back();
  }
  return text;
}

}  // namespace

WriteGuardCall::WriteGuardCall(const std::vector<base::FilePath>& allow,
                               const base::FilePath& dll_dir,
                               const std::vector<std::string>& protect,
                               const std::vector<std::string>& exempt) {
  dll_ = dll_dir.Append(kDllName);
  if (dll_dir.empty() || !base::PathExists(dll_)) {
    reason_ = kWriteGuardDllMissingReason;
    return;
  }
  if (!base::CreateNewTempDirectory(L"velloc-guard", &dir_)) {
    reason_ = kWriteGuardSetupFailedReason;
    return;
  }
  log_ = dir_.Append(L"guard.log");
  config_path_ = dir_.Append(L"guard.cfg");
  const std::wstring helper_config = AnsiSafePath(config_path_);
  for (const base::FilePath& rule : allow) {
    const std::wstring text = RuleText(rule);
    if (text.find_first_of(L"\r\n") == std::wstring::npos) {
      config_ += L"allow=" + text + L"\n";
    }
  }
  for (const std::string& name : protect) {
    std::wstring text = base::UTF8ToWide(name);
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (!text.empty() && text.find_first_of(L"\r\n") == std::wstring::npos) {
      config_ += L"protect=" + text + L"\n";
    }
  }
  for (const std::string& pattern : exempt) {
    const std::wstring text = base::UTF8ToWide(pattern);
    if (!text.empty() && text.find_first_of(L"\\/\r\n") == std::wstring::npos) {
      config_ += L"exempt=" + text + L"\n";
    }
  }
  config_ += L"log=" + log_.value() + L"\n";
  config_ += L"config=" + helper_config + L"\n";
  const auto bytes = base::as_bytes(base::span(config_));
  if (helper_config.empty() || !base::WriteFile(config_path_, bytes)) {
    reason_ = kWriteGuardSetupFailedReason;
  }
}

WriteGuardCall::~WriteGuardCall() {
  if (!dir_.empty()) {
    base::DeletePathRecursively(dir_);
  }
}

// static
base::FilePath WriteGuardCall::DefaultDllDir() {
  if (!DllDirOverride().empty()) {
    return DllDirOverride();
  }
  base::FilePath dir;
  base::PathService::Get(base::DIR_MODULE, &dir);
  return dir;
}

// static
void WriteGuardCall::SetDllDirForTesting(const base::FilePath& dir) {
  DllDirOverride() = dir;
}

base::Process WriteGuardCall::Launch(std::wstring command_line,
                                     const base::FilePath& cwd,
                                     const base::EnvironmentMap& env,
                                     bool inherit_environment,
                                     HANDLE stdin_handle,
                                     HANDLE stdout_handle,
                                     HANDLE stderr_handle,
                                     HANDLE job,
                                     bool* job_assigned) {
  *job_assigned = false;
  std::vector<HANDLE> inherited;
  for (HANDLE handle : {stdin_handle, stdout_handle, stderr_handle}) {
    if (std::find(inherited.begin(), inherited.end(), handle) ==
        inherited.end()) {
      inherited.push_back(handle);
    }
  }
  base::win::StartupInformation startup_info_wrapper;
  STARTUPINFOW* startup_info = startup_info_wrapper.startup_info();
  if (!startup_info_wrapper.InitializeProcThreadAttributeList(1)) {
    PLOG(ERROR) << "[WriteGuard] InitializeProcThreadAttributeList failed";
    return base::Process();
  }
  for (HANDLE handle : inherited) {
    ::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  }
  if (!startup_info_wrapper.UpdateProcThreadAttribute(
          PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
          inherited.size() * sizeof(HANDLE))) {
    PLOG(ERROR) << "[WriteGuard] UpdateProcThreadAttribute failed";
    return base::Process();
  }
  startup_info->dwFlags |= STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
  startup_info->wShowWindow = SW_HIDE;
  startup_info->hStdInput = stdin_handle;
  startup_info->hStdOutput = stdout_handle;
  startup_info->hStdError = stderr_handle;

  DWORD flags =
      CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED;
  base::NativeEnvironmentString env_block;
  LPVOID environment = nullptr;
  if (!inherit_environment) {
    static const wchar_t kEmptyEnvironment[] = {0};
    env_block = base::internal::AlterEnvironment(kEmptyEnvironment, env);
    environment = env_block.data();
    flags |= CREATE_UNICODE_ENVIRONMENT;
  }
  LPCWSTR current_directory = cwd.empty() ? nullptr : cwd.value().c_str();

  PROCESS_INFORMATION temp_process_info = {};
  if (!::CreateProcessW(/*lpApplicationName=*/nullptr, command_line.data(),
                        /*lpProcessAttributes=*/nullptr,
                        /*lpThreadAttributes=*/nullptr,
                        /*bInheritHandles=*/TRUE, flags, environment,
                        current_directory, startup_info,
                        &temp_process_info)) {
    PLOG(ERROR) << "[WriteGuard] CreateProcessW failed";
    return base::Process();
  }
  base::win::ScopedProcessInformation process_info(temp_process_info);
  base::Process process(process_info.TakeProcessHandle());
  if (job) {
    *job_assigned = ::AssignProcessToJobObject(job, process.Handle()) != FALSE;
  }
  // Fails open: a child the guard cannot enter runs unguarded, and the
  // report says so.
  if (reason_.empty()) {
    const std::wstring helper_config = AnsiSafePath(config_path_);
    if (EnterWriteGuard(process.Handle(), dll_.value().c_str(),
                        config_.c_str(), helper_config.c_str())) {
      applied_ = true;
    } else {
      PLOG(WARNING) << "[WriteGuard] the guard could not enter the child";
      reason_ = ::GetLastError() == ERROR_NOT_SUPPORTED
                    ? kWriteGuardUnsupportedReason
                    : kWriteGuardInjectFailedReason;
    }
  }
  if (::ResumeThread(process_info.thread_handle()) == static_cast<DWORD>(-1)) {
    PLOG(ERROR) << "[WriteGuard] ResumeThread failed";
    process.Terminate(1, /*wait=*/false);
    *job_assigned = false;
    return base::Process();
  }
  return process;
}

WriteGuardReport WriteGuardCall::Finish() {
  WriteGuardReport report;
  report.applied = applied_;
  report.reason = reason_;
  std::string log;
  // The DLL caps refusals near half this; the rest is a safety bound, and a
  // cut-off last line is dropped rather than parsed.
  if (!log_.empty()) {
    if (!base::ReadFileToStringWithMaxSize(log_, &log, kMaxLogBytes)) {
      const size_t last = log.rfind('\n');
      log.resize(last == std::string::npos ? 0 : last + 1);
    }
    AddWriteGuardLogToReport(log, &report);
  }
  return report;
}

}  // namespace nexus
