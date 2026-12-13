// Copyright 2026 VellocLabs
// Use of this source code is governed by the Apache License, Version 2.0,
// which can be found in the LICENSE file.

#include "custom_browser/utility/nexus/shell/sandbox/acl_grant_win.h"

#include <aclapi.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/functional/function_ref.h"
#include "base/location.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/threading/scoped_blocking_call.h"
#include "base/win/access_token.h"
#include "base/win/scoped_handle.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_capability_sid_win.h"
#include "custom_browser/utility/nexus/shell/sandbox/grant_path_lock_win.h"

namespace nexus {

namespace {

constexpr BYTE kInheritToAll = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
// FILE_DELETE_CHILD is only evaluated on directories; on a file the bit
// would refuse every open that asks for full access.
constexpr BYTE kInheritToDirectories = CONTAINER_INHERIT_ACE;
constexpr SECURITY_INFORMATION kReadParts = OWNER_SECURITY_INFORMATION |
                                            DACL_SECURITY_INFORMATION |
                                            LABEL_SECURITY_INFORMATION;
constexpr size_t kMaxAccessListBytes = 0xFFFF;

struct LocalFreeDeleter {
  void operator()(void* memory) const { ::LocalFree(memory); }
};

// One entry of an access list. `sid` is null for entry kinds whose layout
// this file does not read; those are only ever copied.
struct AceView {
  bool is_explicit() const { return !(header->AceFlags & INHERITED_ACE); }

  bool Names(PSID other) const { return sid && ::EqualSid(sid, other); }

  bool Is(BYTE type, BYTE flags, DWORD access, PSID trustee) const {
    return header->AceType == type && header->AceFlags == flags &&
           mask == access && Names(trustee);
  }

