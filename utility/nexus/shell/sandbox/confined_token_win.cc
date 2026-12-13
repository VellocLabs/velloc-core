// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"

#include <algorithm>
#include <utility>

#include "base/memory/ptr_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/win/access_control_list.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

namespace nexus {

namespace {

// Access the launch needs on the finished token: CreateProcessAsUserW reads
// and assigns it, and the integrity level and default DACL are set on it.
constexpr ACCESS_MASK kConfinedTokenAccess =
    TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT;

base::unexpected<ConfinedTokenError> Fail(const char* step, DWORD win32_error) {
  return base::unexpected(ConfinedTokenError{step, win32_error});
}

// Names the token's user as its owner. An elevated process owns its token as
// the Administrators group, and a named pipe grants write to its creator
// through the owner only, so a pipe a fenced child made would refuse its own
// write end. Only a shape that lists the user in its restricting SIDs can
// pass that entry, which is why the caller asks only then (F-44).
// SeRestorePrivilege, present but disabled in an elevated process, is what
// names an owner other than the source token's.
bool NameTheUserAsOwner(const base::win::AccessToken& token) {
  const base::win::Sid user = token.User();
  TOKEN_OWNER owner = {};
  owner.Owner = user.GetPSID();
  if (::SetTokenInformation(token.get(), TokenOwner, &owner, sizeof(owner))) {
    return true;
  }
  if (::GetLastError() != ERROR_PRIVILEGE_NOT_HELD) {
    return false;
  }
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess(
          /*impersonation=*/false, TOKEN_ADJUST_PRIVILEGES);
  if (!self) {
    return false;
  }
  std::optional<bool> was_enabled = self->SetPrivilege(SE_RESTORE_NAME, true);
  if (!was_enabled) {
    return false;
  }
  const bool named =
      ::SetTokenInformation(token.get(), TokenOwner, &owner, sizeof(owner));
  if (!*was_enabled) {
    self->SetPrivilege(SE_RESTORE_NAME, false);
  }
  return named;
}

// Which SIDs join the logon SID and Everyone on the restricting list.
enum class Extra { kNone, kUser, kUserAndFenceMarker };

ConfinedTokenShape::Result BuildStrict(ConfinementLevel level,
                                       const base::win::Sid* workspace_sid,
                                       const base::win::Sid* temp_sid,
                                       Extra extra) {
  const bool writes = level == ConfinementLevel::kWorkspaceWrite;
  if (writes && !workspace_sid && !temp_sid) {
    return Fail("capability SID check", ERROR_INVALID_PARAMETER);
  }
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess();
  if (!self) {
    return Fail("OpenProcessToken", ::GetLastError());
  }
  std::optional<base::win::Sid> logon_sid = self->LogonId();
  if (!logon_sid) {
    return Fail("logon SID lookup", ::GetLastError());
  }

  ConfinedTokenShape shape;
  shape.restricting_sids.push_back(std::move(*logon_sid));
  shape.restricting_sids.emplace_back(base::win::WellKnownSid::kWorld);
  shape.default_dacl_sid = base::win::Sid(base::win::WellKnownSid::kWorld);
  if (writes && workspace_sid) {
    shape.restricting_sids.push_back(workspace_sid->Clone());
    shape.default_dacl_sid = workspace_sid->Clone();
  }
  if (writes && temp_sid) {
    shape.restricting_sids.push_back(temp_sid->Clone());
    shape.default_dacl_sid = temp_sid->Clone();
  }
  if (extra != Extra::kNone) {
    shape.restricting_sids.push_back(self->User());
  }
  if (extra == Extra::kUserAndFenceMarker) {
    shape.restricting_sids.push_back(FenceMarkerSid().Clone());
  }
  return shape;
}

}  // namespace

std::string ConfinedTokenError::ToString() const {
  return step + " failed (Win32 " + base::NumberToString(win32_error) + ")";
}

ConfinedTokenShape::ConfinedTokenShape() = default;
ConfinedTokenShape::ConfinedTokenShape(ConfinedTokenShape&&) = default;
ConfinedTokenShape& ConfinedTokenShape::operator=(ConfinedTokenShape&&) =
    default;
ConfinedTokenShape::~ConfinedTokenShape() = default;

// static
ConfinedTokenShape::Result ConfinedTokenShape::Strict(
    ConfinementLevel level,
    const base::win::Sid* workspace_sid,
    const base::win::Sid* temp_sid) {
  return BuildStrict(level, workspace_sid, temp_sid, Extra::kNone);
}

// static
ConfinedTokenShape::Result ConfinedTokenShape::StrictWithUser(
    ConfinementLevel level,
    const base::win::Sid* workspace_sid,
    const base::win::Sid* temp_sid) {
  return BuildStrict(level, workspace_sid, temp_sid, Extra::kUser);
}

// static
ConfinedTokenShape::Result ConfinedTokenShape::Fence(
    const base::win::Sid* workspace_sid,
    const base::win::Sid* temp_sid) {
  return BuildStrict(ConfinementLevel::kWorkspaceWrite, workspace_sid,
                     temp_sid, Extra::kUserAndFenceMarker);
}

// static
ConfinedTokenShape ConfinedTokenShape::LowIntegrityOnly() {
  ConfinedTokenShape shape;
  shape.write_restricted = false;
  return shape;
}

ConfinedToken::ConfinedToken(base::win::ScopedHandle token)
    : token_(std::move(token)) {}

ConfinedToken::~ConfinedToken() = default;

// static
ConfinedToken::Result ConfinedToken::Create(const ConfinedTokenShape& shape) {
  std::optional<base::win::AccessToken> source =
      base::win::AccessToken::FromCurrentProcess(
          /*impersonation=*/false, TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY);
  if (!source) {
    return Fail("OpenProcessToken", ::GetLastError());
  }
  return CreateFrom(*source, shape);
}

// static
ConfinedToken::Result ConfinedToken::CreateFrom(
    const base::win::AccessToken& source,
    const ConfinedTokenShape& shape) {
  if (shape.write_restricted == shape.restricting_sids.empty() ||
      (!shape.write_restricted && !shape.low_integrity)) {
    return Fail("token shape check", ERROR_INVALID_PARAMETER);
  }

  // LUA_TOKEN is left out: with it nothing starts under the built-in
  // Administrator account.
  const DWORD flags =
      DISABLE_MAX_PRIVILEGE | (shape.write_restricted ? WRITE_RESTRICTED : 0);
  std::optional<base::win::AccessToken> token = source.CreateRestricted(
      flags, /*sids_to_disable=*/{}, /*privileges_to_delete=*/{},
      shape.restricting_sids, kConfinedTokenAccess);
  if (!token) {
    return Fail("CreateRestrictedToken", ::GetLastError());
  }

  // A named pipe admits write only through an entry for a restricting SID, so
  // only a shape that lists the user can gain anything from owning the token
  // as the user; the strict shape deliberately leaves the user out (F-44).
  const base::win::Sid user = token->User();
  if (std::ranges::find(shape.restricting_sids, user) !=
          shape.restricting_sids.end() &&
      token->Owner() != user && !NameTheUserAsOwner(*token)) {
    return Fail("SetTokenInformation(TokenOwner)", ::GetLastError());
  }

  if (shape.low_integrity &&
      !token->SetIntegrityLevel(SECURITY_MANDATORY_LOW_RID)) {
    return Fail("SetTokenInformation(TokenIntegrityLevel)", ::GetLastError());
  }

  if (shape.default_dacl_sid) {
    std::optional<base::win::AccessControlList> default_dacl =
        token->DefaultDacl();
    if (!default_dacl) {
      return Fail("GetTokenInformation(TokenDefaultDacl)", ::GetLastError());
    }
    if (!default_dacl->SetEntry(*shape.default_dacl_sid,
                                base::win::SecurityAccessMode::kGrant,
                                GENERIC_ALL, /*inheritance=*/0)) {
      return Fail("SetEntriesInAcl(default DACL)", ::GetLastError());
    }
    if (!token->SetDefaultDacl(*default_dacl)) {
      return Fail("SetTokenInformation(TokenDefaultDacl)", ::GetLastError());
    }
  }

  return base::WrapRefCounted(new ConfinedToken(token->release()));
}

// static
scoped_refptr<ConfinedToken> ConfinedToken::AdoptForTesting(
    base::win::ScopedHandle token) {
  return base::WrapRefCounted(new ConfinedToken(std::move(token)));
}

}  // namespace nexus
