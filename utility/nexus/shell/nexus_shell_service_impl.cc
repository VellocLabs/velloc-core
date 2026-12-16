// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/nexus_shell_service_impl.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/strcat.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/uuid.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/pty_console_host.h"
#include "custom_browser/utility/nexus/shell/safe_command_policy.h"
#include "custom_browser/utility/nexus/shell/sandbox/confinement_bridge.h"
#include "custom_browser/utility/nexus/shell/write_guard/write_guard_facts.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"
#include "custom_browser/utility/nexus/shell/wrapper_command_line.h"
#include "mojo/public/cpp/base/big_buffer.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#elif BUILDFLAG(IS_POSIX)
#include <signal.h>
#endif

namespace nexus {

namespace {

// The shortest gap between two progress reports of one prepare / revoke
// call; its final counts always follow before its answer (F-44 R39).
constexpr base::TimeDelta kWorkspaceProgressInterval = base::Milliseconds(250);

}  // namespace

// Forwards one prepare / revoke call's progress to the browser, at most once
// per `kWorkspaceProgressInterval`. Progress originates on the worker, so
// every report is posted to the binding sequence, where the remote lives.
class NexusShellServiceImpl::WorkspaceOpObserver
    : public mojom::WorkspacePrepareObserver,
      public std::enable_shared_from_this<WorkspaceOpObserver> {
 public:
  WorkspaceOpObserver(
      mojo::PendingRemote<mojom::WorkspacePrepareObserver> remote,
      scoped_refptr<base::SequencedTaskRunner> binding_runner)
      : remote_(std::move(remote)),
        binding_runner_(std::move(binding_runner)) {}

  ~WorkspaceOpObserver() override = default;

  // mojom::WorkspacePrepareObserver: the shell service is always the server.
  void OnProgress(uint64_t /*done*/, uint64_t /*failed*/) override {}

  // Contract: the callback and `Flush` run on the worker, one at a time.
  base::RepeatingCallback<void(uint64_t, uint64_t)> progress_callback() {
    return base::BindRepeating(&WorkspaceOpObserver::Report,
                               base::Unretained(this));
  }

  // Sends the operation's final counts, those of its answer, unless they
  // were the last sent. The running counts add up every walk of the tree,
  // so they may differ. Called on the worker once the operation's work is
  // done, so the report is posted before its answer.
  void Flush(uint64_t done, uint64_t failed) {
    if (!sent_any_ && done == 0 && failed == 0) {
      return;
    }
    if (sent_any_ && done == sent_done_ && failed == sent_failed_) {
      return;
    }
    PostReport(done, failed);
  }

 private:
  void Report(uint64_t done, uint64_t failed) {
    const base::TimeTicks now = base::TimeTicks::Now();
    if (!last_sent_.is_null() && now - last_sent_ < kWorkspaceProgressInterval) {
      return;
    }
    last_sent_ = now;
    PostReport(done, failed);
  }

  void PostReport(uint64_t done, uint64_t failed) {
    sent_any_ = true;
    sent_done_ = done;
    sent_failed_ = failed;
    // Keep the observer alive until the posted report runs: the call may
    // finish (and drop its owner) while a progress report is still queued.
    binding_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](std::shared_ptr<WorkspaceOpObserver> self, uint64_t done,
               uint64_t failed) {
              if (self->remote_.is_bound()) {
                self->remote_->OnProgress(done, failed);
              }
            },
            shared_from_this(), done, failed));
  }

  mojo::Remote<mojom::WorkspacePrepareObserver> remote_;
  scoped_refptr<base::SequencedTaskRunner> binding_runner_;
  // Worker only.
  base::TimeTicks last_sent_;
  bool sent_any_ = false;
  uint64_t sent_done_ = 0;
  uint64_t sent_failed_ = 0;
};

