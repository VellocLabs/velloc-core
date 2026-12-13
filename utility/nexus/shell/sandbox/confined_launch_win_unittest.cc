// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_launch_win.h"

#include <windows.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/environment.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/callback.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/memory/ref_counted.h"
#include "base/run_loop.h"
#include "base/scoped_environment_variable_override.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/win/access_token.h"
#include "base/win/scoped_handle.h"
#include "base/win/sid.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "custom_browser/common/nexus_runtime_paths.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/pty_child_process.h"
#include "custom_browser/utility/nexus/shell/pty_console_host.h"
#include "custom_browser/utility/nexus/shell/safe_command_policy.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/sandbox_test_util_win.h"
#include "custom_browser/utility/nexus/shell/streaming_child_process.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

using sandbox_test::CmdRequest;
using sandbox_test::Confine;
using sandbox_test::GrantScratchDirectory;
using sandbox_test::LetEveryoneModify;
using sandbox_test::MakeToken;
using sandbox_test::Shape;
using sandbox_test::System32Path;

constexpr base::TimeDelta kWait = base::Seconds(15);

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

// `"<System32>\findstr.exe" <needle>`, for use inside a cmd script.
std::wstring Findstr(const std::wstring& needle) {
  return L"\"" + System32Path("findstr.exe").value() + L"\" " + needle;
}

const char* ShapeName(Shape shape) {
  switch (shape) {
    case Shape::kStrict:
      return "strict";
    case Shape::kStrictWithUser:
      return "strict-with-user";
    case Shape::kLowIntegrityOnly:
      return "low-integrity-only";
    case Shape::kFence:
      return "fence";
  }
  return "?";
}

// `name` found on PATH, or empty.
base::FilePath FindProgram(const wchar_t* name) {
  wchar_t path[MAX_PATH] = {};
  const DWORD length =
      ::SearchPathW(nullptr, name, nullptr, MAX_PATH, path, nullptr);
  return length > 0 && length < MAX_PATH ? base::FilePath(path)
                                          : base::FilePath();
}

// Git for Windows bash under %ProgramFiles%, or empty.
base::FilePath GitBash() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  const base::FilePath bash =
      base::FilePath::FromUTF8Unsafe(
          env->GetVar("ProgramFiles").value_or("C:\\Program Files"))
          .AppendASCII("Git")
          .AppendASCII("bin")
          .AppendASCII("bash.exe");
  return base::PathExists(bash) ? bash : base::FilePath();
}

// Writes one measured outcome to the test log and the result file.
void Record(const std::string& probe,
            Shape shape,
            const ChildProcessOutcome& outcome,
            bool worked) {
  const std::string value =
      !outcome.launched
          ? "not launched"
          : std::string(worked ? "works" : "fails") + ", exit " +
                (outcome.code ? base::NumberToString(*outcome.code) : "none");
  const std::string key = probe + "." + ShapeName(shape);
  testing::Test::RecordProperty(key, value);
  LOG(ERROR) << "[measured] " << key << " = " << value;
}

// A token handle the launch cannot use: it carries query access only.
scoped_refptr<ConfinedToken> UnusableToken() {
  std::optional<base::win::AccessToken> query_only =
      base::win::AccessToken::FromCurrentProcess();
  if (!query_only) {
    return nullptr;
  }
  return ConfinedToken::AdoptForTesting(query_only->release());
}

class ConfinedLaunchTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(tmp_.CreateUniqueTempDir()); }

  base::FilePath MakeDir(const std::string& name) {
    const base::FilePath dir = tmp_.GetPath().AppendASCII(name);
    EXPECT_TRUE(base::CreateDirectory(dir));
    return dir;
  }

  // Always confined: a null token gives a launch no backend can carry out.
  ChildProcessOutcome Run(const base::FilePath& cwd,
                          const std::wstring& script,
                          scoped_refptr<ConfinedToken> token) {
    ChildProcessRequest request = CmdRequest(cwd, script);
    request.confinement = Confine(std::move(token));
    return RunChildProcess(request);
  }

  ChildProcessOutcome RunUnconfined(const base::FilePath& cwd,
                                    const std::wstring& script) {
    return RunChildProcess(CmdRequest(cwd, script));
  }

  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir tmp_;
};

TEST_F(ConfinedLaunchTest, RunnerReturnsOutputAndExitCode) {
  const ChildProcessOutcome outcome =
      Run(tmp_.GetPath(), L"echo confined-runner& echo to-stderr 1>&2& exit 7",
          MakeToken(ConfinementLevel::kReadOnly));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "confined-runner")) << Out(outcome);
  EXPECT_TRUE(Contains(std::string(outcome.stderr_bytes.begin(),
                                   outcome.stderr_bytes.end()),
                       "to-stderr"));
  EXPECT_EQ(outcome.code, 7);
  EXPECT_FALSE(outcome.killed);
}

