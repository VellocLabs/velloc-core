// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/ui/view/last_frame_cover.h"

#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/supports_user_data.h"
#include "base/task/thread_pool.h"
#include "content/public/browser/web_contents.h"
#include "custom_browser/ui/view/last_frame_cover_policy.h"
#include "ui/aura/window.h"
#include "ui/display/screen.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/size_conversions.h"
#include "ui/compositor/paint_recorder.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/views/widget/widget.h"

namespace custom_browser {

namespace {

const char kReleaseHookKey[] = "custom_browser_last_frame_cover_release";

struct ReleaseHook : public base::SupportsUserData::Data {
  explicit ReleaseHook(base::OnceClosure release)
      : release(std::move(release)) {}
  base::OnceClosure release;
};

}  // namespace

void SetLastFrameCoverReleaseHook(content::WebContents* page,
                                  base::OnceClosure release) {
  page->SetUserData(kReleaseHookKey,
                    std::make_unique<ReleaseHook>(std::move(release)));
}

void ReleaseLastFrameCoverOf(content::WebContents* page) {
  if (!page) {
    return;
  }
  auto* hook = static_cast<ReleaseHook*>(page->GetUserData(kReleaseHookKey));
  if (!hook) {
    return;
  }
  base::OnceClosure release = std::move(hook->release);
  page->RemoveUserData(kReleaseHookKey);
  if (release) {
    std::move(release).Run();
  }
}

LastFrameCover::LastFrameCover(views::View* page_area,
                               scoped_refptr<base::RefCountedMemory> png)
    : page_area_(page_area) {
  if (!png || png->size() == 0) {
    released_ = true;
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::TaskPriority::USER_BLOCKING},
      base::BindOnce(
          [](scoped_refptr<base::RefCountedMemory> png) {
            return gfx::PNGCodec::Decode(*png);
          },
          std::move(png)),
      base::BindOnce(&LastFrameCover::OnDecoded,
                     weak_ptr_factory_.GetWeakPtr()));
}

LastFrameCover::~LastFrameCover() = default;

void LastFrameCover::Release() {
  released_ = true;
  limit_.Stop();
  layer_.reset();
}

void LastFrameCover::Raise() {
  if (layer_ && layer_->parent()) {
    layer_->parent()->StackAtTop(layer_.get());
    KeepWindowButtonsAbove();
  }
}

void LastFrameCover::OnViewBoundsChanged(views::View* observed_view) {
  if (layer_ && PageAreaInWidget().size() != shown_bounds_.size()) {
    Release();
  }
}

void LastFrameCover::OnViewIsDeleting(views::View* observed_view) {
  page_area_watch_.Reset();
  Release();
}

gfx::Rect LastFrameCover::PageAreaInWidget() const {
  return page_area_->ConvertRectToWidget(page_area_->GetLocalBounds());
}

void LastFrameCover::OnDecoded(SkBitmap bitmap) {
  views::Widget* parent = page_area_->GetWidget();
  if (released_ || bitmap.drawsNothing() || !parent) {
    return;
  }
  const gfx::Rect bounds = PageAreaInWidget();
  const float scale = display::Screen::Get()
                          ->GetDisplayNearestView(parent->GetNativeView())
                          .device_scale_factor();
  if (!LastFrameCoverFits(
          gfx::Size(bitmap.width(), bitmap.height()),
          gfx::ToRoundedSize(gfx::ScaleSize(gfx::SizeF(bounds.size()), scale)))) {
    released_ = true;
    return;
  }
  // One picture pixel per device pixel, from the page area's corner.
  image_ = gfx::ImageSkia(gfx::ImageSkiaRep(bitmap, scale));
  ui::Layer* root = parent->GetNativeWindow()->layer();
  layer_ = ui::Layer::Create(ui::LAYER_TEXTURED);
  layer_->SetName("LastFrameCover");
  layer_->set_delegate(this);
  // Not quite opaque: the compositor gives a page under a fully opaque layer
  // almost no frames, and the page must get ready under the cover.
  layer_->SetFillsBoundsOpaquely(false);
  layer_->SetOpacity(0.996f);
  layer_->SetBounds(bounds);
  root->Add(layer_.get());
  root->StackAtTop(layer_.get());
  KeepWindowButtonsAbove();
  layer_->SchedulePaint(gfx::Rect(bounds.size()));
  shown_bounds_ = bounds;
  page_area_watch_.Observe(page_area_.get());
  limit_.Start(FROM_HERE, kLastFrameCoverMax,
               base::BindOnce(&LastFrameCover::Release,
                              weak_ptr_factory_.GetWeakPtr()));
}

void LastFrameCover::KeepWindowButtonsAbove() {
  // The minimize, maximize and close buttons are native views drawn over the
  // page, so the frame does not show them: they stay usable above the cover.
  views::Widget* widget = page_area_->GetWidget();
  if (!widget || !layer_ || !layer_->parent()) {
    return;
  }
  std::vector<views::View*> pending = {widget->GetRootView()};
  while (!pending.empty()) {
    views::View* view = pending.back();
    pending.pop_back();
    if (std::string_view(view->GetClassName()) ==
            "BrowserCaptionButtonContainer" &&
        view->layer() && view->layer()->parent() == layer_->parent()) {
      layer_->parent()->StackAbove(view->layer(), layer_.get());
      continue;
    }
    for (views::View* child : view->children()) {
      pending.push_back(child);
    }
  }
}

void LastFrameCover::OnPaintLayer(const ui::PaintContext& context) {
  ui::PaintRecorder recorder(context, layer_->size());
  recorder.canvas()->DrawImageInt(image_, 0, 0);
}

}  // namespace custom_browser
