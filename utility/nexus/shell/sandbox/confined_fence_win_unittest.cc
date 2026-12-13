// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// The fenced workspace-write shape (F-44) with real tokens on prepared
// scratch directories: a child writes its own workspace and temp directory,
// and no other prepared one, while pipes and the usual launches still work.

#include <windows.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/win/access_token.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/sandbox_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

using sandbox_test::CmdRequest;
using sandbox_test::Confine;
using sandbox_test::MakeToken;
using sandbox_test::Shape;
using sandbox_test::System32Path;

std::string Out(const ChildProcessOutcome& outcome) {
  return std::string(outcome.stdout_bytes.begin(), outcome.stdout_bytes.end());
}

bool Contains(const std::string& text, const std::string& marker) {
  return text.find(marker) != std::string::npos;
}

std::string ReadText(const base::FilePath& path) {
  std::string text;
  base::ReadFileToString(path, &text);
  return text;
}

base::FilePath FindProgram(const wchar_t* name) {
  wchar_t path[MAX_PATH] = {};
  const DWORD length =
      ::SearchPathW(nullptr, name, nullptr, MAX_PATH, path, nullptr);
  return length > 0 && length < MAX_PATH ? base::FilePath(path)
                                          : base::FilePath();
}

class ConfinedFenceTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(tmp_.CreateUniqueTempDir());
    base_ = ResolvedDirectory(tmp_.GetPath());
    options_.lock_dir = base_.AppendASCII("locks");
    options_.lock_timeout = base::Seconds(30);
    options_.shape = GrantShape::kFence;
  }

  base::FilePath MakeDir(const std::string& name) {
    const base::FilePath dir = base_.AppendASCII(name);
    EXPECT_TRUE(base::CreateDirectory(dir));
    return dir;
  }

  // A directory prepared with the fence for `capability`.
  base::FilePath Fenced(const std::string& name,
                        const base::win::Sid& capability) {
    const base::FilePath dir = MakeDir(name);
    const GrantOutcome outcome =
        GrantWriteCapability(dir, capability, options_);
    EXPECT_TRUE(outcome.ok()) << name << " " << outcome.win32_error;
    return dir;
  }

  scoped_refptr<ConfinedToken> FencedToken(const base::win::Sid* temp) {
    return MakeToken(ConfinementLevel::kWorkspaceWrite, &own_, temp,
                     Shape::kFence);
  }

  ChildProcessOutcome Run(const base::FilePath& cwd,
                          const std::wstring& script,
                          scoped_refptr<ConfinedToken> token) {
    ChildProcessRequest request = CmdRequest(cwd, script);
    request.confinement = Confine(std::move(token));
    return RunChildProcess(request);
  }

  // Runs `exe` with `arguments`, confined by `token`, with the person's
  // environment.
  ChildProcessOutcome RunProgram(const base::FilePath& exe,
                                 const std::wstring& arguments,
                                 const base::FilePath& cwd,
                                 scoped_refptr<ConfinedToken> token) {
    ChildProcessRequest request;
    request.exe = exe;
    request.command_line = L"\"" + exe.value() + L"\" " + arguments;
    request.cwd = cwd;
    request.inherit_environment = true;
    request.timeout = base::Seconds(60);
    request.max_output_bytes = 64 * 1024;
    request.confinement = Confine(std::move(token));
    return RunChildProcess(request);
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir tmp_;
  base::FilePath base_;
  GrantOptions options_;
  const base::win::Sid own_ = base::win::Sid::GenerateRandomSid();
  const base::win::Sid other_ = base::win::Sid::GenerateRandomSid();
  const base::win::Sid own_temp_ = base::win::Sid::GenerateRandomSid();
  const base::win::Sid other_temp_ = base::win::Sid::GenerateRandomSid();
};

