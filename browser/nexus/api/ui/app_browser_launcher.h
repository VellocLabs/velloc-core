// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_UI_APP_BROWSER_LAUNCHER_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_UI_APP_BROWSER_LAUNCHER_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "url/gurl.h"

namespace nexus {

// The desktop browsers `ui.openAppWindow` can open an app window in (F-24):
// a window of that browser with no tab strip and no address bar.
enum class AppBrowser {
  kChrome,
  kEdge,
};

// Every AppBrowser, in the order `ui.listAppBrowsers` reports them.
inline constexpr AppBrowser kAppBrowsers[] = {AppBrowser::kChrome,
                                             AppBrowser::kEdge};

// The wire id of `browser`: "chrome" or "edge".
std::string_view AppBrowserId(AppBrowser browser);

// The browser a wire id names, or nullopt for any other text.
std::optional<AppBrowser> AppBrowserFromId(std::string_view id);

// Security: `text` as a URL an app window may load: a valid http or https
// URL, else nullopt.
std::optional<GURL> AppWindowUrl(const std::string& text);

// Where one browser's executable may be.
struct AppBrowserLookup {
  AppBrowserLookup();
  AppBrowserLookup(const AppBrowserLookup&);
  AppBrowserLookup& operator=(const AppBrowserLookup&);
  ~AppBrowserLookup();

  // The executable's App Paths registrations, the per-user one first.
  std::vector<base::FilePath> registered;
  // The folders a browser installs under: the per-user programs folder and
  // the Program Files folders.
  std::vector<base::FilePath> install_roots;
};

// Every path the executable of `browser` may be at, most specific first: the
// registrations, then the default folder under each install root. Security: a
// registration is kept only when it is an absolute path to a file with the
// browser's own executable name, so a registration cannot name another
// program.
std::vector<base::FilePath> AppBrowserCandidates(AppBrowser browser,
                                                 const AppBrowserLookup& lookup);

// The command line that opens `url` in an app window of the browser at
// `executable`: the executable and one `--app=<url>` switch.
base::CommandLine AppWindowCommandLine(const base::FilePath& executable,
                                       const GURL& url);

// Blocking (registry and file reads). The installed executable of `browser`,
// or an empty path when it is not installed. Always empty off Windows.
base::FilePath FindAppBrowser(AppBrowser browser);

// Blocking. The installed browsers, in kAppBrowsers order.
std::vector<AppBrowser> InstalledAppBrowsers();

// Blocking. Starts `browser` with `url` in an app window. False when the
// browser is not installed or the process did not start.
bool LaunchAppWindow(AppBrowser browser, const GURL& url);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_UI_APP_BROWSER_LAUNCHER_H_
