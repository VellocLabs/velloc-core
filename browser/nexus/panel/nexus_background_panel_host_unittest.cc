// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_background_panel_host.h"

#include <memory>
#include <optional>

#include "base/test/bind.h"
#include "base/test/scoped_command_line.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/pref_names.h"
#include "chrome/test/base/chrome_render_view_host_test_harness.h"
#include "chrome/test/base/testing_browser_process.h"
#include "chrome/test/base/testing_profile.h"
#include "components/prefs/testing_pref_service.h"
#include "content/public/browser/dedicated_worker_service.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/site_instance.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/storage_partition_config.h"
#include "content/public/browser/visibility.h"
#include "content/public/test/mock_render_process_host.h"
#include "content/public/test/navigation_simulator.h"
#include "content/public/test/test_renderer_host.h"
#include "content/public/test/web_contents_tester.h"
#include "custom_browser/browser/nexus/nexus_test_support.h"
#include "custom_browser/browser/nexus/panel/nexus_app_page_frame_guard.h"
#include "custom_browser/browser/nexus/panel/nexus_page_turn_hold.h"
#include "custom_browser/browser/nexus/panel/nexus_parked_page_workers.h"
#include "custom_browser/chromium_hooks/nexus_guest_groups.h"
#include "net/base/net_errors.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

class NexusBackgroundPanelHostTest : public ChromeRenderViewHostTestHarness {
 protected:
  NexusBackgroundPanelHostTest()
      : ChromeRenderViewHostTestHarness(
            base::test::TaskEnvironment::TimeSource::MOCK_TIME) {}

  // Starts the runtime host page and loads its guest, so a parked page with
  // no worker is idle.
  void StartLiveRuntime() {
    host()->set_runtime_host_url_for_testing(GURL("about:blank"));
    host()->set_runtime_host_reload_enabled_for_testing(false);
    host()->StartRuntimeHost();
    AttachGuest(host()->runtime_host_for_testing());
    content::NavigationSimulator::NavigateAndCommitFromBrowser(
        host()->runtime_host_for_testing()->GetInnerWebContents().front(),
        GURL("https://runtime.test/"));
  }

  TestingProfile::TestingFactories GetTestingFactories() const override {
    return test::GlicDisablingTestingFactories();
  }

  TestingPrefServiceSimple* local_state() {
    return TestingBrowserProcess::GetGlobal()->GetTestingLocalState();
  }

  NexusBackgroundPanelHost* host() {
    return NexusBackgroundPanelHostFactory::GetForProfile(profile());
  }

  std::unique_ptr<content::WebContents> MakeContents() {
    return content::WebContentsTester::CreateTestWebContents(profile(),
                                                             nullptr);
  }

  // Attaches a stand-in guest to `outer` under a new child frame, loading a
  // document into `outer` first when it has none.
  void AttachGuest(content::WebContents* outer) {
    if (outer->GetLastCommittedURL().is_empty()) {
      content::NavigationSimulator::NavigateAndCommitFromBrowser(
          outer, GURL("about:blank"));
    }
    content::RenderFrameHost* child =
        content::RenderFrameHostTester::For(outer->GetPrimaryMainFrame())
            ->AppendChild("guest");
    content::RenderFrameHostTester::For(child)->InitializeRenderFrameIfNeeded();
    outer->AttachInnerWebContents(MakeContents(), child,
                                  /*is_full_page=*/false);
  }
};

// The System toggle is Chromium's own local_state pref, registered true by
// default — "background apps keep running" is the default product behaviour.
TEST_F(NexusBackgroundPanelHostTest, EnabledFollowsBackgroundModePref) {
  local_state()->SetBoolean(prefs::kBackgroundModeEnabled, true);
  EXPECT_TRUE(NexusBackgroundPanelHost::IsBackgroundPanelEnabled());
  local_state()->SetBoolean(prefs::kBackgroundModeEnabled, false);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsBackgroundPanelEnabled());
}