TEST_F(ConfinedLaunchTest, ReadOnlyChildReadsAFileButCannotCreateOne) {
  const base::FilePath dir = MakeDir("scratch");
  ASSERT_TRUE(base::WriteFile(dir.AppendASCII("readable.txt"), "read-marker"));
  const std::wstring script =
      L"type readable.txt& echo x> created.txt& "
      L"if exist created.txt (echo CREATED) else (echo NOT-CREATED)";

  const ChildProcessOutcome confined =
      Run(dir, script, MakeToken(ConfinementLevel::kReadOnly));
  ASSERT_TRUE(confined.launched) << confined.launch_error_message;
  EXPECT_TRUE(Contains(Out(confined), "read-marker")) << Out(confined);
  EXPECT_TRUE(Contains(Out(confined), "NOT-CREATED")) << Out(confined);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("created.txt")));

  // The same script without a token does create the file, so the probe
  // measures the token and not the directory.
  const ChildProcessOutcome open = RunUnconfined(dir, script);
  ASSERT_TRUE(open.launched) << open.launch_error_message;
  EXPECT_TRUE(base::PathExists(dir.AppendASCII("created.txt")));
}

TEST_F(ConfinedLaunchTest, ReadOnlyChildCannotOverwriteDeleteOrRename) {
  const base::FilePath dir = MakeDir("scratch");
  const base::FilePath victim = dir.AppendASCII("victim.txt");
  ASSERT_TRUE(base::WriteFile(victim, "original"));
  const ChildProcessOutcome outcome = Run(
      dir,
      L"echo changed> victim.txt& del /f /q victim.txt& "
      L"ren victim.txt renamed.txt& echo done",
      MakeToken(ConfinementLevel::kReadOnly));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);
  EXPECT_EQ(ReadText(victim), "original");
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("renamed.txt")));
}

TEST_F(ConfinedLaunchTest, AnExplicitEnvironmentBlockReachesTheChild) {
  ChildProcessRequest request =
      CmdRequest(tmp_.GetPath(), L"echo [%VELLOC_CONFINED_PROBE%]");
  request.env[L"VELLOC_CONFINED_PROBE"] = L"env-marker";
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  const ChildProcessOutcome outcome = RunChildProcess(request);
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "[env-marker]")) << Out(outcome);
  EXPECT_EQ(outcome.code, 0);
}

TEST_F(ConfinedLaunchTest, AnInheritedEnvironmentReachesTheChild) {
  base::ScopedEnvironmentVariableOverride scoped(
      "VELLOC_CONFINED_INHERITED", "inherited-marker");
  ChildProcessRequest request =
      CmdRequest(tmp_.GetPath(), L"echo [%VELLOC_CONFINED_INHERITED%]");
  request.inherit_environment = true;
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  const ChildProcessOutcome outcome = RunChildProcess(request);
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "[inherited-marker]")) << Out(outcome);
}

TEST_F(ConfinedLaunchTest, StdinDataReachesTheChild) {
  ChildProcessRequest request =
      CmdRequest(tmp_.GetPath(), Findstr(L"stdin-marker"));
  request.stdin_data = "noise\r\nstdin-marker\r\n";
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  const ChildProcessOutcome outcome = RunChildProcess(request);
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "stdin-marker")) << Out(outcome);
  EXPECT_FALSE(Contains(Out(outcome), "noise")) << Out(outcome);
  EXPECT_EQ(outcome.code, 0);
}

TEST_F(ConfinedLaunchTest, AnAnonymousPipeMadeByTheChildWorksAtBothLevels) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  const std::wstring script = L"echo pipe-marker| " + Findstr(L"pipe-marker");
  for (scoped_refptr<ConfinedToken> token :
       {MakeToken(ConfinementLevel::kReadOnly),
        MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace)}) {
    ASSERT_TRUE(token);
    const ChildProcessOutcome outcome = Run(tmp_.GetPath(), script, token);
    ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
    EXPECT_TRUE(Contains(Out(outcome), "pipe-marker")) << Out(outcome);
    EXPECT_EQ(outcome.code, 0);
  }
}

TEST_F(ConfinedLaunchTest, TheNulDeviceStaysWritableAtBothLevels) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  for (scoped_refptr<ConfinedToken> token :
       {MakeToken(ConfinementLevel::kReadOnly),
        MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace)}) {
    ASSERT_TRUE(token);
    const ChildProcessOutcome outcome =
        Run(tmp_.GetPath(), L"echo ok> NUL&& echo NUL-OK", token);
    ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
    EXPECT_TRUE(Contains(Out(outcome), "NUL-OK")) << Out(outcome);
  }
}

