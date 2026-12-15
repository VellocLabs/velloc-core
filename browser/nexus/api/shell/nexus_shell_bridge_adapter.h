// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_NEXUS_SHELL_BRIDGE_ADAPTER_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_NEXUS_SHELL_BRIDGE_ADAPTER_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "custom_browser/browser/nexus/api/shell/nexus_persistent_shells.h"
#include "custom_browser/browser/nexus/api/shell/shell_api.gen.h"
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

// One `shell.persistentList` row; a guarded child that ended carries
// `guard`, shaped as on `onStreamExit` (F-45).
base::DictValue PersistentShellRowToValue(
    const NexusPersistentShells::Record& record);

// Concrete adapter implementing the generated `ShellApiBase` virtuals — the
// guest's streaming child-process primitive over StreamSpawn (P-3). A child
// dies with the adapter unless spawned with `persist`, which hands it to
// NexusPersistentShells. All actions run on UI via the per-Profile
// `NexusShellServiceLauncher`.
class NexusShellBridgeAdapter : public ::nexus::generated::ShellApiBase {
 public:
  NexusShellBridgeAdapter(NexusBridgeResponseDelegate* delegate,
                          Profile* profile);
  ~NexusShellBridgeAdapter() override;

  NexusShellBridgeAdapter(const NexusShellBridgeAdapter&) = delete;
  NexusShellBridgeAdapter& operator=(const NexusShellBridgeAdapter&) = delete;

  // Most names one shell.env call may read.
  static constexpr size_t kMaxEnvNames = 64;

  // Largest pseudoconsole size accepted in either axis (F-31).
  static constexpr int kMaxPtyCells = 1000;

  // Spawns through `service` instead of the profile's launcher.
  void SetShellServiceForTesting(
      mojo::PendingRemote<mojom::NexusShellService> service);

 private:
  void HandleSpawnOnUI(
      ::nexus::generated::SpawnInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleWriteStdinOnUI(
      ::nexus::generated::WriteStdinInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleCloseStdinOnUI(
      ::nexus::generated::CloseStdinInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandleStreamKillOnUI(
      ::nexus::generated::StreamKillInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  // shell.resize: the console size of a child spawned with `pty` (F-31).
  void HandleResizeOnUI(
      ::nexus::generated::ShellResizeInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  // The persistent children (`spawn` with `persist`) — see
  // NexusPersistentShells.
  void HandlePersistentListOnUI(
      ::nexus::generated::ShellPersistentListInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  void HandlePersistentKillOnUI(
      ::nexus::generated::ShellPersistentKillInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;
  // shell.env: read browser-process environment variables.
  void HandleEnvOnUI(
      ::nexus::generated::ShellEnvInput input,
      std::vector<blink::MessagePortDescriptor> ports,
      ::nexus::BridgeResponseCallback done) override;

  // One streaming child: the controller remote (stdin / kill) and the
  // client receiver the service pushes output and the exit into. The
  // client pushes become `shell.onStreamOutput` / `shell.onStreamExit`
  // events on this adapter; the exit (or a dropped pipe) erases the entry.
  class StreamingChild;

  // Mojo reply to StreamSpawn: resolve `done` with { streamId }, or drop
  // the child and fire the error.
  void OnStreamSpawnDone(std::string stream_id,
                         ::nexus::BridgeResponseCallback done,
                         bool ok,
                         const std::optional<std::string>& error_code,
                         const std::optional<std::string>& error_message,
                         const std::optional<std::string>& install_hint);

  // Called by a StreamingChild: push one output event / the exit event.
  void PushStreamOutputEvent(const std::string& stream_id,
                             const char* stream,
                             const std::vector<uint8_t>& data);
  void PushStreamExitEvent(const std::string& stream_id,
                           const mojom::ShellExitInfo& exit);
  // The child exited or its pipe broke: forget it.
  void OnStreamingChildGone(const std::string& stream_id);

  // The service children are spawned through: the test override when set,
  // else the profile's shared launcher. Null without either.
  mojom::NexusShellService* ShellService();

  // The Profile owns the shared launcher (Profile user-data); it outlives this
  // adapter (which is owned by the port service, itself bound to a render frame
  // of the profile). Used only to fetch `GetSharedShellLauncher(profile_)`.
  raw_ptr<Profile> profile_;
  mojo::Remote<mojom::NexusShellService> service_for_testing_;

  // Streaming children by streamId. Destroying an entry drops the
  // controller remote and the client receiver; the service kills a child
  // whose controller went away, so a torn-down adapter leaves no orphan.
  std::map<std::string, std::unique_ptr<StreamingChild>> streams_;
  uint64_t next_stream_seq_ = 0;

  // Guards the StreamSpawn reply callbacks: the launcher is Profile-owned and
  // outlives this adapter, so a reply must drop cleanly if the adapter is
  // destroyed first.
  base::WeakPtrFactory<NexusShellBridgeAdapter> weak_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_SHELL_NEXUS_SHELL_BRIDGE_ADAPTER_H_