TEST_F(NexusBackgroundPanelHostTest, ParkThenTakeRoundTripsTheSameContents) {
  ASSERT_TRUE(host());
  EXPECT_FALSE(host()->has_parked());
  EXPECT_EQ(nullptr, host()->Take());

  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  host()->Park(std::move(contents));
  EXPECT_TRUE(host()->has_parked());
  EXPECT_EQ(raw, host()->parked_for_testing());

  std::unique_ptr<content::WebContents> taken = host()->Take();
  EXPECT_EQ(raw, taken.get());
  EXPECT_FALSE(host()->has_parked());
  EXPECT_EQ(nullptr, host()->Take());
}

TEST_F(NexusBackgroundPanelHostTest, ParkReplacesAnEarlierParkedContents) {
  ASSERT_TRUE(host());
  host()->Park(MakeContents());
  std::unique_ptr<content::WebContents> second = MakeContents();
  content::WebContents* raw_second = second.get();
  host()->Park(std::move(second));
  EXPECT_EQ(raw_second, host()->parked_for_testing());
  // The harness checks for leaked RenderWidgetHosts before the profile (and
  // so the service) is torn down: release the parked page here.
  host()->Shutdown();
}

TEST_F(NexusBackgroundPanelHostTest, ShutdownDropsTheParkedContents) {
  ASSERT_TRUE(host());
  host()->Park(MakeContents());
  host()->Shutdown();
  EXPECT_FALSE(host()->has_parked());
}

// A parked page whose renderer died is dropped, so the next window loads a
// fresh page instead of adopting a dead one.
TEST_F(NexusBackgroundPanelHostTest, RendererCrashDropsTheParkedContents) {
  ASSERT_TRUE(host());
  host()->Park(MakeContents());
  ASSERT_TRUE(host()->has_parked());
  static_cast<content::MockRenderProcessHost*>(
      host()->parked_for_testing()->GetPrimaryMainFrame()->GetProcess())
      ->SimulateCrash();
  EXPECT_FALSE(host()->has_parked());
}

TEST_F(NexusBackgroundPanelHostTest, NoServiceForOffTheRecordProfile) {
  Profile* otr = profile()->GetPrimaryOTRProfile(/*create_if_needed=*/true);
  EXPECT_EQ(nullptr, NexusBackgroundPanelHostFactory::GetForProfile(otr));
  EXPECT_EQ(nullptr, NexusBackgroundPanelHostFactory::GetForProfile(nullptr));
}

TEST_F(NexusBackgroundPanelHostTest, IfExistsLookupNeverCreatesTheService) {
  EXPECT_EQ(nullptr,
            NexusBackgroundPanelHostFactory::GetForProfileIfExists(nullptr));
  EXPECT_EQ(nullptr,
            NexusBackgroundPanelHostFactory::GetForProfileIfExists(profile()));
  NexusBackgroundPanelHost* created = host();
  ASSERT_TRUE(created);
  EXPECT_EQ(created,
            NexusBackgroundPanelHostFactory::GetForProfileIfExists(profile()));
}

// The runtime host page is one never-shown page per profile, started once
// and gone when stopped.
TEST_F(NexusBackgroundPanelHostTest, RuntimeHostStartsOnceAndStops) {
  ASSERT_TRUE(host());
  EXPECT_FALSE(host()->has_runtime_host());
  const GURL url("about:blank");
  host()->set_runtime_host_url_for_testing(url);
  host()->StartRuntimeHost();
  content::WebContents* page = host()->runtime_host_for_testing();
  ASSERT_TRUE(page);
  EXPECT_EQ(url, page->GetVisibleURL());
  EXPECT_EQ("nexusRuntimeHost=1",
            NexusBackgroundPanelHost::RuntimeHostUrl().query());
  EXPECT_EQ(content::Visibility::HIDDEN, page->GetVisibility());
  host()->StartRuntimeHost();
  EXPECT_EQ(page, host()->runtime_host_for_testing());
  host()->StopRuntimeHost();
  EXPECT_FALSE(host()->has_runtime_host());
}

// Parking and taking a window's page leaves the runtime host page alone.
TEST_F(NexusBackgroundPanelHostTest, RuntimeHostOutlivesTheParkedPage) {
  ASSERT_TRUE(host());
  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->StartRuntimeHost();
  content::WebContents* page = host()->runtime_host_for_testing();
  host()->Park(MakeContents());
  static_cast<content::MockRenderProcessHost*>(
      host()->parked_for_testing()->GetPrimaryMainFrame()->GetProcess())
      ->SimulateCrash();
  EXPECT_FALSE(host()->has_parked());
  EXPECT_EQ(page, host()->runtime_host_for_testing());
  host()->Shutdown();
  EXPECT_FALSE(host()->has_runtime_host());
}

