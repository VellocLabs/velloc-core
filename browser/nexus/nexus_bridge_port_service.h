#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_BRIDGE_PORT_SERVICE_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_BRIDGE_PORT_SERVICE_H_

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/values.h"
#include "custom_browser/browser/nexus/nexus_bridge_response_delegate.h"
#include "mojo/public/cpp/base/big_buffer.h"
#include "third_party/blink/public/common/messaging/message_port_descriptor.h"
#include "third_party/blink/public/common/messaging/string_message_codec.h"

class Profile;

namespace nexus {

class NexusBridgeCapabilityHandler;
class NexusAppInfoBridgeAdapter;
class NexusAppearanceBridgeAdapter;
class NexusBrowserToolsBridgeAdapter;
class NexusConfinementBridgeAdapter;
class NexusFsBridgeAdapter;
class NexusLlmBridgeAdapter;
class NexusMessagePortEndpoint;
class NexusNetworkBridgeAdapter;
class NexusProvidersBridgeAdapter;
class NexusRemoteAccessBridgeAdapter;
class NexusSearchBridgeAdapter;
class NexusSecretsBridgeAdapter;
class NexusAlarmsBridgeAdapter;
class NexusSessionBridgeAdapter;
class NexusShellBridgeAdapter;
class NexusSqliteBridgeAdapter;
class NexusSystemPrefsBridgeAdapter;
class NexusUiBridgeAdapter;
class NexusWebWindowBridgeAdapter;
class NexusPageScriptBridgeAdapter;
class NexusBrowserBridgeAdapter;
class NexusExecBridgeAdapter;
class NexusFilesBridgeAdapter;
class ToolSessionRegistry;

// Which audience this port service exposes capabilities to: kGuest gets the
// full set; kPanel (the WebUI panel) a minimal settings-only set, with no
// filesystem, LLM streaming or browser tools. A request for an unregistered
// capability returns NOT_IMPLEMENTED.
enum class PortServiceMode {
  kGuest,
  kPanel,
};

// The runtime's working directory for `profile`: the product root, two levels
// above the profile directory. Empty when the profile path is not absolute.
base::FilePath NexusRuntimeCwdForProfile(Profile* profile);

// Creates a MessagePort pair, keeps one end, and dispatches the guest's bridge
// JSON to capability handlers. Owned by the `NexusBridgeBootstrapHost` of the
// active top-chrome frame; each bootstrap creates fresh services and ports.
//   request:  { hostBridge: true, direction: "request", id,
//               route: { namespace, capability, action }, payload }
//   response: { hostBridge: true, direction: "response", id, route, ok,
//               result/error }
class NexusBridgePortService : public NexusBridgeResponseDelegate {
 public:
  // Default constructor — `kGuest` mode (full capability set). Existing
  // callers (page + worker bridges) keep working without source changes.
  explicit NexusBridgePortService(Profile* profile);
  // A5: explicit-mode constructor. Use `kPanel` for the WebUI panel's port.
  NexusBridgePortService(Profile* profile, PortServiceMode mode);
  ~NexusBridgePortService() override;

  NexusBridgePortService(const NexusBridgePortService&) = delete;
  NexusBridgePortService& operator=(const NexusBridgePortService&) = delete;

  // Creates a new entangled port pair. Returns the "guest end" descriptor
  // that must be transferred to the guest webview/SharedWorker.
  // The "browser end" is retained and used for request/response handling.
  // If a previous port pair exists, it is invalidated first.
  blink::MessagePortDescriptor CreatePortPair();

  // Invalidates the current browser-side port (e.g., on webview reload).
  void ResetPort();

  // Returns true if the browser-side port is currently connected and
  // receiving messages.
  bool IsConnected() const;

  // The host tool sessions behind this port; null in `kPanel` mode.
  ToolSessionRegistry* tool_sessions() { return tool_sessions_.get(); }

  void SendSuccessResponse(const std::string& id,
                           const base::DictValue& route,
                           base::Value result) override;
  void SendBinaryResponse(const std::string& id,
                          const base::DictValue& route,
                          base::Value result,
                          mojo_base::BigBuffer data,
                          std::string_view result_binary_field) override;
  void SendErrorResponse(const std::string& id,
                         const base::DictValue& route,
                         const std::string& code,
                         const std::string& message) override;
  void SendErrorResponse(const std::string& id,
                         const base::DictValue& route,
                         const std::string& code,
                         const std::string& message,
                         const base::DictValue& params) override;
  void SendEvent(const base::DictValue& route, base::Value payload) override;

 private:
  void RegisterCapability(std::string_view capability,
                          NexusBridgeCapabilityHandler* handler);
  void OnControlPortMessage(blink::WebMessagePayload payload,
                            std::vector<blink::MessagePortDescriptor> ports);
  void OnControlPortError();
  // Tells every registered adapter that the guest connection ended
  // (NexusBridgeCapabilityHandler::OnBridgeConnectionClosed).
  void NotifyConnectionClosed();
  // ... and that a new one began (OnBridgeConnectionOpened).
  void NotifyConnectionOpened();
  void DispatchRequest(const std::string& json_request,
                       std::vector<blink::MessagePortDescriptor> ports);
  void SendResponse(const std::string& json_response,
                    std::vector<blink::MessagePortDescriptor> ports = {});

  // The bridge audit log (custom_browser/log/bridge_audit_log.h): one line
  // per request, written when its response goes out.
  struct PendingAudit {
    PendingAudit();
    PendingAudit(PendingAudit&&) noexcept;
    PendingAudit& operator=(PendingAudit&&) noexcept;
    ~PendingAudit();

