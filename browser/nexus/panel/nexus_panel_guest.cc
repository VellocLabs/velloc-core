// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_panel_guest.h"

#include "base/supports_user_data.h"
#include "components/guest_view/browser/guest_view_base.h"
#include "content/public/browser/browser_context.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/security_principal.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/url_constants.h"
#include "custom_browser/chromium_hooks/nexus_guest_groups.h"
#include "custom_browser/chromium_hooks/hook_dispatcher.h"

namespace nexus {

bool IsNexusPanelGuest(const guest_view::GuestViewBase* guest,
                       content::RenderFrameHost& frame_in_guest) {
  if (!guest) {
    return false;
  }
  content::RenderFrameHost* owner = guest->owner_rfh();
  if (!owner || !owner->GetMainFrame()->GetLastCommittedURL().SchemeIs(
                    content::kChromeUIScheme)) {
    return false;
  }
  const content::StoragePartitionConfig partition_config =
      frame_in_guest.GetSiteInstance()
          ->GetSecurityPrincipal()
          .GetStoragePartitionConfig();
  return partition_config.partition_name() ==
         custom_browser::kNexusGuestPartitionName;
}

bool IsNexusPanelGuestContents(content::WebContents* contents) {
  if (!contents) {
    return false;
  }
  content::RenderFrameHost* main_frame = contents->GetPrimaryMainFrame();
  return IsNexusPanelGuest(
      guest_view::GuestViewBase::FromRenderFrameHost(main_frame), *main_frame);
}

bool IsNexusRuntimeGroupProcess(content::RenderProcessHost* host) {
  using Held = base::UserDataAdapter<content::SiteInstance>;
  content::SiteInstance* runtime =
      Held::Get(host->GetBrowserContext(),
                custom_browser::NexusGuestGroupsUserDataKey(
                    custom_browser::NexusGuestGroupsSlot::kRuntime));
  return runtime && runtime->HasProcess() && runtime->GetProcess() == host;
}

}  // namespace nexus
