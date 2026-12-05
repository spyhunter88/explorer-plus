#include "win32/Win32FileSystem.h"

#include "win32/Win32Util.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <map>
#include <cwctype>

using Microsoft::WRL::ComPtr;
using namespace win32;

namespace {

// ---------------------------------------------------------------------------
// Liệt kê
// ---------------------------------------------------------------------------

bool IsDotEntry(const wchar_t* name) noexcept {
    return name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'));
}

uint32_t Fnv1a(std::wstring_view s) noexcept {
    uint32_t h = 2166136261u;
    for (wchar_t c : s) {
        h ^= static_cast<uint32_t>(std::towlower(c));
        h *= 16777619u;
    }
    return h;
}

// Nhóm icon dùng chung theo phần mở rộng. Các loại có icon riêng từng file → kIconClassOwn.
uint32_t IconClassFor(std::wstring_view name, DWORD attributes) noexcept {
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        // desktop.ini (thư mục tuỳ biến icon) yêu cầu thư mục có thuộc tính ReadOnly hoặc System.
        if (attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM)) return kIconClassOwn;
        return kIconClassFolder;
    }
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos || dot == 0) return kIconClassNoExtension;
    const std::wstring_view ext = name.substr(dot + 1);

    static constexpr std::wstring_view kOwnIcon[] = {L"exe", L"lnk", L"ico", L"cur", L"ani", L"url",
                                                     L"scr", L"msc", L"appref-ms", L"cpl"};
    for (auto own : kOwnIcon) {
        if (ext.size() == own.size() &&
            std::equal(ext.begin(), ext.end(), own.begin(),
                       [](wchar_t a, wchar_t b) { return std::towlower(a) == b; }))
            return kIconClassOwn;
    }
    uint32_t h = Fnv1a(ext);
    if (h <= kIconClassNoExtension) h += kIconClassNoExtension + 1;
    return h;
}

void AppendEntry(DirectorySnapshot& snap, const WIN32_FIND_DATAW& fd, std::string& keyBuffer) {
    const std::wstring_view wname(fd.cFileName);
    const Utf8 name = Narrow(wname);

    FileEntry e;
    e.nameOffset = static_cast<uint32_t>(snap.nameArena.size());
    e.nameLength = static_cast<uint16_t>(name.size());
    e.flags = FlagsFromAttributes(fd.dwFileAttributes,
                                  (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? fd.dwReserved0 : 0);
    e.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
    e.modifiedTime = FileTimeToUnix100ns(fd.ftLastWriteTime);
    e.iconClass = IconClassFor(wname, fd.dwFileAttributes);
    snap.nameArena.append(name);

    // Khoá sắp xếp giống Explorer: không phân biệt hoa thường, dãy số so như số.
    const int n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
                                wname.data(), static_cast<int>(wname.size()),
                                reinterpret_cast<LPWSTR>(keyBuffer.data()), static_cast<int>(keyBuffer.size()),
                                nullptr, nullptr, 0);
    if (n > 0) {
        size_t len = static_cast<size_t>(n);
        while (len > 0 && keyBuffer[len - 1] == '\0') --len;   // bỏ byte kết thúc
        e.sortKeyOffset = static_cast<uint32_t>(snap.sortKeyArena.size());
        e.sortKeyLength = static_cast<uint16_t>(std::min<size_t>(len, 0xFFFF));
        snap.sortKeyArena.append(keyBuffer.data(), e.sortKeyLength);
    }
    snap.entries.push_back(e);
}

// ---------------------------------------------------------------------------
// Copy
// ---------------------------------------------------------------------------

struct CopyProgressContext {
    IProgressSink*           sink;
    const CancellationToken* cancel;
};

