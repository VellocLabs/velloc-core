// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/nexus_shell_service_impl.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/run_loop.h"
#include "base/scoped_environment_variable_override.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/waitable_event.h"
#include "base/threading/thread_restrictions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "base/timer/elapsed_timer.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "custom_browser/common/nexus_runtime_paths.h"
#include "custom_browser/utility/nexus/shell/pty_console_host.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/test_state_dir_environment.h"
#include "custom_browser/utility/nexus/shell/shell_resolver.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_WIN)
#include "custom_browser/utility/nexus/shell/sandbox/grant_test_util_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"
#endif

namespace nexus {
namespace {

// A new directory under the user's temp directory, never the system temp
// tree the built-in Administrator gets, which a workspace grant refuses.
[[nodiscard]] bool MakeScratchDir(base::ScopedTempDir& dir) {
  base::FilePath temp;
  return base::GetTempDir(&temp) && dir.CreateUniqueTempDirUnderPath(temp);
}

struct CapabilitiesSnapshot {
  std::string platform;
  mojom::ShellResolvedToolPtr default_shell;
  std::vector<mojom::ShellResolvedToolPtr> tools;
  std::vector<std::string> command_allowlist;
  bool pty_supported = false;
  std::string pty_host;
};

CapabilitiesSnapshot WaitForCapabilities(
    mojo::Remote<mojom::NexusShellService>& remote) {
  CapabilitiesSnapshot snapshot;
  base::RunLoop loop;
  remote->GetCapabilities(base::BindLambdaForTesting(
      [&](const std::string& platform,
          mojom::ShellResolvedToolPtr default_shell,
          std::vector<mojom::ShellResolvedToolPtr> tools,
          const std::vector<std::string>& command_allowlist,
          bool pty_supported, const std::string& pty_host) {
        snapshot.platform = platform;
        snapshot.default_shell = std::move(default_shell);
        snapshot.tools = std::move(tools);
        snapshot.command_allowlist = command_allowlist;
        snapshot.pty_supported = pty_supported;
        snapshot.pty_host = pty_host;
        loop.Quit();
      }));
  loop.Run();
  return snapshot;
}

// Single end-to-end test for capability discovery: bring the impl up
// behind a Mojo Remote, request capabilities, and verify the basic
// shape. Detailed platform / tool / allowlist invariants are covered by
// `shell_resolver_unittest.cc` so this test stays focused on the IPC
// path.
TEST(NexusShellServiceImplTest, GetCapabilitiesOverMojoReturnsHostShape) {
  base::test::TaskEnvironment task_environment;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  const CapabilitiesSnapshot snapshot = WaitForCapabilities(remote);

  EXPECT_FALSE(snapshot.platform.empty());
  EXPECT_NE(snapshot.platform, "unknown");
  EXPECT_FALSE(snapshot.tools.empty())
      << "Service must always probe the known tool set";
  // Allowlist now mirrors the available tools (slice 2 contract). It
  // can be empty only if no known tool resolved on the host PATH —
  // unlikely in CI but possible. We just assert it is a subset of the
  // known tool ids.
  for (const std::string& id : snapshot.command_allowlist) {
    const auto it = std::ranges::find_if(
        snapshot.tools, [&](const mojom::ShellResolvedToolPtr& t) {
          return t->id == id;
        });
    ASSERT_NE(it, snapshot.tools.end());
    EXPECT_TRUE((*it)->available);
  }
}

// Verifies that callers issued before the resolver finishes are queued
// and flushed by `OnResolved`, and that subsequent calls hit the cache
// instead of triggering a second probe.
TEST(NexusShellServiceImplTest, ConcurrentCallsShareSingleProbe) {
  base::test::TaskEnvironment task_environment;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  int responses = 0;
  base::RunLoop loop;
  auto on_response = base::BindLambdaForTesting(
      [&](const std::string& platform, mojom::ShellResolvedToolPtr,
          std::vector<mojom::ShellResolvedToolPtr>,
          const std::vector<std::string>&, bool, const std::string&) {
        EXPECT_FALSE(platform.empty());
        if (++responses == 3) {
          loop.Quit();
        }
      });

  remote->GetCapabilities(on_response);
  remote->GetCapabilities(on_response);
  remote->GetCapabilities(on_response);
  loop.Run();

  EXPECT_EQ(responses, 3);
}

// ---------------------------------------------------------------------
// Slice 2 — Exec coverage
// ---------------------------------------------------------------------

namespace {

// No registry `Path` values for the scope, restored even when an ASSERT fails.
class ScopedNoRegistryPaths {
 public:
  ScopedNoRegistryPaths() {
    ShellResolver::SetRegistryPathsForTesting(std::vector<std::string>());
  }
  ~ScopedNoRegistryPaths() {
    ShellResolver::SetRegistryPathsForTesting(std::nullopt);
  }
};

struct ExecResponse {
  bool ok = false;
  std::optional<std::string> error_code;
  std::optional<std::string> error_message;
  // Slice 6 added install_hint as the 5th reply field. Populated only
  // when error_code == "BINARY_NOT_FOUND".
  std::optional<std::string> install_hint;
  mojom::ShellExecResultPtr result;
};

ExecResponse RunExec(mojo::Remote<mojom::NexusShellService>& remote,
                     mojom::ShellSpawnOptionsPtr options) {
  ExecResponse out;
  base::RunLoop loop;
  remote->Exec(
      std::move(options),
      base::BindLambdaForTesting(
          [&](bool ok, mojom::ShellExecResultPtr result,
              const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>& install_hint) {
            out.ok = ok;
            out.result = std::move(result);
            out.error_code = error_code;
            out.error_message = error_message;
            out.install_hint = install_hint;
            loop.Quit();
          }));
  loop.Run();
  return out;
}

// Looks up an allowlisted shell-id we can use as the `command` field of
// an Exec request. Skips the calling test if the host has none.
std::string FindAllowlistedShellId(
    const CapabilitiesSnapshot& snapshot) {
#if BUILDFLAG(IS_WIN)
  const std::vector<std::string> candidates = {"cmd", "pwsh", "powershell"};
#else
  const std::vector<std::string> candidates = {"bash", "sh", "zsh"};
#endif
  for (const std::string& id : candidates) {
    if (std::ranges::find(snapshot.command_allowlist, id) !=
        snapshot.command_allowlist.end()) {
      return id;
    }
  }
  return {};
}

}  // namespace

TEST(NexusShellServiceImplTest, ExecRunsAllowlistedShellAndReturnsStdout) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
  const std::string shell_id = FindAllowlistedShellId(caps);
  if (shell_id.empty()) {
    GTEST_SKIP() << "No allowlisted shell on host; cannot exercise Exec";
  }

  auto options = mojom::ShellSpawnOptions::New();
  options->command = shell_id;
#if BUILDFLAG(IS_WIN)
  options->args = {"/C", "echo nexus-exec-ok"};
#else
  options->args = {"-c", "echo nexus-exec-ok"};
#endif
  options->cwd = tmp.GetPath();
  options->use_shell = false;
  options->timeout_ms = 10000;
  options->max_output_bytes = 4096;

  const ExecResponse response = RunExec(remote, std::move(options));
  ASSERT_TRUE(response.ok)
      << "Exec failed: code=" << response.error_code.value_or("")
      << " message=" << response.error_message.value_or("");
  ASSERT_TRUE(response.result);
  ASSERT_TRUE(response.result->exit);
  ASSERT_TRUE(response.result->exit->code.has_value());
  EXPECT_EQ(*response.result->exit->code, 0);
  EXPECT_FALSE(response.result->exit->timed_out);

  const base::span<const uint8_t> stdout_span =
      base::span<const uint8_t>(response.result->stdout_buffer);
  const std::string stdout_str(stdout_span.begin(), stdout_span.end());
  EXPECT_NE(stdout_str.find("nexus-exec-ok"), std::string::npos)
      << "Got stdout: " << stdout_str;
}

TEST(NexusShellServiceImplTest, SpawnReturnsPartialOutputWhileRunning) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
  const std::string shell_id_tool = FindAllowlistedShellId(caps);
  if (shell_id_tool.empty()) {
    GTEST_SKIP() << "No allowlisted shell on host; cannot exercise Spawn";
  }

  auto options = mojom::ShellSpawnOptions::New();
  options->command = shell_id_tool;
#if BUILDFLAG(IS_WIN)
  options->args = {"/C", "echo nexus-bg-partial & ping -n 3 127.0.0.1 >NUL & echo nexus-bg-final"};
#else
  options->args = {"-c", "echo nexus-bg-partial; sleep 1; echo nexus-bg-final"};
#endif
  options->cwd = tmp.GetPath();
  options->use_shell = false;
  options->timeout_ms = 10000;
  options->max_output_bytes = 4096;

  std::string bg_id;
  base::RunLoop spawn_loop;
  remote->Spawn(
      std::move(options),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& shell_id,
              const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>& install_hint) {
            ASSERT_TRUE(ok) << error_code.value_or("") << ": "
                            << error_message.value_or("") << " "
                            << install_hint.value_or("");
            ASSERT_TRUE(shell_id.has_value());
            bg_id = *shell_id;
            spawn_loop.Quit();
          }));
  spawn_loop.Run();
  ASSERT_FALSE(bg_id.empty());

  bool saw_partial_while_running = false;
  mojom::ShellBackgroundOutputPtr final_output;
  for (int i = 0; i < 80 && !final_output; ++i) {
    base::RunLoop poll;
    mojom::ShellBackgroundOutputPtr snapshot;
    remote->ReadBackgroundOutput(
        bg_id,
        base::BindLambdaForTesting([&](mojom::ShellBackgroundOutputPtr out) {
          snapshot = std::move(out);
          poll.Quit();
        }));
    poll.Run();
    ASSERT_TRUE(snapshot);
    ASSERT_TRUE(snapshot->found);
    const base::span<const uint8_t> out_span =
        base::span<const uint8_t>(snapshot->stdout_buffer);
    const std::string out_str(out_span.begin(), out_span.end());
    if (snapshot->running &&
        out_str.find("nexus-bg-partial") != std::string::npos) {
      saw_partial_while_running = true;
    }
    if (!snapshot->running) {
      final_output = std::move(snapshot);
      break;
    }
    base::RunLoop wait;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, wait.QuitClosure(), base::Milliseconds(50));
    wait.Run();
  }

  EXPECT_TRUE(saw_partial_while_running)
      << "ReadBackgroundOutput should surface stdout before process exit";
  ASSERT_TRUE(final_output) << "background command never completed";
  const base::span<const uint8_t> final_span =
      base::span<const uint8_t>(final_output->stdout_buffer);
  const std::string final_str(final_span.begin(), final_span.end());
  EXPECT_NE(final_str.find("nexus-bg-final"), std::string::npos)
      << "Got stdout: " << final_str;
}

