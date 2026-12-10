// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/window_fade_in.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace custom_browser {
namespace {

TEST(WindowFadeInTest, FadesOnlyTheFirstShowOfAWindowThatFollowsAClose) {
  EXPECT_TRUE(ShouldFadeInOnShow(/*first_show=*/true, /*nexus_window=*/true,
                                 /*follows_closed_window=*/true,
                                 /*already_layered=*/false));
  // A later show, such as a restore from minimized.
  EXPECT_FALSE(ShouldFadeInOnShow(false, true, true, false));
  // A normal browser window.
  EXPECT_FALSE(ShouldFadeInOnShow(true, false, true, false));
  // A first launch, or a window that got its parked page back.
  EXPECT_FALSE(ShouldFadeInOnShow(true, true, false, false));
  // A window layered for another reason is left as it is.
  EXPECT_FALSE(ShouldFadeInOnShow(true, true, true, true));
}

TEST(WindowFadeInTest, StartsFullyTransparent) {
  EXPECT_EQ(WindowFadeInOpacity(base::TimeDelta()), 0.f);
  EXPECT_EQ(WindowFadeInOpacity(base::Milliseconds(-5)), 0.f);
}

TEST(WindowFadeInTest, IsOpaqueOnceTheDurationHasPassed) {
  EXPECT_EQ(kWindowFadeInDuration, base::Milliseconds(800));
  EXPECT_EQ(WindowFadeInOpacity(kWindowFadeInDuration), 1.f);
  EXPECT_EQ(WindowFadeInOpacity(base::Seconds(3)), 1.f);
}

TEST(WindowFadeInTest, RisesFastFirstThenSlowly) {
  const float quarter = WindowFadeInOpacity(kWindowFadeInDuration / 4);
  const float half = WindowFadeInOpacity(kWindowFadeInDuration / 2);
  const float most = WindowFadeInOpacity(kWindowFadeInDuration * 9 / 10);
  EXPECT_GT(quarter, 0.5f);
  EXPECT_GT(half, quarter);
  EXPECT_GT(most, half);
  EXPECT_LT(most, 1.f);
  // The first quarter of the time covers more than the last half.
  EXPECT_GT(quarter, 1.f - half);
}

TEST(WindowFadeInTest, NeverFallsBackOrOvershoots) {
  float previous = 0.f;
  for (int ms = 0; ms <= 820; ++ms) {
    const float opacity = WindowFadeInOpacity(base::Milliseconds(ms));
    EXPECT_GE(opacity, previous) << ms;
    EXPECT_LE(opacity, 1.f) << ms;
    previous = opacity;
  }
}

}  // namespace
}  // namespace custom_browser
