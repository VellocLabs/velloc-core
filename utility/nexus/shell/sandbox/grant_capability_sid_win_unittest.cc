// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/win/sid.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {

namespace {

std::wstring Text(const std::optional<base::win::Sid>& sid) {
  return sid ? sid->ToSddlString().value_or(L"") : std::wstring();
}

base::FilePath Path(const wchar_t* text) {
  return base::FilePath(text);
}

TEST(GrantCapabilitySidTest, WorkspaceSidIsStable) {
  const std::wstring first =
      Text(WorkspaceCapabilitySid(Path(L"D:\\work\\project")));
  EXPECT_FALSE(first.empty());
  EXPECT_EQ(first, Text(WorkspaceCapabilitySid(Path(L"D:\\work\\project"))));
  EXPECT_TRUE(first.starts_with(L"S-1-4-"));
}

TEST(GrantCapabilitySidTest, LetterCaseAndSeparatorsDoNotMatter) {
  const std::wstring reference =
      Text(WorkspaceCapabilitySid(Path(L"D:\\Work\\Project")));
  EXPECT_EQ(reference, Text(WorkspaceCapabilitySid(Path(L"d:\\work\\PROJECT"))));
  EXPECT_EQ(reference, Text(WorkspaceCapabilitySid(Path(L"D:/Work/Project"))));
  EXPECT_EQ(reference,
            Text(WorkspaceCapabilitySid(Path(L"D:\\Work\\Project\\"))));
  // Case folding reaches past ASCII.
  EXPECT_EQ(Text(WorkspaceCapabilitySid(Path(L"D:\\\u00C4rger"))),
            Text(WorkspaceCapabilitySid(Path(L"D:\\\u00E4rger"))));
}

TEST(GrantCapabilitySidTest, DifferentWorkspacesDiffer) {
  EXPECT_NE(Text(WorkspaceCapabilitySid(Path(L"D:\\work\\one"))),
            Text(WorkspaceCapabilitySid(Path(L"D:\\work\\two"))));
  // A sibling whose name extends another is a different workspace.
  EXPECT_NE(Text(WorkspaceCapabilitySid(Path(L"D:\\work\\one"))),
            Text(WorkspaceCapabilitySid(Path(L"D:\\work\\one1"))));
}

TEST(GrantCapabilitySidTest, TempSidIsStableAndPerDirectory) {
  const std::wstring first = Text(TempCapabilitySid(Path(L"C:\\t\\velloc-a")));
  EXPECT_FALSE(first.empty());
  EXPECT_EQ(first, Text(TempCapabilitySid(Path(L"c:\\T\\VELLOC-A"))));
  EXPECT_NE(first, Text(TempCapabilitySid(Path(L"C:\\t\\velloc-b"))));
}

TEST(GrantCapabilitySidTest, WorkspaceAndTempNeverShareASid) {
  const base::FilePath same = Path(L"C:\\t\\velloc-a");
  EXPECT_NE(Text(WorkspaceCapabilitySid(same)), Text(TempCapabilitySid(same)));
}

TEST(GrantCapabilitySidTest, EmptyPathHasNoSid) {
  EXPECT_FALSE(WorkspaceCapabilitySid(base::FilePath()).has_value());
  EXPECT_FALSE(TempCapabilitySid(base::FilePath()).has_value());
}

TEST(GrantCapabilitySidTest, RecognizesItsOwnSids) {
  const std::optional<base::win::Sid> workspace =
      WorkspaceCapabilitySid(Path(L"D:\\work\\project"));
  const std::optional<base::win::Sid> temp =
      TempCapabilitySid(Path(L"C:\\t\\velloc-a"));
  ASSERT_TRUE(workspace.has_value());
  ASSERT_TRUE(temp.has_value());
  EXPECT_TRUE(IsWriteCapabilitySid(workspace->GetPSID()));
  EXPECT_TRUE(IsWriteCapabilitySid(temp->GetPSID()));

  const base::win::Sid everyone(base::win::WellKnownSid::kWorld);
  EXPECT_FALSE(IsWriteCapabilitySid(everyone.GetPSID()));
  // Same authority, another shape.
  const std::optional<base::win::Sid> other =
      base::win::Sid::FromSddlString(L"S-1-4-1001-1");
  ASSERT_TRUE(other.has_value());
  EXPECT_FALSE(IsWriteCapabilitySid(other->GetPSID()));
  EXPECT_FALSE(IsWriteCapabilitySid(nullptr));
}

TEST(GrantCapabilitySidTest, PathContainment) {
  EXPECT_TRUE(GrantPathEqualsOrContains(Path(L"D:\\a"), Path(L"d:\\A")));
  EXPECT_TRUE(GrantPathEqualsOrContains(Path(L"D:\\a"), Path(L"D:\\a\\b")));
  EXPECT_TRUE(GrantPathEqualsOrContains(Path(L"D:\\"), Path(L"D:\\a")));
  EXPECT_FALSE(GrantPathEqualsOrContains(Path(L"D:\\a"), Path(L"D:\\ab")));
  EXPECT_FALSE(GrantPathEqualsOrContains(Path(L"D:\\a\\b"), Path(L"D:\\a")));
  EXPECT_FALSE(GrantPathEqualsOrContains(Path(L"D:\\a"), Path(L"E:\\a")));
  EXPECT_FALSE(GrantPathEqualsOrContains(base::FilePath(), Path(L"D:\\a")));
}

}  // namespace

}  // namespace nexus
