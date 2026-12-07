// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/session/nexus_session_tab_group.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

TEST(NexusSessionTabGroupTest, JoinsTheGroupOfAnotherTabOfTheSameSession) {
  const tab_groups::TabGroupId a = tab_groups::TabGroupId::GenerateNew();
  const tab_groups::TabGroupId b = tab_groups::TabGroupId::GenerateNew();
  const std::vector<SessionTabGroupEntry> strip = {
      {"", std::nullopt},
      {"s-1", a},
      {"s-2", b},
      {"s-2", std::nullopt},
  };
  EXPECT_EQ(FindSessionTabGroup(strip, 3, "s-2"), b);
  EXPECT_EQ(FindSessionTabGroup(strip, 3, "s-1"), a);
}

TEST(NexusSessionTabGroupTest, NoGroupWhenTheSessionHasNoneInTheStrip) {
  const tab_groups::TabGroupId a = tab_groups::TabGroupId::GenerateNew();
  const std::vector<SessionTabGroupEntry> strip = {
      {"s-1", a},
      {"s-2", std::nullopt},
      {"s-3", std::nullopt},
  };
  EXPECT_EQ(FindSessionTabGroup(strip, 2, "s-2"), std::nullopt);
  EXPECT_EQ(FindSessionTabGroup({}, 0, "s-1"), std::nullopt);
}

TEST(NexusSessionTabGroupTest, SkipsTheTabBeingPlaced) {
  const tab_groups::TabGroupId stale = tab_groups::TabGroupId::GenerateNew();
  const std::vector<SessionTabGroupEntry> strip = {{"s-1", stale}};
  EXPECT_EQ(FindSessionTabGroup(strip, 0, "s-1"), std::nullopt);
}

TEST(NexusSessionTabGroupTest, UntaggedTabsNeverMatch) {
  const tab_groups::TabGroupId user = tab_groups::TabGroupId::GenerateNew();
  const std::vector<SessionTabGroupEntry> strip = {{"", user}};
  EXPECT_EQ(FindSessionTabGroup(strip, -1, ""), std::nullopt);
}

TEST(NexusSessionTabGroupTest, TitleAndColorAreStablePerSession) {
  EXPECT_EQ(SessionTabGroupTitle("abc"), u"Nexus: abc");
  EXPECT_EQ(SessionTabGroupTitle("0123456789abcdef"), u"Nexus: 0123456789ab...");
  EXPECT_EQ(SessionTabGroupColor("s-1"), SessionTabGroupColor("s-1"));
  EXPECT_NE(SessionTabGroupColor("s-1"), tab_groups::TabGroupColorId::kGrey);
}

}  // namespace
}  // namespace nexus
