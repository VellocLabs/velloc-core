// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_NEXUS_SHELL_SERVICE_IMPL_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_NEXUS_SHELL_SERVICE_IMPL_H_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/sequence_checker.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "build/build_config.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "custom_browser/utility/nexus/shell/pty_console_host.h"
#include "custom_browser/utility/nexus/shell/sandbox/confinement_bridge.h"
#include "custom_browser/utility/nexus/shell/sandbox/session_temp_dir.h"
#include "custom_browser/utility/nexus/shell/shell_resolver.h"
#include "custom_browser/utility/nexus/shell/streaming_child_process.h"

#if BUILDFLAG(IS_WIN)
#include "custom_browser/utility/nexus/shell/pty_child_process.h"
#endif
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"

namespace nexus {

// Implementation of `nexus.mojom.NexusShellService` in a utility process.
// Probes and child invocations block, so they run on MayBlock tasks; the Mojo
// sequence only routes. `GetCapabilities` is cached for the process lifetime
// and requests before the first probe are queued.
class NexusShellServiceImpl : public mojom::NexusShellService {
 public:
  // A GetCapabilities answered from the cache re-probes the tools cached as
  // missing at most this often; Exec / Spawn / StreamSpawn re-probe a missing
  // tool they name on every call.
  static constexpr base::TimeDelta kCapabilitiesReprobeInterval =
      base::Seconds(10);

  // For self-owned bindings (the production path used from
  // `services::RunNexusShellService`).
  explicit NexusShellServiceImpl(
      mojo::PendingReceiver<mojom::NexusShellService> receiver);

  NexusShellServiceImpl(const NexusShellServiceImpl&) = delete;
  NexusShellServiceImpl& operator=(const NexusShellServiceImpl&) = delete;

  ~NexusShellServiceImpl() override;

  // mojom::NexusShellService:
  void GetCapabilities(GetCapabilitiesCallback callback) override;
  void Exec(mojom::ShellSpawnOptionsPtr options,
            ExecCallback callback) override;
  void Spawn(mojom::ShellSpawnOptionsPtr options,
             SpawnCallback callback) override;
  void ReadBackgroundOutput(const std::string& shell_id,
                            ReadBackgroundOutputCallback callback) override;
  void Kill(const std::string& shell_id, KillCallback callback) override;
  void StreamSpawn(
      mojom::ShellSpawnOptionsPtr options,
      mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
      mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
      StreamSpawnCallback callback) override;
  void StreamSpawnPty(
      mojom::ShellSpawnOptionsPtr options,
      mojom::PtySizePtr size,
      mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
      mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
      StreamSpawnPtyCallback callback) override;
  void GetConfinementBackend(GetConfinementBackendCallback callback) override;
  void PrepareWorkspace(
      const base::FilePath& root,
      mojom::ConfinementShape shape,
      bool deny_local_low,
      mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
      PrepareWorkspaceCallback callback) override;
  void IsWorkspacePrepared(const base::FilePath& root,
                           mojom::ConfinementShape shape,
                           IsWorkspacePreparedCallback callback) override;
  void RevokeWorkspace(
      const base::FilePath& root,
      mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
      RevokeWorkspaceCallback callback) override;
  void CancelWorkspacePrepare(const base::FilePath& root,
                              CancelWorkspacePrepareCallback callback) override;

#if BUILDFLAG(IS_WIN)
  // Builds the pseudoconsole child `StreamSpawnPty` starts (F-31); the seam
  // a POSIX backend or a test replaces.
  using PtyChildFactory =
      base::RepeatingCallback<std::unique_ptr<PtyChildProcess>(
          ChildProcessRequest request,
          uint16_t cols,
          uint16_t rows,
          PtyConsoleHostTable table,
          mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
          mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
          base::OnceClosure on_closed)>;
  void SetPtyChildFactoryForTesting(PtyChildFactory factory);
#endif