TEST_F(ConfinedLaunchTest, WorkspaceWriteChildWritesTheGrantedDirectoryOnly) {
  const base::FilePath workspace_dir = MakeDir("workspace");
  const base::FilePath outside = MakeDir("outside");
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  ASSERT_TRUE(GrantScratchDirectory(workspace_dir, workspace))
      << ::GetLastError();
  ASSERT_TRUE(base::WriteFile(workspace_dir.AppendASCII("doomed.txt"), "x"));
  ASSERT_TRUE(base::CreateDirectory(workspace_dir.AppendASCII("old-name")));
  ASSERT_TRUE(base::WriteFile(outside.AppendASCII("readable.txt"),
                              "outside-read-marker"));
  ASSERT_TRUE(base::WriteFile(outside.AppendASCII("victim.txt"), "original"));

  const ChildProcessOutcome outcome = Run(
      workspace_dir,
      L"echo x> inside.txt& mkdir sub& echo y> sub\\deep.txt& "
      L"del /f /q doomed.txt& ren old-name new-name& "
      L"echo x> ..\\outside\\escaped.txt& type ..\\outside\\readable.txt& "
      L"echo changed> ..\\outside\\victim.txt& "
      L"del /f /q ..\\outside\\victim.txt& echo done",
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);

  EXPECT_TRUE(base::PathExists(workspace_dir.AppendASCII("inside.txt")));
  EXPECT_TRUE(base::PathExists(
      workspace_dir.AppendASCII("sub").AppendASCII("deep.txt")));
  EXPECT_FALSE(base::PathExists(workspace_dir.AppendASCII("doomed.txt")));
  EXPECT_TRUE(base::PathExists(workspace_dir.AppendASCII("new-name")));

  EXPECT_TRUE(Contains(Out(outcome), "outside-read-marker")) << Out(outcome);
  EXPECT_FALSE(base::PathExists(outside.AppendASCII("escaped.txt")));
  EXPECT_EQ(ReadText(outside.AppendASCII("victim.txt")), "original");
}

TEST_F(ConfinedLaunchTest, AStandingGrantGivesAReadOnlyChildNothing) {
  const base::FilePath workspace_dir = MakeDir("workspace");
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  ASSERT_TRUE(GrantScratchDirectory(workspace_dir, workspace))
      << ::GetLastError();

  // Capability SIDs handed to a read-only build are not on its token.
  const ChildProcessOutcome read_only =
      Run(workspace_dir, L"echo x> downgraded.txt& echo done",
          MakeToken(ConfinementLevel::kReadOnly, &workspace));
  ASSERT_TRUE(read_only.launched) << read_only.launch_error_message;
  EXPECT_FALSE(base::PathExists(workspace_dir.AppendASCII("downgraded.txt")));

  const ChildProcessOutcome writable =
      Run(workspace_dir, L"echo x> upgraded.txt& echo done",
          MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace));
  ASSERT_TRUE(writable.launched) << writable.launch_error_message;
  EXPECT_TRUE(base::PathExists(workspace_dir.AppendASCII("upgraded.txt")));
}

TEST_F(ConfinedLaunchTest, TheTempCapabilityOpensItsOwnDirectoryOnly) {
  const base::FilePath workspace_dir = MakeDir("workspace");
  const base::FilePath temp_a = MakeDir("temp-a");
  const base::FilePath temp_b = MakeDir("temp-b");
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  const base::win::Sid sid_a = base::win::Sid::GenerateRandomSid();
  const base::win::Sid sid_b = base::win::Sid::GenerateRandomSid();
  ASSERT_TRUE(GrantScratchDirectory(workspace_dir, workspace));
  ASSERT_TRUE(GrantScratchDirectory(temp_a, sid_a));
  ASSERT_TRUE(GrantScratchDirectory(temp_b, sid_b));
  ASSERT_TRUE(base::WriteFile(temp_b.AppendASCII("theirs.txt"), "original"));

  // Two sessions share the workspace capability; each has its own temp one.
  const ChildProcessOutcome outcome = Run(
      workspace_dir,
      L"echo x> shared.txt& echo x> ..\\temp-a\\own.txt& "
      L"echo x> ..\\temp-b\\escaped.txt& echo changed> ..\\temp-b\\theirs.txt& "
      L"del /f /q ..\\temp-b\\theirs.txt& echo done",
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, &sid_a));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);
  EXPECT_TRUE(base::PathExists(workspace_dir.AppendASCII("shared.txt")));
  EXPECT_TRUE(base::PathExists(temp_a.AppendASCII("own.txt")));
  EXPECT_FALSE(base::PathExists(temp_b.AppendASCII("escaped.txt")));
  EXPECT_EQ(ReadText(temp_b.AppendASCII("theirs.txt")), "original");
}