namespace {

ConfinementShape FromMojom(mojom::ConfinementShape shape) {
  switch (shape) {
    case mojom::ConfinementShape::kFence:
      return ConfinementShape::kFence;
    case mojom::ConfinementShape::kRelaxed:
      return ConfinementShape::kRelaxed;
    case mojom::ConfinementShape::kStrict:
      return ConfinementShape::kStrict;
  }
  return kDefaultConfinementShape;
}

mojom::ConfinementShape ToMojom(ConfinementShape shape) {
  switch (shape) {
    case ConfinementShape::kFence:
      return mojom::ConfinementShape::kFence;
    case ConfinementShape::kRelaxed:
      return mojom::ConfinementShape::kRelaxed;
    case ConfinementShape::kStrict:
      return mojom::ConfinementShape::kStrict;
  }
  return mojom::ConfinementShape::kFence;
}

// The shapes a root prepared for `shape` serves: relaxed and strict share
// one layout.
std::vector<ConfinementShape> ShapesServedAfterPrepare(ConfinementShape shape) {
  if (shape == ConfinementShape::kFence) {
    return {ConfinementShape::kFence};
  }
  return {ConfinementShape::kRelaxed, ConfinementShape::kStrict};
}

mojom::ShellResolvedToolPtr ToMojom(const ResolvedTool& tool) {
  auto out = mojom::ShellResolvedTool::New();
  out->id = tool.id;
  out->path = tool.path;
  out->version = tool.version;
  out->available = tool.available;
  return out;
}

mojo_base::BigBuffer BytesToBigBuffer(const std::vector<uint8_t>& bytes) {
  return mojo_base::BigBuffer(base::span(bytes));
}

mojom::ShellExecResultPtr ToMojomExecResult(const ChildProcessOutcome& out,
                                            base::TimeDelta total_duration) {
  auto result = mojom::ShellExecResult::New();
  auto exit = mojom::ShellExitInfo::New();
  exit->code = out.code;
  exit->signal = out.signal;
  exit->timed_out = out.timed_out;
  exit->killed = out.killed;
  exit->duration_ms = static_cast<uint64_t>(total_duration.InMilliseconds());
  if (out.write_guard) {
    exit->write_guard = WriteGuardFactsToMojom(*out.write_guard);
  }
  result->exit = std::move(exit);
  result->stdout_buffer = BytesToBigBuffer(out.stdout_bytes);
  result->stderr_buffer = BytesToBigBuffer(out.stderr_bytes);
  result->stdout_truncated = out.stdout_truncated;
  result->stderr_truncated = out.stderr_truncated;
  return result;
}

void RunErrorReply(NexusShellServiceImpl::ExecCallback callback,
                   const std::string& code,
                   const std::string& message,
                   const std::string& install_hint = std::string()) {
  std::optional<std::string> hint;
  if (!install_hint.empty()) {
    hint = install_hint;
  }
  std::move(callback).Run(/*ok=*/false, /*result=*/nullptr, code, message,
                          hint);
}

// Cap on tracked background processes. Oldest COMPLETED entry is evicted
// when a new Spawn would exceed this. Running entries are never evicted
// (we'd lose their pending outcome), so the map can transiently exceed
// the cap if every slot is an in-flight process — bounded in practice by
// how many background commands a session realistically launches at once.
constexpr size_t kMaxBackgroundEntries = 32;

// Largest pseudoconsole size accepted in either axis.
constexpr uint16_t kMaxPtyCells = 1000;

bool TerminateBackgroundTree(ChildProcessKillHandle& kill_handle) {
#if BUILDFLAG(IS_WIN)
  if (kill_handle.job.is_valid()) {
    const bool ok = ::TerminateJobObject(kill_handle.job.get(),
                                         static_cast<UINT>(-1)) != FALSE;
    if (!ok) {
      PLOG(WARNING) << "[NexusShellService] TerminateJobObject failed";
    }
    return ok;
  }
  if (!kill_handle.process.IsValid()) {
    return false;
  }
  return kill_handle.process.Terminate(/*exit_code=*/-1, /*wait=*/false);
#else
  if (kill_handle.process_group_id == base::kNullProcessId) {
    return false;
  }
  const bool ok = ::killpg(kill_handle.process_group_id, SIGKILL) == 0;
  if (!ok) {
    PLOG(WARNING) << "[NexusShellService] killpg(" << kill_handle.process_group_id
                  << ", SIGKILL) failed";
  }
  return ok;
#endif
}

// Outcome of validating + resolving a ShellSpawnOptions into a runnable
// ChildProcessRequest. Shared by the foreground `Exec` and background
// `Spawn` paths so they apply identical cwd / allowlist / shell-rewrite /
// env / timeout policy. On `ok == false`, `error_code` / `error_message`
// (+ `install_hint` for BINARY_NOT_FOUND) describe the pre-launch
// rejection and `request` is unset.
struct PreparedExec {
  bool ok = false;
  std::string error_code;
  std::string error_message;
  std::string install_hint;
  // The tool id that was BINARY_NOT_FOUND; empty for every other outcome.
  std::string missing_tool_id;
  ChildProcessRequest request;
};

#if BUILDFLAG(IS_WIN)
// Locates cmd.exe so batch wrappers (`npx.cmd`, `npm.cmd`, …) can be launched
// through it. Prefers the resolver's `cmd` entry, then %ComSpec%, then the
// canonical System32 path. Returns an empty path if none resolve.
base::FilePath FindCmdExe(const ResolvedCapabilities& caps) {
  for (const ResolvedTool& tool : caps.tools) {
    if (tool.id == "cmd" && tool.available && !tool.path.empty()) {
      return tool.path;
    }
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (std::optional<std::string> comspec = env->GetVar("ComSpec");
      comspec.has_value() && !comspec->empty()) {
    return base::FilePath::FromUTF8Unsafe(*comspec);
  }
  if (std::optional<std::string> sysroot = env->GetVar("SystemRoot");
      sysroot.has_value() && !sysroot->empty()) {
    return base::FilePath::FromUTF8Unsafe(*sysroot)
        .AppendASCII("System32")
        .AppendASCII("cmd.exe");
  }
  return base::FilePath();
}

#endif  // BUILDFLAG(IS_WIN)

// With `full_environment` (a pseudoconsole child the person types into) the
// child gets this process's whole environment minus the forbidden names plus
// TERM / COLORTERM, instead of the agent-shell baseline.
PreparedExec PrepareExec(const mojom::ShellSpawnOptions& options,
                         const ResolvedCapabilities& caps,
                         bool full_environment = false) {
  PreparedExec prep;

  // Step 1: validate cwd (most-specific error first if cwd + command
  // are both wrong).
  std::string cwd_reason;
  if (!SafeCommandPolicy::ValidateCwd(options.cwd, &cwd_reason)) {
    prep.error_code = "INVALID_CWD";
    prep.error_message = cwd_reason;
    return prep;
  }

  // Step 2: resolve command (allowlist + default-shell rewrite).
  std::string final_command = options.command;
  std::vector<std::string> final_args = options.args;
  if (options.use_shell) {
    if (!caps.default_shell.has_value()) {
      prep.error_code = "NO_DEFAULT_SHELL";
      prep.error_message = "Host has no resolvable default shell on PATH";
      return prep;
    }
    const ResolvedTool& shell = *caps.default_shell;
    std::vector<std::string> shell_args;
    if (shell.id == "cmd") {
      shell_args.push_back("/C");
      shell_args.push_back(options.command);
    } else {
      shell_args.push_back("-c");
      shell_args.push_back(options.command);
      shell_args.push_back(shell.id);
      for (const std::string& arg : options.args) {
        shell_args.push_back(arg);
      }
    }
    final_command = shell.id;
    final_args = std::move(shell_args);
  }

  PolicyDecision decision =
      SafeCommandPolicy::ResolveCommand(final_command, caps);
  if (!decision.ok()) {
    prep.error_code = decision.error_code;
    prep.error_message = decision.error_message;
    prep.install_hint = decision.install_hint;
    if (decision.error_code == "BINARY_NOT_FOUND") {
      prep.missing_tool_id = final_command;
    }
    return prep;
  }

  // Step 3: build the request.
  ChildProcessRequest request;
  request.exe = decision.resolved_path;
  request.args = std::move(final_args);

#if BUILDFLAG(IS_WIN)
  // CreateProcess cannot run `.cmd` / `.bat` wrappers, so route them through
  // cmd.exe; the allowlist already passed. Security: a direct (no-shell)
  // request keeps its argv verbatim or is refused (P-7); the shell form hands
  // cmd.exe a command line that is the shell's to parse.
  if (IsBatchWrapper(request.exe)) {
    if (!options.use_shell) {
      if (std::optional<WrapperArgProblem> problem =
              FindWrapperArgProblem(request.exe, request.args)) {
        prep.error_code = "WRAPPER_ARGS_NOT_VERBATIM";
        prep.error_message =
            "'" + request.exe.BaseName().AsUTF8Unsafe() +
            "' is a batch wrapper that runs through cmd.exe, which "
            "takes only arguments made of letters, digits and "
            "- _ . / \\ : @ + ~ { }; " +
            (problem->index.has_value()
                 ? "argument " + base::NumberToString(*problem->index + 1)
                 : std::string("its path")) +
            " holds " + problem->what;
        return prep;
      }
    }
    base::FilePath cmd_exe = FindCmdExe(caps);
    if (cmd_exe.empty()) {
      prep.error_code = "NO_COMMAND_INTERPRETER";
      prep.error_message =
          "cmd.exe is required to launch '" + request.exe.AsUTF8Unsafe() +
          "' but could not be located on this host";
      return prep;
    }
    if (options.use_shell) {
      std::vector<std::string> wrapped;
      wrapped.reserve(request.args.size() + 2);
      wrapped.push_back("/C");
      wrapped.push_back(request.exe.AsUTF8Unsafe());
      for (std::string& arg : request.args) {
        wrapped.push_back(std::move(arg));
      }
      request.args = std::move(wrapped);
    } else {
      request.command_line =
          BuildWrapperCommandLine(cmd_exe, request.exe, request.args);
      request.args = {"/D", "/V:OFF", "/S", "/C", request.exe.AsUTF8Unsafe()};
    }
    request.exe = std::move(cmd_exe);
  }
#endif  // BUILDFLAG(IS_WIN)

  request.cwd = options.cwd;
  request.stdin_data = options.stdin_data;

  std::vector<EnvOverride> env_overrides;
  env_overrides.reserve(options.env.size() + 2);
  if (full_environment) {
    env_overrides.push_back({"TERM", "xterm-256color"});
    env_overrides.push_back({"COLORTERM", "truecolor"});
  }
  for (const auto& entry : options.env) {
    env_overrides.push_back({entry->name, entry->value});
  }
  request.env = full_environment
                    ? SafeCommandPolicy::BuildFullEnvironment(env_overrides)
                    : SafeCommandPolicy::BuildSafeEnvironment(env_overrides);
  SafeCommandPolicy::AugmentEnvironmentForResolvedCommand(
      final_command, request.exe, &request.env);
  request.timeout = base::Milliseconds(
      SafeCommandPolicy::ClampTimeoutMs(options.timeout_ms));
  request.max_output_bytes =
      SafeCommandPolicy::ClampMaxOutputBytes(options.max_output_bytes);

  prep.ok = true;
  prep.request = std::move(request);
  return prep;
}

}  // namespace

NexusShellServiceImpl::PendingExec::PendingExec() = default;

NexusShellServiceImpl::PendingExec::~PendingExec() = default;

NexusShellServiceImpl::PendingExec::PendingExec(PendingExec&&) = default;

NexusShellServiceImpl::PendingExec&
NexusShellServiceImpl::PendingExec::operator=(PendingExec&&) = default;

NexusShellServiceImpl::PendingSpawn::PendingSpawn() = default;

NexusShellServiceImpl::PendingSpawn::~PendingSpawn() = default;

NexusShellServiceImpl::PendingSpawn::PendingSpawn(PendingSpawn&&) = default;

NexusShellServiceImpl::PendingSpawn&
NexusShellServiceImpl::PendingSpawn::operator=(PendingSpawn&&) = default;

NexusShellServiceImpl::PendingStreamSpawn::PendingStreamSpawn() = default;

NexusShellServiceImpl::PendingStreamSpawn::~PendingStreamSpawn() = default;

NexusShellServiceImpl::PendingStreamSpawn::PendingStreamSpawn(
    PendingStreamSpawn&&) = default;

NexusShellServiceImpl::PendingStreamSpawn&
NexusShellServiceImpl::PendingStreamSpawn::operator=(PendingStreamSpawn&&) =
    default;

NexusShellServiceImpl::BackgroundEntry::BackgroundEntry() = default;

NexusShellServiceImpl::BackgroundEntry::~BackgroundEntry() = default;

NexusShellServiceImpl::BackgroundEntry::BackgroundEntry(BackgroundEntry&&) =
    default;

NexusShellServiceImpl::BackgroundEntry&
NexusShellServiceImpl::BackgroundEntry::operator=(BackgroundEntry&&) = default;

NexusShellServiceImpl::NexusShellServiceImpl(
    mojo::PendingReceiver<mojom::NexusShellService> receiver)
    : workspace_settings_(ConfinedWorkspaceSettings::ForCurrentUser()) {
  receiver_.Bind(std::move(receiver));
}

NexusShellServiceImpl::~NexusShellServiceImpl() = default;

void NexusShellServiceImpl::GetCapabilities(
    GetCapabilitiesCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (versions_pending_) {
    pending_callbacks_.push_back(std::move(callback));
    return;
  }
  if (cached_capabilities_.has_value()) {
    std::vector<std::string> missing;
    for (const ResolvedTool& tool : cached_capabilities_->tools) {
      if (!tool.available) {
        missing.push_back(tool.id);
      }
    }
    const base::TimeTicks now = base::TimeTicks::Now();
    if (missing.empty() ||
        now - last_capabilities_probe_ < kCapabilitiesReprobeInterval) {
      RespondFromCache(std::move(callback));
      return;
    }
    last_capabilities_probe_ = now;
    RefreshTools(std::move(missing),
                 base::BindOnce(&NexusShellServiceImpl::RespondFromCache,
                                weak_factory_.GetWeakPtr(),
                                std::move(callback)));
    return;
  }

  pending_callbacks_.push_back(std::move(callback));
  EnsureResolveStarted();
}

void NexusShellServiceImpl::RefreshTools(std::vector<std::string> tool_ids,
                                         base::OnceClosure done) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // Same traits as the full probe: `--version` waits on a child.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ShellResolver::ResolveTools, std::move(tool_ids)),
      base::BindOnce(&NexusShellServiceImpl::OnToolsRefreshed,
                     weak_factory_.GetWeakPtr(), std::move(done)));
}

