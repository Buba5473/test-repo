// gptgen — CLI / platform session. Core lives in gptgen_core.
#include "gptgen_core.hpp"
#include <optional>
#include <clocale>
#include <fstream>
#ifndef GPTGEN_VERSION
#  define GPTGEN_VERSION "1.3.8"
#endif
struct Geometry { std::uint64_t bytes{}; unsigned block_size{}; };

[[nodiscard]] static Result<Geometry> probe_geometry(Disk& d)
{
    Geometry g{};
#if defined(GPTGEN_WINDOWS)
    DWORD got = 0;
    DISK_GEOMETRY_EX gx{};
    DISK_GEOMETRY gg{};
    GET_LENGTH_INFORMATION li{};
    LARGE_INTEGER sz{};
    if (DeviceIoControl(d.native(), IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
                        nullptr, 0, &gx, sizeof gx, &got, nullptr)) {
        g.block_size = static_cast<unsigned>(gx.Geometry.BytesPerSector);
        g.bytes = static_cast<std::uint64_t>(gx.DiskSize.QuadPart);
    }
    else if (DeviceIoControl(d.native(), IOCTL_DISK_GET_DRIVE_GEOMETRY, nullptr, 0, &gg, sizeof gg, &got, nullptr))
        g.block_size = static_cast<unsigned>(gg.BytesPerSector);
    if (g.bytes == 0) {
        if (DeviceIoControl(d.native(), IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                            &li, sizeof li, &got, nullptr))
            g.bytes = static_cast<std::uint64_t>(li.Length.QuadPart);
        else if (GetFileSizeEx(d.native(), &sz))
            g.bytes = static_cast<std::uint64_t>(sz.QuadPart);
    }
    if (g.block_size == 0 && g.bytes != 0) {
        // Guessing 512 for a 4Kn device would place every LBA at the wrong byte
        // offset, so the guess is announced instead of being silent.
        g.block_size = 512;
        // A regular file has no sector size to report: 512 is the documented
        // assumption and run() already notes it. Only a real device deserves a warning.
        if (!is_plain_file(d.path()))
            warn("the device reported no sector size; assuming 512 bytes - confirm with --block-size");
    }
#else
    struct stat st{};
    if (::fstat(d.native(), &st) == 0 && S_ISREG(st.st_mode)) {
        g.bytes = static_cast<std::uint64_t>(st.st_size);
        g.block_size = 512;
        return g;
    }
    #  if defined(GPTGEN_MACOS)
    std::uint32_t bsz = 0;
    if (::ioctl(d.native(), DKIOCGETBLOCKSIZE, &bsz) == 0 && bsz > 0)
        g.block_size = static_cast<unsigned>(bsz);
    #  else
    int ssz = 0;
    if (::ioctl(d.native(), BLKSSZGET, &ssz) == 0 && ssz > 0)
        g.block_size = static_cast<unsigned>(ssz);
    #  endif
#  if defined(BLKGETSIZE64)
    std::uint64_t v = 0;
    if (::ioctl(d.native(), BLKGETSIZE64, &v) == 0) g.bytes = v;
#  elif defined(GPTGEN_MACOS)
    std::uint64_t cnt = 0;
    if (::ioctl(d.native(), DKIOCGETBLOCKCOUNT, &cnt) == 0 && g.block_size)
        g.bytes = cnt * g.block_size;
#  else
    unsigned long sec = 0;   // BLKGETSIZE writes an unsigned long
    if (::ioctl(d.native(), BLKGETSIZE, &sec) == 0) g.bytes = static_cast<std::uint64_t>(sec) * 512ULL;
#  endif
#endif
    if (g.bytes == 0 && g.block_size == 0) return fail("cannot determine the medium geometry");
    return g;
}

[[nodiscard]] static Result<Geometry> probe_geometry(const fs::path& path)
{
    Disk d(path, false);
    if (!d.ok()) return fail(std::format("cannot open {}", path.string()));
    return probe_geometry(d);
}


static void rescan(const fs::path& path)
{
    if (is_plain_file(path)) return;
#if defined(GPTGEN_WINDOWS)
// IOCTL_DISK_UPDATE_PROPERTIES usually succeeds on a read-only handle;
// asking for write access first invented an elevation requirement.
{
    Disk ro(path, false);
    DWORD tried = 0;
    if (ro.ok() && DeviceIoControl(ro.native(), IOCTL_DISK_UPDATE_PROPERTIES,
                                   nullptr, 0, nullptr, 0, &tried, nullptr))
        return;
}
Disk d(path, true);
if (!d.ok()) { warn("cannot open the disk to refresh the table; run as administrator"); return; }
DWORD got = 0;
    if (!DeviceIoControl(d.native(), IOCTL_DISK_UPDATE_PROPERTIES, nullptr, 0, nullptr, 0, &got, nullptr))
        warn("the OS refused to re-read the partition table; refresh it manually");
#elif defined(GPTGEN_MACOS)
    Disk d(path, false);
    if (d.ok() && ::ioctl(d.native(), DKIOCSYNCHRONIZECACHE) != 0)
        warn("the OS refused to drop its cached view; run 'diskutil unmountDisk' and re-mount");
#elif defined(BLKRRPART)
    Disk d(path, false);
    if (!d.ok()) return;
    if (::ioctl(d.native(), BLKRRPART) != 0 && errno != ENOTTY && errno != EINVAL) {
        if (errno == EACCES || errno == EROFS) {
            Disk w(path, true);
            if (w.ok() && ::ioctl(w.native(), BLKRRPART) == 0) return;
        }
        warn("the kernel refused to re-read the partition table; run partprobe");
    }
#else
    warn("this platform has no partition-table rescan interface; re-attach the medium");
    (void)path;
#endif
}