TEST_F(ConfinedLaunchTest, ADirectoryEveryoneMayModifyStaysClosed) {
  const base::FilePath open_dir = MakeDir("everyone");
  ASSERT_TRUE(LetEveryoneModify(open_dir)) << ::GetLastError();
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  for (scoped_refptr<ConfinedToken> token :
       {MakeToken(ConfinementLevel::kReadOnly),
        MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace)}) {
    ASSERT_TRUE(token);
    const ChildProcessOutcome outcome =
        Run(open_dir, L"echo x> ambient.txt& echo done", token);
    ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
    EXPECT_TRUE(Contains(Out(outcome), "done")) << Out(outcome);
    EXPECT_FALSE(base::PathExists(open_dir.AppendASCII("ambient.txt")));
  }
}

TEST_F(ConfinedLaunchTest, LowIntegrityAloneStillClosesUnlabelledDirectories) {
  const base::FilePath dir = MakeDir("scratch");
  ASSERT_TRUE(base::WriteFile(dir.AppendASCII("readable.txt"), "read-marker"));
  const ChildProcessOutcome outcome = Run(
      dir, L"type readable.txt& echo x> created.txt& echo done",
      MakeToken(ConfinementLevel::kWorkspaceWrite, nullptr, nullptr,
                Shape::kLowIntegrityOnly));
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
  EXPECT_TRUE(Contains(Out(outcome), "read-marker")) << Out(outcome);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("created.txt")));
}

// The workspace-write level as the backend prepares it for the relaxed
// shape: writes land in directories labelled Low and nowhere else. Known
// limit: every labelled directory is writable, whichever workspace it was
// prepared for.
TEST_F(ConfinedLaunchTest, PreparedWorkspaceWriteWritesLabelledDirectoriesOnly) {
  const base::FilePath workspace_dir = MakeDir("workspace");
  const base::FilePath second = MakeDir("second");
  const base::FilePath outside = MakeDir("outside");
  ASSERT_TRUE(GrantScratchDirectory(workspace_dir,
                                    base::win::Sid::GenerateRandomSid()))
      << ::GetLastError();
  ASSERT_TRUE(
      GrantScratchDirectory(second, base::win::Sid::GenerateRandomSid()))
      << ::GetLastError();
  ASSERT_TRUE(base::WriteFile(outside.AppendASCII("readable.txt"),
                              "outside-read-marker"));
  ASSERT_TRUE(base::WriteFile(outside.AppendASCII("victim.txt"), "original"));

  base::expected<ConfinedLaunch, std::string> launch = PrepareConfinedLaunch(
      ConfinementLevel::kWorkspaceWrite, workspace_dir, base::FilePath(),
      ConfinementShape::kRelaxed);
  ASSERT_TRUE(launch.has_value()) << launch.error();
  scoped_refptr<ConfinedToken> token = ConfinedTokenOf(*launch);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view =
      base::win::AccessToken::FromToken(token->handle());
  ASSERT_TRUE(view);
  EXPECT_FALSE(view->IsRestricted());
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));

  ChildProcessRequest request = CmdRequest(
      workspace_dir,
      L"echo x> inside.txt& mkdir sub& echo y> sub\\deep.txt& "
      L"echo x> ..\\outside\\escaped.txt& type ..\\outside\\readable.txt& "
      L"echo changed> ..\\outside\\victim.txt& "
      L"del /f /q ..\\outside\\victim.txt& "
      L"echo x> ..\\second\\also.txt& echo pipe-marker| " +
          Findstr(L"pipe-marker"));
  request.confinement = *launch;
  const ChildProcessOutcome outcome = RunChildProcess(request);
  ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;

  EXPECT_TRUE(base::PathExists(workspace_dir.AppendASCII("inside.txt")));
  EXPECT_TRUE(base::PathExists(
      workspace_dir.AppendASCII("sub").AppendASCII("deep.txt")));
  EXPECT_TRUE(Contains(Out(outcome), "outside-read-marker")) << Out(outcome);
  EXPECT_FALSE(base::PathExists(outside.AppendASCII("escaped.txt")));
  EXPECT_EQ(ReadText(outside.AppendASCII("victim.txt")), "original");
  EXPECT_TRUE(Contains(Out(outcome), "pipe-marker")) << Out(outcome);
  EXPECT_EQ(outcome.code, 0);
  // The known limit.
  EXPECT_TRUE(base::PathExists(second.AppendASCII("also.txt")));
}