// A runtime host page whose renderer is gone does not count as running, and
// the next start replaces it.
TEST_F(NexusBackgroundPanelHostTest, CrashedRuntimeHostIsReplacedOnStart) {
  ASSERT_TRUE(host());
  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->set_runtime_host_reload_enabled_for_testing(false);
  host()->StartRuntimeHost();
  content::WebContents* page = host()->runtime_host_for_testing();
  ASSERT_TRUE(page);
  static_cast<content::MockRenderProcessHost*>(
      page->GetPrimaryMainFrame()->GetProcess())
      ->SimulateCrash();
  EXPECT_FALSE(host()->has_runtime_host());
  EXPECT_FALSE(host()->runs_without_window());
  host()->StartRuntimeHost();
  ASSERT_TRUE(host()->has_runtime_host());
  EXPECT_FALSE(host()->runtime_host_for_testing()->IsCrashed());
  host()->StopRuntimeHost();
  EXPECT_FALSE(host()->has_runtime_host());
}

// A parked page counts as idle only while the runtime host page and its guest
// are live, and the state-change callbacks fire on every step the voter must
// re-check. (P-2)
TEST_F(NexusBackgroundPanelHostTest, ParkedPageIsIdleOnlyBesideALiveRuntime) {
  ASSERT_TRUE(host());
  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(nullptr));

  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));

  host()->Park(std::move(contents));
  EXPECT_EQ(1, changes);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "no runtime host page: the parked page still hosts the runtime";

  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->set_runtime_host_reload_enabled_for_testing(false);
  host()->StartRuntimeHost();
  EXPECT_GE(changes, 2);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "the host page's guest, which holds the runtime, is not attached";

  const int before_crash = changes;
  static_cast<content::MockRenderProcessHost*>(
      host()->runtime_host_for_testing()->GetPrimaryMainFrame()->GetProcess())
      ->SimulateCrash();
  EXPECT_GT(changes, before_crash);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "a runtime host page whose renderer is gone runs nothing";

  host()->StopRuntimeHost();
  host()->StartRuntimeHost();
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));

  const int before_attach = changes;
  AttachGuest(host()->runtime_host_for_testing());
  EXPECT_GT(changes, before_attach);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "the runtime host guest has not loaded anything yet";
  content::WebContents* host_guest =
      host()->runtime_host_for_testing()->GetInnerWebContents().front();
  const int before_load = changes;
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      host_guest, GURL("https://runtime.test/"));
  EXPECT_GT(changes, before_load);
  EXPECT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "the runtime host guest is live and no worker runs in the page";

  const int before_guest_crash = changes;
  static_cast<content::MockRenderProcessHost*>(
      host_guest->GetPrimaryMainFrame()->GetProcess())
      ->SimulateCrash();
  EXPECT_GT(changes, before_guest_crash)
      << "the runtime's own renderer going away is reported";
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));

  const int before_take = changes;
  std::unique_ptr<content::WebContents> taken = host()->Take();
  EXPECT_GT(changes, before_take);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "a page back in a window is not parked";
  host()->StopRuntimeHost();
}

// A runtime host guest that loads again is no live runtime until the load
// ends, and both ends of the load are reported. (P-2)
TEST_F(NexusBackgroundPanelHostTest, HostGuestLoadingAgainIsNotIdle) {
  ASSERT_TRUE(host());
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  host()->Park(std::move(contents));
  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->set_runtime_host_reload_enabled_for_testing(false);
  host()->StartRuntimeHost();
  AttachGuest(host()->runtime_host_for_testing());
  content::WebContents* host_guest =
      host()->runtime_host_for_testing()->GetInnerWebContents().front();
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      host_guest, GURL("https://runtime.test/"));
  ASSERT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));

  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));
  std::unique_ptr<content::NavigationSimulator> reload =
      content::NavigationSimulator::CreateBrowserInitiated(
          GURL("https://runtime.test/again"), host_guest);
  reload->Start();
  EXPECT_GT(changes, 0) << "the start of the load is reported";
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  // The stand-in guest cannot swap in a new document; the load ending is
  // what counts.
  const int before_end = changes;
  reload->Fail(net::ERR_ABORTED);
  EXPECT_GT(changes, before_end);
  EXPECT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  host()->Shutdown();
}

