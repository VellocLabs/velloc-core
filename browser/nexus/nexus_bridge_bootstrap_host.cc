#include "custom_browser/browser/nexus/nexus_bridge_bootstrap_host.h"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/thread_pool.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "content/public/browser/message_port_provider.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "custom_browser/browser/nexus/api/fs/nexus_fs_host.h"
#include "custom_browser/browser/nexus/api/shell/host_shell.h"
#include "custom_browser/browser/nexus/managed_settings_dir.h"
#include "custom_browser/browser/nexus/nexus_bridge_port_service.h"
#include "custom_browser/browser/nexus/nexus_bridge_support.h"
#include "custom_browser/browser/nexus/nexus_browser_tools_config.h"
#include "custom_browser/browser/nexus/nexus_host_manifest.h"
#include "custom_browser/browser/nexus/panel/nexus_page_turn_hold.h"
#include "custom_browser/browser/nexus/tools/tool_session_registry.h"
#include "custom_browser/common/product_version.h"
#include "custom_browser/utility/nexus/shell/pty_console_host.h"
#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"
#include "net/base/network_interfaces.h"
#include "ui/base/webui/web_ui_util.h"
#include "url/origin.h"

namespace nexus {

namespace {

// A5: the JSON envelope returned to the WebUI panel when it calls
// `AttachPanelBridge()`. Mirrors the bootstrap envelope shape used by
// `BuildNexusBridgeBootstrapMessage` so the panel-side listener uses the
// same parse-then-dispatch-on-type pattern. `type` is the only thing the
// panel needs to read; it identifies which message it's seeing
// (`nexus-bridge-bootstrap` is forwarded to the webview;
// `nexus-panel-bridge-attach` is consumed by the panel itself).
std::string BuildPanelBridgeAttachMessage() {
  base::DictValue payload;
  payload.Set("type", "nexus-panel-bridge-attach");
  payload.Set("nexus", true);
  std::string serialized;
  base::JSONWriter::Write(payload, &serialized);
  return serialized;
}

// Blocking: probes the console host (file checks, LoadLibrary), so it runs
// on the thread pool. The same resolver the shell service uses, so the
// manifest and `GetCapabilities` agree (F-31).
NexusHostFeatures ProbeHostFeatures() {
  NexusHostFeatures features;
  features.pty_supported = PtyConsoleHost::Get().available();
  ApplyCommandLineHostFeatures(IsReleaseBuild(),
                               *base::CommandLine::ForCurrentProcess(),
                               features);
  return features;
}

// Blocking (PATH and file stats): runs on the thread pool. Each value is what
// the matching route answers, so a runtime that reads the manifest and one
// that asks the route agree.
NexusHostEnvironment ProbeHostEnvironment(const base::FilePath& cwd) {
  NexusHostEnvironment environment;
  const scoped_refptr<NexusFsHost> fs_host =
      base::MakeRefCounted<NexusFsHost>(cwd);
  environment.home = fs_host->UserHome();
  environment.cwd = fs_host->Cwd();
  base::FilePath temp_dir;
  if (base::GetTempDir(&temp_dir)) {
    environment.temp_dir = temp_dir.AsUTF8Unsafe();
  }
  if (std::optional<base::FilePath> managed = TrustedManagedSettingsDir()) {
    environment.managed_settings_dir = managed->AsUTF8Unsafe();
  }
  const HostShellAvailability availability = ResolveHostShellAvailability();
  NexusFsHost::SystemInfoResult system = fs_host->SystemInfoFor(availability);
  environment.platform = std::move(system.platform);
  environment.os_version = std::move(system.os_version);
  environment.shell = std::move(system.shell);
  environment.powershell = std::move(system.powershell);
  const OfferedHostShells shells = OfferedShellsFor(availability);
  environment.bash_available = shells.bash;
  environment.powershell_available = shells.powershell;
  environment.app_version =
      std::string(custom_browser::kCustomBrowserProductVersion);
  environment.host_name = net::GetHostName();
  return environment;
}

struct BootstrapProbe {
  NexusHostFeatures features;
  NexusHostEnvironment environment;
};

BootstrapProbe ProbeForBootstrap(base::FilePath cwd) {
  return {ProbeHostFeatures(), ProbeHostEnvironment(cwd)};
}

}  // namespace

NexusBridgeBootstrapHost::NexusBridgeBootstrapHost(
    content::RenderFrameHost* render_frame_host,
    Profile* profile)
    : document_(render_frame_host->GetWeakDocumentPtr()),
      page_(content::WebContents::FromRenderFrameHost(render_frame_host)
                ->GetOutermostWebContents()
                ->GetWeakPtr()),
      profile_(profile) {
  // Started here, not in GuestReady, so the probe runs while the guest
  // document loads and the bootstrap rarely has to wait for it.
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
      base::BindOnce(&ProbeForBootstrap, NexusRuntimeCwdForProfile(profile_)),
      base::BindOnce(
          [](base::WeakPtr<NexusBridgeBootstrapHost> host,
             BootstrapProbe probe) {
            if (host) {
              host->OnHostProbed(std::move(probe.features),
                                 std::move(probe.environment));
            }
          },
          weak_factory_.GetWeakPtr()));
}

