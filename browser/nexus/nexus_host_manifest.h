#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_

#include <string>

#include "base/values.h"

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

// Security: on a release build the e2e test surfaces are opened only by
// this launch switch, never by a pref, a settings file or a page; whoever
// sets the launch arguments already controls the machine. A debug build
// always opens them.
inline constexpr char kReleaseE2eSwitch[] = "velloc-release-e2e";

// Sets the features the launch decides: `e2e_test_surfaces` on a release
// build only with `kReleaseE2eSwitch`, on a debug build always.
void ApplyCommandLineHostFeatures(bool release_build,
                                  const base::CommandLine& command_line,
                                  NexusHostFeatures& features);

// Whether this binary is a release (NDEBUG) build.
bool IsReleaseBuild();

// Builds the bootstrap manifest `{hostKind, capabilities, agentConfig}` shipped
// to the guest. `agentConfig` is a boot snapshot; later changes arrive via the
// `session.applyAgentConfig` event. It carries no tool definitions.
base::DictValue BuildNexusHostManifest(base::DictValue agent_config,
                                       const NexusHostFeatures& features);

// Convenience wrapper that serializes the bootstrap message envelope
// containing the manifest. Posted to the guest frame via
// `MessagePortProvider::PostMessageToFrame` together with two
// transferred ports (page + worker bridges).
std::string BuildNexusBridgeBootstrapMessage(base::DictValue agent_config,
                                             const NexusHostFeatures& features);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_HOST_MANIFEST_H_
