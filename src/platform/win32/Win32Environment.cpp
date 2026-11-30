#include "win32/Win32Environment.h"

#include "win32/Win32Util.h"

#include <knownfolders.h>
#include <winnetwk.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winioctl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cwctype>

using Microsoft::WRL::ComPtr;

namespace {

Path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    Path result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw)
        result = win32::FromNativePath(raw);
    CoTaskMemFree(raw);
    return result;
}

// Tên hiển thị theo ngôn ngữ của Windows ("Tài liệu", "Tải xuống"...).
Utf8 DisplayName(const Path& path) {
    ComPtr<IShellItem> item;
    if (SUCCEEDED(SHCreateItemFromParsingName(win32::ToShellPath(path).c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        PWSTR name = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
            Utf8 out = win32::Narrow(name);
            CoTaskMemFree(name);
            return out;
        }
    }
    const std::string_view fallback = path.FileName();
    return fallback.empty() ? path.Str() : Utf8(fallback);
}

// Ổ `letter` nằm trên thiết bị gắn qua USB? Mở volume với quyền truy cập 0 (không cần quyền quản trị,
// không đọc đĩa) rồi hỏi loại bus của thiết bị lưu trữ. Ổ cứng / SSD USB báo DRIVE_FIXED nên phải hỏi bus.
bool IsUsbVolume(wchar_t letter) {
    const wchar_t device[] = {L'\\', L'\\', L'.', L'\\', letter, L':', L'\0'};
    win32::UniqueHandle volume(CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                                           nullptr));
    if (!volume.Valid()) return false;
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    STORAGE_DEVICE_DESCRIPTOR descriptor{};   // chỉ cần phần đầu (BusType); các chuỗi phía sau bị cắt cũng được
    DWORD bytes = 0;
    if (!DeviceIoControl(volume.Get(), IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &descriptor,
                         sizeof(descriptor), &bytes, nullptr) ||
        bytes < offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType) + sizeof(descriptor.BusType))
        return false;
    return descriptor.BusType == BusTypeUsb;
}

// "\\server\share" của ổ mạng `letter` (cả khi đã nhớ mà chưa nối). Rỗng nếu không phải ổ mạng.
std::wstring RemoteNameOf(wchar_t letter) {
    const wchar_t local[3] = {letter, L':', L'\0'};
    wchar_t remote[MAX_PATH * 2] = {};
    DWORD size = ARRAYSIZE(remote);
    const DWORD r = WNetGetConnectionW(local, remote, &size);
    return r == NO_ERROR || r == ERROR_CONNECTION_UNAVAIL ? std::wstring(remote) : std::wstring();
}

// "share (\\server) (Z:)" — cách Explorer đặt tên ổ mạng.
Utf8 NetworkDriveLabel(wchar_t letter) {
    const std::wstring remote = RemoteNameOf(letter);
    const std::wstring drive = std::wstring(1, letter) + L":";
    const size_t slash = remote.find_last_of(L'\\');
    if (remote.size() < 3 || slash == std::wstring::npos || slash < 2) return win32::Narrow(L"Network Drive (" + drive + L")");
    return win32::Narrow(remote.substr(slash + 1) + L" (" + remote.substr(0, slash) + L") (" + drive + L")");
}

} // namespace

static std::wstring ExeDirectory() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            break;
        }
        path.resize(path.size() * 2);
    }
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash);
}

