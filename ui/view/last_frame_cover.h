// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_H_
#define CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_H_

#include <memory>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_delegate.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace content {
class WebContents;
}  // namespace content

namespace custom_browser {

// Draws the frame a closed kNexus window left over the next window's page
// area, natively (a layer at the top of the window's layer tree), from the
// window's first show until the page has its own copy of the frame on screen
// or its UI up. Above the page and the native
// views placed over it, but under the window's caption buttons; it takes no
// input. (P-6)
//
// Contract: UI thread. `page_area` is the view the page renders in and must
// outlive this object. The PNG is decoded off the UI thread; the cover shows
// once it is decoded, and only when the frame fits the page area
// (LastFrameCoverFits). It goes on `Release()`, after kLastFrameCoverMax, when
// the page area changes size, or with this object.
class LastFrameCover : public views::ViewObserver, public ui::LayerDelegate {
 public:
  LastFrameCover(views::View* page_area,
                 scoped_refptr<base::RefCountedMemory> png);
  LastFrameCover(const LastFrameCover&) = delete;
  LastFrameCover& operator=(const LastFrameCover&) = delete;
  ~LastFrameCover() override;

  // Takes the cover away; later calls and a decode still running do nothing.
  void Release();
  // Keeps the cover above native views attached after it.
  void Raise();

  bool showing() const { return layer_ != nullptr; }

 private:
  // views::ViewObserver: a page area of a new size takes the cover away.
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;
  // ui::LayerDelegate:
  void OnPaintLayer(const ui::PaintContext& context) override;
  void OnDeviceScaleFactorChanged(float old_device_scale_factor,
                                  float new_device_scale_factor) override {}

  void OnDecoded(SkBitmap bitmap);
  gfx::Rect PageAreaInWidget() const;
  void KeepWindowButtonsAbove();

  const raw_ptr<views::View> page_area_;
  bool released_ = false;
  gfx::Rect shown_bounds_;
  gfx::ImageSkia image_;
  std::unique_ptr<ui::Layer> layer_;
  base::OneShotTimer limit_;
  base::ScopedObservation<views::View, views::ViewObserver> page_area_watch_{
      this};
  base::WeakPtrFactory<LastFrameCover> weak_ptr_factory_{this};
};

// The page in `page` says its own copy of the frame is on screen, or its UI
// is: runs the hook its window left on it, once. Neither does anything for a
// page without one.
void SetLastFrameCoverReleaseHook(content::WebContents* page,
                                  base::OnceClosure release);
void ReleaseLastFrameCoverOf(content::WebContents* page);

}  // namespace custom_browser

#endif  // CUSTOM_BROWSER_UI_VIEW_LAST_FRAME_COVER_H_
