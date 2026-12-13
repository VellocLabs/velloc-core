// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/confinement/nexus_confinement_bridge_adapter.h"

#include <utility>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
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
        List gaps;
        for (const std::string& gap : backend->gaps) {
          gaps.Append(gap);
        }
        dict.Set("gaps", std::move(gaps));
        List signatures;
        for (const std::string& text : backend->denial_signatures) {
          signatures.Append(text);
        }
        dict.Set("denialSignatures", std::move(signatures));
        List notes;
        for (const std::string& note : backend->model_notes) {
          notes.Append(note);
        }
        dict.Set("modelNotes", std::move(notes));
        List temp_variables;
        for (const std::string& name : backend->temp_variables) {
          temp_variables.Append(name);
        }
        dict.Set("tempVariables", std::move(temp_variables));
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
  StartWorkspaceOp(/*prepare=*/true, input.root, request_id, std::move(done));
}

void NexusConfinementBridgeAdapter::HandleRevokeOnUI(
    ::nexus::generated::ConfinementRevokeInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  const std::string request_id = done.id();
  StartWorkspaceOp(/*prepare=*/false, input.root, request_id, std::move(done));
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
  mojom::NexusShellService* service = ShellService();
  if (!service) {
    std::move(done).Error(kShellUnavailableCode, kShellUnavailableMessage);
    return;
  }
  service->IsWorkspacePrepared(
      root, base::BindOnce(
                [](::nexus::BridgeResponseCallback done, bool prepared) {
                  Dict dict;
                  dict.Set("prepared", prepared);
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
         std::string request_id, ::nexus::BridgeResponseCallback done,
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
        std::move(done).Success(PrepareResultToDict(*result));
      },
      weak_factory_.GetWeakPtr(), request_id, std::move(done));

  if (prepare) {
    service->PrepareWorkspace(root, std::move(observer), std::move(on_done));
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