Path Win32Environment::UserDataDirectory() const {
    // Chạy thử bản dev / kiểm thử tay mà không đụng dữ liệu của bản đang dùng hằng ngày.
    wchar_t custom[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"EXPLORERPLUS_DATA_DIR", custom, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return win32::FromNativePath(custom);
    // Bản portable: file cấu hình cạnh exe chỉ ra thư mục dữ liệu.
    if (const std::wstring exeDir = ExeDirectory(); !exeDir.empty()) {
        std::string config;
        if (win32::ReadWholeFile(win32::FromNativePath(exeDir + L"\\" + kDataDirConfigFile), config))
            if (Path p = ResolveDataDirConfig(exeDir, config); !p.Empty()) return p;
    }
    Path base = KnownFolder(FOLDERID_RoamingAppData);
    return base.Empty() ? base : base.Join("ExplorerPlus");
}

Path Win32Environment::ResolveDataDirConfig(const std::wstring& exeDir, std::string_view config) {
    if (config.substr(0, 3) == "\xEF\xBB\xBF") config.remove_prefix(3);   // BOM UTF-8 (Notepad)
    // Dòng đầu tiên không trống và không bắt đầu bằng '#'.
    std::string_view line;
    while (!config.empty()) {
        const size_t eol = config.find('\n');
        std::string_view l = config.substr(0, eol);
        config = eol == std::string_view::npos ? std::string_view{} : config.substr(eol + 1);
        while (!l.empty() && (l.front() == ' ' || l.front() == '\t')) l.remove_prefix(1);
        while (!l.empty() && (l.back() == ' ' || l.back() == '\t' || l.back() == '\r')) l.remove_suffix(1);
        if (!l.empty() && l.front() != '#') {
            line = l;
            break;
        }
    }
    if (line.size() >= 2 && line.front() == '"' && line.back() == '"') line = line.substr(1, line.size() - 2);
    std::wstring dir = win32::Widen(line);
    if (dir.empty()) dir = exeDir;   // file trống: dữ liệu nằm ngay cạnh exe
    else if (const bool absolute = (dir.size() >= 2 && dir[1] == L':') || dir.front() == L'\\' || dir.front() == L'/';
             !absolute)
        dir = exeDir + L"\\" + dir;
    wchar_t full[MAX_PATH];
    const DWORD n = GetFullPathNameW(dir.c_str(), MAX_PATH, full, nullptr);   // chuẩn hoá ".." / '/'
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring out(full, n);
    while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/')) out.pop_back();
    return win32::FromNativePath(out);
}

Path Win32Environment::HomeDirectory() const {
    return KnownFolder(FOLDERID_Profile);
}

std::vector<KnownPlace> Win32Environment::KnownPlaces() const {
    win32::ComScope com;
    static const KNOWNFOLDERID* const kFolders[] = {&FOLDERID_Profile,   &FOLDERID_Desktop,  &FOLDERID_Downloads,
                                                    &FOLDERID_Documents, &FOLDERID_Pictures, &FOLDERID_Music,
                                                    &FOLDERID_Videos};
    std::vector<KnownPlace> out;
    for (const KNOWNFOLDERID* id : kFolders) {
        const Path p = KnownFolder(*id);
        if (p.Empty()) continue;
        if (GetFileAttributesW(win32::ToNativePath(p).c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        out.push_back(KnownPlace{DisplayName(p), p});
    }
    return out;
}

std::vector<KnownPlace> Win32Environment::RecentItems(size_t maxCount) const {
    win32::ComScope com;
    std::vector<KnownPlace> out;
    const Path recentDir = KnownFolder(FOLDERID_Recent);
    if (recentDir.Empty() || maxCount == 0) return out;

    // Các shortcut, mới nhất trước.
    struct Link {
        FILETIME     time;
        std::wstring file;
    };
    std::vector<Link> links;
    const std::wstring dir = win32::ToNativePath(recentDir);
    WIN32_FIND_DATAW fd;
    win32::FindHandle find(FindFirstFileExW((dir + L"\\*.lnk").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                            nullptr, FIND_FIRST_EX_LARGE_FETCH));
    if (find.Get() == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) links.push_back({fd.ftLastWriteTime, dir + L"\\" + fd.cFileName});
    } while (FindNextFileW(find.Get(), &fd));
    std::sort(links.begin(), links.end(),
              [](const Link& a, const Link& b) { return CompareFileTime(&a.time, &b.time) > 0; });

    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return out;
    ComPtr<IPersistFile> persist;
    if (FAILED(link.As(&persist))) return out;

    std::vector<std::wstring> seen;
    for (const Link& l : links) {
        if (out.size() >= maxCount) break;
        if (FAILED(persist->Load(l.file.c_str(), STGM_READ))) continue;
        wchar_t target[MAX_PATH * 4] = {};
        // Không "resolve" (có thể chậm, có thể chạm ổ mạng); chỉ đọc đường dẫn lưu trong shortcut.
        if (FAILED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH)) || !target[0]) continue;
        wchar_t expanded[MAX_PATH * 4] = {};
        const DWORD n = ExpandEnvironmentStringsW(target, expanded, ARRAYSIZE(expanded));
        std::wstring path = n > 0 && n <= ARRAYSIZE(expanded) ? expanded : target;
        if (path.size() < 3 || path[1] != L':') continue;   // chỉ đường dẫn ổ đĩa cục bộ (không đánh thức ổ mạng)
        std::wstring lower = path;
        for (auto& c : lower) c = static_cast<wchar_t>(towlower(c));
        if (std::find(seen.begin(), seen.end(), lower) != seen.end()) continue;
        if (GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) continue;
        const DWORD attributes = GetFileAttributesW(win32::ToNativePath(win32::FromNativePath(path)).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) continue;
        seen.push_back(lower);
        const Path p = win32::FromNativePath(path);
        out.push_back(KnownPlace{Utf8(p.FileName().empty() ? p.Str() : Utf8(p.FileName())), p,
                                 (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
    }
    return out;
}

std::vector<KnownPlace> Win32Environment::QuickAccess(size_t maxCount) const {
    win32::ComScope com;
    std::vector<KnownPlace> out;
    // Thư mục ảo Quick access của Explorer (Windows 10/11): mục đã ghim trước, rồi thư mục hay dùng.
    ComPtr<IShellItem> folder;
    if (FAILED(SHCreateItemFromParsingName(L"shell:::{679f85cb-0220-4080-b29b-5540cc05aab6}", nullptr,
                                           IID_PPV_ARGS(&folder))))
        return out;
    ComPtr<IEnumShellItems> items;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))) || !items) return out;
    ComPtr<IShellItem> item;
    while (out.size() < maxCount && items->Next(1, &item, nullptr) == S_OK) {
        SFGAOF attrs = 0;
        PWSTR fsPath = nullptr;
        // Chỉ thư mục có đường dẫn thật (bỏ file gần đây trên Windows 10, thư viện, ổ mạng mất kết nối...).
        // File nén (.zip, .cab) cũng là "folder" của Shell nhưng có SFGAO_STREAM → loại.
        if (SUCCEEDED(item->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_STREAM, &attrs)) &&
            (attrs & (SFGAO_FOLDER | SFGAO_FILESYSTEM)) == (SFGAO_FOLDER | SFGAO_FILESYSTEM) && !(attrs & SFGAO_STREAM) &&
            SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &fsPath)) && fsPath) {
            const std::wstring native = fsPath;
            CoTaskMemFree(fsPath);
            // Thư mục ổ mạng / USB đã rút: bỏ qua mà không chờ (chỉ kiểm tra ổ cố định).
            const bool local = native.size() >= 3 && native[1] == L':' &&
                               GetDriveTypeW(native.substr(0, 3).c_str()) == DRIVE_FIXED;
            const DWORD fa = local ? GetFileAttributesW(native.c_str()) : FILE_ATTRIBUTE_DIRECTORY;
            if (fa != INVALID_FILE_ATTRIBUTES && (fa & FILE_ATTRIBUTE_DIRECTORY)) {
                PWSTR name = nullptr;
                Utf8 label;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
                    label = win32::Narrow(name);
                    CoTaskMemFree(name);
                }
                const Path p = win32::FromNativePath(native);
                out.push_back(KnownPlace{label.empty() ? Utf8(p.FileName()) : label, p, true});
            }
        }
        item.Reset();
    }
    return out;
}

