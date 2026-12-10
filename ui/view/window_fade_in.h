// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UI_VIEW_WINDOW_FADE_IN_H_
#define CUSTOM_BROWSER_UI_VIEW_WINDOW_FADE_IN_H_

#include "base/time/time.h"
#include "ui/gfx/geometry/cubic_bezier.h"

namespace custom_browser {

// How long a kNexus window shown after a close takes to become opaque. The
// page under it loads from the first moment and does not wait for it. (P-6)
inline constexpr base::TimeDelta kWindowFadeInDuration =
    base::Milliseconds(800);

// Whether a show fades the window in: only a kNexus window's first show,
// when its fresh page follows a close, and not a window already layered for
// another reason.
inline bool ShouldFadeInOnShow(bool first_show,
                               bool nexus_window,
                               bool follows_closed_window,
                               bool already_layered) {
  return first_show && nexus_window && follows_closed_window &&
         !already_layered;
}

// The window's opacity, 0 to 1, `elapsed` into its fade-in: fast out, slow
// in, the same curve as the boot overlay's.
inline float WindowFadeInOpacity(base::TimeDelta elapsed) {
  if (elapsed <= base::TimeDelta()) {
    return 0.f;
  }
  if (elapsed >= kWindowFadeInDuration) {
    return 1.f;
  }
  const gfx::CubicBezier ease(0.22, 1, 0.36, 1);
  const double y = ease.Solve(elapsed / kWindowFadeInDuration);
  return static_cast<float>(y < 0 ? 0 : (y > 1 ? 1 : y));
}

}  // namespace custom_browser

#endif  // CUSTOM_BROWSER_UI_VIEW_WINDOW_FADE_IN_H_