void NexusShellServiceImpl::OnToolsRefreshed(base::OnceClosure done,
                                             std::vector<ResolvedTool> tools) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(cached_capabilities_.has_value());
  ShellResolver::ApplyResolvedTools(std::move(tools),
                                    &*cached_capabilities_);
  std::move(done).Run();
}

void NexusShellServiceImpl::Exec(mojom::ShellSpawnOptionsPtr options,
                                 ExecCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (!options) {
    RunErrorReply(std::move(callback), "INVALID_ARGS",
                  "Exec requires a non-null ShellSpawnOptions",
                  /*install_hint=*/std::string());
    return;
  }

  if (!cached_capabilities_.has_value()) {
    PendingExec pending;
    pending.options = std::move(options);
    pending.callback = std::move(callback);
    pending_execs_.push_back(std::move(pending));
    EnsureResolveStarted();
    return;
  }

  RunExec(std::move(options), std::move(callback));
}

void NexusShellServiceImpl::EnsureResolveStarted() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (resolve_in_flight_) {
    return;
  }
  resolve_in_flight_ = true;

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // WithBaseSyncPrimitives() is required because ShellResolver::Resolve
      // now runs the `--version` probe through RunChildProcess, which calls
      // base::Process::WaitForExitWithTimeout — Chromium classifies the
      // child-process wait as a "base sync primitive" and DCHECKs if the task
      // wasn't declared to allow it (same reason as the Exec path below).
      {base::MayBlock(), base::WithBaseSyncPrimitives()},
      base::BindOnce([]() {
        // The console-host lookup may load a DLL, so it is settled here, on
        // the worker, and read from the cache on the binding sequence.
        PtyConsoleHost::Get();
        return ShellResolver::ResolvePaths();
      }),
      base::BindOnce(&NexusShellServiceImpl::OnResolved,
                     weak_factory_.GetWeakPtr()));
}

void NexusShellServiceImpl::OnResolved(ResolvedCapabilities capabilities) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  cached_capabilities_ = std::move(capabilities);
  last_capabilities_probe_ = base::TimeTicks::Now();
  resolve_in_flight_ = false;

  // A launch needs only the paths. The `--version` runs start a child per
  // tool, one after another, and on a loaded machine they add up to tens of
  // seconds that the first command of a session would otherwise wait out.
  versions_pending_ = true;
  std::vector<std::string> found;
  for (const ResolvedTool& tool : cached_capabilities_->tools) {
    if (tool.available) {
      found.push_back(tool.id);
    }
  }
  RefreshTools(std::move(found),
               base::BindOnce(&NexusShellServiceImpl::OnVersionsProbed,
                              weak_factory_.GetWeakPtr()));

  std::vector<PendingExec> drained_execs;
  drained_execs.swap(pending_execs_);
  for (auto& pending : drained_execs) {
    RunExec(std::move(pending.options), std::move(pending.callback));
  }

  std::vector<PendingSpawn> drained_spawns;
  drained_spawns.swap(pending_spawns_);
  for (auto& pending : drained_spawns) {
    RunSpawn(std::move(pending.options), std::move(pending.callback));
  }

  std::vector<PendingStreamSpawn> drained_stream_spawns;
  drained_stream_spawns.swap(pending_stream_spawns_);
  for (auto& pending : drained_stream_spawns) {
    RunStreamSpawn(std::move(pending.options), std::move(pending.pty_size),
                   std::move(pending.controller), std::move(pending.client),
                   std::move(pending.callback));
  }
}