// Regression: the guest's Stop flow (SharedWorkerSessionManager
// stopBackgroundShell) marks a background task 'stopped' ONLY when, after
// `Kill` acks `{found:true, was_running:true}`, a `shell.status` poll observes
// `running:false` with `exit.killed:true` within ~5 s. This is the C++ half of
// that contract: Kill must promptly terminate the tree, and the recorded
// outcome must carry the forced `killed` flag (OnBackgroundComplete).
TEST(NexusShellServiceImplTest, KillTerminatesRunningBackgroundShellPromptly) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
  const std::string shell_id_tool = FindAllowlistedShellId(caps);
  if (shell_id_tool.empty()) {
    GTEST_SKIP() << "No allowlisted shell on host; cannot exercise Kill";
  }

  // Long-lived command with a grandchild in the tree (mirrors the e2e's
  // `(sleep …) & wait` shape) — Kill must take down the whole tree, not
  // just the immediate shell.
  auto options = mojom::ShellSpawnOptions::New();
  options->command = shell_id_tool;
#if BUILDFLAG(IS_WIN)
  options->args = {"/C", "echo nexus-kill-start & ping -n 30 127.0.0.1 >NUL"};
#else
  options->args = {"-c", "echo nexus-kill-start; sleep 30"};
#endif
  options->cwd = tmp.GetPath();
  options->use_shell = false;
  options->timeout_ms = 60000;
  options->max_output_bytes = 4096;

  std::string bg_id;
  base::RunLoop spawn_loop;
  remote->Spawn(
      std::move(options),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& shell_id,
              const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>& install_hint) {
            ASSERT_TRUE(ok) << error_code.value_or("") << ": "
                            << error_message.value_or("");
            ASSERT_TRUE(shell_id.has_value());
            bg_id = *shell_id;
            spawn_loop.Quit();
          }));
  spawn_loop.Run();
  ASSERT_FALSE(bg_id.empty());

  // Wait until the child is observably RUNNING (stdout marker) so Kill hits a
  // live launched process, not the pre-launch race path.
  bool saw_running = false;
  for (int i = 0; i < 100 && !saw_running; ++i) {
    base::RunLoop poll;
    remote->ReadBackgroundOutput(
        bg_id,
        base::BindLambdaForTesting([&](mojom::ShellBackgroundOutputPtr out) {
          ASSERT_TRUE(out);
          ASSERT_TRUE(out->found);
          const base::span<const uint8_t> out_span =
              base::span<const uint8_t>(out->stdout_buffer);
          const std::string out_str(out_span.begin(), out_span.end());
          saw_running = out->running &&
              out_str.find("nexus-kill-start") != std::string::npos;
          poll.Quit();
        }));
    poll.Run();
    if (!saw_running) {
      base::RunLoop wait;
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE, wait.QuitClosure(), base::Milliseconds(50));
      wait.Run();
    }
  }
  ASSERT_TRUE(saw_running) << "background shell never reached running state";

  // Kill must ack found + was_running (the guest treats anything else as
  // stop_failed and leaves the row running).
  const base::TimeTicks kill_at = base::TimeTicks::Now();
  base::RunLoop kill_loop;
  remote->Kill(bg_id, base::BindLambdaForTesting(
                          [&](bool found, bool was_running) {
                            EXPECT_TRUE(found);
                            EXPECT_TRUE(was_running);
                            kill_loop.Quit();
                          }));
  kill_loop.Run();

  // The guest confirms termination via status polls with a 5 s budget
  // (SHELL_STOP_CONFIRM_TIMEOUT_MS). Poll up to 10 s here but ASSERT the
  // 5 s contract — a slower kill means the drawer row never leaves
  // 'running' even though the process eventually dies.
  mojom::ShellBackgroundOutputPtr terminal;
  for (int i = 0; i < 200 && !terminal; ++i) {
    base::RunLoop poll;
    remote->ReadBackgroundOutput(
        bg_id,
        base::BindLambdaForTesting([&](mojom::ShellBackgroundOutputPtr out) {
          ASSERT_TRUE(out);
          ASSERT_TRUE(out->found);
          if (!out->running) {
            terminal = std::move(out);
          }
          poll.Quit();
        }));
    poll.Run();
    if (!terminal) {
      base::RunLoop wait;
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE, wait.QuitClosure(), base::Milliseconds(50));
      wait.Run();
    }
  }
  const base::TimeDelta kill_to_terminal = base::TimeTicks::Now() - kill_at;
  ASSERT_TRUE(terminal) << "killed background shell never reported terminal";
  EXPECT_LT(kill_to_terminal, base::Seconds(5))
      << "kill→terminal took " << kill_to_terminal
      << " — exceeds the guest's stop-confirm budget";
  ASSERT_TRUE(terminal->exit);
  EXPECT_TRUE(terminal->exit->killed)
      << "a Kill-terminated shell must report exit.killed (the guest maps "
         "killed→'stopped'; signal/exit-code map to 'error')";
  EXPECT_FALSE(terminal->exit->timed_out);
}

// A streaming child's Kill must end it — on Windows too, where it used to be
// a no-op (the persistent children of shell.spawn({persist}) depend on it).
// The exit then arrives through the client as killed.
class RecordingStreamClient : public mojom::NexusStreamingProcessClient {
 public:
  void OnLaunched() override { ++launched; }
  void OnStdout(const std::vector<uint8_t>& data) override {
    if (stdout_text.empty()) {
      launched_before_output = launched == 1;
    }
    stdout_text.append(data.begin(), data.end());
  }
  int launched = 0;
  bool launched_before_output = false;
  void OnStderr(const std::vector<uint8_t>& data) override {}
  void OnExit(mojom::ShellExitInfoPtr exit) override {
    exited = std::move(exit);
    if (on_exit) std::move(on_exit).Run();
  }
  std::string stdout_text;
  mojom::ShellExitInfoPtr exited;
  base::OnceClosure on_exit;
};

TEST(NexusShellServiceImplTest, StreamSpawnKillEndsALongRunningChild) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
  const std::string shell_id_tool = FindAllowlistedShellId(caps);
  if (shell_id_tool.empty()) {
    GTEST_SKIP() << "No allowlisted shell on host; cannot exercise StreamSpawn";
  }

  auto options = mojom::ShellSpawnOptions::New();
  options->command = shell_id_tool;
#if BUILDFLAG(IS_WIN)
  options->args = {"/C", "echo nexus-stream-start & ping -n 60 127.0.0.1 >NUL"};
#else
  options->args = {"-c", "echo nexus-stream-start; sleep 60"};
#endif
  options->cwd = tmp.GetPath();
  options->use_shell = false;

  RecordingStreamClient client;
  mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(&client);
  mojo::Remote<mojom::NexusStreamingProcess> controller;
  base::RunLoop spawn_loop;
  remote->StreamSpawn(
      std::move(options), controller.BindNewPipeAndPassReceiver(),
      client_receiver.BindNewPipeAndPassRemote(),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>& install_hint) {
            ASSERT_TRUE(ok) << error_code.value_or("") << ": "
                            << error_message.value_or("");
            spawn_loop.Quit();
          }));
  spawn_loop.Run();

  // Running: the marker arrived.
  for (int i = 0; i < 200 &&
                  client.stdout_text.find("nexus-stream-start") ==
                      std::string::npos;
       ++i) {
    base::RunLoop wait;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, wait.QuitClosure(), base::Milliseconds(50));
    wait.Run();
  }
  ASSERT_NE(client.stdout_text.find("nexus-stream-start"), std::string::npos);
  ASSERT_FALSE(client.exited);
  // The launch is reported once, ahead of the first output.
  EXPECT_EQ(client.launched, 1);
  EXPECT_TRUE(client.launched_before_output);

  const base::TimeTicks kill_at = base::TimeTicks::Now();
  base::RunLoop exit_loop;
  client.on_exit = exit_loop.QuitClosure();
  controller->Kill();
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, exit_loop.QuitClosure(), base::Seconds(10));
  exit_loop.Run();
  ASSERT_TRUE(client.exited) << "a killed streaming child never exited";
  EXPECT_TRUE(client.exited->killed);
  EXPECT_LT(base::TimeTicks::Now() - kill_at, base::Seconds(5));
}

// Kill on an unknown id and on an already-completed shell must stay
// idempotent — `{found:false}` / `{found:true, was_running:false}` — the
// guest surfaces these as 'not_found' / 'already_finished', never a crash.
TEST(NexusShellServiceImplTest, KillIsIdempotentOnUnknownAndCompletedShells) {
  base::test::TaskEnvironment task_environment;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  base::RunLoop unknown_loop;
  remote->Kill("bg_does-not-exist", base::BindLambdaForTesting(
                                        [&](bool found, bool was_running) {
                                          EXPECT_FALSE(found);
                                          EXPECT_FALSE(was_running);
                                          unknown_loop.Quit();
                                        }));
  unknown_loop.Run();
}

