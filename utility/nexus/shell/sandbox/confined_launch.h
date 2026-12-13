// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/types/expected.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"

namespace nexus {

// How far the writes of a confined shell child reach (F-44). A child that
// is not confined has no level: its request carries no `ConfinedLaunch`.
enum class ConfinementLevel {
  // Nothing on disk is writable. Reserved: no backend prepares it yet.
  kReadOnly,
  // The workspace root and the private temp directory are writable.
  kWorkspaceWrite,
};

// What the platform's backend prepared for one confined launch. Opaque to
// the launch points: only the backend that made it reads it.
class ConfinedLaunchState
    : public base::RefCountedThreadSafe<ConfinedLaunchState> {
 public:
  ConfinedLaunchState(const ConfinedLaunchState&) = delete;
  ConfinedLaunchState& operator=(const ConfinedLaunchState&) = delete;

  // The id of the backend that made this state, as in
  // `ConfinementBackendInfo::id`. A backend reads only its own states.
  virtual const char* backend_id() const = 0;

 protected:
  friend class base::RefCountedThreadSafe<ConfinedLaunchState>;
  ConfinedLaunchState();
  virtual ~ConfinedLaunchState();
};

// A request to launch a shell child confined (F-44). Platform-neutral.
//
// Contract: made by `PrepareConfinedLaunch`. `level`, `workspace_root` and
// `temp_dir` record what it was prepared for; `state` alone decides what the
// child may write, and the launch points read nothing else, so the fields
// must not be changed afterwards. The launch points change nothing in the
// child's environment: the caller points the temp variables at `temp_dir`.
//
// Security: a launch point given one either starts the child confined by
// `state` or fails the launch with `kConfinementUnavailableCode`. It never
// starts the child unconfined, on any platform.
//
// A backend that confines by wrapping the command (bubblewrap or Landlock on
// Linux, Seatbelt on macOS) would keep its wrapper argv in `state`.
struct ConfinedLaunch {
  ConfinedLaunch();
  ConfinedLaunch(const ConfinedLaunch&);
  ConfinedLaunch& operator=(const ConfinedLaunch&);
  ConfinedLaunch(ConfinedLaunch&&);
  ConfinedLaunch& operator=(ConfinedLaunch&&);
  ~ConfinedLaunch();

  ConfinementLevel level = ConfinementLevel::kReadOnly;
  base::FilePath workspace_root;
  base::FilePath temp_dir;
  scoped_refptr<const ConfinedLaunchState> state;
};

// The launch error code of a confined launch the platform cannot carry out.
inline constexpr char kConfinementUnavailableCode[] =
    "CONFINEMENT_UNAVAILABLE";

// True when this platform's backend can start a child confined by `launch`.
bool CanLaunchConfined(const ConfinedLaunch& launch);

// Has the platform's backend prepare a confined launch at `level`, in
// `shape` (F-44).
//
// Contract: on success the result carries the three inputs and the
// backend's state, and `CanLaunchConfined` holds for it. Otherwise the
// error says why the backend cannot confine at that level; a platform
// without a backend always answers so. Preparing the directories themselves
// is not done here.
base::expected<ConfinedLaunch, std::string> PrepareConfinedLaunch(
    ConfinementLevel level,
    const base::FilePath& workspace_root,
    const base::FilePath& temp_dir,
    ConfinementShape shape);

// How much of what a backend describes it applies on this machine.
enum class ConfinementEnforcement {
  kFull,
  kPartial,
};

// The platform's confinement backend, as later reported to the runtime.
struct ConfinementBackendInfo {
  ConfinementBackendInfo();
  ConfinementBackendInfo(const ConfinementBackendInfo&);
  ConfinementBackendInfo& operator=(const ConfinementBackendInfo&);
  ~ConfinementBackendInfo();

  // "windows-native", or "none" where there is no backend. The bridge
  // reports this id as it is (F-44 R5).
  std::string id;
  bool available = false;
  // Meaningful only when `available`.
  ConfinementEnforcement enforcement = ConfinementEnforcement::kPartial;
  // Shells, by resolver name, that do not start when confined.
  std::vector<std::string> unconfinable_shells;
};

ConfinementBackendInfo DescribeConfinementBackend();

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_LAUNCH_H_
