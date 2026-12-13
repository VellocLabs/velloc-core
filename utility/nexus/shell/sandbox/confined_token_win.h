// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_TOKEN_WIN_H_
#define CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_TOKEN_WIN_H_

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/types/expected.h"
#include "base/win/access_token.h"
#include "base/win/scoped_handle.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_launch.h"

namespace nexus {

// Why a confined token could not be built: the step that failed and the
// Win32 code it left.
struct ConfinedTokenError {
  std::string step;
  DWORD win32_error = ERROR_SUCCESS;

  std::string ToString() const;
};

// What a confined token is made of. The builder applies exactly this; which
// shape a level uses is the caller's choice.
//
// Security: `write_restricted` makes every write pass a second access check
// against `restricting_sids` on top of the user's own; reads take the user's
// check alone. `low_integrity` lowers the token to Low, which closes writes
// to everything not labelled Low. A shape with neither confines nothing and
// is refused, as is a restricting list without `write_restricted` or
// `write_restricted` without a list.
struct ConfinedTokenShape {
  ConfinedTokenShape();
  ConfinedTokenShape(ConfinedTokenShape&&);
  ConfinedTokenShape& operator=(ConfinedTokenShape&&);
  ~ConfinedTokenShape();

  using Result = base::expected<ConfinedTokenShape, ConfinedTokenError>;

  // The strict shape; named pipes fail under it (piped .NET and npm children).
  // Write-restricted to the logon SID and Everyone, which process start-up
  // needs at every level, plus the capability SIDs at `kWorkspaceWrite`
  // (at least one is required there; `kReadOnly` leaves them out, so a grant
  // left on a directory gives a read-only child nothing). Low integrity. The
  // default DACL entry names the temp SID, else the workspace SID, else
  // Everyone.
  static Result Strict(ConfinementLevel level,
                       const base::win::Sid* workspace_sid,
                       const base::win::Sid* temp_sid);

  // `Strict` with the user's own SID on the restricting list as well: the
  // second check then passes wherever the user may write, so only the
  // integrity level confines.
  static Result StrictWithUser(ConfinementLevel level,
                               const base::win::Sid* workspace_sid,
                               const base::win::Sid* temp_sid);

  // The fenced shape workspace-write uses by default (F-44):
  // `StrictWithUser` at `kWorkspaceWrite` with the fence marker on the
  // restricting list as well. The user SID lets the second check pass where
  // the user may write, so pipes and process start-up work; the marker meets
  // the deny entry each prepared root carries right behind its own allow
  // entry, so only the roots whose capability is on this token are writable.
  // At least one capability SID is required.
  static Result Fence(const base::win::Sid* workspace_sid,
                      const base::win::Sid* temp_sid);

  // Low integrity alone, with no restricting SIDs: the relaxed shape. Every
  // directory labelled Low is writable, and no default DACL entry is needed.
  static ConfinedTokenShape LowIntegrityOnly();

  bool write_restricted = true;
  std::vector<base::win::Sid> restricting_sids;
  bool low_integrity = true;
  // When set, the token's default DACL gains a full-access entry for it, so
  // objects the child creates without a security descriptor, anonymous pipes
  // among them, pass the second check. Must be a restricting SID to help.
  std::optional<base::win::Sid> default_dacl_sid;
};

// A primary token for a shell child whose writes are confined (F-44):
// derived from a process token with every privilege but change-notify
// removed, then shaped by a `ConfinedTokenShape`.
//
// Security: building it yields this token or an error; there is no weaker
// token to fall back to.
class ConfinedToken : public base::RefCountedThreadSafe<ConfinedToken> {
 public:
  using Result =
      base::expected<scoped_refptr<ConfinedToken>, ConfinedTokenError>;

  // Derives the token from the current process token, owned by the user
  // even when that process is elevated (F-44).
  static Result Create(const ConfinedTokenShape& shape);

  // Derives the token from `source`, which needs TOKEN_DUPLICATE access.
  static Result CreateFrom(const base::win::AccessToken& source,
                           const ConfinedTokenShape& shape);

  // Wraps `token` as it is, with nothing checked or applied.
  static scoped_refptr<ConfinedToken> AdoptForTesting(
      base::win::ScopedHandle token);

  ConfinedToken(const ConfinedToken&) = delete;
  ConfinedToken& operator=(const ConfinedToken&) = delete;

  // The primary token handle, valid for this object's lifetime.
  HANDLE handle() const { return token_.get(); }

 private:
  friend class base::RefCountedThreadSafe<ConfinedToken>;

  explicit ConfinedToken(base::win::ScopedHandle token);
  ~ConfinedToken();

  const base::win::ScopedHandle token_;
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_UTILITY_NEXUS_SHELL_SANDBOX_CONFINED_TOKEN_WIN_H_
