#include "macos/MacFileSystem.h"

#import <Foundation/Foundation.h>

#include <copyfile.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>   // renamex_np, RENAME_EXCL
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstring>

#include "macos/MacEnvironment.h"
#include "macos/MacSpotlight.h"
#include "macos/MacUtil.h"

using namespace macos;

namespace {

// ---------------------------------------------------------------------------
// Liệt kê
// ---------------------------------------------------------------------------

bool IsDotEntry(const char* name) noexcept {
    return name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

uint16_t FlagsFromStat(std::string_view name, const struct stat& st, bool linkTargetIsDir) noexcept {
    uint16_t f = EntryFlag_None;
    if (S_ISLNK(st.st_mode)) {
        f |= EntryFlag_Symlink;
        if (linkTargetIsDir) f |= EntryFlag_Directory;
    } else if (S_ISDIR(st.st_mode)) {
        f |= IsPackageName(name) ? EntryFlag_Package : EntryFlag_Directory;
    }
    if ((!name.empty() && name[0] == '.') || (st.st_flags & UF_HIDDEN)) f |= EntryFlag_Hidden;
    if ((st.st_flags & (UF_IMMUTABLE | SF_IMMUTABLE)) || !(st.st_mode & S_IWUSR)) f |= EntryFlag_ReadOnly;
    return f;
}

// `arenaName`: tên ghi vào snapshot (đường dẫn đầy đủ với thư mục ảo); `baseName`: tên dùng để tính khoá sắp
// xếp và nhóm icon.
void AppendEntry(DirectorySnapshot& snap, std::string_view arenaName, std::string_view baseName, const struct stat& st,
                 bool linkTargetIsDir) {
    if (arenaName.size() > 0xFFFF) return;
    FileEntry e;
    e.nameOffset = static_cast<uint32_t>(snap.nameArena.size());
    e.nameLength = static_cast<uint16_t>(arenaName.size());
    e.flags = FlagsFromStat(baseName, st, linkTargetIsDir);
    e.size = S_ISREG(st.st_mode) ? static_cast<uint64_t>(st.st_size) : 0;
    e.modifiedTime = TimespecToUnix100ns(st.st_mtimespec);
    e.iconClass = IconClassFor(baseName, (e.flags & EntryFlag_Directory) != 0, (e.flags & EntryFlag_Package) != 0);
    if (S_ISLNK(st.st_mode)) e.iconClass = kIconClassOwn;   // icon mũi tên alias của Finder
    snap.nameArena.append(arenaName);

    const std::string key = SortKeyFor(baseName);
    e.sortKeyOffset = static_cast<uint32_t>(snap.sortKeyArena.size());
    e.sortKeyLength = static_cast<uint16_t>(std::min<size_t>(key.size(), 0xFFFF));
    snap.sortKeyArena.append(key.data(), e.sortKeyLength);
    snap.entries.push_back(e);
}

bool LinkTargetIsDir(int dirFd, const char* name) {
    struct stat target;
    return fstatat(dirFd, name, &target, 0) == 0 && S_ISDIR(target.st_mode);
}

DirectorySnapshot EnumerateComputer(const Path& dir) {
    DirectorySnapshot snap;
    snap.path = dir;
    for (const DriveInfo& d : MountedVolumes()) {
        struct stat st;
        if (stat(d.root.Str().c_str(), &st) != 0) continue;
        AppendEntry(snap, d.root.Str(), d.displayName, st, true);
        FileEntry& e = snap.entries.back();
        e.flags = EntryFlag_Directory;   // volume luôn là thư mục, kể cả khi tên có đuôi giống bundle
        e.size = d.totalBytes;
        e.iconClass = kIconClassOwn;     // icon riêng từng volume
    }
    return snap;
}

Result<DirectorySnapshot> EnumerateTag(const Path& dir, const CancellationToken& cancel) {
    DirectorySnapshot snap;
    snap.path = dir;
    const Utf8 tag = TagOfPath(dir);
    if (tag.empty()) return MakeFsError(FsErrorCode::InvalidName, dir);
    const auto hits = SpotlightQuery("kMDItemUserTags == " + SpotlightQuote(tag), false, 20000, cancel);
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dir);
    for (const auto& h : hits) {
        struct stat st;
        if (lstat(h.path.Str().c_str(), &st) != 0) continue;
        const bool linkDir = S_ISLNK(st.st_mode) && [&] {
            struct stat t;
            return stat(h.path.Str().c_str(), &t) == 0 && S_ISDIR(t.st_mode);
        }();
        AppendEntry(snap, h.path.Str(), h.path.FileName(), st, linkDir);
    }
    return snap;
}

// ---------------------------------------------------------------------------
// Copy
// ---------------------------------------------------------------------------

struct CopyContext {
    IProgressSink*           sink;
    const CancellationToken* cancel;
    uint64_t                 total;
    bool                     reportProgress;
};

int CopyCallback(int what, int stage, copyfile_state_t state, const char*, const char*, void* data) {
    auto* ctx = static_cast<CopyContext*>(data);
    if (ctx->cancel->IsCancelled()) return COPYFILE_QUIT;
    if (stage == COPYFILE_ERR) return COPYFILE_QUIT;   // một mục trong bundle lỗi: dừng cả bundle
    if (ctx->reportProgress && what == COPYFILE_COPY_DATA && stage == COPYFILE_PROGRESS) {
        off_t copied = 0;
        if (copyfile_state_get(state, COPYFILE_STATE_COPIED, &copied) == 0 && copied >= 0)
            ctx->sink->OnProgress(static_cast<uint64_t>(copied), ctx->total);   // có thể chặn khi tạm dừng
        if (ctx->cancel->IsCancelled()) return COPYFILE_QUIT;
    }
    return COPYFILE_CONTINUE;
}

bool DestinationRelated(int err) noexcept { return err == EEXIST || err == ENOSPC || err == EDQUOT || err == EROFS; }

Result<void> DeleteTree(const std::string& native, const Path& path, const CancellationToken& cancel);

// Xoá một mục (không đi theo symlink). Gỡ cờ khoá (chflags uchg) nếu cần, như Finder khi người dùng đồng ý.
int RemoveOne(const std::string& p, const struct stat& st, bool directory) {
    auto attempt = [&] { return directory ? rmdir(p.c_str()) : unlink(p.c_str()); };
    if (attempt() == 0) return 0;
    const int err = errno;
    if (err == EPERM && (st.st_flags & (UF_IMMUTABLE | UF_APPEND))) {
        if (lchflags(p.c_str(), st.st_flags & ~(UF_IMMUTABLE | UF_APPEND)) == 0 && attempt() == 0) return 0;
    }
    return err;
}

Result<void> DeleteTree(const std::string& native, const Path& path, const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);
    struct stat st;
    if (lstat(native.c_str(), &st) != 0) return FailErrno(errno, path);
    if (!S_ISDIR(st.st_mode)) {   // file, symlink (không đi theo)
        if (const int err = RemoveOne(native, st, false)) return FailErrno(err, path);
        return {};
    }
    // Đọc hết tên trước rồi mới xoá: xoá trong lúc readdir có thể bỏ sót mục trên một số hệ thống file.
    std::vector<std::string> names;
    {
        DIR* d = opendir(native.c_str());
        if (!d) return FailErrno(errno, path);
        while (dirent* de = readdir(d)) {
            if (IsDotEntry(de->d_name)) continue;
            names.emplace_back(de->d_name, de->d_namlen);
        }
        closedir(d);
    }
    for (const std::string& name : names) {
        auto r = DeleteTree(native + "/" + name, path.Join(name), cancel);
        if (!r) return r;
    }
    if (const int err = RemoveOne(native, st, true)) return FailErrno(err, path);
    return {};
}

