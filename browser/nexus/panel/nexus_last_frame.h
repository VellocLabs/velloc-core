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
#include "content/public/browser/render_widget_host_view.h"
#include "ui/gfx/geometry/size.h"

class SkBitmap;

namespace content {
class WebContents;
}  // namespace content

namespace nexus {

// What the kNexus window showed when it last closed: one PNG, held in memory
// only, that the next window's page draws under its boot overlay until its
// own content is ready. (P-6)
//
// Contract: UI thread. At most one frame is held; a new capture replaces it
// and a failed one clears it, so a frame is never older than the last close.
// Security: the frame is a picture of the user's sessions. It is never
// written to disk and is served only to the profile's own top-chrome page.
class NexusLastFrame {
 public:
  // How long a close waits for the copy before it goes on without one.
  static constexpr base::TimeDelta kCaptureTimeout = base::Milliseconds(200);

  NexusLastFrame();
  ~NexusLastFrame();

  NexusLastFrame(const NexusLastFrame&) = delete;
  NexusLastFrame& operator=(const NexusLastFrame&) = delete;

  // Copies what `contents` shows now. `done` runs exactly once, on the UI
  // thread, as soon as the pixels have arrived or the copy has failed (never
  // later than kCaptureTimeout, and at once for a contents with no view);
  // the PNG is encoded off the UI thread after that.
  void Capture(content::WebContents* contents, base::OnceClosure done);

  void Clear();

  // Null while no frame is held.
  scoped_refptr<base::RefCountedMemory> png() const { return png_; }
  // The frame's size in DIPs; empty while no frame is held.
  gfx::Size size() const { return size_; }

  void SetForTesting(scoped_refptr<base::RefCountedMemory> png,
                     const gfx::Size& size);

 private:
  void OnCopied(uint64_t generation,
                const gfx::Size& size,
                base::OnceClosure done,
                const content::CopyFromSurfaceResult& result);
  void OnEncoded(uint64_t generation,
                 const gfx::Size& size,
                 std::optional<std::vector<uint8_t>> png);

  // Bumped by every Capture and Clear: a result of an older one is dropped.
  uint64_t generation_ = 0;
  scoped_refptr<base::RefCountedMemory> png_;
  gfx::Size size_;
  base::WeakPtrFactory<NexusLastFrame> weak_ptr_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_PANEL_NEXUS_LAST_FRAME_H_
