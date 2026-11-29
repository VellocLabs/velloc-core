// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_runtime_network_grant.h"

#include <memory>

#include "chrome/browser/content_settings/host_content_settings_map_factory.h"
#include "chrome/browser/prefs/browser_prefs.h"
#include "chrome/test/base/testing_profile.h"
#include "components/content_settings/core/browser/host_content_settings_map.h"
#include "components/content_settings/core/common/content_settings.h"
#include "components/content_settings/core/common/content_settings_pattern.h"
#include "components/content_settings/core/common/content_settings_types.h"
#include "components/prefs/pref_service.h"
#include "components/sync_preferences/testing_pref_service_syncable.h"
#include "content/public/test/browser_task_environment.h"
#include "custom_browser/browser/nexus/api/llm/llm_pref_names.h"
#include "custom_browser/browser/nexus/api/llm/llm_pref_registration.h"
#include "custom_browser/browser/nexus/nexus_test_support.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace nexus {
namespace {

class NexusRuntimeNetworkGrantTest : public testing::Test {
 protected:
  void SetUp() override {
    auto prefs =
        std::make_unique<sync_preferences::TestingPrefServiceSyncable>();
    RegisterUserProfilePrefs(prefs->registry());
    RegisterNexusProfilePrefs(prefs->registry());
    TestingProfile::Builder builder;
    builder.SetPrefService(std::move(prefs));
    test::AddGlicDisablingFactory(builder);
    profile_ = builder.Build();
  }

  ContentSetting Get(const char* url, ContentSettingsType type) {
    // A worker is checked with its own origin on both sides.
    return HostContentSettingsMapFactory::GetForProfile(profile_.get())
        ->GetContentSetting(GURL(url), GURL(url), type);
  }

  void SetRuntimeBase(const char* url) {
    profile_->GetPrefs()->SetString(prefs::kNexusWebappUrl, url);
  }

  content::BrowserTaskEnvironment task_environment_;
  std::unique_ptr<TestingProfile> profile_;
};

TEST_F(NexusRuntimeNetworkGrantTest, GrantsLoopbackAndLanToTheRuntimeOrigin) {
  SetRuntimeBase("https://beta.velloc.app/");
  EnsureRuntimeLocalNetworkGrant(profile_.get());
  EXPECT_EQ(CONTENT_SETTING_ALLOW,
            Get("https://beta.velloc.app/",
                ContentSettingsType::LOOPBACK_NETWORK));
  EXPECT_EQ(CONTENT_SETTING_ALLOW,
            Get("https://beta.velloc.app/", ContentSettingsType::LOCAL_NETWORK));
}

TEST_F(NexusRuntimeNetworkGrantTest, OtherOriginsKeepAsking) {
  SetRuntimeBase("https://beta.velloc.app/");
  EnsureRuntimeLocalNetworkGrant(profile_.get());
  for (const char* other :
       {"https://velloc.app/", "https://evil.beta.velloc.app/",
        "https://beta.velloc.app:8443/", "http://beta.velloc.app/",
        "https://example.com/"}) {
    EXPECT_EQ(CONTENT_SETTING_ASK,
              Get(other, ContentSettingsType::LOOPBACK_NETWORK))
        << other;
    EXPECT_EQ(CONTENT_SETTING_ASK,
              Get(other, ContentSettingsType::LOCAL_NETWORK))
        << other;
  }
}

TEST_F(NexusRuntimeNetworkGrantTest, MovingTheRuntimeRevokesTheOldOrigin) {
  SetRuntimeBase("https://beta.velloc.app/");
  EnsureRuntimeLocalNetworkGrant(profile_.get());
  SetRuntimeBase("https://app.velloc.app/");
  EnsureRuntimeLocalNetworkGrant(profile_.get());
  EXPECT_EQ(CONTENT_SETTING_ASK,
            Get("https://beta.velloc.app/",
                ContentSettingsType::LOOPBACK_NETWORK));
  EXPECT_EQ(CONTENT_SETTING_ASK,
            Get("https://beta.velloc.app/", ContentSettingsType::LOCAL_NETWORK));
  EXPECT_EQ(CONTENT_SETTING_ALLOW,
            Get("https://app.velloc.app/", ContentSettingsType::LOCAL_NETWORK));
}

TEST_F(NexusRuntimeNetworkGrantTest, RevokesTheSiteWideLoopbackGrant) {
  SetRuntimeBase("https://beta.velloc.app/");
  HostContentSettingsMapFactory::GetForProfile(profile_.get())
      ->SetContentSettingCustomScope(
          ContentSettingsPattern::FromURLToSchemefulSitePattern(
              GURL("https://beta.velloc.app/")),
          ContentSettingsPattern::Wildcard(),
          ContentSettingsType::LOOPBACK_NETWORK, CONTENT_SETTING_ALLOW);
  ASSERT_EQ(CONTENT_SETTING_ALLOW,
            Get("https://evil.beta.velloc.app/",
                ContentSettingsType::LOOPBACK_NETWORK));
  EnsureRuntimeLocalNetworkGrant(profile_.get());
  EXPECT_EQ(CONTENT_SETTING_ASK,
            Get("https://evil.beta.velloc.app/",
                ContentSettingsType::LOOPBACK_NETWORK));
  EXPECT_EQ(CONTENT_SETTING_ASK,
            Get("https://velloc.app/", ContentSettingsType::LOOPBACK_NETWORK));
  EXPECT_EQ(CONTENT_SETTING_ALLOW,
            Get("https://beta.velloc.app/",
                ContentSettingsType::LOOPBACK_NETWORK));
}

TEST_F(NexusRuntimeNetworkGrantTest, NullProfileIsANoOp) {
  EnsureRuntimeLocalNetworkGrant(nullptr);
}

}  // namespace
}  // namespace nexus
