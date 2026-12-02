// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_priority_trace_sampler.h"

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/process/process.h"
#include "base/process/process_iterator.h"
#include "base/process/process_metrics.h"
#include "base/supports_user_data.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "content/public/browser/browser_child_process_host_iterator.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/child_process_data.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/shared_worker_service.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/common/process_type.h"
#include "custom_browser/browser/nexus/panel/nexus_priority_trace.h"
#include "custom_browser/chromium_hooks/nexus_guest_groups.h"
#include "custom_browser/chromium_hooks/hook_dispatcher.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/win/win_util.h"
#endif

namespace nexus {

namespace {

constexpr base::TimeDelta kSamplePeriod = base::Seconds(5);
constexpr char16_t kShellServiceName[] = u"Nexus Shell Service";
constexpr char kShellRole[] = "shell";
constexpr size_t kMaxShellDescendants = 16;

// A process found on the UI thread, read on a pool thread.
struct Found {
  std::string role;
  base::Process process;
  std::optional<base::Process::Priority> voted;
  std::optional<int> frames;
  std::optional<int> shared_workers;
};

// Tracks which renderer each SharedWorker of an observed partition runs in.
class WorkerProcesses : public content::SharedWorkerService::Observer {
 public:
  void Observe(content::SharedWorkerService* service) {
    if (!observed_.insert(service).second) {
      return;
    }
    service->AddObserver(this);
    service->EnumerateSharedWorkers(this);
  }

  int CountIn(content::ChildProcessId process_id) const {
    int count = 0;
    for (const auto& [token, id] : workers_) {
      count += id == process_id;
    }
    return count;
  }

  // content::SharedWorkerService::Observer:
  void OnWorkerCreated(const blink::SharedWorkerToken& token,
                       content::ChildProcessId worker_process_id,
                       const url::Origin& security_origin,
                       const base::UnguessableToken& dev_tools_token) override {
    workers_[token] = worker_process_id;
  }
  void OnBeforeWorkerDestroyed(const blink::SharedWorkerToken& token) override {
    workers_.erase(token);
  }
  void OnClientAdded(const blink::SharedWorkerToken& token,
                     content::GlobalRenderFrameHostId frame_id) override {}
  void OnClientRemoved(const blink::SharedWorkerToken& token,
                       content::GlobalRenderFrameHostId frame_id) override {}

