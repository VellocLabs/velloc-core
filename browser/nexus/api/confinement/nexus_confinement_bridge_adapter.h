// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_CONFINEMENT_NEXUS_CONFINEMENT_BRIDGE_ADAPTER_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_CONFINEMENT_NEXUS_CONFINEMENT_BRIDGE_ADAPTER_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "custom_browser/browser/nexus/api/confinement/confinement_api.gen.h"
#include "custom_browser/browser/nexus/bridge_response_callback.h"
#include "custom_browser/browser/nexus/mojom/nexus_shell.mojom.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "mojo/public/cpp/bindings/remote.h"

class Profile;

namespace blink {
class MessagePortDescriptor;
}

namespace nexus {

class NexusBridgeResponseDelegate;

// `confinement` capability (F-44): the host's backend description and the
// three workspace operations, over the per-Profile shared shell service. The
// policy itself is the runtime's; this only carries it out. All actions run
// on UI.
class NexusConfinementBridgeAdapter
    : public ::nexus::generated::ConfinementApiBase {
 public:
  NexusConfinementBridgeAdapter(NexusBridgeResponseDelegate* delegate,
                                Profile* profile);
  ~NexusConfinementBridgeAdapter() override;

  NexusConfinementBridgeAdapter(const NexusConfinementBridgeAdapter&) = delete;
  NexusConfinementBridgeAdapter& operator=(
      const NexusConfinementBridgeAdapter&) = delete;

  // Sends through `service` instead of the profile's launcher.
  void SetShellServiceForTesting(
      mojo::PendingRemote<mojom::NexusShellService> service);

 private:
  // One prepare / revoke call's progress sink; the receiver lives here so the
  // service can push as long as the call runs.
  class WorkspaceProgress;

  mojom::NexusShellService* ShellService();

  void HandleBackendOnUI(
      ::nexus::generated::ConfinementBackendInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandlePrepareOnUI(
      ::nexus::generated::ConfinementPrepareInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleReadinessOnUI(
      ::nexus::generated::ConfinementReadinessInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleRevokeOnUI(
      ::nexus::generated::ConfinementRevokeInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleCancelPrepareOnUI(
      ::nexus::generated::ConfinementCancelPrepareInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;

  // `shape` and `deny_local_low` matter to a prepare only.
  void StartWorkspaceOp(bool prepare,
                        const std::string& root,
                        mojom::ConfinementShape shape,
                        bool deny_local_low,
                        const std::string& request_id,
                        ::nexus::BridgeResponseCallback done);
  void PushWorkspaceProgressEvent(const std::string& request_id,
                                  uint64_t done,
                                  uint64_t failed);

  raw_ptr<Profile> profile_;
  mojo::Remote<mojom::NexusShellService> service_for_testing_;
  std::map<std::string, std::unique_ptr<WorkspaceProgress>> ops_;
  base::WeakPtrFactory<NexusConfinementBridgeAdapter> weak_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_CONFINEMENT_NEXUS_CONFINEMENT_BRIDGE_ADAPTER_H_