FsError ErrorFromNSError(NSError* error, const Path& path) {
    FsError e;
    e.path = path;
    e.code = FsErrorCode::Unknown;
    if (!error) return e;
    e.nativeCode = error.code;
    if (const char* msg = error.localizedDescription.UTF8String) e.nativeMessage = msg;
    NSError* underlying = error.userInfo[NSUnderlyingErrorKey];
    if (underlying && [underlying.domain isEqualToString:NSPOSIXErrorDomain]) {
        e.code = MapErrno(static_cast<int>(underlying.code));
    } else if ([error.domain isEqualToString:NSPOSIXErrorDomain]) {
        e.code = MapErrno(static_cast<int>(error.code));
    }
    if ([error.domain isEqualToString:NSCocoaErrorDomain]) {
        switch (error.code) {
        case NSFileNoSuchFileError:
        case NSFileReadNoSuchFileError: e.code = FsErrorCode::NotFound; break;
        case NSFileWriteNoPermissionError:
        case NSFileReadNoPermissionError:
        case NSFileWriteVolumeReadOnlyError: e.code = FsErrorCode::AccessDenied; break;
        case NSFileWriteOutOfSpaceError: e.code = FsErrorCode::DiskFull; break;
        case NSFileWriteFileExistsError: e.code = FsErrorCode::AlreadyExists; break;
        case NSFileLockingError: e.code = FsErrorCode::InUse; break;
        case NSFeatureUnsupportedError: e.code = FsErrorCode::NotSupported; break;
        case NSUserCancelledError: e.code = FsErrorCode::Cancelled; break;
        default: break;
        }
    }
    return e;
}