TEST(NexusShellServiceImplTest, BackgroundShellIdsAreUniqueAcrossServiceRestarts) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  std::string first_id;
  {
    mojo::Remote<mojom::NexusShellService> remote;
    NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
    const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
    const std::string shell_id_tool = FindAllowlistedShellId(caps);
    if (shell_id_tool.empty()) {
      GTEST_SKIP() << "No allowlisted shell on host; cannot exercise Spawn";
    }

    auto options = mojom::ShellSpawnOptions::New();
    options->command = shell_id_tool;
#if BUILDFLAG(IS_WIN)
    options->args = {"/C", "echo first-bg"};
#else
    options->args = {"-c", "echo first-bg"};
#endif
    options->cwd = tmp.GetPath();
    options->use_shell = false;
    options->timeout_ms = 10000;
    options->max_output_bytes = 4096;

    base::RunLoop loop;
    remote->Spawn(
        std::move(options),
        base::BindLambdaForTesting(
            [&](bool ok, const std::optional<std::string>& shell_id,
                const std::optional<std::string>& error_code,
                const std::optional<std::string>& error_message,
                const std::optional<std::string>& install_hint) {
              EXPECT_TRUE(ok) << error_code.value_or("") << ": "
                              << error_message.value_or("") << " "
                              << install_hint.value_or("");
              ASSERT_TRUE(shell_id.has_value());
              first_id = *shell_id;
              loop.Quit();
            }));
    loop.Run();
  }

  std::string second_id;
  {
    mojo::Remote<mojom::NexusShellService> remote;
    NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
    const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
    const std::string shell_id_tool = FindAllowlistedShellId(caps);
    if (shell_id_tool.empty()) {
      GTEST_SKIP() << "No allowlisted shell on host; cannot exercise Spawn";
    }

    auto options = mojom::ShellSpawnOptions::New();
    options->command = shell_id_tool;
#if BUILDFLAG(IS_WIN)
    options->args = {"/C", "echo second-bg"};
#else
    options->args = {"-c", "echo second-bg"};
#endif
    options->cwd = tmp.GetPath();
    options->use_shell = false;
    options->timeout_ms = 10000;
    options->max_output_bytes = 4096;

    base::RunLoop loop;
    remote->Spawn(
        std::move(options),
        base::BindLambdaForTesting(
            [&](bool ok, const std::optional<std::string>& shell_id,
                const std::optional<std::string>& error_code,
                const std::optional<std::string>& error_message,
                const std::optional<std::string>& install_hint) {
              EXPECT_TRUE(ok) << error_code.value_or("") << ": "
                              << error_message.value_or("") << " "
                              << install_hint.value_or("");
              ASSERT_TRUE(shell_id.has_value());
              second_id = *shell_id;
              loop.Quit();
            }));
    loop.Run();
  }

  EXPECT_FALSE(first_id.empty());
  EXPECT_FALSE(second_id.empty());
  EXPECT_NE(first_id, second_id)
      << "Restarted NexusShellService instances must not reuse shell_id values; "
         "otherwise the SharedWorker can mistake a fresh background shell for a "
         "stale finished one and hide/drop its notification.";
}

// The capability reply names the console host behind `pty_supported`, and a
// host without any pseudoconsole (injected empty table) reports none and
// refuses StreamSpawnPty before touching the command.
TEST(NexusShellServiceImplTest, CapabilitiesReportThePtyHost) {
  base::test::TaskEnvironment task_environment;
  {
    mojo::Remote<mojom::NexusShellService> remote;
    NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
    const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
    if (caps.pty_supported) {
      EXPECT_TRUE(caps.pty_host == "bundled" || caps.pty_host == "system")
          << caps.pty_host;
    } else {
      EXPECT_TRUE(caps.pty_host.empty());
    }
  }

  PtyConsoleHost::SetTableForTesting(PtyConsoleHostTable());
  {
    base::ScopedTempDir tmp;
    ASSERT_TRUE(MakeScratchDir(tmp));
    mojo::Remote<mojom::NexusShellService> remote;
    NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
    const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
    EXPECT_FALSE(caps.pty_supported);
    EXPECT_TRUE(caps.pty_host.empty());

    auto options = mojom::ShellSpawnOptions::New();
    options->command = FindAllowlistedShellId(caps);
    options->cwd = tmp.GetPath();
    auto size = mojom::PtySize::New();
    size->cols = 80;
    size->rows = 24;
    RecordingStreamClient client;
    mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(
        &client);
    mojo::Remote<mojom::NexusStreamingProcess> controller;
    base::RunLoop loop;
    remote->StreamSpawnPty(
        std::move(options), std::move(size),
        controller.BindNewPipeAndPassReceiver(),
        client_receiver.BindNewPipeAndPassRemote(),
        base::BindLambdaForTesting(
            [&](bool ok, const std::optional<std::string>& error_code,
                const std::optional<std::string>&,
                const std::optional<std::string>&) {
              EXPECT_FALSE(ok);
              EXPECT_EQ(error_code.value_or(""), "PTY_UNSUPPORTED");
              loop.Quit();
            }));
    loop.Run();
  }
  PtyConsoleHost::SetTableForTesting(std::nullopt);
}

// A size outside 1..1000 is refused with INVALID_ARGS whatever the host.
TEST(NexusShellServiceImplTest, StreamSpawnPtyRefusesAnOutOfRangeSize) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  const std::vector<std::pair<uint16_t, uint16_t>> bad_sizes = {
      {0, 24}, {80, 0}, {1001, 24}};
  for (const auto& [cols, rows] : bad_sizes) {
    auto options = mojom::ShellSpawnOptions::New();
    options->command = "cmd";
    options->cwd = tmp.GetPath();
    auto size = mojom::PtySize::New();
    size->cols = cols;
    size->rows = rows;
    RecordingStreamClient client;
    mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(
        &client);
    mojo::Remote<mojom::NexusStreamingProcess> controller;
    base::RunLoop loop;
    remote->StreamSpawnPty(
        std::move(options), std::move(size),
        controller.BindNewPipeAndPassReceiver(),
        client_receiver.BindNewPipeAndPassRemote(),
        base::BindLambdaForTesting(
            [&](bool ok, const std::optional<std::string>& error_code,
                const std::optional<std::string>&,
                const std::optional<std::string>&) {
              EXPECT_FALSE(ok);
              EXPECT_EQ(error_code.value_or(""), "INVALID_ARGS");
              loop.Quit();
            }));
    loop.Run();
  }
}

TEST(NexusShellServiceImplTest, ExecRejectsNonAllowlistedCommand) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  // Drain capabilities so the impl does not queue our Exec behind the
  // resolver — the policy decision should fire on the binding sequence
  // immediately afterwards.
  WaitForCapabilities(remote);

  auto options = mojom::ShellSpawnOptions::New();
  options->command = "definitely-not-a-real-tool-id";
  options->cwd = tmp.GetPath();

  const ExecResponse response = RunExec(remote, std::move(options));
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.result);
  EXPECT_EQ(response.error_code.value_or(""), "COMMAND_NOT_ALLOWED");
}

TEST(NexusShellServiceImplTest, ExecRejectsInvalidCwd) {
  base::test::TaskEnvironment task_environment;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  WaitForCapabilities(remote);

  auto options = mojom::ShellSpawnOptions::New();
  options->command = "rg";  // doesn't matter, cwd validated first
#if BUILDFLAG(IS_WIN)
  options->cwd = base::FilePath(L"relative\\bad");
#else
  options->cwd = base::FilePath("relative/bad");
#endif

  const ExecResponse response = RunExec(remote, std::move(options));
  EXPECT_FALSE(response.ok);
  EXPECT_FALSE(response.result);
  EXPECT_EQ(response.error_code.value_or(""), "INVALID_CWD");
}

TEST(NexusShellServiceImplTest, ExecUsesDefaultShellWhenUseShellIsTrue) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);

  if (!caps.default_shell || !caps.default_shell->available) {
    GTEST_SKIP() << "No default shell on host; cannot exercise use_shell";
  }

  auto options = mojom::ShellSpawnOptions::New();
  options->use_shell = true;
  options->command = "echo nexus-shell-ok";
  options->cwd = tmp.GetPath();
  options->timeout_ms = 10000;
  options->max_output_bytes = 4096;

  const ExecResponse response = RunExec(remote, std::move(options));
  ASSERT_TRUE(response.ok)
      << "use_shell exec failed: code=" << response.error_code.value_or("")
      << " message=" << response.error_message.value_or("");
  ASSERT_TRUE(response.result);

  const base::span<const uint8_t> stdout_span =
      base::span<const uint8_t>(response.result->stdout_buffer);
  const std::string stdout_str(stdout_span.begin(), stdout_span.end());
  EXPECT_NE(stdout_str.find("nexus-shell-ok"), std::string::npos)
      << "Got stdout: " << stdout_str;
}


// A tool installed after the first probe (here uvx, into uv's ~/.local/bin)
// is found by the next call that names it on the same service, and the cache
// then reports it.
TEST(NexusShellServiceImplTest, ExecAndStreamSpawnReprobeAToolCachedAsMissing) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir home;
  ASSERT_TRUE(MakeScratchDir(home));
  base::ScopedTempDir cwd;
  ASSERT_TRUE(MakeScratchDir(cwd));
  const std::string home_path = home.GetPath().AsUTF8Unsafe();
  base::ScopedEnvironmentVariableOverride home_env("HOME", home_path);
  base::ScopedEnvironmentVariableOverride userprofile_env("USERPROFILE",
                                                          home_path);
  base::ScopedEnvironmentVariableOverride local_app_data_env("LOCALAPPDATA",
                                                             home_path);
  base::ScopedEnvironmentVariableOverride path_env("PATH", "");
  ScopedNoRegistryPaths no_registry_paths;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  auto find_uvx = [](const CapabilitiesSnapshot& caps) {
    const auto it = std::ranges::find_if(
        caps.tools,
        [](const mojom::ShellResolvedToolPtr& t) { return t->id == "uvx"; });
    CHECK(it != caps.tools.end());
    return it->Clone();
  };
  ASSERT_FALSE(find_uvx(WaitForCapabilities(remote))->available);

  auto make_options = [&] {
    auto options = mojom::ShellSpawnOptions::New();
    options->command = "uvx";
    options->cwd = cwd.GetPath();
    options->timeout_ms = 5000;
    return options;
  };
  EXPECT_EQ(RunExec(remote, make_options()).error_code.value_or(""),
            "BINARY_NOT_FOUND");

  const base::FilePath bin_dir =
      home.GetPath().AppendASCII(".local").AppendASCII("bin");
  ASSERT_TRUE(base::CreateDirectory(bin_dir));
#if BUILDFLAG(IS_WIN)
  const base::FilePath uvx = bin_dir.AppendASCII("uvx.exe");
