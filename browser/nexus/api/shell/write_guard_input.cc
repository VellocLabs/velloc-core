// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/shell/write_guard_input.h"

#include <string_view>
#include <utility>

#include "base/files/file_path.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"

namespace nexus {

namespace {

constexpr char kSessionKey[] = "session_id";
constexpr char kAllowKey[] = "allow";
constexpr size_t kMaxSessionIdBytes = 256;
constexpr size_t kMaxRules = 256;
constexpr size_t kMaxRuleBytes = 32 * 1024;

WriteGuardInput Refuse(std::string error) {
  WriteGuardInput out;
  out.error = std::move(error);
  return out;
}

// The length of the part of `rule` that may not hold "*": the drive ("C:\")
// or the share ("\\server\share\").
size_t RootPartLength(std::string_view rule) {
  if (rule.size() >= 3 && rule[1] == ':' && (rule[2] == '\\' || rule[2] == '/')) {
    return 3;
  }
  if (base::StartsWith(rule, "\\\\") || base::StartsWith(rule, "//")) {
    size_t separators = 0;
    for (size_t i = 2; i < rule.size(); ++i) {
      if ((rule[i] == '\\' || rule[i] == '/') && ++separators == 2) {
        return i + 1;
      }
    }
    return rule.size();
  }
  return 1;
}

bool ValidRule(std::string_view rule) {
  if (rule.empty() || rule.find('\0') != std::string_view::npos) {
    return false;
  }
  const base::FilePath path = base::FilePath::FromUTF8Unsafe(rule);
  if (!path.IsAbsolute() || path.ReferencesParent()) {
    return false;
  }
  const size_t root = RootPartLength(rule);
  return rule.substr(0, root).find('*') == std::string_view::npos;
}

}  // namespace

WriteGuardInput ReadWriteGuardInput(const base::DictValue& input) {
  for (const auto [key, value] : input) {
    if (key != kSessionKey && key != kAllowKey) {
      return Refuse(base::StrCat({"guard has no field '", key, "'"}));
    }
  }
  const std::string* session_id = input.FindString(kSessionKey);
  if (!session_id || session_id->empty() ||
      session_id->size() > kMaxSessionIdBytes) {
    return Refuse(
        "guard.session_id must be a non-empty string of at most 256 bytes");
  }
  const base::ListValue* allow = input.FindList(kAllowKey);
  if (!allow || allow->empty() || allow->size() > kMaxRules) {
    return Refuse("guard.allow must be a list of 1 to 256 paths");
  }
  WriteGuardInput out;
  out.policy = mojom::ShellWriteGuardPolicy::New();
  out.policy->session_id = *session_id;
  size_t bytes = 0;
  for (const base::Value& entry : *allow) {
    const std::string* rule = entry.GetIfString();
    if (!rule || !ValidRule(*rule)) {
      return Refuse(
          "guard.allow entries must be absolute paths without '..', with '*' "
          "only after the drive");
    }
    bytes += rule->size();
    if (bytes > kMaxRuleBytes) {
      return Refuse("guard.allow must hold at most 32 KiB in all");
    }
    out.policy->allow.push_back(base::FilePath::FromUTF8Unsafe(*rule));
  }
  out.ok = true;
  return out;
}

base::DictValue WriteGuardFactsToValue(
    const mojom::ShellWriteGuardFacts& facts) {
  base::ListValue refused;
  for (const base::FilePath& path : facts.refused) {
    refused.Append(path.AsUTF8Unsafe());
  }
  base::DictValue value;
  value.Set("applied", facts.applied);
  value.Set("reason", facts.reason);
  value.Set("refused", std::move(refused));
  value.Set("refusedCount", static_cast<int>(facts.refused_count));
  return value;
}

}  // namespace nexus