  raw_ptr<const ACE_HEADER> header = nullptr;
  DWORD mask = 0;
  PSID sid = nullptr;
};

std::vector<AceView> ListEntries(PACL list) {
  std::vector<AceView> entries;
  if (!list) {
    return entries;
  }
  for (DWORD index = 0; index < list->AceCount; ++index) {
    void* raw = nullptr;
    if (!::GetAce(list, index, &raw)) {
      break;
    }
    AceView view;
    view.header = static_cast<const ACE_HEADER*>(raw);
    switch (view.header->AceType) {
      case ACCESS_ALLOWED_ACE_TYPE:
      case ACCESS_DENIED_ACE_TYPE:
      case SYSTEM_MANDATORY_LABEL_ACE_TYPE: {
        // The three kinds share one layout: header, mask, SID.
        auto* entry = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        view.mask = entry->Mask;
        view.sid = &entry->SidStart;
        break;
      }
      default:
        break;
    }
    entries.push_back(view);
  }
  return entries;
}

// The parts of a directory's descriptor an edit reads. The pointers live
// inside `descriptor`.
struct DirectorySecurity {
  std::unique_ptr<void, LocalFreeDeleter> descriptor;
  PSID owner = nullptr;
  PACL dacl = nullptr;
  PACL label = nullptr;
  bool dacl_protected = false;
};

DWORD ReadSecurity(const base::FilePath& directory, DirectorySecurity* out) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  const DWORD result = ::GetNamedSecurityInfoW(
      directory.value().c_str(), SE_FILE_OBJECT, kReadParts, &out->owner,
      nullptr, &out->dacl, &out->label, &descriptor);
  if (result != ERROR_SUCCESS) {
    return result;
  }
  out->descriptor.reset(descriptor);
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  if (!::GetSecurityDescriptorControl(descriptor, &control, &revision)) {
    return ::GetLastError();
  }
  out->dacl_protected = (control & SE_DACL_PROTECTED) != 0;
  return ERROR_SUCCESS;
}

// Writing a list back must not change whether the directory inherits from
// its parent.
SECURITY_INFORMATION DaclParts(const DirectorySecurity& security) {
  return DACL_SECURITY_INFORMATION |
         (security.dacl_protected ? PROTECTED_DACL_SECURITY_INFORMATION
                                  : UNPROTECTED_DACL_SECURITY_INFORMATION);
}

bool IsDeleteGuard(const AceView& entry, const base::win::Sid& everyone) {
  return entry.Is(ACCESS_DENIED_ACE_TYPE, kInheritToDirectories,
                  FILE_DELETE_CHILD, everyone.GetPSID());
}

// Any explicit deny naming the fence marker, whatever its mask: a grant
// rewrites it and a revoke takes it away.
bool IsFenceDeny(const AceView& entry, const base::win::Sid& marker) {
  return entry.is_explicit() &&
         entry.header->AceType == ACCESS_DENIED_ACE_TYPE &&
         entry.Names(marker.GetPSID());
}

const base::win::Sid& OwnerRightsSid() {
  static const base::NoDestructor<base::win::Sid> owner_rights(
      *base::win::Sid::FromSddlString(L"S-1-3-4"));
  return *owner_rights;
}

// The fence's own OWNER RIGHTS entry; one the person wrote with another mask
// or flags is left alone.
bool IsFenceOwnerRights(const AceView& entry) {
  return entry.is_explicit() &&
         entry.Is(ACCESS_ALLOWED_ACE_TYPE, kInheritToAll,
                  kOwnerRightsAccessMask, OwnerRightsSid().GetPSID());
}

bool HasLowLabel(PACL label, const base::win::Sid& low) {
  return std::ranges::any_of(ListEntries(label), [&](const AceView& entry) {
    return entry.Is(SYSTEM_MANDATORY_LABEL_ACE_TYPE, kInheritToAll,
                    SYSTEM_MANDATORY_LABEL_NO_WRITE_UP, low.GetPSID());
  });
}

GrantPresence PresenceIn(const DirectorySecurity& security,
                         const base::win::Sid& capability,
                         const base::win::Sid& everyone,
                         const base::win::Sid& low) {
  const base::win::Sid& marker = FenceMarkerSid();
  auto is_allow = [&](const AceView& entry) {
    return entry.Is(ACCESS_ALLOWED_ACE_TYPE, kInheritToAll,
                    kWriteGrantAccessMask, capability.GetPSID());
  };
  auto is_fence_deny = [&](const AceView& entry) {
    return entry.Is(ACCESS_DENIED_ACE_TYPE, kInheritToAll,
                    kFenceDenyAccessMask, marker.GetPSID());
  };
  GrantPresence presence;
  const std::vector<AceView> entries = ListEntries(security.dacl);
  for (const AceView& entry : entries) {
    if (is_allow(entry)) {
      presence.allow_entry = true;
    } else if (IsDeleteGuard(entry, everyone)) {
      presence.delete_guard = true;
    } else if (is_fence_deny(entry)) {
      presence.fence_deny = true;
    } else if (IsFenceOwnerRights(entry)) {
      presence.owner_rights = true;
    }
  }
  presence.fence_in_front =
      entries.size() >= 2 && is_allow(entries[0]) && is_fence_deny(entries[1]);
  presence.low_label = HasLowLabel(security.label, low);
  return presence;
}

struct NewEntry {
  BYTE type;
  BYTE flags;
  DWORD mask;
  PSID sid;
};

bool AppendNewEntry(PACL list, DWORD revision, const NewEntry& entry) {
  switch (entry.type) {
    case ACCESS_ALLOWED_ACE_TYPE:
      return ::AddAccessAllowedAceEx(list, revision, entry.flags, entry.mask,
                                     entry.sid) != FALSE;
    case ACCESS_DENIED_ACE_TYPE:
      return ::AddAccessDeniedAceEx(list, revision, entry.flags, entry.mask,
                                    entry.sid) != FALSE;
    case SYSTEM_MANDATORY_LABEL_ACE_TYPE:
      return ::AddMandatoryAce(list, revision, entry.flags, entry.mask,
                               entry.sid) != FALSE;
    default:
      return false;
  }
}

// A new access list: `leading`, then the entries of `current` that `keep`
// accepts in their order, with `after_explicit` placed behind the last
// explicit entry and ahead of the inherited ones. Entries are copied byte
// for byte, so nothing already on the directory is rewritten or merged.
// Returns an empty buffer on failure.
std::vector<uint8_t> BuildAccessList(
    PACL current,
    base::span<const NewEntry> leading,
    base::span<const NewEntry> after_explicit,
    base::FunctionRef<bool(const AceView&)> keep) {
  const std::vector<AceView> entries = ListEntries(current);
  std::vector<AceView> kept;
  size_t bytes = sizeof(ACL);
  for (const AceView& entry : entries) {
    if (keep(entry)) {
      kept.push_back(entry);
      bytes += entry.header->AceSize;
    }
  }
  for (const auto& group : {leading, after_explicit}) {
    for (const NewEntry& entry : group) {
      bytes += sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) +
               ::GetLengthSid(entry.sid);
    }
  }
  bytes = (bytes + 3) & ~size_t{3};
  if (bytes > kMaxAccessListBytes) {
    return {};
  }