TEST_F(NexusBackgroundPanelHostTest, ALiveTurnOnThePageKeepsItParked) {
  ASSERT_TRUE(host());
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  host()->Park(std::move(contents));
  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->set_runtime_host_reload_enabled_for_testing(false);
  host()->StartRuntimeHost();
  AttachGuest(host()->runtime_host_for_testing());
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      host()->runtime_host_for_testing()->GetInnerWebContents().front(),
      GURL("https://runtime.test/"));
  ASSERT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));

  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));
  const int page_bridge = 0;
  const int worker_bridge = 0;
  PageTurnHold::Set(raw, &page_bridge, true);
  EXPECT_EQ(1, changes);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  PageTurnHold::Set(raw, &worker_bridge, true);
  PageTurnHold::Set(raw, &page_bridge, false);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw))
      << "one holder still has a live turn";
  PageTurnHold::Set(raw, &worker_bridge, false);
  EXPECT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  EXPECT_EQ(4, changes);

  // A turn on another page, the runtime host's, holds nothing here.
  PageTurnHold::Set(host()->runtime_host_for_testing(), &page_bridge, true);
  EXPECT_TRUE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  PageTurnHold::Set(host()->runtime_host_for_testing(), &page_bridge, false);
  host()->Shutdown();
}

// A runtime host guest that goes away is no longer watched, and the one
// attached after it is.
TEST_F(NexusBackgroundPanelHostTest, GoneHostGuestIsNoLongerWatched) {
  ASSERT_TRUE(host());
  EXPECT_EQ(0u, host()->runtime_host_guest_observers_for_testing());
  host()->set_runtime_host_url_for_testing(GURL("about:blank"));
  host()->set_runtime_host_reload_enabled_for_testing(false);
  host()->StartRuntimeHost();
  content::WebContents* page = host()->runtime_host_for_testing();
  AttachGuest(page);
  EXPECT_EQ(1u, host()->runtime_host_guest_observers_for_testing());

  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));
  // A new document in the host page takes the guest's frame with it.
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      page, GURL("https://host.test/"));
  ASSERT_TRUE(page->GetInnerWebContents().empty());
  EXPECT_EQ(0u, host()->runtime_host_guest_observers_for_testing());
  EXPECT_GT(changes, 0) << "the guest going is reported";

  AttachGuest(page);
  EXPECT_EQ(1u, host()->runtime_host_guest_observers_for_testing());
  host()->StopRuntimeHost();
  EXPECT_EQ(0u, host()->runtime_host_guest_observers_for_testing());
}

// A guest attached to an already parked page is asked for the workers it
// runs, each time, also in a partition that is already followed.
TEST_F(NexusBackgroundPanelHostTest, GuestAttachedLaterBringsItsWorkers) {
  ASSERT_TRUE(host());
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  host()->Park(std::move(contents));
  NexusParkedPageWorkers* workers = host()->parked_workers_for_testing();
  ASSERT_TRUE(workers);

  // Stands in for the partition: reports `running` as a worker of the guest
  // attached last, when there is one.
  int asked = 0;
  std::optional<blink::DedicatedWorkerToken> running;
  workers->set_enumerator_for_testing(base::BindLambdaForTesting(
      [&](content::DedicatedWorkerService::Observer* observer) {
        ++asked;
        if (running) {
          observer->OnWorkerCreated(*running, content::ChildProcessId(),
                                    url::Origin(),
                                    raw->GetInnerWebContents()
                                        .back()
                                        ->GetPrimaryMainFrame()
                                        ->GetGlobalId());
        }
      }));
  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));

  AttachGuest(raw);
  EXPECT_EQ(1, asked);
  EXPECT_FALSE(workers->has_workers());
  EXPECT_EQ(0, changes);

  running.emplace();
  AttachGuest(raw);
  EXPECT_EQ(2, asked) << "the second guest's partition was followed already";
  EXPECT_TRUE(workers->has_workers());
  EXPECT_EQ(1, changes) << "one report for the attach, none from inside it";

  workers->OnBeforeWorkerDestroyed(
      *running,
      raw->GetInnerWebContents().back()->GetPrimaryMainFrame()->GetGlobalId());
  EXPECT_FALSE(workers->has_workers());
  EXPECT_EQ(2, changes);
  host()->Shutdown();
}