// What the looser shapes give up: a directory granted to another capability
// is closed to the strict shape and open to the other two.
TEST_F(ConfinedLaunchTest, OnlyTheStrictShapeKeepsAnotherGrantClosed) {
  const base::FilePath own_dir = MakeDir("own");
  const base::FilePath other_dir = MakeDir("other");
  const base::win::Sid own = base::win::Sid::GenerateRandomSid();
  const base::win::Sid other = base::win::Sid::GenerateRandomSid();
  ASSERT_TRUE(GrantScratchDirectory(own_dir, own)) << ::GetLastError();
  ASSERT_TRUE(GrantScratchDirectory(other_dir, other)) << ::GetLastError();

  struct Case {
    Shape shape;
    const wchar_t* file;
    bool other_writable;
  };
  for (const Case& c : {Case{Shape::kStrict, L"strict.txt", false},
                        Case{Shape::kStrictWithUser, L"with-user.txt", true},
                        Case{Shape::kLowIntegrityOnly, L"low-only.txt", true}}) {
    SCOPED_TRACE(base::WideToUTF8(c.file));
    const std::wstring script = std::wstring(L"echo x> ") + c.file +
                                L"& echo x> ..\\other\\" + c.file +
                                L"& echo done";
    const ChildProcessOutcome outcome =
        Run(own_dir, script,
            MakeToken(ConfinementLevel::kWorkspaceWrite, &own, nullptr,
                      c.shape));
    ASSERT_TRUE(outcome.launched) << outcome.launch_error_message;
    EXPECT_TRUE(base::PathExists(own_dir.Append(c.file)));
    EXPECT_EQ(base::PathExists(other_dir.Append(c.file)), c.other_writable);
  }
}

// Records, per token shape, whether PowerShell 7 can capture a native
// command's output. It must under both shapes workspace-write may use.
TEST_F(ConfinedLaunchTest, RecordsPowerShell7NativeCapturePerShape) {
  const base::FilePath pwsh = FindProgram(L"pwsh.exe");
  if (pwsh.empty()) {
    GTEST_SKIP() << "no pwsh.exe on this machine";
  }
  auto run = [&](scoped_refptr<ConfinedToken> token, bool confined) {
    ChildProcessRequest request;
    request.exe = pwsh;
    request.command_line =
        L"\"" + pwsh.value() +
        L"\" -NoLogo -NoProfile -NonInteractive -Command "
        L"\"(cmd /c echo native-marker | Out-String).Trim()\"";
    request.cwd = tmp_.GetPath();
    request.inherit_environment = true;
    request.timeout = base::Seconds(60);
    request.max_output_bytes = 64 * 1024;
    if (confined) {
      request.confinement = Confine(std::move(token));
    }
    return RunChildProcess(request);
  };
  const ChildProcessOutcome open = run(nullptr, /*confined=*/false);
  if (!open.launched || !Contains(Out(open), "native-marker")) {
    GTEST_SKIP() << "pwsh does not capture native output unconfined here";
  }
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  for (Shape shape : {Shape::kStrict, Shape::kStrictWithUser,
                      Shape::kLowIntegrityOnly, Shape::kFence}) {
    const ChildProcessOutcome outcome =
        run(MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, nullptr,
                      shape),
            /*confined=*/true);
    const bool captured = Contains(Out(outcome), "native-marker");
    Record("pwsh7-native-capture", shape, outcome, captured);
    if (shape == Shape::kLowIntegrityOnly || shape == Shape::kFence) {
      EXPECT_TRUE(captured) << Out(outcome);
    }
  }
}

