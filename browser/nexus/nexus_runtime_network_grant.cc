// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_runtime_network_grant.h"

#include <string>

#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/prefs/pref_service.h"
#include "custom_browser/browser/nexus/api/llm/llm_pref_names.h"
#include "custom_browser/browser/nexus/nexus_guest_config.h"
#include "url/gurl.h"

namespace nexus {

namespace {

constexpr ContentSettingsType kGrantedTypes[] = {
    ContentSettingsType::LOOPBACK_NETWORK,
    ContentSettingsType::LOCAL_NETWORK,
};

void SetForOrigin(HostContentSettingsMap* hcsm,
                  const GURL& origin,
                  ContentSetting setting) {
  const ContentSettingsPattern pattern =
      ContentSettingsPattern::FromURLNoWildcard(origin);
  if (!pattern.IsValid()) {
    return;
  }
  for (ContentSettingsType type : kGrantedTypes) {
    hcsm->SetContentSettingCustomScope(
        pattern, ContentSettingsPattern::Wildcard(), type, setting);
  }
}

// Resets any site-wide LOOPBACK_NETWORK entry (`https://[*.]example.com`) for
// `origin`'s site, so no sibling subdomain holds loopback reach (F-24). The
// exact-origin grant is a separate entry and is left alone.
void ResetSiteWideLoopback(HostContentSettingsMap* hcsm, const GURL& origin) {
  const ContentSettingsPattern site =
      ContentSettingsPattern::FromURLToSchemefulSitePattern(origin);
  if (!site.IsValid()) {
    return;
  }
  hcsm->SetContentSettingCustomScope(site, ContentSettingsPattern::Wildcard(),
                                     ContentSettingsType::LOOPBACK_NETWORK,
                                     CONTENT_SETTING_DEFAULT);
}

}  // namespace

void EnsureRuntimeLocalNetworkGrant(Profile* profile) {
  if (!profile) {
    return;
  }
  HostContentSettingsMap* hcsm =
      HostContentSettingsMapFactory::GetForProfile(profile);
  PrefService* prefs = profile->GetPrefs();
  if (!hcsm || !prefs) {
    return;
  }
  const GURL origin =
      GetResolvedNexusGuestURL(profile).DeprecatedGetOriginAsURL();
  const GURL previous(prefs->GetString(prefs::kNexusRuntimeLnaGrantOrigin));
  if (previous.is_valid() && previous != origin) {
    SetForOrigin(hcsm, previous, CONTENT_SETTING_DEFAULT);
    ResetSiteWideLoopback(hcsm, previous);
    prefs->ClearPref(prefs::kNexusRuntimeLnaGrantOrigin);
  }
  if (!origin.is_valid()) {
    return;
  }
  ResetSiteWideLoopback(hcsm, origin);
  SetForOrigin(hcsm, origin, CONTENT_SETTING_ALLOW);
  prefs->SetString(prefs::kNexusRuntimeLnaGrantOrigin, origin.spec());
}

}  // namespace nexus
