#ifndef CUSTOM_BROWSER_BROWSER_NEXUS_API_FS_NEXUS_FS_HOST_H_
#define CUSTOM_BROWSER_BROWSER_NEXUS_API_FS_NEXUS_FS_HOST_H_

#include <stdint.h>

#include <optional>
#include <string>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_path.h"
#include "base/memory/ref_counted.h"
#include "base/values.h"
#include "custom_browser/browser/nexus/api/shell/host_shell.h"
#include "mojo/public/cpp/base/big_buffer.h"

// Atomic (temp-file + replace) writes for `fs.writeFile({atomic: true})`.
// Off (0) over an antivirus false positive on the unsigned installer; a 0
// build accepts and ignores `atomic`, so a crash mid-write can tear a
// session's `meta.json`.
#define NEXUS_FS_ATOMIC_WRITE 0

namespace nexus {

// Synchronous filesystem helper for NexusFsBridgeAdapter: blocking I/O on the
// calling thread (base::ThreadPool, MayBlock), typed results, no callbacks.
// Refcounted so an in-flight worker outlives a torn-down adapter; immutable
// after construction. The ctor posts one CreateDirectory(cwd) task.
class NexusFsHost : public base::RefCountedThreadSafe<NexusFsHost> {
 public:
  // ---- Result structs ----------------------------------------------------
  // One per method. `success`/`error` are uniform; the per-method payload
  // (json, data, etc.) sits alongside. Move-only when they hold
  // BigBuffers; copyable otherwise. Keeping them as plain aggregates
  // avoids needing out-of-line ctor/dtor.

  struct StatResult {
    bool success = false;
    std::string json;
    std::string error;
  };

  struct ReaddirResult {
    bool success = false;
    std::string json;
    std::string error;
  };

  struct ReadResult {
    bool success = false;
    std::optional<mojo_base::BigBuffer> data;
    std::string error;
    // On failure, the bare code of the cause (`ENOENT`, `EACCES`, `EBUSY`,
    // `ENOTDIR`, `EIO`, `EUNKNOWN`); empty when the producer set none.
    std::string error_code;

    // BigBuffer is move-only.
    ReadResult();
    ReadResult(ReadResult&&) noexcept;
    ReadResult& operator=(ReadResult&&) noexcept;
    ReadResult(const ReadResult&) = delete;
    ReadResult& operator=(const ReadResult&) = delete;
    ~ReadResult();
  };

  struct ReadRangeResult {
    bool success = false;
    std::optional<mojo_base::BigBuffer> data;
    uint32_t bytes_read = 0;
    std::string error;

    ReadRangeResult();
    ReadRangeResult(ReadRangeResult&&) noexcept;
    ReadRangeResult& operator=(ReadRangeResult&&) noexcept;
    ReadRangeResult(const ReadRangeResult&) = delete;
    ReadRangeResult& operator=(const ReadRangeResult&) = delete;
    ~ReadRangeResult();
  };

  // ---- Batched results ---------------------------------------------------
  //
  // These three carry `base::ListValue` rather than a JSON string. The
  // single-path methods above hand back a string that the adapter
  // immediately re-parses (RespondJson) — free at one row, wasteful at the
  // ~2000 rows a session-store scan produces. base::Value is move-only, so
  // each struct needs the same out-of-line ctor/move/dtor treatment as
  // ReadResult.

  struct StatBatchResult {
    // `success` is whole-call only; a path that cannot be stat'd is a row
    // with a null `stat`, not a failure.
    bool success = false;
    base::ListValue rows;  // [{path, stat: {...}|null}, ...]
    std::string error;

    StatBatchResult();
    StatBatchResult(StatBatchResult&&) noexcept;
    StatBatchResult& operator=(StatBatchResult&&) noexcept;
    StatBatchResult(const StatBatchResult&) = delete;
    StatBatchResult& operator=(const StatBatchResult&) = delete;
    ~StatBatchResult();
  };

