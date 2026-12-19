// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_host_manifest.h"

#include <string>

#include "base/command_line.h"
#include "base/values.h"
#include "build/build_config.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

base::DictValue ManifestFor(const base::CommandLine& command_line) {
  NexusHostFeatures features;
  ApplyCommandLineHostFeatures(/*release_build=*/true, command_line, features);
  return BuildNexusHostManifest(base::DictValue(), features);
}

TEST(NexusHostManifestTest, NoE2eTestSurfacesWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  const base::DictValue manifest = ManifestFor(command_line);
  EXPECT_EQ(manifest.Find("e2eTestSurfaces"), nullptr);
}

TEST(NexusHostManifestTest, ReleaseE2eSwitchSetsE2eTestSurfaces) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch(kReleaseE2eSwitch);
  const base::DictValue manifest = ManifestFor(command_line);
  EXPECT_EQ(manifest.FindBool("e2eTestSurfaces"), true);
}

TEST(NexusHostManifestTest, OtherSwitchesDoNotSetE2eTestSurfaces) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch("velloc-memory-purge-for-testing");
  command_line.AppendSwitchASCII("velloc-release-e2e-x", "1");
  const base::DictValue manifest = ManifestFor(command_line);
  EXPECT_EQ(manifest.Find("e2eTestSurfaces"), nullptr);
}

TEST(NexusHostManifestTest, NoHostEnvironmentUnlessGiven) {
  const base::DictValue manifest =
      BuildNexusHostManifest(base::DictValue(), NexusHostFeatures());
  EXPECT_EQ(manifest.Find("hostEnvironment"), nullptr);
}

TEST(NexusHostManifestTest, HostEnvironmentCarriesEveryKnownFact) {
  NexusHostEnvironment environment;
  environment.home = "C:\\Users\\u";
  environment.cwd = "C:\\Users\\u\\AppData\\Local\\Velloc";
  environment.platform = "win32";
  environment.os_version = "Windows 11 Pro 10.0.26200";
  environment.temp_dir = "C:\\temp";
  environment.managed_settings_dir = "C:/ProgramData/Velloc";
  environment.shell = "bash";
  environment.powershell = "pwsh";
  environment.bash_available = true;
  environment.powershell_available = false;
  environment.app_version = "1.2.3.4";
  environment.host_name = "desk";
  environment.font_family = "system-ui, sans-serif";
  environment.ui_language = "zh";

  const base::DictValue manifest = BuildNexusHostManifest(
      base::DictValue(), NexusHostFeatures(), &environment);
  const base::DictValue* dict = manifest.FindDict("hostEnvironment");
  ASSERT_TRUE(dict);
  auto text = [&](const char* key) {
    const std::string* value = dict->FindString(key);
    return value ? *value : std::string("<absent>");
  };
  EXPECT_EQ(text("home"), environment.home);
  EXPECT_EQ(text("cwd"), environment.cwd);
  EXPECT_EQ(text("tempDir"), environment.temp_dir);
  EXPECT_EQ(text("managedSettingsDir"), "C:/ProgramData/Velloc");
  EXPECT_EQ(text("platform"), "win32");
  EXPECT_EQ(text("osVersion"), "Windows 11 Pro 10.0.26200");
  EXPECT_EQ(text("shell"), "bash");
  EXPECT_EQ(text("powershell"), "pwsh");
  EXPECT_EQ(text("appVersion"), "1.2.3.4");
  EXPECT_EQ(text("hostName"), "desk");
  EXPECT_EQ(text("fontFamily"), "system-ui, sans-serif");
  EXPECT_EQ(text("uiLanguage"), "zh");
  const base::DictValue* shells = dict->FindDict("shells");
  ASSERT_TRUE(shells);
  EXPECT_EQ(shells->FindBool("bash"), true);
  EXPECT_EQ(shells->FindBool("powershell"), false);
}