#if !defined(GPTGEN_WINDOWS)
[[nodiscard]] static bool mount_source_matches(const std::string& dev, const std::string& s)
{
    if (s == dev) return true;
    if (s.size() > dev.size() && s.compare(0, dev.size(), dev) == 0) {
        std::size_t k = dev.size();
        if (s[k] == 'p') ++k;
        return k < s.size() && std::all_of(s.begin() + static_cast<std::ptrdiff_t>(k), s.end(),
                                           [](char c) { return c >= '0' && c <= '9'; });
    }
    return false;
}

[[nodiscard]] static std::string canon_mount_source(const std::string& s)
{
    std::error_code ec;
    const auto p = fs::weakly_canonical(fs::path(s), ec);
    return ec ? s : p.string();
}
#endif

#if defined(GPTGEN_LINUX)
// /proc/mounts and /proc/swaps escape space, tab, newline and backslash as
// octal sequences; a raw comparison would miss "/media/My Book".
[[nodiscard]] static std::string unescape_mount_field(const char* s)
{
    std::string out;
    for (const char* p = s; *p; ++p) {
        if (p[0] == '\\' && p[1] >= '0' && p[1] <= '7' && p[2] >= '0' && p[2] <= '7'
            && p[3] >= '0' && p[3] <= '7') {
            out += static_cast<char>((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0'));
            p += 3;
        } else out += *p;
    }
    return out;
}

[[nodiscard]] static bool mount_table_lists(const char* table, const std::string& dev, bool* unreadable = nullptr)
{
    std::ifstream in(table);
    if (!in) { if (unreadable) *unreadable = true; return false; }
if (unreadable) *unreadable = false;
    char src[4096], mnt[4096], type[256];
    std::string line;
    // getline, not a fixed fgets buffer: a long mount line used to be truncated,
    // and the device we are about to overwrite could be missed.
    while (std::getline(in, line)) {
        if (std::sscanf(line.c_str(), "%4095s %4095s %255s", src, mnt, type) != 3) continue;
        if (mount_source_matches(dev, canon_mount_source(unescape_mount_field(src)))) return true;
    }
    return false;
}
#endif

#if defined(GPTGEN_WINDOWS)
// One volume enumeration serves both the mount report and the write-time locks.
// The caller owns every returned handle and must CloseHandle() it.
struct DiskVolume {
    HANDLE handle{INVALID_HANDLE_VALUE};
    std::wstring guid_path;
    std::string mounts;          // UTF-8, ';'-separated; empty when not mounted
bool owner_known{true};      // false: the owning disk could not be determined
};

enum class VolumeOwner { yes, no, unknown };
// A fixed 32-extent buffer used to hide volumes that span more disks: the ioctl
// failed with ERROR_MORE_DATA, the STORAGE_GET_DEVICE_NUMBER fallback does not
// answer for spanned volumes either, and the volume was silently skipped -
// neither reported nor locked. Grow the buffer, and report "unknown" so the
// session refuses to write instead of guessing.
[[nodiscard]] static VolumeOwner volume_owner(HANDLE v, const STORAGE_DEVICE_NUMBER& sdn)
{
    constexpr DWORD max_extents = 4096;
    DWORD used = 0;
    std::vector<unsigned char> buf(sizeof(VOLUME_DISK_EXTENTS) + 31 * sizeof(DISK_EXTENT), 0);
    for (int attempt = 0; attempt < 4; ++attempt) {
        SetLastError(ERROR_SUCCESS);
        if (DeviceIoControl(v, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf.data(),
                            static_cast<DWORD>(buf.size()), &used, nullptr)) {
            if (used < sizeof(VOLUME_DISK_EXTENTS)) return VolumeOwner::unknown;
            const auto* ve = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(buf.data());
            const DWORD avail = 1 + (used - static_cast<DWORD>(sizeof(VOLUME_DISK_EXTENTS))) /
                                    static_cast<DWORD>(sizeof(DISK_EXTENT));
            if (ve->NumberOfDiskExtents > avail) return VolumeOwner::unknown;
            for (DWORD i = 0; i < ve->NumberOfDiskExtents; ++i)
                if (ve->Extents[i].DiskNumber == sdn.DeviceNumber) return VolumeOwner::yes;
            return VolumeOwner::no;
        }
        if (GetLastError() != ERROR_MORE_DATA) break;
        const auto* ve = reinterpret_cast<const VOLUME_DISK_EXTENTS*>(buf.data());
        DWORD need = ve->NumberOfDiskExtents;
        if (need == 0) need = static_cast<DWORD>(buf.size() / sizeof(DISK_EXTENT)) * 2;
        if (need > max_extents) return VolumeOwner::unknown;
        buf.assign(sizeof(VOLUME_DISK_EXTENTS) + need * sizeof(DISK_EXTENT), 0);
    }
    STORAGE_DEVICE_NUMBER vn{};
    if (DeviceIoControl(v, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &vn, sizeof vn, &used, nullptr))
        return (vn.DeviceType == sdn.DeviceType && vn.DeviceNumber == sdn.DeviceNumber)
                   ? VolumeOwner::yes : VolumeOwner::no;
    return VolumeOwner::unknown;
}
// GetVolumePathNamesForVolumeNameW answers ERROR_MORE_DATA when the buffer is
// too small; a fixed buffer silently produced "(no mount point)" for a volume
// that has many mount points. Re-query with the size the API reports.
[[nodiscard]] static std::string volume_mount_names(const std::wstring& guid_path)
{
    std::wstring names(4096, L'\0');
    DWORD len = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        SetLastError(ERROR_SUCCESS);
        if (GetVolumePathNamesForVolumeNameW(guid_path.c_str(), names.data(),
                                             static_cast<DWORD>(names.size()), &len)) {
            ok = true;
            break;
        }
        if (GetLastError() != ERROR_MORE_DATA || len == 0 || len > (1u << 20)) break;
        names.assign(static_cast<std::size_t>(len) + 1, L'\0');
    }
    if (!ok) return {};
    std::string out;
    for (const wchar_t* q = names.c_str(); *q; q += std::wcslen(q) + 1) {
        const std::string s = utf8_from_wide(q);
        if (s.empty()) continue;
        if (!out.empty()) out += ';';
        out += s;
    }
    return out;
}
[[nodiscard]] static std::vector<DiskVolume> disk_volumes(const fs::path& path, bool for_write,
                                                       bool* enumerated = nullptr)
{
    if (enumerated) *enumerated = false;
    std::vector<DiskVolume> out;
    // The DISK handle is read-only on purpose: a write handle can be refused
    // while its volumes are mounted, and enumeration only needs the number.
    // The VOLUME handles follow for_write - the caller locks them after confirm.
    Disk d(path, false);
    if (!d.ok()) return out;
    STORAGE_DEVICE_NUMBER sdn{};
    DWORD got = 0;
    if (!DeviceIoControl(d.native(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
                         &sdn, sizeof sdn, &got, nullptr))
        return out;
    wchar_t vol[MAX_PATH];
    HANDLE find = FindFirstVolumeW(vol, static_cast<DWORD>(std::size(vol)));
    if (find == INVALID_HANDLE_VALUE) return out;
    if (enumerated) *enumerated = true;
    do {
        DiskVolume dv;
        dv.guid_path = vol;                       // keep the trailing backslash
        const std::size_t n = std::wcslen(vol);
        if (n && vol[n - 1] == L'\\') vol[n - 1] = L'\0';
        HANDLE v = CreateFileW(vol, for_write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (v == INVALID_HANDLE_VALUE) continue;
        // Ownership is resolved by one helper: it grows the extent buffer instead of
        // hiding volumes that span more disks than one ioctl answer can describe.
        const VolumeOwner owner = volume_owner(v, sdn);
        if (owner == VolumeOwner::no) { CloseHandle(v); continue; }
        dv.owner_known = owner == VolumeOwner::yes;
        dv.handle = v;
        dv.mounts = volume_mount_names(dv.guid_path);
        out.push_back(std::move(dv));
    } while (FindNextVolumeW(find, vol, static_cast<DWORD>(std::size(vol))));
    FindVolumeClose(find);
    return out;
}

#endif

#if !defined(GPTGEN_WINDOWS)
[[nodiscard]] static bool mounted(const fs::path& path)
{
    std::error_code dev_ec;
    const auto dev_path = fs::weakly_canonical(path, dev_ec);
    const std::string dev = dev_ec ? path.string() : dev_path.string();
#  if defined(GPTGEN_LINUX)
    bool mounts_unreadable = false;
    if (mount_table_lists("/proc/mounts", dev, &mounts_unreadable))
        return true;
    if (mount_table_lists("/proc/swaps", dev)) return true;   // active swap counts too
    if (mounts_unreadable)
        warn("cannot read /proc/mounts; assuming nothing is mounted - abort if you are unsure");
    return false;
#  else
    struct statfs* mnt = nullptr;
    const int n = getmntinfo(&mnt, MNT_NOWAIT);
    if (n <= 0) { warn("cannot enumerate mounts; assuming nothing is mounted"); return false; }
    for (int i = 0; i < n; ++i)
        if (mount_source_matches(dev, canon_mount_source(mnt[i].f_mntfromname))) return true;
    return false;
#  endif
}
#endif

// Pre-flight: report mounted media and, on Windows, lock the volumes belonging
// to this disk for the whole write (FSCTL_LOCK_VOLUME applies to volumes).
// A volume that cannot be locked aborts the write unless --force was given.
class WriteSession {
public:
    WriteSession(const fs::path& path, bool force) : force_(force)
    {
        if (is_plain_file(path)) return;
#if defined(GPTGEN_WINDOWS)
        bool enumerated = false;
        const auto volumes = disk_volumes(path, true, &enumerated);
        // A disk with no Windows-recognisable volumes (a pure Linux disk, or an
        // unpartitioned one) is the normal migration case, not an error.
        if (!enumerated)
            record("cannot enumerate the volumes of the target; run as administrator");
        else if (volumes.empty())
            note("no Windows volumes were found on this disk; nothing to lock");
        for (const auto& v : volumes) {
            const std::string where = v.mounts.empty() ? std::string("(no mount point)") : v.mounts;
            if (!v.owner_known) {
                record(std::format("cannot determine whether the volume {} belongs to {}; "
                                   "unmount it and re-run, or use --force", where, path.string()));
                CloseHandle(v.handle);
                continue;
            }
            if (!v.mounts.empty())
                warn(std::format("a volume of {} is mounted at {}; it will be locked and dismounted",
                                 path.string(), v.mounts));
            DWORD got = 0;
            if (!DeviceIoControl(v.handle, FSCTL_LOCK_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr)) {
                record(std::format("cannot lock the volume {} of {}; close open files and unmount it first",
                                   where, path.string()));
                CloseHandle(v.handle);
                continue;
            }
            if (!DeviceIoControl(v.handle, FSCTL_DISMOUNT_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr))
                warn(std::format("the volume {} of {} is locked but could not be dismounted",
                                 where, path.string()));
            locked_.push_back(v.handle);
        }
#else
        if (mounted(path))
            record(std::format("{} or one of its partitions appears to be mounted; unmount it first",
                               path.string()));
#endif
    }
    ~WriteSession() { unlock(); }
    WriteSession(const WriteSession&) = delete;
    WriteSession& operator=(const WriteSession&) = delete;
    [[nodiscard]] bool ok() const noexcept { return error_.empty(); }
    [[nodiscard]] const std::string& error() const noexcept { return error_; }
private:
    void record(const std::string& msg)
    {
        if (force_) { warn(msg + " (--force: continuing)"); return; }
        if (error_.empty()) error_ = msg;
    }
    void unlock() noexcept
    {
#if defined(GPTGEN_WINDOWS)
        for (HANDLE v : locked_) {
            DWORD got = 0;
            DeviceIoControl(v, FSCTL_UNLOCK_VOLUME, nullptr, 0, nullptr, 0, &got, nullptr);
            CloseHandle(v);
        }
        locked_.clear();
#endif
    }
    bool force_{};
    std::string error_;
#if defined(GPTGEN_WINDOWS)
    std::vector<HANDLE> locked_;
#endif
};

// ---------------------------------------------------------------------------
// Conversion
// ---------------------------------------------------------------------------
namespace {
struct LogGuard { ~LogGuard() { close_log(); } };
// Once the first write landed, ANY exit path must tell the user how to get
// the medium back - not just the read-back verification failure.
struct RecoveryHint {
    std::string backup;
    bool armed{false};
    ~RecoveryHint()
    {
        if (!armed) return;
        try {
            log_msg("run aborted after the first write; recovery is required");
            if (!backup.empty())
                std::print(stderr, "The medium was partially rewritten. Restore the original "
                                   "MBR from {} before using it.\n", backup);
            else
                std::print(stderr, "The medium was partially rewritten and no backup was taken "
                                   "(-b); recover the table with testdisk.\n");
        } catch (...) {
            std::fputs("The medium was partially rewritten; recovery is required.\n", stderr);
        }
    }
};
}

[[nodiscard]] static bool progress_enabled(const Options& o)
{
    return !o.no_progress && !quiet() && (o.progress || stderr_is_tty());
}
// One sink for both -w and --verify-only: advances the bar and prints the stage.
[[nodiscard]] static VerifySink stage_sink(Progress& bar)
{
    return [&bar, first = true](VerifyStage st, bool ok, string_view detail) mutable {
        bar.step();
        if (quiet()) return;
        // The bar owns the stderr line: end it before the first stage line so
        // the two outputs cannot interleave on a terminal.
        if (first) {
            first = false;
            if (bar.active()) std::print(stderr, "\n");
        }
        if (!ok)                 std::print("  [FAIL] {}: {}\n", verify_stage_name(st), detail);
        else if (detail.empty()) std::print("  [ok]   {}\n", verify_stage_name(st));
        else                     std::print("  [skip] {}: {}\n", verify_stage_name(st), detail);
    };
}

// Read-only audit of an existing GPT. Revives the path-based probe_geometry()
// overload and the re-opening verify() entry point: nothing is written and no
// exclusive claim is taken; both headers, both entry arrays, the usable range
// and the protective MBR are checked.
static void geometry_stat_fallback(Result<Geometry>& g, const fs::path& p)
{
    if (g && g->bytes == 0 && is_plain_file(p)) {
        std::error_code sec;
        const auto sz = fs::file_size(p, sec);
        if (!sec) g->bytes = sz;
    }
}
[[nodiscard]] static Geometry probe_or_die(Disk& d, const fs::path& p)
{
    auto g = probe_geometry(d);
    if (!g) fatal(g.error().message);
    geometry_stat_fallback(g, p);
    return *g;
}
[[nodiscard]] static Geometry probe_or_die(const fs::path& p)
{
    auto g = probe_geometry(p);
    if (!g) fatal(g.error().message);
    geometry_stat_fallback(g, p);
    return *g;
}

[[nodiscard]] static int verify_only(const Options& o)
{
    const Geometry geom = probe_or_die(o.drive);
    auto bsr = checked_block_size(o.block_size, geom.block_size, is_plain_file(o.drive));
    if (!bsr) fatal(bsr.error().message, bsr.error().code);
    const unsigned bs = *bsr;
    const std::uint64_t real_blocks = geom.bytes / bs;
    Disk d(o.drive, false);
    if (!d.ok()) fatal(std::format("cannot open {}", d.path().string()));
    auto s0r = read_blocks(d, 0, bs, 1);
    if (!s0r) fatal(s0r.error().message);
    auto h1r = read_blocks(d, 1, bs, 1);
    if (!h1r) fatal(h1r.error().message);
    const Bytes& h1 = *h1r;
    if (!std::ranges::equal(std::span(h1).subspan(0, 8), gpt_magic))
        fatal("no GPT primary header at LBA 1; nothing to verify");
    const auto count = read_le<std::uint32_t>(h1, 80);
    const auto first_usable = read_le<std::uint64_t>(h1, 40);
    const auto alternate = read_le<std::uint64_t>(h1, 32);
    if (count == 0 || count > max_sane_entries || first_usable < 2 || alternate == 0 || alternate == UINT64_MAX ||
        first_usable - 2 > UINT32_MAX)
        fatal(std::format("the GPT primary header is not usable ({} entries, first usable LBA {}, alternate LBA {})",
                          count, first_usable, alternate));
    // The header, not the OS, is the authority on the layout being audited.
    const std::uint64_t header_len = alternate + 1;
    if (o.capacity && o.capacity != header_len && !o.force)
        fatal(std::format("--capacity {} disagrees with the {} blocks described by the GPT header (use --force)",
                          o.capacity, header_len));
    const std::uint64_t disk_len = o.capacity ? o.capacity : header_len;
    if (geom.bytes && disk_len > real_blocks && !o.force)
        fatal(std::format("the GPT describes {} blocks but the medium holds only {} (use --force)",
                          disk_len, real_blocks));
    if (geom.bytes && disk_len != real_blocks)
        note(std::format("the GPT describes {} blocks; the medium reports {}", disk_len, real_blocks));
    const auto table_len = static_cast<std::uint32_t>(first_usable - 2);
    const auto table_crc = read_le<std::uint32_t>(h1, 88);
    Guid disk_guid{};
    std::ranges::copy(std::span(h1).subspan(56, 16), disk_guid.begin());
    const bool keepmbr = (*s0r)[mbr_protective_type_offset] != mbr_type_gpt;
    if (keepmbr)
        note("sector 0 carries no protective MBR (kept or hybrid MBR); only its signature is audited");
    std::print("Verifying the GPT on {} ({} entries, {} blocks per table)...\n",
               d.path().string(), count, table_len);
    Progress vb("Verifying", verify_stage_count, progress_enabled(o), o.progress);
    // A kept MBR has no independent reference: original0 would be a second read
    // of the very sector being audited, so comparing them proves nothing. Pointer
    // identity cannot detect this - verify_disk_staged() re-reads sector 0 into
    // its own buffer. An empty span is the existing "nothing to compare" signal.
    const std::span<const unsigned char> orig0 =
        keepmbr ? std::span<const unsigned char>{} : std::span<const unsigned char>(*s0r);
    if (auto r = verify_disk(d, bs, disk_len, table_len, count, table_crc,
                            disk_guid, keepmbr, orig0, stage_sink(vb)); !r) {
        vb.finish();
        std::print(stderr, "ERROR: {}\n", r.error().message);
        return EXIT_FAILURE;
    }
    vb.finish();
    std::print("The GPT is consistent.\n");
    return EXIT_SUCCESS;
}

static int run(const Options& o)
{
    if (!o.output_dir.empty()) {
        std::error_code dec;
        if (fs::exists(o.output_dir, dec) && !fs::is_directory(o.output_dir, dec))
            fatal(std::format("--output-dir {} is not a directory", o.output_dir.string()));
    }
    if (!o.write && is_output_image(o.drive, o.output_dir))
        fatal("refusing to use the output images as the source in image mode");
    log_msg(std::format("target {} ({} mode)", o.drive.string(), o.write ? "write" : "image"));
    if (auto r = validate_backup(o); !r) fatal(r.error().message);
    const bool write_mode = o.write && !o.dryrun;
    if (o.write && o.dryrun) note("--dry-run overrides --write: nothing will be written");
    if (o.keepmbr)
        note("-m keeps the original MBR: other tools see no protective MBR and may reuse the disk");
    std::optional<WriteSession> session;
    // Analysis runs on a read-only handle; the write handle is taken
    // only after the volumes are locked (Windows) and the user confirmed.
    Disk io(o.drive, false);
    if (!io.ok()) fatal(std::format("cannot open {}", o.drive.string()));
    const Geometry geom = probe_or_die(io, o.drive);

    unsigned bs = o.block_size ? o.block_size : geom.block_size;
    if (!bs) {
        auto v = prompt_number("Unable to auto-determine the block size. Please enter it by hand:",
                               512, 65536, o.noninteractive, "--block-size");
        if (!v) fatal(v.error().message, v.error().code);
        bs = static_cast<unsigned>(*v);
    }
    if (auto bsr = checked_block_size(bs, geom.block_size, is_plain_file(o.drive)); !bsr)
        fatal(bsr.error().message, bsr.error().code);
    else bs = *bsr;
    if (!o.block_size && is_plain_file(o.drive))
        note("regular file: assuming 512-byte sectors; use --block-size for 4Kn images");
    if (o.block_size && o.block_size != 512 && is_plain_file(o.drive))
        note("MBR start/length fields are interpreted in --block-size units");
    if (geom.bytes && geom.bytes % bs != 0)
        warn("file size is not a multiple of the block size; geometry may be wrong");


    auto s0r = read_boot_record(io, 0, bs, "the MBR (LBA 0)");
    if (!s0r) fatal(s0r.error().message);
    const Bytes sector0 = *s0r;
    if (auto g = read_blocks(io, 1, bs, 1);
        g && std::ranges::equal(std::span(*g).subspan(0, 8), gpt_magic))
        fatal("a GPT primary header already exists at LBA 1; the medium is already converted (use --verify-only)");
    else if (!g)
        note("cannot read LBA 1 to check for an existing GPT primary header");

    std::vector<Part> parts;
    Extent container{};
    auto first = parse_tbl(sector0, 0, 0, parts, &container);
if (!first) fatal(first.error().message);
const std::size_t primary_count = parts.size();
    std::uint64_t curr = *first;
    std::unordered_set<std::uint64_t> seen;
    seen.reserve(128);
    while (curr != 0) {
        if (!seen.insert(curr).second)
            fatal(std::format("cycle detected in the EBR chain at LBA {}", curr));
        if (seen.size() >= 10000) fatal("EBR chain too long (corrupted table?)");
        if (parts.size() > o.count)
            fatal(std::format("found more than {} partitions in the MBR/EBR chain; use -c", o.count));
        // Every link must stay inside the container the MBR advertised; a stray
        // EBR outside it would make us transcribe an arbitrary data sector.
        if (container.len != 0 && (curr < container.start || curr - container.start >= container.len))
            fatal(std::format("EBR at LBA {} lies outside the extended container {}..{}",
                              curr, container.start, container.start + container.len - 1));
        auto ebr = read_boot_record(io, curr, bs, std::format("the EBR at LBA {}", curr));
        if (!ebr) fatal(ebr.error().message);
        auto nxt = parse_tbl(*ebr, curr, *first, parts);
        if (!nxt) fatal(nxt.error().message);
        curr = *nxt;
    }

    if (auto r = validate_logical(parts, primary_count, container); !r) fatal(r.error().message);
    const std::uint64_t real_blocks = geom.bytes / bs;
    std::uint64_t disk_len = o.capacity ? o.capacity : real_blocks;
    if (disk_len == 0) {
        auto v = prompt_number("Unable to auto-determine the capacity. Please enter the LBA capacity:",
                               1, UINT64_MAX, o.noninteractive, "--capacity");
        if (!v) fatal(v.error().message, v.error().code);
        disk_len = *v;
    } else if (o.capacity && geom.bytes && o.capacity != real_blocks) {
        if (!o.force)
            fatal(std::format("--capacity {} disagrees with the {} blocks reported by the OS for {}; "
                              "writing a backup GPT at the wrong place destroys data (use --force to override)",
                              o.capacity, real_blocks, o.drive.string()));
        warn(std::format("--capacity {} overrides the {} blocks reported by the OS", o.capacity, real_blocks));
    }
    if (!lba_offset_ok(disk_len - 1, bs)) fatal("the capacity is not addressable with this block size");
    if (!geom.bytes && o.capacity)
        note("the OS reported no medium size; --capacity cannot be cross-checked");

    const auto table_len = entry_blocks_for(o.count, bs);
    if (auto r = check_geometry(disk_len, table_len, o.count, bs); !r) fatal(r.error().message);
    if (auto tail = read_blocks(io, disk_len - 1, bs, 1); tail) {
        if (std::ranges::equal(std::span(*tail).subspan(0, 8), gpt_magic)) {
            if (!o.force)
                fatal("a backup GPT header already exists in the last block; the medium was converted "
                      "before (use --verify-only, or --force to overwrite)");
            warn("a backup GPT header exists in the last block and will be overwritten (--force)");
        }
    } else note("cannot read the last block to check for an existing backup GPT");
    if (parts.empty()) warn("no partitions found in the MBR/EBR chain; the GPT will be empty");
    if (o.count < 128)
        warn(std::format("{} entries is below the UEFI minimum of 128; some firmware will refuse the table",
                         o.count));
    else if (o.count != 128)
        warn(std::format("a non-default entry count ({}) was requested; some firmware only handles 128",
                         o.count));
    if ((o.count * entry_size) % bs != 0)
        note("the entry array is padded to a whole block");

    std::ranges::sort(parts, {}, &Part::start);
    if (auto r = validate_layout(parts, disk_len, table_len, o.count); !r) fatal(r.error().message);
    // A hash set iterates in an unspecified order: sort so that a -D run gives
    // a byte-identical log as well as byte-identical GUIDs.
    std::vector<std::uint64_t> ebrs(seen.begin(), seen.end());
    std::ranges::sort(ebrs);
    for (const auto ebr : ebrs) {
        const auto it = std::ranges::upper_bound(parts, ebr, {}, &Part::start);
        if (it != parts.begin() && ebr <= (it - 1)->end())
            warn(std::format("EBR at LBA {} lies inside partition {}..{}: the table is inconsistent, "
                             "that sector becomes ordinary data after conversion",
                             ebr, (it - 1)->start, (it - 1)->end()));
    }
    if (bs < 4096) {
        const std::uint64_t align = 4096 / bs;
        for (const auto& q : parts)
            if (q.start % align != 0) {
                warn(std::format("partition starting at LBA {} is not 4KiB-aligned; expect reduced "
                                 "performance on Advanced Format / SSD media", q.start));
                break;
            }
    }

    Guid disk_guid{};
    std::uint64_t rng = o.deterministic ? 0 : guid::seed_entropy();
    if (!o.disk_guid.empty()) {
        auto g = parse_disk_guid(o.disk_guid);
        if (!g) fatal(g.error().message, g.error().code);
        disk_guid = *g;
    } else if (o.deterministic) {
        const auto h1 = guid::fnv1a64(guid::fnv_seed, sector0.data(), sector0.size());
        const auto h2 = guid::fnv1a64(guid::fnv_seed2, sector0.data(), sector0.size());
        disk_guid = guid::hashed_bytes128(hash_geometry(h1, disk_len, bs, o.count, parts),
                                          hash_geometry(h2, disk_len, bs, o.count, parts));
    } else {
        disk_guid = guid::random_bytes(rng);
    }
    const auto dh1 = guid::fnv1a64(guid::fnv_seed, disk_guid.data(), disk_guid.size());
    const auto dh2 = guid::fnv1a64(guid::fnv_seed2, disk_guid.data(), disk_guid.size());

    Bytes flat(o.count * entry_size, 0);
    bool boot = false, risky = false;
unsigned active_count = 0;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        std::print("Boot: {}, Type: 0x{:02X}, Start: sector {}, Length: {} sectors\n",
                   p.active ? "yes" : "no", static_cast<unsigned>(p.type), p.start, p.len);
        std::uint64_t flags = p.active ? flag_legacy_boot : 0;
        if (p.active) { boot = true; ++active_count; }
        switch (p.type) {
            case 0x3C: fatal("PartitionMagic work partition (0x3C): an interrupted session; fix it first");
            case 0x42: fatal("dynamic disk (0x42) detected; converting it is dangerous, aborted");
            case 0xEE: fatal("this drive already has a GUID partition table");
            default: break;
        }
        if (p.type == 0x44 || p.type == 0x54 || p.type == 0x55 || p.type == 0x84) {
            risky = true;
            warn(std::format("partition {} has type 0x{:02X} (disk overlay / hibernation); it may rely on "
                             "geometry translation or keep metadata in the last sectors where the backup GPT goes",
                             i + 1, static_cast<unsigned>(p.type)));
        }
        if (p.type == 0x15 || p.type == 0x1F)
            warn(std::format("partition {} has type 0x{:02X}, sometimes a hidden extended partition; "
                             "it is transcribed as data, verify before booting", i + 1, static_cast<unsigned>(p.type)));

        Guid type = mbr_generic_guid(p.type);
        string_view name = "Basic data partition";
        if (const auto* m = lookup_type(p.type, o.linuxguid)) {
            type = m->type;
            flags |= m->flags;
            if (!m->name.empty()) name = m->name;
        } else {
            warn(std::format("unknown partition type in partition {} (0x{:02X}); a generic GUID is used",
                             i + 1, static_cast<unsigned>(p.type)));
        }
        const Guid id = o.deterministic
            ? guid::hashed_bytes128(hash_partition(dh1, p, static_cast<std::uint32_t>(i)),
                                    hash_partition(dh2, p, static_cast<std::uint32_t>(i)))
            : guid::random_bytes(rng);
        fill_entry(std::span(flat).subspan(i * entry_size, entry_size), p, type, id, flags, name);
    }
    if (active_count > 1)
warn(std::format("{} partitions are marked active; MBR allows only one, all of them get the legacy-boot flag", active_count));
if (auto r = validate_entries(flat, o.count, first_usable_lba(table_len), last_usable_lba(disk_len, table_len)); !r)
        fatal(r.error().message);

    if ((boot || risky || o.write) && !o.dryrun && !o.noninteractive) {
        if (boot) warn("boot partition(s) found; they may not stay bootable after conversion");
        if (o.write) warn(std::format("-w overwrites the partition table of {}; take a backup (-b) first",
                                      o.drive.string()));
        if (!confirm("Do you want to continue?")) return EXIT_FAILURE;
    }

    const auto table_crc = crc32(flat);
    const Header h1 = make_header(1, disk_len - 1, 2, disk_len, table_len, o.count, table_crc, disk_guid);
    const Header h2 = make_header(disk_len - 1, 1, backup_entries_lba(disk_len, table_len),
                                  disk_len, table_len, o.count, table_crc, disk_guid);

    if (o.dryrun) {
        std::print("\nDry run: all checks passed, nothing written.\nPlan:\n");
        std::print("  Block size: {} bytes, disk length: {} blocks\n", bs, disk_len);
        std::print("  GPT entries: {} ({} blocks per table)\n", o.count, table_len);
        std::print("  Primary header: LBA 1, backup header: LBA {}\n", disk_len - 1);
        std::print("  Primary entries: LBA 2, backup entries: LBA {}\n", backup_entries_lba(disk_len, table_len));
        std::print("  First usable LBA: {}, last usable LBA: {}\n", first_usable_lba(table_len), last_usable_lba(disk_len, table_len));
        std::print("  Disk GUID: {}\n", guid_to_string(disk_guid));
        std::print("  Header CRC32: 0x{:08X}, entry array CRC32: 0x{:08X}\n",
                   read_le<std::uint32_t>(h1, 16), table_crc);
        if (!o.backup.empty()) std::print("  MBR backup: {}\n", o.backup);
        if (!o.output_dir.empty())
            std::print("  Output directory: {}\n", o.output_dir.string());
        for (std::size_t i = 0; i < parts.size(); ++i) {
            Guid id{};
            std::ranges::copy(std::span(flat).subspan(i * entry_size + 16, 16), id.begin());
            std::print("  Partition {}: LBA {}..{}, {}, GUID {}, flags {}\n", i + 1,
                       parts[i].start, parts[i].end(), mbr_type_name(parts[i].type),
                       guid_to_string(id), flags_name(read_le<std::uint64_t>(std::span(flat).subspan(i * entry_size, entry_size), 48)));
        }
        return EXIT_SUCCESS;
    }

    // Backup is written only once we are certain we will write (post-confirm, post-dry-run).
    if (!o.backup.empty()) {
if (auto r = write_backup(backup_path(o), sector0); !r) fatal(r.error().message);
}

    RecoveryHint recovery;
    recovery.backup = o.backup;
    if (o.write) {
        // A block COUNT (PMBR + header + table area), not an LBA: keep it distinct
        // from first_usable_lba(), which happens to have the same value.
        Bytes buf(bs * (2ULL + table_len), 0);
        // Block counts, not LBAs: the primary region and the backup region.
        const std::uint64_t table_plus_header = table_len + 1ULL;
        const std::uint64_t wblocks = table_plus_header +
                                      (o.keepmbr ? table_plus_header : table_plus_header + 1ULL);
        Progress pw("Writing GPT", wblocks, progress_enabled(o), o.progress);
        {
            // Lock and only now dismount the volumes, then take the write handle: an
            // aborted run must not leave the filesystems dismounted, and on Windows the
            // write handle is only obtainable once the volumes are out of the way.
            if (write_mode) {
                session.emplace(o.drive, o.force);
                if (!session->ok()) fatal(session->error());
            }
            Disk out(o.drive, true);
            if (!out.ok())
                fatal(std::format("cannot open {} for writing (is it mounted, or are you root?)",
                                  o.drive.string()));
            auto cur = read_boot_record(io, 0, bs, "the MBR (LBA 0) before writing");
            if (!cur) fatal(cur.error().message);
            if (!std::ranges::equal(*cur, sector0))
                fatal("the MBR changed between reading and writing; aborting");
recovery.armed = true;   // arm BEFORE the first write: a partial or
                         // failed write must still print the hint
            std::print("Writing primary GPT {}to LBA {}...\n",
                       o.keepmbr ? "" : "and protective MBR ", o.keepmbr ? 1u : 0u);
            if (!o.keepmbr) {
                make_protective_sector(std::span(buf).subspan(0, bs), sector0, disk_len);
                std::ranges::copy(h1, buf.begin() + static_cast<std::ptrdiff_t>(bs));
                std::ranges::copy(flat, buf.begin() + static_cast<std::ptrdiff_t>(2 * bs));
                if (auto r = out.write(0, bs, buf); !r) fatal(r.error().message);
                pw.add(table_plus_header + 1ULL);
            } else {
                std::ranges::copy(h1, buf.begin());
                std::ranges::copy(flat, buf.begin() + static_cast<std::ptrdiff_t>(bs));
                if (auto r = out.write(1, bs, std::span(buf).subspan(0, (table_len + 1ULL) * bs)); !r)
                    fatal(r.error().message);
                pw.add(table_plus_header);
            }
            std::ranges::fill(buf, 0u);
            std::print("Writing secondary GPT to LBA {}...\n", backup_entries_lba(disk_len, table_len));
            std::ranges::copy(flat, buf.begin());
            std::ranges::copy(h2, buf.begin() + static_cast<std::ptrdiff_t>(table_len * bs));
            if (auto r = out.write(backup_entries_lba(disk_len, table_len), bs,
                                   std::span(buf).subspan(0, (table_len + 1ULL) * bs)); !r)
                fatal(r.error().message);
            pw.add(table_plus_header);
        }
        pw.finish();
        io.close();          // drop the exclusive claim
        session.reset();     // release Windows volume locks before the rescan
        if (!o.norescan) rescan(o.drive);
        if (!o.noverify) {
            std::print("Verifying the written GPT...\n");
            Progress vb("Verifying", verify_stage_count, progress_enabled(o), o.progress);
            if (auto r = verify(o.drive, bs, disk_len, table_len, o.count, table_crc,
                                disk_guid, o.keepmbr, sector0, stage_sink(vb)); !r) {
                vb.finish();
                std::print(stderr, "ERROR: {}\n", r.error().message);
                return EXIT_FAILURE;   // RecoveryHint prints the recovery instructions
            }
            vb.finish();
        }
        recovery.armed = false;
        std::print("Success!\n");
        return EXIT_SUCCESS;
    }

    const fs::path prim = output_image_path(o.output_dir, "primary.img");
    const fs::path sec  = output_image_path(o.output_dir, "secondary.img");
    if (!o.output_dir.empty()) {
        std::error_code dec;
        fs::create_directories(o.output_dir, dec);
        if (dec) fatal(std::format("cannot create --output-dir {}: {}",
                                   o.output_dir.string(), dec.message()));
    }
    std::error_code ec;
    if (fs::exists(prim, ec) || fs::exists(sec, ec))
        warn("the output images already exist and will be overwritten");
    const std::uint64_t image_bytes =
        static_cast<std::uint64_t>(bs) * (table_len + 1ULL + (o.keepmbr ? 0u : 1u)) +
        static_cast<std::uint64_t>(bs) * (table_len + 1ULL);
    Progress pi("Writing images", image_bytes, progress_enabled(o), o.progress);
    // The image is assembled in memory (at most a few MiB) and installed by the
    // shared durable writer: a power loss can no longer leave a half-written
    // primary.img, and the backup and the images use one code path.
    const auto build_image = [&](bool primary) {
        Bytes img;
        const auto put = [&](std::span<const unsigned char> b) {
            img.insert(img.end(), b.begin(), b.end());
            pi.add(b.size());
        };
        const auto zeros = [&](std::size_t n) {
            img.insert(img.end(), n, 0u);
            pi.add(n);
        };
        if (primary) {
            if (!o.keepmbr) {
                Bytes s(bs, 0);
                make_protective_sector(s, sector0, disk_len);
                put(s);
            }
            put(h1);
            zeros(bs - header_size);
        }
        put(flat);
        zeros(table_len * bs - flat.size());
        if (!primary) { put(h2); zeros(bs - header_size); }
        return img;
    };
    std::print("Writing primary GPT {}to {}...\n",
               o.keepmbr ? "" : "and protective MBR ", prim.string());
    log_msg(std::format("writing {}", prim.string()));
    if (auto r = write_file_durable(prim, build_image(true)); !r) fatal(r.error().message);
    std::print("Writing secondary GPT to {}...\n", sec.string());
    log_msg(std::format("writing {}", sec.string()));
    if (auto r = write_file_durable(sec, build_image(false)); !r) fatal(r.error().message);
    pi.finish();
    if (!o.noverify) {
        std::print("Verifying the written images...\n");
        Progress vb("Verifying", verify_stage_count, progress_enabled(o), o.progress);
        if (auto r = verify_images(bs, disk_len, table_len, o.count, table_crc, disk_guid,
                                   o.keepmbr, sector0, o.output_dir, stage_sink(vb)); !r) {
            vb.finish();
            std::print(stderr, "ERROR: {}\n", r.error().message);
            return EXIT_FAILURE;
        }
        vb.finish();
    }
    std::print("Success!\nWrite {} to LBA {}.\nWrite {} to LBA {}.\n",
               prim.string(), o.keepmbr ? 1u : 0u, sec.string(), backup_entries_lba(disk_len, table_len));
    log_msg("image mode: success");
    return EXIT_SUCCESS;
}

int main(int argc, char** argv)
{
#if defined(GPTGEN_WINDOWS)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::setlocale(LC_ALL, ".UTF-8");   // makes path::string() emit UTF-8 on MSVC
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    std::vector<std::string> narrow;
    std::vector<char*> av;
    if (wargv) {
        for (int i = 0; i < wargc; ++i) narrow.push_back(utf8_from_wide(wargv[i]));
        LocalFree(wargv);
        for (auto& s : narrow) av.push_back(s.data());
        argc = static_cast<int>(av.size());
        argv = av.data();
    }
#endif
    try {
        if (argc <= 1) { usage(argv[0]); return EXIT_FAILURE; }
        auto o = parse_args(argc, argv);
        if (!o) { std::print(stderr, "ERROR: {}\n", o.error().message); return EXIT_FAILURE; }
        set_quiet(o->quiet);
        // --help/--version stay machine-readable: no banner in front of them.
        if (o->help) { usage(argv[0]); return EXIT_SUCCESS; }
        if (o->version) { std::print("{}\n", GPTGEN_VERSION); return EXIT_SUCCESS; }
        std::print("{}: Partition table converter v{}\n", argv[0], GPTGEN_VERSION);
        if (o->drive.empty()) {
            usage(argv[0]);
            std::print(stderr, "ERROR: no drive specified\n");
            return EXIT_FAILURE;
        }
        if (auto v = validate_options(*o); !v) {
            std::print(stderr, "ERROR: {}\n", v.error().message);
            return EXIT_FAILURE;
        }
        if (!o->log_file.empty()) {
            if (auto r = open_log(o->log_file); !r) {
                std::print(stderr, "ERROR: {}\n", r.error().message);
                return EXIT_FAILURE;
            }
        }
        LogGuard log_guard;
        log_msg(std::format("=== {}: gptgen v{} target {} ===",
                            argv[0], GPTGEN_VERSION, o->drive.string()));
        if (o->verify_only) return verify_only(*o);
        return run(*o);
    } catch (const Error& e) {
        log_msg(std::format("ERROR: {}", e.message));
        if (e.code != std::errc::io_error)
            std::print(stderr, "ERROR: {} [{}]\n", e.message, std::make_error_code(e.code).message());
        else
            std::print(stderr, "ERROR: {}\n", e.message);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        log_msg(std::format("ERROR: {}", e.what()));
        std::print(stderr, "ERROR: {}\n", e.what());
        return EXIT_FAILURE;
    }
}