bool IsNetworkFs(const char* type) {
    static constexpr const char* kNet[] = {"smbfs", "afpfs", "nfs", "webdav", "cifs", "ftp", "macfuse_net"};
    for (const char* n : kNet)
        if (std::strcmp(type, n) == 0) return true;
    return false;
}

// "/dev/disk3s1s1" → "disk3": các volume APFS cùng container (cùng ổ) chung một lane.
Utf8 WholeDiskOf(const char* mntFrom) {
    std::string_view s(mntFrom);
    if (s.compare(0, 5, "/dev/") != 0) return {};
    s.remove_prefix(5);
    if (s.compare(0, 4, "disk") != 0) return {};
    size_t i = 4;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    if (i == 4) return {};
    return Utf8(s.substr(0, i));
}

} // namespace

// ---------------------------------------------------------------------------
// MacFileSystem
// ---------------------------------------------------------------------------

Utf8 MacFileSystem::PathKey(const Path& path) const { return PathKeyOf(path); }

Result<DirectorySnapshot> MacFileSystem::Enumerate(const Path& dir, const CancellationToken& cancel) {
    if (IsComputer(dir)) return EnumerateComputer(dir);
    if (IsTagPath(dir)) return EnumerateTag(dir, cancel);
    if (IsVirtual(dir)) return MakeFsError(FsErrorCode::NotFound, dir);

    const int fd = open(dir.Str().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return FailErrno(errno, dir);
    DIR* d = fdopendir(fd);
    if (!d) {
        const int err = errno;
        close(fd);
        return FailErrno(err, dir);
    }

    DirectorySnapshot snap;
    snap.path = dir;
    size_t count = 0;
    int firstError = 0;
    for (;;) {
        errno = 0;
        dirent* de = readdir(d);
        if (!de) {
            if (errno != 0) firstError = errno;
            break;
        }
        if ((++count & 255) == 0 && cancel.IsCancelled()) {
            closedir(d);
            return MakeFsError(FsErrorCode::Cancelled, dir);
        }
        if (IsDotEntry(de->d_name)) continue;
        struct stat st;
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT && firstError == 0) firstError = errno;   // ENOENT: vừa bị xoá
            continue;
        }
        const std::string_view name(de->d_name, de->d_namlen);
        const bool linkDir = S_ISLNK(st.st_mode) && LinkTargetIsDir(dirfd(d), de->d_name);
        AppendEntry(snap, name, name, st, linkDir);
    }
    closedir(d);
    if (firstError != 0) snap.partialError = MakeErrnoError(firstError, dir);
    return snap;
}

Result<FileEntryDetails> MacFileSystem::Stat(const Path& path) {
    FileEntryDetails d;
    d.path = path;
    if (IsVirtual(path)) {
        if (!IsComputer(path) && TagOfPath(path).empty()) return MakeFsError(FsErrorCode::NotFound, path);
        d.flags = EntryFlag_Directory;
        return d;
    }
    struct stat st;
    if (lstat(path.Str().c_str(), &st) != 0) return FailErrno(errno, path);
    bool linkDir = false;
    if (S_ISLNK(st.st_mode)) {
        struct stat t;
        linkDir = stat(path.Str().c_str(), &t) == 0 && S_ISDIR(t.st_mode);
    }
    d.flags = FlagsFromStat(path.FileName(), st, linkDir);
    if (path.IsRoot()) d.flags = static_cast<uint16_t>((d.flags & ~EntryFlag_Package) | EntryFlag_Directory);
    d.size = S_ISREG(st.st_mode) ? static_cast<uint64_t>(st.st_size) : 0;
    d.createdTime = TimespecToUnix100ns(st.st_birthtimespec);
    d.modifiedTime = TimespecToUnix100ns(st.st_mtimespec);
    return d;
}

