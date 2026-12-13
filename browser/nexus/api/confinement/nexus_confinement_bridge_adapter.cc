// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/confinement/nexus_confinement_bridge_adapter.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "custom_browser/browser/nexus/api/shell/confinement_policy_input.h"
#include "custom_browser/browser/nexus/tools/process_tool/nexus_shell_service_launcher.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "mojo/public/cpp/bindings/pending_remote.h"

namespace nexus {

namespace {

using Dict = base::DictValue;
using List = base::ListValue;

constexpr char kShellUnavailableCode[] = "SHELL_UNAVAILABLE";
constexpr char kShellUnavailableMessage[] =
    "shell APIs require an attached browser profile";
constexpr char kDenyLocalLowOption[] = "deny-local-low";

const char* LevelName(mojom::ConfinementLevel level) {
  switch (level) {
    case mojom::ConfinementLevel::kReadOnly:
      return "read-only";
    case mojom::ConfinementLevel::kWorkspaceWrite:
      return "workspace-write";
    case mojom::ConfinementLevel::kNone:
      return "none";
  }
  return "none";
}

List StringList(const std::vector<std::string>& items) {
  List list;
  for (const std::string& item : items) {
    list.Append(item);
  }
  return list;
}

Dict StringListMap(const base::flat_map<std::string, std::vector<std::string>>&
                       items) {
  Dict dict;
  for (const auto& [key, values] : items) {
    dict.Set(key, StringList(values));
  }
  return dict;
}

// The shape a call names, or "fence" when it names none. False: the id is
// not one the host knows; the call is refused, never run with another shape.
bool ReadShape(const std::optional<std::string>& id,
               mojom::ConfinementShape* shape) {
  if (!id) {
    *shape = mojom::ConfinementShape::kFence;
    return true;
  }
  std::optional<mojom::ConfinementShape> read = ConfinementShapeFromId(*id);
  if (!read) {
    return false;
  }
  *shape = *read;
  return true;
}

Dict PrepareResultToDict(const mojom::WorkspacePrepareResult& result) {
  Dict dict;
  dict.Set("ready", result.ready);
  dict.Set("reason", result.reason);
  dict.Set("systemError", static_cast<double>(result.system_error));
  dict.Set("changed", result.changed);
  dict.Set("objectsDone", static_cast<double>(result.objects_done));
  dict.Set("objectsFailed", static_cast<double>(result.objects_failed));
  List failed;
  for (const base::FilePath& path : result.failed_objects) {
    failed.Append(path.AsUTF8Unsafe());
  }
  dict.Set("failedObjects", std::move(failed));
  return dict;
}

}  // namespace

class NexusConfinementBridgeAdapter::WorkspaceProgress
    : public mojom::WorkspacePrepareObserver {
 public:
  WorkspaceProgress(NexusConfinementBridgeAdapter* owner,
                    std::string request_id)
      : owner_(owner), request_id_(std::move(request_id)) {}
  ~WorkspaceProgress() override = default;

  mojo::PendingRemote<mojom::WorkspacePrepareObserver> Bind() {
    return receiver_.BindNewPipeAndPassRemote();
  }

  // mojom::WorkspacePrepareObserver:
  void OnProgress(uint64_t done, uint64_t failed) override {
    owner_->PushWorkspaceProgressEvent(request_id_, done, failed);
  }

 private:
  const raw_ptr<NexusConfinementBridgeAdapter> owner_;
  const std::string request_id_;
  mojo::Receiver<mojom::WorkspacePrepareObserver> receiver_{this};
};

NexusConfinementBridgeAdapter::NexusConfinementBridgeAdapter(
    NexusBridgeResponseDelegate* delegate,
    Profile* profile)
    : ::nexus::generated::ConfinementApiBase(delegate), profile_(profile) {}

NexusConfinementBridgeAdapter::~NexusConfinementBridgeAdapter() = default;

void NexusConfinementBridgeAdapter::SetShellServiceForTesting(
    mojo::PendingRemote<mojom::NexusShellService> service) {
  service_for_testing_.reset();
  service_for_testing_.Bind(std::move(service));
}

mojom::NexusShellService* NexusConfinementBridgeAdapter::ShellService() {
  if (service_for_testing_.is_bound()) {
    return service_for_testing_.get();
  }
  if (!profile_) {
    return nullptr;
  }
  return GetSharedShellLauncher(profile_).GetService().get();
}

void NexusConfinementBridgeAdapter::HandleBackendOnUI(
    ::nexus::generated::ConfinementBackendInput /*input*/,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  mojom::NexusShellService* service = ShellService();
  if (!service) {
    std::move(done).Error(kShellUnavailableCode, kShellUnavailableMessage);
    return;
  }
  service->GetConfinementBackend(base::BindOnce(
      [](::nexus::BridgeResponseCallback done,
         mojom::ConfinementBackendPtr backend) {
        if (!backend) {
          std::move(done).Error("CONFINEMENT_ERROR",
                                "the host reported no confinement backend");
          return;
        }
        Dict dict;
        dict.Set("id", backend->id);
        dict.Set("available", backend->available);
        dict.Set("unavailableReason", backend->unavailable_reason);
        List levels;
        for (mojom::ConfinementLevel level : backend->levels) {
          levels.Append(LevelName(level));
        }
        dict.Set("levels", std::move(levels));
        List unsupported;
        for (const std::string& shell : backend->unsupported_shells) {
          unsupported.Append(shell);
        }
        dict.Set("unsupportedShells", std::move(unsupported));
        dict.Set("enforcement", backend->enforcement);
        Dict confines;
        confines.Set("writes", backend->confines->writes);
        confines.Set("reads", backend->confines->reads);
        confines.Set("network", backend->confines->network);
        dict.Set("confines", std::move(confines));
        dict.Set("preparation", backend->preparation);
        dict.Set("gaps", StringList(backend->gaps));
        dict.Set("denialSignatures", StringList(backend->denial_signatures));
        dict.Set("modelNotes", StringList(backend->model_notes));
        dict.Set("tempVariables", StringList(backend->temp_variables));
        dict.Set("shapes", StringList(backend->shapes));
        dict.Set("defaultShape", backend->default_shape);
        dict.Set("options", StringList(backend->options));
        dict.Set("gapsByShape", StringListMap(backend->gaps_by_shape));
        dict.Set("modelNotesByShape",
                 StringListMap(backend->model_notes_by_shape));
        std::move(done).Success(std::move(dict));
      },
      std::move(done)));
}

void NexusConfinementBridgeAdapter::HandlePrepareOnUI(
    ::nexus::generated::ConfinementPrepareInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  // The id must be copied before `done` moves: `id()` refers into it.
  const std::string request_id = done.id();
  mojom::ConfinementShape shape;
  if (!ReadShape(input.shape, &shape)) {
    std::move(done).InvalidArgs("shape must be fence, relaxed or strict");
    return;
  }
  bool deny_local_low = false;
  for (const std::string& option : input.options.value_or(
           std::vector<std::string>())) {
    if (option != kDenyLocalLowOption) {
      std::move(done).InvalidArgs("options holds an unknown option id");
      return;
    }
    deny_local_low = true;
  }
  if (deny_local_low && shape != mojom::ConfinementShape::kFence) {
    std::move(done).InvalidArgs("deny-local-low applies to the fence shape only");
    return;
  }
  StartWorkspaceOp(/*prepare=*/true, input.root, shape, deny_local_low,
                   request_id, std::move(done));
}

void NexusConfinementBridgeAdapter::HandleRevokeOnUI(
    ::nexus::generated::ConfinementRevokeInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  const std::string request_id = done.id();
  StartWorkspaceOp(/*prepare=*/false, input.root,
                   mojom::ConfinementShape::kFence, /*deny_local_low=*/false,
                   request_id, std::move(done));
}

void NexusConfinementBridgeAdapter::HandleReadinessOnUI(
    ::nexus::generated::ConfinementReadinessInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  const base::FilePath root = base::FilePath::FromUTF8Unsafe(input.root);
  if (root.empty() || !root.IsAbsolute()) {
    std::move(done).InvalidArgs("root must be a non-empty absolute path");
    return;
  }
  mojom::ConfinementShape shape;
  if (!ReadShape(input.shape, &shape)) {
    std::move(done).InvalidArgs("shape must be fence, relaxed or strict");
    return;
  }
  mojom::NexusShellService* service = ShellService();
  if (!service) {
    std::move(done).Error(kShellUnavailableCode, kShellUnavailableMessage);
    return;
  }
  service->IsWorkspacePrepared(
      root, shape,
      base::BindOnce(
          [](::nexus::BridgeResponseCallback done,
             mojom::WorkspaceReadinessPtr readiness) {
            if (!readiness) {
              std::move(done).Error("CONFINEMENT_ERROR",
                                    "the host answered no readiness");
              return;
            }
            Dict dict;
            dict.Set("prepared", readiness->prepared);
            dict.Set("reason", readiness->reason);
            List shapes;
            for (mojom::ConfinementShape served : readiness->prepared_shapes) {
              shapes.Append(ConfinementShapeWireId(served));
            }
            dict.Set("preparedShapes", std::move(shapes));
            List options;
            if (readiness->deny_local_low) {
              options.Append(kDenyLocalLowOption);
            }
            dict.Set("options", std::move(options));
            std::move(done).Success(std::move(dict));
          },
          std::move(done)));
}

void NexusConfinementBridgeAdapter::HandleCancelPrepareOnUI(
    ::nexus::generated::ConfinementCancelPrepareInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  const base::FilePath root = base::FilePath::FromUTF8Unsafe(input.root);
  if (root.empty() || !root.IsAbsolute()) {
    std::move(done).InvalidArgs("root must be a non-empty absolute path");
    return;
  }
  mojom::NexusShellService* service = ShellService();
  if (!service) {
    std::move(done).Error(kShellUnavailableCode, kShellUnavailableMessage);
    return;
  }
  // Answered once the host has applied the cancel. A prepare it came too late
  // for has answered first: both answers travel on the one service pipe. A
  // service that went away has nothing left running, so it answers too.
  service->CancelWorkspacePrepare(
      root, mojo::WrapCallbackWithDefaultInvokeIfNotRun(base::BindOnce(
                [](::nexus::BridgeResponseCallback done) {
                  std::move(done).SuccessVoid();
                },
                std::move(done))));
}

void NexusConfinementBridgeAdapter::StartWorkspaceOp(
    bool prepare,
    const std::string& root_text,
    mojom::ConfinementShape shape,
    bool deny_local_low,
    const std::string& request_id,
    ::nexus::BridgeResponseCallback done) {
  const base::FilePath root = base::FilePath::FromUTF8Unsafe(root_text);
  if (root.empty() || !root.IsAbsolute()) {
    std::move(done).InvalidArgs("root must be a non-empty absolute path");
    return;
  }
  mojom::NexusShellService* service = ShellService();
  if (!service) {
    std::move(done).Error(kShellUnavailableCode, kShellUnavailableMessage);
    return;
  }

  auto progress = std::make_unique<WorkspaceProgress>(this, request_id);
  mojo::PendingRemote<mojom::WorkspacePrepareObserver> observer =
      progress->Bind();
  ops_[request_id] = std::move(progress);

  auto on_done = base::BindOnce(
      [](base::WeakPtr<NexusConfinementBridgeAdapter> self,
         std::string request_id, std::optional<mojom::ConfinementShape> shape,
         ::nexus::BridgeResponseCallback done,
         mojom::WorkspacePrepareResultPtr result) {
        if (!self) {
          std::move(done).Error(
              "BRIDGE_GONE",
              "the connection closed before the workspace operation finished");
          return;
        }
        self->ops_.erase(request_id);
        if (!result) {
          std::move(done).Error("CONFINEMENT_ERROR",
                                "the host answered no workspace result");
          return;
        }
        Dict dict = PrepareResultToDict(*result);
        if (shape) {
          dict.Set("shape", ConfinementShapeWireId(*shape));
        }
        std::move(done).Success(std::move(dict));
      },
      weak_factory_.GetWeakPtr(), request_id,
      prepare ? std::optional<mojom::ConfinementShape>(shape) : std::nullopt,
      std::move(done));

  if (prepare) {
    service->PrepareWorkspace(root, shape, deny_local_low, std::move(observer),
                              std::move(on_done));
  } else {
    service->RevokeWorkspace(root, std::move(observer), std::move(on_done));
  }
}

void NexusConfinementBridgeAdapter::PushWorkspaceProgressEvent(
    const std::string& request_id,
    uint64_t done,
    uint64_t failed) {
  Dict route;
  route.Set("namespace", "nexus");
  route.Set("capability", "confinement");
  route.Set("action", "onWorkspaceProgress");
  Dict payload;
  payload.Set("request_id", request_id);
  payload.Set("done", static_cast<double>(done));
  payload.Set("failed", static_cast<double>(failed));
  SendEvent(route, base::Value(std::move(payload)));
}

}  // namespace nexus