  struct ReaddirTreeResult {
    bool success = false;
    base::ListValue entries;  // [{path, isDirectory, size, mtimeMs?}, ...]
    bool truncated = false;
    std::string root;
    std::string error;

    ReaddirTreeResult();
    ReaddirTreeResult(ReaddirTreeResult&&) noexcept;
    ReaddirTreeResult& operator=(ReaddirTreeResult&&) noexcept;
    ReaddirTreeResult(const ReaddirTreeResult&) = delete;
    ReaddirTreeResult& operator=(const ReaddirTreeResult&) = delete;
    ~ReaddirTreeResult();
  };

  // One requested read. `length == 0` means "to end of file" from `offset`.
  struct ReadBatchItem {
    std::string path;
    uint64_t offset = 0;
    uint32_t length = 0;
  };

  struct ReadBatchResult {
    bool success = false;
    // One entry per requested item, in request order, each echoing its
    // `path` and indexing into `data`:
    //   {path, ok, byteOffset, byteLength, error?}
    base::ListValue entries;
    std::optional<mojo_base::BigBuffer> data;  // all items concatenated
    bool truncated = false;                    // byte budget stopped the loop
    std::string error;

    ReadBatchResult();
    ReadBatchResult(ReadBatchResult&&) noexcept;
    ReadBatchResult& operator=(ReadBatchResult&&) noexcept;
    ReadBatchResult(const ReadBatchResult&) = delete;
    ReadBatchResult& operator=(const ReadBatchResult&) = delete;
    ~ReadBatchResult();
  };

  struct SimpleResult {
    bool success = false;
    std::string error;
    // The bridge error code when it is not the generic FS_ERROR — set only
    // for a failure the guest must tell apart by code, not by message
    // (PRECONDITION_FAILED from WriteFileIfMatch).
    std::string error_code;
  };

  // `fs.writeFile({ifMatch})`: the stat the caller last saw. The write
  // goes ahead only while the file still has exactly this size and an mtime
  // within kIfMatchMtimeToleranceMs of it.
  struct WriteIfMatch {
    double mtime_ms = 0;
    double size = 0;
  };
  static constexpr double kIfMatchMtimeToleranceMs = 1.0;
  static constexpr char kPreconditionFailedCode[] = "PRECONDITION_FAILED";

  struct WriteIfMatchResult {
    bool success = false;
    std::string error;
    std::string error_code;
    // The file's stat after the write, for the caller's next ifMatch.
    double mtime_ms = 0;
    double size = 0;
  };

  struct ReadlinkResult {
    bool success = false;
    // POSIX: the link's raw target (relative targets stay relative).
    // Windows: the fully resolved final path (GetFinalPathNameByHandle) —
    // the raw reparse data is not read.
    std::string target;
    std::string error;
  };

  struct ChmodResult {
    bool success = false;
    // False on Windows, where POSIX modes do not exist and chmod is a no-op
    // on an existing path.
    bool applied = false;
    std::string error;
  };

  struct ExistsResult {
    bool success = false;
    bool exists = false;
    std::string error;
  };

  struct RealpathResult {
    bool success = false;
    // Canonical (symlink-resolved on POSIX, normalized on Windows — or
    // link-resolved everywhere with `resolve_links`) path, UTF-8 encoded.
    // Empty when `success` is false.
    std::string path;
    std::string error;
  };

  // Host-process platform identifiers. All three fields are intentionally
  // simple strings — the guest just renders them verbatim into the
  // `# Environment` block of its system prompt. Empty fields mean
  // "unknown"; the guest drops the corresponding line from the prompt
  // rather than guessing.
  struct SystemInfoResult {
    // 'win32' | 'darwin' | 'linux', matching Node's process.platform
    // strings, the values the guest's `Platform:` line reports
    // (`win32`, `darwin`, `linux`).
    std::string platform;
    // Human-readable OS version, e.g. "Windows 11 Pro 10.0.26200" /
    // "macOS 14.4 23E214" / "Linux 6.6.4".
    std::string os_version;
    // Interpreter name only, no path: the shell the model's shell tool
    // runs (host_shell.h ChooseReportedShellName). Empty when unknown.
    std::string shell;
    // The PowerShell the PowerShell tool runs: "pwsh" or "powershell"
    // (host_shell.h ChoosePowerShellName). Empty when none, or off Windows.
    std::string powershell;
  };

