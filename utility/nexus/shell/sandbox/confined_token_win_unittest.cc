// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/confined_token_win.h"

#include <windows.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "base/win/access_control_list.h"
#include "base/win/access_token.h"
#include "base/win/sid.h"
#include "custom_browser/utility/nexus/shell/sandbox/sandbox_test_util_win.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

using sandbox_test::MakeToken;
using sandbox_test::Shape;

std::optional<base::win::AccessToken> Inspect(const ConfinedToken& token) {
  return base::win::AccessToken::FromToken(token.handle());
}

std::vector<std::wstring> RestrictingSids(
    const base::win::AccessToken& token) {
  std::vector<std::wstring> sids;
  for (const base::win::AccessToken::Group& group : token.RestrictedSids()) {
    sids.push_back(group.GetSid().ToSddlString().value_or(L"?"));
  }
  return sids;
}

std::wstring Sddl(const base::win::Sid& sid) {
  return sid.ToSddlString().value_or(L"?");
}

// The access mask of the allow entry for `sid` in the token's default DACL,
// or 0 when there is none.
DWORD DefaultDaclAllowMask(const base::win::AccessToken& token,
                           const base::win::Sid& sid) {
  std::optional<base::win::AccessControlList> dacl = token.DefaultDacl();
  if (!dacl || !dacl->get()) {
    return 0;
  }
  DWORD mask = 0;
  for (DWORD i = 0; i < dacl->get()->AceCount; ++i) {
    void* ace = nullptr;
    if (!::GetAce(dacl->get(), i, &ace)) {
      continue;
    }
    auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
    if (allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
        ::EqualSid(&allowed->SidStart, sid.GetPSID())) {
      mask |= allowed->Mask;
    }
  }
  return mask;
}

std::wstring LogonSidOfThisProcess() {
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess();
  if (!self || !self->LogonId()) {
    return std::wstring();
  }
  return Sddl(*self->LogonId());
}

const wchar_t kEveryone[] = L"S-1-1-0";

TEST(ConfinedTokenTest, ReadOnlyRestrictsToLogonSidAndEveryoneAtLowIntegrity) {
  // Capability SIDs handed to a read-only build are left out.
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  const base::win::Sid temp = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kReadOnly, &workspace, &temp);
  ASSERT_TRUE(token);

  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_TRUE(view->IsRestricted());
  EXPECT_EQ(RestrictingSids(*view),
            (std::vector<std::wstring>{LogonSidOfThisProcess(), kEveryone}));
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
  EXPECT_FALSE(view->IsImpersonation());

  EXPECT_EQ(DefaultDaclAllowMask(
                *view, base::win::Sid(base::win::WellKnownSid::kWorld)),
            static_cast<DWORD>(GENERIC_ALL));
  EXPECT_EQ(DefaultDaclAllowMask(*view, workspace), 0u);
  EXPECT_EQ(DefaultDaclAllowMask(*view, temp), 0u);
}

TEST(ConfinedTokenTest, KeepsNoPrivilegeButChangeNotify) {
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kReadOnly);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  std::vector<std::wstring> names;
  for (const base::win::AccessToken::Privilege& privilege :
       view->Privileges()) {
    names.push_back(privilege.GetName());
  }
  EXPECT_EQ(names, std::vector<std::wstring>{SE_CHANGE_NOTIFY_NAME});
}

TEST(ConfinedTokenTest, WorkspaceWriteAddsBothCapabilitySids) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  const base::win::Sid temp = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, &temp);
  ASSERT_TRUE(token);

  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_EQ(RestrictingSids(*view),
            (std::vector<std::wstring>{LogonSidOfThisProcess(), kEveryone,
                                       Sddl(workspace), Sddl(temp)}));
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));

  // The default DACL entry names the temp SID, the narrowest one.
  EXPECT_EQ(DefaultDaclAllowMask(*view, temp),
            static_cast<DWORD>(GENERIC_ALL));
  EXPECT_EQ(DefaultDaclAllowMask(*view, workspace), 0u);
  EXPECT_EQ(DefaultDaclAllowMask(
                *view, base::win::Sid(base::win::WellKnownSid::kWorld)),
            0u);
}

TEST(ConfinedTokenTest, WorkspaceWriteWithoutTempSidUsesTheWorkspaceSid) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_EQ(RestrictingSids(*view),
            (std::vector<std::wstring>{LogonSidOfThisProcess(), kEveryone,
                                       Sddl(workspace)}));
  EXPECT_EQ(DefaultDaclAllowMask(*view, workspace),
            static_cast<DWORD>(GENERIC_ALL));
}

TEST(ConfinedTokenTest, StrictWithUserAddsTheUserSidLast) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, nullptr,
                Shape::kStrictWithUser);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_EQ(RestrictingSids(*view),
            (std::vector<std::wstring>{LogonSidOfThisProcess(), kEveryone,
                                       Sddl(workspace), Sddl(view->User())}));
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
  EXPECT_EQ(DefaultDaclAllowMask(*view, workspace),
            static_cast<DWORD>(GENERIC_ALL));
}

TEST(ConfinedTokenTest, LowIntegrityOnlyHasNoRestrictingSids) {
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, nullptr, nullptr,
                Shape::kLowIntegrityOnly);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_FALSE(view->IsRestricted());
  EXPECT_TRUE(RestrictingSids(*view).empty());
  EXPECT_EQ(view->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
  EXPECT_EQ(view->Privileges().size(), 1u);
}