 private:
  // Addresses only: never dereferenced after Observe().
  std::set<const void*> observed_;
  std::map<blink::SharedWorkerToken, content::ChildProcessId> workers_;
};

bool IsRuntimeGroupProcess(content::RenderProcessHost* host) {
  using Held = base::UserDataAdapter<content::SiteInstance>;
  content::SiteInstance* runtime =
      Held::Get(host->GetBrowserContext(),
                custom_browser::NexusGuestGroupsUserDataKey(
                    custom_browser::NexusGuestGroupsSlot::kRuntime));
  return runtime && runtime->HasProcess() && runtime->GetProcess() == host;
}

void ReadOsState(const base::Process& process, PriorityTraceProcess& out) {
  if (!process.IsValid()) {
    return;
  }
  out.pid = process.Pid();
#if BUILDFLAG(IS_WIN)
  if (int os_class = process.GetOSPriority()) {
    out.os_class = os_class;
  }
  base::win::ProcessPowerState eco =
      base::win::GetProcessEcoQoSState(process.Handle());
  if (eco != base::win::ProcessPowerState::kUnset) {
    out.eco_qos = eco == base::win::ProcessPowerState::kEnabled;
  }
#endif
  std::unique_ptr<base::ProcessMetrics> metrics =
      base::ProcessMetrics::CreateProcessMetrics(process.Handle());
  if (auto cpu = metrics->GetCumulativeCPUUsage(); cpu.has_value()) {
    out.cpu = cpu.value();
  }
}

base::Process OpenForQuery(base::ProcessId pid) {
#if BUILDFLAG(IS_WIN)
  return base::Process::OpenWithAccess(pid, PROCESS_QUERY_LIMITED_INFORMATION);
#else
  return base::Process::Open(pid);
#endif
}

// Pool thread, may block: reads each found process and up to
// `kMaxShellDescendants` descendants of the shell service, then logs.
void ReadAndLog(base::TimeDelta uptime, std::vector<Found> found) {
  std::vector<PriorityTraceProcess> procs;
  std::vector<base::ProcessId> pending;
  for (const Found& item : found) {
    PriorityTraceProcess proc;
    proc.role = item.role;
    proc.voted = item.voted;
    proc.frames = item.frames;
    proc.shared_workers = item.shared_workers;
    ReadOsState(item.process, proc);
    if (item.role == kShellRole && proc.pid != base::kNullProcessId) {
      pending.push_back(proc.pid);
    }
    procs.push_back(std::move(proc));
  }
  if (!pending.empty()) {
    std::multimap<base::ProcessId, base::ProcessEntry> by_parent;
    base::ProcessIterator iterator(nullptr);
    for (const base::ProcessEntry& entry : iterator.Snapshot()) {
      by_parent.emplace(entry.parent_pid(), entry);
    }
    std::set<base::ProcessId> seen(pending.begin(), pending.end());
    size_t descendants = 0;
    while (!pending.empty() && descendants < kMaxShellDescendants) {
      const base::ProcessId parent = pending.back();
      pending.pop_back();
      auto [begin, end] = by_parent.equal_range(parent);
      for (auto it = begin; it != end && descendants < kMaxShellDescendants;
           ++it) {
        const base::ProcessEntry& entry = it->second;
        if (!seen.insert(entry.pid()).second) {
          continue;
        }
        pending.push_back(entry.pid());
        ++descendants;
        PriorityTraceProcess proc;
        proc.role = base::FilePath(entry.exe_file()).AsUTF8Unsafe();
        ReadOsState(OpenForQuery(entry.pid()), proc);
        proc.pid = entry.pid();
        procs.push_back(std::move(proc));
      }
    }
  }
  LOG(ERROR) << FormatPriorityTrace(uptime, procs);
}

class PriorityTraceSampler {
 public:
  PriorityTraceSampler() : started_(base::TimeTicks::Now()) {
    // Unretained: the sampler lives until process exit.
    timer_.Start(FROM_HERE, kSamplePeriod,
                 base::BindRepeating(&PriorityTraceSampler::Sample,
                                     base::Unretained(this)));
  }

 private:
  void Sample() {
    std::vector<Found> found;
    for (auto it = content::RenderProcessHost::AllHostsIterator();
         !it.IsAtEnd(); it.Advance()) {
      content::RenderProcessHost* host = it.GetCurrentValue();
      if (!host->IsInitializedAndNotDead() ||
          host->GetStoragePartition()->GetConfig().partition_name() !=
              custom_browser::kNexusGuestPartitionName) {
        continue;
      }
      workers_.Observe(host->GetStoragePartition()->GetSharedWorkerService());
      int frames = 0;
      host->ForEachRenderFrameHost(
          [&frames](content::RenderFrameHost*) { ++frames; });
      found.push_back({IsRuntimeGroupProcess(host) ? "runtime" : "guest",
                       host->GetProcess().Duplicate(), host->GetPriority(),
                       frames, workers_.CountIn(host->GetID())});
    }
    for (content::BrowserChildProcessHostIterator it(
             content::PROCESS_TYPE_UTILITY);
         !it.Done(); ++it) {
      if (it.GetData().name == kShellServiceName && it.GetProcess().IsValid()) {
        found.push_back({kShellRole, it.GetProcess().Duplicate()});
      }
    }
    base::ThreadPool::PostTask(
        FROM_HERE,
        {base::MayBlock(), base::TaskPriority::USER_BLOCKING,
         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
        base::BindOnce(&ReadAndLog, base::TimeTicks::Now() - started_,
                       std::move(found)));
  }

  const base::TimeTicks started_;
  base::RepeatingTimer timer_;
  // Never removed: the sampler lives until process exit.
  WorkerProcesses workers_;
};

}  // namespace

void StartNexusPriorityTrace() {
  if (!IsPriorityTraceOnFor(*base::CommandLine::ForCurrentProcess())) {
    return;
  }
  static base::NoDestructor<PriorityTraceSampler> sampler;
}

}  // namespace nexus
