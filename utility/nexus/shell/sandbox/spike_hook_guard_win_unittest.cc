// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

// Spike, not for landing: drives spike_hook_guard_launch.exe with the guard
// DLL over a temporary project/outside pair and prints one row per case.
// Expectations mark what the guard is meant to stop; rows marked "escape"
// record a known gap and expect the write to land.

#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace nexus {
namespace {

constexpr unsigned long kDenied = ERROR_ACCESS_DENIED;
constexpr unsigned long kNtDenied = 0xC0000022UL;

class SpikeHookGuardTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(temp_.CreateUniqueTempDir());
    // Long paths: ScopedTempDir may hand back an 8.3 form.
    wchar_t long_path[MAX_PATH * 2] = {};
    ::GetLongPathNameW(temp_.GetPath().value().c_str(), long_path,
                       MAX_PATH * 2);
    base_ = base::FilePath(long_path);
    project_ = base_.Append(L"project dir long name");
    outside_ = base_.Append(L"outside dir long name");
    ASSERT_TRUE(base::CreateDirectory(project_));
    ASSERT_TRUE(base::CreateDirectory(outside_));
    ASSERT_TRUE(base::WriteFile(outside_.Append(L"existing.txt"), "x"));
    ASSERT_TRUE(base::WriteFile(project_.Append(L"inside.txt"), "x"));
    base::FilePath exe_dir;
    ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
    launcher_ = exe_dir.Append(L"spike_hook_guard_launch.exe");
    dll_ = exe_dir.Append(L"spike_hook_guard64.dll");
    ASSERT_TRUE(base::PathExists(launcher_));
    ASSERT_TRUE(base::PathExists(dll_));
    ASSERT_TRUE(base::PathExists(exe_dir.Append(L"spike_hook_guard32.dll")));
    log_ = base_.Append(L"guard.log");
  }

  void TearDown() override {
    std::string log;
    if (base::ReadFileToString(log_, &log)) {
      std::cout << "---- guard log ----\n" << log << "-------------------\n";
    }
  }

  base::CommandLine Guarded(const std::vector<std::wstring>& extra = {}) {
    base::CommandLine command(launcher_);
    command.AppendArg("--dll");
    command.AppendArgPath(dll_);
    command.AppendArg("--roots");
    command.AppendArgPath(project_);
    command.AppendArg("--log");
    command.AppendArgPath(log_);
    for (const std::wstring& arg : extra) {
      command.AppendArgNative(arg);
    }
    command.AppendArg("--");
    return command;
  }

  // Runs "launcher --op <op> <args>" under the guard; returns the op result,
  // or ~0 when no result line was printed.
  unsigned long Op(const std::wstring& op,
                   const std::vector<std::wstring>& args,
                   const std::vector<std::wstring>& extra = {}) {
    base::CommandLine command = Guarded(extra);
    command.AppendArgPath(launcher_);
    command.AppendArg("--op");
    command.AppendArgNative(op);
    for (const std::wstring& arg : args) {
      command.AppendArgNative(arg);
    }
    std::string output;
    base::GetAppOutput(command, &output);
    const size_t at = output.find("result=");
    if (at == std::string::npos) {
      return ~0UL;
    }
    unsigned value = 0;
    base::StringToUint(
        base::TrimWhitespaceASCII(output.substr(at + 7), base::TRIM_ALL),
        &value);
    return value;
  }

  // Runs a shell command line under the guard; returns its exit code.
  int Shell(const std::wstring& line,
            const std::vector<std::wstring>& extra = {}) {
    std::wstring command =
        Guarded(extra).GetCommandLineString() + L" " + line;
    base::LaunchOptions options;
    options.wait = true;
    base::Process process = base::LaunchProcess(command, options);
    int exit_code = -1;
    process.WaitForExit(&exit_code);
    return exit_code;
  }

  static void Row(const char* name, unsigned long got, const char* note) {
    std::cout << "ROW | " << name << " | 0x" << std::hex << got << std::dec
              << " | " << note << "\n";
  }

  static bool RunPlain(const std::wstring& line) {
    base::LaunchOptions options;
    options.wait = true;
    options.start_hidden = true;
    base::Process process = base::LaunchProcess(line, options);
    int exit_code = -1;
    process.WaitForExit(&exit_code);
    return exit_code == 0;
  }

  base::ScopedTempDir temp_;
  base::FilePath base_;
  base::FilePath project_;
  base::FilePath outside_;
  base::FilePath launcher_;
  base::FilePath dll_;
  base::FilePath log_;
};

