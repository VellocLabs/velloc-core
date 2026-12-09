// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/panel/nexus_last_frame.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/task/thread_pool.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/rect.h"

namespace nexus {

NexusLastFrame::NexusLastFrame() = default;
NexusLastFrame::~NexusLastFrame() = default;

void NexusLastFrame::Capture(content::WebContents* contents,
                             base::OnceClosure done) {
  Clear();
  content::RenderWidgetHostView* view =
      contents ? contents->GetRenderWidgetHostView() : nullptr;
  const gfx::Size size = view ? view->GetViewBounds().size() : gfx::Size();
  if (size.IsEmpty()) {
    std::move(done).Run();
    return;
  }
  // An empty source rect and output size: the whole surface, unscaled.
  view->CopyFromSurface(
      gfx::Rect(), gfx::Size(), kCaptureTimeout,
      base::BindOnce(&NexusLastFrame::OnCopied, weak_ptr_factory_.GetWeakPtr(),
                     generation_, size, std::move(done)));
}

void NexusLastFrame::Clear() {
  ++generation_;
  png_.reset();
  size_ = gfx::Size();
}

void NexusLastFrame::SetForTesting(scoped_refptr<base::RefCountedMemory> png,
                                   const gfx::Size& size) {
  Clear();
  png_ = std::move(png);
  size_ = size;
}

void NexusLastFrame::OnCopied(uint64_t generation,
                              const gfx::Size& size,
                              base::OnceClosure done,
                              const content::CopyFromSurfaceResult& result) {
  if (generation == generation_ && result.has_value() &&
      !result->bitmap.drawsNothing()) {
    SkBitmap bitmap = result->bitmap;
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
                       weak_ptr_factory_.GetWeakPtr(), generation, size));
  }
  std::move(done).Run();
}

void NexusLastFrame::OnEncoded(uint64_t generation,
                               const gfx::Size& size,
                               std::optional<std::vector<uint8_t>> png) {
  if (generation != generation_ || !png || png->empty()) {
    return;
  }
  png_ = base::MakeRefCounted<base::RefCountedBytes>(std::move(*png));
  size_ = size;
}

}  // namespace nexus