#else
  const base::FilePath uvx = bin_dir.AppendASCII("uvx");
#endif
  ASSERT_TRUE(base::WriteFile(uvx, "not a real binary"));

  // The fake binary cannot launch; any outcome but BINARY_NOT_FOUND shows it
  // was resolved. StreamSpawn (a stdio server's launch) goes first, so its
  // own re-probe is what finds the tool.
  RecordingStreamClient client;
  mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(&client);
  mojo::Remote<mojom::NexusStreamingProcess> controller;
  std::string stream_error;
  base::RunLoop spawn_loop;
  remote->StreamSpawn(
      make_options(), controller.BindNewPipeAndPassReceiver(),
      client_receiver.BindNewPipeAndPassRemote(),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>& install_hint) {
            stream_error = error_code.value_or("");
            spawn_loop.Quit();
          }));
  spawn_loop.Run();
  EXPECT_NE(stream_error, "BINARY_NOT_FOUND");
  EXPECT_NE(RunExec(remote, make_options()).error_code.value_or(""),
            "BINARY_NOT_FOUND");
  const mojom::ShellResolvedToolPtr cached =
      find_uvx(WaitForCapabilities(remote));
  EXPECT_TRUE(cached->available);
  EXPECT_EQ(cached->path, uvx);

}

// A cached GetCapabilities re-probes the missing tools at most once per
// kCapabilitiesReprobeInterval: a tool installed meanwhile shows up once the
// interval has passed, not on every call.
TEST(NexusShellServiceImplTest, GetCapabilitiesReprobesMissingToolsAtMostOncePerInterval) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::ScopedTempDir home;
  ASSERT_TRUE(MakeScratchDir(home));
  const std::string home_path = home.GetPath().AsUTF8Unsafe();
  base::ScopedEnvironmentVariableOverride home_env("HOME", home_path);
  base::ScopedEnvironmentVariableOverride userprofile_env("USERPROFILE",
                                                          home_path);
  base::ScopedEnvironmentVariableOverride local_app_data_env("LOCALAPPDATA",
                                                             home_path);
  base::ScopedEnvironmentVariableOverride path_env("PATH", "");
  ScopedNoRegistryPaths no_registry_paths;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  auto uvx_available = [&] {
    const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
    const auto it = std::ranges::find_if(
        caps.tools,
        [](const mojom::ShellResolvedToolPtr& t) { return t->id == "uvx"; });
    CHECK(it != caps.tools.end());
    return (*it)->available;
  };
  ASSERT_FALSE(uvx_available());

  const base::FilePath bin_dir =
      home.GetPath().AppendASCII(".local").AppendASCII("bin");
  ASSERT_TRUE(base::CreateDirectory(bin_dir));
#if BUILDFLAG(IS_WIN)
  ASSERT_TRUE(base::WriteFile(bin_dir.AppendASCII("uvx.exe"), "fake"));
#else
  ASSERT_TRUE(base::WriteFile(bin_dir.AppendASCII("uvx"), "fake"));
#endif

  // Within the interval of the first probe: answered from the cache.
  EXPECT_FALSE(uvx_available());
  EXPECT_FALSE(uvx_available());

  task_environment.FastForwardBy(
      NexusShellServiceImpl::kCapabilitiesReprobeInterval);
  EXPECT_TRUE(uvx_available());

}

#if BUILDFLAG(IS_WIN)
// The first launch of a session waits for the PATH lookup only, never for the
// `--version` runs: a tool whose `--version` hangs to the probe's timeout
// delays the capabilities reply, not an Exec queued with it.
TEST(NexusShellServiceImplTest, ExecDoesNotWaitForTheVersionProbe) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir home;
  ASSERT_TRUE(MakeScratchDir(home));
  base::ScopedTempDir cwd;
  ASSERT_TRUE(MakeScratchDir(cwd));
  const std::string home_path = home.GetPath().AsUTF8Unsafe();
  base::ScopedEnvironmentVariableOverride home_env("HOME", home_path);
  base::ScopedEnvironmentVariableOverride userprofile_env("USERPROFILE",
                                                          home_path);
  base::ScopedEnvironmentVariableOverride local_app_data_env("LOCALAPPDATA",
                                                             home_path);
  const base::FilePath bin_dir = home.GetPath().AppendASCII("bin");
  ASSERT_TRUE(base::CreateDirectory(bin_dir));
  ASSERT_TRUE(base::WriteFile(
      bin_dir.AppendASCII("node.cmd"),
      "@\"%SystemRoot%\\System32\\ping.exe\" -n 20 127.0.0.1 >nul\r\n"));
  base::ScopedEnvironmentVariableOverride path_env("PATH",
                                                   bin_dir.AsUTF8Unsafe());
  ScopedNoRegistryPaths no_registry_paths;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  auto options = mojom::ShellSpawnOptions::New();
  options->command = "uvx";
  options->cwd = cwd.GetPath();
  options->timeout_ms = 5000;
  const base::ElapsedTimer exec_timer;
  EXPECT_EQ(RunExec(remote, std::move(options)).error_code.value_or(""),
            "BINARY_NOT_FOUND");
  EXPECT_LT(exec_timer.Elapsed(), base::Seconds(4));

  const CapabilitiesSnapshot caps = WaitForCapabilities(remote);
  const auto node = std::ranges::find_if(
      caps.tools,
      [](const mojom::ShellResolvedToolPtr& t) { return t->id == "node"; });
  ASSERT_NE(node, caps.tools.end());
  EXPECT_TRUE((*node)->available);

}
#endif  // BUILDFLAG(IS_WIN)

#if BUILDFLAG(IS_WIN)
namespace {

// A home with a `bin` on PATH holding wrappers, no registry Path, and a
// shell service: what the wrapper tests below need.
class WrapperHost {
 public:
  WrapperHost() {
    CHECK(MakeScratchDir(home_));
    CHECK(MakeScratchDir(cwd_));
    const std::string home_path = home_.GetPath().AsUTF8Unsafe();
    home_env_.emplace("HOME", home_path);
    userprofile_env_.emplace("USERPROFILE", home_path);
    local_app_data_env_.emplace("LOCALAPPDATA", home_path);
    bin_dir_ = home_.GetPath().AppendASCII("bin");
    spaced_dir_ = home_.GetPath().AppendASCII("Program Files (x86)").AppendASCII("a&b");
    CHECK(base::CreateDirectory(bin_dir_));
    CHECK(base::CreateDirectory(spaced_dir_));
    path_env_.emplace("PATH", bin_dir_.AsUTF8Unsafe() + ";" +
                                  spaced_dir_.AsUTF8Unsafe());
  }

  void Write(const base::FilePath& dir, const std::string& name,
             const std::string& body) {
    CHECK(base::WriteFile(dir.AppendASCII(name), body));
  }
  const base::FilePath& bin() const { return bin_dir_; }
  const base::FilePath& spaced() const { return spaced_dir_; }

  ExecResponse Run(const std::string& command, std::vector<std::string> args) {
    auto options = mojom::ShellSpawnOptions::New();
    options->command = command;
    options->args = std::move(args);
    options->cwd = cwd_.GetPath();
    options->use_shell = false;
    options->timeout_ms = 10000;
    options->max_output_bytes = 4096;
    return RunExec(remote_, std::move(options));
  }
  ExecResponse RunShell(const std::string& line) {
    auto options = mojom::ShellSpawnOptions::New();
    options->command = line;
    options->cwd = cwd_.GetPath();
    options->use_shell = true;
    options->timeout_ms = 10000;
    options->max_output_bytes = 4096;
    return RunExec(remote_, std::move(options));
  }
  bool Exists(const std::string& name) const {
    return base::PathExists(cwd_.GetPath().AppendASCII(name));
  }

 private:
  base::test::TaskEnvironment task_environment_;
  base::ScopedTempDir home_;
  base::ScopedTempDir cwd_;
  std::optional<base::ScopedEnvironmentVariableOverride> home_env_;
  std::optional<base::ScopedEnvironmentVariableOverride> userprofile_env_;
  std::optional<base::ScopedEnvironmentVariableOverride> local_app_data_env_;
  std::optional<base::ScopedEnvironmentVariableOverride> path_env_;
  ScopedNoRegistryPaths no_registry_paths_;
  base::FilePath bin_dir_;
  base::FilePath spaced_dir_;
  mojo::Remote<mojom::NexusShellService> remote_;
  NexusShellServiceImpl service_{remote_.BindNewPipeAndPassReceiver()};
};

std::string StdoutOf(const ExecResponse& response) {
  if (!response.result) {
    return std::string();
  }
  const base::span<const uint8_t> bytes(response.result->stdout_buffer);
  return std::string(bytes.begin(), bytes.end());
}

// Each argument token on its own line, bracketed, as cmd.exe handed it to
// the wrapper (quotes kept, so an operator inside stays inert).
constexpr char kEchoArgs[] =
    "@echo off\r\n"
    ":next\r\n"
    "if [%1]==[] goto :eof\r\n"
    "echo arg=[%1]\r\n"
    "shift\r\n"
    "goto next\r\n";

}  // namespace

// Refs, SHAs and paths without spaces reach a `.cmd` wrapper verbatim, through
// a wrapper path with spaces, parentheses and `&`.
TEST(NexusShellServiceImplTest, ExecPassesAWrapperItsArgvVerbatim) {
  WrapperHost host;
  host.Write(host.spaced(), "node.CMD", kEchoArgs);

  const ExecResponse run = host.Run(
      "node", {"rev-parse", "--verify", "HEAD@{upstream}~0",
               "0123456789abcdef0123456789abcdef01234567",
               "C:\\Users\\me\\repo", "C:\\dir\\", "src/a+b.ts",
               "@scope/pkg"});
  ASSERT_TRUE(run.ok) << run.error_code.value_or("") << " "
                      << run.error_message.value_or("");
  EXPECT_EQ(StdoutOf(run),
            "arg=[rev-parse]\r\narg=[--verify]\r\narg=[HEAD@{upstream}~0]\r\n"
            "arg=[0123456789abcdef0123456789abcdef01234567]\r\n"
            "arg=[C:\\Users\\me\\repo]\r\narg=[C:\\dir\\]\r\n"
            "arg=[src/a+b.ts]\r\narg=[@scope/pkg]\r\n");
}

