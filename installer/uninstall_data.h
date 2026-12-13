// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_INSTALLER_UNINSTALL_DATA_H_
#define CUSTOM_BROWSER_INSTALLER_UNINSTALL_DATA_H_

namespace custom_browser::installer {

// Deletes the runtime data directory (`~/.velloc`). setup.exe calls it beside
// DeleteUserDataDir when the uninstall deletes the profile. Links are never
// followed: a link inside, or `~/.velloc` itself as a link, is removed as a
// link. Returns true when the directory is gone afterwards (or never existed).
bool DeleteNexusRuntimeData();

// Takes back what the shell write sandbox prepared for the current user:
// every recorded workspace loses its Low label and sandbox entries, and the
// sandbox's temp directories, lock files and record are deleted (F-44).
// setup.exe calls it on every uninstall, before DeleteNexusRuntimeData, since
// a label left behind keeps the folder writable to any Low-integrity
// process. Bounded by nexus::kUninstallRevokeBudget; never fails the
// uninstall. Returns true when nothing was left behind.
bool RemoveShellSandboxPreparation();

}  // namespace custom_browser::installer

#endif  // CUSTOM_BROWSER_INSTALLER_UNINSTALL_DATA_H_
