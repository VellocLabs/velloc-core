// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PAGE_TURN_HOLD_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PAGE_TURN_HOLD_H_

#include <set>

#include "content/public/browser/web_contents_user_data.h"

namespace nexus {

// Marks a page whose own bridge ports carry a live agent turn: the runtime's
// host calls for that turn run in the page's tool sessions, so the page must
// outlive the turn (F-21). Each holder (one bridge bootstrap) sets and clears
// its own mark. Every change notifies NexusBackgroundPanelHost. UI thread.
class PageTurnHold : public content::WebContentsUserData<PageTurnHold> {
 public:
  ~PageTurnHold() override;

  static void Set(content::WebContents* contents, const void* holder,
                  bool live);
  static bool IsHeld(content::WebContents* contents);

 private:
  friend class content::WebContentsUserData<PageTurnHold>;
  explicit PageTurnHold(content::WebContents* contents);

  std::set<const void*> holders_;

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_PAGE_TURN_HOLD_H_