  // Runs on the worker before and after the work of one prepare / revoke
  // operation; a test holds it to keep that operation in flight.
  enum class WorkspaceOpStage { kBeforeWork, kAfterWork };
  using WorkspaceOpGate = base::RepeatingCallback<void(WorkspaceOpStage)>;
  void SetWorkspaceOpGateForTesting(WorkspaceOpGate gate);
  // Where a fenced prepare puts or takes off the LocalLow deny; empty leaves
  // LocalLow alone.
  void SetLocalLowDirForTesting(const base::FilePath& dir);

 private:
  // Forwards one prepare / revoke call's progress to the browser and carries
  // its cancel request back to the worker.
  class WorkspaceOpObserver;

  // Fills `request->confinement` from `policy` and points the child's temp
  // variables at the session's private temporary directory (F-44 R28-R32).
  // Blocking: one workspace check and, for a session's first confined call,
  // one private temp directory creation. Never runs the tree walk of
  // `PrepareWorkspace`, which is a worker task of its own.
  bool ApplyConfinement(const mojom::ConfinementPolicy& policy,
                        ChildProcessRequest* request,
                        std::string* error_code,
                        std::string* error_message);

  // Copies `options.write_guard` (F-45) into `request`. False, with
  // `*error_message`, when the guard is malformed or the call is confined.
  // Never blocks: the guard's files are made by the launch.
  bool ApplyWriteGuard(const mojom::ShellSpawnOptions& options,
                       ChildProcessRequest* request,
                       std::string* error_message);

  // The session's private temp directory, created on first use. Blocking.
  SessionTempDir* SessionTempDirFor(const std::string& session_id,
                                    const base::FilePath& workspace_root,
                                    std::string* error_code,
                                    std::string* error_message);

  // One prepare or revoke call: binds the observer, runs the blocking
  // operation on a worker, then answers. `done` takes the bridge result.
  // `shape` and `deny_local_low` matter to a prepare only.
  void StartWorkspaceOp(
      bool prepare,
      const base::FilePath& root,
      ConfinementShape shape,
      bool deny_local_low,
      mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer,
      base::OnceCallback<void(mojom::WorkspacePrepareResultPtr)> done);
  void OnWorkspaceOpDone(
      bool prepare,
      const base::FilePath& root,
      ConfinementShape shape,
      std::shared_ptr<std::atomic<bool>> cancel_flag,
      std::shared_ptr<WorkspaceOpObserver> observer,
      base::OnceCallback<void(mojom::WorkspacePrepareResultPtr)> done,
      BridgePrepareOutcome outcome);

  // Posts the `ShellResolver::ResolvePaths()` lookup to the thread pool the
  // first time it is needed, then drains the queued exec / spawn requests
  // once it completes; the `--version` probe follows on the thread pool and
  // capability requests wait for it. Subsequent calls reply from the cached
  // `cached_capabilities_`.
  void EnsureResolveStarted();
  void OnResolved(ResolvedCapabilities capabilities);
  void OnVersionsProbed();
  void RespondFromCache(GetCapabilitiesCallback callback) const;

  // Re-probes `tool_ids` on the thread pool, folds the result into
  // `cached_capabilities_`, then runs `done` on the binding sequence. Used
  // for tools cached as missing, so a tool installed after the first probe
  // is found without restarting the utility process.
  void RefreshTools(std::vector<std::string> tool_ids, base::OnceClosure done);
  void OnToolsRefreshed(base::OnceClosure done,
                        std::vector<ResolvedTool> tools);

  // Per-Exec helpers. `RunExec` does the policy check on the binding
  // sequence then posts the actual child-process invocation to the
  // thread pool; `OnExecComplete` marshals the worker-thread result
  // back into a Mojo response. A BINARY_NOT_FOUND re-probes that tool once
  // and retries with `refreshed` set; the same holds for `RunSpawn` and
  // `RunStreamSpawn`.
  void RunExec(mojom::ShellSpawnOptionsPtr options,
               ExecCallback callback,
               bool refreshed = false);