// Every launch here goes through the runner's stdio launch, which starts the
// child with CREATE_NO_WINDOW.
TEST_F(ConfinedFenceTest, AChildWritesItsOwnRootsAndNoOtherPreparedOne) {
  const base::FilePath own = Fenced("own", own_);
  const base::FilePath other = Fenced("other", other_);
  const base::FilePath own_temp = Fenced("own-temp", own_temp_);
  const base::FilePath other_temp = Fenced("other-temp", other_temp_);
  const base::FilePath outside = MakeDir("outside");
  ASSERT_TRUE(base::WriteFile(own.AppendASCII("doomed.txt"), "x"));
  ASSERT_TRUE(base::CreateDirectory(own.AppendASCII("old-name")));
  ASSERT_TRUE(base::WriteFile(other.AppendASCII("readable.txt"), "read-me"));
  ASSERT_TRUE(base::WriteFile(other.AppendASCII("victim.txt"), "original"));
  ASSERT_TRUE(base::WriteFile(other.AppendASCII("kept.txt"), "original"));
  ASSERT_TRUE(base::CreateDirectory(other.AppendASCII("sub")));
  ASSERT_TRUE(base::WriteFile(other_temp.AppendASCII("theirs.txt"), "orig"));

  const ChildProcessOutcome outcome = Run(
      own,
      L"echo x> inside.txt& mkdir sub& echo y> sub\\deep.txt& "
      L"del /f /q doomed.txt& ren old-name new-name& "
      L"echo x> ..\\own-temp\\mine.txt& "
      L"type ..\\other\\readable.txt& "
      L"echo x> ..\\other\\escaped.txt& echo x> ..\\other\\sub\\escaped.txt& "
      L"echo changed> ..\\other\\victim.txt& del /f /q ..\\other\\kept.txt& "
      L"ren ..\\other\\sub moved& "
      L"echo x> ..\\other-temp\\escaped.txt& "
      L"echo changed> ..\\other-temp\\theirs.txt& "
      L"echo x> ..\\outside\\escaped.txt& echo done",
      FencedToken(&own_temp_));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);

  EXPECT_TRUE(base::PathExists(own.AppendASCII("inside.txt")));
  EXPECT_TRUE(
      base::PathExists(own.AppendASCII("sub").AppendASCII("deep.txt")));
  EXPECT_FALSE(base::PathExists(own.AppendASCII("doomed.txt")));
  EXPECT_TRUE(base::PathExists(own.AppendASCII("new-name")));
  EXPECT_TRUE(base::PathExists(own_temp.AppendASCII("mine.txt")));

  EXPECT_TRUE(Contains(Out(outcome), "read-me")) << Out(outcome);
  EXPECT_FALSE(base::PathExists(other.AppendASCII("escaped.txt")));
  EXPECT_FALSE(
      base::PathExists(other.AppendASCII("sub").AppendASCII("escaped.txt")));
  EXPECT_EQ(ReadText(other.AppendASCII("victim.txt")), "original");
  EXPECT_TRUE(base::PathExists(other.AppendASCII("kept.txt")));
  EXPECT_TRUE(base::PathExists(other.AppendASCII("sub")));
  EXPECT_FALSE(base::PathExists(other_temp.AppendASCII("escaped.txt")));
  EXPECT_EQ(ReadText(other_temp.AppendASCII("theirs.txt")), "orig");
  EXPECT_FALSE(base::PathExists(outside.AppendASCII("escaped.txt")));
}

// The fence holds when the child tries to take it down: it cannot rewrite
// the access list of another prepared root.
TEST_F(ConfinedFenceTest, AChildCannotRewriteAnotherRootsAccessList) {
  const base::FilePath own = Fenced("own", own_);
  const base::FilePath other = Fenced("other", other_);
  const std::vector<TestAce> before = ReadDaclEntries(other);
  const std::wstring icacls = L"\"" + System32Path("icacls.exe").value() +
                              L"\" ..\\other ";

  const ChildProcessOutcome outcome =
      Run(own,
          icacls + L"/grant *S-1-1-0:(OI)(CI)F& " + icacls + L"/remove:d *" +
              FenceMarkerSid().ToSddlString().value() +
              L"& echo x> ..\\other\\after.txt& echo done",
          FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);
  EXPECT_EQ(ReadDaclEntries(other), before) << Out(outcome);
  EXPECT_FALSE(base::PathExists(other.AppendASCII("after.txt")));
}

