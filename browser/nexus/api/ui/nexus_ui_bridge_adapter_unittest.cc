// Copyright 2026 VellocLabs. All rights reserved.
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/browser/nexus/api/ui/nexus_ui_bridge_adapter.h"

#include <optional>
#include <string>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/strings/utf_string_conversions.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "custom_browser/browser/nexus/nexus_release_e2e_switch.h"
#include "custom_browser/common/branding_constants.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/test/test_clipboard.h"
#include "ui/gfx/image/image.h"
#include "ui/message_center/public/cpp/notification.h"

namespace nexus {
namespace {

// The notification header icon (small_image) must resolve IDR_PRODUCT_LOGO_64
// to a non-empty image, not message_center's default. Needs the chrome
// resource bundle, hence the browser unittests binary.
TEST(NexusNotificationIconTest, HeaderIconResolvesToNonEmptyBrandedLogo) {
  const gfx::Image icon = GetNexusNotificationHeaderIcon();
  EXPECT_FALSE(icon.IsEmpty());
  EXPECT_GT(icon.Width(), 0);
  EXPECT_GT(icon.Height(), 0);
}

// Regression guard for the toast HEADER text ("<name> • now" on Windows) and
// the bold-line fallback: both must carry the user-visible product name from
// branding_constants.h, never the internal "Nexus" codename, which was
// previously hardcoded here. Delegate is null — only
// NotificationDisplayServiceImpl::Display requires one, not construction.
TEST(NexusNotificationBrandingTest, ToastHeaderUsesBrandedProductName) {
  const std::u16string product_name =
      base::ASCIIToUTF16(custom_browser::kCustomBrowserProductName);
  ASSERT_NE(product_name, u"Nexus");

  const message_center::Notification with_title = BuildNexusToastNotification(
      "My session", "Velloc is waiting for your input", "turn_complete",
      /*delegate=*/nullptr);
  EXPECT_EQ(with_title.display_source(), product_name);
  EXPECT_EQ(with_title.title(), u"My session");
  EXPECT_EQ(with_title.id(), "nexus.turn_complete");

  // No session title yet → the bold line falls back to the product name.
  const message_center::Notification without_title =
      BuildNexusToastNotification(std::nullopt, "message", std::nullopt,
                                  /*delegate=*/nullptr);
  EXPECT_EQ(without_title.display_source(), product_name);
  EXPECT_EQ(without_title.title(), product_name);
  EXPECT_EQ(without_title.id(), "nexus.default");
}

// ui.revealProjectFolder's sink: a release build honours the env var only
// with the release e2e switch on the command line; without it the folder
// opens in the OS file manager. A debug build always honours it.
base::CommandLine CommandLineWith(bool release_e2e_switch) {
  base::CommandLine command_line(base::CommandLine::NO_PROGRAM);
  command_line.AppendSwitch("some-other-switch");
  if (release_e2e_switch) {
    command_line.AppendSwitch(kReleaseE2eSwitch);
  }
  return command_line;
}

TEST(NexusRevealSinkTest, ReleaseHonoursTheSinkWithTheSwitch) {
  const std::optional<base::FilePath> sink =
      ResolveRevealSink(/*release_build=*/true, CommandLineWith(true),
                        std::string("C:\\tmp\\reveal.txt"));
  ASSERT_TRUE(sink.has_value());
  EXPECT_EQ(*sink, base::FilePath(FILE_PATH_LITERAL("C:\\tmp\\reveal.txt")));
}

TEST(NexusRevealSinkTest, ReleaseIgnoresTheSinkWithoutTheSwitch) {
  EXPECT_FALSE(ResolveRevealSink(/*release_build=*/true, CommandLineWith(false),
                                 std::string("C:\\tmp\\reveal.txt"))
                   .has_value());
}

TEST(NexusRevealSinkTest, DebugHonoursTheSinkWithoutTheSwitch) {
  EXPECT_TRUE(ResolveRevealSink(/*release_build=*/false,
                                CommandLineWith(false),
                                std::string("C:\\tmp\\reveal.txt"))
                  .has_value());
}

TEST(NexusRevealSinkTest, UnsetOrEmptyVariableOpensTheFileManager) {
  EXPECT_FALSE(ResolveRevealSink(/*release_build=*/true, CommandLineWith(true),
                                 std::nullopt)
                   .has_value());
  EXPECT_FALSE(ResolveRevealSink(/*release_build=*/false,
                                 CommandLineWith(false), std::string())
                   .has_value());
  EXPECT_FALSE(ResolveRevealSink(/*release_build=*/true, CommandLineWith(true),
                                 std::string())
                   .has_value());
}

// ui.openExternal hands only http/https to the OS.
TEST(NexusOpenExternalTest, OnlyHttpAndHttpsReachTheOs) {
  ASSERT_TRUE(ExternalOpenUrl("http://192.168.1.2:8765/#rt=abc").has_value());
  EXPECT_EQ(ExternalOpenUrl("https://example.test/x")->spec(),
            "https://example.test/x");
  EXPECT_FALSE(ExternalOpenUrl("file:///C:/Windows/System32/calc.exe"));
  EXPECT_FALSE(ExternalOpenUrl("ms-settings:privacy"));
  EXPECT_FALSE(ExternalOpenUrl("javascript:alert(1)"));
  EXPECT_FALSE(ExternalOpenUrl("not a url"));
  EXPECT_FALSE(ExternalOpenUrl(""));
}

// ui.writeClipboard (a mod's `$.ui.copy`): the text lands on the copy/paste
// clipboard, read back as written — non-ASCII included — and the callback says
// so. A later write replaces it.
TEST(NexusWriteClipboardTest, WritesTextAndConfirmsByReadBack) {
  base::test::TaskEnvironment task_environment;
  ui::TestClipboard::CreateForCurrentThread();

  base::test::TestFuture<bool> first;
  WriteNexusClipboardText("copied by a mod \xE2\x9C\x93", first.GetCallback());
  EXPECT_TRUE(first.Get());

  base::test::TestFuture<std::u16string> held;
  ui::Clipboard::GetForCurrentThread()->ReadText(
      ui::ClipboardBuffer::kCopyPaste, std::nullopt, held.GetCallback());
  EXPECT_EQ(held.Get(), u"copied by a mod \u2713");

  base::test::TestFuture<bool> second;
  WriteNexusClipboardText("second", second.GetCallback());
  EXPECT_TRUE(second.Get());
  base::test::TestFuture<std::u16string> again;
  ui::Clipboard::GetForCurrentThread()->ReadText(
      ui::ClipboardBuffer::kCopyPaste, std::nullopt, again.GetCallback());
  EXPECT_EQ(again.Get(), u"second");

  ui::Clipboard::DestroyClipboardForCurrentThread();
}

}  // namespace
}  // namespace nexus

