// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/prepared_root_record_win.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/numerics/byte_conversions.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/threading/scoped_blocking_call.h"
#include "base/win/scoped_handle.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_rules.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_root_check_win.h"

namespace nexus {

namespace {

// Larger than any record a person builds up; a bigger file is not ours.
constexpr size_t kMaxRecordBytes = 4 * 1024 * 1024;

constexpr DWORD kShareAll =
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

std::optional<FILE_ID_INFO> IdInfoOf(HANDLE handle) {
  FILE_ID_INFO info = {};
  if (!::GetFileInformationByHandleEx(handle, FileIdInfo, &info,
                                      sizeof(info))) {
    return std::nullopt;
  }
  return info;
}

base::win::ScopedHandle OpenForAttributes(const base::FilePath& path) {
  return base::win::ScopedHandle(
      ::CreateFileW(path.value().c_str(), FILE_READ_ATTRIBUTES, kShareAll,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
                    nullptr));
}

// "<16 hex digits of the volume serial>-<32 hex digits of the file id>".
std::string FormatId(const FILE_ID_INFO& info) {
  return base::HexEncodeLower(
             base::U64ToLittleEndian(info.VolumeSerialNumber)) +
         "-" +
         base::HexEncodeLower(info.FileId.Identifier);
}

std::optional<FILE_ID_INFO> ParseId(const std::string& text) {
  const std::vector<std::string_view> parts = base::SplitStringPiece(
      text, "-", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  FILE_ID_INFO info = {};
  if (parts.size() != 2u ||
      parts[0].size() != 2 * sizeof(info.VolumeSerialNumber) ||
      parts[1].size() != 2 * sizeof(info.FileId.Identifier)) {
    return std::nullopt;
  }
  std::array<uint8_t, sizeof(info.VolumeSerialNumber)> serial;
  if (!base::HexStringToSpan(parts[0], serial) ||
      !base::HexStringToSpan(parts[1], info.FileId.Identifier)) {
    return std::nullopt;
  }
  info.VolumeSerialNumber = base::U64FromLittleEndian(serial);
  return info;
}

// `\\?\C:\x` as `C:\x`, `\\?\UNC\host\share` as `\\host\share`.
base::FilePath WithoutLongPrefix(std::wstring_view path) {
  constexpr std::wstring_view kUnc = L"\\\\?\\UNC\\";
  constexpr std::wstring_view kLong = L"\\\\?\\";
  if (path.starts_with(kUnc)) {
    return base::FilePath(L"\\\\" + std::wstring(path.substr(kUnc.size())));
  }
  if (path.starts_with(kLong)) {
    path.remove_prefix(kLong.size());
  }
  return base::FilePath(path);
}

std::optional<std::vector<PreparedRootEntry>> ReadEntries(
    const base::FilePath& file) {
  std::string text;
  if (!base::ReadFileToStringWithMaxSize(file, &text, kMaxRecordBytes)) {
    if (!base::PathExists(file)) {
      return std::vector<PreparedRootEntry>();
    }
    return std::nullopt;
  }
  std::vector<PreparedRootEntry> entries;
  for (std::string_view line : base::SplitStringPiece(
           text, "\r\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    const std::vector<std::string_view> fields = base::SplitStringPiece(
        line, "\t", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
    PreparedRootEntry entry;
    entry.root = base::FilePath::FromUTF8Unsafe(fields[0]);
    if (fields.size() > 1u && ParseId(std::string(fields[1]))) {
      entry.folder_id = std::string(fields[1]);
    }
    if (entry.root.IsAbsolute()) {
      entries.push_back(std::move(entry));
    }
  }
  return entries;
}

bool WriteEntries(const base::FilePath& file,
                  const std::vector<PreparedRootEntry>& entries) {
  std::string text;
  for (const PreparedRootEntry& entry : entries) {
    text += entry.root.AsUTF8Unsafe();
    text += '\t';
    text += entry.folder_id;
    text += '\n';
  }
  return base::ImportantFileWriter::WriteFileAtomically(file, text);
}

auto SameRootAs(const base::FilePath& root) {
  return [folded = FoldGrantPath(root)](const PreparedRootEntry& listed) {
    return FoldGrantPath(listed.root) == folded;
  };
}

}  // namespace

std::string FolderIdOf(const base::FilePath& directory) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  const base::win::ScopedHandle handle = OpenForAttributes(directory);
  if (!handle.is_valid()) {
    return std::string();
  }
  const std::optional<FILE_ID_INFO> info = IdInfoOf(handle.get());
  return info ? FormatId(*info) : std::string();
}

std::optional<base::FilePath> FindFolderById(const std::string& folder_id,
                                             const base::FilePath& hint) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  const std::optional<FILE_ID_INFO> wanted = ParseId(folder_id);
  wchar_t volume_path[MAX_PATH + 1] = {};
  if (!wanted || !::GetVolumePathNameW(hint.value().c_str(), volume_path,
                                       std::size(volume_path))) {
    return std::nullopt;
  }
  const base::win::ScopedHandle volume =
      OpenForAttributes(base::FilePath(volume_path));
  if (!volume.is_valid()) {
    return std::nullopt;
  }
  const std::optional<FILE_ID_INFO> volume_info = IdInfoOf(volume.get());
  if (!volume_info ||
      volume_info->VolumeSerialNumber != wanted->VolumeSerialNumber) {
    return std::nullopt;
  }
  FILE_ID_DESCRIPTOR descriptor = {};
  descriptor.dwSize = sizeof(descriptor);
  descriptor.Type = ExtendedFileIdType;
  descriptor.ExtendedFileId = wanted->FileId;
  const base::win::ScopedHandle folder(
      ::OpenFileById(volume.get(), &descriptor, FILE_READ_ATTRIBUTES,
                     kShareAll, nullptr, FILE_FLAG_BACKUP_SEMANTICS));
  if (!folder.is_valid()) {
    return std::nullopt;
  }
  std::wstring path(MAX_PATH, L'\0');
  DWORD length = ::GetFinalPathNameByHandleW(
      folder.get(), path.data(), static_cast<DWORD>(path.size()),
      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (length >= path.size()) {
    path.resize(length + 1);
    length = ::GetFinalPathNameByHandleW(
        folder.get(), path.data(), static_cast<DWORD>(path.size()),
        FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  }
  if (length == 0 || length >= path.size()) {
    return std::nullopt;
  }
  path.resize(length);
  DWORD error = ERROR_SUCCESS;
  return ResolveGrantDirectory(WithoutLongPrefix(path), &error);
}

PreparedRootRecord::PreparedRootRecord(const base::FilePath& state_dir)
    : state_dir_(state_dir) {}

PreparedRootRecord::~PreparedRootRecord() = default;

// static
base::FilePath PreparedRootRecord::FileFor(const base::FilePath& state_dir) {
  return state_dir.Append(FILE_PATH_LITERAL("prepared-roots"));
}

template <typename Edit>
bool PreparedRootRecord::Update(Edit edit) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  const base::FilePath file = FileFor(state_dir_);
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> lock = GrantPathLock::Acquire(
      state_dir_.Append(FILE_PATH_LITERAL("locks")), file, lock_timeout_,
      &error);
  if (!lock) {
    LOG(ERROR) << "Prepared-root record lock failed: " << error;
    return false;
  }
  std::optional<std::vector<PreparedRootEntry>> entries = ReadEntries(file);
  if (!entries) {
    LOG(ERROR) << "Prepared-root record unreadable: " << file.value();
    return false;
  }
  if (!edit(*entries)) {
    return true;
  }
  return WriteEntries(file, *entries);
}

bool PreparedRootRecord::Add(const base::FilePath& root, bool* added) {
  *added = false;
  const std::string folder_id = FolderIdOf(root);
  return Update([&](std::vector<PreparedRootEntry>& entries) {
    const auto listed = std::ranges::find_if(entries, SameRootAs(root));
    if (listed != entries.end()) {
      if (listed->folder_id == folder_id || folder_id.empty()) {
        return false;
      }
      listed->folder_id = folder_id;
      return true;
    }
    entries.push_back({root, folder_id});
    *added = true;
    return true;
  });
}

bool PreparedRootRecord::Remove(const base::FilePath& root) {
  if (!base::PathExists(FileFor(state_dir_))) {
    return true;
  }
  return Update([&](std::vector<PreparedRootEntry>& entries) {
    return std::erase_if(entries, SameRootAs(root)) > 0;
  });
}

std::optional<std::vector<PreparedRootEntry>> PreparedRootRecord::Read()
    const {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  return ReadEntries(FileFor(state_dir_));
}

}  // namespace nexus
