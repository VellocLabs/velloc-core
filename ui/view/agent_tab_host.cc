// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/agent_tab_host.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/memory/raw_ptr.h"
#include "base/supports_user_data.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_init_state.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface_iterator.h"
#include "chrome/browser/ui/browser_window/public/create_browser_window.h"
#include "chrome/browser/ui/browser_window_state.h"
#include "chrome/browser/ui/tabs/tab_enums.h"
#include "chrome/browser/ui/tabs/tab_group_model.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/window_sizer/window_sizer.h"
#include "components/keep_alive_registry/keep_alive_registry.h"
#include "components/tab_groups/tab_group_visual_data.h"
#include "components/tabs/public/tab_group.h"
#include "components/tabs/public/tab_interface.h"
#include "content/public/browser/web_contents.h"
#include "custom_browser/browser/nexus/panel/nexus_background_panel_host.h"
#include "custom_browser/browser/nexus/session/nexus_session_tab_group.h"
#include "custom_browser/browser/nexus/session/nexus_session_tab_tag.h"
#include "custom_browser/browser/nexus/session/nexus_utility_tab_tag.h"
#include "custom_browser/ui/view/agent_tab_host_policy.h"
#include "custom_browser/ui/view/custom_browser_view.h"
#include "custom_browser/ui/view/saved_window_placement.h"
#include "ui/base/base_window.h"
#include "ui/base/mojom/window_show_state.mojom.h"
#include "ui/gfx/geometry/rect.h"

namespace custom_browser::agent_tab_host {

namespace {

constexpr char kPendingHostWindowKey[] =
    "custom_browser_pending_agent_tab_host";

class PendingHostWindowMarker : public base::SupportsUserData::Data {};

CustomBrowserView* ViewFor(BrowserWindowInterface* browser) {
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL) {
    return nullptr;
  }
  return static_cast<CustomBrowserView*>(
      BrowserView::GetBrowserViewForBrowser(browser));
}

bool Quitting() {
  return browser_shutdown::HasShutdownStarted() ||
         browser_shutdown::IsTryingToQuit() ||
         KeepAliveRegistry::GetInstance()->IsShuttingDown();
}

std::string SessionKeyOf(content::WebContents* contents) {
  const std::string* key = ::nexus::NexusSessionTabTag::SessionKeyFor(contents);
  return key ? *key : std::string();
}

// The most recently active normal window; hosts are left out when |skip_hosts|.
BrowserWindowInterface* LastNormalWindow(bool skip_hosts) {
  BrowserWindowInterface* found = nullptr;
  ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
      [&](BrowserWindowInterface* window) {
        if (!window ||
            window->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
            (skip_hosts && IsHost(window))) {
          return true;
        }
        found = window;
        return false;
      });
  return found;
}

// WindowSizer's two sources of a placement, hosts left out of the first.
class PlacementWithoutHost : public WindowSizer::StateProvider {
 public:
  explicit PlacementWithoutHost(BrowserWindowInterface* browser)
      : browser_(browser) {}

  bool GetPersistentState(
      gfx::Rect* bounds,
      gfx::Rect* work_area,
      ui::mojom::WindowShowState* show_state) const override {
    const std::optional<SavedWindowPlacement> saved =
        ParseSavedWindowPlacement(chrome::GetWindowPlacementDictionaryReadOnly(
            chrome::GetWindowName(browser_),
            browser_->GetProfile()->GetPrefs()));
    if (!saved) {
      return false;
    }
    *bounds = saved->bounds;
    *work_area = saved->work_area;
    if (saved->maximized) {
      MaximizeIfDefault(show_state);
    }
    return true;
  }

  bool GetLastActiveWindowState(
      gfx::Rect* bounds,
      ui::mojom::WindowShowState* show_state) const override {
    BrowserWindowInterface* last = LastNormalWindow(/*skip_hosts=*/true);
    if (!last) {
      return false;
    }
    *bounds = last->GetWindow()->GetRestoredBounds();
    if (last->GetWindow()->IsMaximized()) {
      MaximizeIfDefault(show_state);
    }
    return true;
  }

 private:
  static void MaximizeIfDefault(ui::mojom::WindowShowState* show_state) {
    if (*show_state == ui::mojom::WindowShowState::kDefault) {
      *show_state = ui::mojom::WindowShowState::kMaximized;
    }
  }

  const raw_ptr<BrowserWindowInterface> browser_;
};

// Creates |profile|'s host. |bounds| sizes the hidden window, and so its
// tabs; empty takes the default placement.
BrowserWindowInterface* CreateHost(Profile* profile, const gfx::Rect& bounds) {
  if (GetBrowserWindowCreationStatusForProfile(*profile) !=
      BrowserWindowInterface::CreationStatus::kOk) {
    return nullptr;
  }
  BrowserWindowCreateParams params(BrowserWindowInterface::TYPE_NORMAL,
                                   profile, /*from_user_gesture=*/false);
  params.omit_from_session_restore = true;
  params.should_trigger_session_restore = false;
  params.initial_bounds = bounds;
  SetPendingHostWindow(profile);
  BrowserWindowInterface* host = ::CreateBrowserWindow(std::move(params));
  // The view consumes the marker during creation; clear it anyway so a
  // failed creation never turns an unrelated later window into a host.
  ConsumePendingHostWindow(profile);
  return host;
}

}  // namespace

void SetPendingHostWindow(Profile* profile) {
  if (!profile) {
    return;
  }
  profile->SetUserData(kPendingHostWindowKey,
                       std::make_unique<PendingHostWindowMarker>());
}

bool ConsumePendingHostWindow(Profile* profile) {
  if (!profile || !profile->GetUserData(kPendingHostWindowKey)) {
    return false;
  }
  profile->RemoveUserData(kPendingHostWindowKey);
  return true;
}