  // Background `Spawn` helpers. `RunSpawn` runs the same validation /
  // allowlist / cwd checks as `RunExec` (via the shared `PrepareExec`
  // free function), allocates a `shell_id`, replies immediately, then
  // posts the (blocking) child-process invocation to the thread pool.
  // `OnBackgroundComplete` stores the outcome into `background_` on the
  // binding sequence — so the registry is only ever touched there and
  // needs no lock.
  void RunSpawn(mojom::ShellSpawnOptionsPtr options,
                SpawnCallback callback,
                bool refreshed = false);
  void OnBackgroundComplete(std::string shell_id,
                            base::TimeTicks dispatch_start,
                            ChildProcessOutcome outcome);
  // Binding-sequence sink for the tree-kill handle that `RunChildProcess`'s
  // `on_launched` captures at launch (bounced here via `base::BindPostTask`).
  // Stores it on the `BackgroundEntry` so `Kill` can terminate the still-running
  // process tree; if a `Kill` already arrived (`kill_requested`), terminates
  // immediately instead of storing.
  void OnBackgroundLaunched(std::string shell_id,
                            ChildProcessKillHandle kill_handle);
  // Binding-sequence sink for live stdout/stderr snapshots emitted by the
  // background runner while the child is still executing. Stores capped
  // accumulated bytes on the registry entry so ReadBackgroundOutput can return
  // the partial output so far instead of empty buffers until exit.
  void OnBackgroundOutput(std::string shell_id,
                          bool is_stdout,
                          std::vector<uint8_t> bytes,
                          bool truncated);

  // Streaming `StreamSpawn` / `StreamSpawnPty` helpers (slice 4). `RunStreamSpawn`
  // runs the same PrepareExec validation as Exec/Spawn, then — on success —
  // constructs + starts a `StreamingChildProcess` (or, with `pty_size`, a
  // `PtyChildProcess`) keyed in `streaming_children_`.
  // `OnStreamingChildClosed` erases the entry when the child exits or either
  // pipe drops.
  void RunStreamSpawn(
      mojom::ShellSpawnOptionsPtr options,
      mojom::PtySizePtr pty_size,
      mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
      mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
      StreamSpawnCallback callback,
      bool refreshed = false);
  void OnStreamingChildClosed(uint64_t id);

  // Pending Exec requests waiting for the first capability probe to
  // finish. Drained by `OnResolved`.
  struct PendingExec {
    PendingExec();
    ~PendingExec();
    PendingExec(const PendingExec&) = delete;
    PendingExec& operator=(const PendingExec&) = delete;
    PendingExec(PendingExec&&);
    PendingExec& operator=(PendingExec&&);

    mojom::ShellSpawnOptionsPtr options;
    ExecCallback callback;
  };

  // Pending Spawn requests waiting for the first capability probe.
  // Drained by `OnResolved`, mirroring `PendingExec`.
  struct PendingSpawn {
    PendingSpawn();
    ~PendingSpawn();
    PendingSpawn(const PendingSpawn&) = delete;
    PendingSpawn& operator=(const PendingSpawn&) = delete;
    PendingSpawn(PendingSpawn&&);
    PendingSpawn& operator=(PendingSpawn&&);

    mojom::ShellSpawnOptionsPtr options;
    SpawnCallback callback;
  };

  // Pending StreamSpawn requests waiting for the first capability probe.
  // Carries the move-only mojo endpoints through to `RunStreamSpawn`.
  struct PendingStreamSpawn {
    PendingStreamSpawn();
    ~PendingStreamSpawn();
    PendingStreamSpawn(const PendingStreamSpawn&) = delete;
    PendingStreamSpawn& operator=(const PendingStreamSpawn&) = delete;
    PendingStreamSpawn(PendingStreamSpawn&&);
    PendingStreamSpawn& operator=(PendingStreamSpawn&&);

    mojom::ShellSpawnOptionsPtr options;
    // Null for a pipe child.
    mojom::PtySizePtr pty_size;
    mojo::PendingReceiver<mojom::NexusStreamingProcess> controller;
    mojo::PendingRemote<mojom::NexusStreamingProcessClient> client;
    StreamSpawnCallback callback;
  };

