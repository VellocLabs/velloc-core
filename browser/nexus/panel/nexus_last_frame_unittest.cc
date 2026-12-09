// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_last_frame.h"

#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted_memory.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

scoped_refptr<base::RefCountedMemory> Bytes() {
  return base::MakeRefCounted<base::RefCountedBytes>(
      std::vector<uint8_t>{1, 2, 3});
}

class NexusLastFrameTest : public testing::Test {
 protected:
  base::test::SingleThreadTaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  NexusLastFrame frame_;
};

TEST_F(NexusLastFrameTest, HoldsNothingUntilAFrameIsSet) {
  EXPECT_EQ(nullptr, frame_.png());
  frame_.SetForTesting(Bytes());
  ASSERT_NE(nullptr, frame_.png());
  EXPECT_EQ(3u, frame_.png()->size());
  frame_.Clear();
  EXPECT_EQ(nullptr, frame_.png());
}

// A close that has nothing to copy must not leave the frame of an earlier
// close behind, and must not hold the close up.
TEST_F(NexusLastFrameTest, ACaptureWithNoViewDropsTheOldFrameAndFinishesAtOnce) {
  frame_.SetForTesting(Bytes());
  int done = 0;
  frame_.Capture(nullptr, base::BindOnce([](int* count) { ++*count; }, &done));
  EXPECT_EQ(1, done);
  EXPECT_EQ(nullptr, frame_.png());
}

// The page of the window that follows the close draws the frame; a page that
// loads later in that window does not.
TEST_F(NexusLastFrameTest, AFrameIsOfferedToOnePageOnly) {
  frame_.SetForTesting(Bytes());
  frame_.OfferToNextPage();
  EXPECT_TRUE(frame_.TakeOffer());
  EXPECT_NE(nullptr, frame_.png()) << "the page still has to load it";
  EXPECT_FALSE(frame_.TakeOffer());
  EXPECT_EQ(nullptr, frame_.png()) << "a second page drops the frame";
}

TEST_F(NexusLastFrameTest, APageThatAsksWithNoOfferDropsTheFrame) {
  frame_.SetForTesting(Bytes());
  EXPECT_FALSE(frame_.TakeOffer());
  EXPECT_EQ(nullptr, frame_.png());
}

TEST_F(NexusLastFrameTest, AnOfferWithNoFrameGivesNothing) {
  frame_.OfferToNextPage();
  EXPECT_FALSE(frame_.TakeOffer());
  frame_.SetForTesting(Bytes());
  EXPECT_FALSE(frame_.TakeOffer()) << "the offer does not outlive its ask";
}

// A window whose page never asked leaves its offer open: the next window
// must not inherit a frame that old.
TEST_F(NexusLastFrameTest, AnOfferNoPageTookIsNotRenewed) {
  frame_.SetForTesting(Bytes());
  frame_.OfferToNextPage();
  frame_.OfferToNextPage();
  EXPECT_EQ(nullptr, frame_.png());
  EXPECT_FALSE(frame_.TakeOffer());
}

TEST_F(NexusLastFrameTest, AnOfferedFrameIsDroppedAfterTheHold) {
  frame_.SetForTesting(Bytes());
  frame_.OfferToNextPage();
  ASSERT_TRUE(frame_.TakeOffer());
  task_environment_.FastForwardBy(NexusLastFrame::kHoldAfterOffer -
                                  base::Seconds(1));
  EXPECT_NE(nullptr, frame_.png());
  task_environment_.FastForwardBy(base::Seconds(1));
  EXPECT_EQ(nullptr, frame_.png());
}

// A frame nobody was told of waits for its window however long that takes.
TEST_F(NexusLastFrameTest, AnUnofferedFrameIsKept) {
  frame_.SetForTesting(Bytes());
  task_environment_.FastForwardBy(base::Hours(8));
  EXPECT_NE(nullptr, frame_.png());
}

}  // namespace
}  // namespace nexus
