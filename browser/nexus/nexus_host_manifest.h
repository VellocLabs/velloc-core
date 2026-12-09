#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_

#include <string>
#include <string_view>

#include "base/values.h"
#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"

namespace base {
class CommandLine;
}

namespace nexus {

// What this host can do beyond the static primitive list.
struct NexusHostFeatures {
  // The shell service can run a child under a pseudoconsole, so
  // `shell.spawn.pty` is listed (F-31).
  bool pty_supported = false;
  // The guest may publish its test-only page surfaces (manifest
  // `e2eTestSurfaces`): a debug build always, a release build only when
  // started with `--velloc-release-e2e`.
  bool e2e_test_surfaces = false;
};

// Facts about the machine and the client that are fixed for the life of the
// process. They ride in the manifest as `hostEnvironment`, so the runtime has
// them before its first request. An empty string means the host has no
// answer and the field is left out.
struct NexusHostEnvironment {
  NexusHostEnvironment();
  NexusHostEnvironment(const NexusHostEnvironment&);
  NexusHostEnvironment& operator=(const NexusHostEnvironment&);
  ~NexusHostEnvironment();

  // The user's home directory: the `fs.userHome` answer.
  std::string home;
  // The runtime's working directory, absolute: the `fs.cwd` answer.
  std::string cwd;
  // The system temporary directory, absolute: the root a session's scratchpad
  // hangs under.
  std::string temp_dir;
  // The machine-wide managed settings folder, absolute; set only when no one
  // but an administrator can write it (F-13). Empty: no managed layer.
  std::string managed_settings_dir;
  // The `fs.systemInfo` answer.
  std::string platform;
  std::string os_version;
  std::string shell;
  std::string powershell;
  // The `exec.listShells` answer.
  bool bash_available = false;
  bool powershell_available = false;
  // The client's product version and the machine's name.
  std::string app_version;
  std::string host_name;
  // The CSS font-family list Chrome's WebUI pages use for the UI locale.
  std::string font_family;
  // The UI locale's language subtag, as chrome://settings' `<html lang>`.
  std::string ui_language;
};

// The language subtag of `locale` ("zh-CN" -> "zh"), the value WebUI pages
// put in `<html lang>`; empty when `locale` does not parse.
std::string UiLanguageSubtag(std::string_view locale);

// Sets the features the launch decides: `e2e_test_surfaces` on a release
// build only with `kReleaseE2eSwitch`, on a debug build always.
void ApplyCommandLineHostFeatures(bool release_build,
                                  const base::CommandLine& command_line,
                                  NexusHostFeatures& features);

// Builds the bootstrap manifest `{hostKind, capabilities, agentConfig}` shipped
// to the guest. `agentConfig` is a boot snapshot; later changes arrive via the
// `session.applyAgentConfig` event. It carries no tool definitions.
// `environment`, when given, adds the optional `hostEnvironment`; a guest
// that does not know the key ignores it.
base::DictValue BuildNexusHostManifest(
    base::DictValue agent_config,
    const NexusHostFeatures& features,
    const NexusHostEnvironment* environment = nullptr);

// Convenience wrapper that serializes the bootstrap message envelope
// containing the manifest. Posted to the guest frame via
// `MessagePortProvider::PostMessageToFrame` together with two
// transferred ports (page + worker bridges).
std::string BuildNexusBridgeBootstrapMessage(
    base::DictValue agent_config,
    const NexusHostFeatures& features,
    const NexusHostEnvironment* environment = nullptr);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_