void NexusShellServiceImpl::OnVersionsProbed() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  versions_pending_ = false;
  last_capabilities_probe_ = base::TimeTicks::Now();
  std::vector<GetCapabilitiesCallback> drained_caps;
  drained_caps.swap(pending_callbacks_);
  for (auto& cb : drained_caps) {
    RespondFromCache(std::move(cb));
  }
}

void NexusShellServiceImpl::RespondFromCache(
    GetCapabilitiesCallback callback) const {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(cached_capabilities_.has_value());
  const ResolvedCapabilities& caps = *cached_capabilities_;

  mojom::ShellResolvedToolPtr default_shell;
  if (caps.default_shell.has_value()) {
    default_shell = ToMojom(*caps.default_shell);
  }

  std::vector<mojom::ShellResolvedToolPtr> tools;
  tools.reserve(caps.tools.size());
  for (const ResolvedTool& tool : caps.tools) {
    tools.push_back(ToMojom(tool));
  }

  const PtyConsoleHostTable& pty = PtyConsoleHost::Get();
  std::move(callback).Run(caps.platform, std::move(default_shell),
                          std::move(tools), caps.command_allowlist,
                          pty.available(), pty.available() ? pty.host : "");
}

void NexusShellServiceImpl::GetConfinementBackend(
    GetConfinementBackendCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  const BridgeConfinementBackend description = DescribeBridgeBackend();
  auto backend = mojom::ConfinementBackend::New();
  backend->id = description.id;
  backend->available = description.available;
  backend->unavailable_reason = description.unavailable_reason;
  for (ConfinementLevel level : description.levels) {
    backend->levels.push_back(level == ConfinementLevel::kReadOnly
                                  ? mojom::ConfinementLevel::kReadOnly
                                  : mojom::ConfinementLevel::kWorkspaceWrite);
  }
  backend->unsupported_shells = description.unsupported_shells;
  backend->enforcement = description.enforcement;
  backend->confines = mojom::ConfinementConfines::New();
  backend->confines->writes = description.confines_writes;
  backend->confines->reads = description.confines_reads;
  backend->confines->network = description.confines_network;
  backend->preparation = description.preparation;
  backend->gaps = description.gaps;
  backend->denial_signatures = description.denial_signatures;
  backend->model_notes = description.model_notes;
  backend->temp_variables = description.temp_variables;
  backend->shapes = description.shapes;
  backend->default_shape = description.default_shape;
  backend->options = description.options;
  for (const auto& [shape, gaps] : description.gaps_by_shape) {
    backend->gaps_by_shape[shape] = gaps;
  }
  for (const auto& [shape, notes] : description.model_notes_by_shape) {
    backend->model_notes_by_shape[shape] = notes;
  }
  std::move(callback).Run(std::move(backend));
}

void NexusShellServiceImpl::PrepareWorkspace(
    const base::FilePath& root,
    mojom::ConfinementShape shape,
    bool deny_local_low,
    mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
    PrepareWorkspaceCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  StartWorkspaceOp(/*prepare=*/true, root, FromMojom(shape), deny_local_low,
                   std::move(observer), std::move(callback));
}

void NexusShellServiceImpl::RevokeWorkspace(
    const base::FilePath& root,
    mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
    RevokeWorkspaceCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  StartWorkspaceOp(/*prepare=*/false, root, kDefaultConfinementShape,
                   /*deny_local_low=*/false, std::move(observer),
                   std::move(callback));
}

void NexusShellServiceImpl::IsWorkspacePrepared(
    const base::FilePath& root,
    mojom::ConfinementShape shape,
    IsWorkspacePreparedCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (root.empty() || !root.IsAbsolute()) {
    auto readiness = mojom::WorkspaceReadiness::New();
    readiness->reason = "not-prepared";
    std::move(callback).Run(std::move(readiness));
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&ReadinessForBridge, root, FromMojom(shape),
                     workspace_settings_),
      base::BindOnce(
          [](IsWorkspacePreparedCallback callback,
             WorkspaceReadiness readiness) {
            auto out = mojom::WorkspaceReadiness::New();
            out->prepared = readiness.prepared;
            out->reason = std::move(readiness.reason);
            for (ConfinementShape served : readiness.prepared_shapes) {
              out->prepared_shapes.push_back(ToMojom(served));
            }
            out->deny_local_low = readiness.deny_local_low;
            std::move(callback).Run(std::move(out));
          },
          std::move(callback)));
}

void NexusShellServiceImpl::CancelWorkspacePrepare(
    const base::FilePath& root,
    CancelWorkspacePrepareCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const base::FilePath::StringType key = FoldGrantPath(root);
  auto it = cancel_flags_.find(key);
  if (it != cancel_flags_.end()) {
    for (const auto& flag : it->second) {
      flag->store(true);
    }
  }
  std::move(callback).Run();
}

void NexusShellServiceImpl::StartWorkspaceOp(
    bool prepare,
    const base::FilePath& root,
    ConfinementShape shape,
    bool deny_local_low,
    mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
    base::OnceCallback<void(mojom::WorkspacePrepareResultPtr)> done) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (root.empty() || !root.IsAbsolute()) {
    auto result = mojom::WorkspacePrepareResult::New();
    result->reason = "not-a-directory";
    std::move(done).Run(std::move(result));
    return;
  }

  const base::FilePath::StringType key = FoldGrantPath(root);
  if (!key.empty() && cancel_flags_.find(key) != cancel_flags_.end()) {
    auto result = mojom::WorkspacePrepareResult::New();
    result->reason = "workspace-busy";
    std::move(done).Run(std::move(result));
    return;
  }

  scoped_refptr<base::SequencedTaskRunner> binding_runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  auto op_observer = std::make_shared<WorkspaceOpObserver>(
      std::move(observer), std::move(binding_runner));
  base::RepeatingCallback<void(uint64_t, uint64_t)> progress =
      op_observer->progress_callback();
  auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
  if (!key.empty()) {
    cancel_flags_[key].push_back(cancel_flag);
  }
  base::RepeatingCallback<bool()> cancelled = base::BindRepeating(
      [](std::shared_ptr<std::atomic<bool>> flag) { return flag->load(); },
      cancel_flag);
  const ConfinedWorkspaceSettings settings = workspace_settings_;

  base::OnceCallback<BridgePrepareOutcome()> work;
  if (prepare) {
    work = base::BindOnce(&PrepareWorkspaceForBridge, root, settings, shape,
                          deny_local_low, progress, cancelled);
  } else {
    work = base::BindOnce(&RevokeWorkspaceForBridge, root, settings, progress,
                          cancelled);
  }
  work = base::BindOnce(
      [](std::shared_ptr<WorkspaceOpObserver> observer,
         base::OnceCallback<BridgePrepareOutcome()> work) {
        BridgePrepareOutcome outcome = std::move(work).Run();
        observer->Flush(outcome.objects_done, outcome.objects_failed);
        return outcome;
      },
      op_observer, std::move(work));
  if (workspace_op_gate_) {
    work = base::BindOnce(
        [](WorkspaceOpGate gate,
           base::OnceCallback<BridgePrepareOutcome()> work) {
          gate.Run(WorkspaceOpStage::kBeforeWork);
          BridgePrepareOutcome outcome = std::move(work).Run();
          gate.Run(WorkspaceOpStage::kAfterWork);
          return outcome;
        },
        workspace_op_gate_, std::move(work));
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // The walk of a large tree can take minutes; it never runs on the
      // binding sequence.
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      std::move(work),
      base::BindOnce(&NexusShellServiceImpl::OnWorkspaceOpDone,
                     weak_factory_.GetWeakPtr(), prepare, root, shape,
                     cancel_flag, std::move(op_observer), std::move(done)));
}

