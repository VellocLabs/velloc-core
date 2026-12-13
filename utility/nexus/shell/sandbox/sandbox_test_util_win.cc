// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/sandbox_test_util_win.h"

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch_win.h"

#include <windows.h>

#include <memory>
#include <optional>
#include <utility>

#include "base/environment.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/win/access_control_list.h"
#include "base/win/access_token.h"
#include "base/win/security_descriptor.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus::sandbox_test {

namespace {

constexpr DWORD kInheritAll = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

// Write, append, attribute and delete rights; reading stays with the user's
// own entries.
constexpr DWORD kWriteGrantMask =
    (FILE_GENERIC_WRITE | DELETE | FILE_DELETE_CHILD) & ~STANDARD_RIGHTS_WRITE;

std::string SystemRoot() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  return env->GetVar("SystemRoot").value_or("C:\\Windows");
}

// The owner of a scratch directory may lack WRITE_OWNER, which writing a
// label needs: give the current user full control first.
bool GiveCurrentUserFullControl(const base::FilePath& dir) {
  std::optional<base::win::AccessToken> token =
      base::win::AccessToken::FromCurrentProcess();
  std::optional<base::win::SecurityDescriptor> sd =
      base::win::SecurityDescriptor::FromFile(dir, DACL_SECURITY_INFORMATION);
  return token && sd &&
         sd->SetDaclEntry(token->User(), base::win::SecurityAccessMode::kGrant,
                          FILE_ALL_ACCESS, kInheritAll) &&
         sd->WriteToFile(dir, DACL_SECURITY_INFORMATION);
}

}  // namespace

base::FilePath System32Path(const std::string& name) {
  return base::FilePath::FromUTF8Unsafe(SystemRoot())
      .AppendASCII("System32")
      .AppendASCII(name);
}

ChildProcessRequest CmdRequest(const base::FilePath& cwd,
                               const std::wstring& script) {
  ChildProcessRequest request;
  request.exe = System32Path("cmd.exe");
  request.command_line =
      L"\"" + request.exe.value() + L"\" /d /s /c \"" + script + L"\"";
  request.cwd = cwd;
  request.env[L"SystemRoot"] = base::UTF8ToWide(SystemRoot());
  request.timeout = base::Seconds(15);
  request.max_output_bytes = 64 * 1024;
  return request;
}

scoped_refptr<ConfinedToken> MakeToken(ConfinementLevel level,
                                       const base::win::Sid* workspace_sid,
                                       const base::win::Sid* temp_sid,
                                       Shape shape) {
  ConfinedTokenShape::Result built = [&]() -> ConfinedTokenShape::Result {
    switch (shape) {
      case Shape::kLowIntegrityOnly:
        return ConfinedTokenShape::LowIntegrityOnly();
      case Shape::kStrictWithUser:
        return ConfinedTokenShape::StrictWithUser(level, workspace_sid,
                                                  temp_sid);
      case Shape::kFence:
        return ConfinedTokenShape::Fence(workspace_sid, temp_sid);
      case Shape::kStrict:
        break;
    }
    return ConfinedTokenShape::Strict(level, workspace_sid, temp_sid);
  }();
  if (!built.has_value()) {
    ADD_FAILURE() << "token shape: " << built.error().ToString();
    return nullptr;
  }
  ConfinedToken::Result result = ConfinedToken::Create(built.value());
  if (!result.has_value()) {
    ADD_FAILURE() << "confined token: " << result.error().ToString();
    return nullptr;
  }
  return std::move(result).value();
}

ConfinedLaunch Confine(scoped_refptr<ConfinedToken> token) {
  ConfinedLaunch launch;
  if (token) {
    launch.state = MakeConfinedLaunchState(std::move(token));
  }
  return launch;
}

bool GrantScratchDirectory(const base::FilePath& dir,
                           const base::win::Sid& capability) {
  if (!GiveCurrentUserFullControl(dir)) {
    return false;
  }
  std::optional<base::win::SecurityDescriptor> sd =
      base::win::SecurityDescriptor::FromFile(dir, DACL_SECURITY_INFORMATION);
  return sd &&
         sd->SetDaclEntry(capability, base::win::SecurityAccessMode::kGrant,
                          kWriteGrantMask, kInheritAll) &&
         sd->SetDaclEntry(base::win::WellKnownSid::kWorld,
                          base::win::SecurityAccessMode::kDeny,
                          FILE_DELETE_CHILD, CONTAINER_INHERIT_ACE) &&
         sd->SetMandatoryLabel(SECURITY_MANDATORY_LOW_RID, kInheritAll,
                               SYSTEM_MANDATORY_LABEL_NO_WRITE_UP) &&
         sd->WriteToFile(dir, DACL_SECURITY_INFORMATION |
                                  LABEL_SECURITY_INFORMATION);
}

bool LetEveryoneModify(const base::FilePath& dir) {
  std::optional<base::win::SecurityDescriptor> sd =
      base::win::SecurityDescriptor::FromFile(dir, DACL_SECURITY_INFORMATION);
  return sd &&
         sd->SetDaclEntry(base::win::WellKnownSid::kWorld,
                          base::win::SecurityAccessMode::kGrant,
                          FILE_GENERIC_READ | FILE_GENERIC_WRITE |
                              FILE_GENERIC_EXECUTE | DELETE,
                          kInheritAll) &&
         sd->WriteToFile(dir, DACL_SECURITY_INFORMATION);
}

}  // namespace nexus::sandbox_test
