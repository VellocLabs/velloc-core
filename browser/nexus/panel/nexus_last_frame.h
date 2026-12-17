// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_LAST_FRAME_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_LAST_FRAME_H_

#include <cstdint>
#include <optional>
#include <vector>

#include "base/functional/callback_forward.h"
#include "base/memory/ref_counted_memory.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "content/public/browser/render_widget_host_view.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/geometry/rect.h"

namespace content {
class WebContents;
}  // namespace content

namespace nexus {

// `page` (device pixels of a view `page_size` in view coordinates) with
// `inset` drawn over it, scaled to fill `inset_bounds` (view coordinates).
// `page` itself when there is no inset to draw.
SkBitmap ComposeLastFrame(const SkBitmap& page,
                          const gfx::Size& page_size,
                          const SkBitmap& inset,
                          const gfx::Rect& inset_bounds);

// What the kNexus window showed when it last closed: one PNG, held in memory
// only, that the next window's page draws under its boot overlay until its
// own content is ready. (P-6)
//
// Contract: UI thread. At most one frame is held; a new capture replaces it
// and a failed one clears it. A frame is offered to one page only, the one
// OfferTo() names, and dropped kHoldAfterOffer after that page asks: it is
// drawn by the window that follows the close and by nothing after it. Any
// other page that asks gets nothing and leaves the frame as it is.
// Security: the frame is a picture of the user's sessions. It is never
// written to disk and is served only to the profile's own top-chrome page.
class NexusLastFrame {
 public:
  // How long a close waits for the copy before it goes on without one.
  static constexpr base::TimeDelta kCaptureTimeout = base::Milliseconds(200);
  // How long a frame stays loadable once a page was told of it.
  static constexpr base::TimeDelta kHoldAfterOffer = base::Seconds(30);

  NexusLastFrame();
  ~NexusLastFrame();

  NexusLastFrame(const NexusLastFrame&) = delete;
  NexusLastFrame& operator=(const NexusLastFrame&) = delete;

  // Copies what `contents` shows now. `done` runs exactly once, on the UI
  // thread, as soon as the pixels have arrived or the copy has failed (never
  // later than kCaptureTimeout, and at once for a contents with no view);
  // the PNG is encoded off the UI thread after that.
  void Capture(content::WebContents* contents, base::OnceClosure done);
  // The same, with `inset` (a page drawn over `contents`, such as a shown
  // agent tab) copied at once too and painted into the frame at
  // `inset_bounds`, in `contents`' view coordinates. `done` waits for both
  // copies; a failed inset copy leaves its area as `contents` drew it.
  void Capture(content::WebContents* contents,
               content::WebContents* inset,
               const gfx::Rect& inset_bounds,
               base::OnceClosure done);

  void Clear();

  // The page of `contents` may have the frame: called as a kNexus window
  // creates a fresh page. An offer left open by an earlier window that never
  // asked is not renewed; its frame is dropped instead.
  void OfferTo(content::WebContents* contents);
  // Whether the page of `contents` may draw the frame: true once per offer,
  // and only while a frame is held. The offered page asking again, as its
  // reload does, drops the frame.
  bool TakeOffer(content::WebContents* contents);

  // Null while no frame is held.
  scoped_refptr<base::RefCountedMemory> png() const { return png_; }

  void SetForTesting(scoped_refptr<base::RefCountedMemory> png);

 private:
  // One capture's copies, joined once both have answered.
  struct Pending;
  void OnCopied(uint64_t generation,
                scoped_refptr<base::RefCountedData<Pending>> pending,
                bool is_inset,
                const content::CopyFromSurfaceResult& result);
  void Encode(uint64_t generation, SkBitmap bitmap);
  void OnEncoded(uint64_t generation,
                 std::optional<std::vector<uint8_t>> png);

  // Bumped by every Capture and Clear: a result of an older one is dropped.
  uint64_t generation_ = 0;
  scoped_refptr<base::RefCountedMemory> png_;
  // OfferTo() was called and its page has not asked since.
  bool offer_open_ = false;
  // The page of the last OfferTo(), until the frame is cleared.
  base::WeakPtr<content::WebContents> offered_to_;
  base::OneShotTimer hold_timer_;
  base::WeakPtrFactory<NexusLastFrame> weak_ptr_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_LAST_FRAME_H_