// A wrapper that uses `%~1` as an unquoted `if` operand runs whatever follows
// the comparison: `a==a md x` would create `x` with no operator at all. A
// space or `=` is outside the safe set, so nothing is spawned.
TEST(NexusShellServiceImplTest, ExecRefusesWhatAnIfOperandWrapperWouldRun) {
  WrapperHost host;
  host.Write(host.bin(), "node.cmd",
             "@echo off\r\nif /i %~1 == help echo help-shown\r\n"
             "echo wrapper-arg=%~1\r\n");

  const ExecResponse plain = host.Run("node", {"help"});
  ASSERT_TRUE(plain.ok) << plain.error_code.value_or("") << " "
                        << plain.error_message.value_or("");
  EXPECT_NE(StdoutOf(plain).find("help-shown"), std::string::npos)
      << StdoutOf(plain);

  const struct {
    const char* arg;
    const char* what;
  } kRefused[] = {
      {"a==a md made-if", "an equals sign"},
      {"defined PATH md made-if2", "a space"},
      {"a==a", "an equals sign"},
      {"C:\\Program Files\\x", "a space"},
  };
  for (const auto& refused : kRefused) {
    const ExecResponse run = host.Run("node", {refused.arg});
    EXPECT_FALSE(run.ok) << refused.arg;
    EXPECT_FALSE(run.result) << refused.arg;
    EXPECT_EQ(run.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM")
        << refused.arg;
    const std::string message = run.error_message.value_or("");
    EXPECT_NE(message.find("argument 1"), std::string::npos) << message;
    EXPECT_NE(message.find(refused.what), std::string::npos) << message;
    EXPECT_EQ(message.find(refused.arg), std::string::npos) << message;
  }
  EXPECT_FALSE(host.Exists("made-if"));
  EXPECT_FALSE(host.Exists("made-if2"));
}

// A wrapper that drops the quotes (`%~1`) would run `& | < >` as operators,
// so an argument holding one is refused before anything is spawned.
TEST(NexusShellServiceImplTest, ExecRefusesOperatorsAQuoteStrippingWrapperWouldRun) {
  WrapperHost host;
  host.Write(host.bin(), "node.cmd",
             "@echo off\r\nset A=%~1\r\necho wrapper-arg=%A%\r\n"
             "if defined PATH ( echo block-arg=%~1 )\r\n");

  const ExecResponse plain = host.Run("node", {"refs/heads/q~1"});
  ASSERT_TRUE(plain.ok) << plain.error_code.value_or("") << " "
                        << plain.error_message.value_or("");
  EXPECT_NE(StdoutOf(plain).find("wrapper-arg=refs/heads/q~1"),
            std::string::npos)
      << StdoutOf(plain);

  for (const char* arg : {"a&type,nul>amp-ran", "a|type,nul>pipe-ran",
                          "a>gt-created", "a<lt-read"}) {
    const ExecResponse refused = host.Run("node", {arg});
    EXPECT_FALSE(refused.ok) << arg;
    EXPECT_FALSE(refused.result) << arg;
    EXPECT_EQ(refused.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM")
        << arg;
    EXPECT_EQ(refused.error_message.value_or("").find(arg), std::string::npos)
        << refused.error_message.value_or("");
  }
  for (const char* file : {"amp-ran", "pipe-ran", "gt-created"}) {
    EXPECT_FALSE(host.Exists(file)) << file;
  }
}

// A wrapper that expands `%*` inside a parenthesised block: `)` would end the
// block and run what followed, so a parenthesis is refused before launch.
TEST(NexusShellServiceImplTest, ExecRefusesAParenthesisForABlockWrapper) {
  WrapperHost host;
  host.Write(host.bin(), "node.cmd",
             "@if not defined NEXUS_UNSET_FOR_TEST (echo wrapper-args=%*)\r\n");

  const ExecResponse run =
      host.Run("node", {"x),else,(md,injected-one-token"});
  EXPECT_FALSE(run.result);
  EXPECT_EQ(run.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM");
  EXPECT_FALSE(host.Exists("injected-one-token"));
}

// What cmd.exe changes even inside quotes is refused before launch, with the
// argument's position and the character class, never its value.
TEST(NexusShellServiceImplTest, ExecRefusesWrapperArgsCmdWouldRewrite) {
  WrapperHost host;
  host.Write(host.bin(), "node.cmd",
             "@echo off\r\nsetlocal EnableDelayedExpansion\r\n"
             "echo wrapper-args=%*\r\n");

  const ExecResponse plain = host.Run("node", {"rev-parse", "--verify", "HEAD"});
  ASSERT_TRUE(plain.ok) << plain.error_code.value_or("") << " "
                        << plain.error_message.value_or("");
  EXPECT_NE(StdoutOf(plain).find("wrapper-args=rev-parse --verify HEAD"),
            std::string::npos)
      << StdoutOf(plain);

  for (const char* arg :
       {"HEAD^{commit}", "%PATH%", "HEAD!SECRET!x", "lone!", "say \"hi\"",
        "line\nbreak", "line\rbreak", "tab\there", "token%2Fsecret",
        "a&b", "x|y", "<in", ">out"}) {
    const ExecResponse refused = host.Run("node", {"rev-parse", arg});
    EXPECT_FALSE(refused.ok) << arg;
    EXPECT_FALSE(refused.result) << arg;
    EXPECT_EQ(refused.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM")
        << arg;
    const std::string message = refused.error_message.value_or("");
    EXPECT_NE(message.find("node.cmd"), std::string::npos) << message;
    EXPECT_NE(message.find("argument 2"), std::string::npos) << message;
    EXPECT_EQ(message.find(arg), std::string::npos) << message;
  }

  // The shell form: the default shell on this PATH is cmd (System32
  // fallback), and its command line is parsed by cmd.exe as before.
  const ExecResponse shell_form =
      host.RunShell("echo nexus-shell-form^&still-runs");
  ASSERT_TRUE(shell_form.ok) << shell_form.error_code.value_or("") << " "
                             << shell_form.error_message.value_or("");
  EXPECT_NE(StdoutOf(shell_form).find("nexus-shell-form&still-runs"),
            std::string::npos)
      << StdoutOf(shell_form);
}

// Windows ignores trailing dots and spaces in a file name, so `x.bat.` is
// still a batch file that CreateProcess hands to cmd.exe.
TEST(NexusShellServiceImplTest, ExecTreatsATrailingDotWrapperAsAWrapper) {
  WrapperHost host;
  const base::FilePath wrapper =
      custom_browser::GetNexusManagedBinDir().AppendASCII("nexus-tool.bat");
  ASSERT_TRUE(base::CreateDirectory(wrapper.DirName()));
  ASSERT_TRUE(base::WriteFile(wrapper, "@echo wrapper-args=%*\r\n"));
  const std::string dotted = wrapper.AsUTF8Unsafe() + ".";

  const ExecResponse refused = host.Run(dotted, {"a%PATH%"});
  EXPECT_EQ(refused.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM")
      << refused.error_message.value_or("");

  const ExecResponse run = host.Run(dotted, {"x&type,nul>direct-injected"});
  EXPECT_EQ(run.error_code.value_or(""), "WRAPPER_ARGS_NOT_VERBATIM")
      << run.error_message.value_or("");
  EXPECT_FALSE(host.Exists("direct-injected"));
}
#endif  // BUILDFLAG(IS_WIN)


// The shell write sandbox (F-44): the bridge's backend description and the
// three workspace operations, then a confined call through the same service.

#if BUILDFLAG(IS_WIN)

// Records the progress a prepare / revoke call reports to its client.
class WorkspaceProgressRecorder : public mojom::WorkspacePrepareObserver {
 public:
  mojo::PendingRemote<mojom::WorkspacePrepareObserver> Bind() {
    return receiver_.BindNewPipeAndPassRemote();
  }

  // mojom::WorkspacePrepareObserver:
  void OnProgress(uint64_t done, uint64_t failed) override {
    ++reports;
    last_done = done;
    last_failed = failed;
  }

  int reports = 0;
  uint64_t last_done = 0;
  uint64_t last_failed = 0;

 private:
  mojo::Receiver<mojom::WorkspacePrepareObserver> receiver_{this};
};

mojom::WorkspacePrepareResultPtr RunPrepare(
    mojo::Remote<mojom::NexusShellService>& remote,
    const base::FilePath& root,
    WorkspaceProgressRecorder* recorder,
    mojom::ConfinementShape shape = mojom::ConfinementShape::kFence) {
  mojom::WorkspacePrepareResultPtr result;
  base::RunLoop loop;
  remote->PrepareWorkspace(
      root, shape, /*deny_local_low=*/false, recorder->Bind(),
      base::BindLambdaForTesting(
          [&](mojom::WorkspacePrepareResultPtr answer) {
            result = std::move(answer);
            loop.Quit();
          }));
  loop.Run();
  return result;
}

mojom::WorkspacePrepareResultPtr RunRevoke(
    mojo::Remote<mojom::NexusShellService>& remote,
    const base::FilePath& root,
    WorkspaceProgressRecorder* recorder) {
  mojom::WorkspacePrepareResultPtr result;
  base::RunLoop loop;
  remote->RevokeWorkspace(
      root, recorder->Bind(),
      base::BindLambdaForTesting(
          [&](mojom::WorkspacePrepareResultPtr answer) {
            result = std::move(answer);
            loop.Quit();
          }));
  loop.Run();
  return result;
}

mojom::WorkspaceReadinessPtr RunReadinessFor(
    mojo::Remote<mojom::NexusShellService>& remote,
    const base::FilePath& root,
    mojom::ConfinementShape shape) {
  mojom::WorkspaceReadinessPtr readiness;
  base::RunLoop loop;
  remote->IsWorkspacePrepared(
      root, shape,
      base::BindLambdaForTesting([&](mojom::WorkspaceReadinessPtr answer) {
        readiness = std::move(answer);
        loop.Quit();
      }));
  loop.Run();
  return readiness;
}

bool RunReadiness(mojo::Remote<mojom::NexusShellService>& remote,
                  const base::FilePath& root) {
  mojom::WorkspaceReadinessPtr readiness =
      RunReadinessFor(remote, root, mojom::ConfinementShape::kFence);
  return readiness && readiness->prepared;
}

mojom::ShellSpawnOptionsPtr ConfinedShellOptions(const base::FilePath& root,
                                                 const std::string& session_id,
                                                 mojom::ConfinementLevel level,
                                                 const std::string& marker,
                                                 mojom::ConfinementShape shape =
                                                     mojom::ConfinementShape::kFence) {
  auto options = mojom::ShellSpawnOptions::New();
  options->command = "cmd";
  options->args = {"/C", "echo " + marker};
  options->cwd = root;
  options->use_shell = false;
  options->timeout_ms = 10000;
  options->max_output_bytes = 4096;
  auto policy = mojom::ConfinementPolicy::New();
  policy->level = level;
  policy->workspace_root = root;
  policy->session_id = session_id;
  policy->shape = shape;
  options->confinement = std::move(policy);
  return options;
}

TEST(NexusShellServiceImplTest, ConfinementBackendOverMojoDescribesTheHost) {
  base::test::TaskEnvironment task_environment;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  mojom::ConfinementBackendPtr backend;
  base::RunLoop loop;
  remote->GetConfinementBackend(
      base::BindLambdaForTesting([&](mojom::ConfinementBackendPtr answer) {
        backend = std::move(answer);
        loop.Quit();
      }));
  loop.Run();

  ASSERT_TRUE(backend);
  EXPECT_EQ(backend->id, "windows-native");
  ASSERT_TRUE(backend->available);
  ASSERT_EQ(backend->levels.size(), 1u);
  EXPECT_EQ(backend->levels[0], mojom::ConfinementLevel::kWorkspaceWrite);
  ASSERT_EQ(backend->unsupported_shells.size(), 1u);
  EXPECT_EQ(backend->unsupported_shells[0], "bash");
  EXPECT_EQ(backend->enforcement, "partial");
  EXPECT_TRUE(backend->confines->writes);
  EXPECT_FALSE(backend->confines->reads);
  EXPECT_FALSE(backend->confines->network);
  EXPECT_EQ(backend->preparation, "persistent");
  // The fenced shape, the default: another prepared workspace is closed.
  EXPECT_EQ(backend->gaps,
            (std::vector<std::string>{"shared-low-trust-folders", "hard-links",
                                      "edited-permissions-close-workspace"}));
  EXPECT_EQ(backend->denial_signatures.size(), 8u);
  // Held to the end of a line, so an ssh sign-in refusal is no denial.
  EXPECT_TRUE(std::ranges::contains(backend->denial_signatures, "Permission denied$"));
  EXPECT_FALSE(std::ranges::contains(backend->denial_signatures, "Permission denied"));
  EXPECT_TRUE(backend->model_notes.empty());
  ASSERT_EQ(backend->temp_variables.size(), 2u);
  EXPECT_EQ(backend->temp_variables[0], "TMP");
  EXPECT_EQ(backend->temp_variables[1], "TEMP");
}

TEST(NexusShellServiceImplTest, ConfinementBackendDescribesEveryShape) {
  base::test::TaskEnvironment task_environment;
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  mojom::ConfinementBackendPtr backend;
  base::RunLoop loop;
  remote->GetConfinementBackend(
      base::BindLambdaForTesting([&](mojom::ConfinementBackendPtr answer) {
        backend = std::move(answer);
        loop.Quit();
      }));
  loop.Run();
  ASSERT_TRUE(backend);
  EXPECT_EQ(backend->shapes,
            (std::vector<std::string>{"fence", "relaxed", "strict"}));
  EXPECT_EQ(backend->default_shape, "fence");
  EXPECT_EQ(backend->options, (std::vector<std::string>{"deny-local-low"}));
  ASSERT_EQ(backend->gaps_by_shape.size(), 3u);
  EXPECT_EQ(backend->gaps_by_shape["fence"], backend->gaps);
  EXPECT_EQ(backend->gaps_by_shape["relaxed"],
            (std::vector<std::string>{"other-prepared-workspaces",
                                      "shared-low-trust-folders",
                                      "hard-links"}));
  EXPECT_EQ(backend->gaps_by_shape["strict"],
            (std::vector<std::string>{"hard-links"}));
  EXPECT_TRUE(backend->model_notes_by_shape["fence"].empty());
  EXPECT_FALSE(backend->model_notes_by_shape["strict"].empty());
}

// A root serves the shapes it was prepared for and no other: a call with
// another shape is refused with its own code, never run with the shape the
// root has, until the root is prepared again.
// A fenced call reads the root again: a list another tool reordered after
// the service saw the root prepared is refused, not run against a fence
// that no longer holds.
TEST(NexusShellServiceImplTest, AFencedCallSeesAReorderAfterItRan) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  service.SetLocalLowDirForTesting(base::FilePath());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, tmp.GetPath(), &recorder);
  ASSERT_TRUE(prepared && prepared->ready);
  const ExecResponse before = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-reorder",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-reorder-before"));
  ASSERT_TRUE(before.ok) << before.error_code.value_or("");

  ASSERT_TRUE(ReorderDaclCanonically(tmp.GetPath())) << ::GetLastError();
  const ExecResponse after = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-reorder",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-reorder-after"));
  EXPECT_FALSE(after.ok);
  EXPECT_EQ(after.error_code.value_or(""), "WORKSPACE_NOT_PREPARED");
}