  // One tracked background process started by `Spawn`. While `running`
  // the `outcome` is empty; `OnBackgroundComplete` fills it once the
  // child exits (or is killed at timeout). Only touched on the binding
  // sequence.
  struct BackgroundEntry {
    BackgroundEntry();
    ~BackgroundEntry();
    BackgroundEntry(BackgroundEntry&&);
    BackgroundEntry& operator=(BackgroundEntry&&);

    bool running = true;
    std::optional<ChildProcessOutcome> outcome;
    base::TimeDelta duration;
    std::vector<uint8_t> stdout_so_far;
    std::vector<uint8_t> stderr_so_far;
    bool stdout_truncated_so_far = false;
    bool stderr_truncated_so_far = false;
    // Tree-kill handle captured at launch via `OnBackgroundLaunched`, used by
    // `Kill` to terminate every descendant. Reset once the child completes
    // (`OnBackgroundComplete`).
    ChildProcessKillHandle kill_handle;
    // True once `OnBackgroundLaunched` has observed the child launch and either
    // stored a kill handle or determined no kill handle is available.
    bool launch_observed = false;
    // Set by `Kill` when the child was still running. `OnBackgroundLaunched`
    // reads it to terminate a handle that lands after the stop request.
    bool kill_requested = false;
    // Set only after tree termination was actually issued. `OnBackgroundComplete`
    // reads it to force `exit.killed = true` (the runner may report a normal exit
    // because the child died from our out-of-band termination).
    bool kill_issued = false;
  };

  mojo::Receiver<mojom::NexusShellService> receiver_{this};

  // Populated by `OnResolved`. `has_value()` is the "probe finished"
  // signal; the cache is never invalidated, only missing tools are
  // re-probed (`RefreshTools`).
  std::optional<ResolvedCapabilities> cached_capabilities_;
  // When the full probe finished, or GetCapabilities last re-probed.
  base::TimeTicks last_capabilities_probe_;

  // Callbacks waiting for the in-flight probe to finish. Drained by
  // `OnVersionsProbed` in FIFO order.
  std::vector<GetCapabilitiesCallback> pending_callbacks_;
  std::vector<PendingExec> pending_execs_;
  std::vector<PendingSpawn> pending_spawns_;
  std::vector<PendingStreamSpawn> pending_stream_spawns_;

  // Background processes, keyed by the opaque `shell_id` returned from `Spawn`.
  // Entries persist after exit so the model can poll the final output;
  // capped at `kMaxBackgroundEntries` (oldest evicted) to bound memory.
  std::map<std::string, BackgroundEntry> background_;

  // Live streaming children started by `StreamSpawn` / `StreamSpawnPty`,
  // keyed by an internal id. Each erases itself (via
  // `OnStreamingChildClosed`) when its child exits or either mojo pipe
  // drops.
  std::map<uint64_t, std::unique_ptr<mojom::NexusStreamingProcess>>
      streaming_children_;
  uint64_t next_streaming_id_ = 1;

  // The shell write sandbox (F-44): where preparation keeps its state, the
  // private temp directory of every session that ran a confined call, and
  // the folded paths known to be prepared with the shapes they serve.
  // Binding sequence only.
  ConfinedWorkspaceSettings workspace_settings_;
  std::map<std::string, SessionTempDir> session_temp_dirs_;
  std::map<base::FilePath::StringType, std::vector<ConfinementShape>>
      prepared_workspaces_;
  std::map<base::FilePath::StringType,
           std::vector<std::shared_ptr<std::atomic<bool>>>>
      cancel_flags_;
  // Runs on the worker around a workspace operation's own work.
  WorkspaceOpGate workspace_op_gate_;

#if BUILDFLAG(IS_WIN)
  PtyChildFactory pty_child_factory_;
#endif

  bool resolve_in_flight_ = false;
  // Set from `OnResolved` until the first `--version` probe has been folded
  // into the cache; GetCapabilities queues meanwhile.
  bool versions_pending_ = false;

  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<NexusShellServiceImpl> weak_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_NEXUS_SHELL_SERVICE_IMPL_H_