std::vector<DriveInfo> Win32Environment::Drives() const {
    win32::ComScope com;
    // Không để Windows hiện hộp thoại "Please insert a disk" với ổ CD/thẻ nhớ trống.
    DWORD oldMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &oldMode);

    std::vector<DriveInfo> out;
    wchar_t windowsDir[MAX_PATH] = {};
    const wchar_t systemLetter =
        GetSystemWindowsDirectoryW(windowsDir, MAX_PATH) ? static_cast<wchar_t>(towupper(windowsDir[0])) : L'C';
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        const wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};
        const UINT type = GetDriveTypeW(root);
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;

        DriveInfo d;
        d.root = win32::FromNativePath(root);
        switch (type) {
        case DRIVE_REMOTE: d.kind = VolumeKind::Network; break;
        case DRIVE_REMOVABLE:
        case DRIVE_CDROM: d.kind = VolumeKind::Removable; break;
        case DRIVE_RAMDISK: d.kind = VolumeKind::Virtual; break;
        default: d.kind = VolumeKind::Unknown; break;
        }
        // Ổ hệ thống (Windows To Go) không bao giờ được coi là ổ USB rút ra được.
        if ((type == DRIVE_FIXED || type == DRIVE_REMOVABLE) && towupper(root[0]) != systemLetter)
            d.usb = IsUsbVolume(root[0]);

        if (type == DRIVE_REMOTE) {
            // Không gọi GetDiskFreeSpaceEx / SHGetFileInfo: server chết làm chúng chặn hàng chục giây, giữ cả danh
            // sách ổ lại. Tên theo kiểu Explorer, lấy từ bảng kết nối của redirector (không đi qua mạng).
            d.ready = true;
            d.spacePending = true;
            d.displayName = NetworkDriveLabel(root[0]);
            out.push_back(std::move(d));
            continue;
        }

        ULARGE_INTEGER freeForUser{}, total{};
        d.ready = GetDiskFreeSpaceExW(root, &freeForUser, &total, nullptr) != FALSE;
        if (d.ready) {
            d.freeBytes = freeForUser.QuadPart;
            d.totalBytes = total.QuadPart;
        }

        SHFILEINFOW info{};
        if (SHGetFileInfoW(root, 0, &info, sizeof(info), SHGFI_DISPLAYNAME) && info.szDisplayName[0])
            d.displayName = win32::Narrow(info.szDisplayName);
        else
            d.displayName = win32::Narrow(std::wstring_view(root, 2));
        out.push_back(std::move(d));
    }
    SetThreadErrorMode(oldMode, nullptr);
    return out;
}

