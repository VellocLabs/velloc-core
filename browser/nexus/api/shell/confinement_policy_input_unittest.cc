#include "custom_browser/browser/nexus/api/shell/confinement_policy_input.h"

#include <string>
#include <utility>

#include "base/files/file_path.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

constexpr char kRoot[] = "C:\\work\\project";

base::DictValue Input(const std::string& level,
                      const std::string& root = kRoot,
                      const std::string& session_id = "session-1") {
  base::DictValue input;
  input.Set("level", level);
  input.Set("workspace_root", root);
  input.Set("session_id", session_id);
  return input;
}

TEST(ConfinementPolicyInputTest, ReadsAWorkspaceWritePolicy) {
  ConfinementPolicyInput read =
      ReadConfinementPolicyInput(Input("workspace-write"));
  ASSERT_TRUE(read.ok) << read.error;
  ASSERT_TRUE(read.policy);
  EXPECT_EQ(read.policy->level, mojom::ConfinementLevel::kWorkspaceWrite);
  EXPECT_EQ(read.policy->workspace_root,
            base::FilePath::FromUTF8Unsafe(kRoot));
  EXPECT_EQ(read.policy->session_id, "session-1");
  EXPECT_EQ(read.policy->shape, mojom::ConfinementShape::kFence);
}

TEST(ConfinementPolicyInputTest, ReadsEveryShapeId) {
  const std::pair<const char*, mojom::ConfinementShape> kShapes[] = {
      {"fence", mojom::ConfinementShape::kFence},
      {"relaxed", mojom::ConfinementShape::kRelaxed},
      {"strict", mojom::ConfinementShape::kStrict},
  };
  for (const auto& [id, shape] : kShapes) {
    base::DictValue input = Input("workspace-write");
    input.Set("shape", id);
    ConfinementPolicyInput read = ReadConfinementPolicyInput(input);
    ASSERT_TRUE(read.ok) << id << ": " << read.error;
    EXPECT_EQ(read.policy->shape, shape) << id;
    EXPECT_STREQ(ConfinementShapeWireId(shape), id);
  }
}

TEST(ConfinementPolicyInputTest, RefusesAnUnknownShapeInsteadOfDowngrading) {
  for (const char* id : {"", "Fence", "none", "lua"}) {
    base::DictValue input = Input("workspace-write");
    input.Set("shape", id);
    ConfinementPolicyInput read = ReadConfinementPolicyInput(input);
    EXPECT_FALSE(read.ok) << id;
    EXPECT_FALSE(read.policy) << id;
  }
  base::DictValue typed = Input("workspace-write");
  typed.Set("shape", 1);
  EXPECT_FALSE(ReadConfinementPolicyInput(typed).ok);
}

TEST(ConfinementPolicyInputTest, ReadsTheReadOnlyLevel) {
  ConfinementPolicyInput read = ReadConfinementPolicyInput(Input("read-only"));
  ASSERT_TRUE(read.ok) << read.error;
  ASSERT_TRUE(read.policy);
  EXPECT_EQ(read.policy->level, mojom::ConfinementLevel::kReadOnly);
}

TEST(ConfinementPolicyInputTest, LevelNoneIsNoPolicy) {
  ConfinementPolicyInput with_fields = ReadConfinementPolicyInput(Input("none"));
  EXPECT_TRUE(with_fields.ok);
  EXPECT_FALSE(with_fields.policy);

  base::DictValue bare;
  bare.Set("level", "none");
  ConfinementPolicyInput read = ReadConfinementPolicyInput(bare);
  EXPECT_TRUE(read.ok);
  EXPECT_FALSE(read.policy);
}

TEST(ConfinementPolicyInputTest, RefusesALevelOutsideTheVocabulary) {
  for (const char* level : {"", "strict", "Workspace-Write", "workspace_write"}) {
    ConfinementPolicyInput read = ReadConfinementPolicyInput(Input(level));
    EXPECT_FALSE(read.ok) << level;
    EXPECT_FALSE(read.policy) << level;
    EXPECT_FALSE(read.error.empty()) << level;
  }
  base::DictValue missing = Input("workspace-write");
  missing.Remove("level");
  EXPECT_FALSE(ReadConfinementPolicyInput(missing).ok);
  EXPECT_FALSE(ReadConfinementPolicyInput(base::DictValue()).ok);
}

TEST(ConfinementPolicyInputTest, RefusesARootThatIsNotAbsolute) {
  for (const char* root :
       {"", "project", "..\\project", "C:\\work\\..\\other", "C:project"}) {
    ConfinementPolicyInput read =
        ReadConfinementPolicyInput(Input("workspace-write", root));
    EXPECT_FALSE(read.ok) << root;
    EXPECT_FALSE(read.policy) << root;
  }
  base::DictValue missing = Input("workspace-write");
  missing.Remove("workspace_root");
  EXPECT_FALSE(ReadConfinementPolicyInput(missing).ok);
}

TEST(ConfinementPolicyInputTest, RefusesAnEmptyOrMissingSession) {
  EXPECT_FALSE(
      ReadConfinementPolicyInput(Input("workspace-write", kRoot, "")).ok);
  base::DictValue missing = Input("workspace-write");
  missing.Remove("session_id");
  EXPECT_FALSE(ReadConfinementPolicyInput(missing).ok);

  EXPECT_TRUE(ReadConfinementPolicyInput(
                  Input("workspace-write", kRoot, std::string(256, 's')))
                  .ok);
  EXPECT_FALSE(ReadConfinementPolicyInput(
                   Input("workspace-write", kRoot, std::string(257, 's')))
                   .ok);
}

TEST(ConfinementPolicyInputTest, RefusesOtherFieldsAndOtherTypes) {
  base::DictValue extra = Input("workspace-write");
  extra.Set("extra_roots", "D:\\data");
  EXPECT_FALSE(ReadConfinementPolicyInput(extra).ok);

  base::DictValue typed = Input("workspace-write");
  typed.Set("session_id", 7);
  EXPECT_FALSE(ReadConfinementPolicyInput(typed).ok);

  base::DictValue level = Input("workspace-write");
  level.Set("level", 2);
  EXPECT_FALSE(ReadConfinementPolicyInput(level).ok);
}

}  // namespace
}  // namespace nexus