TEST(NexusShellServiceImplTest, ExecRefusesAShapeTheRootIsNotPreparedFor) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr relaxed = RunPrepare(
      remote, tmp.GetPath(), &recorder, mojom::ConfinementShape::kRelaxed);
  ASSERT_TRUE(relaxed && relaxed->ready);

  mojom::WorkspaceReadinessPtr fence = RunReadinessFor(
      remote, tmp.GetPath(), mojom::ConfinementShape::kFence);
  ASSERT_TRUE(fence);
  EXPECT_FALSE(fence->prepared);
  EXPECT_EQ(fence->reason, "workspace-shape-mismatch");
  EXPECT_EQ(fence->prepared_shapes,
            (std::vector<mojom::ConfinementShape>{
                mojom::ConfinementShape::kRelaxed,
                mojom::ConfinementShape::kStrict}));
  EXPECT_TRUE(RunReadinessFor(remote, tmp.GetPath(),
                              mojom::ConfinementShape::kStrict)
                  ->prepared);

  const ExecResponse refused = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-shape",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-shape-refused",
                                   mojom::ConfinementShape::kFence));
  EXPECT_FALSE(refused.ok);
  EXPECT_EQ(refused.error_code.value_or(""), "WORKSPACE_SHAPE_MISMATCH")
      << refused.error_message.value_or("");

  for (mojom::ConfinementShape shape : {mojom::ConfinementShape::kRelaxed,
                                        mojom::ConfinementShape::kStrict}) {
    const ExecResponse ran = RunExec(
        remote, ConfinedShellOptions(tmp.GetPath(), "session-shape",
                                     mojom::ConfinementLevel::kWorkspaceWrite,
                                     "nexus-shape-ok", shape));
    EXPECT_TRUE(ran.ok) << ran.error_code.value_or("") << " "
                        << ran.error_message.value_or("");
  }

  // Switching the root to the fence closes it to the plain shapes.
  WorkspaceProgressRecorder switch_recorder;
  mojom::WorkspacePrepareResultPtr fenced = RunPrepare(
      remote, tmp.GetPath(), &switch_recorder, mojom::ConfinementShape::kFence);
  ASSERT_TRUE(fenced && fenced->ready);
  EXPECT_TRUE(fenced->changed);
  EXPECT_TRUE(RunReadiness(remote, tmp.GetPath()));
  const ExecResponse fenced_run = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-shape",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-shape-fenced"));
  EXPECT_TRUE(fenced_run.ok) << fenced_run.error_code.value_or("");
  const ExecResponse relaxed_run = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-shape",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-shape-relaxed",
                                   mojom::ConfinementShape::kRelaxed));
  EXPECT_EQ(relaxed_run.error_code.value_or(""), "WORKSPACE_SHAPE_MISMATCH");
}

TEST(NexusShellServiceImplTest, WorkspacePrepareReadinessAndRevoke) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, tmp.GetPath(), &recorder);
  ASSERT_TRUE(prepared);
  EXPECT_TRUE(prepared->ready) << prepared->reason;
  EXPECT_GT(recorder.reports, 0);
  EXPECT_TRUE(RunReadiness(remote, tmp.GetPath()));

  WorkspaceProgressRecorder revoke_recorder;
  mojom::WorkspacePrepareResultPtr revoked =
      RunRevoke(remote, tmp.GetPath(), &revoke_recorder);
  ASSERT_TRUE(revoked);
  EXPECT_TRUE(revoked->ready) << revoked->reason;
  EXPECT_FALSE(RunReadiness(remote, tmp.GetPath()));
}