// A worker an app page starts in the guest, and the workers it nests, do not
// count as the parked page being needed; one the guest's own frame starts does.
TEST_F(NexusBackgroundPanelHostTest, AppPageWorkersDoNotKeepTheParkedPage) {
  ASSERT_TRUE(host());
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  AttachGuest(raw);
  host()->Park(std::move(contents));
  NexusParkedPageWorkers* workers = host()->parked_workers_for_testing();
  ASSERT_TRUE(workers);

  content::WebContents* guest = raw->GetInnerWebContents().front();
  content::NavigationSimulator::NavigateAndCommitFromBrowser(
      guest, GURL("https://guest.test/"));
  content::RenderFrameHost* page =
      content::RenderFrameHostTester::For(guest->GetPrimaryMainFrame())
          ->AppendChild(kAppPageFrameName);
  AppPageFrames::Note(*page, /*in_nexus_guest=*/true);
  ASSERT_TRUE(AppPageFrames::Contains(*page));

  const blink::DedicatedWorkerToken from_app_page, nested, from_guest;
  const url::Origin origin;
  const content::ChildProcessId process;
  workers->OnWorkerCreated(from_app_page, process, origin, page->GetGlobalId());
  workers->OnWorkerCreated(nested, process, origin, from_app_page);
  EXPECT_FALSE(workers->has_workers());

  workers->OnWorkerCreated(from_guest, process, origin,
                           guest->GetPrimaryMainFrame()->GetGlobalId());
  EXPECT_TRUE(workers->has_workers());
  host()->Shutdown();
}

// The worker tracker counts workers of frames in the parked page's guests,
// and their nested workers, and nothing the page itself or another page runs.
TEST_F(NexusBackgroundPanelHostTest, ParkedPageWorkersCountOnlyTheGuests) {
  ASSERT_TRUE(host());
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  AttachGuest(raw);
  host()->Park(std::move(contents));
  NexusParkedPageWorkers* workers = host()->parked_workers_for_testing();
  ASSERT_TRUE(workers);
  int changes = 0;
  base::CallbackListSubscription subscription =
      NexusBackgroundPanelHost::AddStateChangedCallback(
          base::BindRepeating([](int* count) { ++*count; }, &changes));

  content::WebContents* guest = raw->GetInnerWebContents().front();
  const blink::DedicatedWorkerToken from_page, from_guest, nested;
  const url::Origin origin;
  const content::ChildProcessId process;
  workers->OnWorkerCreated(from_page, process, origin,
                           raw->GetPrimaryMainFrame()->GetGlobalId());
  EXPECT_FALSE(workers->has_workers()) << "the page's own frame is no guest";
  EXPECT_EQ(0, changes);

  workers->OnWorkerCreated(from_guest, process, origin,
                           guest->GetPrimaryMainFrame()->GetGlobalId());
  EXPECT_TRUE(workers->has_workers());
  EXPECT_EQ(1, changes);
  workers->OnWorkerCreated(nested, process, origin, from_guest);
  workers->OnBeforeWorkerDestroyed(from_guest,
                                   guest->GetPrimaryMainFrame()->GetGlobalId());
  EXPECT_TRUE(workers->has_workers()) << "the nested worker still runs";
  EXPECT_EQ(1, changes);
  EXPECT_FALSE(NexusBackgroundPanelHost::IsParkedAndIdle(raw));
  workers->OnBeforeWorkerDestroyed(nested, from_guest);
  EXPECT_FALSE(workers->has_workers());
  EXPECT_EQ(2, changes);
  host()->Shutdown();
}

