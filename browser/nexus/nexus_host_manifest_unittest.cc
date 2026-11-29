// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/nexus_host_manifest.h"

#include "base/command_line.h"
#include "base/values.h"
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

TEST(NexusHostManifestTest, DebugBuildSetsE2eTestSurfacesWithoutTheSwitch) {
  const base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  NexusHostFeatures features;
  ApplyCommandLineHostFeatures(/*release_build=*/false, command_line,
                               features);
  EXPECT_TRUE(features.e2e_test_surfaces);
}

}  // namespace
}  // namespace nexus