bool IsHost(BrowserWindowInterface* browser) {
  CustomBrowserView* view = ViewFor(browser);
  return view && view->IsAgentTabHost();
}

BrowserWindowInterface* FindHost(Profile* profile) {
  if (!profile) {
    return nullptr;
  }
  BrowserWindowInterface* result = nullptr;
  ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
      [&](BrowserWindowInterface* browser) {
        if (browser->GetProfile() == profile && IsHost(browser) &&
            !browser->GetTabStripModel()->closing_all()) {
          result = browser;
          return false;
        }
        return true;
      });
  return result;
}

BrowserWindowInterface* HostForNewAgentTab(Profile* profile) {
  if (!profile || Quitting()) {
    return nullptr;
  }
  BrowserWindowInterface* host = FindHost(profile);
  if (!host) {
    host = CreateHost(profile, gfx::Rect());
  }
  if (CustomBrowserView* view = ViewFor(host)) {
    view->ExpectAgentTab();
  }
  return host;
}

void MoveSessionTabsToHost(BrowserWindowInterface* nexus_window) {
  if (!nexus_window) {
    return;
  }
  Profile* profile = nexus_window->GetProfile();
  if (!SessionTabsOutliveNexusWindow(
          ::nexus::NexusBackgroundPanelHost::IsBackgroundPanelEnabled(),
          ::nexus::NexusBackgroundPanelHostFactory::GetForProfile(profile) !=
              nullptr,
          Quitting())) {
    return;
  }
  TabStripModel* source = nexus_window->GetTabStripModel();
  std::vector<tabs::TabHandle> moving;
  for (int i = 0; i < source->count(); ++i) {
    content::WebContents* contents = source->GetWebContentsAt(i);
    if (MovesToHost(
            ::nexus::NexusSessionTabTag::SessionKeyFor(contents) != nullptr,
            ::nexus::NexusUtilityTabTag::KeyFor(contents) != nullptr)) {
      moving.push_back(source->GetTabAtIndex(i)->GetHandle());
    }
  }
  if (moving.empty()) {
    return;
  }
  BrowserWindowInterface* host = FindHost(profile);
  if (!host) {
    host = CreateHost(profile, nexus_window->GetWindow()->GetRestoredBounds());
  }
  if (!host) {
    return;
  }
  TabStripModel* target = host->GetTabStripModel();
  for (const tabs::TabHandle& handle : moving) {
    const int index = source->GetIndexOfTab(handle.Get());
    if (index == TabStripModel::kNoTab) {
      continue;
    }
    target->InsertDetachedTabAt(target->count(),
                                source->DetachTabAtForInsertion(index),
                                AddTabTypes::ADD_ACTIVE);
  }
}

void MoveTabsFromHost(BrowserWindowInterface* nexus_window) {
  if (!nexus_window) {
    return;
  }
  BrowserWindowInterface* host = FindHost(nexus_window->GetProfile());
  if (!host || host == nexus_window) {
    return;
  }
  TabStripModel* source = host->GetTabStripModel();
  TabStripModel* target = nexus_window->GetTabStripModel();
  while (source->count() > 0) {
    const std::string session_key = SessionKeyOf(source->GetWebContentsAt(0));
    const int index =
        target->InsertDetachedTabAt(target->count(),
                                    source->DetachTabAtForInsertion(0),
                                    AddTabTypes::ADD_NONE);
    AddTabToSessionGroup(target, index, session_key);
  }
}

void AddTabToSessionGroup(TabStripModel* strip,
                          int index,
                          std::string_view session_key) {
  if (!strip || session_key.empty() || !strip->SupportsTabGroups() ||
      !strip->ContainsIndex(index)) {
    return;
  }
  std::vector<::nexus::SessionTabGroupEntry> entries;
  entries.reserve(strip->count());
  for (int i = 0; i < strip->count(); ++i) {
    entries.push_back({SessionKeyOf(strip->GetWebContentsAt(i)),
                       strip->GetTabGroupForTab(i)});
  }
  std::optional<tab_groups::TabGroupId> group =
      ::nexus::FindSessionTabGroup(entries, index, session_key);
  if (group) {
    if (strip->GetTabGroupForTab(index) != group) {
      strip->AddToExistingGroup({index}, *group, /*add_to_end=*/true);
    }
    return;
  }
  const tab_groups::TabGroupId created = strip->AddToNewGroup({index});
  if (TabGroup* tab_group = strip->group_model()->GetTabGroup(created)) {
    tab_group->SetVisualData(
        tab_groups::TabGroupVisualData(
            ::nexus::SessionTabGroupTitle(session_key),
            ::nexus::SessionTabGroupColor(session_key),
            /*is_collapsed=*/false),
        /*is_customized=*/true);
  }
}

bool PlaceWindowWithoutHost(BrowserWindowInterface* browser,
                            gfx::Rect* bounds,
                            ui::mojom::WindowShowState* show_state) {
  // A browser that already has its window is placed by that window.
  if (!browser || browser->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
      browser->GetWindow() ||
      !BrowserInitState::From(browser)->override_bounds().IsEmpty() ||
      !IsHost(LastNormalWindow(/*skip_hosts=*/false))) {
    return false;
  }
  WindowSizer::GetBrowserWindowBoundsAndShowState(
      std::make_unique<PlacementWithoutHost>(browser), gfx::Rect(), browser,
      bounds, show_state);
  chrome::internal::UpdateWindowBoundsAndShowStateFromCommandLine(
      *base::CommandLine::ForCurrentProcess(), bounds, show_state);
  return true;
}

}  // namespace custom_browser::agent_tab_host