NexusBridgeBootstrapHost::~NexusBridgeBootstrapHost() {
  PageTurnHold::Set(page_.get(), this, false);
}

void NexusBridgeBootstrapHost::WatchLiveTurns(NexusBridgePortService& bridge) {
  if (ToolSessionRegistry* sessions = bridge.tool_sessions()) {
    sessions->set_live_turn_changed(
        base::BindRepeating(&NexusBridgeBootstrapHost::UpdatePageTurnHold,
                            weak_factory_.GetWeakPtr()));
  }
}

void NexusBridgeBootstrapHost::UpdatePageTurnHold() {
  bool live = false;
  for (NexusBridgePortService* bridge : {page_bridge_.get(), worker_bridge_.get()}) {
    ToolSessionRegistry* sessions = bridge ? bridge->tool_sessions() : nullptr;
    live = live || (sessions && sessions->HasLiveTurn());
  }
  PageTurnHold::Set(page_.get(), this, live);
}

content::RenderFrameHost* NexusBridgeBootstrapHost::ActiveFrame() const {
  // A document in the back-forward cache is still a live frame, but not the
  // one the person sees: ports posted there would serve a hidden page.
  content::RenderFrameHost* render_frame_host =
      document_.AsRenderFrameHostIfValid();
  return render_frame_host && render_frame_host->IsActive() ? render_frame_host
                                                            : nullptr;
}

void NexusBridgeBootstrapHost::GuestReady() {
  content::RenderFrameHost* render_frame_host = ActiveFrame();
  if (!render_frame_host || !profile_) {
    LOG(WARNING) << "[NexusTrace][BootstrapHost] GuestReady skipped: missing "
                 << "render frame host or profile";
    return;
  }

  LOG(INFO) << "[NexusTrace][BootstrapHost] GuestReady from frame "
            << render_frame_host->GetLastCommittedURL();

  // The manifest carries the probe's answer, so the bootstrap waits for it.
  if (!host_probed_) {
    guest_waiting_ = true;
    return;
  }
  PostBootstrap();
}

void NexusBridgeBootstrapHost::OnHostProbed(NexusHostFeatures features,
                                            NexusHostEnvironment environment) {
  features_ = features;
  environment_ = std::move(environment);
  // Read on the UI thread: it needs the ResourceBundle.
  environment_.font_family = webui::GetFontFamily();
  environment_.ui_language = UiLanguageSubtag(
      g_browser_process->GetApplicationLocale());
  host_probed_ = true;
  if (guest_waiting_) {
    guest_waiting_ = false;
    PostBootstrap();
  }
}

