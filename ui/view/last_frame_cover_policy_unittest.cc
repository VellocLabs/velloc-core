// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/last_frame_cover_policy.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace custom_browser {
namespace {

TEST(LastFrameCoverPolicyTest, CoversTheSameArea) {
  EXPECT_TRUE(LastFrameCoverFits({3750, 2006}, {3750, 2006}));
}

TEST(LastFrameCoverPolicyTest, CoversAnAreaWithinTheSlack) {
  EXPECT_TRUE(LastFrameCoverFits({3750, 2006}, {3758, 1998}));
}

TEST(LastFrameCoverPolicyTest, LeavesAnAreaOfAnotherSize) {
  EXPECT_FALSE(LastFrameCoverFits({3750, 2006}, {3759, 2006}));
  EXPECT_FALSE(LastFrameCoverFits({3750, 2006}, {3750, 1997}));
}

TEST(LastFrameCoverPolicyTest, LeavesAnEmptyFrameOrArea) {
  EXPECT_FALSE(LastFrameCoverFits({}, {3750, 2006}));
  EXPECT_FALSE(LastFrameCoverFits({3750, 2006}, {}));
}

}  // namespace
}  // namespace custom_browser
