#include "custom_browser/browser/nexus/api/app_info/nexus_app_info_bridge_adapter.h"

#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/system/sys_info.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "components/prefs/pref_service.h"
#include "components/version_info/version_info.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_app_foreground_watcher.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_memory_purge_gate.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_render_cache_hooks.h"
#include "custom_browser/browser/nexus/api/llm/llm_pref_names.h"
#include "custom_browser/browser/nexus/nexus_client_restart.h"
#include "custom_browser/browser/nexus/nexus_webui_config.h"
#include "custom_browser/common/product_version.h"
#include "net/base/network_interfaces.h"

namespace nexus {

NexusAppInfoBridgeAdapter::NexusAppInfoBridgeAdapter(
    NexusBridgeResponseDelegate* delegate,
    Profile* profile)
    : ::nexus::generated::AppInfoApiBase(delegate), profile_(profile) {
  if (AppActiveEventOffered()) {
    // Unretained: the subscription is a member and goes first.
    app_foreground_subscription_ =
        NexusAppForegroundWatcher::Get().AddListener(base::BindRepeating(
            &NexusAppInfoBridgeAdapter::PushAppActiveChanged,
            base::Unretained(this)));
  }
}

NexusAppInfoBridgeAdapter::~NexusAppInfoBridgeAdapter() = default;

void NexusAppInfoBridgeAdapter::PushAppActiveChanged(bool active) {
  base::DictValue route;
  route.Set("namespace", "nexus");
  route.Set("capability", "appInfo");
  route.Set("action", "onAppActiveChanged");
  base::DictValue payload;
  payload.Set("active", active);
  SendEvent(route, base::Value(std::move(payload)));
}

void NexusAppInfoBridgeAdapter::HandleGetVersionInfoOnUI(
    ::nexus::generated::GetVersionInfoInput /*input*/,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  // `appVersion` is the fork's OWN product version (custom_browser/VERSION —
  // the same `customBrowserProductVersion` the chrome://settings About patch
  // shows); `chromiumVersion` is the Chromium base it's built on. They used
  // to both report the Chromium number, which made the guest About page show
  // the Chromium version as the client version.
  base::DictValue result;
  result.Set("appVersion",
             std::string(custom_browser::kCustomBrowserProductVersion));
  result.Set("chromiumVersion", std::string(version_info::GetVersionNumber()));

  // F-24: who this machine is, for a remote page's topbar tooltip. Each value is
  // omitted, not sent empty, when the platform has no answer. `net::GetHostName`
  // is a local syscall with no name-service lookup, so it is safe on UI.
  const std::string host_name = net::GetHostName();
  if (!host_name.empty()) {
    result.Set("hostName", host_name);
  }
  const std::string os_name = base::SysInfo::OperatingSystemName();
  const std::string os_version = base::SysInfo::OperatingSystemVersion();
  if (!os_name.empty() && !os_version.empty()) {
    result.Set("osName", os_name + " " + os_version);
  } else if (!os_name.empty() || !os_version.empty()) {
    result.Set("osName", os_name.empty() ? os_version : os_name);
  }

  std::move(done).Success(base::Value(std::move(result)));
}

void NexusAppInfoBridgeAdapter::HandleGetWebappUrlOnUI(
    ::nexus::generated::GetWebappUrlInput /*input*/,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  PrefService* prefs = profile_ ? profile_->GetPrefs() : nullptr;
  const std::string url =
      prefs ? prefs->GetString(nexus::prefs::kNexusWebappUrl) : std::string();
  base::DictValue result;
  result.Set("url", url);
  // The built-in default guest URL — shown as the Agent URL field's hint /
  // placeholder when no override is set (mirrors the Lit page's
  // `customBrowserNexusWebappDefaultUrl`).
  result.Set("defaultUrl", nexus::kDefaultNexusGuestURL);
  std::move(done).Success(base::Value(std::move(result)));
}

void NexusAppInfoBridgeAdapter::HandleSetWebappUrlOnUI(
    ::nexus::generated::SetWebappUrlInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  PrefService* prefs = profile_ ? profile_->GetPrefs() : nullptr;
  if (!prefs) {
    std::move(done).Error("APP_INFO_ERROR", "Profile prefs unavailable");
    return;
  }
  prefs->SetString(nexus::prefs::kNexusWebappUrl, input.url);
  base::DictValue result;
  result.Set("ok", true);
  std::move(done).Success(base::Value(std::move(result)));
}

void NexusAppInfoBridgeAdapter::HandleRelaunchOnUI(
    ::nexus::generated::RelaunchInput /*input*/,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  // Reply BEFORE restarting, and rely on `RestartClient` posting rather than
  // running inline. Every BridgeResponseCallback terminal PostTasks its
  // dispatch to UI, so firing `done` here only *queues* the response; the
  // restart queued after it on the same runner therefore lands second, and the
  // guest's promise is answered instead of being dropped by teardown.
  std::move(done).SuccessVoid();
  RestartClient();
}

void NexusAppInfoBridgeAdapter::HandlePurgeRenderCachesOnUI(
    ::nexus::generated::PurgeRenderCachesInput input,
    std::vector<blink::MessagePortDescriptor> /*ports*/,
    ::nexus::BridgeResponseCallback done) {
  // Security: a debug build answers as if it had no purge unless started for
  // a test; no caller purges inside the startup grace (P-3).
  if (!MemoryPurgeEnabledInThisProcess()) {
    std::move(done).Error("NOT_IMPLEMENTED",
                          "appInfo.purgeRenderCaches: not in this build");
    return;
  }
  if (InMemoryPurgeStartupGraceNow()) {
    std::move(done).Error("APP_INFO_STARTUP_GRACE",
                          "appInfo.purgeRenderCaches: inside the startup grace");
    return;
  }
  if (input.onlyWhenAppInactive.value_or(false) && AppWindowInForeground()) {
    base::DictValue skipped;
    skipped.Set("purged", base::ListValue());
    skipped.Set("throttled", base::ListValue());
    skipped.Set("guestProcesses", 0);
    skipped.Set("agentTabProcesses", 0);
    skipped.Set("gpuProcesses", 0);
    skipped.Set("skipped", "app_active");
    std::move(done).Success(std::move(skipped));
    return;
  }
  HandlePurgeRenderCaches(profile_, std::move(input), std::move(done));
}

}  // namespace nexus