  const DWORD revision =
      current ? std::max<DWORD>(current->AclRevision, ACL_REVISION)
              : ACL_REVISION;
  std::vector<uint8_t> buffer(bytes);
  PACL list = reinterpret_cast<PACL>(buffer.data());
  if (!::InitializeAcl(list, static_cast<DWORD>(bytes), revision)) {
    return {};
  }
  for (const NewEntry& entry : leading) {
    if (!AppendNewEntry(list, revision, entry)) {
      return {};
    }
  }
  bool placed = after_explicit.empty();
  auto place = [&]() {
    placed = true;
    return std::ranges::all_of(after_explicit, [&](const NewEntry& entry) {
      return AppendNewEntry(list, revision, entry);
    });
  };
  for (const AceView& entry : kept) {
    if (!placed && !entry.is_explicit() && !place()) {
      return {};
    }
    if (!::AddAce(list, revision, MAXDWORD,
                  const_cast<ACE_HEADER*>(entry.header.get()),
                  entry.header->AceSize)) {
      return {};
    }
  }
  if (!placed && !place()) {
    return {};
  }
  return buffer;
}

PACL AsList(std::vector<uint8_t>& buffer) {
  return reinterpret_cast<PACL>(buffer.data());
}

bool KeepAll(const AceView&) {
  return true;
}

GrantOutcome Failure(GrantStatus status, DWORD error) {
  GrantOutcome outcome;
  outcome.status = status;
  outcome.win32_error = error;
  return outcome;
}

struct TreeWalk {
  std::wstring folded_root;
  raw_ptr<const GrantProgressCallback> progress = nullptr;
  raw_ptr<GrantOutcome> outcome = nullptr;
  raw_ptr<const base::RepeatingCallback<bool()>> cancelled = nullptr;
  bool cancel_requested = false;
  bool root_seen = false;
  bool root_updated = false;
  DWORD first_error = ERROR_SUCCESS;
};

void CALLBACK OnTreeObject(LPWSTR name,
                           DWORD status,
                           PPROG_INVOKE_SETTING invoke_setting,
                           PVOID context,
                           BOOL security_set) {
  // An object may also be announced before it is written; only the report
  // that it was written, or that it failed, counts.
  if (!security_set && status == ERROR_SUCCESS) {
    return;
  }
  TreeWalk* walk = static_cast<TreeWalk*>(context);
  const base::FilePath object{std::wstring_view(name)};
  GrantOutcome& outcome = *walk->outcome;
  ++outcome.objects_visited;
  if (!walk->root_seen &&
      object.value().size() == walk->folded_root.size() &&
      FoldGrantPath(object) == walk->folded_root) {
    walk->root_seen = true;
    walk->root_updated = status == ERROR_SUCCESS;
  }
  if (status != ERROR_SUCCESS) {
    ++outcome.objects_failed;
    if (walk->first_error == ERROR_SUCCESS) {
      walk->first_error = status;
    }
    if (outcome.failed_objects.size() < kMaxListedGrantFailures) {
      outcome.failed_objects.push_back({object, status});
    }
  }
  if (*walk->progress) {
    walk->progress->Run(object, status);
  }
  if (*walk->cancelled && walk->cancelled->Run()) {
    walk->cancel_requested = true;
    *invoke_setting = ProgressCancelOperation;
  }
}

