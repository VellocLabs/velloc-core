// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch_win.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/process/environment_internal.h"
#include "base/win/scoped_process_information.h"
#include "base/win/startup_information.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"

namespace nexus {

namespace {

constexpr char kBackendId[] = "windows-native";

base::Process Fail(const char* step, DWORD* win32_error) {
  const DWORD code = ::GetLastError();
  LOG(ERROR) << "[ConfinedLaunch] " << step << " failed (Win32 " << code
             << ")";
  if (win32_error) {
    *win32_error = code;
  }
  return base::Process();
}

// The only `ConfinedLaunchState` this platform makes.
class TokenLaunchState : public ConfinedLaunchState {
 public:
  explicit TokenLaunchState(scoped_refptr<ConfinedToken> token)
      : token_(std::move(token)) {}

  const scoped_refptr<ConfinedToken>& token() const { return token_; }

  const char* backend_id() const override { return kBackendId; }

 private:
  ~TokenLaunchState() override = default;

  const scoped_refptr<ConfinedToken> token_;
};

// The token of `shape` (F-44). Fenced and strict name the capabilities
// preparation derived from the resolved workspace and the temp directory's
// own path; relaxed is Low integrity alone, so the child writes wherever a
// directory is labelled Low.
ConfinedTokenShape::Result ShapeFor(ConfinementShape shape,
                                    const base::FilePath& workspace_root,
                                    const base::FilePath& temp_dir) {
  if (shape == ConfinementShape::kRelaxed) {
    return ConfinedTokenShape::LowIntegrityOnly();
  }
  std::optional<base::win::Sid> workspace_sid;
  DWORD error = ERROR_SUCCESS;
  if (const std::optional<base::FilePath> root =
          ResolveGrantDirectory(workspace_root, &error)) {
    workspace_sid = WorkspaceCapabilitySid(*root);
  }
  if (!workspace_sid) {
    return base::unexpected(ConfinedTokenError{
        "workspace capability", error != ERROR_SUCCESS
                                    ? error
                                    : static_cast<DWORD>(ERROR_INVALID_SID)});
  }
  const std::optional<base::win::Sid> temp_sid =
      temp_dir.empty() ? std::nullopt : TempCapabilitySid(temp_dir);
  const base::win::Sid* temp = temp_sid ? &*temp_sid : nullptr;
  if (shape == ConfinementShape::kStrict) {
    return ConfinedTokenShape::Strict(ConfinementLevel::kWorkspaceWrite,
                                      &*workspace_sid, temp);
  }
  return ConfinedTokenShape::Fence(&*workspace_sid, temp);
}

}  // namespace

scoped_refptr<const ConfinedLaunchState> MakeConfinedLaunchState(
    scoped_refptr<ConfinedToken> token) {
  return base::MakeRefCounted<TokenLaunchState>(std::move(token));
}

scoped_refptr<ConfinedToken> ConfinedTokenOf(const ConfinedLaunch& launch) {
  // Security: a state another backend made is never read as a token.
  if (!launch.state ||
      std::string_view(launch.state->backend_id()) != kBackendId) {
    return nullptr;
  }
  return static_cast<const TokenLaunchState*>(launch.state.get())->token();
}

bool CanLaunchConfined(const ConfinedLaunch& launch) {
  return !!ConfinedTokenOf(launch);
}

base::expected<ConfinedLaunch, std::string> PrepareConfinedLaunch(
    ConfinementLevel level,
    const base::FilePath& workspace_root,
    const base::FilePath& temp_dir,
    ConfinementShape shape) {
  if (level != ConfinementLevel::kWorkspaceWrite) {
    return base::unexpected("read-only confinement is not available");
  }
  ConfinedTokenShape::Result token_shape =
      ShapeFor(shape, workspace_root, temp_dir);
  if (!token_shape.has_value()) {
    return base::unexpected(token_shape.error().ToString());
  }
  ConfinedToken::Result token = ConfinedToken::Create(token_shape.value());
  if (!token.has_value()) {
    return base::unexpected(token.error().ToString());
  }
  ConfinedLaunch launch;
  launch.level = level;
  launch.workspace_root = workspace_root;
  launch.temp_dir = temp_dir;
  launch.state = MakeConfinedLaunchState(std::move(token).value());
  return launch;
}

ConfinementBackendInfo DescribeConfinementBackend() {
  ConfinementBackendInfo info;
  info.id = kBackendId;
  info.available = true;
  // Reads, the network and hard-linked files are outside what it applies.
  info.enforcement = ConfinementEnforcement::kPartial;
  // Git for Windows bash does not start reliably at Low integrity: it fails
  // while an unconfined MSYS process of the same user runs.
  info.unconfinable_shells = {"bash"};
  return info;
}

base::win::ScopedHandle CreateConfinedChildJob() {
  base::win::ScopedHandle job(::CreateJobObjectW(nullptr, nullptr));
  if (!job.is_valid()) {
    return base::win::ScopedHandle();
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                 &limits, sizeof(limits))) {
    return base::win::ScopedHandle();
  }
  return job;
}