Result<void> MacFileSystem::ReadContent(const Path& path, uint64_t maxBytes,
                                        const std::function<bool(std::string_view)>& sink,
                                        const CancellationToken& cancel) {
    const int fd = open(path.Str().c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FailErrno(errno, path);
    (void)fcntl(fd, F_RDAHEAD, 1);
    std::string buffer(256 * 1024, char{});
    uint64_t total = 0;
    while (total < maxBytes) {
        if (cancel.IsCancelled()) {
            close(fd);
            return MakeFsError(FsErrorCode::Cancelled, path);
        }
        const size_t want = static_cast<size_t>(std::min<uint64_t>(buffer.size(), maxBytes - total));
        const ssize_t got = read(fd, buffer.data(), want);
        if (got < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            close(fd);
            return FailErrno(err, path);
        }
        if (got == 0) break;
        total += static_cast<uint64_t>(got);
        if (!sink(std::string_view(buffer.data(), static_cast<size_t>(got)))) break;
    }
    close(fd);
    return {};
}

Result<VolumeInfo> MacFileSystem::GetVolume(const Path& path) {
    if (IsVirtual(path)) return MakeFsError(FsErrorCode::NotSupported, path);
    struct statfs sf;
    if (statfs(path.Str().c_str(), &sf) != 0) return FailErrno(errno, path);

    VolumeInfo v;
    v.volumeId = sf.f_mntonname;
    v.totalBytes = static_cast<uint64_t>(sf.f_blocks) * sf.f_bsize;
    v.freeBytes = static_cast<uint64_t>(sf.f_bavail) * sf.f_bsize;
    v.supportsClone = std::strcmp(sf.f_fstypename, "apfs") == 0;
    if (IsNetworkFs(sf.f_fstypename)) {
        v.kind = VolumeKind::Network;
        v.physicalId = Utf8("net:") + sf.f_mntfromname;   // mỗi share một lane
        return v;
    }
    const Utf8 disk = WholeDiskOf(sf.f_mntfromname);
    v.physicalId = disk.empty() ? v.volumeId : disk;
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithFileSystemRepresentation:sf.f_mntonname isDirectory:YES relativeToURL:nil];
        NSDictionary* values = [url resourceValuesForKeys:@[
            NSURLVolumeIsInternalKey, NSURLVolumeIsRemovableKey, NSURLVolumeIsEjectableKey
        ]
                                                    error:nil];
        if ([values[NSURLVolumeIsInternalKey] boolValue]) v.kind = VolumeKind::Ssd;
        else if ([values[NSURLVolumeIsRemovableKey] boolValue] || [values[NSURLVolumeIsEjectableKey] boolValue])
            v.kind = VolumeKind::Removable;
        else if (std::strcmp(sf.f_fstypename, "devfs") == 0 || std::strcmp(sf.f_fstypename, "autofs") == 0)
            v.kind = VolumeKind::Virtual;
    }
    return v;
}

Result<void> MacFileSystem::Copy(const Path& src, const Path& dst, const CopyOptions& options, IProgressSink& progress,
                                 const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
    struct stat ss;
    if (stat(src.Str().c_str(), &ss) != 0) return FailErrno(errno, src);   // đi theo symlink: copy nội dung
    const bool package = S_ISDIR(ss.st_mode);
    if (package && !IsPackageName(src.FileName())) return MakeFsError(FsErrorCode::NotSupported, src);

    struct stat ds;
    const bool exists = lstat(dst.Str().c_str(), &ds) == 0;
    if (exists && (S_ISDIR(ds.st_mode) || !options.overwrite)) return MakeFsError(FsErrorCode::AlreadyExists, dst);

    // Ghi đè: copy ra tên tạm rồi rename() thay thế (nguyên tử) — file cũ còn nguyên nếu copy hỏng.
    static std::atomic<unsigned> counter{0};
    const std::string target =
        exists ? dst.Str() + ".explorerplus-" + std::to_string(getpid()) + "-" + std::to_string(++counter) : dst.Str();
    std::string source = src.Str();
    if (char real[PATH_MAX]; !package && realpath(src.Str().c_str(), real)) source = real;

    CopyContext ctx{&progress, &cancel, static_cast<uint64_t>(package ? 0 : ss.st_size), !package};
    copyfile_state_t state = copyfile_state_alloc();
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, reinterpret_cast<const void*>(&CopyCallback));
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &ctx);
    copyfile_flags_t flags = package ? (COPYFILE_ALL | COPYFILE_RECURSIVE | COPYFILE_NOFOLLOW)
                                     : (COPYFILE_ALL | COPYFILE_EXCL | COPYFILE_NOFOLLOW_SRC);
    if (!package && options.preferClone) flags |= COPYFILE_CLONE;   // không clone được thì tự copy thường
    const int r = copyfile(source.c_str(), target.c_str(), state, flags);
    const int err = r == 0 ? 0 : errno;
    copyfile_state_free(state);

    auto cleanup = [&] {
        if (package) (void)DeleteTree(target, dst, CancellationToken{});
        else unlink(target.c_str());
    };
    if (r != 0 || cancel.IsCancelled()) {
        // Đích đã có từ trước (không phải do lần copy này tạo) thì không được xoá.
        if (!(err == EEXIST && !exists)) cleanup();
        if (cancel.IsCancelled() || err == ECANCELED) return MakeFsError(FsErrorCode::Cancelled, dst);
        return FailErrno(err, DestinationRelated(err) ? dst : src);
    }
    if (!package) progress.OnProgress(ctx.total, ctx.total);   // clone thành công không gọi callback tiến độ
    if (exists && rename(target.c_str(), dst.Str().c_str()) != 0) {
        const int renameErr = errno;
        cleanup();
        return FailErrno(renameErr, dst);
    }
    return {};
}