// Writes the given parts on `directory` and lets every object below pick up
// what it inherits. Fills the counters and the status of `outcome`.
void ApplyToTree(const base::FilePath& directory,
                 SECURITY_INFORMATION parts,
                 PACL dacl,
                 PACL label,
                 const GrantOptions& options,
                 GrantOutcome* outcome) {
  TreeWalk walk;
  walk.folded_root = FoldGrantPath(directory);
  walk.progress = &options.progress;
  walk.cancelled = &options.cancelled;
  walk.outcome = outcome;
  std::wstring name = directory.value();
  const DWORD result = ::TreeSetNamedSecurityInfoW(
      name.data(), SE_FILE_OBJECT, parts, nullptr, nullptr, dacl, label,
      TREE_SEC_INFO_SET, &OnTreeObject, ProgressInvokeEveryObject, &walk);
  const bool root_updated =
      walk.root_seen ? walk.root_updated : result == ERROR_SUCCESS;
  outcome->wrote = root_updated;
  if (walk.cancel_requested) {
    outcome->status = GrantStatus::kCancelled;
    outcome->win32_error = ERROR_CANCELLED;
    return;
  }
  if (result == ERROR_SUCCESS && outcome->objects_failed == 0) {
    outcome->status = GrantStatus::kOk;
    return;
  }
  outcome->win32_error = result != ERROR_SUCCESS ? result : walk.first_error;
  outcome->status = root_updated && outcome->objects_failed > 0
                        ? GrantStatus::kPartiallyApplied
                        : GrantStatus::kApplyFailed;
}

