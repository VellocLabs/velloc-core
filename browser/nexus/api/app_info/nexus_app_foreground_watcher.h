// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_APP_INFO_NEXUS_APP_FOREGROUND_WATCHER_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_APP_INFO_NEXUS_APP_FOREGROUND_WATCHER_H_

#include <optional>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "base/sequence_checker.h"

namespace nexus {

// Contract: tells its listeners when the foreground window starts or stops
// belonging to this process (P-3). In the foreground is told once per gain;
// out of it is told again on every later system foreground change, so a
// listener added after the loss still learns of it. One sequence only: the
// browser's UI thread.
// Where `Supported()` is false nothing is ever reported.
class NexusAppForegroundWatcher {
 public:
  using Listener = base::RepeatingCallback<void(bool in_foreground)>;
  using Reader = base::RepeatingCallback<bool()>;

  static NexusAppForegroundWatcher& Get();

  // Whether this platform reports foreground changes.
  static bool Supported();

  NexusAppForegroundWatcher(const NexusAppForegroundWatcher&) = delete;
  NexusAppForegroundWatcher& operator=(const NexusAppForegroundWatcher&) =
      delete;

  // Starts watching on the first listener. The listener is dropped with the
  // returned subscription.
  base::CallbackListSubscription AddListener(Listener listener);

  // The system reported a foreground change: reads the state and tells the
  // listeners, except a repeat of in the foreground.
  void OnForegroundChanged();

  // Test seam: replaces the foreground reading and forgets the last state.
  void SetReaderForTesting(Reader reader);

 private:
  friend class base::NoDestructor<NexusAppForegroundWatcher>;

  NexusAppForegroundWatcher();
  ~NexusAppForegroundWatcher();

  void StartWatching();

  base::RepeatingCallbackList<void(bool)> listeners_;
  Reader reader_for_testing_;
  std::optional<bool> last_;
  bool watching_ = false;
  SEQUENCE_CHECKER(sequence_checker_);
};

// Whether this process pushes `appInfo.onAppActiveChanged` (P-3): it offers
// the memory purge and the platform reports foreground changes.
bool AppActiveEventOffered();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_APP_INFO_NEXUS_APP_FOREGROUND_WATCHER_H_
