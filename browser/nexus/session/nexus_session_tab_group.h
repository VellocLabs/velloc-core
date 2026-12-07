// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_SESSION_NEXUS_SESSION_TAB_GROUP_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_SESSION_NEXUS_SESSION_TAB_GROUP_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "components/tab_groups/tab_group_color.h"
#include "components/tab_groups/tab_group_id.h"

namespace nexus {

// One tab of a strip, as far as session grouping cares: its session key
// (empty when untagged) and the group it sits in.
struct SessionTabGroupEntry {
  std::string session_key;
  std::optional<tab_groups::TabGroupId> group;
};

// The group a tab of |session_key| joins: the group of the first other tab
// of the same session that has one. Entry |self_index| (the tab being
// placed) is skipped. nullopt: the session has no group in this strip yet.
// An empty |session_key| never matches.
std::optional<tab_groups::TabGroupId> FindSessionTabGroup(
    const std::vector<SessionTabGroupEntry>& strip,
    int self_index,
    std::string_view session_key);

// The title and color a new session group gets. Deterministic per key, so a
// session's group looks the same in every strip it is rebuilt in.
std::u16string SessionTabGroupTitle(std::string_view session_key);
tab_groups::TabGroupColorId SessionTabGroupColor(std::string_view session_key);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_SESSION_NEXUS_SESSION_TAB_GROUP_H_