// ERROR_SUCCESS when the caller may change both the access list and the
// label of `directory`.
DWORD ProbeDescriptorWriteAccess(const base::FilePath& directory) {
  base::win::ScopedHandle handle(::CreateFileW(
      directory.value().c_str(), READ_CONTROL | WRITE_DAC | WRITE_OWNER,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  return handle.is_valid() ? ERROR_SUCCESS : ::GetLastError();
}

// True when the process user, or a group of its token that may own
// objects, owns the directory.
bool CallerOwns(const DirectorySecurity& security) {
  std::optional<base::win::AccessToken> token =
      base::win::AccessToken::FromCurrentProcess();
  if (!token || !security.owner) {
    return false;
  }
  if (token->User().Equal(security.owner)) {
    return true;
  }
  return std::ranges::any_of(
      token->Groups(), [&](const base::win::AccessToken::Group& group) {
        return group.IsEnabled() &&
               (group.GetAttributes() & SE_GROUP_OWNER) != 0 &&
               group.GetSid().Equal(security.owner);
      });
}

// Gives the owner an inheritable full-control entry, provided the caller is
// that owner, and carries it down the tree. An owner may always rewrite the
// access list, which is what makes this possible without any right the
// label needs.
GrantStatus GiveOwnerFullControl(const base::FilePath& directory,
                                 const DirectorySecurity& security,
                                 const GrantOptions& options,
                                 DWORD* error) {
  *error = ERROR_ACCESS_DENIED;
  if (!CallerOwns(security)) {
    return GrantStatus::kOwnerRightsMissing;
  }
  const NewEntry owner_entry = {ACCESS_ALLOWED_ACE_TYPE, kInheritToAll,
                                FILE_ALL_ACCESS, security.owner};
  if (std::ranges::any_of(ListEntries(security.dacl), [&](const AceView& e) {
        return e.is_explicit() &&
               e.Is(owner_entry.type, owner_entry.flags, owner_entry.mask,
                    owner_entry.sid);
      })) {
    // The entry is there and the label still cannot be set: something else
    // (a deny, an owner-rights entry) withholds the right.
    return GrantStatus::kOwnerRightsMissing;
  }
  std::vector<uint8_t> dacl = BuildAccessList(
      security.dacl, {}, base::span_from_ref(owner_entry), &KeepAll);
  if (dacl.empty()) {
    *error = ERROR_INVALID_ACL;
    return GrantStatus::kOwnerRepairFailed;
  }
  // Objects below that refuse the entry are reported by the grant's own
  // walk that follows.
  GrantOutcome walked;
  ApplyToTree(directory, DaclParts(security), AsList(dacl), nullptr, options,
              &walked);
  if (walked.status == GrantStatus::kCancelled) {
    *error = ERROR_CANCELLED;
    return GrantStatus::kCancelled;
  }
  if (!walked.wrote) {
    *error = walked.win32_error;
    return GrantStatus::kOwnerRepairFailed;
  }
  *error = ERROR_SUCCESS;
  return GrantStatus::kOk;
}

// Gives the owner full control and reads the descriptor again into
// `security`. kReadFailed means the entry was added but the read failed.
GrantStatus RepairAndReread(const base::FilePath& directory,
                            DirectorySecurity* security,
                            const GrantOptions& options,
                            DWORD* error) {
  const GrantStatus repaired =
      GiveOwnerFullControl(directory, *security, options, error);
  if (repaired != GrantStatus::kOk) {
    return repaired;
  }
  *security = DirectorySecurity();
  *error = ReadSecurity(directory, security);
  if (*error == ERROR_SUCCESS && !security->dacl) {
    *error = ERROR_INVALID_ACL;
  }
  return *error == ERROR_SUCCESS ? GrantStatus::kOk : GrantStatus::kReadFailed;
}

bool DeniedBelowRoot(const GrantOutcome& outcome) {
  if (outcome.status != GrantStatus::kPartiallyApplied) {
    return false;
  }
  return outcome.win32_error == ERROR_ACCESS_DENIED ||
         std::ranges::any_of(outcome.failed_objects,
                             [](const GrantFailedObject& failed) {
                               return failed.error == ERROR_ACCESS_DENIED;
                             });
}

// Takes the label off `directory` alone, nothing below it, so that the
// directory no longer counts as granted.
void ClearRootLabelOnly(const base::FilePath& directory) {
  ACL empty = {};
  SECURITY_DESCRIPTOR descriptor = {};
  if (!::InitializeAcl(&empty, sizeof(empty), ACL_REVISION) ||
      !::InitializeSecurityDescriptor(&descriptor,
                                      SECURITY_DESCRIPTOR_REVISION) ||
      !::SetSecurityDescriptorSacl(&descriptor, TRUE, &empty, FALSE)) {
    return;
  }
  ::SetFileSecurityW(directory.value().c_str(), LABEL_SECURITY_INFORMATION,
                     &descriptor);
}

// The descriptor edit itself: the entries of `options.shape` and the label,
// merged into `security` and written down the tree.
GrantOutcome ApplyGrant(const base::FilePath& directory,
                        const DirectorySecurity& security,
                        const base::win::Sid& capability,
                        const base::win::Sid& everyone,
                        const base::win::Sid& low,
                        const GrantOptions& options) {
  const base::win::Sid& marker = FenceMarkerSid();
  const NewEntry guard = {ACCESS_DENIED_ACE_TYPE, kInheritToDirectories,
                          FILE_DELETE_CHILD, everyone.GetPSID()};
  const NewEntry allow = {ACCESS_ALLOWED_ACE_TYPE, kInheritToAll,
                          kWriteGrantAccessMask, capability.GetPSID()};
  const NewEntry fence_deny = {ACCESS_DENIED_ACE_TYPE, kInheritToAll,
                               kFenceDenyAccessMask, marker.GetPSID()};
  const NewEntry owner_rights = {ACCESS_ALLOWED_ACE_TYPE, kInheritToAll,
                                 kOwnerRightsAccessMask,
                                 OwnerRightsSid().GetPSID()};
  const NewEntry low_label = {SYSTEM_MANDATORY_LABEL_ACE_TYPE, kInheritToAll,
                              SYSTEM_MANDATORY_LABEL_NO_WRITE_UP,
                              low.GetPSID()};
  // Every entry is written afresh, so an older entry of either shape, or one
  // a tool moved, does not linger beside the new one.
  auto keep = [&](const AceView& entry) {
    if (!entry.is_explicit()) {
      return true;
    }
    return !entry.Names(capability.GetPSID()) &&
           !IsDeleteGuard(entry, everyone) && !IsFenceDeny(entry, marker) &&
           !IsFenceOwnerRights(entry);
  };
  // Security: the fence is decided by order, so its entries go before
  // anything else on the list; this list is not canonical on purpose.
  const NewEntry fence_front[] = {allow, fence_deny, owner_rights, guard};
  std::vector<uint8_t> dacl =
      options.shape == GrantShape::kFence
          ? BuildAccessList(security.dacl, fence_front, {}, keep)
          : BuildAccessList(security.dacl, base::span_from_ref(guard),
                            base::span_from_ref(allow), keep);
  std::vector<uint8_t> label =
      BuildAccessList(nullptr, base::span_from_ref(low_label), {}, &KeepAll);
  GrantOutcome outcome;
  if (dacl.empty() || label.empty()) {
    outcome.status = GrantStatus::kApplyFailed;
    outcome.win32_error = ERROR_INVALID_ACL;
    return outcome;
  }
  ApplyToTree(directory, DaclParts(security) | LABEL_SECURITY_INFORMATION,
              AsList(dacl), AsList(label), options, &outcome);
  return outcome;
}

// The revoke itself, for a caller that holds the directory's lock.
GrantOutcome RevokeHoldingLock(const base::FilePath& directory,
                               const base::win::Sid& capability,
                               const base::win::Sid& everyone,
                               const base::win::Sid& low,
                               const GrantOptions& options) {
  DirectorySecurity security;
  const DWORD error = ReadSecurity(directory, &security);
  if (error != ERROR_SUCCESS) {
    return Failure(GrantStatus::kReadFailed, error);
  }

  bool has_capability = false;
  bool other_capability = false;
  for (const AceView& entry : ListEntries(security.dacl)) {
    if (!entry.is_explicit() || !entry.sid) {
      continue;
    }
    if (entry.Names(capability.GetPSID())) {
      has_capability = true;
    } else if (entry.header->AceType == ACCESS_ALLOWED_ACE_TYPE &&
               IsWriteCapabilitySid(entry.sid)) {
      other_capability = true;
    }
  }
  if (!has_capability) {
    return GrantOutcome();
  }

  // The guard, the fence's deny and the label serve every capability on the
  // directory; they leave with the last one.
  const bool drop_shared = !other_capability;
  const base::win::Sid& marker = FenceMarkerSid();
  auto keep = [&](const AceView& entry) {
    if (!entry.is_explicit()) {
      return true;
    }
    if (entry.Names(capability.GetPSID())) {
      return false;
    }
    return !(drop_shared &&
             (IsDeleteGuard(entry, everyone) || IsFenceDeny(entry, marker) ||
              IsFenceOwnerRights(entry)));
  };
  std::vector<uint8_t> dacl = BuildAccessList(security.dacl, {}, {}, keep);
  std::vector<uint8_t> no_label = BuildAccessList(nullptr, {}, {}, &KeepAll);
  if (dacl.empty() || no_label.empty()) {
    return Failure(GrantStatus::kApplyFailed, ERROR_INVALID_ACL);
  }
  const bool clear_label = drop_shared && HasLowLabel(security.label, low);
  GrantOutcome outcome;
  ApplyToTree(directory,
              DaclParts(security) |
                  (clear_label ? LABEL_SECURITY_INFORMATION : 0),
              AsList(dacl), clear_label ? AsList(no_label) : nullptr, options,
              &outcome);
  return outcome;
}

}  // namespace

GrantOutcome::GrantOutcome() = default;
GrantOutcome::GrantOutcome(GrantOutcome&&) = default;
GrantOutcome& GrantOutcome::operator=(GrantOutcome&&) = default;
GrantOutcome::~GrantOutcome() = default;

GrantOptions::GrantOptions() = default;
GrantOptions::GrantOptions(const GrantOptions&) = default;
GrantOptions& GrantOptions::operator=(const GrantOptions&) = default;
GrantOptions::~GrantOptions() = default;

GrantOutcome GrantWriteCapability(const base::FilePath& directory,
                                  const base::win::Sid& capability,
                                  const GrantOptions& options) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  if (!base::DirectoryExists(directory)) {
    return Failure(GrantStatus::kNotADirectory, ERROR_DIRECTORY);
  }
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> lock = GrantPathLock::Acquire(
      options.lock_dir, directory, options.lock_timeout, &error);
  if (!lock) {
    return Failure(GrantStatus::kLockUnavailable, error);
  }

  const base::win::Sid everyone(base::win::WellKnownSid::kWorld);
  const base::win::Sid low =
      base::win::Sid::FromIntegrityLevel(SECURITY_MANDATORY_LOW_RID);
  DirectorySecurity security;
  error = ReadSecurity(directory, &security);
  if (error != ERROR_SUCCESS) {
    return Failure(GrantStatus::kReadFailed, error);
  }
  // A missing list means "everyone, everything". Adding entries to it would
  // turn that into "only these entries".
  if (!security.dacl) {
    return Failure(GrantStatus::kUnsupportedDescriptor, ERROR_INVALID_ACL);
  }
  // Rewriting an unchanged descriptor still walks the whole tree.
  if (PresenceIn(security, capability, everyone, low)
          .CompleteFor(options.shape)) {
    return GrantOutcome();
  }

  bool owner_entry_added = false;
  error = ProbeDescriptorWriteAccess(directory);
  if (error == ERROR_ACCESS_DENIED) {
    const GrantStatus repaired =
        RepairAndReread(directory, &security, options, &error);
    if (repaired != GrantStatus::kOk) {
      GrantOutcome failed = Failure(repaired, error);
      failed.owner_entry_added = repaired == GrantStatus::kReadFailed ||
                                 repaired == GrantStatus::kCancelled;
      return failed;
    }
    owner_entry_added = true;
  } else if (error != ERROR_SUCCESS) {
    return Failure(GrantStatus::kReadFailed, error);
  }

  GrantOutcome outcome =
      ApplyGrant(directory, security, capability, everyone, low, options);
  // The root allowed the label, but objects below it did not: they inherit
  // from the root what the owner is given there.
  if (!owner_entry_added && DeniedBelowRoot(outcome)) {
    DirectorySecurity current;
    DWORD retry_error = ReadSecurity(directory, &current);
    if (retry_error == ERROR_SUCCESS && current.dacl) {
      const GrantStatus repaired =
          RepairAndReread(directory, &current, options, &retry_error);
      // A failed read after the repair still leaves the entry in place.
      owner_entry_added = repaired == GrantStatus::kOk ||
                          repaired == GrantStatus::kReadFailed ||
                          repaired == GrantStatus::kCancelled;
      if (repaired == GrantStatus::kOk) {
        outcome =
            ApplyGrant(directory, current, capability, everyone, low, options);
      } else if (repaired == GrantStatus::kCancelled) {
        outcome.status = GrantStatus::kCancelled;
        outcome.win32_error = ERROR_CANCELLED;
      }
    }
  }
  // A stopped walk has opened part of the tree. That part is closed again,
  // without asking `cancelled`, so nothing stays open below a directory that
  // does not count as granted.
  if (outcome.status == GrantStatus::kCancelled) {
    GrantOptions undo = options;
    undo.cancelled.Reset();
    const GrantOutcome undone =
        RevokeHoldingLock(directory, capability, everyone, low, undo);
    if (undone.status != GrantStatus::kOk &&
        undone.status != GrantStatus::kPartiallyApplied) {
      ClearRootLabelOnly(directory);
    }
  }
  outcome.owner_entry_added = owner_entry_added;
  return outcome;
}

