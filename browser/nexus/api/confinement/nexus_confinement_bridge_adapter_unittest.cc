// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/confinement/nexus_confinement_bridge_adapter.h"

#include <string>
#include <string_view>
#include <utility>

#include "base/functional/callback.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "base/values.h"
#include "build/build_config.h"
#include "content/public/test/browser_task_environment.h"
#include "custom_browser/browser/nexus/nexus_bridge_response_delegate.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "testing/gtest/include/gtest/gtest.h"

#if BUILDFLAG(IS_WIN)
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "custom_browser/utility/nexus/shell/nexus_shell_service_impl.h"
#include "custom_browser/utility/nexus/shell/sandbox/confined_workspace.h"
#include "custom_browser/utility/nexus/shell/sandbox/test_state_dir_environment.h"
#endif

namespace nexus {
namespace {

class RecordingDelegate : public NexusBridgeResponseDelegate {
 public:
  int success_count = 0;
  int error_count = 0;
  base::Value last_success;
  std::string last_error_code;

  void SendSuccessResponse(const std::string& /*id*/,
                           const base::DictValue& /*route*/,
                           base::Value result) override {
    ++success_count;
    last_success = std::move(result);
  }
  void SendBinaryResponse(const std::string& /*id*/,
                          const base::DictValue& /*route*/,
                          base::Value /*result*/,
                          mojo_base::BigBuffer /*data*/,
                          std::string_view /*result_binary_field*/) override {}
  void SendErrorResponse(const std::string& /*id*/,
                         const base::DictValue& /*route*/,
                         const std::string& code,
                         const std::string& /*message*/) override {
    ++error_count;
    last_error_code = code;
  }
  void SendEvent(const base::DictValue& /*route*/,
                 base::Value /*payload*/) override {}
};

base::DictValue Route(std::string_view action) {
  base::DictValue route;
  route.Set("namespace", "nexus");
  route.Set("capability", "confinement");
  route.Set("action", std::string(action));
  return route;
}

base::DictValue Payload(const std::string& root,
                        const char* shape = nullptr,
                        const char* option = nullptr) {
  base::DictValue payload;
  payload.Set("root", root);
  if (shape) {
    payload.Set("shape", shape);
  }
  if (option) {
    base::ListValue options;
    options.Append(option);
    payload.Set("options", std::move(options));
  }
  return payload;
}

class NexusConfinementBridgeAdapterTest : public testing::Test {
 protected:
  // Answers the call and returns the error code, empty on success.
  std::string Call(NexusConfinementBridgeAdapter& adapter,
                   std::string_view action,
                   base::DictValue payload) {
    const int errors = delegate_.error_count;
    const int answers = delegate_.success_count + errors;
    EXPECT_TRUE(adapter.Dispatch(action, "req", Route(action), payload, {}));
    const base::TimeTicks deadline = base::TimeTicks::Now() + base::Seconds(60);
    while (delegate_.success_count + delegate_.error_count == answers &&
           base::TimeTicks::Now() < deadline) {
      base::RunLoop wait;
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE, wait.QuitClosure(), base::Milliseconds(20));
      wait.Run();
    }
    EXPECT_EQ(delegate_.success_count + delegate_.error_count, answers + 1)
        << action << " never answered";
    return delegate_.error_count > errors ? delegate_.last_error_code
                                          : std::string();
  }