    base::TimeTicks started;
    std::string capability;
    std::string action;
    std::string session_key;
    std::string digest;
    int64_t request_bytes = 0;
  };
  void BeginAudit(const std::string& id,
                  const base::DictValue& route,
                  const base::DictValue& payload,
                  const base::DictValue* context,
                  int64_t request_bytes);
  void FinishAudit(const std::string& id, std::string_view outcome);
  std::map<std::string, PendingAudit> pending_audits_;

  std::unique_ptr<NexusFsBridgeAdapter> fs_adapter_;
  std::unique_ptr<NexusLlmBridgeAdapter> llm_adapter_;
  std::unique_ptr<NexusUiBridgeAdapter> ui_adapter_;
  // A5: providers capability adapter. Constructed (and the capability
  // registered) only on `PortServiceMode::kPanel` — exposed to the WebUI
  // panel's direct port, not to the guest-facing page/worker ports.
  std::unique_ptr<NexusProvidersBridgeAdapter> providers_adapter_;
  // A5 / Tier 2: browserTools capability adapter (snapshot + setField,
  // single `separateWindow` field today). Registered on the panel port
  // ("browserTools") AND the guest direct bridge ("browserTools").
  std::unique_ptr<NexusBrowserToolsBridgeAdapter> browser_tools_adapter_;
  // Guest-only: Settings · System (browser-global local_state prefs) +
  // Settings · About (version + webapp-URL editor).
  std::unique_ptr<NexusSystemPrefsBridgeAdapter> system_prefs_adapter_;
  std::unique_ptr<NexusAppInfoBridgeAdapter> app_info_adapter_;
  std::unique_ptr<NexusAppearanceBridgeAdapter> appearance_adapter_;
  // V1 of WebFetch: general-purpose HTTP-GET bridge surface used by
  // TS-side tools that need to fetch a URL through the Chromium net
  // stack (not subject to renderer CORS). See
  // api/network/nexus_network_bridge_adapter.h for the contract and
  // api/declarations/network/httpGet.api.json for the wire schema.
  std::unique_ptr<NexusNetworkBridgeAdapter> network_adapter_;
  // The per-connection host tool sessions (one ToolSession per runtime
  // session id), shared by the three tool adapters below and the `session`
  // adapter. Declared before them so it outlives them.
  std::unique_ptr<ToolSessionRegistry> tool_sessions_;
  // The host actions behind the hosted tools, one capability per
  // family.
  std::unique_ptr<NexusFilesBridgeAdapter> files_adapter_;
  std::unique_ptr<NexusExecBridgeAdapter> exec_adapter_;
  // Guest `confinement` capability (F-44): the backend description and the
  // three workspace operations, over the same per-Profile shell service.
  std::unique_ptr<NexusConfinementBridgeAdapter> confinement_adapter_;
  std::unique_ptr<NexusBrowserBridgeAdapter> browser_adapter_;
  // Phase 12f: serves the `session` capability — `onStop` (rename of
  // pre-12f `browser.endSession`; cascades through ToolSessionRegistry),
  // `setAgentLoopSettings` (per-session wall-clock budgets) and
  // `setActiveSession`. Holds a
  // raw back-pointer to `tools_adapter_`; the two adapters share a
  // lifetime under this port service so the back-ref is safe.
  std::unique_ptr<NexusSessionBridgeAdapter> session_adapter_;
  // Guest-only: the `search` capability — span-index search over the
  // on-disk session transcripts (the Ctrl+K dialog). All work runs on a
  // dedicated ThreadPool sequence inside the adapter.
  std::unique_ptr<NexusSearchBridgeAdapter> search_adapter_;
  // Guest-only: the `shell` capability — the child-process primitive
  // (streaming `spawn`, stdin / kill, the persistent children, `env`) over the
  // per-Profile shared NexusShellServiceLauncher. NOT a revival of the
  // Phase-12g `process` capability (which was redundant tool-dispatch).
  std::unique_ptr<NexusShellBridgeAdapter> shell_adapter_;
  std::unique_ptr<NexusSqliteBridgeAdapter> sqlite_adapter_;
  // Guest `secrets` capability (set / has / delete / listNames).
  std::unique_ptr<NexusSecretsBridgeAdapter> secrets_adapter_;
  // Guest `alarms` capability (create / clear / list + alarms.onAlarm).
  std::unique_ptr<NexusAlarmsBridgeAdapter> alarms_adapter_;
  // Guest `remoteAccess` capability — status + configure for the desktop's
  // embedded relay (F-24). Forwards onto the
  // per-Profile NexusRemoteAccessService. Manifest-gated: the runtime calls
  // getStatus only when the manifest advertises "remoteAccess".
  std::unique_ptr<NexusRemoteAccessBridgeAdapter> remote_access_adapter_;
  std::unique_ptr<NexusWebWindowBridgeAdapter> web_window_adapter_;
  // Guest `pageScript` capability (F-29): script channels to the pages the
  // connection may reach. Declared after the webWindow adapter it resolves
  // window ids through, so it is destroyed first.
  std::unique_ptr<NexusPageScriptBridgeAdapter> page_script_adapter_;
  // Phase 12g: dropped `process_adapter_` + `shell_service_launcher_`.
  // The bridge `process` capability had no JS-side callers (Phase 11b
  // deleted the only consumers — TS BashTool / GrepTool / GlobTool).
  // The C++ ProcessTool (under `tools/process_tool/`) talks to
  // NexusShellService directly through its own launcher; that path
  // is unchanged.
  std::map<std::string, NexusBridgeCapabilityHandler*, std::less<>>
      capability_handlers_;
  std::unique_ptr<NexusMessagePortEndpoint> browser_port_;
  base::WeakPtrFactory<NexusBridgePortService> weak_factory_{this};
};

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_BRIDGE_PORT_SERVICE_H_
