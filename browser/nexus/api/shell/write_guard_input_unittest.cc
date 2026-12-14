// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/shell/write_guard_input.h"

#include <string>
#include <utility>

#include "base/files/file_path.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

base::DictValue Input(base::ListValue allow,
                      const std::string& session_id = "session-1") {
  base::DictValue input;
  input.Set("session_id", session_id);
  input.Set("allow", std::move(allow));
  return input;
}

base::ListValue Rules(std::initializer_list<const char*> rules) {
  base::ListValue list;
  for (const char* rule : rules) {
    list.Append(rule);
  }
  return list;
}

TEST(WriteGuardInputTest, ReadsFoldersAndWildcards) {
  WriteGuardInput read = ReadWriteGuardInput(
      Input(Rules({"C:\\work\\project", "C:\\Users\\*\\.gradle",
                   "C:\\tools\\sdk-*\\cache"})));
  ASSERT_TRUE(read.ok) << read.error;
  ASSERT_TRUE(read.policy);
  EXPECT_EQ(read.policy->session_id, "session-1");
  ASSERT_EQ(read.policy->allow.size(), 3u);
  EXPECT_EQ(read.policy->allow[0],
            base::FilePath::FromUTF8Unsafe("C:\\work\\project"));
}

TEST(WriteGuardInputTest, RefusesMalformedRules) {
  for (const char* rule :
       {"", "relative\\dir", "C:\\work\\..\\other", "*:\\any", "C*\\x",
        "\\\\server\\*\\x"}) {
    WriteGuardInput read = ReadWriteGuardInput(Input(Rules({rule})));
    EXPECT_FALSE(read.ok) << rule;
    EXPECT_FALSE(read.error.empty()) << rule;
  }
  std::string with_nul("C:\\a");
  with_nul.push_back('\0');
  base::ListValue nul;
  nul.Append(with_nul);
  EXPECT_FALSE(ReadWriteGuardInput(Input(std::move(nul))).ok);
  base::ListValue not_string;
  not_string.Append(1);
  EXPECT_FALSE(ReadWriteGuardInput(Input(std::move(not_string))).ok);
}

TEST(WriteGuardInputTest, RefusesAnEmptyOrOversizedList) {
  EXPECT_FALSE(ReadWriteGuardInput(Input(base::ListValue())).ok);
  base::ListValue many;
  for (int i = 0; i < 257; ++i) {
    many.Append("C:\\d\\" + std::to_string(i));
  }
  EXPECT_FALSE(ReadWriteGuardInput(Input(std::move(many))).ok);
  base::ListValue large;
  for (int i = 0; i < 40; ++i) {
    large.Append("C:\\" + std::string(1000, 'a') + std::to_string(i));
  }
  EXPECT_FALSE(ReadWriteGuardInput(Input(std::move(large))).ok);
}

TEST(WriteGuardInputTest, RefusesABadSessionOrAnUnknownField) {
  EXPECT_FALSE(ReadWriteGuardInput(Input(Rules({"C:\\a"}), "")).ok);
  EXPECT_FALSE(
      ReadWriteGuardInput(Input(Rules({"C:\\a"}), std::string(257, 's'))).ok);
  base::DictValue extra = Input(Rules({"C:\\a"}));
  extra.Set("roots", "C:\\");
  EXPECT_FALSE(ReadWriteGuardInput(extra).ok);
  base::DictValue missing;
  missing.Set("session_id", "s");
  EXPECT_FALSE(ReadWriteGuardInput(missing).ok);
}

TEST(WriteGuardInputTest, FactsBecomeTheResultShape) {
  mojom::ShellWriteGuardFacts facts;
  facts.applied = true;
  facts.reason = "child-inject-failed";
  facts.refused = {base::FilePath(FILE_PATH_LITERAL("C:\\out\\a.txt"))};
  facts.refused_count = 4;
  const base::DictValue value = WriteGuardFactsToValue(facts);
  EXPECT_EQ(value.FindBool("applied"), true);
  EXPECT_EQ(*value.FindString("reason"), "child-inject-failed");
  ASSERT_EQ(value.FindList("refused")->size(), 1u);
  EXPECT_EQ((*value.FindList("refused"))[0].GetString(), "C:\\out\\a.txt");
  EXPECT_EQ(value.FindInt("refusedCount"), 4);
}

}  // namespace
}  // namespace nexus