  content::BrowserTaskEnvironment task_environment_;
  RecordingDelegate delegate_;
};

// Unknown ids are refused before the host is asked, never run as another
// shape or with the option dropped.
TEST_F(NexusConfinementBridgeAdapterTest, RefusesUnknownShapesAndOptions) {
  NexusConfinementBridgeAdapter adapter(&delegate_, nullptr);
  const std::string root = "C:\\work\\project";
  EXPECT_EQ(Call(adapter, "prepare", Payload(root, "lua")), "INVALID_ARGS");
  EXPECT_EQ(Call(adapter, "prepare", Payload(root, "fence", "other")),
            "INVALID_ARGS");
  EXPECT_EQ(Call(adapter, "prepare", Payload(root, "relaxed", "deny-local-low")),
            "INVALID_ARGS");
  EXPECT_EQ(Call(adapter, "prepare", Payload(root, nullptr, "deny-local-low")),
            "SHELL_UNAVAILABLE");
  EXPECT_EQ(Call(adapter, "readiness", Payload(root, "Fence")), "INVALID_ARGS");
  EXPECT_EQ(Call(adapter, "readiness", Payload(root, "strict")),
            "SHELL_UNAVAILABLE");
}

#if BUILDFLAG(IS_WIN)
TEST_F(NexusConfinementBridgeAdapterTest, ReadinessAndPrepareCarryTheShape) {
  // The prepare below records its root in the run's temporary state
  // directory, never the user's own.
  ASSERT_EQ(ConfinedWorkspaceSettings::ForCurrentUser().state_dir,
            TestStateDir());
  mojo::PendingRemote<mojom::NexusShellService> service_remote;
  NexusShellServiceImpl service(
      service_remote.InitWithNewPipeAndPassReceiver());
  NexusConfinementBridgeAdapter adapter(&delegate_, nullptr);
  adapter.SetShellServiceForTesting(std::move(service_remote));
  // Under the user's temp directory: the built-in Administrator's
  // `CreateUniqueTempDir` is in the system temp tree, which prepare refuses.
  base::FilePath temp;
  ASSERT_TRUE(base::GetTempDir(&temp));
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDirUnderPath(temp));
  const std::string root = dir.GetPath().AsUTF8Unsafe();

  ASSERT_EQ(Call(adapter, "backend", base::DictValue()), "");
  const base::DictValue& backend = delegate_.last_success.GetDict();
  ASSERT_TRUE(backend.FindList("shapes"));
  EXPECT_EQ(backend.FindList("shapes")->size(), 3u);
  EXPECT_EQ(*backend.FindString("defaultShape"), "fence");
  ASSERT_TRUE(backend.FindDict("gapsByShape"));
  EXPECT_TRUE(backend.FindDict("gapsByShape")->FindList("relaxed"));

  ASSERT_EQ(Call(adapter, "readiness", Payload(root, "relaxed")), "");
  {
    const base::DictValue& answer = delegate_.last_success.GetDict();
    EXPECT_EQ(answer.FindBool("prepared"), false);
    EXPECT_EQ(*answer.FindString("reason"), "not-prepared");
    EXPECT_TRUE(answer.FindList("preparedShapes")->empty());
    EXPECT_TRUE(answer.FindList("options")->empty());
  }

  ASSERT_EQ(Call(adapter, "prepare", Payload(root, "relaxed")), "");
  {
    const base::DictValue& answer = delegate_.last_success.GetDict();
    EXPECT_EQ(answer.FindBool("ready"), true);
    EXPECT_EQ(*answer.FindString("shape"), "relaxed");
  }

  ASSERT_EQ(Call(adapter, "readiness", Payload(root)), "");
  {
    const base::DictValue& answer = delegate_.last_success.GetDict();
    EXPECT_EQ(answer.FindBool("prepared"), false);
    EXPECT_EQ(*answer.FindString("reason"), "workspace-shape-mismatch");
    base::ListValue served;
    served.Append("relaxed");
    served.Append("strict");
    EXPECT_EQ(*answer.FindList("preparedShapes"), served);
  }

  ASSERT_EQ(Call(adapter, "revoke", Payload(root)), "");
  EXPECT_EQ(delegate_.last_success.GetDict().FindBool("ready"), true);
  EXPECT_FALSE(delegate_.last_success.GetDict().FindString("shape"));
}
#endif  // BUILDFLAG(IS_WIN)

}  // namespace
}  // namespace nexus
