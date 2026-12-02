// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_worker_process_priority.h"

#include <memory>
#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "components/performance_manager/public/features.h"

#include "components/performance_manager/public/performance_manager.h"
#include "components/performance_manager/public/render_process_host_proxy.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/common/process_type.h"
#include "custom_browser/browser/nexus/panel/nexus_panel_guest.h"

namespace nexus {

namespace {

using performance_manager::FrameNode;
using performance_manager::Graph;
using performance_manager::PageNode;
using performance_manager::ProcessNode;

constexpr base::Process::Priority kWorkerProcessPriority =
    base::Process::Priority::kUserBlocking;

}  // namespace

NexusWorkerProcessPriority::NexusWorkerProcessPriority(
    IsNexusRendererCallback is_nexus_renderer,
    SetOverrideCallback set_override)
    : is_nexus_renderer_(std::move(is_nexus_renderer)),
      set_override_(std::move(set_override)) {}

NexusWorkerProcessPriority::~NexusWorkerProcessPriority() = default;

bool NexusWorkerProcessPriority::IsRaised(
    const ProcessNode* process_node) const {
  return raised_.contains(process_node);
}

void NexusWorkerProcessPriority::OnPassedToGraph(Graph* graph) {
  graph->AddProcessNodeObserver(this);
  graph->AddFrameNodeObserver(this);
  for (const ProcessNode* process_node : graph->GetAllProcessNodes()) {
    Update(process_node);
  }
}

void NexusWorkerProcessPriority::OnTakenFromGraph(Graph* graph) {
  graph->RemoveFrameNodeObserver(this);
  graph->RemoveProcessNodeObserver(this);
  raised_.clear();
}

void NexusWorkerProcessPriority::OnProcessNodeAdded(
    const ProcessNode* process_node) {
  Update(process_node);
}

void NexusWorkerProcessPriority::OnProcessLifetimeChange(
    const ProcessNode* process_node) {
  Update(process_node);
}

void NexusWorkerProcessPriority::OnBeforeProcessNodeRemoved(
    const ProcessNode* process_node) {
  raised_.erase(process_node);
}

void NexusWorkerProcessPriority::OnPriorityChanged(
    const ProcessNode* process_node,
    base::Process::Priority previous_value) {
  Update(process_node);
}

void NexusWorkerProcessPriority::OnFrameNodeAdded(const FrameNode* frame_node) {
  Update(frame_node->GetProcessNode());
}

void NexusWorkerProcessPriority::OnFrameNodeRemoved(
    const FrameNode* frame_node,
    const FrameNode* previous_parent_frame_node,
    const PageNode* previous_page_node,
    const ProcessNode* previous_process_node,
    const FrameNode* previous_parent_or_outer_document_or_embedder) {
  Update(previous_process_node);
}

void NexusWorkerProcessPriority::Update(const ProcessNode* process_node) {
  if (!process_node ||
      process_node->GetProcessType() != content::PROCESS_TYPE_RENDERER) {
    return;
  }
  const bool raise = !process_node->GetExitStatus().has_value() &&
                     process_node->GetFrameNodes().empty() &&
                     process_node->GetPriority() < kWorkerProcessPriority &&
                     is_nexus_renderer_.Run(process_node);
  if (raise) {
    raised_.insert(process_node);
    set_override_.Run(process_node, kWorkerProcessPriority);
  } else if (raised_.erase(process_node) &&
             !process_node->GetExitStatus().has_value()) {
    set_override_.Run(process_node, process_node->GetPriority());
  }
}

bool IsNexusRuntimeRenderer(const ProcessNode* process_node) {
  content::RenderProcessHost* host =
      process_node->GetRenderProcessHostProxy().Get();
  return host && IsNexusRuntimeGroupProcess(host);
}

void SetRendererPriorityOverride(const ProcessNode* process_node,
                                 base::Process::Priority priority) {
  if (content::RenderProcessHost* host =
          process_node->GetRenderProcessHostProxy().Get()) {
    host->SetPriorityOverride(priority);
  }
}

void InstallNexusWorkerProcessPriority() {
  // The hand-back re-applies the aggregate as an override, which is only
  // right while Chromium's process priority policy owns the override.
  if (!performance_manager::PerformanceManager::IsAvailable() ||
      !base::FeatureList::IsEnabled(
          performance_manager::features::kPMProcessPriorityPolicy)) {
    return;
  }
  performance_manager::PerformanceManager::GetGraph()->PassToGraph(
      std::make_unique<NexusWorkerProcessPriority>(
          base::BindRepeating(&IsNexusRuntimeRenderer),
          base::BindRepeating(&SetRendererPriorityOverride)));
}

}  // namespace nexus
