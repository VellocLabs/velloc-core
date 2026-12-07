// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/session/nexus_session_tab_group.h"

#include <array>

#include "base/hash/hash.h"
#include "base/strings/utf_string_conversions.h"

namespace nexus {

std::optional<tab_groups::TabGroupId> FindSessionTabGroup(
    const std::vector<SessionTabGroupEntry>& strip,
    int self_index,
    std::string_view session_key) {
  if (session_key.empty()) {
    return std::nullopt;
  }
  for (size_t i = 0; i < strip.size(); ++i) {
    if (static_cast<int>(i) == self_index) {
      continue;
    }
    const SessionTabGroupEntry& entry = strip[i];
    if (entry.group && entry.session_key == session_key) {
      return entry.group;
    }
  }
  return std::nullopt;
}

std::u16string SessionTabGroupTitle(std::string_view session_key) {
  // Twelve chars tell typical session ids apart without widening the pill.
  constexpr size_t kMaxLen = 12;
  std::string truncated(session_key.substr(0, kMaxLen));
  if (session_key.size() > kMaxLen) {
    truncated.append("...");
  }
  return base::UTF8ToUTF16("Nexus: " + truncated);
}

tab_groups::TabGroupColorId SessionTabGroupColor(std::string_view session_key) {
  static constexpr std::array<tab_groups::TabGroupColorId, 8> kPalette = {
      tab_groups::TabGroupColorId::kBlue,
      tab_groups::TabGroupColorId::kRed,
      tab_groups::TabGroupColorId::kYellow,
      tab_groups::TabGroupColorId::kGreen,
      tab_groups::TabGroupColorId::kPink,
      tab_groups::TabGroupColorId::kPurple,
      tab_groups::TabGroupColorId::kCyan,
      tab_groups::TabGroupColorId::kOrange,
  };
  return kPalette[base::FastHash(session_key) % kPalette.size()];
}

}  // namespace nexus
