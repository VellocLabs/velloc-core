// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_WORKER_PROCESS_PRIORITY_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_WORKER_PROCESS_PRIORITY_H_

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/process/process.h"
#include "components/performance_manager/public/graph/frame_node.h"
#include "components/performance_manager/public/graph/graph.h"
#include "components/performance_manager/public/graph/process_node.h"
#include "third_party/abseil-cpp/absl/container/flat_hash_set.h"

namespace nexus {

// Keeps the runtime group's renderer at USER_BLOCKING while it hosts no
// frame: it holds the runtime SharedWorker before the runtime host guest's
// frame joins it, and no vote covers that (the partition has no worker
// nodes). With a frame, the frame votes place it (P-2).
//
// Contract: on the graph's sequence (UI thread), and added to the graph
// after the process priority policy so its override is applied last.
// `set_override` receives a renderer node and the priority to force on it.
class NexusWorkerProcessPriority
    : public performance_manager::GraphOwned,
      public performance_manager::ProcessNodeObserver,
      public performance_manager::FrameNodeObserver {
 public:
  using IsNexusRendererCallback = base::RepeatingCallback<bool(
      const performance_manager::ProcessNode*)>;
  using SetOverrideCallback =
      base::RepeatingCallback<void(const performance_manager::ProcessNode*,
                                   base::Process::Priority)>;

  NexusWorkerProcessPriority(IsNexusRendererCallback is_nexus_renderer,
                             SetOverrideCallback set_override);
  ~NexusWorkerProcessPriority() override;

  NexusWorkerProcessPriority(const NexusWorkerProcessPriority&) = delete;
  NexusWorkerProcessPriority& operator=(const NexusWorkerProcessPriority&) =
      delete;

  // Whether this keeps `process_node` at USER_BLOCKING right now.
  bool IsRaised(const performance_manager::ProcessNode* process_node) const;

  // GraphOwned:
  void OnPassedToGraph(performance_manager::Graph* graph) override;
  void OnTakenFromGraph(performance_manager::Graph* graph) override;

  // ProcessNodeObserver:
  void OnProcessNodeAdded(
      const performance_manager::ProcessNode* process_node) override;
  void OnProcessLifetimeChange(
      const performance_manager::ProcessNode* process_node) override;
  void OnBeforeProcessNodeRemoved(
      const performance_manager::ProcessNode* process_node) override;
  void OnPriorityChanged(const performance_manager::ProcessNode* process_node,
                         base::Process::Priority previous_value) override;

  // FrameNodeObserver:
  void OnFrameNodeAdded(
      const performance_manager::FrameNode* frame_node) override;
  void OnFrameNodeRemoved(
      const performance_manager::FrameNode* frame_node,
      const performance_manager::FrameNode* previous_parent_frame_node,
      const performance_manager::PageNode* previous_page_node,
      const performance_manager::ProcessNode* previous_process_node,
      const performance_manager::FrameNode*
          previous_parent_or_outer_document_or_embedder) override;

 private:
  void Update(const performance_manager::ProcessNode* process_node);

  IsNexusRendererCallback is_nexus_renderer_;
  SetOverrideCallback set_override_;
  absl::flat_hash_set<raw_ptr<const performance_manager::ProcessNode>> raised_;
};

// The production `is_nexus_renderer`: the renderer is its context's runtime
// guest group process.
bool IsNexusRuntimeRenderer(
    const performance_manager::ProcessNode* process_node);

// The production `set_override`: RenderProcessHost::SetPriorityOverride.
void SetRendererPriorityOverride(
    const performance_manager::ProcessNode* process_node,
    base::Process::Priority priority);

// Passes a NexusWorkerProcessPriority to the performance manager's graph.
// No-op when the performance manager or its process priority policy is off.
void InstallNexusWorkerProcessPriority();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_WORKER_PROCESS_PRIORITY_H_