  // `fs.paths`: well-known per-user directories, absolute and UTF-8. An
  // empty field means it could not be resolved on this host.
  struct PathsResult {
    PathsResult();
    PathsResult(const PathsResult&);
    PathsResult& operator=(const PathsResult&);
    ~PathsResult();

    std::string home;
    std::string temp;
    // Roaming app data / Application Support / $XDG_CONFIG_HOME.
    std::string app_data;
    // Local app data / ~/Library/Caches / $XDG_CACHE_HOME.
    std::string cache;
  };

  // ----------------------------------------------------------------------

  explicit NexusFsHost(const base::FilePath& cwd);

  NexusFsHost(const NexusFsHost&) = delete;
  NexusFsHost& operator=(const NexusFsHost&) = delete;

  // The cwd is set once at construction; reading it is thread-safe and
  // non-blocking, so this is the only method callable from UI.
  std::string Cwd() const;

  // Returns the OS user's home directory (HOME on POSIX / USERPROFILE on
  // Windows), as resolved by base::PathService::Get(base::DIR_HOME).
  // Used by the WebUI bridge so per-user settings (e.g. feature toggles)
  // carry across browser profiles + projects — anchored to the OS user,
  // not the chromium profile's user-data-dir. Empty string when no home
  // dir is discoverable (very rare; some service-account setups).
  // Resolved via PathService so the chromium test harness can override
  // it through ScopedPathOverride for test isolation.
  std::string UserHome() const;

  // The remaining methods are blocking. Caller MUST be on a thread that
  // allows base::MayBlock().
  StatResult Stat(const std::string& path) const;
  ReaddirResult Readdir(const std::string& path) const;

  // Stat every path in one pass. Rows are 1:1 with `paths` and in the
  // same order (duplicates preserved), each echoing the REQUEST string —
  // not the resolved path — so callers can key results by what they asked
  // for. An unreadable path yields `stat: null` rather than aborting.
  StatBatchResult StatBatch(const std::vector<std::string>& paths) const;

  // Breadth-first listing of `path`, descending at most `max_depth` levels
  // and emitting at most `max_entries` rows. Directories AT the depth cap
  // are LISTED but not descended — that cap is what keeps a session-store
  // scan from walking every per-session tool-details/ file. Row paths are
  // root-relative and '/'-separated on every platform (a wire contract the
  // guest splits on). Callers are expected to have clamped both bounds.
  ReaddirTreeResult ReaddirTree(const std::string& path,
                                int32_t max_depth,
                                int32_t max_entries) const;