std::vector<LocationInfo> Win32Environment::Locations() const {
    win32::ComScope com;
    DWORD oldMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &oldMode);
    std::vector<LocationInfo> out;

    // 1. Điện thoại (Phone Link), OneDrive, Google Drive...: đúng những mục Explorer hiện ở cấp cao nhất của khung
    //    điều hướng (đã ghim, có đường dẫn thật). Sync root không đăng ký mục nào (ownCloud...) thì Explorer cũng
    //    không hiện — ẩn theo. Thư mục nằm trên ổ cục bộ: kiểm tra tồn tại không chạm mạng.
    const std::vector<win32::SyncRoot> roots = win32::ReadSyncRoots();
    for (const win32::NavigationPaneFolder& f : win32::ReadNavigationPaneFolders()) {
        const DWORD a = GetFileAttributesW(win32::ToNativePath(f.target).c_str());
        if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) continue;
        LocationInfo l;
        l.kind = LocationKind::Cloud;
        l.path = f.target;
        l.displayName = f.displayName;
        l.sortOrder = f.sortOrder;
        l.iconPath = Path("::" + f.clsid);   // icon điện thoại / OneDrive như Explorer
        for (const win32::SyncRoot& r : roots)
            if (r.namespaceClsid == f.clsid) l.provider = r.providerId;
        out.push_back(std::move(l));
    }

    // 2. Ổ mạng đã nhớ (net use /persistent) mà chưa gắn lại trong phiên này.
    const DWORD mounted = GetLogicalDrives();
    HANDLE e = nullptr;
    if (WNetOpenEnumW(RESOURCE_REMEMBERED, RESOURCETYPE_DISK, 0, nullptr, &e) == NO_ERROR) {
        std::vector<BYTE> buffer(16 * 1024);
        for (;;) {
            DWORD count = static_cast<DWORD>(-1), size = static_cast<DWORD>(buffer.size());
            const DWORD r = WNetEnumResourceW(e, &count, buffer.data(), &size);
            if (r == ERROR_MORE_DATA) {
                buffer.resize(size);
                continue;
            }
            if (r != NO_ERROR) break;
            const auto* items = reinterpret_cast<const NETRESOURCEW*>(buffer.data());
            for (DWORD i = 0; i < count; ++i) {
                const wchar_t* local = items[i].lpLocalName;
                if (!local || !items[i].lpRemoteName || !iswalpha(local[0]) || local[1] != L':') continue;
                const wchar_t letter = static_cast<wchar_t>(towupper(local[0]));
                if (mounted & (1u << (letter - L'A'))) continue;   // đã gắn: nằm trong Drives()
                LocationInfo l;
                l.kind = LocationKind::NetworkDrive;
                l.path = win32::FromNativePath(std::wstring(1, letter) + L":\\");
                l.remote = win32::Narrow(items[i].lpRemoteName);
                l.connected = false;
                const std::wstring remote = items[i].lpRemoteName;
                const size_t slash = remote.find_last_of(L'\\');
                l.displayName = slash != std::wstring::npos && slash >= 2
                                    ? win32::Narrow(remote.substr(slash + 1) + L" (" + remote.substr(0, slash) + L") (" +
                                                    std::wstring(1, letter) + L":)")
                                    : win32::Narrow(remote);
                out.push_back(std::move(l));
            }
        }
        WNetCloseEnum(e);
    }

    // 3. "Add a network location": mỗi mục là một thư mục chứa target.lnk. Chỉ lấy loại có đường dẫn (share UNC,
    //    WebDAV qua \\server@SSL\...); FTP chỉ có trong Shell nên bỏ qua.
    const Path shortcuts = KnownFolder(FOLDERID_NetHood);
    if (!shortcuts.Empty()) {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> persist;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link.As(&persist))) {
            const std::wstring dir = win32::ToNativePath(shortcuts);
            WIN32_FIND_DATAW fd;
            win32::FindHandle find(FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                                    nullptr, 0));
            if (find.Get() != INVALID_HANDLE_VALUE) {
                do {
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
                    const std::wstring target = dir + L"\\" + fd.cFileName + L"\\target.lnk";
                    if (FAILED(persist->Load(target.c_str(), STGM_READ))) continue;
                    wchar_t raw[MAX_PATH * 2] = {};
                    // Không "resolve" (sẽ chạm mạng): chỉ đọc đường dẫn lưu trong shortcut.
                    if (FAILED(link->GetPath(raw, ARRAYSIZE(raw), nullptr, SLGP_RAWPATH)) || !raw[0]) continue;
                    const std::wstring p = raw;
                    if (p.size() < 3 || !(p.rfind(L"\\\\", 0) == 0 || p[1] == L':')) continue;
                    LocationInfo l;
                    l.kind = LocationKind::NetworkShortcut;
                    l.path = win32::FromNativePath(p);
                    l.displayName = win32::Narrow(fd.cFileName);
                    l.remote = win32::Narrow(p);
                    out.push_back(std::move(l));
                } while (FindNextFileW(find.Get(), &fd));
            }
        }
    }
    SetThreadErrorMode(oldMode, nullptr);
    return out;
}

