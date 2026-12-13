// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"

#include <utility>

#include "base/memory/ptr_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/win/access_control_list.h"

namespace nexus {

namespace {

// Access the launch needs on the finished token: CreateProcessAsUserW reads
// and assigns it, and the integrity level and default DACL are set on it.
constexpr ACCESS_MASK kConfinedTokenAccess =
    TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT;

base::unexpected<ConfinedTokenError> Fail(const char* step, DWORD win32_error) {
  return base::unexpected(ConfinedTokenError{step, win32_error});
}

ConfinedTokenShape::Result BuildStrict(ConfinementLevel level,
                                       const base::win::Sid* workspace_sid,
                                       const base::win::Sid* temp_sid,
                                       bool with_user) {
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
  if (with_user) {
    shape.restricting_sids.push_back(self->User());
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
  return BuildStrict(level, workspace_sid, temp_sid, /*with_user=*/false);
}

// static
ConfinedTokenShape::Result ConfinedTokenShape::StrictWithUser(
    ConfinementLevel level,
    const base::win::Sid* workspace_sid,
    const base::win::Sid* temp_sid) {
  return BuildStrict(level, workspace_sid, temp_sid, /*with_user=*/true);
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