base::Process LaunchConfinedStdioChild(const ConfinedToken& token,
                                       std::wstring command_line,
                                       const base::FilePath& cwd,
                                       const base::EnvironmentMap& env,
                                       bool inherit_environment,
                                       HANDLE stdin_handle,
                                       HANDLE stdout_handle,
                                       HANDLE stderr_handle,
                                       HANDLE job,
                                       DWORD* win32_error) {
  if (win32_error) {
    *win32_error = ERROR_SUCCESS;
  }
  if (!job) {
    ::SetLastError(ERROR_INVALID_HANDLE);
    return Fail("job check", win32_error);
  }

  // The handle list takes each handle once.
  std::vector<HANDLE> inherited;
  for (HANDLE handle : {stdin_handle, stdout_handle, stderr_handle}) {
    if (std::ranges::find(inherited, handle) == inherited.end()) {
      inherited.push_back(handle);
    }
  }
  base::win::StartupInformation startup_info_wrapper;
  STARTUPINFOW* startup_info = startup_info_wrapper.startup_info();
  if (!startup_info_wrapper.InitializeProcThreadAttributeList(1)) {
    return Fail("InitializeProcThreadAttributeList", win32_error);
  }
  for (HANDLE handle : inherited) {
    if (!::SetHandleInformation(handle, HANDLE_FLAG_INHERIT,
                                HANDLE_FLAG_INHERIT)) {
      return Fail("SetHandleInformation", win32_error);
    }
  }
  if (!startup_info_wrapper.UpdateProcThreadAttribute(
          PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
          inherited.size() * sizeof(HANDLE))) {
    return Fail("UpdateProcThreadAttribute", win32_error);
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
  if (!::CreateProcessAsUserW(token.handle(), /*lpApplicationName=*/nullptr,
                              command_line.data(),
                              /*lpProcessAttributes=*/nullptr,
                              /*lpThreadAttributes=*/nullptr,
                              /*bInheritHandles=*/TRUE, flags, environment,
                              current_directory, startup_info,
                              &temp_process_info)) {
    return Fail("CreateProcessAsUserW", win32_error);
  }
  base::win::ScopedProcessInformation process_info(temp_process_info);
  base::Process process(process_info.TakeProcessHandle());
  if (!::AssignProcessToJobObject(job, process.Handle())) {
    base::Process failed = Fail("AssignProcessToJobObject", win32_error);
    process.Terminate(1, /*wait=*/false);
    return failed;
  }
  if (::ResumeThread(process_info.thread_handle()) == static_cast<DWORD>(-1)) {
    base::Process failed = Fail("ResumeThread", win32_error);
    process.Terminate(1, /*wait=*/false);
    return failed;
  }
  return process;
}

}  // namespace nexus