TEST(ConfinedTokenTest, AShapeIsAppliedAsGiven) {
  // Write-restricted to Everyone alone, at the process's own integrity.
  ConfinedTokenShape shape;
  shape.restricting_sids.emplace_back(base::win::WellKnownSid::kWorld);
  shape.low_integrity = false;
  ConfinedToken::Result result = ConfinedToken::Create(shape);
  ASSERT_TRUE(result.has_value()) << result.error().ToString();
  std::optional<base::win::AccessToken> view = Inspect(*result.value());
  ASSERT_TRUE(view);
  EXPECT_EQ(RestrictingSids(*view), std::vector<std::wstring>{kEveryone});
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess();
  ASSERT_TRUE(self);
  EXPECT_EQ(view->IntegrityLevel(), self->IntegrityLevel());
  EXPECT_EQ(DefaultDaclAllowMask(
                *view, base::win::Sid(base::win::WellKnownSid::kWorld)),
            DefaultDaclAllowMask(
                *self, base::win::Sid(base::win::WellKnownSid::kWorld)));
}

TEST(ConfinedTokenTest, AShapeThatConfinesNothingOrContradictsItselfIsRefused) {
  ConfinedTokenShape nothing;
  nothing.write_restricted = false;
  nothing.low_integrity = false;

  ConfinedTokenShape restricted_without_sids;

  ConfinedTokenShape sids_without_restriction;
  sids_without_restriction.write_restricted = false;
  sids_without_restriction.restricting_sids.emplace_back(
      base::win::WellKnownSid::kWorld);

  for (const ConfinedTokenShape* shape :
       {&nothing, &restricted_without_sids, &sids_without_restriction}) {
    ConfinedToken::Result result = ConfinedToken::Create(*shape);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().step, "token shape check");
    EXPECT_EQ(result.error().win32_error,
              static_cast<DWORD>(ERROR_INVALID_PARAMETER));
  }
}

TEST(ConfinedTokenTest, WorkspaceWriteWithoutACapabilitySidIsAnError) {
  for (bool with_user : {false, true}) {
    ConfinedTokenShape::Result shape =
        with_user ? ConfinedTokenShape::StrictWithUser(
                        ConfinementLevel::kWorkspaceWrite, nullptr, nullptr)
                  : ConfinedTokenShape::Strict(
                        ConfinementLevel::kWorkspaceWrite, nullptr, nullptr);
    ASSERT_FALSE(shape.has_value());
    EXPECT_EQ(shape.error().win32_error,
              static_cast<DWORD>(ERROR_INVALID_PARAMETER));
    EXPECT_FALSE(shape.error().step.empty());
  }
}

TEST(ConfinedTokenTest, ASourceThatCannotBeDuplicatedIsAnError) {
  // Query access only: the restricted token cannot be derived from it.
  std::optional<base::win::AccessToken> query_only =
      base::win::AccessToken::FromCurrentProcess();
  ASSERT_TRUE(query_only);
  ConfinedTokenShape::Result shape = ConfinedTokenShape::Strict(
      ConfinementLevel::kReadOnly, nullptr, nullptr);
  ASSERT_TRUE(shape.has_value());
  ConfinedToken::Result result =
      ConfinedToken::CreateFrom(*query_only, shape.value());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().step, "CreateRestrictedToken");
  EXPECT_EQ(result.error().win32_error,
            static_cast<DWORD>(ERROR_ACCESS_DENIED));
  EXPECT_NE(result.error().ToString().find("CreateRestrictedToken"),
            std::string::npos);
}

// A named pipe's creator entry takes its SID from the token owner, and the
// second write check needs that SID among the restricting SIDs; the fence
// names the user, so the token must be owned by the user (F-44).
TEST(ConfinedTokenTest, AFencedTokenIsOwnedByTheUser) {
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, nullptr,
                Shape::kFence);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_EQ(Sddl(view->User()), Sddl(view->Owner()));
  const std::vector<std::wstring> sids = RestrictingSids(*view);
  EXPECT_NE(std::find(sids.begin(), sids.end(), Sddl(view->Owner())),
            sids.end());
}

// The token of an elevated process is owned by the Administrators group, and
// a token derived from it would own the pipes its children make as that
// group, which the fence does not list (F-44).
TEST(ConfinedTokenTest, AnElevatedProcessYieldsAUserOwnedToken) {
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess();
  ASSERT_TRUE(self);
  if (self->Owner() == self->User()) {
    GTEST_SKIP() << "the process token is already owned by its user";
  }
  const base::win::Sid workspace = base::win::Sid::GenerateRandomSid();
  scoped_refptr<ConfinedToken> token =
      MakeToken(ConfinementLevel::kWorkspaceWrite, &workspace, nullptr,
                Shape::kFence);
  ASSERT_TRUE(token);
  std::optional<base::win::AccessToken> view = Inspect(*token);
  ASSERT_TRUE(view);
  EXPECT_EQ(Sddl(view->User()), Sddl(view->Owner()));
}

TEST(ConfinedTokenTest, BuildingATokenLeavesThisProcessUnrestricted) {
  ASSERT_TRUE(MakeToken(ConfinementLevel::kReadOnly));
  std::optional<base::win::AccessToken> self =
      base::win::AccessToken::FromCurrentProcess();
  ASSERT_TRUE(self);
  EXPECT_FALSE(self->IsRestricted());
  EXPECT_GT(self->IntegrityLevel(),
            static_cast<DWORD>(SECURITY_MANDATORY_LOW_RID));
}

}  // namespace
}  // namespace nexus