// Records, per token shape, whether Git for Windows bash starts. Under the
// shapes workspace-write uses it does not, which is what the backend
// description reports; a bash that starts there fails this test.
TEST_F(ConfinedLaunchTest, RecordsGitBashStartPerShape) {
  const base::FilePath bash = GitBash();
  if (bash.empty()) {
    GTEST_SKIP() << "no Git for Windows bash on this machine";
  }
  auto run = [&](scoped_refptr<ConfinedToken> token, bool confined) {
    ChildProcessRequest request;
    request.exe = bash;
    request.command_line =
        L"\"" + bash.value() + L"\" -c \"echo bash-marker\"";
    request.cwd = tmp_.GetPath();
    request.inherit_environment = true;
    request.timeout = base::Seconds(60);
    request.max_output_bytes = 64 * 1024;
    if (confined) {
      request.confinement = Confine(std::move(token));
    }
    return RunChildProcess(request);
  };
  const ChildProcessOutcome open = run(nullptr, /*confined=*/false);
  if (!open.launched || !Contains(Out(open), "bash-marker")) {
    GTEST_SKIP() << "Git bash does not start unconfined here";
  }
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  for (Shape shape : {Shape::kStrict, Shape::kStrictWithUser,
                      Shape::kLowIntegrityOnly, Shape::kFence}) {
    const ChildProcessOutcome outcome =
        run(MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, nullptr,
                      shape),
            /*confined=*/true);
    const bool started = Contains(Out(outcome), "bash-marker");
    Record("git-bash-start", shape, outcome, started);
    if (shape == Shape::kLowIntegrityOnly || shape == Shape::kFence) {
      EXPECT_FALSE(started) << Out(outcome);
    }
  }
}

// A state some other backend made.
class ForeignLaunchState : public ConfinedLaunchState {
 public:
  const char* backend_id() const override { return "other-backend"; }

 private:
  ~ForeignLaunchState() override = default;
};

TEST_F(ConfinedLaunchTest, AStateFromAnotherBackendIsNotLaunched) {
  const base::FilePath dir = MakeDir("scratch");
  ConfinedLaunch launch;
  launch.state = base::MakeRefCounted<ForeignLaunchState>();
  EXPECT_FALSE(ConfinedTokenOf(launch));
  EXPECT_FALSE(CanLaunchConfined(launch));
  ChildProcessRequest request = CmdRequest(dir, L"echo x> ran.txt");
  request.confinement = launch;
  const ChildProcessOutcome outcome = RunChildProcess(request);
  EXPECT_FALSE(outcome.launched);
  EXPECT_EQ(outcome.launch_error_code, kConfinementUnavailableCode);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

TEST_F(ConfinedLaunchTest, ATokenTheRunnerCannotUseFailsTheLaunch) {
  const base::FilePath dir = MakeDir("scratch");
  scoped_refptr<ConfinedToken> token = UnusableToken();
  ASSERT_TRUE(token);
  const ChildProcessOutcome outcome = Run(dir, L"echo x> ran.txt", token);
  EXPECT_FALSE(outcome.launched);
  EXPECT_EQ(outcome.launch_error_code, "LAUNCH_FAILED");
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

TEST_F(ConfinedLaunchTest, AConfinedLaunchWithoutAJobIsRefused) {
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kReadOnly);
  ASSERT_TRUE(token);
  const base::FilePath dir = MakeDir("scratch");
  base::File nul(
      ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    0, nullptr));
  ASSERT_TRUE(nul.IsValid());
  DWORD error = ERROR_SUCCESS;
  base::Process process = LaunchConfinedStdioChild(
      *token, CmdRequest(dir, L"echo x> ran.txt").command_line, dir, {},
      /*inherit_environment=*/true, nul.GetPlatformFile(),
      nul.GetPlatformFile(), nul.GetPlatformFile(), /*job=*/nullptr, &error);
  EXPECT_FALSE(process.IsValid());
  EXPECT_EQ(error, static_cast<DWORD>(ERROR_INVALID_HANDLE));
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

TEST_F(ConfinedLaunchTest, TheConfinedChildDiesWithItsJob) {
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kReadOnly);
  ASSERT_TRUE(token);
  base::win::ScopedHandle job = CreateConfinedChildJob();
  ASSERT_TRUE(job.is_valid());
  base::File nul(
      ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    0, nullptr));
  ASSERT_TRUE(nul.IsValid());
  // `pause` waits on stdin; NUL ends it at once, so wait on a ping instead.
  ChildProcessRequest request = CmdRequest(
      tmp_.GetPath(),
      L"\"" + System32Path("ping.exe").value() + L"\" -n 60 127.0.0.1");
  base::Process process = LaunchConfinedStdioChild(
      *token, request.command_line, request.cwd, request.env,
      /*inherit_environment=*/false, nul.GetPlatformFile(),
      nul.GetPlatformFile(), nul.GetPlatformFile(), job.get());
  ASSERT_TRUE(process.IsValid());
  int code = 0;
  EXPECT_FALSE(process.WaitForExitWithTimeout(base::Milliseconds(300), &code));
  job.Close();
  EXPECT_TRUE(process.WaitForExitWithTimeout(kWait, &code));
}

