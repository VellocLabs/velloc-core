// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// The agent-tab host: a never-shown normal Browser that holds a profile's
// session tabs while no kNexus window is open, so browser tools keep working
// after the window closes (F-21). Created lazily, only when a session tab
// needs a home; at most one per profile; it closes itself once its strip is
// empty. All functions run on the UI thread and are null-safe.

#ifndef CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_H_
#define CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_H_

#include <string_view>

class BrowserWindowInterface;
class Profile;
class TabStripModel;

namespace custom_browser::agent_tab_host {

// Marks the next CustomBrowserView created for |profile| as the host. Set and
// consumed within one synchronous window creation. Transient profile
// user-data, never persisted.
void SetPendingHostWindow(Profile* profile);
bool ConsumePendingHostWindow(Profile* profile);

// True when |browser| is a host window.
bool IsHost(BrowserWindowInterface* browser);

// |profile|'s host, or nullptr. Never creates one.
BrowserWindowInterface* FindHost(Profile* profile);

// The window a browser tool's new tab goes to while |profile| has no kNexus
// window: the host, created now if missing. The created tab is expected
// (see KeepsInHost). nullptr when no window can be created.
BrowserWindowInterface* HostForNewAgentTab(Profile* profile);

// Moves the session tabs of the closing kNexus window |nexus_window| into the
// host, creating it only when there is a tab to move. No-op unless the
// runtime outlives the window (SessionTabsOutliveNexusWindow).
void MoveSessionTabsToHost(BrowserWindowInterface* nexus_window);

// Moves every tab of the host into |nexus_window| without activating them,
// one tab group per session. The emptied host closes itself.
void MoveTabsFromHost(BrowserWindowInterface* nexus_window);

// Puts the tab at |index| of |strip| into its session's group: the group of
// another tab of |session_key| in the strip, or a new one.
void AddTabToSessionGroup(TabStripModel* strip,
                          int index,
                          std::string_view session_key);

}  // namespace custom_browser::agent_tab_host

#endif  // CUSTOM_BROWSER_UI_VIEW_AGENT_TAB_HOST_H_