// An idle parked page is destroyed as soon as it is parked; the runtime host
// page is not. (P-2)
TEST_F(NexusBackgroundPanelHostTest, IdleParkedPageIsReleasedAtOnce) {
  ASSERT_TRUE(host());
  StartLiveRuntime();
  content::WebContents* runtime = host()->runtime_host_for_testing();
  host()->Park(MakeContents());

  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host()->has_parked());
  EXPECT_EQ(runtime, host()->runtime_host_for_testing());
  EXPECT_EQ(nullptr, host()->Take());
  host()->Shutdown();
}

// Without a live runtime host guest the parked page may carry the runtime, so
// it is kept; it is destroyed once the runtime turns live. (P-2)
TEST_F(NexusBackgroundPanelHostTest, ParkedPageWithoutALiveRuntimeIsKept) {
  ASSERT_TRUE(host());
  host()->Park(MakeContents());
  task_environment()->FastForwardBy(base::Minutes(5));
  EXPECT_TRUE(host()->has_parked());

  StartLiveRuntime();
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host()->has_parked());
  host()->Shutdown();
}

// A runtime host guest that only shows a failed load (here an HTTP error)
// runs no runtime, so the parked page, which may then carry it, is kept. (P-2)
TEST_F(NexusBackgroundPanelHostTest, FailedRuntimeLoadKeepsTheParkedPage) {
  ASSERT_TRUE(host());
  StartLiveRuntime();
  content::WebContents* guest =
      host()->runtime_host_for_testing()->GetInnerWebContents().front();
  guest->GetController().GetLastCommittedEntry()->SetHttpStatusCode(503);
  host()->Park(MakeContents());

  task_environment()->FastForwardBy(base::Minutes(5));
  EXPECT_TRUE(host()->has_parked());
  EXPECT_FALSE(host()->runtime_host_has_guest());
  host()->Shutdown();
}

// A worker in the parked page (an import, unsaved work) keeps it, and the
// page is destroyed when the last one ends. (P-2)
TEST_F(NexusBackgroundPanelHostTest, WorkerInTheParkedPageKeepsIt) {
  ASSERT_TRUE(host());
  StartLiveRuntime();
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  AttachGuest(raw);
  host()->Park(std::move(contents));
  NexusParkedPageWorkers* workers = host()->parked_workers_for_testing();
  ASSERT_TRUE(workers);
  const content::GlobalRenderFrameHostId frame =
      raw->GetInnerWebContents().front()->GetPrimaryMainFrame()->GetGlobalId();

  const blink::DedicatedWorkerToken worker;
  workers->OnWorkerCreated(worker, content::ChildProcessId(), url::Origin(),
                           frame);
  task_environment()->FastForwardBy(base::Minutes(5));
  EXPECT_TRUE(host()->has_parked());

  workers->OnBeforeWorkerDestroyed(worker, frame);
  task_environment()->RunUntilIdle();
  EXPECT_FALSE(host()->has_parked());
  host()->Shutdown();
}

// A page taken back before its release runs is kept by the new window.
TEST_F(NexusBackgroundPanelHostTest, TakingThePageBackCancelsTheRelease) {
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      kParkedUiReleaseDelaySwitch, "2000");
  ASSERT_TRUE(host());
  StartLiveRuntime();
  std::unique_ptr<content::WebContents> first = MakeContents();
  content::WebContents* first_raw = first.get();
  host()->Park(std::move(first));
  task_environment()->FastForwardBy(base::Seconds(1));
  std::unique_ptr<content::WebContents> taken = host()->Take();
  EXPECT_EQ(taken.get(), first_raw);

  // A page parked after the take gets a full delay of its own, not the rest
  // of the cancelled one.
  host()->Park(std::move(taken));
  task_environment()->FastForwardBy(base::Milliseconds(1500));
  EXPECT_TRUE(host()->has_parked());
  task_environment()->FastForwardBy(base::Milliseconds(500));
  EXPECT_FALSE(host()->has_parked());
  host()->Shutdown();
}

