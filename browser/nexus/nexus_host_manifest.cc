#include "custom_browser/browser/nexus/nexus_host_manifest.h"

#include <array>
#include <utility>

#include "base/command_line.h"
#include "base/i18n/language_tag.h"
#include "base/i18n/tag_converters.h"
#include "base/values.h"
#include "build/build_config.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_app_foreground_watcher.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_memory_purge_gate.h"
#include "custom_browser/browser/nexus/api/app_info/nexus_render_cache_hooks.h"
#include "custom_browser/browser/nexus/nexus_bridge_support.h"

namespace nexus {

namespace {

constexpr char kHostKind[] = "nexus";

constexpr std::array<const char*, 16> kBridgeCapabilities = {
    "fs",
    "model",
    "ui",
    "shell",
    // The shell write sandbox: the backend description and the workspace
    // operations (F-44). Additive: the runtime calls it only when advertised,
    // and refuses a confined command on a host without it.
    "confinement",
    // The host actions behind the browser tools (navigate, click,
    // screenshot, …); the runtime defines the tools themselves. Always
    // advertised: the adapter is unconditionally constructed by
    // NexusBridgePortService. Replaced the legacy `glic` capability that
    // used to be advertised here. Session lifecycle (`onStop`,
    // `setAgentLoopSettings`) lives on the dedicated `session` capability.
    "browser",
    // The host actions behind the file and shell tools. The runtime
    // defines the tools themselves and offers them only when these are
    // advertised.
    "files",
    "exec",
    // Phase 12f: dedicated session capability. `onStop` (LLM-session
    // OnStop cascade — renamed from `browser.endSession`),
    // `setAgentLoopSettings` (per-session wall-clock budgets),
    // `setActiveSession`. See
    // custom_browser/browser/nexus/api/session/.
    "session",
    // Span-index transcript search (Ctrl+K dialog). The guest gates the
    // dialog + topbar button on this advertisement, so an older binary
    // simply hides the feature. See custom_browser/browser/nexus/search/.
    "search",
    // Native `sqlite` capability: read/write host SQLite files from the guest
    // (one-shot path form + connection handles). Advertised so consumers gate
    // on it — an older binary that lacks it simply exposes no SQLite surface,
    // which is why adding it needs no interface-version bump. See
    // custom_browser/browser/nexus/api/sqlite/.
    "sqlite",
    // The `remoteAccess` capability: status + configure for the desktop's
    // embedded relay (F-24). The runtime gates its
    // `remoteAccess.getStatus` call on this advertisement — an older binary
    // without it simply exposes no remote-access surface and the runtime
    // makes ZERO calls, which is exactly why adding it needs no
    // interface-version bump. See custom_browser/browser/nexus/remote_access/.
    "remoteAccess",
    // Namespaced, origin-bound secrets (set / has / delete / listNames; no
    // get). Additive: the guest gates every call — and every
    // `{{secret:NAME}}` it puts in a network request — on this
    // advertisement, so an older binary simply has no secret store. See
    // custom_browser/browser/nexus/api/secrets/.
    "secrets",
    // Persisted wall-clock alarms (create / clear / list + the
    // alarms.onAlarm event). Additive: the runtime's scheduler uses it only
    // when advertised, so an older binary keeps the in-page timers. See
    // custom_browser/browser/nexus/api/alarms/.
    "alarms",
    // Single-web windows (open / close / list / focus / setBounds /
    // setState / navigate / back / forward / reload + the onNavigated /
    // onTitleChanged / onClosed events), F-29. Additive: the runtime calls
    // it only when advertised. See
    // custom_browser/browser/nexus/api/web_window/.
    "webWindow",
    // Script channels to a single-web window or a tab in this Nexus window
    // (attach / detach / executeScript / postMessage / addInitScript /
    // removeInitScript + the onMessage / onDetached events), F-29. Additive:
    // the runtime calls it only when advertised. See
    // custom_browser/browser/nexus/api/page_script/.
    "pageScript",
};

// Additive native primitives this host serves, by `<capability>.<action>`
// (or a named variant: `fs.writeFile.ifMatch`). Each one shipped on interface
// 1 without a bump (P-3):
// the guest's wrappers check this list before calling, so on an older host
// — which lacks both the list and the actions — they report "not supported"
// instead of sending a request that host would mishandle. A variant whose
// absence an older host would IGNORE rather than refuse (a new optional
// input) MUST be listed here: the guest cannot learn it any other way.
constexpr auto kNativePrimitives = std::to_array<const char*>({
    "fs.watch",
    "fs.copyFile",
    "fs.symlink",
    "fs.readlink",
    "fs.chmod",
    "fs.writeFile.ifMatch",
    "fs.paths",
    "shell.spawn.argv",
    "shell.spawn.persist",
    "shell.persistentList",
    "shell.persistentKill",
    "shell.env",
    // {{secret:NAME}} in shell.spawn env values, for secrets stored with
    // secrets.set processEnv (an older host would pass the placeholder text
    // through, and refuse a process-only secret's missing origin).
    "shell.spawn.secretEnv",
    "network.streamOpen",
    // httpRequest / streamOpen substitute {{secret:NAME}} for the bound
    // origin (an older host would send the placeholder text verbatim).
    "network.secretTemplates",
    "network.wsOpen",
    // {{oauth:access_token}} / {{oauth:account_id}}: rawStreamOpen, and
    // httpRequest / streamOpen with a providerId (an older host would send
    // the placeholder text).
    "model.rawStreamOpen.oauth",
    "network.oauthTemplates",
    // An empty {{oauth:account_id}} omits its header / query parameter
    // instead of refusing the request (an older host refuses it).
    "model.rawStreamOpen.oauthOptional",
    // httpRequest formParams: an x-www-form-urlencoded body whose values may
    // carry {{secret:NAME}} (an older host would ignore the input and send no
    // body).
    "network.secretFormBody",
    // webWindow.open captureRedirect: a loopback redirect is cancelled and
    // reported as onRedirectCaptured (an older host would ignore the input
    // and let the request reach the port).
    "webWindow.captureRedirect",
    // webWindow.open title: a fixed window title the page cannot change (an
    // older host would ignore the input and show the page's title).
    "webWindow.title",
    // webWindow.open awaitSignInResult + webWindow.showSignInResult: the
    // host's sign-in status pages (an older host would close the window on
    // capture and reject the action as unknown).
    "webWindow.signInResult",
    // webWindow.open isolatedSession: a session of the window's own (an
    // older host would ignore the input and open the person's profile).
    "webWindow.isolatedSession",
    // webWindow.open storagePartition and deleteStoragePartition: a kept
    // session by name (an older host would open the person's profile).
    "webWindow.storagePartition",
    // exec.bash / exec.powerShell session_env: the project environment's
    // variables for a foreground command, not a hook run (an older host
    // would ignore the input and run the command without them).
    "exec.sessionEnv",
    // exec.bash / exec.powerShell confinement: the command runs under the
    // policy the guest hands over (an older host would ignore the input and
    // run the command unconfined).
    "exec.confinement",
    // shell.spawn confinement: the same for a spawned child.
    "shell.spawn.confinement",
    // ui.openExternal: an http/https URL in the default browser (an older
    // host has no such action).
    "ui.openExternal",
    // network.proxyGet / proxySet: the profile's proxy preference.
    "network.proxy",
    // rawStreamOpen `egress`: the request leaves through the named proxy (an
    // older host would ignore the input and send the request without it).
    "model.rawStreamOpen.egress",
});

template <size_t N>
base::ListValue BuildStringList(const std::array<const char*, N>& entries) {
  base::ListValue list;
  for (const char* entry : entries) {
    list.Append(entry);
  }
  return list;
}

void SetIfKnown(base::DictValue& dict, const char* key,
                const std::string& value) {
  if (!value.empty()) {
    dict.Set(key, value);
  }
}

base::DictValue BuildHostEnvironmentDict(
    const NexusHostEnvironment& environment) {
  base::DictValue dict;
  SetIfKnown(dict, "home", environment.home);
  SetIfKnown(dict, "cwd", environment.cwd);
  SetIfKnown(dict, "tempDir", environment.temp_dir);
  SetIfKnown(dict, "managedSettingsDir", environment.managed_settings_dir);
  SetIfKnown(dict, "platform", environment.platform);
  SetIfKnown(dict, "osVersion", environment.os_version);
  SetIfKnown(dict, "shell", environment.shell);
  SetIfKnown(dict, "powershell", environment.powershell);
  SetIfKnown(dict, "appVersion", environment.app_version);
  SetIfKnown(dict, "hostName", environment.host_name);
  SetIfKnown(dict, "fontFamily", environment.font_family);
  SetIfKnown(dict, "uiLanguage", environment.ui_language);
  base::DictValue shells;
  shells.Set("bash", environment.bash_available);
  shells.Set("powershell", environment.powershell_available);
  dict.Set("shells", std::move(shells));
  return dict;
}

}  // namespace

NexusHostEnvironment::NexusHostEnvironment() = default;
NexusHostEnvironment::NexusHostEnvironment(const NexusHostEnvironment&) =
    default;
NexusHostEnvironment& NexusHostEnvironment::operator=(
    const NexusHostEnvironment&) = default;
NexusHostEnvironment::~NexusHostEnvironment() = default;

std::string UiLanguageSubtag(std::string_view locale) {
  return std::string(base::i18n::GetLanguageTagFromString(locale)
                         .transform(&base::i18n::LanguageTag::language_subtag)
                         .value_or(std::string_view()));
}

void ApplyCommandLineHostFeatures(bool release_build,
                                  const base::CommandLine& command_line,
                                  NexusHostFeatures& features) {
  features.e2e_test_surfaces = IsReleaseE2eOpenFor(release_build, command_line);
}

base::DictValue BuildNexusHostManifest(
    base::DictValue agent_config,
    const NexusHostFeatures& features,
    const NexusHostEnvironment* environment) {
  base::DictValue manifest;
  manifest.Set("hostKind", kHostKind);

  base::ListValue capabilities = BuildStringList(kBridgeCapabilities);
  // Phase 12g: dropped the `process` capability advertisement.
  // The bridge surface had no JS-side callers (Phase 11b deleted the
  // only consumers — TS BashTool / GrepTool / GlobTool). The C++
  // ProcessTool calls into NexusShellService directly via its own
  // launcher; nothing in the bridge serializes those calls.
  manifest.Set("capabilities", std::move(capabilities));

  // The additive primitives (see kNativePrimitives), plus the ones this
  // particular host has: `shell.spawn.pty` only where a pseudoconsole exists
  // (an older host, or one without a console host, would run a pipe child).
  base::ListValue primitives = BuildStringList(kNativePrimitives);
  if (features.pty_supported) {
    primitives.Append("shell.spawn.pty");
  }
#if BUILDFLAG(IS_WIN)
  // exec.bash / exec.powerShell / shell.spawn guard: the write guard (F-45),
  // Windows only (an older host would ignore the input and run unguarded).
  primitives.Append("exec.guard");
  primitives.Append("shell.spawn.guard");
  // ui.listAppBrowsers / ui.openAppWindow: a page in an app window of an
  // installed desktop browser, found on Windows only (an older host has no
  // such actions).
  primitives.Append("ui.appWindow");
#endif
  // A debug build offers the memory purge only to a test run (P-3).
  if (MemoryPurgeEnabledInThisProcess()) {
    const size_t before = primitives.size();
    AppendRenderCachePrimitives(primitives);
    if (primitives.size() > before) {
      primitives.Append("appInfo.purgeRenderCaches.onlyWhenAppInactive");
      if (AppActiveEventOffered()) {
        primitives.Append("appInfo.onAppActiveChanged");
      }
      if (MemoryPurgeForTestingInThisProcess()) {
        primitives.Append("appInfo.purgeRenderCaches.forTesting");
      }
    }
  }
  manifest.Set("primitives", std::move(primitives));

  // A `document` part may sit at the top level of a message, not only inside
  // a tool result. The guest inlines an @-mentioned PDF only when this is
  // set. The host no longer serializes requests (the runtime's provider
  // drivers do, since model.call / streamStart were removed under interface
  // 1), so this is now always true; it is kept because the
  // guest still reads it.
  manifest.Set("llmDocumentParts", true);

  // Boot snapshot of the unified agent runtime config (maxTurns,
  // stepTimeoutSec, model, …). The guest applies this once after building
  // the runtime; later changes arrive live via `session.applyAgentConfig`.
  manifest.Set("agentConfig", std::move(agent_config));

  // Optional: absent means the guest publishes no test-only surfaces.
  if (features.e2e_test_surfaces) {
    manifest.Set("e2eTestSurfaces", true);
  }

  // Optional: the fixed facts the runtime would otherwise ask for one route
  // at a time. Each route still answers.
  if (environment) {
    manifest.Set("hostEnvironment", BuildHostEnvironmentDict(*environment));
  }

  // No tool definitions here: the runtime defines the host tools itself and
  // offers them by `capabilities` and the shells it is told exist.
  return manifest;
}

std::string BuildNexusBridgeBootstrapMessage(
    base::DictValue agent_config,
    const NexusHostFeatures& features,
    const NexusHostEnvironment* environment) {
  base::DictValue message;
  message.Set("type", "nexus-bridge-bootstrap");
  message.Set("nexus", true);
  message.Set("manifest",
              BuildNexusHostManifest(std::move(agent_config), features,
                                     environment));
  return bridge_support::SerializeJson(base::Value(std::move(message)));
}

}  // namespace nexus
