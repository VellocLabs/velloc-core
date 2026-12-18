// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/app_info/nexus_app_foreground_watcher.h"

#include <vector>

#include "base/functional/bind.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

class NexusAppForegroundWatcherTest : public testing::Test {
 protected:
  void SetUp() override {
    watcher().SetReaderForTesting(base::BindRepeating(
        [](bool* in_foreground) { return *in_foreground; }, &in_foreground_));
    subscription_ = watcher().AddListener(base::BindRepeating(
        [](std::vector<bool>* heard, bool in_foreground) {
          heard->push_back(in_foreground);
        },
        &heard_));
  }

  void TearDown() override {
    subscription_ = {};
    watcher().SetReaderForTesting({});
  }

  NexusAppForegroundWatcher& watcher() {
    return NexusAppForegroundWatcher::Get();
  }

  base::test::SingleThreadTaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::UI};
  bool in_foreground_ = true;
  std::vector<bool> heard_;
  base::CallbackListSubscription subscription_;
};

TEST_F(NexusAppForegroundWatcherTest, TheFirstReadingIsReported) {
  in_foreground_ = false;
  watcher().OnForegroundChanged();
  EXPECT_EQ(heard_, std::vector<bool>({false}));
}

TEST_F(NexusAppForegroundWatcherTest, AGainIsToldOnceAndALossEveryTime) {
  watcher().OnForegroundChanged();
  watcher().OnForegroundChanged();
  in_foreground_ = false;
  watcher().OnForegroundChanged();
  watcher().OnForegroundChanged();
  in_foreground_ = true;
  watcher().OnForegroundChanged();
  EXPECT_EQ(heard_, std::vector<bool>({true, false, false, true}));
}

TEST_F(NexusAppForegroundWatcherTest, ADroppedSubscriptionHearsNothing) {
  subscription_ = {};
  in_foreground_ = false;
  watcher().OnForegroundChanged();
  EXPECT_TRUE(heard_.empty());
}

}  // namespace
}  // namespace nexus
