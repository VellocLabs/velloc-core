// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"

#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#endif

namespace nexus {

base::FilePath::StringType FoldGrantPath(const base::FilePath& path) {
  const base::FilePath::StringType text =
      path.NormalizePathSeparators().StripTrailingSeparators().value();
#if BUILDFLAG(IS_WIN)
  if (text.empty()) {
    return text;
  }
  const int length = static_cast<int>(text.size());
  std::wstring folded(text.size(), L'\0');
  // Upper-casing with this flag never changes the length.
  const int written =
      ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(),
                      length, folded.data(), length, nullptr, nullptr, 0);
  return written == length ? folded : std::wstring();
#else
  return text;
#endif
}

bool GrantPathEqualsOrContains(const base::FilePath& parent,
                               const base::FilePath& child) {
  const base::FilePath::StringType folded_parent = FoldGrantPath(parent);
  const base::FilePath::StringType folded_child = FoldGrantPath(child);
  if (folded_parent.empty() || folded_child.empty()) {
    return false;
  }
  if (folded_child == folded_parent) {
    return true;
  }
  if (!folded_child.starts_with(folded_parent)) {
    return false;
  }
  // A root keeps its separator when folded; every other parent needs one
  // between it and the rest of the child.
  return base::FilePath::IsSeparator(folded_parent.back()) ||
         base::FilePath::IsSeparator(folded_child.at(folded_parent.size()));
}

}  // namespace nexus
