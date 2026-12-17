// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/write_guard/write_guard_text_win.h"

#include <string>

#include "testing/gtest/include/gtest/gtest.h"

namespace write_guard {
namespace {

constexpr wchar_t kCutMark[] = L"\tcut";

TEST(WriteGuardTextTest, ALineThatFitsEndsInANewline) {
  Text text;
  text.Add(L"DENY path=C:\\a").EndLine(kCutMark, /*cut=*/false);
  EXPECT_EQ(std::wstring(text.get()), L"DENY path=C:\\a\n");
  EXPECT_FALSE(text.cut());
}

TEST(WriteGuardTextTest, ALineThatDoesNotFitEndsInTheMarkAndANewline) {
  const std::wstring longer(Text::kCapacity * 2, L'x');
  Text text;
  text.Add(L"DENY path=").Add(longer.c_str());
  EXPECT_TRUE(text.cut());
  text.EndLine(kCutMark, /*cut=*/false);
  const std::wstring line(text.get());
  EXPECT_EQ(line.size(), Text::kCapacity - 1);
  EXPECT_EQ(line.size(), text.length());
  EXPECT_TRUE(line.ends_with(L"x\tcut\n"));
}

// The text fits to the last character, which leaves no room for the "\n".
TEST(WriteGuardTextTest, ALineThatFillsTheBufferIsCutToEndInANewline) {
  const std::wstring full(Text::kCapacity - 1, L'x');
  Text text;
  text.Add(full.c_str());
  EXPECT_FALSE(text.cut());
  text.EndLine(kCutMark, /*cut=*/false);
  const std::wstring line(text.get());
  EXPECT_EQ(line.size(), Text::kCapacity - 1);
  EXPECT_TRUE(line.ends_with(L"x\tcut\n"));
  EXPECT_TRUE(text.cut());
}

// A line built from a text that was itself cut keeps the mark.
TEST(WriteGuardTextTest, ALineSaidToBeCutCarriesTheMark) {
  Text text;
  text.Add(L"short").EndLine(kCutMark, /*cut=*/true);
  EXPECT_EQ(std::wstring(text.get()), L"short\tcut\n");
}

}  // namespace
}  // namespace write_guard
