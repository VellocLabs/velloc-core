// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/ui/app_browser_launcher.h"

#include <optional>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"

namespace nexus {

TEST(AppBrowserLauncherTest, IdsRoundTripAndNothingElseNamesABrowser) {
  EXPECT_EQ(AppBrowserId(AppBrowser::kChrome), "chrome");
  EXPECT_EQ(AppBrowserId(AppBrowser::kEdge), "edge");
  for (AppBrowser browser : kAppBrowsers) {
    const std::optional<AppBrowser> named =
        AppBrowserFromId(AppBrowserId(browser));
    ASSERT_TRUE(named.has_value());
    EXPECT_TRUE(*named == browser);
  }
  EXPECT_FALSE(AppBrowserFromId("Chrome").has_value());
  EXPECT_FALSE(AppBrowserFromId("msedge").has_value());
  EXPECT_FALSE(AppBrowserFromId("firefox").has_value());
  EXPECT_FALSE(AppBrowserFromId("chrome.exe").has_value());
  EXPECT_FALSE(
      AppBrowserFromId("C:\\Windows\\System32\\calc.exe").has_value());
  EXPECT_FALSE(AppBrowserFromId("").has_value());
}

// ui.openAppWindow hands only http/https to the browser.
TEST(AppBrowserLauncherTest, OnlyHttpAndHttpsLoadInAnAppWindow) {
  ASSERT_TRUE(AppWindowUrl("http://127.0.0.1:47615/#rt=abc").has_value());
  EXPECT_EQ(AppWindowUrl("http://127.0.0.1:47615/#rt=abc")->spec(),
            "http://127.0.0.1:47615/#rt=abc");
  EXPECT_TRUE(AppWindowUrl("https://example.test/x").has_value());
  EXPECT_FALSE(AppWindowUrl("file:///C:/Windows/System32/calc.exe"));
  EXPECT_FALSE(AppWindowUrl("chrome://settings"));
  EXPECT_FALSE(AppWindowUrl("javascript:alert(1)"));
  EXPECT_FALSE(AppWindowUrl("not a url"));
  EXPECT_FALSE(AppWindowUrl(""));
}

// The command line is the executable and one --app switch: the URL is that
// switch's value and never a second argument or switch.
TEST(AppBrowserLauncherTest, CommandLineIsTheExecutableAndOneAppSwitch) {
  const base::FilePath executable(FILE_PATH_LITERAL("msedge.exe"));
  const GURL url("http://127.0.0.1:47615/#rt=abc");
  const base::CommandLine command_line = AppWindowCommandLine(executable, url);
  EXPECT_EQ(command_line.GetProgram(), executable);
  EXPECT_EQ(command_line.GetSwitchValueASCII("app"),
            "http://127.0.0.1:47615/#rt=abc");
  EXPECT_EQ(command_line.GetSwitches().size(), 1u);
  EXPECT_TRUE(command_line.GetArgs().empty());
}

// A URL whose text would read as more switches stays one switch value.
TEST(AppBrowserLauncherTest, UrlTextNeverBecomesAnotherSwitch) {
  const base::FilePath executable(FILE_PATH_LITERAL("chrome.exe"));
  const std::optional<GURL> url =
      AppWindowUrl("http://127.0.0.1:47615/?a=1 --no-sandbox#x");
  ASSERT_TRUE(url.has_value());
  const base::CommandLine command_line = AppWindowCommandLine(executable, *url);
  EXPECT_EQ(command_line.GetSwitches().size(), 1u);
  EXPECT_FALSE(command_line.HasSwitch("no-sandbox"));
  EXPECT_TRUE(command_line.GetArgs().empty());
  EXPECT_EQ(command_line.GetSwitchValueASCII("app"), url->spec());
}

#if BUILDFLAG(IS_WIN)

TEST(AppBrowserLauncherTest, RegistrationsComeBeforeTheDefaultFolders) {
  AppBrowserLookup lookup;
  lookup.registered = {
      base::FilePath(L"D:\\Apps\\Chrome\\chrome.exe"),
  };
  lookup.install_roots = {
      base::FilePath(L"C:\\Users\\u\\AppData\\Local"),
      base::FilePath(L"C:\\Program Files"),
  };
  const std::vector<base::FilePath> expected = {
      base::FilePath(L"D:\\Apps\\Chrome\\chrome.exe"),
      base::FilePath(
          L"C:\\Users\\u\\AppData\\Local\\Google\\Chrome\\Application\\"
          L"chrome.exe"),
      base::FilePath(
          L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"),
  };
  EXPECT_EQ(AppBrowserCandidates(AppBrowser::kChrome, lookup), expected);
}

TEST(AppBrowserLauncherTest, EdgeHasItsOwnFolderAndExecutable) {
  AppBrowserLookup lookup;
  lookup.install_roots = {base::FilePath(L"C:\\Program Files (x86)")};
  const std::vector<base::FilePath> expected = {
      base::FilePath(L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\"
                     L"msedge.exe"),
  };
  EXPECT_EQ(AppBrowserCandidates(AppBrowser::kEdge, lookup), expected);
}

// A registration is used only as the browser's own executable: another file
// name, a relative path and an empty value are dropped. The name compares
// without case.
TEST(AppBrowserLauncherTest, RegistrationMustNameTheBrowsersOwnExecutable) {
  AppBrowserLookup lookup;
  lookup.registered = {
      base::FilePath(L"C:\\Windows\\System32\\calc.exe"),
      base::FilePath(L"chrome.exe"),
      base::FilePath(),
      base::FilePath(L"C:\\Program Files\\Microsoft\\Edge\\Application\\"
                     L"msedge.exe"),
      base::FilePath(L"E:\\Portable\\CHROME.EXE"),
  };
  const std::vector<base::FilePath> chrome = {
      base::FilePath(L"E:\\Portable\\CHROME.EXE"),
  };
  EXPECT_EQ(AppBrowserCandidates(AppBrowser::kChrome, lookup), chrome);
  const std::vector<base::FilePath> edge = {
      base::FilePath(L"C:\\Program Files\\Microsoft\\Edge\\Application\\"
                     L"msedge.exe"),
  };
  EXPECT_EQ(AppBrowserCandidates(AppBrowser::kEdge, lookup), edge);
}

TEST(AppBrowserLauncherTest, NothingToLookUpMeansNoCandidates) {
  EXPECT_TRUE(
      AppBrowserCandidates(AppBrowser::kChrome, AppBrowserLookup()).empty());
  AppBrowserLookup empty_root;
  empty_root.install_roots = {base::FilePath()};
  EXPECT_TRUE(AppBrowserCandidates(AppBrowser::kEdge, empty_root).empty());
}

#endif  // BUILDFLAG(IS_WIN)

}  // namespace nexus