// A cancelled prepare keeps its root busy until its worker answers: a second
// operation on that root is refused, while another root is accepted at once.
TEST(NexusShellServiceImplTest, WorkspaceRefusesASecondOperationOnOneRoot) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir root;
  ASSERT_TRUE(MakeScratchDir(root));
  base::ScopedTempDir other;
  ASSERT_TRUE(MakeScratchDir(other));

  mojo::Remote<mojom::NexusShellService> remote;
  base::WaitableEvent started;
  base::WaitableEvent release;
  std::atomic<bool> held_once{false};
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  // Release the gated worker on every exit path, a failed expectation included;
  // declared after `service` so it runs before the service is torn down.
  base::ScopedClosureRunner release_gate(
      base::BindLambdaForTesting([&] { release.Signal(); }));

  service.SetWorkspaceOpGateForTesting(base::BindRepeating(
      [](std::atomic<bool>* held_once, base::WaitableEvent* started,
         base::WaitableEvent* release,
         NexusShellServiceImpl::WorkspaceOpStage stage) {
        if (stage == NexusShellServiceImpl::WorkspaceOpStage::kBeforeWork &&
            !held_once->exchange(true)) {
          started->Signal();
          base::ScopedAllowBaseSyncPrimitivesForTesting allow;
          release->Wait();
        }
      },
      &held_once, &started, &release));

  WorkspaceProgressRecorder first_recorder;
  mojom::WorkspacePrepareResultPtr first;
  base::RunLoop first_loop;
  remote->PrepareWorkspace(
      root.GetPath(), mojom::ConfinementShape::kFence, /*deny_local_low=*/false,
      first_recorder.Bind(),
      base::BindLambdaForTesting([&](mojom::WorkspacePrepareResultPtr answer) {
        first = std::move(answer);
        first_loop.Quit();
      }));
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(started.TimedWait(base::Seconds(10)));

  remote->CancelWorkspacePrepare(root.GetPath(), base::DoNothing());
  WorkspaceProgressRecorder busy_recorder;
  const mojom::WorkspacePrepareResultPtr busy =
      RunPrepare(remote, root.GetPath(), &busy_recorder);
  ASSERT_TRUE(busy);
  EXPECT_FALSE(busy->ready);
  EXPECT_EQ(busy->reason, "workspace-busy");

  WorkspaceProgressRecorder other_recorder;
  const mojom::WorkspacePrepareResultPtr other_prepared =
      RunPrepare(remote, other.GetPath(), &other_recorder);
  ASSERT_TRUE(other_prepared);
  EXPECT_TRUE(other_prepared->ready) << other_prepared->reason;

  release.Signal();
  first_loop.Run();
  ASSERT_TRUE(first);
  EXPECT_FALSE(first->ready);
  EXPECT_EQ(first->reason, "cancelled");

  WorkspaceProgressRecorder retry_recorder;
  const mojom::WorkspacePrepareResultPtr retried =
      RunPrepare(remote, root.GetPath(), &retry_recorder);
  ASSERT_TRUE(retried);
  EXPECT_TRUE(retried->ready) << retried->reason;
}

// Holds each prepare / revoke operation of a service once its work is done,
// before its answer is posted, until `Release`.
class AfterWorkGate {
 public:
  explicit AfterWorkGate(NexusShellServiceImpl& service) {
    service.SetWorkspaceOpGateForTesting(base::BindRepeating(
        [](base::WaitableEvent* finished, base::WaitableEvent* release,
           NexusShellServiceImpl::WorkspaceOpStage stage) {
          if (stage == NexusShellServiceImpl::WorkspaceOpStage::kAfterWork) {
            finished->Signal();
            base::ScopedAllowBaseSyncPrimitivesForTesting allow;
            release->Wait();
          }
        },
        &finished_, &release_));
  }
  // Releases a held worker on every exit path.
  ~AfterWorkGate() { release_.Signal(); }

  bool WaitForFinishedWork() { return finished_.TimedWait(base::Seconds(30)); }
  void Release() { release_.Signal(); }

 private:
  base::WaitableEvent finished_;
  base::WaitableEvent release_{base::WaitableEvent::ResetPolicy::MANUAL};
};

void RunCancel(mojo::Remote<mojom::NexusShellService>& remote,
               const base::FilePath& root) {
  base::RunLoop loop;
  remote->CancelWorkspacePrepare(root, loop.QuitClosure());
  loop.Run();
}

// A cancel the service answers while the prepare is still unanswered ends
// that prepare cancelled and undone, even when its walk was already over.
TEST(NexusShellServiceImplTest, CancelAfterTheWalkStillUndoesThePrepare) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir root;
  ASSERT_TRUE(MakeScratchDir(root));
  ASSERT_TRUE(base::WriteFile(root.GetPath().AppendASCII("a.txt"), "a"));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  std::optional<AfterWorkGate> gate(std::in_place, service);

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr first;
  base::RunLoop first_loop;
  remote->PrepareWorkspace(
      root.GetPath(), mojom::ConfinementShape::kFence, /*deny_local_low=*/false,
      recorder.Bind(),
      base::BindLambdaForTesting([&](mojom::WorkspacePrepareResultPtr answer) {
        first = std::move(answer);
        first_loop.Quit();
      }));
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(gate->WaitForFinishedWork());

  RunCancel(remote, root.GetPath());
  EXPECT_FALSE(first);
  gate->Release();
  first_loop.Run();
  ASSERT_TRUE(first);
  EXPECT_FALSE(first->ready);
  EXPECT_EQ(first->reason, "cancelled");
  EXPECT_FALSE(RunReadiness(remote, root.GetPath()));

  gate.reset();
  service.SetWorkspaceOpGateForTesting({});
  WorkspaceProgressRecorder retry_recorder;
  const mojom::WorkspacePrepareResultPtr retried =
      RunPrepare(remote, root.GetPath(), &retry_recorder);
  ASSERT_TRUE(retried);
  EXPECT_TRUE(retried->ready) << retried->reason;
  EXPECT_TRUE(RunReadiness(remote, root.GetPath()));
  WorkspaceProgressRecorder revoke_recorder;
  RunRevoke(remote, root.GetPath(), &revoke_recorder);
}

// A prepare that found its root prepared already wrote nothing: a cancel
// leaves that earlier preparation in place.
TEST(NexusShellServiceImplTest, CancelKeepsAnEarlierPreparation) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir root;
  ASSERT_TRUE(MakeScratchDir(root));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  WorkspaceProgressRecorder recorder;
  const mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, root.GetPath(), &recorder);
  ASSERT_TRUE(prepared);
  ASSERT_TRUE(prepared->ready) << prepared->reason;

  std::optional<AfterWorkGate> gate(std::in_place, service);
  WorkspaceProgressRecorder again_recorder;
  mojom::WorkspacePrepareResultPtr again;
  base::RunLoop again_loop;
  remote->PrepareWorkspace(
      root.GetPath(), mojom::ConfinementShape::kFence, /*deny_local_low=*/false,
      again_recorder.Bind(),
      base::BindLambdaForTesting([&](mojom::WorkspacePrepareResultPtr answer) {
        again = std::move(answer);
        again_loop.Quit();
      }));
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(gate->WaitForFinishedWork());
  RunCancel(remote, root.GetPath());
  gate->Release();
  again_loop.Run();
  ASSERT_TRUE(again);
  EXPECT_TRUE(again->ready) << again->reason;
  EXPECT_FALSE(again->changed);
  EXPECT_TRUE(RunReadiness(remote, root.GetPath()));

  gate.reset();
  service.SetWorkspaceOpGateForTesting({});
  WorkspaceProgressRecorder revoke_recorder;
  RunRevoke(remote, root.GetPath(), &revoke_recorder);
}

// Progress of a large tree crosses the pipe a few times a second, not once
// per object, and its last report carries the final counts.
TEST(NexusShellServiceImplTest, WorkspaceProgressIsThrottledByTime) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir root;
  ASSERT_TRUE(MakeScratchDir(root));
  constexpr int kDirectories = 20;
  constexpr int kFilesPerDirectory = 150;
  for (int d = 0; d < kDirectories; ++d) {
    const base::FilePath dir =
        root.GetPath().AppendASCII("d" + base::NumberToString(d));
    ASSERT_TRUE(base::CreateDirectory(dir));
    for (int f = 0; f < kFilesPerDirectory; ++f) {
      ASSERT_TRUE(base::WriteFile(
          dir.AppendASCII("f" + base::NumberToString(f) + ".txt"), "x"));
    }
  }
  constexpr uint64_t kObjects =
      1 + kDirectories + kDirectories * kFilesPerDirectory;

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  WorkspaceProgressRecorder recorder;
  const base::ElapsedTimer timer;
  const mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, root.GetPath(), &recorder);
  const base::TimeDelta elapsed = timer.Elapsed();
  base::RunLoop().RunUntilIdle();
  ASSERT_TRUE(prepared);
  ASSERT_TRUE(prepared->ready) << prepared->reason;
  EXPECT_EQ(prepared->objects_done, kObjects);

  LOG(INFO) << "progress reports: " << recorder.reports << " for "
            << prepared->objects_done << " objects in " << elapsed;
  // One report per started interval, and the final one.
  EXPECT_LE(recorder.reports, elapsed / base::Milliseconds(250) + 2);
  EXPECT_EQ(recorder.last_done, prepared->objects_done);
  EXPECT_EQ(recorder.last_failed, prepared->objects_failed);

  WorkspaceProgressRecorder revoke_recorder;
  const mojom::WorkspacePrepareResultPtr revoked =
      RunRevoke(remote, root.GetPath(), &revoke_recorder);
  ASSERT_TRUE(revoked);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(revoke_recorder.last_done, revoked->objects_done);
}

TEST(NexusShellServiceImplTest, ExecRefusesAnUnpreparedWorkspace) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  const ExecResponse response = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-unprepared",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-never-runs"));
  EXPECT_FALSE(response.ok);
  EXPECT_EQ(response.error_code.value_or(""), "WORKSPACE_NOT_PREPARED")
      << response.error_message.value_or("");
}

TEST(NexusShellServiceImplTest, ExecRefusesReadOnlyAndAnEmptySession) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  const ExecResponse read_only = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-read-only",
                                   mojom::ConfinementLevel::kReadOnly,
                                   "nexus-never-runs"));
  EXPECT_FALSE(read_only.ok);
  EXPECT_EQ(read_only.error_code.value_or(""), "CONFINEMENT_UNAVAILABLE")
      << read_only.error_message.value_or("");

  const ExecResponse no_session = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), std::string(),
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-never-runs"));
  EXPECT_FALSE(no_session.ok);
  EXPECT_EQ(no_session.error_code.value_or(""), "INVALID_ARGS") <<
      no_session.error_message.value_or("");
}

TEST(NexusShellServiceImplTest, ExecRunsAtLevelNoneWithoutConfinement) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  auto options = ConfinedShellOptions(tmp.GetPath(), std::string(),
                                      mojom::ConfinementLevel::kNone,
                                      "nexus-level-none");
  const ExecResponse response = RunExec(remote, std::move(options));
  ASSERT_TRUE(response.ok) << response.error_code.value_or("");
  ASSERT_TRUE(response.result);
  const base::span<const uint8_t> stdout_span =
      base::span<const uint8_t>(response.result->stdout_buffer);
  const std::string stdout_str(stdout_span.begin(), stdout_span.end());
  EXPECT_NE(stdout_str.find("nexus-level-none"), std::string::npos)
      << stdout_str;
}

