// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/ui/app_browser_launcher.h"

#include <string>
#include <utility>

#include "base/files/file_util.h"
#include "base/notreached.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "build/build_config.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/base_paths.h"
#include "base/path_service.h"
#include "base/win/registry.h"
#endif

namespace nexus {

namespace {

// One browser's executable name and its folder under an install root.
struct AppBrowserFiles {
  const base::FilePath::CharType* executable;
  const base::FilePath::CharType* vendor_dir;
  const base::FilePath::CharType* product_dir;
};

AppBrowserFiles FilesOf(AppBrowser browser) {
  switch (browser) {
    case AppBrowser::kChrome:
      return {FILE_PATH_LITERAL("chrome.exe"), FILE_PATH_LITERAL("Google"),
              FILE_PATH_LITERAL("Chrome")};
    case AppBrowser::kEdge:
      return {FILE_PATH_LITERAL("msedge.exe"), FILE_PATH_LITERAL("Microsoft"),
              FILE_PATH_LITERAL("Edge")};
  }
  NOTREACHED();
}

#if BUILDFLAG(IS_WIN)
// The default value of the executable's App Paths key under `root` in the
// registry view `view`, or an empty path.
base::FilePath ReadAppPath(HKEY root, REGSAM view, const wchar_t* executable) {
  std::wstring subkey =
      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\";
  subkey += executable;
  base::win::RegKey key;
  if (key.Open(root, subkey.c_str(), KEY_QUERY_VALUE | view) != ERROR_SUCCESS) {
    return base::FilePath();
  }
  std::wstring value;
  if (key.ReadValue(L"", &value) != ERROR_SUCCESS) {
    return base::FilePath();
  }
  return base::FilePath(value);
}

AppBrowserLookup ReadLookup(AppBrowser browser) {
  AppBrowserLookup lookup;
  const AppBrowserFiles files = FilesOf(browser);
  const HKEY roots[] = {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE};
  const REGSAM views[] = {KEY_WOW64_64KEY, KEY_WOW64_32KEY};
  for (HKEY root : roots) {
    for (REGSAM view : views) {
      base::FilePath path = ReadAppPath(root, view, files.executable);
      if (!path.empty()) {
        lookup.registered.push_back(std::move(path));
      }
    }
  }
  const int dir_keys[] = {base::DIR_LOCAL_APP_DATA, base::DIR_PROGRAM_FILES6432,
                          base::DIR_PROGRAM_FILES, base::DIR_PROGRAM_FILESX86};
  for (int dir_key : dir_keys) {
    base::FilePath dir;
    if (base::PathService::Get(dir_key, &dir) && !dir.empty()) {
      lookup.install_roots.push_back(std::move(dir));
    }
  }
  return lookup;
}
#endif  // BUILDFLAG(IS_WIN)

}  // namespace

AppBrowserLookup::AppBrowserLookup() = default;
AppBrowserLookup::AppBrowserLookup(const AppBrowserLookup&) = default;
AppBrowserLookup& AppBrowserLookup::operator=(const AppBrowserLookup&) =
    default;
AppBrowserLookup::~AppBrowserLookup() = default;

std::string_view AppBrowserId(AppBrowser browser) {
  switch (browser) {
    case AppBrowser::kChrome:
      return "chrome";
    case AppBrowser::kEdge:
      return "edge";
  }
  NOTREACHED();
}

std::optional<AppBrowser> AppBrowserFromId(std::string_view id) {
  for (AppBrowser browser : kAppBrowsers) {
    if (id == AppBrowserId(browser)) {
      return browser;
    }
  }
  return std::nullopt;
}

std::optional<GURL> AppWindowUrl(const std::string& text) {
  const GURL url(text);
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return std::nullopt;
  }
  return url;
}

std::vector<base::FilePath> AppBrowserCandidates(
    AppBrowser browser,
    const AppBrowserLookup& lookup) {
  const AppBrowserFiles files = FilesOf(browser);
  std::vector<base::FilePath> candidates;
  for (const base::FilePath& registered : lookup.registered) {
    if (registered.IsAbsolute() &&
        base::FilePath::CompareEqualIgnoreCase(registered.BaseName().value(),
                                               files.executable)) {
      candidates.push_back(registered);
    }
  }
  for (const base::FilePath& root : lookup.install_roots) {
    if (root.empty()) {
      continue;
    }
    candidates.push_back(root.Append(files.vendor_dir)
                             .Append(files.product_dir)
                             .Append(FILE_PATH_LITERAL("Application"))
                             .Append(files.executable));
  }
  return candidates;
}

base::CommandLine AppWindowCommandLine(const base::FilePath& executable,
                                       const GURL& url) {
  base::CommandLine command_line(executable);
  // A GURL's spec is canonical ASCII.
  command_line.AppendSwitchASCII("app", url.spec());
  return command_line;
}

base::FilePath FindAppBrowser(AppBrowser browser) {
#if BUILDFLAG(IS_WIN)
  for (const base::FilePath& candidate :
       AppBrowserCandidates(browser, ReadLookup(browser))) {
    if (base::PathExists(candidate) && !base::DirectoryExists(candidate)) {
      return candidate;
    }
  }
#endif
  return base::FilePath();
}

std::vector<AppBrowser> InstalledAppBrowsers() {
  std::vector<AppBrowser> installed;
  for (AppBrowser browser : kAppBrowsers) {
    if (!FindAppBrowser(browser).empty()) {
      installed.push_back(browser);
    }
  }
  return installed;
}

bool LaunchAppWindow(AppBrowser browser, const GURL& url) {
  const base::FilePath executable = FindAppBrowser(browser);
  if (executable.empty()) {
    return false;
  }
  return base::LaunchProcess(AppWindowCommandLine(executable, url),
                             base::LaunchOptions())
      .IsValid();
}

}  // namespace nexus