void NexusBridgeBootstrapHost::PostBootstrap() {
  content::RenderFrameHost* render_frame_host = ActiveFrame();
  if (!render_frame_host) {
    LOG(WARNING) << "[NexusTrace][BootstrapHost] bootstrap skipped: document "
                 << "gone or inactive";
    return;
  }

  const GURL& document_url = render_frame_host->GetLastCommittedURL();
  NEXUS_RELEASE_E2E_TRACE()
      << "[BootstrapHost] bootstrap from "
      << url::Origin::Create(document_url).Serialize() << document_url.path()
      << " new_page_bridge=" << !page_bridge_
      << " new_worker_bridge=" << !worker_bridge_;
  if (!page_bridge_) {
    page_bridge_ = std::make_unique<NexusBridgePortService>(profile_);
    WatchLiveTurns(*page_bridge_);
  }
  if (!worker_bridge_) {
    worker_bridge_ = std::make_unique<NexusBridgePortService>(profile_);
    WatchLiveTurns(*worker_bridge_);
  }

  blink::MessagePortDescriptor page_port = page_bridge_->CreatePortPair();
  blink::MessagePortDescriptor worker_port = worker_bridge_->CreatePortPair();

  std::vector<blink::MessagePortDescriptor> ports;
  ports.push_back(std::move(page_port));
  ports.push_back(std::move(worker_port));

  const url::Origin host_origin =
      url::Origin::Create(render_frame_host->GetLastCommittedURL());

  // The bootstrap message carries no tool definitions: the runtime defines
  // the host tools itself and offers them by the advertised capabilities.
  // Bootstrap stays minimal — capabilities + transferred ports.
  content::MessagePortProvider::PostMessageToFrame(
      render_frame_host->GetPage(), &host_origin, &host_origin,
      bridge_support::Utf8Payload(
          BuildNexusBridgeBootstrapMessage(GetAgentConfig(profile_), features_,
                                           &environment_)),
      std::move(ports));
  LOG(INFO) << "[NexusTrace][BootstrapHost] Posted bootstrap message + 2 "
            << "ports to host page";
}

void NexusBridgeBootstrapHost::AttachPanelBridge() {
  content::RenderFrameHost* render_frame_host = ActiveFrame();
  if (!render_frame_host || !profile_) {
    LOG(WARNING) << "[NexusTrace][BootstrapHost] AttachPanelBridge skipped: "
                 << "missing render frame host or profile";
    return;
  }

  LOG(INFO) << "[NexusTrace][BootstrapHost] AttachPanelBridge from frame "
            << render_frame_host->GetLastCommittedURL();

  // Idempotent: lazily create the panel port service; CreatePortPair()
  // already resets any previously-allocated port. This is what makes the
  // attach handshake replayable — a panel reload (Ctrl+R) can call this
  // again and the C++ side drops the dead port cleanly before handing back
  // a fresh one.
  if (!panel_bridge_) {
    panel_bridge_ = std::make_unique<NexusBridgePortService>(
        profile_, PortServiceMode::kPanel);
  }

  blink::MessagePortDescriptor panel_port = panel_bridge_->CreatePortPair();

  std::vector<blink::MessagePortDescriptor> ports;
  ports.push_back(std::move(panel_port));

  const url::Origin host_origin =
      url::Origin::Create(render_frame_host->GetLastCommittedURL());

  // Single envelope, single port. Same `PostMessageToFrame` mechanism the
  // guest bootstrap uses — keeps the WebUI's message-handling shape
  // uniform (parse + dispatch on `type`, transferred ports in
  // `event.ports`).
  content::MessagePortProvider::PostMessageToFrame(
      render_frame_host->GetPage(), &host_origin, &host_origin,
      bridge_support::Utf8Payload(BuildPanelBridgeAttachMessage()),
      std::move(ports));
  LOG(INFO) << "[NexusTrace][BootstrapHost] Posted nexus-panel-bridge-attach "
            << "+ 1 port to host page";
}

}  // namespace nexus
