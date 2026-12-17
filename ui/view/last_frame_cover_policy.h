// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_POLICY_H_
#define CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_POLICY_H_

#include <cstdlib>

#include "base/time/time.h"
#include "ui/gfx/geometry/size.h"

namespace custom_browser {

// How far, in device pixels, a frame may differ from the page area it covers:
// a window placed beside another comes back a few pixels larger. The page's
// own check uses the same slack. (P-6)
inline constexpr int kLastFrameCoverSlackPx = 8;

// The longest a cover stays when the page never hands over: a picture of the
// UI takes no input.
inline constexpr base::TimeDelta kLastFrameCoverMax = base::Seconds(10);

// Whether a frame of `frame_px` device pixels, drawn unscaled from the page
// area's corner, covers a page area of `area_px` device pixels.
inline bool LastFrameCoverFits(const gfx::Size& frame_px,
                               const gfx::Size& area_px) {
  return !frame_px.IsEmpty() && !area_px.IsEmpty() &&
         std::abs(frame_px.width() - area_px.width()) <=
             kLastFrameCoverSlackPx &&
         std::abs(frame_px.height() - area_px.height()) <=
             kLastFrameCoverSlackPx;
}

}  // namespace custom_browser

#endif  // CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_POLICY_H_