TEST_F(ConfinedFenceTest, AReorderedRootClosesItsOwnChildUntilPrepared) {
  const base::FilePath own = Fenced("own", own_);
  ASSERT_TRUE(ReorderDaclCanonically(own)) << ::GetLastError();
  const ChildProcessOutcome outcome =
      Run(own, L"echo x> inside.txt& echo done", FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);
  EXPECT_FALSE(base::PathExists(own.AppendASCII("inside.txt")));

  ASSERT_TRUE(GrantWriteCapability(own, own_, options_).ok());
  const ChildProcessOutcome repaired =
      Run(own, L"echo x> inside.txt& echo done", FencedToken(nullptr));
  ASSERT_TRUE(repaired.launched) << repaired.launch_error_message;
  EXPECT_TRUE(base::PathExists(own.AppendASCII("inside.txt")));
}

// What the child creates inherits the fence in its order.
TEST_F(ConfinedFenceTest, WhatTheChildCreatesInheritsTheFenceInOrder) {
  const base::FilePath own = Fenced("own", own_);
  const ChildProcessOutcome outcome =
      Run(own, L"mkdir made& echo x> made\\leaf.txt& echo done",
          FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  const base::FilePath made = own.AppendASCII("made");
  for (const base::FilePath& path : {made, made.AppendASCII("leaf.txt")}) {
    const std::vector<TestAce> entries = ReadDaclEntries(path);
    ASSERT_GE(entries.size(), 2u) << path;
    EXPECT_EQ(entries[0].type, ACCESS_ALLOWED_ACE_TYPE) << path;
    EXPECT_EQ(entries[0].sid, own_.ToSddlString().value()) << path;
    EXPECT_EQ(entries[1].type, ACCESS_DENIED_ACE_TYPE) << path;
    EXPECT_EQ(entries[1].sid, FenceMarkerSid().ToSddlString().value())
        << path;
  }
}

// Pipes the child makes: an anonymous one (cmd), and the named ones libuv
// and .NET make without a descriptor, which the strict shape breaks.
TEST_F(ConfinedFenceTest, AnAnonymousPipeWorks) {
  const base::FilePath own = Fenced("own", own_);
  const ChildProcessOutcome outcome = Run(
      own,
      L"echo pipe-marker| \"" + System32Path("findstr.exe").value() +
          L"\" pipe-marker",
      FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "pipe-marker")) << Out(outcome);
  EXPECT_EQ(outcome.code, 0);
}

TEST_F(ConfinedFenceTest, NodeStartsAChildWithPipedStdio) {
  const base::FilePath node = FindProgram(L"node.exe");
  if (node.empty()) {
    GTEST_SKIP() << "no node.exe on PATH";
  }
  const base::FilePath own = Fenced("own", own_);
  ASSERT_TRUE(base::WriteFile(
      own.AppendASCII("probe.js"),
      "const r = require('child_process').spawnSync(process.execPath,\n"
      "  ['-e', 'process.stdout.write(\"child-marker\")'], {stdio: 'pipe'});\n"
      "process.stdout.write('got:' + String(r.stdout) + ' err:' +\n"
      "  (r.error ? r.error.code : 'none'));\n"));
  const ChildProcessOutcome outcome =
      RunProgram(node, L"probe.js", own, FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "got:child-marker err:none"))
      << Out(outcome);
}

TEST_F(ConfinedFenceTest, PowerShell7CapturesANativeCommand) {
  const base::FilePath pwsh = FindProgram(L"pwsh.exe");
  if (pwsh.empty()) {
    GTEST_SKIP() << "PowerShell 7 is not installed (no pwsh.exe on PATH)";
  }
  if (FindProgram(L"git.exe").empty()) {
    GTEST_SKIP() << "no git.exe on PATH";
  }
  const base::FilePath own = Fenced("own", own_);
  ASSERT_TRUE(base::WriteFile(own.AppendASCII("probe.ps1"),
                              "$x = git --version\n"
                              "Write-Output ('cap:' + $x)\n"));
  const ChildProcessOutcome outcome = RunProgram(
      pwsh,
      L"-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "
      L"probe.ps1",
      own, FencedToken(nullptr));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "cap:git version")) << Out(outcome);
}