// An unknown fact is left out, so the runtime asks its route instead of
// reading an empty answer.
TEST(NexusHostManifestTest, HostEnvironmentOmitsUnknownFacts) {
  NexusHostEnvironment environment;
  environment.platform = "win32";

  const base::DictValue manifest = BuildNexusHostManifest(
      base::DictValue(), NexusHostFeatures(), &environment);
  const base::DictValue* dict = manifest.FindDict("hostEnvironment");
  ASSERT_TRUE(dict);
  EXPECT_EQ(dict->Find("home"), nullptr);
  EXPECT_EQ(dict->Find("cwd"), nullptr);
  EXPECT_EQ(dict->Find("hostName"), nullptr);
  EXPECT_EQ(dict->Find("managedSettingsDir"), nullptr);
  EXPECT_EQ(dict->Find("fontFamily"), nullptr);
  EXPECT_EQ(dict->Find("uiLanguage"), nullptr);
  EXPECT_NE(dict->FindString("platform"), nullptr);
  ASSERT_TRUE(dict->FindDict("shells"));
  EXPECT_EQ(dict->FindDict("shells")->FindBool("bash"), false);
}

// The runtime asks for the sandbox backend only on a host that lists the
// capability, and the same host lists the policy inputs that go with it.
TEST(NexusHostManifestTest, ListsTheShellSandboxSurface) {
  const base::DictValue manifest =
      BuildNexusHostManifest(base::DictValue(), NexusHostFeatures());
  const base::ListValue* capabilities = manifest.FindList("capabilities");
  ASSERT_TRUE(capabilities);
  EXPECT_TRUE(capabilities->contains("confinement"));
  EXPECT_TRUE(capabilities->contains("shell"));
  EXPECT_TRUE(capabilities->contains("exec"));
  const base::ListValue* primitives = manifest.FindList("primitives");
  ASSERT_TRUE(primitives);
  EXPECT_TRUE(primitives->contains("exec.confinement"));
  EXPECT_TRUE(primitives->contains("shell.spawn.confinement"));
}

// The runtime offers a page in a desktop browser's app window only on a host
// that lists the primitive: where the host can find those browsers.
TEST(NexusHostManifestTest, ListsTheAppWindowPrimitiveOnWindowsOnly) {
  const base::DictValue manifest =
      BuildNexusHostManifest(base::DictValue(), NexusHostFeatures());
  const base::ListValue* primitives = manifest.FindList("primitives");
  ASSERT_TRUE(primitives);
#if BUILDFLAG(IS_WIN)
  EXPECT_TRUE(primitives->contains("ui.appWindow"));
#else
  EXPECT_FALSE(primitives->contains("ui.appWindow"));
#endif
  EXPECT_TRUE(primitives->contains("ui.openExternal"));
}

// The write guard inputs are listed only where the guard exists.
TEST(NexusHostManifestTest, ListsTheWriteGuardOnWindowsOnly) {
  const base::DictValue manifest =
      BuildNexusHostManifest(base::DictValue(), NexusHostFeatures());
  const base::ListValue* primitives = manifest.FindList("primitives");
  ASSERT_TRUE(primitives);
#if BUILDFLAG(IS_WIN)
  EXPECT_TRUE(primitives->contains("exec.guard"));
  EXPECT_TRUE(primitives->contains("shell.spawn.guard"));
#else
  EXPECT_FALSE(primitives->contains("exec.guard"));
  EXPECT_FALSE(primitives->contains("shell.spawn.guard"));
#endif
}

// The existing keys are unchanged by the environment.
TEST(NexusHostManifestTest, HostEnvironmentLeavesTheOtherKeysAlone) {
  NexusHostEnvironment environment;
  environment.home = "/home/u";
  base::DictValue with = BuildNexusHostManifest(
      base::DictValue(), NexusHostFeatures(), &environment);
  const base::DictValue without =
      BuildNexusHostManifest(base::DictValue(), NexusHostFeatures());
  EXPECT_TRUE(with.Remove("hostEnvironment"));
  EXPECT_EQ(with, without);
}

TEST(NexusHostManifestTest, DebugBuildSetsE2eTestSurfacesWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  NexusHostFeatures features;
  ApplyCommandLineHostFeatures(/*release_build=*/false, command_line,
                               features);
  EXPECT_TRUE(features.e2e_test_surfaces);
}


// The UI language is the locale's language subtag, as WebUI pages use it.
TEST(NexusHostManifestTest, UiLanguageSubtagKeepsTheLanguageOnly) {
  EXPECT_EQ(UiLanguageSubtag("zh-CN"), "zh");
  EXPECT_EQ(UiLanguageSubtag("ja"), "ja");
  EXPECT_EQ(UiLanguageSubtag("en-US"), "en");
  EXPECT_EQ(UiLanguageSubtag(""), "");
}

}  // namespace

}  // namespace nexus