// A page whose guest plays audio is kept until a delay ends with it silent.
TEST_F(NexusBackgroundPanelHostTest, AudibleParkedPageIsKept) {
  ASSERT_TRUE(host());
  StartLiveRuntime();
  std::unique_ptr<content::WebContents> contents = MakeContents();
  content::WebContents* raw = contents.get();
  AttachGuest(raw);
  content::WebContentsTester* guest = content::WebContentsTester::For(
      raw->GetInnerWebContents().front());
  guest->SetIsCurrentlyAudible(true);
  host()->Park(std::move(contents));
  const base::TimeDelta recheck =
      NexusBackgroundPanelHost::kAudibleRecheckDelay;

  task_environment()->FastForwardBy(recheck * 3);
  EXPECT_TRUE(host()->has_parked());
  guest->SetIsCurrentlyAudible(false);
  task_environment()->FastForwardBy(recheck);
  EXPECT_FALSE(host()->has_parked());
  host()->Shutdown();
}

TEST_F(NexusBackgroundPanelHostTest, SwitchOverridesTheReleaseDelay) {
  base::test::ScopedCommandLine command_line;
  command_line.GetProcessCommandLine()->AppendSwitchASCII(
      kParkedUiReleaseDelaySwitch, "2000");
  ASSERT_TRUE(host());
  StartLiveRuntime();
  host()->Park(MakeContents());
  task_environment()->FastForwardBy(base::Milliseconds(1999));
  EXPECT_TRUE(host()->has_parked());
  task_environment()->FastForwardBy(base::Milliseconds(1));
  EXPECT_FALSE(host()->has_parked());
  host()->Shutdown();
}

// The group keys are three distinct addresses.
TEST_F(NexusBackgroundPanelHostTest, GuestGroupKeysAreDistinct) {
  using custom_browser::NexusGuestGroupsSlot;
  using custom_browser::NexusGuestGroupsUserDataKey;
  const void* enabled =
      NexusGuestGroupsUserDataKey(NexusGuestGroupsSlot::kEnabled);
  const void* runtime =
      NexusGuestGroupsUserDataKey(NexusGuestGroupsSlot::kRuntime);
  const void* ui = NexusGuestGroupsUserDataKey(NexusGuestGroupsSlot::kUi);
  EXPECT_NE(enabled, runtime);
  EXPECT_NE(enabled, ui);
  EXPECT_NE(runtime, ui);
}

// The "nexus" partition has two process groups while the service lives: one
// SiteInstance each, unrelated to one another, and none for other partitions.
TEST_F(NexusBackgroundPanelHostTest, GuestGroupsLiveWithTheService) {
  const auto nexus_config = content::StoragePartitionConfig::Create(
      profile(), "owner", "nexus", /*in_memory=*/false);
  const auto other_config = content::StoragePartitionConfig::Create(
      profile(), "owner", "other", /*in_memory=*/false);
  using custom_browser::GetNexusGuestGroupSiteInstance;
  using custom_browser::NexusGuestGroup;
  EXPECT_FALSE(GetNexusGuestGroupSiteInstance(profile(), nexus_config,
                                              NexusGuestGroup::kRuntime));

  ASSERT_TRUE(host());
  scoped_refptr<content::SiteInstance> runtime = GetNexusGuestGroupSiteInstance(
      profile(), nexus_config, NexusGuestGroup::kRuntime);
  scoped_refptr<content::SiteInstance> ui = GetNexusGuestGroupSiteInstance(
      profile(), nexus_config, NexusGuestGroup::kUi);
  ASSERT_TRUE(runtime);
  ASSERT_TRUE(ui);
  EXPECT_EQ(runtime, GetNexusGuestGroupSiteInstance(profile(), nexus_config,
                                                    NexusGuestGroup::kRuntime));
  EXPECT_EQ(ui, GetNexusGuestGroupSiteInstance(profile(), nexus_config,
                                               NexusGuestGroup::kUi));
  EXPECT_NE(runtime, ui);
  EXPECT_FALSE(runtime->IsRelatedSiteInstance(ui.get()));
  EXPECT_FALSE(GetNexusGuestGroupSiteInstance(profile(), other_config,
                                              NexusGuestGroup::kRuntime));

  runtime.reset();
  ui.reset();
  host()->Shutdown();
  EXPECT_FALSE(GetNexusGuestGroupSiteInstance(profile(), nexus_config,
                                              NexusGuestGroup::kRuntime));
}

}  // namespace
}  // namespace nexus