void NexusShellServiceImpl::OnWorkspaceOpDone(
    bool prepare,
    const base::FilePath& root,
    ConfinementShape shape,
    std::shared_ptr<std::atomic<bool>> cancel_flag,
    std::shared_ptr<WorkspaceOpObserver> observer,
    base::OnceCallback<void(mojom::WorkspacePrepareResultPtr)> done,
    BridgePrepareOutcome outcome) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  // A cancel that reached this sequence before the answer wins over a walk
  // that finished first: what the prepare wrote is taken back, and the root
  // stays busy until that is done (F-44 R39). A prepare that wrote nothing
  // found the root prepared already; there is nothing to undo.
  if (prepare && outcome.ready && outcome.changed && cancel_flag->load()) {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
        base::BindOnce(&UndoCancelledPrepareForBridge, root,
                       workspace_settings_, std::move(outcome)),
        base::BindOnce(&NexusShellServiceImpl::OnWorkspaceOpDone,
                       weak_factory_.GetWeakPtr(), prepare, root, shape,
                       cancel_flag, std::move(observer), std::move(done)));
    return;
  }

  const base::FilePath::StringType key = FoldGrantPath(root);
  if (!key.empty()) {
    auto flags = cancel_flags_.find(key);
    if (flags != cancel_flags_.end()) {
      std::erase(flags->second, cancel_flag);
      if (flags->second.empty()) {
        cancel_flags_.erase(flags);
      }
    }
    if (prepare && outcome.ready) {
      prepared_workspaces_[key] = ShapesServedAfterPrepare(shape);
    } else {
      prepared_workspaces_.erase(key);
    }
  }

  auto result = mojom::WorkspacePrepareResult::New();
  result->ready = outcome.ready;
  result->reason = std::move(outcome.reason);
  result->system_error = outcome.system_error;
  result->changed = outcome.changed;
  result->objects_done = outcome.objects_done;
  result->objects_failed = outcome.objects_failed;
  for (base::FilePath& path : outcome.failed_objects) {
    result->failed_objects.push_back(std::move(path));
  }
  std::move(done).Run(std::move(result));
}

SessionTempDir* NexusShellServiceImpl::SessionTempDirFor(
    const std::string& session_id,
    const base::FilePath& workspace_root,
    std::string* error_code,
    std::string* error_message) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = session_temp_dirs_.find(session_id);
  if (it != session_temp_dirs_.end()) {
    return &it->second;
  }
  CreatedSessionTempDir created =
      SessionTempDir::Create(workspace_settings_, workspace_root);
  if (!created.dir.has_value()) {
    *error_code = "CONFINEMENT_SETUP_FAILED";
    *error_message = created.result.reason.empty()
                         ? "the session's temporary directory could not be made"
                         : created.result.reason;
    return nullptr;
  }
  auto inserted =
      session_temp_dirs_.emplace(session_id, std::move(*created.dir));
  return &inserted.first->second;
}

bool NexusShellServiceImpl::ApplyWriteGuard(
    const mojom::ShellSpawnOptions& options,
    ChildProcessRequest* request,
    std::string* error_message) {
  if (!options.write_guard) {
    return true;
  }
  // Security: one call is confined or guarded, never both; the bridge
  // refuses the pair too.
  if (request->confinement) {
    *error_message = "a confined call cannot also ask for the write guard";
    return false;
  }
  if (options.write_guard->allow.empty()) {
    *error_message = "guard.allow must name at least one folder";
    return false;
  }
  for (const base::FilePath& rule : options.write_guard->allow) {
    if (!rule.IsAbsolute() || rule.ReferencesParent()) {
      *error_message = "guard.allow entries must be absolute paths";
      return false;
    }
  }
  request->write_guard_allow = options.write_guard->allow;
  request->write_guard_protect = options.write_guard->protect;
  request->write_guard_exempt = options.write_guard->exempt;
  return true;
}

bool NexusShellServiceImpl::ApplyConfinement(
    const mojom::ConfinementPolicy& policy,
    ChildProcessRequest* request,
    std::string* error_code,
    std::string* error_message) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (policy.level == mojom::ConfinementLevel::kNone) {
    return true;
  }
  if (policy.level == mojom::ConfinementLevel::kReadOnly) {
    *error_code = "CONFINEMENT_UNAVAILABLE";
    *error_message =
        "this host's confinement backend cannot run a command read-only";
    return false;
  }
  if (policy.session_id.empty()) {
    *error_code = "INVALID_ARGS";
    *error_message = "confinement.session_id must be a non-empty string";
    return false;
  }
  if (policy.workspace_root.empty() || !policy.workspace_root.IsAbsolute()) {
    *error_code = "INVALID_ARGS";
    *error_message = "confinement.workspace_root must be an absolute path";
    return false;
  }

  const ConfinementShape shape = FromMojom(policy.shape);
  const base::FilePath::StringType key = FoldGrantPath(policy.workspace_root);
  auto known = prepared_workspaces_.find(key);
  // Security: the fence holds only while its entries lead the root's list,
  // which another tool or another service may change at any time, so a
  // fenced call reads the root again rather than trusting what was seen.
  if (shape == ConfinementShape::kFence ||
      known == prepared_workspaces_.end() ||
      !std::ranges::contains(known->second, shape)) {
    ConfinedWorkspaceSettings root_only = workspace_settings_;
    root_only.local_low_dir.clear();
    WorkspaceReadiness readiness =
        ReadinessForBridge(policy.workspace_root, shape, root_only);
    if (!readiness.prepared) {
      // Fails closed; the runtime prepares the root for this shape and calls
      // again (F-44).
      if (readiness.reason == "workspace-shape-mismatch") {
        *error_code = "WORKSPACE_SHAPE_MISMATCH";
        *error_message =
            std::string("the workspace is prepared for another shape than ") +
            ConfinementShapeId(shape);
      } else {
        *error_code = "WORKSPACE_NOT_PREPARED";
        *error_message =
            "the workspace is not prepared for a confined command";
      }
      return false;
    }
    if (!key.empty()) {
      prepared_workspaces_[key] = std::move(readiness.prepared_shapes);
    }
  }

  SessionTempDir* temp = SessionTempDirFor(
      policy.session_id, policy.workspace_root, error_code, error_message);
  if (!temp) {
    return false;
  }

  base::expected<ConfinedLaunch, std::string> launch = PrepareConfinedLaunch(
      ConfinementLevel::kWorkspaceWrite, policy.workspace_root, temp->path(),
      shape);
  if (!launch.has_value()) {
    *error_code = "CONFINEMENT_UNAVAILABLE";
    *error_message = launch.error();
    return false;
  }
  request->confinement = std::move(*launch);
  // F-44 R32: a tool's cache and scratch files need no escalation.
  for (const char* name :
       {"TMP", "TEMP", "npm_config_cache", "PIP_CACHE_DIR"}) {
#if BUILDFLAG(IS_WIN)
    request->env[base::ASCIIToWide(name)] = temp->path().value();
#else
    request->env[name] = temp->path().value();
#endif
  }
  return true;
}

