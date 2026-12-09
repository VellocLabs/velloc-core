// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_last_frame.h"

#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted_memory.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/size.h"

namespace nexus {
namespace {

scoped_refptr<base::RefCountedMemory> Bytes() {
  return base::MakeRefCounted<base::RefCountedBytes>(
      std::vector<uint8_t>{1, 2, 3});
}

TEST(NexusLastFrameTest, HoldsNothingUntilAFrameIsSet) {
  NexusLastFrame frame;
  EXPECT_EQ(nullptr, frame.png());
  EXPECT_TRUE(frame.size().IsEmpty());

  frame.SetForTesting(Bytes(), gfx::Size(800, 600));
  ASSERT_NE(nullptr, frame.png());
  EXPECT_EQ(3u, frame.png()->size());
  EXPECT_EQ(gfx::Size(800, 600), frame.size());

  frame.Clear();
  EXPECT_EQ(nullptr, frame.png());
  EXPECT_TRUE(frame.size().IsEmpty());
}

// A close that has nothing to copy must not leave the frame of an earlier
// close behind, and must not hold the close up.
TEST(NexusLastFrameTest, ACaptureWithNoViewDropsTheOldFrameAndFinishesAtOnce) {
  NexusLastFrame frame;
  frame.SetForTesting(Bytes(), gfx::Size(800, 600));
  int done = 0;
  frame.Capture(nullptr, base::BindOnce([](int* count) { ++*count; }, &done));
  EXPECT_EQ(1, done);
  EXPECT_EQ(nullptr, frame.png());
  EXPECT_TRUE(frame.size().IsEmpty());
}

}  // namespace
}  // namespace nexus
