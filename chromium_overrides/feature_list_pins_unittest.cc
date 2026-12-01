// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include <string>
#include <vector>

#include "build/build_config.h"
#include "custom_browser/chromium_overrides/feature_list_names.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_WIN)
#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/test/scoped_command_line.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "chrome/browser/win/cloud_synced_folder_checker.h"
#include "custom_browser/chromium_overrides/feature_list_override.h"
#include "components/optimization_guide/core/model_execution/model_execution_prefs.h"
#include "components/optimization_guide/core/model_execution/performance_class.h"
#include "components/prefs/testing_pref_service.h"
#include "services/on_device_model/public/cpp/service_client.h"
#endif

namespace custom_browser {
namespace {

#if BUILDFLAG(IS_WIN)
// A pin is a name on --disable-features. An upstream rename would leave the
// pin naming nothing and the feature back on, with no build error.
TEST(FeatureListPinsTest, TheCloudSyncedFolderCheckerPinNamesTheFeature) {
  EXPECT_TRUE(FeatureListNamesFeature(
      WithPinnedOffFeatures(""),
      cloud_synced_folder_checker::features::kCloudSyncedFolderChecker.name));
}

TEST(FeatureListPinsTest, StartupOverridesPresetThePerformanceClass) {
  base::test::ScopedCommandLine scoped_command_line;
  std::vector<base::FeatureList::FeatureOverrideInfo> overrides;
  AppendFeatureListOverrides(&overrides);
  EXPECT_EQ(scoped_command_line.GetProcessCommandLine()->GetSwitchValueASCII(
                kOnDevicePerformanceClassSwitch),
            kOnDevicePerformanceClassGpuBlocked);
}

// The preset must reach the classifier under the switch name it reads, so
// the device is never benchmarked: an upstream rename or a change in how the
// value is read would bring the benchmark back with no build error.
TEST(FeatureListPinsTest, PresetPerformanceClassSkipsTheDeviceBenchmark) {
  base::test::TaskEnvironment task_environment(
      base::test::TaskEnvironment::TimeSource::MOCK_TIME);
  base::test::ScopedCommandLine scoped_command_line;
  PresetOnDevicePerformanceClass(scoped_command_line.GetProcessCommandLine());

  TestingPrefServiceSimple local_state;
  optimization_guide::model_execution::prefs::RegisterLocalStatePrefs(
      local_state.registry());
  int launches = 0;
  on_device_model::ServiceClient service_client(base::BindRepeating(
      [](int* launches,
         mojo::PendingReceiver<on_device_model::mojom::OnDeviceModelService>) {
        ++*launches;
      },
      &launches));

  optimization_guide::PerformanceClassifier classifier(
      &local_state, service_client.GetSafeRef());
  classifier.ScheduleEvaluation();
  task_environment.FastForwardBy(base::Minutes(10));

  EXPECT_EQ(launches, 0);
  EXPECT_TRUE(classifier.IsPerformanceClassAvailable());
  EXPECT_EQ(optimization_guide::PerformanceClassFromPref(local_state),
            optimization_guide::OnDeviceModelPerformanceClass::kGpuBlocked);
}
#endif

}  // namespace
}  // namespace custom_browser
