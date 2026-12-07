// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Decisions of the agent-tab host window that need no Browser (F-21).

#ifndef CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_POLICY_H_
#define CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_POLICY_H_

#include "base/containers/circular_deque.h"
#include "base/time/time.h"

namespace custom_browser::agent_tab_host {

// Whether a closing kNexus window hands its session tabs to the host instead
// of closing them: only while the runtime keeps running without a window
// (background mode on and a runtime host for the profile) and the process is
// not quitting.
inline bool SessionTabsOutliveNexusWindow(bool background_mode_enabled,
                                          bool has_runtime_host,
                                          bool quitting) {
  return background_mode_enabled && has_runtime_host && !quitting;
}

// Whether a tab of a closing kNexus window moves to the host: a session tab,
// never a utility tab.
inline bool MovesToHost(bool session_tagged, bool utility_tagged) {
  return session_tagged && !utility_tagged;
}

// A tab that just landed in the host.
struct HostInsertedTab {
  // Carries a session tag.
  bool session_tagged = false;
  // Was opened by a session-tagged tab (a popup or target=_blank).
  bool opened_by_session_tab = false;
};

// Whether an inserted tab stays in the host; any other tab belongs in a
// normal window. A tab a browser tool is about to bind is not tagged yet:
// each create the tool routed to the host leaves one |expected_agent_tabs|,
// and an untagged tab without a session opener consumes one to stay.
// How long a browser tool's routed new tab may take to reach the host. A slot
// still unused by then lapses: the create failed and inserted nothing.
inline constexpr base::TimeDelta kExpectedAgentTabLifetime = base::Seconds(30);

// |expected_until| holds one deadline per expected agent tab, oldest first.
// Lapsed slots are dropped; an untagged tab that is no popup of a session tab
// stays only by spending a live slot.
inline bool KeepsInHost(const HostInsertedTab& tab,
                        base::circular_deque<base::TimeTicks>& expected_until,
                        base::TimeTicks now) {
  while (!expected_until.empty() && expected_until.front() < now) {
    expected_until.pop_front();
  }
  if (tab.session_tagged || tab.opened_by_session_tab) {
    return true;
  }
  if (!expected_until.empty()) {
    expected_until.pop_front();
    return true;
  }
  return false;
}

}  // namespace custom_browser::agent_tab_host

#endif  // CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_POLICY_H_