DWORD CALLBACK CopyProgressRoutine(LARGE_INTEGER total, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER,
                                   DWORD, DWORD, HANDLE, HANDLE, LPVOID data) {
    auto* ctx = static_cast<CopyProgressContext*>(data);
    // Sink có thể chặn ở đây khi job bị tạm dừng.
    ctx->sink->OnProgress(static_cast<uint64_t>(transferred.QuadPart), static_cast<uint64_t>(total.QuadPart));
    // PROGRESS_CANCEL: CopyFileEx dừng và xoá file đích ghi dở.
    return ctx->cancel->IsCancelled() ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

bool DestinationRelated(DWORD error) noexcept {
    return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS || error == ERROR_DISK_FULL ||
           error == ERROR_HANDLE_DISK_FULL;
}

// ---------------------------------------------------------------------------
// Delete
// ---------------------------------------------------------------------------

Result<void> DeleteTree(const std::wstring& native, const Path& path, const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);

    const DWORD a = GetFileAttributesW(native.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return Fail(GetLastError(), path);

    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(native.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
        if (!DeleteFileW(native.c_str())) return Fail(GetLastError(), path);
        return {};
    }

    // Junction / symlink thư mục: chỉ xoá liên kết, TUYỆT ĐỐI không đi vào bên trong. Reparse point khác
    // (thư mục đám mây, dedup...) là thư mục thật: xoá nội dung. Không đọc được tag → coi là liên kết.
    bool descend = !(a & FILE_ATTRIBUTE_REPARSE_POINT);
    if (!descend) {
        const auto tag = ReparseTagOf(native);
        descend = tag && *tag != 0 && !IsReparseTagNameSurrogate(*tag);
    }
    if (descend) {
        WIN32_FIND_DATAW fd;
        FindHandle find(FindFirstFileExW((native + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                         nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (find.Get() == INVALID_HANDLE_VALUE) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND) return Fail(err, path);
        } else {
            do {
                if (IsDotEntry(fd.cFileName)) continue;
                auto r = DeleteTree(native + L"\\" + fd.cFileName, path.Join(Narrow(fd.cFileName)), cancel);
                if (!r) return r;
            } while (FindNextFileW(find.Get(), &fd));
        }
    }

    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(native.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
    if (!RemoveDirectoryW(native.c_str())) return Fail(GetLastError(), path);
    return {};
}

FsError ErrorFromHResult(HRESULT hr, const Path& path) {
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return MakeError(HRESULT_CODE(hr), path);
    FsError e;
    e.code = FsErrorCode::Unknown;
    e.path = path;
    e.nativeCode = hr;
    return e;
}

std::wstring VolumeRootOf(const Path& path) {
    const std::wstring shell = ToShellPath(path);
    wchar_t root[MAX_PATH + 1] = {};
    if (!GetVolumePathNameW(shell.c_str(), root, MAX_PATH)) return {};
    return root;
}

Utf8 ToLowerUtf8(const std::wstring& w) {
    std::wstring lower = w;
    for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
    return Narrow(lower);
}

} // namespace

// ---------------------------------------------------------------------------
// Win32FileSystem
// ---------------------------------------------------------------------------

// Thư mục ảo "This PC": mỗi ổ có ký tự là một mục thư mục tên "C:", size = dung lượng ổ.
static DirectorySnapshot EnumerateThisPc(const Path& dir) {
    DirectorySnapshot snap;
    snap.path = dir;
    DWORD oldMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &oldMode);
    std::string keyBuffer(2048, '\0');
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        const wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;
        WIN32_FIND_DATAW fd{};
        fd.dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
        fd.cFileName[0] = root[0];
        fd.cFileName[1] = L':';
        ULARGE_INTEGER freeBytes{}, total{};
        if (type != DRIVE_REMOTE && GetDiskFreeSpaceExW(root, &freeBytes, &total, nullptr)) {
            fd.nFileSizeLow = total.LowPart;
            fd.nFileSizeHigh = total.HighPart;
        }
        AppendEntry(snap, fd, keyBuffer);
        snap.entries.back().iconClass = kIconClassOwn;   // icon riêng từng ổ
    }
    SetThreadErrorMode(oldMode, nullptr);
    return snap;
}

Win32FileSystem::Win32FileSystem() = default;
Win32FileSystem::~Win32FileSystem() = default;

Utf8 Win32FileSystem::PathKey(const Path& path) const { return PathKeyOf(path); }

Utf8 Win32FileSystem::IoDomain(const Path& path) const {
    const Utf8 key = PathKeyOf(path);
    if (const Utf8 root = SyncRootKeyOf(key); !root.empty()) return Utf8(kCloudDomainPrefix) + root;
    return key.substr(0, PathRootLength(key));
}

Result<DirectorySnapshot> Win32FileSystem::Enumerate(const Path& dir, const CancellationToken& cancel) {
    if (IsThisPc(dir)) return EnumerateThisPc(dir);
    const std::wstring native = ToNativePath(dir);
    const DWORD attributes = GetFileAttributesW(native.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return Fail(GetLastError(), dir);
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return MakeFsError(FsErrorCode::InvalidName, dir);

    std::wstring pattern = native;
    if (pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');

    DirectorySnapshot snap;
    snap.path = dir;

    WIN32_FIND_DATAW fd;
    FindHandle find(FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH));
    if (find.Get() == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) return snap;   // thư mục gốc rỗng không có "." và ".."
        return Fail(err, dir);
    }

    std::string keyBuffer(2048, '\0');
    size_t count = 0;
    do {
        if ((++count & 255) == 0 && cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dir);
        if (IsDotEntry(fd.cFileName)) continue;
        AppendEntry(snap, fd, keyBuffer);
    } while (FindNextFileW(find.Get(), &fd));

    const DWORD err = GetLastError();
    if (err != ERROR_NO_MORE_FILES) snap.partialError = MakeError(err, dir);
    return snap;
}

