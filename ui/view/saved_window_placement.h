// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Reads the placement a closed window left in its profile's prefs (P-6).

#ifndef CUSTOM_BROWSER_UI_VIEW_SAVED_WINDOW_PLACEMENT_H_
#define CUSTOM_BROWSER_UI_VIEW_SAVED_WINDOW_PLACEMENT_H_

#include <optional>

#include "base/values.h"
#include "ui/gfx/geometry/rect.h"

namespace custom_browser {

struct SavedWindowPlacement {
  // The position the window returns to when it is not maximized.
  gfx::Rect bounds;
  // The display's work area at the time; empty when none was saved.
  gfx::Rect work_area;
  bool maximized = false;
};

// The placement in |dict|, the value of the window placement pref. nullopt
// when |dict| is null or lacks an edge or the maximized state.
inline std::optional<SavedWindowPlacement> ParseSavedWindowPlacement(
    const base::DictValue* dict) {
  if (!dict) {
    return std::nullopt;
  }
  const std::optional<int> left = dict->FindInt("left");
  const std::optional<int> top = dict->FindInt("top");
  const std::optional<int> right = dict->FindInt("right");
  const std::optional<int> bottom = dict->FindInt("bottom");
  const std::optional<bool> maximized = dict->FindBool("maximized");
  if (!left || !top || !right || !bottom || !maximized) {
    return std::nullopt;
  }
  SavedWindowPlacement placement;
  placement.bounds.SetByBounds(*left, *top, *right, *bottom);
  placement.maximized = *maximized;
  const std::optional<int> area_left = dict->FindInt("work_area_left");
  const std::optional<int> area_top = dict->FindInt("work_area_top");
  const std::optional<int> area_right = dict->FindInt("work_area_right");
  const std::optional<int> area_bottom = dict->FindInt("work_area_bottom");
  if (area_left && area_top && area_right && area_bottom) {
    placement.work_area.SetByBounds(*area_left, *area_top, *area_right,
                                    *area_bottom);
  }
  return placement;
}

}  // namespace custom_browser

#endif  // CUSTOM_BROWSER_UI_VIEW_SAVED_WINDOW_PLACEMENT_H_