Result<void> MacFileSystem::Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink&,
                                 const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
    struct stat ss;
    if (lstat(src.Str().c_str(), &ss) != 0) return FailErrno(errno, src);
    struct stat ds;
    if (lstat(dst.Str().c_str(), &ds) == 0) {
        const bool sameItem = ds.st_dev == ss.st_dev && ds.st_ino == ss.st_ino;   // chỉ đổi hoa/thường
        if (!sameItem && (!options.overwrite || S_ISDIR(ds.st_mode) || S_ISDIR(ss.st_mode)))
            return MakeFsError(FsErrorCode::AlreadyExists, dst);
        if (sameItem) {
            if (rename(src.Str().c_str(), dst.Str().c_str()) != 0) return FailErrno(errno, src);
            return {};
        }
    }
    // Khác volume → EXDEV → NotSupported: JobQueue tự copy + xoá.
    const unsigned flags = options.overwrite ? 0u : RENAME_EXCL;
    if (renamex_np(src.Str().c_str(), dst.Str().c_str(), flags) != 0) {
        const int err = errno;
        return FailErrno(err, DestinationRelated(err) ? dst : src);
    }
    return {};
}

Result<void> MacFileSystem::CopyLink(const Path& src, const Path& dst) {
    char target[PATH_MAX + 1];
    const ssize_t n = readlink(src.Str().c_str(), target, PATH_MAX);
    if (n < 0) return FailErrno(errno == EINVAL ? EINVAL : errno, src);
    target[n] = '\0';
    if (symlink(target, dst.Str().c_str()) != 0) return FailErrno(errno, dst);
    return {};
}

Result<void> MacFileSystem::Trash(const Path& path) {
    struct stat st;
    if (lstat(path.Str().c_str(), &st) != 0) return FailErrno(errno, path);
    @autoreleasepool {
        NSURL* url = [NSURL fileURLWithFileSystemRepresentation:path.Str().c_str()
                                                    isDirectory:S_ISDIR(st.st_mode)
                                                  relativeToURL:nil];
        NSError* error = nil;
        if (![[NSFileManager defaultManager] trashItemAtURL:url resultingItemURL:nil error:&error]) {
            FsError e = ErrorFromNSError(error, path);
            if (e.code == FsErrorCode::NotSupported && e.nativeMessage.empty())
                e.nativeMessage = "This volume has no Trash";
            return MakeUnexpected(e);
        }
    }
    return {};
}

Result<void> MacFileSystem::Delete(const Path& path, const CancellationToken& cancel) {
    if (IsVirtual(path)) return MakeFsError(FsErrorCode::NotSupported, path);
    return DeleteTree(path.Str(), path, cancel);
}

Result<void> MacFileSystem::MakeDirectory(const Path& path) {
    if (mkdir(path.Str().c_str(), 0777) != 0) return FailErrno(errno, path);
    return {};
}

Result<void> MacFileSystem::Rename(const Path& path, std::string_view newName) {
    if (newName.empty() || newName == "." || newName == ".." || newName.find('/') != std::string_view::npos ||
        newName.find('\0') != std::string_view::npos)
        return MakeFsError(FsErrorCode::InvalidName, path);
    const auto parent = path.Parent();
    if (!parent) return MakeFsError(FsErrorCode::InvalidName, path);
    const Path dst = parent->Join(newName);
    if (dst == path) return {};
    struct stat ss, ds;
    if (lstat(path.Str().c_str(), &ss) != 0) return FailErrno(errno, path);
    if (lstat(dst.Str().c_str(), &ds) == 0) {
        if (ds.st_dev != ss.st_dev || ds.st_ino != ss.st_ino) return MakeFsError(FsErrorCode::AlreadyExists, dst);
        // Cùng một mục (volume không phân biệt hoa thường): chỉ đổi hoa/thường.
        if (rename(path.Str().c_str(), dst.Str().c_str()) != 0) return FailErrno(errno, path);
        return {};
    }
    if (renamex_np(path.Str().c_str(), dst.Str().c_str(), RENAME_EXCL) != 0) return FailErrno(errno, path);
    return {};
}