  // Read every item into ONE concatenated buffer, with an index describing
  // each item's slice. A response can carry only a single buffer, so this
  // is how a batched read is expressible at all. Items that fail are
  // marked `ok:false` and skipped; they do not abort the batch. When the
  // byte budget is exhausted the remaining items are marked failed and
  // `truncated` is set — a partial answer beats none for a sidebar.
  ReadBatchResult ReadBatch(const std::vector<ReadBatchItem>& items,
                            size_t max_total_bytes,
                            size_t max_item_bytes) const;
  ReadResult ReadFile(const std::string& path) const;
  ReadRangeResult ReadRange(const std::string& path,
                            uint64_t offset,
                            uint32_t length) const;
  // `atomic`: write via a temp file that then replaces `path`
  // (base::ImportantFileWriter::WriteFileAtomically), so a crash mid-write
  // never leaves a partially written target. The default is the in-place
  // base::WriteFile — unchanged behaviour for every caller that does not ask.
  SimpleResult WriteFile(const std::string& path,
                         mojo_base::BigBuffer content,
                         bool atomic = false) const;
  SimpleResult AppendFile(const std::string& path,
                          mojo_base::BigBuffer data) const;
  // Compare-and-swap write: refuses with kPreconditionFailedCode when the
  // file is missing or its size / mtime no longer match `if_match`, then
  // writes like WriteFile. Best effort against OTHER processes (stat and
  // write are two syscalls); exact against writers that also use it, since
  // each sees the stat the previous one returned.
  WriteIfMatchResult WriteFileIfMatch(const std::string& path,
                                      mojo_base::BigBuffer content,
                                      bool atomic,
                                      const WriteIfMatch& if_match) const;
  // Copy a file (not a directory). `overwrite` false refuses an existing
  // destination with "EEXIST: …".
  SimpleResult CopyFile(const std::string& src,
                        const std::string& dst,
                        bool overwrite) const;
  // Create a symbolic link at `path` pointing to `target` (used verbatim, so
  // a relative target is relative to the link's directory). Windows needs
  // Developer Mode or elevation; without it the error is "EPERM: …".
  SimpleResult Symlink(const std::string& target,
                       const std::string& path) const;
  ReadlinkResult Readlink(const std::string& path) const;
  // POSIX permission bits (mode & 07777). A no-op on Windows (applied=false).
  ChmodResult Chmod(const std::string& path, int32_t mode) const;
  SimpleResult Mkdir(const std::string& path) const;
  // Rename/move a file or directory via base::Move — a true rename on the
  // same volume (atomic, O(1), carries whole directory trees), an internal
  // copy+delete only across volumes. NEVER overwrites: an existing
  // destination fails with the exact string "Destination already exists",
  // and a missing source with "Source does not exist" — the JS guest maps
  // these strings to AlreadyExistsError / NotFoundError (see
  // BrowserFsOperations.rename), so they are wire contract, not prose.
  SimpleResult Rename(const std::string& old_path,
                      const std::string& new_path) const;
  SimpleResult Rm(const std::string& path, bool recursive, bool force) const;
  SimpleResult Unlink(const std::string& path) const;
  ExistsResult Exists(const std::string& path) const;
  // Resolve `path` to its canonical absolute form. `resolve_links` also follows
  // junctions, symlinks and mapped / subst drives on Windows, for containment
  // checks; a missing path resolves its deepest existing ancestor, and on
  // failure the default form is returned. The default feeds the session cwd and
  // storage identity, which must not move for a project opened via a junction.
  RealpathResult Realpath(const std::string& path, bool resolve_links) const;

  // Snapshot host-process platform info — `base::SysInfo` reads on the
  // current thread, so callers must allow base::MayBlock() like the
  // other methods in this class.
  SystemInfoResult SystemInfo() const;
  // The same, for a caller that has already resolved the shells.
  SystemInfoResult SystemInfoFor(const HostShellAvailability& shells) const;

  // Blocking (PathService may touch the disk); MayBlock like the rest.
  PathsResult Paths() const;

 private:
  friend class base::RefCountedThreadSafe<NexusFsHost>;
  ~NexusFsHost();

  base::FilePath cwd_;
};

// Map a base::File::Error to the discriminated, Node-style wire message — the
// single producer of that taxonomy (the guest keys on the leading code).
// Unmapped errors emit the raw enum value, never chromium-versioned tokens.
std::string FsFailureMessage(base::File::Error error);

// Contract: the host path a guest-supplied `path` names. An absolute path is
// returned as given and a relative one is appended to `cwd`.
// Security: a path that starts with a separator and is not absolute (a rooted
// path with no drive, where folders carry drive letters) names nothing: the
// result is empty, never a path under `cwd`. Callers must not hand the empty
// path to an API that reads it as the process directory or as success. (F-21)
base::FilePath ResolveHostPath(const base::FilePath& cwd,
                               const std::string& path);

// The bare code that leads FsFailureMessage(error): `ENOENT`, `EACCES`,
// `EBUSY`, `ENOTDIR`, `EIO` or `EUNKNOWN`.
std::string FsFailureCode(base::File::Error error);

}  // namespace nexus

#endif  // CUSTOM_BROWSER_BROWSER_NEXUS_API_FS_NEXUS_FS_HOST_H_