void NexusShellServiceImpl::RunExec(mojom::ShellSpawnOptionsPtr options,
                                    ExecCallback callback,
                                    bool refreshed) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(cached_capabilities_.has_value());

  // Validate + resolve into a runnable request (shared with Spawn).
  PreparedExec prep = PrepareExec(*options, *cached_capabilities_);
  if (!prep.ok && !refreshed && !prep.missing_tool_id.empty()) {
    RefreshTools({prep.missing_tool_id},
                 base::BindOnce(&NexusShellServiceImpl::RunExec,
                                weak_factory_.GetWeakPtr(), std::move(options),
                                std::move(callback), /*refreshed=*/true));
    return;
  }
  if (!prep.ok) {
    // Surface the install hint when the missing-binary case fires; for
    // other error codes the hint is empty and the helper omits it.
    RunErrorReply(std::move(callback), prep.error_code, prep.error_message,
                  prep.install_hint);
    return;
  }
  ChildProcessRequest request = std::move(prep.request);

  if (options->confinement) {
    std::string code;
    std::string message;
    if (!ApplyConfinement(*options->confinement, &request, &code, &message)) {
      RunErrorReply(std::move(callback), code, message,
                    /*install_hint=*/std::string());
      return;
    }
  }
  {
    std::string message;
    if (!ApplyWriteGuard(*options, &request, &message)) {
      RunErrorReply(std::move(callback), "INVALID_ARGS", message,
                    /*install_hint=*/std::string());
      return;
    }
  }

  const base::TimeTicks dispatch_start = base::TimeTicks::Now();

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // WithBaseSyncPrimitives() is required because RunChildProcess
      // (via child_process_runner.cc) calls
      // base::Process::WaitForExitWithTimeout — Chromium classifies the
      // child-process wait as a "base sync primitive" and DCHECKs at
      // base/threading/thread_restrictions.cc:166 if the task wasn't
      // declared to allow it. Without this trait, every Bash invocation
      // crashes the utility process on first wait.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      // Foreground Exec is never killed out-of-band — no kill handle needed.
      base::BindOnce(&RunChildProcess, std::move(request),
                     base::OnceCallback<void(ChildProcessKillHandle)>()),
      base::BindOnce(
          [](ExecCallback callback, base::TimeTicks dispatch_start,
             ChildProcessOutcome outcome) {
            if (!outcome.launched) {
              // Launch failures past the policy check are infrastructure
              // problems (couldn't open temp files, OS rejected fork);
              // there is no install hint we can offer.
              std::move(callback).Run(/*ok=*/false, /*result=*/nullptr,
                                      outcome.launch_error_code,
                                      outcome.launch_error_message,
                                      /*install_hint=*/std::nullopt);
              return;
            }

            // Total wall-clock from the time the binding sequence
            // dispatched the work — includes thread-pool queueing,
            // not just child runtime. Surfaces queueing pressure to
            // the LLM ("why is this slow?") without needing per-call
            // tracing.
            const base::TimeDelta total =
                base::TimeTicks::Now() - dispatch_start;
            std::move(callback).Run(/*ok=*/true,
                                    ToMojomExecResult(outcome, total),
                                    /*error_code=*/std::nullopt,
                                    /*error_message=*/std::nullopt,
                                    /*install_hint=*/std::nullopt);
          },
          std::move(callback), dispatch_start));
}

void NexusShellServiceImpl::Spawn(mojom::ShellSpawnOptionsPtr options,
                                  SpawnCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (!options) {
    std::move(callback).Run(/*ok=*/false, /*shell_id=*/std::nullopt,
                            "INVALID_ARGS",
                            "Spawn requires a non-null ShellSpawnOptions",
                            /*install_hint=*/std::nullopt);
    return;
  }

  // Queue until the first capability probe finishes (mirrors Exec).
  if (!cached_capabilities_.has_value()) {
    PendingSpawn pending;
    pending.options = std::move(options);
    pending.callback = std::move(callback);
    pending_spawns_.push_back(std::move(pending));
    EnsureResolveStarted();
    return;
  }

  RunSpawn(std::move(options), std::move(callback));
}

void NexusShellServiceImpl::RunSpawn(mojom::ShellSpawnOptionsPtr options,
                                     SpawnCallback callback,
                                     bool refreshed) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(cached_capabilities_.has_value());

  // Same validation / allowlist / cwd / shell-rewrite as the foreground
  // path. Pre-launch rejections reply with error_* and no shell_id.
  PreparedExec prep = PrepareExec(*options, *cached_capabilities_);
  if (!prep.ok && !refreshed && !prep.missing_tool_id.empty()) {
    RefreshTools({prep.missing_tool_id},
                 base::BindOnce(&NexusShellServiceImpl::RunSpawn,
                                weak_factory_.GetWeakPtr(), std::move(options),
                                std::move(callback), /*refreshed=*/true));
    return;
  }
  if (!prep.ok) {
    std::optional<std::string> hint;
    if (!prep.install_hint.empty()) {
      hint = prep.install_hint;
    }
    std::move(callback).Run(/*ok=*/false, /*shell_id=*/std::nullopt,
                            prep.error_code, prep.error_message, hint);
    return;
  }

  if (options->confinement) {
    std::string code;
    std::string message;
    if (!ApplyConfinement(*options->confinement, &prep.request, &code,
                          &message)) {
      std::move(callback).Run(/*ok=*/false, /*shell_id=*/std::nullopt, code,
                              message, /*install_hint=*/std::nullopt);
      return;
    }
  }
  {
    std::string message;
    if (!ApplyWriteGuard(*options, &prep.request, &message)) {
      std::move(callback).Run(/*ok=*/false, /*shell_id=*/std::nullopt,
                              "INVALID_ARGS", message,
                              /*install_hint=*/std::nullopt);
      return;
    }
  }

  // Bound memory: evict the oldest COMPLETED entry when at capacity.
  // Running entries are never evicted (their outcome is still pending).
  if (background_.size() >= kMaxBackgroundEntries) {
    for (auto it = background_.begin(); it != background_.end(); ++it) {
      if (!it->second.running) {
        background_.erase(it);
        break;
      }
    }
  }

  // Allocate a handle + tracking entry, then reply IMMEDIATELY — the
  // process runs to completion on a worker while the caller's turn
  // continues. The model polls via ReadBackgroundOutput(shell_id).
  std::string shell_id =
      base::StrCat({"bg_", base::Uuid::GenerateRandomV4().AsLowercaseString()});
  background_[shell_id] = BackgroundEntry{};

  std::move(callback).Run(/*ok=*/true, shell_id, /*error_code=*/std::nullopt,
                          /*error_message=*/std::nullopt,
                          /*install_hint=*/std::nullopt);

  const base::TimeTicks dispatch_start = base::TimeTicks::Now();
  // Capture the live child's tree-kill handle at launch — bounced back to this
  // binding sequence — so `Kill(shell_id)` can terminate the whole descendant
  // tree while it runs.
  scoped_refptr<base::SequencedTaskRunner> binding_runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  auto on_launched = base::BindPostTask(
      binding_runner,
      base::BindOnce(&NexusShellServiceImpl::OnBackgroundLaunched,
                     weak_factory_.GetWeakPtr(), shell_id));
  auto on_output = base::BindPostTask(
      binding_runner,
      base::BindRepeating(&NexusShellServiceImpl::OnBackgroundOutput,
                          weak_factory_.GetWeakPtr(), shell_id));
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      // WithBaseSyncPrimitives(): RunChildProcess waits on the child —
      // same trait requirement as the Exec path.
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&RunChildProcessWithOutput, std::move(prep.request),
                     std::move(on_launched), std::move(on_output)),
      base::BindOnce(&NexusShellServiceImpl::OnBackgroundComplete,
                     weak_factory_.GetWeakPtr(), shell_id, dispatch_start));
}

