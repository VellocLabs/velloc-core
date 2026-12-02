// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_worker_process_priority.h"

#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "components/performance_manager/graph/frame_node_impl.h"
#include "components/performance_manager/graph/page_node_impl.h"
#include "components/performance_manager/graph/process_node_impl.h"
#include "components/performance_manager/public/graph/graph.h"
#include "components/performance_manager/test_support/graph_test_harness.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

using performance_manager::FrameNodeImpl;
using performance_manager::GraphTestHarness;
using performance_manager::PageNodeImpl;
using performance_manager::ProcessNode;
using performance_manager::ProcessNodeImpl;
using performance_manager::TestNodeWrapper;
using Priority = base::Process::Priority;

class NexusWorkerProcessPriorityTest : public GraphTestHarness {
 protected:
  // Installs the policy; renderers in `nexus_` count as "nexus" ones, and
  // every override is recorded per process node.
  void Install() {
    auto policy = std::make_unique<NexusWorkerProcessPriority>(
        base::BindRepeating(
            [](const std::set<const ProcessNode*>* nexus,
               const ProcessNode* node) { return nexus->contains(node); },
            base::Unretained(&nexus_)),
        base::BindRepeating(
            [](std::vector<std::pair<const ProcessNode*, Priority>>* calls,
               const ProcessNode* node, Priority priority) {
              calls->emplace_back(node, priority);
            },
            base::Unretained(&overrides_)));
    policy_ = graph()->PassToGraph(std::move(policy));
  }

  // A renderer node aggregated to the background class, as the performance
  // manager leaves a process with no voted execution context.
  TestNodeWrapper<ProcessNodeImpl> CreateBackgroundRenderer(bool nexus) {
    auto process = CreateRendererProcessNode();
    if (nexus) {
      nexus_.insert(process.get());
    }
    process->set_priority(Priority::kBestEffort);
    return process;
  }

  std::optional<Priority> LastOverride(const ProcessNode* node) const {
    for (auto it = overrides_.rbegin(); it != overrides_.rend(); ++it) {
      if (it->first == node) {
        return it->second;
      }
    }
    return std::nullopt;
  }

  // Stands in for Chromium's process priority policy, which joins the graph
  // first: it forces each aggregate change on the process.
  class StockPolicy : public performance_manager::GraphOwnedDefaultImpl,
                      public performance_manager::ProcessNodeObserver {
   public:
    explicit StockPolicy(
        std::vector<std::pair<const ProcessNode*, Priority>>* calls)
        : calls_(calls) {}
    void OnPassedToGraph(performance_manager::Graph* graph) override {
      graph->AddProcessNodeObserver(this);
    }
    void OnTakenFromGraph(performance_manager::Graph* graph) override {
      graph->RemoveProcessNodeObserver(this);
    }
    void OnPriorityChanged(const ProcessNode* node, Priority) override {
      calls_->emplace_back(node, node->GetPriority());
    }

   private:
    raw_ptr<std::vector<std::pair<const ProcessNode*, Priority>>> calls_;
  };

  void InstallStockPolicy() {
    graph()->PassToGraph(std::make_unique<StockPolicy>(&overrides_));
  }

  std::set<const ProcessNode*> nexus_;
  std::vector<std::pair<const ProcessNode*, Priority>> overrides_;
  raw_ptr<NexusWorkerProcessPriority> policy_ = nullptr;
};

}  // namespace

// The renderer holding only the runtime SharedWorker would sit in the
// background class; it is forced to USER_BLOCKING.
TEST_F(NexusWorkerProcessPriorityTest, RaisesAFramelessNexusRenderer) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/true);

  EXPECT_TRUE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);
}

// The same renderer already present when the policy joins the graph.
TEST_F(NexusWorkerProcessPriorityTest, RaisesARendererPresentAtInstall) {
  auto process = CreateBackgroundRenderer(/*nexus=*/true);

  Install();

  EXPECT_TRUE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);
}

// Any other renderer keeps the stock priority.
TEST_F(NexusWorkerProcessPriorityTest, LeavesOtherRenderersAlone) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/false);

  EXPECT_FALSE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), std::nullopt);
}

// Once a guest frame joins the process, the frame votes place it: the raise
// is dropped and the aggregated priority is handed back.
TEST_F(NexusWorkerProcessPriorityTest, HandsBackOnceAFrameJoins) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/true);
  ASSERT_TRUE(policy_->IsRaised(process.get()));

  auto page = CreateNode<PageNodeImpl>();
  auto frame = CreateFrameNodeAutoId(process.get(), page.get());

  EXPECT_FALSE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), Priority::kBestEffort);
}

// When the last frame leaves and only the worker is left, it is raised again.
TEST_F(NexusWorkerProcessPriorityTest, RaisesAgainWhenTheLastFrameLeaves) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/true);
  auto page = CreateNode<PageNodeImpl>();
  auto frame = CreateFrameNodeAutoId(process.get(), page.get());
  ASSERT_FALSE(policy_->IsRaised(process.get()));

  frame.reset();

  EXPECT_TRUE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);
}

// The process priority policy re-applying the background class (a priority
// change on the node) is overridden again while the renderer has no frame.
TEST_F(NexusWorkerProcessPriorityTest, ReappliesAfterAPriorityChange) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/true);
  process->set_priority(Priority::kUserBlocking);
  ASSERT_FALSE(policy_->IsRaised(process.get()));
  overrides_.clear();

  process->set_priority(Priority::kBestEffort);

  EXPECT_TRUE(policy_->IsRaised(process.get()));
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);
}

// Joined after the stock policy, its override is the one left standing when
// the aggregate drops to the background class; once a frame joins, the
// stock policy's next override is the aggregate again.
TEST_F(NexusWorkerProcessPriorityTest, OverridesLastAfterTheStockPolicy) {
  InstallStockPolicy();
  Install();
  auto process = CreateRendererProcessNode();
  nexus_.insert(process.get());
  process->set_priority(Priority::kUserBlocking);
  overrides_.clear();

  process->set_priority(Priority::kBestEffort);
  ASSERT_EQ(overrides_.size(), 2u);
  EXPECT_EQ(overrides_.front().second, Priority::kBestEffort);
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);

  auto page = CreateNode<PageNodeImpl>();
  auto frame = CreateFrameNodeAutoId(process.get(), page.get());
  process->set_priority(Priority::kUserBlocking);
  EXPECT_EQ(LastOverride(process.get()), Priority::kUserBlocking);
  EXPECT_FALSE(policy_->IsRaised(process.get()));
}

// A renderer already aggregated to USER_BLOCKING needs no override.
TEST_F(NexusWorkerProcessPriorityTest, NoOverrideAtUserBlocking) {
  Install();
  auto process = CreateRendererProcessNode();
  nexus_.insert(process.get());
  process->set_priority(Priority::kUserBlocking);

  EXPECT_FALSE(policy_->IsRaised(process.get()));
}

// A removed renderer leaves no state behind.
TEST_F(NexusWorkerProcessPriorityTest, ForgetsARemovedRenderer) {
  Install();
  auto process = CreateBackgroundRenderer(/*nexus=*/true);
  const ProcessNode* node = process.get();
  ASSERT_TRUE(policy_->IsRaised(node));

  nexus_.erase(node);
  process.reset();

  EXPECT_FALSE(policy_->IsRaised(node));
}

}  // namespace nexus
