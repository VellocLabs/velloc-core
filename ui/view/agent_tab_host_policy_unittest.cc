// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/agent_tab_host_policy.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace custom_browser::agent_tab_host {
namespace {

TEST(AgentTabHostPolicyTest, SessionTabsOutliveTheWindowOnlyInBackgroundMode) {
  EXPECT_TRUE(SessionTabsOutliveNexusWindow(true, true, false));
  EXPECT_FALSE(SessionTabsOutliveNexusWindow(false, true, false));
  EXPECT_FALSE(SessionTabsOutliveNexusWindow(true, false, false));
  EXPECT_FALSE(SessionTabsOutliveNexusWindow(true, true, /*quitting=*/true));
}

TEST(AgentTabHostPolicyTest, OnlySessionTabsMove) {
  EXPECT_TRUE(MovesToHost(/*session_tagged=*/true, /*utility_tagged=*/false));
  EXPECT_FALSE(MovesToHost(false, false));
  EXPECT_FALSE(MovesToHost(true, true));
  EXPECT_FALSE(MovesToHost(false, true));
}

TEST(AgentTabHostPolicyTest, TaggedTabsAndTheirPopupsStay) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::circular_deque<base::TimeTicks> expected;
  EXPECT_TRUE(KeepsInHost({.session_tagged = true}, expected, now));
  EXPECT_TRUE(KeepsInHost({.opened_by_session_tab = true}, expected, now));
  EXPECT_TRUE(expected.empty());
}

TEST(AgentTabHostPolicyTest, AnExpectedAgentTabStaysOnce) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::circular_deque<base::TimeTicks> expected = {
      now + kExpectedAgentTabLifetime};
  EXPECT_TRUE(KeepsInHost({}, expected, now));
  EXPECT_TRUE(expected.empty());
  EXPECT_FALSE(KeepsInHost({}, expected, now));
}

TEST(AgentTabHostPolicyTest, TaggedTabsDoNotSpendAnExpectedSlot) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::circular_deque<base::TimeTicks> expected = {
      now + kExpectedAgentTabLifetime};
  EXPECT_TRUE(KeepsInHost({.session_tagged = true}, expected, now));
  EXPECT_EQ(expected.size(), 1u);
}

TEST(AgentTabHostPolicyTest, AnUnusedExpectedSlotLapses) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::circular_deque<base::TimeTicks> expected = {
      now + kExpectedAgentTabLifetime};
  // The routed create failed: a stray tab arriving later is not kept.
  EXPECT_FALSE(KeepsInHost(
      {}, expected, now + kExpectedAgentTabLifetime + base::Seconds(1)));
  EXPECT_TRUE(expected.empty());
}

TEST(AgentTabHostPolicyTest, OnlyLapsedSlotsAreDropped) {
  const base::TimeTicks now = base::TimeTicks::Now();
  base::circular_deque<base::TimeTicks> expected = {
      now + base::Seconds(1), now + kExpectedAgentTabLifetime};
  EXPECT_TRUE(KeepsInHost({}, expected, now + base::Seconds(2)));
  EXPECT_TRUE(expected.empty());
}

}  // namespace
}  // namespace custom_browser::agent_tab_host