void NexusShellServiceImpl::OnBackgroundComplete(
    std::string shell_id,
    base::TimeTicks dispatch_start,
    ChildProcessOutcome outcome) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = background_.find(shell_id);
  if (it == background_.end()) {
    // Entry was evicted while the process ran — nothing to record.
    return;
  }
  it->second.running = false;
  it->second.duration = base::TimeTicks::Now() - dispatch_start;
  // If this child died because `Kill` actually terminated it, the runner may
  // observe a "normal" exit — force the killed flag so ReadBackgroundOutput
  // reports `exit.killed = true`.
  if (it->second.kill_issued) {
    outcome.killed = true;
    outcome.timed_out = false;
  }
  it->second.stdout_so_far = outcome.stdout_bytes;
  it->second.stderr_so_far = outcome.stderr_bytes;
  it->second.stdout_truncated_so_far = outcome.stdout_truncated;
  it->second.stderr_truncated_so_far = outcome.stderr_truncated;
  it->second.outcome = std::move(outcome);
  it->second.kill_handle = ChildProcessKillHandle();  // release tree-kill handle
}

void NexusShellServiceImpl::OnBackgroundLaunched(
    std::string shell_id,
    ChildProcessKillHandle kill_handle) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = background_.find(shell_id);
  if (it == background_.end() || !it->second.running) {
    // Evicted, or the child already completed before the handle arrived —
    // the handle is no longer useful.
    return;
  }
  it->second.launch_observed = true;
  if (it->second.kill_requested) {
    // `Kill` raced ahead of launch — terminate now (it couldn't earlier
    // because no tree handle was stored yet).
    if (TerminateBackgroundTree(kill_handle)) {
      it->second.kill_issued = true;
    }
    return;
  }
  it->second.kill_handle = std::move(kill_handle);
}

void NexusShellServiceImpl::OnBackgroundOutput(std::string shell_id,
                                               bool is_stdout,
                                               std::vector<uint8_t> bytes,
                                               bool truncated) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = background_.find(shell_id);
  if (it == background_.end() || !it->second.running) {
    return;
  }
  if (is_stdout) {
    it->second.stdout_so_far = std::move(bytes);
    it->second.stdout_truncated_so_far = truncated;
  } else {
    it->second.stderr_so_far = std::move(bytes);
    it->second.stderr_truncated_so_far = truncated;
  }
}

void NexusShellServiceImpl::Kill(const std::string& shell_id,
                                 KillCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  auto it = background_.find(shell_id);
  if (it == background_.end()) {
    std::move(callback).Run(/*found=*/false, /*was_running=*/false);
    return;
  }
  if (!it->second.running) {
    // Already terminal — idempotent no-op.
    std::move(callback).Run(/*found=*/true, /*was_running=*/false);
    return;
  }
  // Mark first so a handle that lands AFTER this (the launch/Kill race) is
  // terminated by OnBackgroundLaunched. OnBackgroundComplete forces the killed
  // flag only if tree termination was actually issued.
  it->second.kill_requested = true;
  if (it->second.launch_observed && !it->second.kill_handle.IsValid()) {
    std::move(callback).Run(/*found=*/true, /*was_running=*/false);
    return;
  }
  if (it->second.kill_handle.IsValid()) {
    // Best-effort, non-blocking tree termination; the worker's WaitForExit
    // observes the death and OnBackgroundComplete records the forced-killed
    // outcome. The temp-file output captured up to the kill is still read back
    // there.
    if (!TerminateBackgroundTree(it->second.kill_handle)) {
      std::move(callback).Run(/*found=*/true, /*was_running=*/false);
      return;
    }
    it->second.kill_issued = true;
  }
  std::move(callback).Run(/*found=*/true, /*was_running=*/true);
}

void NexusShellServiceImpl::ReadBackgroundOutput(
    const std::string& shell_id,
    ReadBackgroundOutputCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  auto out = mojom::ShellBackgroundOutput::New();
  auto it = background_.find(shell_id);
  if (it == background_.end()) {
    out->found = false;
    out->running = false;
    out->stdout_buffer = mojo_base::BigBuffer();
    out->stderr_buffer = mojo_base::BigBuffer();
    std::move(callback).Run(std::move(out));
    return;
  }

  out->found = true;
  out->running = it->second.running;

  if (it->second.running || !it->second.outcome.has_value()) {
    // Still executing — return the latest accumulated snapshots collected by
    // the runner from the temp files. Exit stays null until completion.
    out->stdout_buffer = BytesToBigBuffer(it->second.stdout_so_far);
    out->stderr_buffer = BytesToBigBuffer(it->second.stderr_so_far);
    out->stdout_truncated = it->second.stdout_truncated_so_far;
    out->stderr_truncated = it->second.stderr_truncated_so_far;
    std::move(callback).Run(std::move(out));
    return;
  }

  const ChildProcessOutcome& o = *it->second.outcome;
  auto exit = mojom::ShellExitInfo::New();
  exit->duration_ms =
      static_cast<uint64_t>(it->second.duration.InMilliseconds());

  if (!o.launched) {
    // Launch failed after Spawn already returned the shell_id — surface the infra
    // error through stderr + a non-zero exit so the JS poller delivers it as a
    // background-shell failure. `killed` is reserved for explicit Stop/timeout.
    std::string msg =
        base::StrCat({o.launch_error_code, ": ", o.launch_error_message});
    std::vector<uint8_t> bytes(msg.begin(), msg.end());
    out->stderr_buffer = BytesToBigBuffer(bytes);
    out->stdout_buffer = mojo_base::BigBuffer();
    exit->code = -1;
  } else {
    out->stdout_buffer = BytesToBigBuffer(o.stdout_bytes);
    out->stderr_buffer = BytesToBigBuffer(o.stderr_bytes);
    out->stdout_truncated = o.stdout_truncated;
    out->stderr_truncated = o.stderr_truncated;
    exit->code = o.code;
    exit->signal = o.signal;
    exit->timed_out = o.timed_out;
    exit->killed = o.killed;
  }
  if (o.write_guard) {
    exit->write_guard = WriteGuardFactsToMojom(*o.write_guard);
  }
  out->exit = std::move(exit);
  std::move(callback).Run(std::move(out));
}

void NexusShellServiceImpl::StreamSpawn(
    mojom::ShellSpawnOptionsPtr options,
    mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
    mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
    StreamSpawnCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (!options) {
    std::move(callback).Run(/*ok=*/false, "INVALID_ARGS",
                            "StreamSpawn requires a non-null ShellSpawnOptions",
                            /*install_hint=*/std::nullopt);
    return;
  }

  // Queue until the first capability probe finishes (mirrors Exec/Spawn).
  if (!cached_capabilities_.has_value()) {
    PendingStreamSpawn pending;
    pending.options = std::move(options);
    pending.controller = std::move(controller);
    pending.client = std::move(client);
    pending.callback = std::move(callback);
    pending_stream_spawns_.push_back(std::move(pending));
    EnsureResolveStarted();
    return;
  }

  RunStreamSpawn(std::move(options), /*pty_size=*/nullptr,
                 std::move(controller), std::move(client),
                 std::move(callback));
}

