// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/saved_window_placement.h"

#include "testing/gtest/include/gtest/gtest.h"

namespace custom_browser {
namespace {

base::DictValue Placement(bool maximized) {
  base::DictValue dict;
  dict.Set("left", 30);
  dict.Set("top", 40);
  dict.Set("right", 1030);
  dict.Set("bottom", 740);
  dict.Set("maximized", maximized);
  return dict;
}

TEST(SavedWindowPlacementTest, ReadsBoundsAndMaximizedState) {
  const base::DictValue dict = Placement(/*maximized=*/true);
  const auto placement = ParseSavedWindowPlacement(&dict);
  ASSERT_TRUE(placement);
  EXPECT_EQ(gfx::Rect(30, 40, 1000, 700), placement->bounds);
  EXPECT_TRUE(placement->work_area.IsEmpty());
  EXPECT_TRUE(placement->maximized);

  const base::DictValue normal = Placement(/*maximized=*/false);
  ASSERT_TRUE(ParseSavedWindowPlacement(&normal));
  EXPECT_FALSE(ParseSavedWindowPlacement(&normal)->maximized);
}

TEST(SavedWindowPlacementTest, ReadsTheWorkArea) {
  base::DictValue dict = Placement(false);
  dict.Set("work_area_left", 0);
  dict.Set("work_area_top", 0);
  dict.Set("work_area_right", 1920);
  dict.Set("work_area_bottom", 1040);
  const auto placement = ParseSavedWindowPlacement(&dict);
  ASSERT_TRUE(placement);
  EXPECT_EQ(gfx::Rect(0, 0, 1920, 1040), placement->work_area);
}

TEST(SavedWindowPlacementTest, RefusesAnIncompletePlacement) {
  EXPECT_FALSE(ParseSavedWindowPlacement(nullptr));
  for (const char* key : {"left", "top", "right", "bottom", "maximized"}) {
    base::DictValue dict = Placement(true);
    dict.Remove(key);
    EXPECT_FALSE(ParseSavedWindowPlacement(&dict)) << key;
  }
}

}  // namespace
}  // namespace custom_browser