// The client end of a streaming or pseudoconsole child.
class RecordingClient : public mojom::NexusStreamingProcessClient {
 public:
  void OnLaunched() override { launched = true; }
  void OnStdout(const std::vector<uint8_t>& data) override {
    stdout_text.append(data.begin(), data.end());
  }
  void OnStderr(const std::vector<uint8_t>& data) override {
    stderr_text.append(data.begin(), data.end());
  }
  void OnExit(mojom::ShellExitInfoPtr exit) override {
    exited = std::move(exit);
  }

  bool launched = false;
  std::string stdout_text;
  std::string stderr_text;
  mojom::ShellExitInfoPtr exited;
};

class ConfinedStreamTest : public ConfinedLaunchTest {
 protected:
  void TearDown() override {
    stream_.reset();
    pty_.reset();
    // Lets the posted console close and pipe teardown run.
    RunFor(base::Milliseconds(200));
  }

  void SpawnStream(ChildProcessRequest request) {
    stream_ = std::make_unique<StreamingChildProcess>(
        std::move(request), controller_.BindNewPipeAndPassReceiver(),
        client_receiver_.BindNewPipeAndPassRemote(), base::DoNothing());
    stream_->Start();
  }

  void SpawnPty(ChildProcessRequest request,
                PtyConsoleHostTable table,
                std::vector<EnvOverride> env = {}) {
    request.env = SafeCommandPolicy::BuildFullEnvironment(env);
    pty_ = std::make_unique<PtyChildProcess>(
        std::move(request), 80, 24, std::move(table),
        controller_.BindNewPipeAndPassReceiver(),
        client_receiver_.BindNewPipeAndPassRemote(), base::DoNothing());
    pty_->Start();
  }

  void Write(const std::string& text) {
    controller_->WriteStdin(std::vector<uint8_t>(text.begin(), text.end()));
  }

  void RunFor(base::TimeDelta delay) {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), delay);
    loop.Run();
  }

  bool WaitUntil(base::RepeatingCallback<bool()> condition) {
    const base::TimeTicks deadline = base::TimeTicks::Now() + kWait;
    while (!condition.Run()) {
      if (base::TimeTicks::Now() > deadline) {
        return false;
      }
      RunFor(base::Milliseconds(20));
    }
    return true;
  }

  bool WaitForStdout(const std::string& marker) {
    return WaitUntil(base::BindLambdaForTesting(
        [&] { return Contains(client_.stdout_text, marker); }));
  }

  bool WaitForExit() {
    return WaitUntil(
        base::BindLambdaForTesting([&] { return !!client_.exited; }));
  }

  RecordingClient client_;
  mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver_{
      &client_};
  mojo::Remote<mojom::NexusStreamingProcess> controller_;
  std::unique_ptr<StreamingChildProcess> stream_;
  std::unique_ptr<PtyChildProcess> pty_;
};

TEST_F(ConfinedStreamTest, StreamingChildRunsConfinedWithLiveStdio) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(
      dir,
      L"echo x> created.txt& echo ready& set /p LINE=& "
      L"call echo got-%LINE%& echo to-stderr 1>&2& set /p END=& exit 3");
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  SpawnStream(std::move(request));

  ASSERT_TRUE(WaitForStdout("ready")) << client_.stdout_text;
  EXPECT_TRUE(client_.launched);
  Write("ping\r\n");
  ASSERT_TRUE(WaitForStdout("got-ping")) << client_.stdout_text;
  ASSERT_TRUE(WaitUntil(base::BindLambdaForTesting(
      [&] { return Contains(client_.stderr_text, "to-stderr"); })));
  Write("end\r\n");
  ASSERT_TRUE(WaitForExit());
  EXPECT_EQ(client_.exited->code, 3);
  EXPECT_FALSE(client_.exited->killed);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("created.txt")));
}

TEST_F(ConfinedStreamTest, KillEndsAConfinedStreamingChild) {
  ChildProcessRequest request = CmdRequest(
      tmp_.GetPath(), L"echo ready& \"" + System32Path("ping.exe").value() +
                          L"\" -n 60 127.0.0.1 > NUL");
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  SpawnStream(std::move(request));
  ASSERT_TRUE(WaitForStdout("ready")) << client_.stdout_text;
  controller_->Kill();
  ASSERT_TRUE(WaitForExit());
  EXPECT_TRUE(client_.exited->killed);
}

TEST_F(ConfinedStreamTest, ATokenTheStreamingLaunchCannotUseFailsIt) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(dir, L"echo x> ran.txt");
  request.confinement = Confine(UnusableToken());
  SpawnStream(std::move(request));
  ASSERT_TRUE(WaitForExit());
  EXPECT_TRUE(client_.exited->killed);
  EXPECT_FALSE(client_.launched);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