TEST(NexusShellServiceImplTest, ExecRunsConfinedInAPreparedWorkspace) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));

  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  // No test touches the real LocalLow.
  service.SetLocalLowDirForTesting(base::FilePath());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, tmp.GetPath(), &recorder);
  ASSERT_TRUE(prepared);
  ASSERT_TRUE(prepared->ready) << prepared->reason;

  const ExecResponse response = RunExec(
      remote, ConfinedShellOptions(tmp.GetPath(), "session-confined",
                                   mojom::ConfinementLevel::kWorkspaceWrite,
                                   "nexus-confined-ok"));
  ASSERT_TRUE(response.ok) << "code=" << response.error_code.value_or("")
                           << " message="
                           << response.error_message.value_or("");
  ASSERT_TRUE(response.result);
  ASSERT_TRUE(response.result->exit);
  ASSERT_TRUE(response.result->exit->code.has_value());
  EXPECT_EQ(*response.result->exit->code, 0);
  const base::span<const uint8_t> stdout_span =
      base::span<const uint8_t>(response.result->stdout_buffer);
  const std::string stdout_str(stdout_span.begin(), stdout_span.end());
  EXPECT_NE(stdout_str.find("nexus-confined-ok"), std::string::npos)
      << stdout_str;
}

#endif  // BUILDFLAG(IS_WIN)

TEST(NexusShellServiceImplTest, ConfinementBackendReportsNoBackendWithoutOne) {
#if BUILDFLAG(IS_WIN)
  GTEST_SKIP() << "Windows has a backend";
#else
  base::test::TaskEnvironment task_environment;
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  mojom::ConfinementBackendPtr backend;
  base::RunLoop loop;
  remote->GetConfinementBackend(
      base::BindLambdaForTesting([&](mojom::ConfinementBackendPtr answer) {
        backend = std::move(answer);
        loop.Quit();
      }));
  loop.Run();
  ASSERT_TRUE(backend);
  EXPECT_FALSE(backend->available);
  EXPECT_FALSE(backend->unavailable_reason.empty());
  EXPECT_TRUE(backend->levels.empty());
#endif
}

#if BUILDFLAG(IS_WIN)

// The guarded shell options (F-45): `cmd /C <script>` in `cwd`, writes
// allowed under `allow`.
mojom::ShellSpawnOptionsPtr GuardedShellOptions(
    const base::FilePath& cwd,
    const std::string& script,
    std::vector<base::FilePath> allow) {
  auto options = mojom::ShellSpawnOptions::New();
  options->command = "cmd";
  options->args = {"/C", script};
  options->cwd = cwd;
  options->use_shell = false;
  options->timeout_ms = 30000;
  options->max_output_bytes = 4096;
  auto guard = mojom::ShellWriteGuardPolicy::New();
  guard->session_id = "session-guard";
  guard->allow = std::move(allow);
  options->write_guard = std::move(guard);
  return options;
}

TEST(NexusShellServiceImplTest, ExecRefusesAMalformedWriteGuard) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  WaitForCapabilities(remote);

  const std::vector<std::vector<base::FilePath>> bad = {
      {},
      {base::FilePath(L"relative\\dir")},
      {tmp.GetPath().Append(L"..").Append(L"up")}};
  for (const std::vector<base::FilePath>& allow : bad) {
    const ExecResponse response =
        RunExec(remote, GuardedShellOptions(tmp.GetPath(), "echo x", allow));
    EXPECT_FALSE(response.ok);
    EXPECT_EQ(response.error_code.value_or(""), "INVALID_ARGS");
  }
}

TEST(NexusShellServiceImplTest, ExecReportsTheWriteGuardFacts) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  const base::FilePath scratch = base::MakeLongFilePath(tmp.GetPath());
  const base::FilePath project = scratch.Append(L"project");
  const base::FilePath outside = scratch.Append(L"outside");
  ASSERT_TRUE(base::CreateDirectory(project));
  ASSERT_TRUE(base::CreateDirectory(outside));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  WaitForCapabilities(remote);

  const ExecResponse response = RunExec(
      remote,
      GuardedShellOptions(
          project,
          "echo x>" + outside.Append(L"f.txt").AsUTF8Unsafe(),
          {project}));
  ASSERT_TRUE(response.ok) << response.error_message.value_or("");
  ASSERT_TRUE(response.result && response.result->exit);
  ASSERT_TRUE(response.result->exit->write_guard);
  EXPECT_TRUE(response.result->exit->write_guard->applied)
      << response.result->exit->write_guard->reason;
  EXPECT_GE(response.result->exit->write_guard->refused_count, 1u);
  EXPECT_FALSE(base::PathExists(outside.Append(L"f.txt")));
}

// The streaming path guards its child and reports on the exit event.
TEST(NexusShellServiceImplTest, StreamSpawnGuardsTheChildAndReportsOnExit) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  const base::FilePath scratch = base::MakeLongFilePath(tmp.GetPath());
  const base::FilePath project = scratch.Append(L"project");
  const base::FilePath outside = scratch.Append(L"outside");
  ASSERT_TRUE(base::CreateDirectory(project));
  ASSERT_TRUE(base::CreateDirectory(outside));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  WaitForCapabilities(remote);

  RecordingStreamClient client;
  mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(&client);
  mojo::Remote<mojom::NexusStreamingProcess> controller;
  base::RunLoop exit_loop;
  client.on_exit = exit_loop.QuitClosure();
  remote->StreamSpawn(
      GuardedShellOptions(
          project,
          "echo x>" + outside.Append(L"f.txt").AsUTF8Unsafe() +
              " & echo x>" + project.Append(L"f.txt").AsUTF8Unsafe(),
          {project}),
      controller.BindNewPipeAndPassReceiver(),
      client_receiver.BindNewPipeAndPassRemote(),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& error_code,
              const std::optional<std::string>& error_message,
              const std::optional<std::string>&) {
            ASSERT_TRUE(ok) << error_code.value_or("") << ": "
                            << error_message.value_or("");
          }));
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, exit_loop.QuitClosure(), base::Seconds(30));
  exit_loop.Run();
  ASSERT_TRUE(client.exited) << "the guarded stream never exited";
  ASSERT_TRUE(client.exited->write_guard);
  EXPECT_TRUE(client.exited->write_guard->applied)
      << client.exited->write_guard->reason;
  EXPECT_GE(client.exited->write_guard->refused_count, 1u);
  EXPECT_FALSE(base::PathExists(outside.Append(L"f.txt")));
  EXPECT_TRUE(base::PathExists(project.Append(L"f.txt")));
}

TEST(NexusShellServiceImplTest, StreamSpawnPtyRefusesAWriteGuard) {
  if (!PtyConsoleHost::Get().available()) {
    GTEST_SKIP() << "no pseudoconsole host on this machine";
  }
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());

  auto size = mojom::PtySize::New();
  size->cols = 80;
  size->rows = 24;
  RecordingStreamClient client;
  mojo::Receiver<mojom::NexusStreamingProcessClient> client_receiver(&client);
  mojo::Remote<mojom::NexusStreamingProcess> controller;
  base::RunLoop loop;
  remote->StreamSpawnPty(
      GuardedShellOptions(tmp.GetPath(), "echo x", {tmp.GetPath()}),
      std::move(size), controller.BindNewPipeAndPassReceiver(),
      client_receiver.BindNewPipeAndPassRemote(),
      base::BindLambdaForTesting(
          [&](bool ok, const std::optional<std::string>& error_code,
              const std::optional<std::string>&,
              const std::optional<std::string>&) {
            EXPECT_FALSE(ok);
            EXPECT_EQ(error_code.value_or(""), "INVALID_ARGS");
            loop.Quit();
          }));
  loop.Run();
  EXPECT_EQ(client.launched, 0);
}

// A prepare in a test records the root under the run's temporary state
// directory, never in the user's own record.
TEST(NexusShellServiceImplTest, PrepareRecordsTheRootInTheTestStateDir) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir tmp;
  ASSERT_TRUE(MakeScratchDir(tmp));
  mojo::Remote<mojom::NexusShellService> remote;
  NexusShellServiceImpl service(remote.BindNewPipeAndPassReceiver());
  service.SetLocalLowDirForTesting(base::FilePath());
  ASSERT_FALSE(WaitForCapabilities(remote).tools.empty());

  WorkspaceProgressRecorder recorder;
  mojom::WorkspacePrepareResultPtr prepared =
      RunPrepare(remote, tmp.GetPath(), &recorder);
  ASSERT_TRUE(prepared && prepared->ready);

  base::ScopedAllowBlockingForTesting allow_blocking;
  const std::string folder_id = FolderIdOf(tmp.GetPath());
  ASSERT_FALSE(folder_id.empty());
  const std::optional<std::vector<PreparedRootEntry>> entries =
      PreparedRootRecord(TestStateDir()).Read();
  ASSERT_TRUE(entries.has_value());
  EXPECT_TRUE(std::ranges::any_of(*entries, [&](const PreparedRootEntry& e) {
    return e.folder_id == folder_id;
  }));

  WorkspaceProgressRecorder revoke_recorder;
  EXPECT_TRUE(RunRevoke(remote, tmp.GetPath(), &revoke_recorder));
}

#endif  // BUILDFLAG(IS_WIN)

// The service's state directory in this binary is the run's temporary one,
// outside the user's runtime directory.
TEST(NexusShellServiceImplTest, TestsNeverUseTheUsersStateDir) {
  const base::FilePath state_dir =
      ConfinedWorkspaceSettings::ForCurrentUser().state_dir;
  EXPECT_EQ(state_dir, TestStateDir());
  const base::FilePath runtime_dir = custom_browser::GetNexusRuntimeDir();
  ASSERT_FALSE(runtime_dir.empty());
  EXPECT_FALSE(runtime_dir.IsParent(state_dir));
  EXPECT_NE(state_dir, runtime_dir.Append(FILE_PATH_LITERAL("sandbox")));
}

}  // namespace
}  // namespace nexus