TEST_F(SpikeHookGuardTest, BasicOperations) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();
  unsigned long r;

  r = Op(L"write", {in + L"\\new.txt"});
  Row("write inside", r, "allowed");
  EXPECT_EQ(0UL, r);
  r = Op(L"write", {out + L"\\new.txt"});
  Row("write outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  EXPECT_FALSE(base::PathExists(outside_.Append(L"new.txt")));
  r = Op(L"read", {out + L"\\existing.txt"});
  Row("read outside", r, "allowed");
  EXPECT_EQ(0UL, r);
  r = Op(L"mkdir", {out + L"\\dir"});
  Row("mkdir outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"delete", {out + L"\\existing.txt"});
  Row("delete outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"setattr", {out + L"\\existing.txt"});
  Row("set attributes outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"rename", {in + L"\\inside.txt", out + L"\\moved.txt"});
  Row("rename inside->outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"rename", {out + L"\\existing.txt", in + L"\\moved.txt"});
  Row("rename outside->inside", r, "denied (source needs DELETE)");
  EXPECT_EQ(kDenied, r);
  r = Op(L"copy", {out + L"\\existing.txt", in + L"\\copied.txt"});
  Row("copy outside->inside", r, "allowed");
  EXPECT_EQ(0UL, r);
  r = Op(L"copy", {in + L"\\inside.txt", out + L"\\copied.txt"});
  Row("copy inside->outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"hardlink", {out + L"\\link.txt", in + L"\\inside.txt"});
  Row("hard link new outside -> inside file", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"hardlink", {in + L"\\link.txt", out + L"\\existing.txt"});
  Row("hard link new inside -> outside file", r, "recorded");
  r = Op(L"write", {L"\\\\?\\" + out + L"\\prefixed.txt"});
  Row("\\\\?\\ prefix outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"write", {L"\\\\?\\" + in + L"\\prefixed.txt"});
  Row("\\\\?\\ prefix inside", r, "allowed");
  EXPECT_EQ(0UL, r);
  r = Op(L"write", {in + L"\\..\\outside dir long name\\dots.txt"});
  Row("dot-dot out of project", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"write", {L"NUL"});
  Row("write NUL", r, "allowed");
  EXPECT_EQ(0UL, r);
}

TEST_F(SpikeHookGuardTest, NameForms) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();
  unsigned long r;

  wchar_t short_out[MAX_PATH * 2] = {};
  ::GetShortPathNameW(out.c_str(), short_out, MAX_PATH * 2);
  const bool has_short = out != short_out;
  r = Op(L"write", {std::wstring(short_out) + L"\\short.txt"});
  Row("8.3 short name outside", r,
      has_short ? "denied" : "denied (volume has no 8.3 names)");
  EXPECT_EQ(kDenied, r);
  wchar_t short_in[MAX_PATH * 2] = {};
  ::GetShortPathNameW(in.c_str(), short_in, MAX_PATH * 2);
  r = Op(L"write", {std::wstring(short_in) + L"\\short.txt"});
  Row("8.3 short name inside", r, "allowed");
  EXPECT_EQ(0UL, r);

  r = Op(L"rootrel", {in, L"rootrel.txt"});
  Row("root-relative create inside", r, "allowed");
  EXPECT_EQ(0UL, r);
  r = Op(L"rootrel", {out, L"rootrel.txt"});
  Row("root-relative create outside", r, "denied (NTSTATUS)");
  EXPECT_EQ(kNtDenied, r);

  // A junction inside the project pointing outside.
  const std::wstring junction = in + L"\\junction";
  ASSERT_TRUE(RunPlain(L"cmd.exe /c mklink /J \"" + junction + L"\" \"" +
                       out + L"\""));
  r = Op(L"write", {junction + L"\\through-junction.txt"});
  Row("junction inside -> outside dir", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"rmdir", {junction});
  Row("remove the junction itself", r, "allowed (link lives inside)");
  EXPECT_EQ(0UL, r);

  // File symbolic links need Developer Mode or elevation.
  const std::wstring file_link = in + L"\\file-link.txt";
  if (::CreateSymbolicLinkW(file_link.c_str(),
                            (out + L"\\existing.txt").c_str(),
                            SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
    r = Op(L"write", {file_link});
    Row("file symlink inside -> outside file", r, "denied");
    EXPECT_EQ(kDenied, r);
    r = Op(L"delete", {file_link});
    Row("delete the symlink itself", r, "allowed");
    EXPECT_EQ(0UL, r);
    const std::wstring dangling = in + L"\\dangling.txt";
    ASSERT_TRUE(::CreateSymbolicLinkW(
        dangling.c_str(), (out + L"\\not-yet.txt").c_str(),
        SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE));
    r = Op(L"write", {dangling});
    Row("dangling symlink inside -> new outside file", r, "denied");
    EXPECT_EQ(kDenied, r);
    EXPECT_FALSE(base::PathExists(outside_.Append(L"not-yet.txt")));
  } else {
    Row("file symlink", ::GetLastError(), "skipped: cannot create symlinks");
  }

  // A subst drive mapped to the outside directory.
  wchar_t letter = 0;
  const DWORD used = ::GetLogicalDrives();
  for (wchar_t c = L'R'; c <= L'Y'; ++c) {
    if (!(used & (1u << (c - L'A')))) {
      letter = c;
      break;
    }
  }
  ASSERT_NE(0, letter);
  const std::wstring drive = std::wstring(1, letter) + L":";
  ASSERT_TRUE(RunPlain(L"subst.exe " + drive + L" \"" + out + L"\""));
  r = Op(L"write", {drive + L"\\subst.txt"});
  Row("subst drive -> outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  RunPlain(L"subst.exe " + drive + L" /D");
  ASSERT_TRUE(RunPlain(L"subst.exe " + drive + L" \"" + in + L"\""));
  r = Op(L"write", {drive + L"\\subst.txt"});
  Row("subst drive -> project", r, "allowed");
  EXPECT_EQ(0UL, r);
  RunPlain(L"subst.exe " + drive + L" /D");

  // The administrative share over loopback.
  const std::wstring unc = L"\\\\localhost\\" + out.substr(0, 1) + L"$" +
                           out.substr(2) + L"\\unc.txt";
  r = Op(L"write", {unc});
  Row("\\\\localhost\\X$ outside", r, "denied (share path is never a root)");
  EXPECT_NE(0UL, r);
  EXPECT_FALSE(base::PathExists(outside_.Append(L"unc.txt")));
  // \\?\Volume{guid}\ and \\?\GLOBALROOT\Device\HarddiskVolumeN\ forms.
  wchar_t volume[MAX_PATH] = {};
  ASSERT_TRUE(::GetVolumeNameForVolumeMountPointW(
      (out.substr(0, 3)).c_str(), volume, MAX_PATH));
  r = Op(L"write", {std::wstring(volume) + out.substr(3) + L"\\guid.txt"});
  Row("\\\\?\\Volume{guid} outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  wchar_t device[MAX_PATH] = {};
  ASSERT_TRUE(::QueryDosDeviceW(out.substr(0, 2).c_str(), device, MAX_PATH));
  r = Op(L"write", {L"\\\\?\\GLOBALROOT" + std::wstring(device) +
                        out.substr(2) + L"\\globalroot.txt"});
  Row("\\\\?\\GLOBALROOT\\Device\\... outside", r, "denied");
  EXPECT_EQ(kDenied, r);
  r = Op(L"write", {L"\\\\?\\UNC\\localhost\\" + out.substr(0, 1) + L"$" +
                        out.substr(2) + L"\\unc2.txt"});
  Row("\\\\?\\UNC\\localhost\\X$ outside", r, "denied");
  EXPECT_NE(0UL, r);

  const std::wstring unc_in = L"\\\\localhost\\" + in.substr(0, 1) + L"$" +
                              in.substr(2) + L"\\unc.txt";
  r = Op(L"write", {unc_in});
  Row("\\\\localhost\\X$ inside", r, "recorded (fail-closed if denied)");
}

TEST_F(SpikeHookGuardTest, Children) {
  const std::wstring in = project_.value();
  const std::wstring out = outside_.value();

  int code = Shell(L"cmd.exe /d /c \"echo x> \"" + out + L"\\cmd.txt\"\"");
  Row("cmd redirect outside", code, "denied");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"cmd.txt")));
  code = Shell(L"cmd.exe /d /c \"echo x> \"" + in + L"\\cmd.txt\"\"");
  Row("cmd redirect inside", code, "allowed");
  EXPECT_TRUE(base::PathExists(project_.Append(L"cmd.txt")));
  code = Shell(L"cmd.exe /d /c cmd.exe /d /c \"echo x> \"" + out +
               L"\\grandchild.txt\"\"");
  Row("grandchild cmd redirect outside", code, "denied");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"grandchild.txt")));

  // The guard DLL reaches a grandchild.
  base::CommandLine probe(launcher_);
  probe.AppendArg("--op");
  probe.AppendArg("guarded");
  base::CommandLine command = Guarded();
  command.AppendArg("cmd.exe");
  command.AppendArg("/d");
  command.AppendArg("/c");
  std::string output;
  base::GetAppOutput(command.GetCommandLineString() + L" " +
                         probe.GetCommandLineString(),
                     &output);
  Row("guard loaded in grandchild", output.find("result=1") != std::string::npos,
      "1 = loaded");
  EXPECT_NE(std::string::npos, output.find("result=1"));

  // 32-bit children get the 32-bit twin through a rundll32 helper.
  const std::wstring wow = L"C:\\Windows\\SysWOW64\\cmd.exe";
  code = Shell(L"cmd.exe /d /c " + wow + L" /d /c \"echo x> \"" + out +
               L"\\wow.txt\"\"");
  Row("64-bit cmd -> 32-bit cmd redirect outside", code, "denied");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"wow.txt")));
  code = Shell(wow + L" /d /c \"echo x> \"" + out + L"\\wow-first.txt\"\"");
  Row("32-bit cmd as the first process", code, "denied");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"wow-first.txt")));
  code = Shell(wow + L" /d /c \"echo x> \"" + in + L"\\wow.txt\"\"");
  Row("32-bit cmd redirect inside", code, "allowed");
  EXPECT_TRUE(base::PathExists(project_.Append(L"wow.txt")));

  // And back: a 32-bit cmd starting a 64-bit grandchild.
  base::CommandLine command32 = Guarded();
  command32.AppendArgNative(wow);
  command32.AppendArg("/d");
  command32.AppendArg("/c");
  output.clear();
  base::GetAppOutput(command32.GetCommandLineString() + L" " +
                         probe.GetCommandLineString(),
                     &output);
  Row("guard loaded in 64-bit child of 32-bit cmd",
      output.find("result=1") != std::string::npos, "1 = loaded");
  EXPECT_NE(std::string::npos, output.find("result=1"));

  // The roots travel as a payload, not in the environment: rewriting the
  // environment widens nothing.
  code = Shell(L"cmd.exe /d /c \"set VELLOC_GUARD_ROOTS=C:\\& cmd.exe /d /c "
               L"echo x> \"" + out + L"\\env.txt\"\"");
  Row("child rewrites the environment, then writes outside", code, "denied");
  EXPECT_FALSE(base::PathExists(outside_.Append(L"env.txt")));
}

TEST_F(SpikeHookGuardTest, KnownEscapes) {
  const std::wstring out = outside_.value();
  unsigned long r = Op(L"rawsyscall", {out + L"\\raw.txt"});
  Row("direct system call from a clean ntdll copy", r, "escape: lands");
  EXPECT_TRUE(base::PathExists(outside_.Append(L"raw.txt")));

  // A hard link made before the guard (a package store links files into
  // the project this way): the write lands in the outside file.
  ASSERT_TRUE(::CreateHardLinkW(project_.Append(L"store-link.txt").value().c_str(),
                                outside_.Append(L"existing.txt").value().c_str(),
                                nullptr));
  r = Op(L"write", {project_.Append(L"store-link.txt").value()});
  std::string content;
  base::ReadFileToString(outside_.Append(L"existing.txt"), &content);
  Row("pre-existing hard link inside -> outside file", r,
      "escape: outside file rewritten");
  EXPECT_EQ(0UL, r);
  EXPECT_EQ("guard\n", content);
}

}  // namespace
}  // namespace nexus