bool Win32Environment::DriveSpace(const Path& root, uint64_t& totalBytes, uint64_t& freeBytes) const {
    DWORD oldMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &oldMode);
    ULARGE_INTEGER freeForUser{}, total{};
    const bool ok = GetDiskFreeSpaceExW(win32::ToShellPath(root).c_str(), &freeForUser, &total, nullptr) != FALSE;
    SetThreadErrorMode(oldMode, nullptr);
    if (!ok) return false;
    totalBytes = total.QuadPart;
    freeBytes = freeForUser.QuadPart;
    return true;
}

unsigned long Win32Environment::ReconnectNetworkDrive(void* owner, wchar_t letter) {
    const wchar_t local[3] = {static_cast<wchar_t>(towupper(letter)), L':', L'\0'};
    // Đúng cách Explorer làm khi bấm vào ổ có dấu X đỏ: dùng kết nối đã nhớ, hỏi mật khẩu nếu cần. Hàm này có trong
    // mpr.dll nhưng không có trong thư viện import của SDK.
    using RestoreFn = DWORD(WINAPI*)(HWND, LPCWSTR, BOOL);
    if (HMODULE mpr = GetModuleHandleW(L"mpr.dll") ? GetModuleHandleW(L"mpr.dll") : LoadLibraryW(L"mpr.dll"))
        if (auto restore = reinterpret_cast<RestoreFn>(GetProcAddress(mpr, "WNetRestoreSingleConnectionW")))
            return restore(static_cast<HWND>(owner), local, TRUE);
    std::wstring remote = RemoteNameOf(local[0]);
    if (remote.empty()) return ERROR_BAD_DEVICE;
    NETRESOURCEW nr{};
    nr.dwType = RESOURCETYPE_DISK;
    nr.lpLocalName = const_cast<LPWSTR>(local);
    nr.lpRemoteName = remote.data();
    return WNetAddConnection3W(static_cast<HWND>(owner), &nr, nullptr, nullptr, CONNECT_INTERACTIVE);
}