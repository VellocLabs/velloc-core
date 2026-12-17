// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_last_frame.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/memory/ref_counted.h"
#include "base/task/thread_pool.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkImage.h"
#include "ui/gfx/geometry/rect_conversions.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/rect.h"

namespace nexus {

NexusLastFrame::NexusLastFrame() = default;
NexusLastFrame::~NexusLastFrame() = default;

SkBitmap ComposeLastFrame(const SkBitmap& page,
                          const gfx::Size& page_size,
                          const SkBitmap& inset,
                          const gfx::Rect& inset_bounds) {
  if (inset.drawsNothing() || page_size.IsEmpty() || inset_bounds.IsEmpty()) {
    return page;
  }
  // The copy is in device pixels; the bounds are in view coordinates.
  const float scale = static_cast<float>(page.width()) / page_size.width();
  const gfx::Rect dest = gfx::ScaleToRoundedRect(inset_bounds, scale);
  SkBitmap composed;
  if (!composed.tryAllocPixels(page.info())) {
    return page;
  }
  SkCanvas canvas(composed);
  canvas.drawImage(page.asImage(), 0, 0);
  canvas.drawImageRect(inset.asImage(), SkRect::Make(gfx::RectToSkIRect(dest)),
                       SkSamplingOptions(SkFilterMode::kLinear));
  return composed;
}

struct NexusLastFrame::Pending {
  int waiting = 0;
  base::OnceClosure done;
  gfx::Rect page_bounds;
  gfx::Rect inset_bounds;
  SkBitmap page;
  SkBitmap inset;
};

void NexusLastFrame::Capture(content::WebContents* contents,
                             base::OnceClosure done) {
  Capture(contents, nullptr, gfx::Rect(), std::move(done));
}

void NexusLastFrame::Capture(content::WebContents* contents,
                             content::WebContents* inset,
                             const gfx::Rect& inset_bounds,
                             base::OnceClosure done) {
  Clear();
  content::RenderWidgetHostView* view =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  if (!view || view->GetViewBounds().IsEmpty()) {
    std::move(done).Run();
    return;
  }
  content::RenderWidgetHostView* inset_view =
      inset && !inset_bounds.IsEmpty() ? inset->GetRenderWidgetHostView()
                                       : nullptr;
  if (inset_view && inset_view->GetViewBounds().IsEmpty()) {
    inset_view = nullptr;
  }
  auto pending = base::MakeRefCounted<base::RefCountedData<Pending>>();
  pending->data.waiting = inset_view ? 2 : 1;
  pending->data.done = std::move(done);
  pending->data.page_bounds = gfx::Rect(view->GetViewBounds().size());
  pending->data.inset_bounds = inset_bounds;
  // An empty source rect and output size: the whole surface, unscaled.
  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(), kCaptureTimeout,
      base::BindOnce(&NexusLastFrame::OnCopied, weak_ptr_factory_.GetWeakPtr(),
                     generation_, pending, /*is_inset=*/false));
  if (inset_view) {
    inset_view->CopyFromSurface(
        gfx::Rect(), gfx::Size(), kCaptureTimeout,
        base::BindOnce(&NexusLastFrame::OnCopied,
                       weak_ptr_factory_.GetWeakPtr(), generation_, pending,
                       /*is_inset=*/true));
  }
}

void NexusLastFrame::Clear() {
  ++generation_;
  png_.reset();
  offer_open_ = false;
  offered_to_.reset();
  hold_timer_.Stop();
}

void NexusLastFrame::OfferTo(content::WebContents* contents) {
  if (offer_open_) {
    Clear();
    return;
  }
  offer_open_ = true;
  offered_to_ = contents->GetWeakPtr();
}

bool NexusLastFrame::TakeOffer(content::WebContents* contents) {
  if (!contents || offered_to_.get() != contents) {
    return false;
  }
  if (!offer_open_ || !png_) {
    Clear();
    return false;
  }
  offer_open_ = false;
  hold_timer_.Start(FROM_HERE, kHoldAfterOffer, this, &NexusLastFrame::Clear);
  return true;
}

void NexusLastFrame::SetForTesting(scoped_refptr<base::RefCountedMemory> png) {
  Clear();
  png_ = std::move(png);
}

void NexusLastFrame::OnCopied(
    uint64_t generation,
    scoped_refptr<base::RefCountedData<Pending>> pending,
    bool is_inset,
    const content::CopyFromSurfaceResult& result) {
  Pending& state = pending->data;
  if (result.has_value() && !result->bitmap.drawsNothing()) {
    (is_inset ? state.inset : state.page) = result->bitmap;
  }
  if (--state.waiting > 0) {
    return;
  }
  if (generation == generation_ && !state.page.drawsNothing()) {
    SkBitmap frame = ComposeLastFrame(state.page, state.page_bounds.size(),
                                      state.inset, state.inset_bounds);
    Encode(generation, std::move(frame));
  }
  std::move(state.done).Run();
}

void NexusLastFrame::Encode(uint64_t generation, SkBitmap bitmap) {
  bitmap.setImmutable();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](const SkBitmap& pixels) {
            return gfx::PNGCodec::FastEncodeBGRASkBitmap(
                pixels, /*discard_transparency=*/true);
          },
          std::move(bitmap)),
      base::BindOnce(&NexusLastFrame::OnEncoded,
                     weak_ptr_factory_.GetWeakPtr(), generation));
}

void NexusLastFrame::OnEncoded(uint64_t generation,
                               std::optional<std::vector<uint8_t>> png) {
  if (generation != generation_ || !png || png->empty()) {
    return;
  }
  png_ = base::MakeRefCounted<base::RefCountedBytes>(std::move(*png));
}

}  // namespace nexus