void NexusShellServiceImpl::StreamSpawnPty(
    mojom::ShellSpawnOptionsPtr options,
    mojom::PtySizePtr size,
    mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
    mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
    StreamSpawnPtyCallback callback) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);

  if (!options || !size) {
    std::move(callback).Run(
        /*ok=*/false, "INVALID_ARGS",
        "StreamSpawnPty requires a non-null ShellSpawnOptions and PtySize",
        /*install_hint=*/std::nullopt);
    return;
  }
  if (size->cols < 1 || size->cols > kMaxPtyCells || size->rows < 1 ||
      size->rows > kMaxPtyCells) {
    std::move(callback).Run(/*ok=*/false, "INVALID_ARGS",
                            "pty cols and rows must be within 1..1000",
                            /*install_hint=*/std::nullopt);
    return;
  }

  if (!cached_capabilities_.has_value()) {
    PendingStreamSpawn pending;
    pending.options = std::move(options);
    pending.pty_size = std::move(size);
    pending.controller = std::move(controller);
    pending.client = std::move(client);
    pending.callback = std::move(callback);
    pending_stream_spawns_.push_back(std::move(pending));
    EnsureResolveStarted();
    return;
  }

  RunStreamSpawn(std::move(options), std::move(size), std::move(controller),
                 std::move(client), std::move(callback));
}

#if BUILDFLAG(IS_WIN)
void NexusShellServiceImpl::SetPtyChildFactoryForTesting(
    PtyChildFactory factory) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  pty_child_factory_ = std::move(factory);
}
#endif

void NexusShellServiceImpl::SetLocalLowDirForTesting(
    const base::FilePath& dir) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  workspace_settings_.local_low_dir = dir;
}

void NexusShellServiceImpl::SetWorkspaceOpGateForTesting(
    WorkspaceOpGate gate) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  workspace_op_gate_ = std::move(gate);
}

void NexusShellServiceImpl::RunStreamSpawn(
    mojom::ShellSpawnOptionsPtr options,
    mojom::PtySizePtr pty_size,
    mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
    mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
    StreamSpawnCallback callback,
    bool refreshed) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  CHECK(cached_capabilities_.has_value());

  // A pty child needs a console host; without one the guest never asks, so
  // this is a programming error on its side, not an install problem.
  const PtyConsoleHostTable& pty_table = PtyConsoleHost::Get();
  if (pty_size && !pty_table.available()) {
    std::move(callback).Run(/*ok=*/false, "PTY_UNSUPPORTED",
                            "this host has no pseudoconsole",
                            /*install_hint=*/std::nullopt);
    return;
  }

  if (pty_size && options->write_guard) {
    std::move(callback).Run(
        /*ok=*/false, "INVALID_ARGS",
        "a pseudoconsole child is not a shell call and is never guarded",
        /*install_hint=*/std::nullopt);
    return;
  }

  if (pty_size && options->confinement &&
      options->confinement->level != mojom::ConfinementLevel::kNone) {
    std::move(callback).Run(
        /*ok=*/false, "INVALID_ARGS",
        "a pseudoconsole child is not a shell call and is never confined",
        /*install_hint=*/std::nullopt);
    return;
  }

  // Identical allowlist / cwd / shell-rewrite policy as Exec/Spawn; the env
  // is the agent baseline for a pipe child and the person's own for a pty
  // child. `stdin_data` / `timeout_ms` in the request are ignored for
  // streaming (live pipes + controller-driven lifetime).
  PreparedExec prep = PrepareExec(*options, *cached_capabilities_,
                                  /*full_environment=*/!!pty_size);
  if (!prep.ok && !refreshed && !prep.missing_tool_id.empty()) {
    RefreshTools({prep.missing_tool_id},
                 base::BindOnce(&NexusShellServiceImpl::RunStreamSpawn,
                                weak_factory_.GetWeakPtr(), std::move(options),
                                std::move(pty_size), std::move(controller),
                                std::move(client), std::move(callback),
                                /*refreshed=*/true));
    return;
  }
  if (!prep.ok) {
    std::optional<std::string> hint;
    if (!prep.install_hint.empty()) {
      hint = prep.install_hint;
    }
    std::move(callback).Run(/*ok=*/false, prep.error_code, prep.error_message,
                            hint);
    return;
  }

  if (options->confinement) {
    std::string code;
    std::string message;
    if (!ApplyConfinement(*options->confinement, &prep.request, &code,
                          &message)) {
      std::move(callback).Run(/*ok=*/false, code, message,
                              /*install_hint=*/std::nullopt);
      return;
    }
  }
  {
    std::string message;
    if (!ApplyWriteGuard(*options, &prep.request, &message)) {
      std::move(callback).Run(/*ok=*/false, "INVALID_ARGS", message,
                              /*install_hint=*/std::nullopt);
      return;
    }
  }

  const uint64_t id = next_streaming_id_++;
  base::OnceClosure on_closed =
      base::BindOnce(&NexusShellServiceImpl::OnStreamingChildClosed,
                     weak_factory_.GetWeakPtr(), id);
  base::OnceClosure start;
  if (pty_size) {
#if BUILDFLAG(IS_WIN)
    std::unique_ptr<PtyChildProcess> child =
        pty_child_factory_
            ? pty_child_factory_.Run(std::move(prep.request), pty_size->cols,
                                     pty_size->rows, pty_table,
                                     std::move(controller), std::move(client),
                                     std::move(on_closed))
            : std::make_unique<PtyChildProcess>(
                  std::move(prep.request), pty_size->cols, pty_size->rows,
                  pty_table, std::move(controller), std::move(client),
                  std::move(on_closed));
    start = base::BindOnce(&PtyChildProcess::Start,
                           base::Unretained(child.get()));
    streaming_children_[id] = std::move(child);
#else
    std::move(callback).Run(/*ok=*/false, "PTY_UNSUPPORTED",
                            "pseudoconsole children are Windows-only",
                            /*install_hint=*/std::nullopt);
    return;
#endif
  } else {
    auto child = std::make_unique<StreamingChildProcess>(
        std::move(prep.request), std::move(controller), std::move(client),
        std::move(on_closed));
    start = base::BindOnce(&StreamingChildProcess::Start,
                           base::Unretained(child.get()));
    streaming_children_[id] = std::move(child);
  }

  // Reply BEFORE Start() so the browser can bind its controller Remote and
  // begin pipelining WriteStdin (queued internally until launch finishes).
  std::move(callback).Run(/*ok=*/true, /*error_code=*/std::nullopt,
                          /*error_message=*/std::nullopt,
                          /*install_hint=*/std::nullopt);
  std::move(start).Run();
}

void NexusShellServiceImpl::OnStreamingChildClosed(uint64_t id) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // The child fired its own OnExit before invoking this; we erase the
  // unique_ptr here. Post the erase so we never destroy the object from
  // within its own synchronous call frame.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<NexusShellServiceImpl> self, uint64_t id) {
            if (self) {
              self->streaming_children_.erase(id);
            }
          },
          weak_factory_.GetWeakPtr(), id));
}

}  // namespace nexus
