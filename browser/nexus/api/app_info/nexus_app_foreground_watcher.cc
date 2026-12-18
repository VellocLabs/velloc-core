// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/app_info/nexus_app_foreground_watcher.h"

#include <utility>

#include "build/build_config.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_memory_purge_gate.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

namespace nexus {

namespace {

#if BUILDFLAG(IS_WIN)
// Runs on the thread that set the hook, from its message loop.
void CALLBACK OnWinForegroundEvent(HWINEVENTHOOK /*hook*/,
                                   DWORD /*event*/,
                                   HWND /*hwnd*/,
                                   LONG /*object_id*/,
                                   LONG /*child_id*/,
                                   DWORD /*thread*/,
                                   DWORD /*time*/) {
  NexusAppForegroundWatcher::Get().OnForegroundChanged();
}
#endif

}  // namespace

// static
NexusAppForegroundWatcher& NexusAppForegroundWatcher::Get() {
  static base::NoDestructor<NexusAppForegroundWatcher> watcher;
  return *watcher;
}

// static
bool NexusAppForegroundWatcher::Supported() {
#if BUILDFLAG(IS_WIN)
  return true;
#else
  return false;
#endif
}

NexusAppForegroundWatcher::NexusAppForegroundWatcher() = default;
NexusAppForegroundWatcher::~NexusAppForegroundWatcher() = default;

base::CallbackListSubscription NexusAppForegroundWatcher::AddListener(
    Listener listener) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  StartWatching();
  return listeners_.Add(std::move(listener));
}

void NexusAppForegroundWatcher::OnForegroundChanged() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool in_foreground =
      reader_for_testing_ ? reader_for_testing_.Run() : AppWindowInForeground();
  // Out of the foreground is repeated on every system change, so a listener
  // that joined after the app lost it still hears so.
  if (in_foreground && last_ == true) {
    return;
  }
  last_ = in_foreground;
  listeners_.Notify(in_foreground);
}

void NexusAppForegroundWatcher::SetReaderForTesting(Reader reader) {
  reader_for_testing_ = std::move(reader);
  last_.reset();
}

void NexusAppForegroundWatcher::StartWatching() {
  if (watching_) {
    return;
  }
  watching_ = true;
#if BUILDFLAG(IS_WIN)
  // Out of context: the callback is queued to this thread, no code is
  // injected into other processes. The hook lives as long as the process.
  ::SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                    &OnWinForegroundEvent, 0, 0,
                    WINEVENT_OUTOFCONTEXT);
#endif
}

bool AppActiveEventOffered() {
  return NexusAppForegroundWatcher::Supported() &&
         MemoryPurgeEnabledInThisProcess();
}

}  // namespace nexus