Result<void> Win32FileSystem::ReadContent(const Path& path, uint64_t maxBytes,
                                          const std::function<bool(std::string_view)>& sink,
                                          const CancellationToken& cancel) {
    // Đọc thuộc tính không tải file về; mở file placeholder để đọc thì có.
    const DWORD attributes = GetFileAttributesW(ToNativePath(path).c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (FlagsFromAttributes(attributes, 1) & EntryFlag_Offline))
        return MakeFsError(FsErrorCode::NotSupported, path);
    // FILE_FLAG_SEQUENTIAL_SCAN: gợi ý cache đọc trước. Chia sẻ cả ghi/xoá để không cản ứng dụng khác.
    UniqueHandle file(CreateFileW(ToNativePath(path).c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.Valid()) return Fail(GetLastError(), path);
    std::string buffer(256 * 1024, char{});
    uint64_t total = 0;
    while (total < maxBytes) {
        if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, path);
        const DWORD want = static_cast<DWORD>(std::min<uint64_t>(buffer.size(), maxBytes - total));
        DWORD got = 0;
        if (!ReadFile(file.Get(), buffer.data(), want, &got, nullptr)) return Fail(GetLastError(), path);
        if (got == 0) break;
        total += got;
        if (!sink(std::string_view(buffer.data(), got))) break;
    }
    return {};
}

Result<FileEntryDetails> Win32FileSystem::Stat(const Path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(ToNativePath(path).c_str(), GetFileExInfoStandard, &data))
        return Fail(GetLastError(), path);
    FileEntryDetails d;
    d.path = path;
    const std::optional<DWORD> tag =
        (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? ReparseTagOf(ToNativePath(path)) : DWORD{0};
    d.flags = FlagsFromAttributes(data.dwFileAttributes, tag.value_or(0));
    d.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    d.createdTime = FileTimeToUnix100ns(data.ftCreationTime);
    d.modifiedTime = FileTimeToUnix100ns(data.ftLastWriteTime);
    return d;
}

Result<VolumeInfo> Win32FileSystem::GetVolume(const Path& path) {
    const std::wstring root = VolumeRootOf(path);
    if (root.empty()) return Fail(GetLastError(), path);

    VolumeInfo v;
    const UINT driveType = GetDriveTypeW(root.c_str());

    wchar_t guid[64] = {};
    const bool hasGuid = GetVolumeNameForVolumeMountPointW(root.c_str(), guid, 64) != FALSE;
    v.volumeId = hasGuid ? Narrow(guid) : ToLowerUtf8(root);

    if (driveType == DRIVE_REMOTE) {
        v.kind = VolumeKind::Network;
        v.physicalId = "net:" + ToLowerUtf8(root);   // mỗi share một lane
    } else if (const Utf8 syncRoot = SyncRootKeyOf(PathKeyOf(path)); !syncRoot.empty()) {
        // Thư mục đồng bộ cloud / điện thoại nằm trên ổ cục bộ nhưng tốc độ là của mạng: lane riêng, để copy vào
        // điện thoại không bắt các job khác trên cùng ổ phải chờ.
        v.kind = VolumeKind::Network;
        v.physicalId = Utf8(kCloudDomainPrefix) + syncRoot;
    } else {
        // Mở volume với quyền 0 (không cần admin) để hỏi ổ vật lý và loại ổ.
        std::wstring device;
        if (hasGuid) {
            device = guid;
            if (!device.empty() && device.back() == L'\\') device.pop_back();
        } else {
            device = L"\\\\.\\" + root.substr(0, 2);
        }
        UniqueHandle volume(CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        OPEN_EXISTING, 0, nullptr));

        STORAGE_DEVICE_NUMBER number{};
        DWORD bytes = 0;
        if (volume.Valid() && DeviceIoControl(volume.Get(), IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number,
                                              sizeof(number), &bytes, nullptr)) {
            v.physicalId = "PhysicalDrive" + std::to_string(number.DeviceNumber);
        } else {
            v.physicalId = v.volumeId;   // volume trải nhiều ổ (Storage Spaces...) → coi như một ổ riêng
        }

        switch (driveType) {
        case DRIVE_REMOVABLE:
        case DRIVE_CDROM:
            v.kind = VolumeKind::Removable;
            break;
        case DRIVE_RAMDISK:
            v.kind = VolumeKind::Virtual;
            break;
        case DRIVE_FIXED: {
            v.kind = VolumeKind::Unknown;
            STORAGE_PROPERTY_QUERY query{};
            query.PropertyId = StorageDeviceSeekPenaltyProperty;
            query.QueryType = PropertyStandardQuery;
            DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
            if (volume.Valid() && DeviceIoControl(volume.Get(), IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                                                  &seek, sizeof(seek), &bytes, nullptr) &&
                bytes >= sizeof(seek)) {
                v.kind = seek.IncursSeekPenalty ? VolumeKind::Hdd : VolumeKind::Ssd;
            }
            break;
        }
        default:
            v.kind = VolumeKind::Unknown;
            break;
        }
    }

    ULARGE_INTEGER freeForUser{}, total{};
    if (GetDiskFreeSpaceExW(root.c_str(), &freeForUser, &total, nullptr)) {
        v.freeBytes = freeForUser.QuadPart;
        v.totalBytes = total.QuadPart;
    }

    DWORD fsFlags = 0;
    if (GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0)) {
#ifdef FILE_SUPPORTS_BLOCK_REFCOUNTING
        v.supportsClone = (fsFlags & FILE_SUPPORTS_BLOCK_REFCOUNTING) != 0;
#endif
    }
    return v;
}

