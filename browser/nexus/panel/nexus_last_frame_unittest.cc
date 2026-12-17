// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_last_frame.h"

#include <memory>
#include <vector>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted_memory.h"
#include "base/test/task_environment.h"
#include "chrome/test/base/testing_profile.h"
#include "content/public/test/browser_task_environment.h"
#include "content/public/test/test_web_contents_factory.h"
#include "custom_browser/browser/nexus/nexus_test_support.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

scoped_refptr<base::RefCountedMemory> Bytes() {
  return base::MakeRefCounted<base::RefCountedBytes>(
      std::vector<uint8_t>{1, 2, 3});
}

std::unique_ptr<TestingProfile> BuildProfile() {
  TestingProfile::Builder builder;
  // GlicKeyedService crashes without a full browser process.
  test::AddGlicDisablingFactory(builder);
  return builder.Build();
}

class NexusLastFrameTest : public testing::Test {
 protected:
  content::BrowserTaskEnvironment task_environment_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  const std::unique_ptr<TestingProfile> profile_ = BuildProfile();
  content::TestWebContentsFactory contents_factory_;
  // The kNexus window's page, and the page of some other window.
  const raw_ptr<content::WebContents> page_ =
      contents_factory_.CreateWebContents(profile_.get());
  const raw_ptr<content::WebContents> other_page_ =
      contents_factory_.CreateWebContents(profile_.get());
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
  frame_.OfferTo(page_);
  EXPECT_TRUE(frame_.TakeOffer(page_));
  EXPECT_NE(nullptr, frame_.png()) << "the page still has to load it";
  EXPECT_FALSE(frame_.TakeOffer(page_));
  EXPECT_EQ(nullptr, frame_.png()) << "its reload drops the frame";
}

// The close that captured the frame may create the agent-tab host, whose page
// asks before the next kNexus window exists.
TEST_F(NexusLastFrameTest, AnotherWindowsPageLeavesTheFrameForTheNextWindow) {
  frame_.SetForTesting(Bytes());
  EXPECT_FALSE(frame_.TakeOffer(other_page_));
  EXPECT_NE(nullptr, frame_.png());
  frame_.OfferTo(page_);
  EXPECT_FALSE(frame_.TakeOffer(other_page_));
  EXPECT_TRUE(frame_.TakeOffer(page_));
  EXPECT_FALSE(frame_.TakeOffer(other_page_));
  EXPECT_NE(nullptr, frame_.png());
}

TEST_F(NexusLastFrameTest, AnOfferWithNoFrameGivesNothing) {
  frame_.OfferTo(page_);
  EXPECT_FALSE(frame_.TakeOffer(page_));
  frame_.SetForTesting(Bytes());
  EXPECT_FALSE(frame_.TakeOffer(page_)) << "the offer does not outlive its ask";
}

// A window whose page never asked leaves its offer open: the next window
// must not inherit a frame that old.
TEST_F(NexusLastFrameTest, AnOfferNoPageTookIsNotRenewed) {
  frame_.SetForTesting(Bytes());
  frame_.OfferTo(page_);
  frame_.OfferTo(page_);
  EXPECT_EQ(nullptr, frame_.png());
  EXPECT_FALSE(frame_.TakeOffer(page_));
}

TEST_F(NexusLastFrameTest, AnOfferedFrameIsDroppedAfterTheHold) {
  frame_.SetForTesting(Bytes());
  frame_.OfferTo(page_);
  ASSERT_TRUE(frame_.TakeOffer(page_));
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

SkBitmap SolidBitmap(int width, int height, SkColor color) {
  SkBitmap bitmap;
  bitmap.allocN32Pixels(width, height);
  bitmap.eraseColor(color);
  return bitmap;
}

TEST(NexusLastFrameComposeTest, DrawsTheInsetAtItsPlaceInDevicePixels) {
  // A 100x50 view drawn at scale 2; the inset covers its right half.
  const SkBitmap frame = ComposeLastFrame(
      SolidBitmap(200, 100, SK_ColorWHITE), gfx::Size(100, 50),
      SolidBitmap(100, 100, SK_ColorBLUE), gfx::Rect(50, 0, 50, 50));
  EXPECT_EQ(frame.getColor(10, 50), SK_ColorWHITE);
  EXPECT_EQ(frame.getColor(99, 50), SK_ColorWHITE);
  EXPECT_EQ(frame.getColor(100, 50), SK_ColorBLUE);
  EXPECT_EQ(frame.getColor(199, 99), SK_ColorBLUE);
}

TEST(NexusLastFrameComposeTest, KeepsThePageWithoutAnInset) {
  const SkBitmap frame =
      ComposeLastFrame(SolidBitmap(200, 100, SK_ColorWHITE),
                       gfx::Size(100, 50), SkBitmap(), gfx::Rect(50, 0, 50, 50));
  EXPECT_EQ(frame.getColor(150, 50), SK_ColorWHITE);
}

}  // namespace
}  // namespace nexus
