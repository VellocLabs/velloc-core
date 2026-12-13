// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

#include <array>
#include <cstdint>
#include <string_view>

#include "base/containers/span.h"
#include "base/numerics/byte_conversions.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "crypto/hash.h"

namespace nexus {

namespace {

// S-1-4-<kind>-<w0>-<w1>-<w2>-<w3>: the non-unique authority, one
// subauthority naming the kind, four carrying 128 bits of the path digest.
constexpr BYTE kCapabilityAuthority = 4;
constexpr uint32_t kWorkspaceKind = 0x564C5753;
constexpr uint32_t kTempKind = 0x564C544D;
constexpr BYTE kCapabilitySubAuthorityCount = 5;

constexpr std::string_view kWorkspaceDomain = "velloc.shell.workspace";
constexpr std::string_view kTempDomain = "velloc.shell.temp";

std::optional<base::win::Sid> DeriveSid(uint32_t kind,
                                        std::string_view domain,
                                        const base::FilePath& path) {
  const std::wstring folded = FoldGrantPath(path);
  if (folded.empty()) {
    return std::nullopt;
  }
  // The NUL keeps the domain and the path from running into each other.
  std::string input(domain);
  input.push_back('\0');
  input.append(base::WideToUTF8(folded));
  const std::array<uint8_t, crypto::hash::kSha256Size> digest =
      crypto::hash::Sha256(input);
  const base::span<const uint8_t> bytes(digest);

  std::wstring sddl = L"S-1-";
  sddl.append(base::NumberToWString(static_cast<int>(kCapabilityAuthority)));
  sddl.append(L"-");
  sddl.append(base::NumberToWString(kind));
  for (size_t word = 0; word < 4; ++word) {
    const uint32_t value =
        base::U32FromLittleEndian(bytes.subspan(word * 4).first<4u>());
    sddl.append(L"-");
    sddl.append(base::NumberToWString(value));
  }
  return base::win::Sid::FromSddlString(sddl);
}

}  // namespace

std::optional<base::win::Sid> WorkspaceCapabilitySid(
    const base::FilePath& canonical_workspace) {
  return DeriveSid(kWorkspaceKind, kWorkspaceDomain, canonical_workspace);
}

std::optional<base::win::Sid> TempCapabilitySid(
    const base::FilePath& temp_dir) {
  return DeriveSid(kTempKind, kTempDomain, temp_dir);
}

bool IsWriteCapabilitySid(PSID sid) {
  if (!sid || !::IsValidSid(sid)) {
    return false;
  }
  constexpr std::array<BYTE, 6> kExpected = {0, 0, 0,
                                             0, 0, kCapabilityAuthority};
  if (!std::ranges::equal(::GetSidIdentifierAuthority(sid)->Value,
                          kExpected)) {
    return false;
  }
  if (*::GetSidSubAuthorityCount(sid) != kCapabilitySubAuthorityCount) {
    return false;
  }
  const DWORD kind = *::GetSidSubAuthority(sid, 0);
  return kind == kWorkspaceKind || kind == kTempKind;
}

}  // namespace nexus