Result<void> Win32FileSystem::Copy(const Path& src, const Path& dst, const CopyOptions& options,
                                   IProgressSink& progress, const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
    const std::wstring nsrc = ToNativePath(src);
    const std::wstring ndst = ToNativePath(dst);

    WIN32_FILE_ATTRIBUTE_DATA sa;
    if (!GetFileAttributesExW(nsrc.c_str(), GetFileExInfoStandard, &sa)) return Fail(GetLastError(), src);
    if (sa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return MakeFsError(FsErrorCode::NotSupported, src);

    const DWORD da = GetFileAttributesW(ndst.c_str());
    if (da != INVALID_FILE_ATTRIBUTES && ((da & FILE_ATTRIBUTE_DIRECTORY) || !options.overwrite))
        return MakeFsError(FsErrorCode::AlreadyExists, dst);

    const uint64_t size = (static_cast<uint64_t>(sa.nFileSizeHigh) << 32) | sa.nFileSizeLow;
    DWORD flags = options.overwrite ? 0 : COPY_FILE_FAIL_IF_EXISTS;
    if (size >= (256ull << 20)) flags |= COPY_FILE_NO_BUFFERING;   // file lớn: tránh làm đầy cache hệ thống

    CopyProgressContext ctx{&progress, &cancel};
    BOOL cancelFlag = FALSE;
    if (!ShouldStage(dst)) {
        if (!CopyFileExW(nsrc.c_str(), ndst.c_str(), CopyProgressRoutine, &ctx, &cancelFlag, flags)) {
            const DWORD err = GetLastError();
            if (err == ERROR_REQUEST_ABORTED || cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
            return Fail(err, DestinationRelated(err) ? dst : src);
        }
        return {};
    }

    // Đích chậm / dễ đứt (mạng, cloud): ghi vào file tạm rồi đổi tên.
    const std::wstring temp = ndst + std::wstring(kStagingSuffix);
    Journal('+', temp);
    DeleteFileW(temp.c_str());   // file tạm sót từ lần trước (cùng tên đích)
    auto dropTemp = [&] {
        // CopyFileEx đã tự xoá khi bị huỷ; khi lỗi giữa chừng (mất mạng) có thể còn. Không xoá được → để trong
        // nhật ký, CleanupStaging dọn sau.
        if (DeleteFileW(temp.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)
            Journal('-', temp);
    };
    if (!CopyFileExW(nsrc.c_str(), temp.c_str(), CopyProgressRoutine, &ctx, &cancelFlag,
                     flags & ~static_cast<DWORD>(COPY_FILE_FAIL_IF_EXISTS))) {
        const DWORD err = GetLastError();
        dropTemp();
        if (err == ERROR_REQUEST_ABORTED || cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
        return Fail(err, DestinationRelated(err) ? dst : src);
    }
    if (cancel.IsCancelled()) {
        dropTemp();
        return MakeFsError(FsErrorCode::Cancelled, dst);
    }
    // Không ghi đè: MoveFileEx không cờ REPLACE_EXISTING trả ERROR_ALREADY_EXISTS nếu ai đó vừa tạo đích.
    if (!MoveFileExW(temp.c_str(), ndst.c_str(), options.overwrite ? MOVEFILE_REPLACE_EXISTING : 0)) {
        const DWORD err = GetLastError();
        dropTemp();
        return Fail(err, dst);
    }
    Journal('-', temp);
    return {};
}

bool Win32FileSystem::ShouldStage(const Path& dst) const {
    if (stageAll_) return true;
    const Utf8 key = PathKeyOf(dst);
    if (key.rfind("//", 0) == 0) return true;   // UNC
    if (!SyncRootKeyOf(key).empty()) return true;
    if (key.size() >= 2 && key[1] == ':') {
        const wchar_t root[4] = {static_cast<wchar_t>(key[0]), L':', L'\\', L'\0'};
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    return false;
}

void Win32FileSystem::SetStagingJournalDir(const Path& dir) {
    std::lock_guard lock(journalMutex_);
    journalDir_ = dir;
    journal_ = dir.Empty() ? Path() : dir.Join(std::to_string(GetCurrentProcessId()) + ".txt");
    journalHandle_.reset();
    if (!dir.Empty()) CreateDirectoryW(ToNativePath(dir).c_str(), nullptr);
}

// Mỗi dòng: '+' hoặc '-', rồi đường dẫn native (UTF-8). Chỉ ghi nối; CleanupStaging gộp lại.
void Win32FileSystem::Journal(char op, const std::wstring& tempNative) {
    std::lock_guard lock(journalMutex_);
    if (journal_.Empty()) return;
    // Mở một lần, giữ tới hết tiến trình (copy hàng nghìn file nhỏ: mỗi file hai dòng).
    if (!journalHandle_)
        journalHandle_ = std::make_unique<UniqueHandle>(CreateFileW(ToNativePath(journal_).c_str(), FILE_APPEND_DATA,
                                                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!journalHandle_->Valid()) return;
    const std::string line = std::string(1, op) + Narrow(tempNative) + "\n";
    DWORD written = 0;
    WriteFile(journalHandle_->Get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

namespace {

// Tiến trình `pid` còn chạy? (pid bị tái sử dụng → coi là còn: chỉ làm việc dọn bị hoãn, không bao giờ xoá nhầm.)
bool ProcessAlive(DWORD pid) {
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h.Valid()) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    return GetExitCodeProcess(h.Get(), &code) && code == STILL_ACTIVE;
}

// File tạm còn mở (có '+' mà chưa có '-') trong một nhật ký, theo thứ tự xuất hiện.
std::vector<std::wstring> OpenStagingEntries(const std::string& text) {
    std::vector<std::string> open;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 2) continue;
        const std::string p = line.substr(1);
        const auto it = std::find(open.begin(), open.end(), p);
        if (line[0] == '+' && it == open.end()) open.push_back(p);
        else if (line[0] == '-' && it != open.end()) open.erase(it);
    }
    std::vector<std::wstring> out;
    for (const std::string& p : open) out.push_back(Widen(p));
    return out;
}

} // namespace

size_t Win32FileSystem::CleanupStaging() {
    Path dir;
    {
        std::lock_guard lock(journalMutex_);
        dir = journalDir_;
    }
    if (dir.Empty()) return 0;
    // Mỗi tiến trình (mỗi cửa sổ) ghi nhật ký riêng <pid>.txt; chỉ dọn nhật ký của tiến trình đã kết thúc, nên
    // không bao giờ xoá file tạm của một lần copy đang chạy ở cửa sổ khác.
    std::vector<std::pair<std::wstring, DWORD>> journals;
    const std::wstring native = ToNativePath(dir);
    WIN32_FIND_DATAW fd;
    {
        FindHandle find(FindFirstFileExW((native + L"\\*.txt").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                         nullptr, 0));
        if (find.Get() == INVALID_HANDLE_VALUE) return 0;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const DWORD pid = wcstoul(fd.cFileName, nullptr, 10);
            if (pid != 0 && pid != GetCurrentProcessId() && !ProcessAlive(pid))
                journals.emplace_back(native + L"\\" + fd.cFileName, pid);
        } while (FindNextFileW(find.Get(), &fd));
    }
    size_t removed = 0;
    for (const auto& [journal, pid] : journals) {
        std::string text;
        if (!ReadWholeFile(FromNativePath(journal), text)) continue;
        std::string keep;
        for (const std::wstring& p : OpenStagingEntries(text)) {
            // An toàn: chỉ xoá đúng loại file do Copy tạo ra.
            if (p.size() <= kStagingSuffix.size() ||
                p.compare(p.size() - kStagingSuffix.size(), kStagingSuffix.size(), kStagingSuffix) != 0)
                continue;
            if (DeleteFileW(p.c_str())) {
                ++removed;
            } else {
                const DWORD err = GetLastError();
                if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND && err != ERROR_INVALID_NAME)
                    keep += "+" + Narrow(p) + "\n";   // share chưa nối lại: lần sau dọn tiếp
            }
        }
        if (keep.empty()) DeleteFileW(journal.c_str());
        else WriteFileAtomic(FromNativePath(journal), keep);
    }
    return removed;
}

// Symlink file: CopyFileExW(COPY_FILE_COPY_SYMLINK). Symlink thư mục / junction: đọc dữ liệu reparse của nguồn
// (FSCTL_GET_REPARSE_POINT) rồi ghi y nguyên vào một thư mục rỗng mới tạo (FSCTL_SET_REPARSE_POINT).
Result<void> Win32FileSystem::CopyLink(const Path& src, const Path& dst) {
    const std::wstring nsrc = ToNativePath(src);
    const std::wstring ndst = ToNativePath(dst);
    const DWORD sa = GetFileAttributesW(nsrc.c_str());
    if (sa == INVALID_FILE_ATTRIBUTES) return Fail(GetLastError(), src);
    if (!(sa & FILE_ATTRIBUTE_REPARSE_POINT)) return MakeFsError(FsErrorCode::InvalidName, src);
    if (GetFileAttributesW(ndst.c_str()) != INVALID_FILE_ATTRIBUTES) return MakeFsError(FsErrorCode::AlreadyExists, dst);

    auto linkError = [](DWORD err, const Path& p) {
        // Tạo symlink cần quyền (Developer Mode / quản trị); junction thì không.
        return Fail(err == ERROR_PRIVILEGE_NOT_HELD ? ERROR_ACCESS_DENIED : err, p);
    };

    if (!(sa & FILE_ATTRIBUTE_DIRECTORY)) {
        BOOL cancel = FALSE;
        if (!CopyFileExW(nsrc.c_str(), ndst.c_str(), nullptr, nullptr, &cancel,
                         COPY_FILE_COPY_SYMLINK | COPY_FILE_FAIL_IF_EXISTS))
            return linkError(GetLastError(), dst);
        return {};
    }

    std::vector<BYTE> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD bytes = 0;
    {
        UniqueHandle h(CreateFileW(nsrc.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                                   nullptr));
        if (!h.Valid()) return Fail(GetLastError(), src);
        if (!DeviceIoControl(h.Get(), FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &bytes, nullptr))
            return Fail(GetLastError(), src);
    }
    const DWORD tag = reinterpret_cast<const REPARSE_GUID_DATA_BUFFER*>(buffer.data())->ReparseTag;
    if (!IsReparseTagNameSurrogate(tag)) return MakeFsError(FsErrorCode::NotSupported, src);

    if (!CreateDirectoryW(ndst.c_str(), nullptr)) return Fail(GetLastError(), dst);
    DWORD err = ERROR_SUCCESS;
    {
        UniqueHandle h(CreateFileW(ndst.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        DWORD unused = 0;
        if (!h.Valid()) err = GetLastError();
        else if (!DeviceIoControl(h.Get(), FSCTL_SET_REPARSE_POINT, buffer.data(), bytes, nullptr, 0, &unused, nullptr))
            err = GetLastError();
    }
    if (err != ERROR_SUCCESS) {
        RemoveDirectoryW(ndst.c_str());
        return linkError(err, dst);
    }
    return {};
}

Result<void> Win32FileSystem::Move(const Path& src, const Path& dst, const MoveOptions& options, IProgressSink&,
                                   const CancellationToken& cancel) {
    if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, dst);
    const std::wstring nsrc = ToNativePath(src);
    const std::wstring ndst = ToNativePath(dst);

    const DWORD sa = GetFileAttributesW(nsrc.c_str());
    if (sa == INVALID_FILE_ATTRIBUTES) return Fail(GetLastError(), src);
    const DWORD da = GetFileAttributesW(ndst.c_str());
    if (da != INVALID_FILE_ATTRIBUTES &&
        (!options.overwrite || (da & FILE_ATTRIBUTE_DIRECTORY) || (sa & FILE_ATTRIBUTE_DIRECTORY)))
        return MakeFsError(FsErrorCode::AlreadyExists, dst);

    // Không có MOVEFILE_COPY_ALLOWED: khác volume → ERROR_NOT_SAME_DEVICE → NotSupported (JobQueue tự copy).
    if (!MoveFileExW(nsrc.c_str(), ndst.c_str(), options.overwrite ? MOVEFILE_REPLACE_EXISTING : 0)) {
        const DWORD err = GetLastError();
        return Fail(err, DestinationRelated(err) ? dst : src);
    }
    return {};
}

namespace {

// Kiểm tra trước khi đưa vào Thùng rác. driveTypes: bộ nhớ đệm loại ổ theo gốc volume (tuỳ chọn).
Result<void> TrashPrecheck(const Path& path, std::map<std::wstring, UINT>* driveTypes) {
    const std::wstring root = VolumeRootOf(path);
    if (root.empty()) return Fail(GetLastError(), path);
    UINT type = 0;
    if (driveTypes) {
        auto it = driveTypes->find(root);
        type = it != driveTypes->end() ? it->second : (*driveTypes)[root] = GetDriveTypeW(root.c_str());
    } else {
        type = GetDriveTypeW(root.c_str());
    }
    // Chỉ ổ cố định có Thùng rác. Ổ khác: báo NotSupported để UI hỏi xoá vĩnh viễn.
    if (type != DRIVE_FIXED) {
        FsError e{FsErrorCode::NotSupported, path, 0, "This drive has no Recycle Bin"};
        return MakeUnexpected(e);
    }
    if (GetFileAttributesW(ToNativePath(path).c_str()) == INVALID_FILE_ATTRIBUTES) return Fail(GetLastError(), path);
    // Tên kết thúc bằng khoảng trắng hoặc dấu chấm chỉ tồn tại được qua đường dẫn \\?\; Shell (và
    // Thùng rác) không mở được. Báo NotSupported để UI hỏi xoá vĩnh viễn (Delete dùng \\?\).
    if (const std::string_view name = path.FileName(); !name.empty() && (name.back() == ' ' || name.back() == '.')) {
        FsError e{FsErrorCode::NotSupported, path, 0, "The Recycle Bin can't take a name that ends with a space or a dot"};
        return MakeUnexpected(e);
    }
    return {};
}

std::wstring LowerPath(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

// Theo dõi từng mục của một IFileOperation: báo kết quả, dừng khi bị huỷ.
class TrashProgress final : public IFileOperationProgressSink {
public:
    TrashProgress(const std::vector<Path>& paths, const std::vector<size_t>& batch, ITrashSink& sink,
                  const CancellationToken& cancel)
        : paths_(paths), sink_(sink), cancel_(cancel) {
        for (size_t i : batch) index_.emplace(LowerPath(ToShellPath(paths[i])), i);
    }

    bool Stopped() const { return stopped_ || cancel_.IsCancelled(); }
    const std::map<std::wstring, size_t>& Pending() const { return index_; }

    // IUnknown (đối tượng sống trên stack, không đếm tham chiếu thật)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IFileOperationProgressSink)) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override {
        return Stopped() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* recycled) override {
        PWSTR name = nullptr;
        if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name)) || !name) return S_OK;
        const std::wstring key = LowerPath(name);
        CoTaskMemFree(name);
        auto it = index_.find(key);
        if (it == index_.end()) return S_OK;   // mục con bên trong thư mục: không theo dõi
        const size_t i = it->second;
        index_.erase(it);
        Result<void> r;
        if (FAILED(hr)) r = MakeUnexpected(ErrorFromHResult(hr, paths_[i]));
        // Mục trong Thùng rác: "<ổ>\$Recycle.Bin\<SID>\$R<id>[.đuôi]" — để hoàn tác (RestoreFromTrash).
        PWSTR where = nullptr;
        if (SUCCEEDED(hr) && recycled && SUCCEEDED(recycled->GetDisplayName(SIGDN_FILESYSPATH, &where)) && where) {
            sink_.OnItemTrashedAs(i, FromNativePath(where));
            CoTaskMemFree(where);
        }
        if (!sink_.OnItemDone(i, r)) stopped_ = true;
        return Stopped() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    const std::vector<Path>&       paths_;
    ITrashSink&                    sink_;
    const CancellationToken&       cancel_;
    std::map<std::wstring, size_t> index_;   // đường dẫn (chữ thường) → chỉ số, các mục chưa có kết quả
    bool                           stopped_ = false;
};

// FOF_NOERRORUI: lỗi từng mục không hiện hộp thoại, báo qua PostDeleteItem (không dùng FOFX_EARLYFAILURE:
// một mục lỗi không được làm dừng cả lô). FOF_WANTNUKEWARNING: mục Thùng rác không nhận (quá lớn...)
// → Shell hỏi lại thay vì âm thầm xoá vĩnh viễn.
constexpr DWORD kTrashFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_WANTNUKEWARNING |
                              FOFX_RECYCLEONDELETE;

} // namespace

Result<void> Win32FileSystem::Trash(const Path& path) {
    if (auto pre = TrashPrecheck(path, nullptr); !pre) return pre;

    ComScope com;
    ComPtr<IFileOperation> op;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
    if (FAILED(hr)) return MakeUnexpected(ErrorFromHResult(hr, path));
    hr = op->SetOperationFlags(kTrashFlags | FOFX_EARLYFAILURE);
    if (FAILED(hr)) return MakeUnexpected(ErrorFromHResult(hr, path));

    ComPtr<IShellItem> item;
    hr = SHCreateItemFromParsingName(ToShellPath(path).c_str(), nullptr, IID_PPV_ARGS(&item));
    if (FAILED(hr)) return MakeUnexpected(ErrorFromHResult(hr, path));

    hr = op->DeleteItem(item.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = op->PerformOperations();
    if (FAILED(hr)) return MakeUnexpected(ErrorFromHResult(hr, path));

    BOOL aborted = FALSE;
    op->GetAnyOperationsAborted(&aborted);
    if (aborted) return MakeFsError(FsErrorCode::Cancelled, path);
    return {};
}

Result<void> Win32FileSystem::TrashMany(const std::vector<Path>& paths, ITrashSink& sink,
                                         const CancellationToken& cancel) {
    constexpr size_t kBatch = 2000;   // mục mỗi IFileOperation: huỷ có tác dụng trong vòng một lô
    std::map<std::wstring, UINT> driveTypes;
    std::vector<size_t> batch;
    ComScope com;

    auto runBatch = [&]() -> Result<void> {
        if (batch.empty()) return {};
        const Path& first = paths[batch.front()];
        TrashProgress progress(paths, batch, sink, cancel);
        ComPtr<IFileOperation> op;
        HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
        if (FAILED(hr)) return MakeUnexpected(ErrorFromHResult(hr, first));
        op->SetOperationFlags(kTrashFlags);
        DWORD cookie = 0;
        op->Advise(&progress, &cookie);
        bool queued = false;
        for (size_t i : batch) {
            ComPtr<IShellItem> item;
            hr = SHCreateItemFromParsingName(ToShellPath(paths[i]).c_str(), nullptr, IID_PPV_ARGS(&item));
            if (SUCCEEDED(hr)) hr = op->DeleteItem(item.Get(), nullptr);
            if (SUCCEEDED(hr)) queued = true;
        }
        hr = queued ? op->PerformOperations() : S_OK;
        op->Unadvise(cookie);
        if (progress.Stopped()) return MakeFsError(FsErrorCode::Cancelled, first);
        // Mục không được báo (không tạo được IShellItem, người dùng từ chối xoá vĩnh viễn ở hộp thoại
        // của Shell...): báo lỗi để JobQueue hỏi Thử lại / Bỏ qua.
        for (const auto& [key, i] : progress.Pending()) {
            FsError e = FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED) ? ErrorFromHResult(hr, paths[i])
                                                                               : FsError{};
            if (!FAILED(hr) || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
                e.code = FsErrorCode::Unknown;
                e.path = paths[i];
                e.nativeMessage = "The Recycle Bin didn't take this item";
            }
            if (!sink.OnItemDone(i, MakeUnexpected(e))) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
        }
        batch.clear();
        return {};
    };

    for (size_t i = 0; i < paths.size(); ++i) {
        if (cancel.IsCancelled()) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
        if (auto pre = TrashPrecheck(paths[i], &driveTypes); !pre) {
            if (!sink.OnItemDone(i, pre)) return MakeFsError(FsErrorCode::Cancelled, paths[i]);
            continue;
        }
        batch.push_back(i);
        if (batch.size() >= kBatch)
            if (auto r = runBatch(); !r) return r;
    }
    return runBatch();
}

// Thùng rác của Windows (Vista trở đi): mỗi mục là một cặp trong "<ổ>\$Recycle.Bin\<SID>\": $R<id>[.đuôi] là chính
// mục đó (đã đổi tên), $I<id>[.đuôi] ghi đường dẫn gốc và giờ xoá. Khôi phục = đổi tên $R về chỗ cũ (cùng ổ nên tức
// thì, kể cả thư mục lớn) rồi xoá $I — việc Thùng rác làm khi bấm Restore.
Result<void> Win32FileSystem::RestoreFromTrash(const Path& trashed, const Path& original, bool overwrite) {
    const std::string_view name = trashed.FileName();
    const auto bin = trashed.Parent();
    const auto binRoot = bin ? bin->Parent() : std::nullopt;
    if (name.size() < 3 || name.substr(0, 2) != "$R" || !binRoot ||
        _wcsicmp(Widen(binRoot->FileName()).c_str(), L"$Recycle.Bin") != 0)
        return MakeFsError(FsErrorCode::InvalidName, trashed);

    const std::wstring nsrc = ToNativePath(trashed);
    const std::wstring ndst = ToNativePath(original);
    const DWORD sa = GetFileAttributesW(nsrc.c_str());
    if (sa == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return Fail(err, trashed);
        FsError e{FsErrorCode::NotFound, original, static_cast<int64_t>(err), "It is no longer in the Recycle Bin"};
        return MakeUnexpected(e);
    }
    const DWORD da = GetFileAttributesW(ndst.c_str());
    if (da != INVALID_FILE_ATTRIBUTES &&
        (!overwrite || (da & FILE_ATTRIBUTE_DIRECTORY) || (sa & FILE_ATTRIBUTE_DIRECTORY)))
        return MakeFsError(FsErrorCode::AlreadyExists, original);
    if (!MoveFileExW(nsrc.c_str(), ndst.c_str(), overwrite ? MOVEFILE_REPLACE_EXISTING : 0)) {
        const DWORD err = GetLastError();
        return Fail(err, DestinationRelated(err) ? original : trashed);
    }
    // Không xoá được $I: Thùng rác tự bỏ qua mục đã mất $R.
    Utf8 info = "$I";
    info += name.substr(2);
    DeleteFileW(ToNativePath(bin->Join(info)).c_str());

    // Báo Shell: cửa sổ Thùng rác đang mở và thư mục nhận mục cập nhật ngay.
    const bool dir = (sa & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const std::wstring shellSrc = ToShellPath(trashed), shellDst = ToShellPath(original);
    SHChangeNotify(dir ? SHCNE_RMDIR : SHCNE_DELETE, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, shellSrc.c_str(), nullptr);
    SHChangeNotify(dir ? SHCNE_MKDIR : SHCNE_CREATE, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, shellDst.c_str(), nullptr);
    return {};
}

Result<void> Win32FileSystem::Delete(const Path& path, const CancellationToken& cancel) {
    return DeleteTree(ToNativePath(path), path, cancel);
}

// A trailing space or dot survives only through \\?\ paths; Explorer, the Shell and the Recycle Bin
// cannot open such an item afterwards. Refuse to create one.
static bool HasTrailingSpaceOrDot(std::string_view name) {
    return !name.empty() && (name.back() == ' ' || name.back() == '.') && name != "." && name != "..";
}

Result<void> Win32FileSystem::MakeDirectory(const Path& path) {
    if (HasTrailingSpaceOrDot(path.FileName())) return MakeFsError(FsErrorCode::InvalidName, path);
    if (!CreateDirectoryW(ToNativePath(path).c_str(), nullptr)) return Fail(GetLastError(), path);
    return {};
}

Result<void> Win32FileSystem::Rename(const Path& path, std::string_view newName) {
    if (newName.empty() || newName.find_first_of("/\\:*?\"<>|") != std::string_view::npos ||
        newName == "." || newName == ".." || HasTrailingSpaceOrDot(newName))
        return MakeFsError(FsErrorCode::InvalidName, path);
    auto parent = path.Parent();
    if (!parent) return MakeFsError(FsErrorCode::InvalidName, path);
    const Path target = parent->Join(newName);
    // Cho phép đổi chỉ hoa/thường ("a.txt" → "A.txt"): MoveFileEx xử lý đúng trên cùng file.
    if (!MoveFileExW(ToNativePath(path).c_str(), ToNativePath(target).c_str(), 0))
        return Fail(GetLastError(), target);
    return {};
}
