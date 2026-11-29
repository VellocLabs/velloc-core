// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RUNTIME_NETWORK_GRANT_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RUNTIME_NETWORK_GRANT_H_

class Profile;

namespace nexus {

// Contract: sets LOOPBACK_NETWORK and LOCAL_NETWORK to ALLOW for exactly the
// origin of GetResolvedNexusGuestURL(profile) (scheme, host and port; no
// wildcard), so the runtime's SharedWorker can reach loopback and LAN
// servers the user configured, which a worker cannot ask for (F-24).
// Revokes the grant held by a previously configured runtime origin, and the
// site-wide LOOPBACK_NETWORK entry of the current or previous origin. UI
// thread. Idempotent; a null profile is a no-op.
// Security: never widens past the one configured runtime origin, and leaves
// LocalNetworkAccessChecks on for every other origin.
void EnsureRuntimeLocalNetworkGrant(Profile* profile);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_NEXUS_RUNTIME_NETWORK_GRANT_H_
