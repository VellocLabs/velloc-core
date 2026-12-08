// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_page_turn_hold.h"

#include "content/public/browser/web_contents.h"
#include "custom_browser/browser/nexus/panel/nexus_background_panel_host.h"

namespace nexus {

PageTurnHold::PageTurnHold(content::WebContents* contents)
    : content::WebContentsUserData<PageTurnHold>(*contents) {}

PageTurnHold::~PageTurnHold() = default;

// static
void PageTurnHold::Set(content::WebContents* contents, const void* holder,
                       bool live) {
  if (!contents) {
    return;
  }
  PageTurnHold* hold = FromWebContents(contents);
  if (!live && !hold) {
    return;
  }
  if (!hold) {
    CreateForWebContents(contents);
    hold = FromWebContents(contents);
  }
  const bool changed =
      live ? hold->holders_.insert(holder).second : hold->holders_.erase(holder);
  if (changed) {
    NexusBackgroundPanelHost::NotifyStateChanged();
  }
}

// static
bool PageTurnHold::IsHeld(content::WebContents* contents) {
  PageTurnHold* hold = contents ? FromWebContents(contents) : nullptr;
  return hold && !hold->holders_.empty();
}

WEB_CONTENTS_USER_DATA_KEY_IMPL(PageTurnHold);

}  // namespace nexus
