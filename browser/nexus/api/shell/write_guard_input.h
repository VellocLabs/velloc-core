// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_WRITE_GUARD_INPUT_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_WRITE_GUARD_INPUT_H_

#include <string>

#include "base/values.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"

namespace nexus {

// The `guard` input of exec.bash, exec.powerShell and shell.spawn (F-45),
// read into the policy the shell service is handed.
struct WriteGuardInput {
  // False: the input is malformed; `error` says what is wrong.
  bool ok = false;
  mojom::ShellWriteGuardPolicyPtr policy;
  std::string error;
};

// Contract: `input` is `{ session_id, allow, protect? }`.
//  - `session_id`: non-empty, at most 256 bytes.
//  - `allow`: 1..256 strings of at most 32 KiB in all; each an absolute path
//    without "..", "*" only inside a component after the drive or share.
//  - `protect`: optional, 0..64 names of one or two components joined by
//    "/" or "\\", each component 1..255 bytes, without "*", "?", ":", "." or
//    "..". Sent only to a host listing `exec.guard.protect` (F-45).
//  - `exempt`: optional, 0..8 patterns of one component of 1..255 bytes,
//    without separators, "?", ":", "." or "..", written below a protected
//    name and still allowed.
// Security: the input comes from the guest and only its form is checked; the
// guard stops accidents, and the runtime owns the rules (F-45).
WriteGuardInput ReadWriteGuardInput(const base::DictValue& input);

// `{ applied, reason, refused, refusedCount }` for a result's `guard` key.
base::DictValue WriteGuardFactsToValue(const mojom::ShellWriteGuardFacts& facts);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_WRITE_GUARD_INPUT_H_
