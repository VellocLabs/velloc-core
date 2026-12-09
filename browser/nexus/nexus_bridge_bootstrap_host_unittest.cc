// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_bridge_bootstrap_host.h"

#include <memory>
#include <string>

#include "base/test/task_environment.h"
#include "chrome/test/base/chrome_render_view_host_test_harness.h"
#include "chrome/test/base/testing_browser_process.h"
#include "chrome/test/base/testing_profile.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "custom_browser/browser/nexus/api/llm/llm_broker_factory.h"
#include "custom_browser/browser/nexus/nexus_test_support.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/webui/web_ui_util.h"
#include "url/gurl.h"

namespace nexus {
namespace {

// The host probes the machine on the thread pool from its constructor and
// posts the bootstrap once both the probe has answered and the guest has
// asked; the post must find the same document still there. Thread-pool tasks
// are queued, so the probe runs only at RunUntilIdle() — never inside a
// navigation's run loop.
class NexusBridgeBootstrapHostTest : public ChromeRenderViewHostTestHarness {
 protected:
  NexusBridgeBootstrapHostTest()
      : ChromeRenderViewHostTestHarness(
            base::test::TaskEnvironment::ThreadPoolExecutionMode::QUEUED) {}

  TestingProfile::TestingFactories GetTestingFactories() const override {
    return test::GlicDisablingTestingFactories();
  }

  // The keyed-service factory registers the Nexus profile prefs the
  // bootstrap message reads, but only on profiles built after it exists.
  std::unique_ptr<TestingProfile> CreateTestingProfile() override {
    LlmBrokerFactory::GetInstance();
    return ChromeRenderViewHostTestHarness::CreateTestingProfile();
  }

  void SetUp() override {
    ChromeRenderViewHostTestHarness::SetUp();
    NavigateAndCommit(GURL("https://guest.test/"));
  }

  std::unique_ptr<NexusBridgeBootstrapHost> MakeHost() {
    return std::make_unique<NexusBridgeBootstrapHost>(main_rfh(), profile());
  }
};

TEST_F(NexusBridgeBootstrapHostTest, PostsTheBootstrapToALiveDocument) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  host->GuestReady();
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(host->bootstrap_posted_for_testing());
}

// The guest asked first: nothing is posted until the probe answers.
TEST_F(NexusBridgeBootstrapHostTest, WaitsForTheProbeBeforePosting) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  host->GuestReady();
  EXPECT_FALSE(host->bootstrap_posted_for_testing());
  EXPECT_EQ(host->host_environment_for_testing(), nullptr);
  task_environment()->RunUntilIdle();
  EXPECT_TRUE(host->bootstrap_posted_for_testing());
}

// The probe answered first: the guest's request posts at once.
TEST_F(NexusBridgeBootstrapHostTest, PostsAtOnceWhenTheProbeAnsweredFirst) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host->bootstrap_posted_for_testing());
  host->GuestReady();
  EXPECT_TRUE(host->bootstrap_posted_for_testing());
}

TEST_F(NexusBridgeBootstrapHostTest, ProbeGathersTheHostEnvironment) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  task_environment()->RunUntilIdle();
  const NexusHostEnvironment* environment =
      host->host_environment_for_testing();
  ASSERT_TRUE(environment);
  EXPECT_FALSE(environment->platform.empty());
  EXPECT_FALSE(environment->os_version.empty());
  EXPECT_FALSE(environment->app_version.empty());
  // The profile directory is absolute, so the runtime cwd is known.
  EXPECT_EQ(environment->cwd,
            profile()->GetPath().DirName().DirName().AsUTF8Unsafe());
}

// The manifest carries the same font list Chrome's WebUI pages use.
TEST_F(NexusBridgeBootstrapHostTest, ProbeCarriesTheWebUIFontFamily) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  task_environment()->RunUntilIdle();
  const NexusHostEnvironment* environment =
      host->host_environment_for_testing();
  ASSERT_TRUE(environment);
  EXPECT_FALSE(environment->font_family.empty());
  EXPECT_EQ(environment->font_family, webui::GetFontFamily());
}

// The manifest carries the UI locale's language, as chrome://settings' lang.
TEST_F(NexusBridgeBootstrapHostTest, ProbeCarriesTheUiLanguage) {
  TestingBrowserProcess* process = TestingBrowserProcess::GetGlobal();
  const std::string previous_locale = process->GetApplicationLocale();
  process->SetApplicationLocale("zh-CN");
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  task_environment()->RunUntilIdle();
  const NexusHostEnvironment* environment =
      host->host_environment_for_testing();
  ASSERT_TRUE(environment);
  EXPECT_EQ(environment->ui_language, "zh");
  process->SetApplicationLocale(previous_locale);
}

// A same-site navigation: the next document may reuse the RenderFrameHost.
TEST_F(NexusBridgeBootstrapHostTest, SkipsTheBootstrapAfterANavigation) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  host->GuestReady();
  NavigateAndCommit(GURL("https://guest.test/next"));
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host->bootstrap_posted_for_testing());
}

TEST_F(NexusBridgeBootstrapHostTest, SkipsTheBootstrapAfterTheFrameIsGone) {
  std::unique_ptr<NexusBridgeBootstrapHost> host = MakeHost();
  host->GuestReady();
  DeleteContents();
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host->bootstrap_posted_for_testing());
}

}  // namespace
}  // namespace nexus