TEST(NexusResolveTypedAddressTest, KeepsHttpAndHttpsUrls) {
  EXPECT_EQ(nexus::ResolveTypedAddress("https://example.com/a?b=1")->spec(),
            "https://example.com/a?b=1");
  EXPECT_EQ(nexus::ResolveTypedAddress(" http://example.com ")->spec(),
            "http://example.com/");
}

TEST(NexusResolveTypedAddressTest, SchemelessHostGainsHttps) {
  EXPECT_EQ(nexus::ResolveTypedAddress("example.com/path")->spec(),
            "https://example.com/path");
  EXPECT_EQ(nexus::ResolveTypedAddress("localhost:5173")->spec(),
            "https://localhost:5173/");
  EXPECT_EQ(nexus::ResolveTypedAddress("127.0.0.1")->spec(), "https://127.0.0.1/");
}

TEST(NexusResolveTypedAddressTest, WordsAndOtherSchemesAreNotAddresses) {
  EXPECT_FALSE(nexus::ResolveTypedAddress("velloc").has_value());
  EXPECT_FALSE(nexus::ResolveTypedAddress("how to fold a crane").has_value());
  EXPECT_FALSE(nexus::ResolveTypedAddress("").has_value());
  EXPECT_FALSE(nexus::ResolveTypedAddress("chrome://settings").has_value());
  EXPECT_FALSE(nexus::ResolveTypedAddress("file:///C:/x").has_value());
  EXPECT_FALSE(nexus::ResolveTypedAddress("javascript:alert(1)").has_value());
}