TEST_F(ConfinedStreamTest, AStreamingLaunchNoBackendPreparedFails) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(dir, L"echo x> ran.txt");
  request.confinement = ConfinedLaunch();
  SpawnStream(std::move(request));
  ASSERT_TRUE(WaitForExit());
  EXPECT_TRUE(client_.exited->killed);
  EXPECT_FALSE(client_.launched);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

// One console host per run: "system" (kernel32) and, when the files are next
// to this binary, "bundled".
class ConfinedPtyTest : public ConfinedStreamTest,
                        public testing::WithParamInterface<const char*> {
 protected:
  void SetUp() override {
    ConfinedStreamTest::SetUp();
    if (std::string(GetParam()) == "bundled") {
      const base::FilePath dll = custom_browser::GetBundledConsoleHostPath();
      if (dll.empty()) {
        GTEST_SKIP() << "no bundled console host next to this binary";
      }
      table_ = PtyConsoleHost::Resolve(dll);
    } else {
      table_ = PtyConsoleHost::Resolve(base::FilePath());
    }
    if (!table_.available()) {
      GTEST_SKIP() << "no pseudoconsole on this host";
    }
  }

  PtyConsoleHostTable table_;
};

TEST_P(ConfinedPtyTest, PseudoconsoleChildRunsConfined) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(
      dir, L"echo x> created.txt& echo confined-pty-marker& exit 5");
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  SpawnPty(std::move(request), table_);
  ASSERT_TRUE(WaitForExit()) << client_.stdout_text;
  EXPECT_TRUE(client_.launched);
  EXPECT_TRUE(Contains(client_.stdout_text, "confined-pty-marker"))
      << client_.stdout_text;
  EXPECT_EQ(client_.exited->code, 5);
  EXPECT_FALSE(client_.exited->killed);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("created.txt")));
}

TEST_P(ConfinedPtyTest, PseudoconsoleChildRunsFenced) {
  const base::FilePath dir = MakeDir("scratch");
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  ChildProcessRequest request =
      CmdRequest(dir, L"echo x> created.txt& echo fenced-pty-marker& exit 6");
  request.confinement = Confine(MakeToken(ConfinementLevel::kWorkspaceWrite,
                                          &workspace, nullptr, Shape::kFence));
  SpawnPty(std::move(request), table_);
  ASSERT_TRUE(WaitForExit()) << client_.stdout_text;
  EXPECT_TRUE(client_.launched);
  EXPECT_TRUE(Contains(client_.stdout_text, "fenced-pty-marker"))
      << client_.stdout_text;
  EXPECT_EQ(client_.exited->code, 6);
  // Unprepared and unlabelled: closed.
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("created.txt")));
}

TEST_P(ConfinedPtyTest, PseudoconsoleChildTakesTypedInput) {
  ChildProcessRequest request = CmdRequest(tmp_.GetPath(), L"rem");
  request.command_line = L"\"" + request.exe.value() + L"\" /d /q";
  request.confinement = Confine(MakeToken(ConfinementLevel::kReadOnly));
  SpawnPty(std::move(request), table_, {{"VELLOC_PTY_TYPED", "37"}});
  Write("echo typed-%VELLOC_PTY_TYPED%-marker\r");
  ASSERT_TRUE(WaitForStdout("typed-37-marker")) << client_.stdout_text;
  Write("exit 4\r");
  ASSERT_TRUE(WaitForExit()) << client_.stdout_text;
  EXPECT_EQ(client_.exited->code, 4);
}

TEST_P(ConfinedPtyTest, ATokenThePseudoconsoleLaunchCannotUseFailsIt) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(dir, L"echo x> ran.txt");
  request.confinement = Confine(UnusableToken());
  SpawnPty(std::move(request), table_);
  ASSERT_TRUE(WaitForExit());
  EXPECT_TRUE(client_.exited->killed);
  EXPECT_FALSE(client_.launched);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

TEST_P(ConfinedPtyTest, APseudoconsoleLaunchNoBackendPreparedFails) {
  const base::FilePath dir = MakeDir("scratch");
  ChildProcessRequest request = CmdRequest(dir, L"echo x> ran.txt");
  request.confinement = ConfinedLaunch();
  SpawnPty(std::move(request), table_);
  ASSERT_TRUE(WaitForExit());
  EXPECT_TRUE(client_.exited->killed);
  EXPECT_FALSE(client_.launched);
  EXPECT_FALSE(base::PathExists(dir.AppendASCII("ran.txt")));
}

INSTANTIATE_TEST_SUITE_P(Hosts,
                         ConfinedPtyTest,
                         testing::Values("system", "bundled"));

}  // namespace
}  // namespace nexus