void ClearGrantRootLabel(const base::FilePath& directory) {
  ClearRootLabelOnly(directory);
}

GrantOutcome RevokeWriteCapability(const base::FilePath& directory,
                                   const base::win::Sid& capability,
                                   const GrantOptions& options) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  if (!base::DirectoryExists(directory)) {
    return Failure(GrantStatus::kNotADirectory, ERROR_DIRECTORY);
  }
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> lock = GrantPathLock::Acquire(
      options.lock_dir, directory, options.lock_timeout, &error);
  if (!lock) {
    return Failure(GrantStatus::kLockUnavailable, error);
  }

  const base::win::Sid everyone(base::win::WellKnownSid::kWorld);
  const base::win::Sid low =
      base::win::Sid::FromIntegrityLevel(SECURITY_MANDATORY_LOW_RID);
  return RevokeHoldingLock(directory, capability, everyone, low, options);
}

GrantOutcome SetFenceMarkerDeny(const base::FilePath& directory,
                                bool present,
                                const GrantOptions& options) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  if (!base::DirectoryExists(directory)) {
    return Failure(GrantStatus::kNotADirectory, ERROR_DIRECTORY);
  }
  DWORD error = ERROR_SUCCESS;
  std::optional<GrantPathLock> lock = GrantPathLock::Acquire(
      options.lock_dir, directory, options.lock_timeout, &error);
  if (!lock) {
    return Failure(GrantStatus::kLockUnavailable, error);
  }
  DirectorySecurity security;
  error = ReadSecurity(directory, &security);
  if (error != ERROR_SUCCESS) {
    return Failure(GrantStatus::kReadFailed, error);
  }
  if (!security.dacl) {
    return Failure(GrantStatus::kUnsupportedDescriptor, ERROR_INVALID_ACL);
  }
  const base::win::Sid& marker = FenceMarkerSid();
  const std::vector<AceView> entries = ListEntries(security.dacl);
  const bool in_front =
      entries.size() >= 2 &&
      entries[0].Is(ACCESS_DENIED_ACE_TYPE, kInheritToAll,
                    kFenceDenyAccessMask, marker.GetPSID()) &&
      IsFenceOwnerRights(entries[1]);
  const bool any = std::ranges::any_of(entries, [&](const AceView& entry) {
    return IsFenceDeny(entry, marker) || IsFenceOwnerRights(entry);
  });
  if (present ? in_front : !any) {
    return GrantOutcome();
  }
  const NewEntry front[] = {
      {ACCESS_DENIED_ACE_TYPE, kInheritToAll, kFenceDenyAccessMask,
       marker.GetPSID()},
      {ACCESS_ALLOWED_ACE_TYPE, kInheritToAll, kOwnerRightsAccessMask,
       OwnerRightsSid().GetPSID()}};
  auto keep = [&](const AceView& entry) {
    return !IsFenceDeny(entry, marker) && !IsFenceOwnerRights(entry);
  };
  std::vector<uint8_t> dacl = BuildAccessList(
      security.dacl,
      present ? base::span<const NewEntry>(front) : base::span<const NewEntry>(),
      {}, keep);
  if (dacl.empty()) {
    return Failure(GrantStatus::kApplyFailed, ERROR_INVALID_ACL);
  }
  GrantOutcome outcome;
  ApplyToTree(directory, DaclParts(security), AsList(dacl), nullptr, options,
              &outcome);
  return outcome;
}

bool HasFenceMarkerDeny(const base::FilePath& directory) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  DirectorySecurity security;
  if (ReadSecurity(directory, &security) != ERROR_SUCCESS) {
    return false;
  }
  const base::win::Sid& marker = FenceMarkerSid();
  return std::ranges::any_of(
      ListEntries(security.dacl),
      [&](const AceView& entry) { return IsFenceDeny(entry, marker); });
}

std::optional<GrantPresence> ReadGrantPresence(
    const base::FilePath& directory,
    const base::win::Sid& capability) {
  base::ScopedBlockingCall blocking(FROM_HERE, base::BlockingType::MAY_BLOCK);
  DirectorySecurity security;
  if (ReadSecurity(directory, &security) != ERROR_SUCCESS) {
    return std::nullopt;
  }
  const base::win::Sid everyone(base::win::WellKnownSid::kWorld);
  const base::win::Sid low =
      base::win::Sid::FromIntegrityLevel(SECURITY_MANDATORY_LOW_RID);
  return PresenceIn(security, capability, everyone, low);
}

}  // namespace nexus