// The launch the backend makes for the fence shape names the workspace and
// temp directory it is given, and the marker.
TEST_F(ConfinedFenceTest, TheBackendLaunchCarriesTheFence) {
  const base::FilePath workspace = MakeDir("workspace");
  const base::FilePath temp = MakeDir("temp");
  const std::optional<base::win::Sid> workspace_sid =
      WorkspaceCapabilitySid(workspace);
  const std::optional<base::win::Sid> temp_sid = TempCapabilitySid(temp);
  ASSERT_TRUE(workspace_sid && temp_sid);

  base::expected<ConfinedLaunch, std::string> launch = PrepareConfinedLaunch(
      ConfinementLevel::kWorkspaceWrite, workspace, temp,
      ConfinementShape::kFence);
  ASSERT_TRUE(launch.has_value()) << launch.error();
  scoped_refptr<ConfinedToken> token = ConfinedTokenOf(*launch);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view =
      base::win::AccessToken::FromToken(token->handle());
  ASSERT_TRUE(view);
  EXPECT_TRUE(view->IsRestricted());
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
  std::vector<std::wstring> restricting;
  for (const base::win::AccessToken::Group& group : view->RestrictedSids()) {
    restricting.push_back(group.GetSid().ToSddlString().value());
  }
  for (const base::win::Sid* expected :
       {&*workspace_sid, &*temp_sid, &FenceMarkerSid()}) {
    EXPECT_TRUE(std::ranges::contains(restricting,
                                      expected->ToSddlString().value()));
  }
  EXPECT_TRUE(std::ranges::contains(restricting,
                                    view->User().ToSddlString().value()));

  // A workspace that does not exist cannot be named on a token.
  for (ConfinementShape shape :
       {ConfinementShape::kFence, ConfinementShape::kStrict}) {
    EXPECT_FALSE(PrepareConfinedLaunch(ConfinementLevel::kWorkspaceWrite,
                                       base_.AppendASCII("missing"), temp,
                                       shape)
                     .has_value());
  }
}

// The strict shape names the workspace and temp directory too, but neither
// the user nor the marker; the relaxed shape is no restricted token at all.
TEST_F(ConfinedFenceTest, TheBackendLaunchOfTheOtherShapes) {
  const base::FilePath workspace = MakeDir("workspace");
  const base::FilePath temp = MakeDir("temp");
  const std::optional<base::win::Sid> workspace_sid =
      WorkspaceCapabilitySid(workspace);
  ASSERT_TRUE(workspace_sid);

  base::expected<ConfinedLaunch, std::string> strict = PrepareConfinedLaunch(
      ConfinementLevel::kWorkspaceWrite, workspace, temp,
      ConfinementShape::kStrict);
  ASSERT_TRUE(strict.has_value()) << strict.error();
  std::optional<base::win::AccessToken> strict_view =
      base::win::AccessToken::FromToken(ConfinedTokenOf(*strict)->handle());
  ASSERT_TRUE(strict_view);
  EXPECT_TRUE(strict_view->IsRestricted());
  std::vector<std::wstring> restricting;
  for (const base::win::AccessToken::Group& group :
       strict_view->RestrictedSids()) {
    restricting.push_back(group.GetSid().ToSddlString().value());
  }
  EXPECT_TRUE(std::ranges::contains(restricting,
                                    workspace_sid->ToSddlString().value()));
  EXPECT_FALSE(std::ranges::contains(
      restricting, FenceMarkerSid().ToSddlString().value()));
  EXPECT_FALSE(std::ranges::contains(
      restricting, strict_view->User().ToSddlString().value()));

  base::expected<ConfinedLaunch, std::string> relaxed = PrepareConfinedLaunch(
      ConfinementLevel::kWorkspaceWrite, workspace, temp,
      ConfinementShape::kRelaxed);
  ASSERT_TRUE(relaxed.has_value()) << relaxed.error();
  std::optional<base::win::AccessToken> relaxed_view =
      base::win::AccessToken::FromToken(ConfinedTokenOf(*relaxed)->handle());
  ASSERT_TRUE(relaxed_view);
  EXPECT_FALSE(relaxed_view->IsRestricted());
  EXPECT_EQ(relaxed_view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
}

}  // namespace
}  // namespace nexus
