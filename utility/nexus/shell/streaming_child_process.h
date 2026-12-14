// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_STREAMING_CHILD_PROCESS_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_STREAMING_CHILD_PROCESS_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/process/process.h"
#include "base/process/process_handle.h"
#include "base/sequence_checker.h"
#include "base/task/sequenced_task_runner.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "custom_browser/utility/nexus/shell/child_process_runner.h"
#include "mojo/public/cpp/bindings/pending_receiver.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"

#if BUILDFLAG(IS_WIN)
#include "base/win/scoped_handle.h"
#endif

namespace nexus {

// A long-lived streaming child (utility side) with live stdin/stdout/stderr
// pipes and exit, e.g. for a stdio MCP server. Implements
// `mojom::NexusStreamingProcess` and drives the client remote; lives on the
// binding sequence, I/O loops post back to it. Owned by
// `NexusShellServiceImpl`; erased via `on_closed` on pipe drop or exit.
class StreamingChildProcess : public mojom::NexusStreamingProcess {
 public:
  // `request` is the already-policy-validated launch spec (same struct
  // the Exec path builds via PrepareExec; `stdin_data` / `timeout` are
  // ignored for streaming). `controller` is bound here; `client` receives
  // the OnStdout/OnStderr/OnExit pushes. `on_closed` fires exactly once,
  // on the binding sequence, when this object should be erased by its
  // owner (it is NOT safe to delete `this` from within the callback's
  // synchronous frame — the owner posts the erase).
  StreamingChildProcess(
      ChildProcessRequest request,
      mojo::PendingReceiver<mojom::NexusStreamingProcess> controller,
      mojo::PendingRemote<mojom::NexusStreamingProcessClient> client,
      base::OnceClosure on_closed);

  StreamingChildProcess(const StreamingChildProcess&) = delete;
  StreamingChildProcess& operator=(const StreamingChildProcess&) = delete;

  ~StreamingChildProcess() override;

  // Kicks off the (blocking) launch on a worker sequence. Must be called
  // once, immediately after construction, on the binding sequence.
  void Start();

  // mojom::NexusStreamingProcess:
  void WriteStdin(const std::vector<uint8_t>& data) override;
  void CloseStdin() override;
  void Kill() override;
  // A pipe child has no console: nothing to resize.
  void Resize(mojom::PtySizePtr size) override;

 private:
  // Result of the worker-sequence launch hop: the live process + the
  // three parent-side pipe ends (stdin write, stdout read, stderr read).
  // On failure `process` is invalid and `error_*` are set.
  struct LaunchResult {
    LaunchResult();
    ~LaunchResult();
    LaunchResult(LaunchResult&&);
    LaunchResult& operator=(LaunchResult&&);

    base::Process process;
#if BUILDFLAG(IS_WIN)
    // KILL_ON_JOB_CLOSE job the child (and every descendant) runs in.
    base::win::ScopedHandle job;
#endif
    // The write guard's call (F-45), kept until the child exits.
    std::unique_ptr<WriteGuardCall> write_guard;
    // A failed launch's guard report, read on the worker.
    std::optional<WriteGuardReport> write_guard_report;
    base::File stdin_write;
    base::File stdout_read;
    base::File stderr_read;
    bool ok = false;
    std::string error_code;
    std::string error_message;
    std::string install_hint;
  };

  // Worker-sequence launch (blocking). Static so it owns no `this`.
  static LaunchResult LaunchOnWorker(ChildProcessRequest request);

  // Binding-sequence continuation once the launch finishes. Starts the
  // reader pumps + the exit watcher, flushes any queued stdin, or fires
  // OnExit(launch-failed) + closes if launch failed.
  void OnLaunched(LaunchResult result);

  // Posted from the stdout/stderr reader sequences with each chunk; runs
  // on the binding sequence and forwards to the client. `is_stdout`
  // selects the OnStdout vs OnStderr push.
  void OnReadChunk(bool is_stdout, std::vector<uint8_t> chunk);

  // Posted from the wait sequence when the child exits. Runs on the
  // binding sequence: pushes OnExit, then requests close.
  void OnChildExited(ChildProcessOutcome outcome);

  // Mojo disconnect handlers for the controller / client pipes.
  void OnControllerDisconnect();
  void OnClientDisconnect();

  // Fires `on_closed_` once (guarded by `closing_`). Tears down pipes so
  // the reader/writer loops unblock and exit.
  void RequestClose();

  ChildProcessRequest request_;
  mojo::Receiver<mojom::NexusStreamingProcess> controller_{this};
  mojo::Remote<mojom::NexusStreamingProcessClient> client_;
  base::OnceClosure on_closed_;

  // Worker sequences. stdin writes serialize on `writer_runner_`; the two
  // readers + the exit watcher each own a sequence so a slow stream never
  // starves another.
  scoped_refptr<base::SequencedTaskRunner> writer_runner_;
  scoped_refptr<base::SequencedTaskRunner> stdout_runner_;
  scoped_refptr<base::SequencedTaskRunner> stderr_runner_;
  scoped_refptr<base::SequencedTaskRunner> wait_runner_;

  // Set once the launch completes. Until then WriteStdin/CloseStdin calls
  // buffer into `pending_stdin_`.
  bool launched_ = false;
  bool stdin_closed_ = false;
  bool closing_ = false;
  bool kill_requested_ = false;
  std::vector<std::vector<uint8_t>> pending_stdin_;

  // Owns the parent-side stdin write end after launch. Shared (ref-counted)
  // so the writer sequence's posted tasks can reach the non-copyable File.
  scoped_refptr<base::RefCountedData<base::File>> stdin_holder_;

  // POSIX: the child's process-group id (== pid; `new_process_group`), used
  // by Kill() to killpg() the whole tree. Unused on Windows (tree-kill
  // there is a TODO via Job Object), hence [[maybe_unused]].
  [[maybe_unused]] base::ProcessId child_pgid_ = 0;

#if BUILDFLAG(IS_WIN)
  // Windows: Kill() terminates the child's job (the whole tree) — and
  // closing it (this object going away) kills the tree too — falling back to
  // the child alone when the job could not be set up. The wait sequence owns
  // the original Process; this is a duplicate handle for Terminate().
  base::win::ScopedHandle job_;
  base::Process kill_process_;
#endif

  SEQUENCE_CHECKER(sequence_checker_);
  base::WeakPtrFactory<StreamingChildProcess> weak_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_STREAMING_CHILD_PROCESS_H_
