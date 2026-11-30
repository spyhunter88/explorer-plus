#include "win32/Win32Util.h"

#include <objbase.h>
#include <sddl.h>
#include <shlwapi.h>

#include <algorithm>
#include <cwctype>
#include <mutex>

#include "model/FileEntry.h"

namespace win32 {

std::wstring Widen(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
    return out;
}

Utf8 Narrow(std::wstring_view utf16) {
    if (utf16.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), nullptr, 0,
                                      nullptr, nullptr);
    Utf8 out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, utf16.data(), static_cast<int>(utf16.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::wstring ToShellPath(const Path& path) {
    std::wstring w = Widen(path.Str());
    for (auto& c : w)
        if (c == L'/') c = L'\\';
    // "C:" -> "C:\" (thư mục gốc, không phải thư mục hiện tại của ổ C)
    if (w.size() == 2 && w[1] == L':') w.push_back(L'\\');
    return w;
}

std::wstring ToNativePath(const Path& path) {
    std::wstring shell = ToShellPath(path);
    if (shell.size() >= 2 && shell[0] == L'\\' && shell[1] == L'\\') {
        if (shell.rfind(L"\\\\?\\", 0) == 0) return shell;   // đã có tiền tố
        return L"\\\\?\\UNC\\" + shell.substr(2);
    }
    if (shell.size() >= 3 && shell[1] == L':' && shell[2] == L'\\') return L"\\\\?\\" + shell;
    return shell;   // đường dẫn tương đối: giữ nguyên
}

Path FromNativePath(std::wstring_view native) {
    std::wstring w(native);
    if (w.rfind(L"\\\\?\\UNC\\", 0) == 0) w = L"\\\\" + w.substr(8);
    else if (w.rfind(L"\\\\?\\", 0) == 0) w = w.substr(4);
    for (auto& c : w)
        if (c == L'\\') c = L'/';
    // Bỏ dấu '/' cuối, trừ thư mục gốc.
    Utf8 s = Narrow(w);
    while (s.size() > PathRootLength(s) && s.size() > 1 && s.back() == '/') s.pop_back();
    if (s.size() == 2 && s[1] == ':') s.push_back('/');
    return Path(std::move(s));
}

FsErrorCode MapError(DWORD error) noexcept {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NET_NAME:
        return FsErrorCode::NotFound;
    case ERROR_ACCESS_DENIED:
    case ERROR_PRIVILEGE_NOT_HELD:
    case ERROR_WRITE_PROTECT:
    case ERROR_CANT_ACCESS_FILE:
        return FsErrorCode::AccessDenied;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_USER_MAPPED_FILE:
        return FsErrorCode::InUse;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return FsErrorCode::AlreadyExists;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return FsErrorCode::DiskFull;
    case ERROR_FILENAME_EXCED_RANGE:
    case ERROR_BUFFER_OVERFLOW:
        return FsErrorCode::PathTooLong;
    case ERROR_INVALID_NAME:
    case ERROR_DIRECTORY:
    case ERROR_BAD_PATHNAME:
        return FsErrorCode::InvalidName;
    case ERROR_NOT_SUPPORTED:
    case ERROR_NOT_SAME_DEVICE:
    case ERROR_INVALID_FUNCTION:
        return FsErrorCode::NotSupported;
    case ERROR_BAD_NETPATH:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_NETNAME_DELETED:
    case ERROR_UNEXP_NET_ERR:
    case ERROR_SEM_TIMEOUT:
    case ERROR_NETWORK_BUSY:
    case ERROR_DEV_NOT_EXIST:
        return FsErrorCode::NetworkUnavailable;
    case ERROR_REQUEST_ABORTED:
    case ERROR_OPERATION_ABORTED:
    case ERROR_CANCELLED:
        return FsErrorCode::Cancelled;
    default:
        return FsErrorCode::Unknown;
    }
}

FsError MakeError(DWORD error, const Path& path) {
    FsError e;
    e.code = MapError(error);
    e.path = path;
    e.nativeCode = static_cast<int64_t>(error);

    wchar_t* buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                       FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, error, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    if (n > 0 && buffer) {
        std::wstring_view msg(buffer, n);
        while (!msg.empty() && (msg.back() == L'\n' || msg.back() == L'\r' || msg.back() == L' '))
            msg.remove_suffix(1);
        e.nativeMessage = Narrow(msg);
    }
    if (buffer) LocalFree(buffer);
    return e;
}

int64_t FileTimeToUnix100ns(const FILETIME& ft) noexcept {
    const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return static_cast<int64_t>(t) - 116444736000000000LL;
}

bool ReadWholeFile(const Path& file, std::string& out) {
    UniqueHandle h(CreateFileW(ToNativePath(file).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.Valid()) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h.Get(), &size) || size.QuadPart > (64ll << 20)) return false;
    out.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!out.empty() && !ReadFile(h.Get(), out.data(), static_cast<DWORD>(out.size()), &read, nullptr)) return false;
    out.resize(read);
    return true;
}

bool WriteFileAtomic(const Path& file, std::string_view content) {
    const std::wstring target = ToNativePath(file);
    const std::wstring temp = target + L".tmp";
    {
        UniqueHandle h(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!h.Valid()) return false;
        DWORD written = 0;
        if (!content.empty() &&
            (!WriteFile(h.Get(), content.data(), static_cast<DWORD>(content.size()), &written, nullptr) ||
             written != content.size()))
            return false;
    }
    return MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
}

Utf8 PathKeyOf(const Path& path) {
    std::wstring w = Widen(DefaultPathKey(path));
    if (w.empty()) return {};
    std::wstring upper(w.size(), L'\0');
    const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, w.data(), static_cast<int>(w.size()),
                                upper.data(), static_cast<int>(upper.size()), nullptr, nullptr, 0);
    if (n <= 0) return Narrow(w);
    upper.resize(static_cast<size_t>(n));
    return Narrow(upper);
}

namespace {

std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    UniqueHandle guard(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) return {};
    std::vector<BYTE> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) return {};
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text) || !text) return {};
    std::wstring sid = text;
    LocalFree(text);
    return sid;
}

std::wstring RegString(HKEY key, const wchar_t* subKey, const wchar_t* value) {
    DWORD bytes = 0;
    if (RegGetValueW(key, subKey, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes < sizeof(wchar_t))
        return {};
    std::wstring s(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, subKey, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, s.data(), &bytes) != ERROR_SUCCESS)
        return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

} // namespace

std::vector<SyncRoot> ReadSyncRoots() {
    std::vector<SyncRoot> out;
    static const std::wstring sid = CurrentUserSid();
    if (sid.empty()) return out;
    HKEY manager = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SyncRootManager", 0,
                      KEY_READ, &manager) != ERROR_SUCCESS)
        return out;
    for (DWORD i = 0;; ++i) {
        wchar_t name[512];
        DWORD nameLen = ARRAYSIZE(name);
        const LSTATUS st = RegEnumKeyExW(manager, i, name, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (st == ERROR_NO_MORE_ITEMS) break;
        if (st != ERROR_SUCCESS) continue;
        const std::wstring rootsKey = std::wstring(name) + L"\\UserSyncRoots";
        const std::wstring path = RegString(manager, rootsKey.c_str(), sid.c_str());
        if (path.size() < 3) continue;   // của người dùng khác
        std::wstring display = RegString(manager, name, L"DisplayNameResource");
        if (!display.empty() && display[0] == L'@') {   // "@C:\...\OneDrive.exe,-588": chuỗi trong tài nguyên
            wchar_t loaded[512] = {};
            display = SUCCEEDED(SHLoadIndirectString(display.c_str(), loaded, ARRAYSIZE(loaded), nullptr)) ? loaded : L"";
        }
        const std::wstring_view full(name);
        SyncRoot root;
        root.path = FromNativePath(path);
        root.providerId = Narrow(full.substr(0, full.find(L'!')));
        root.displayName = display.empty() ? Utf8(root.path.FileName()) : Narrow(display);
        std::wstring clsid = RegString(manager, name, L"NamespaceCLSID");
        for (auto& c : clsid) c = static_cast<wchar_t>(towupper(c));
        root.namespaceClsid = Narrow(clsid);
        out.push_back(std::move(root));
    }
    RegCloseKey(manager);
    return out;
}

namespace {

// DWORD của CLSID: HKCU\Software\Classes trước (theo người dùng), rồi HKLM. nullopt nếu không có ở đâu.
std::optional<DWORD> ClsidDword(const std::wstring& clsid, const wchar_t* value) {
    const std::wstring sub = L"Software\\Classes\\CLSID\\" + clsid;
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        DWORD v = 0, size = sizeof(v);
        if (RegGetValueW(hive, sub.c_str(), value, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
    }
    return std::nullopt;
}

std::wstring ClsidString(const std::wstring& clsid, const wchar_t* subKey, const wchar_t* value) {
    const std::wstring sub = L"Software\\Classes\\CLSID\\" + clsid + (subKey ? std::wstring(L"\\") + subKey : L"");
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
        if (std::wstring s = RegString(hive, sub.c_str(), value); !s.empty()) return s;
    return {};
}

} // namespace

std::vector<NavigationPaneFolder> ReadNavigationPaneFolders() {
    std::vector<NavigationPaneFolder> out;
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        HKEY ns = nullptr;
        if (RegOpenKeyExW(hive, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Desktop\\NameSpace", 0,
                          KEY_READ, &ns) != ERROR_SUCCESS)
            continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[128];
            DWORD len = ARRAYSIZE(name);
            const LSTATUS st = RegEnumKeyExW(ns, i, name, &len, nullptr, nullptr, nullptr, nullptr);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st != ERROR_SUCCESS || name[0] != L'{') continue;
            std::wstring clsid = name;
            for (auto& c : clsid) c = static_cast<wchar_t>(towupper(c));
            if (std::any_of(out.begin(), out.end(), [&](const NavigationPaneFolder& f) { return f.clsid == Narrow(clsid); }))
                continue;   // có ở cả HKCU và HKLM
            // Explorer chỉ hiện mục được ghim vào khung điều hướng.
            if (ClsidDword(clsid, L"System.IsPinnedToNameSpaceTree").value_or(0) == 0) continue;
            std::wstring target = ClsidString(clsid, L"Instance\\InitPropertyBag", L"TargetFolderPath");
            if (target.size() < 3) continue;   // thư mục ảo của Shell (Network, Linux...): không có đường dẫn
            wchar_t expanded[MAX_PATH * 2] = {};
            const DWORD n = ExpandEnvironmentStringsW(target.c_str(), expanded, ARRAYSIZE(expanded));
            if (n > 0 && n <= ARRAYSIZE(expanded)) target = expanded;
            std::wstring display = ClsidString(clsid, nullptr, nullptr);
            if (!display.empty() && display[0] == L'@') {
                wchar_t loaded[512] = {};
                display = SUCCEEDED(SHLoadIndirectString(display.c_str(), loaded, ARRAYSIZE(loaded), nullptr)) ? loaded : L"";
            }
            NavigationPaneFolder f;
            f.clsid = Narrow(clsid);
            f.target = FromNativePath(target);
            f.displayName = display.empty() ? Utf8(f.target.FileName()) : Narrow(display);
            f.sortOrder = static_cast<int>(ClsidDword(clsid, L"SortOrderIndex").value_or(0x42));
            out.push_back(std::move(f));
        }
        RegCloseKey(ns);
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const NavigationPaneFolder& a, const NavigationPaneFolder& b) { return a.sortOrder < b.sortOrder; });
    return out;
}

Utf8 SyncRootKeyOf(std::string_view pathKey) {
    static std::mutex mutex;
    static std::vector<Utf8> keys;
    static ULONGLONG loadedAt = 0;
    std::lock_guard lock(mutex);
    const ULONGLONG now = GetTickCount64();
    if (loadedAt == 0 || now - loadedAt > 30000) {
        keys.clear();
        for (const SyncRoot& r : ReadSyncRoots()) keys.push_back(PathKeyOf(r.path));
        // Thư mục lồng nhau (hiếm): khớp thư mục sâu nhất trước.
        std::sort(keys.begin(), keys.end(), [](const Utf8& a, const Utf8& b) { return a.size() > b.size(); });
        loadedAt = now;
    }
    for (const Utf8& k : keys)
        if (pathKey == k || IsUnderKey(pathKey, k)) return k;
    return {};
}

namespace {

// NormalizeString; lỗi thì trả nguyên chuỗi.
std::wstring Normalized(NORM_FORM form, std::wstring_view s) {
    std::wstring out;
    int n = NormalizeString(form, s.data(), static_cast<int>(s.size()), nullptr, 0);
    for (int attempt = 0; n > 0 && attempt < 3; ++attempt) {
        out.resize(static_cast<size_t>(n));
        n = NormalizeString(form, s.data(), static_cast<int>(s.size()), out.data(), n);
        if (n > 0) {
            out.resize(static_cast<size_t>(n));
            return out;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        n = -n;   // ước lượng mới
    }
    return std::wstring(s);
}

} // namespace

Utf8 SearchKey(std::wstring_view s) {
    if (s.empty()) return {};
    // Tách tổ hợp (NFD), bỏ dấu phụ tổ hợp U+0300–U+036F (dấu Latin / Hy Lạp / Cyrillic), đ → d, rồi ghép lại
    // (NFC). Bước ghép lại giữ nguyên chữ Hàn (NFD tách âm tiết thành jamo) và kana có dấu ゛ ゜ (U+3099, U+309A
    // không bị bỏ): "が" vẫn khác "か", "하" không khớp nửa âm tiết của "한".
    const std::wstring decomposed = Normalized(NormalizationD, s);
    std::wstring stripped;
    stripped.reserve(decomposed.size());
    for (wchar_t c : decomposed) {
        if (c >= 0x0300 && c <= 0x036F) continue;
        if (c == L'\u0111' || c == L'\u0110') c = L'd';
        stripped.push_back(c);
    }
    if (stripped.empty()) return {};
    std::wstring composed = Normalized(NormalizationC, stripped);
    std::wstring lower(composed.size(), L'\0');
    const int m = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, composed.data(),
                                static_cast<int>(composed.size()), lower.data(), static_cast<int>(lower.size()),
                                nullptr, nullptr, 0);
    if (m <= 0) return Narrow(composed);
    lower.resize(static_cast<size_t>(m));
    return Narrow(lower);
}

Utf8 SearchKey(std::string_view utf8) {
    // Nhanh cho tên ASCII (phần lớn tên file): chỉ cần chữ thường.
    if (std::all_of(utf8.begin(), utf8.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; })) {
        Utf8 out(utf8);
        for (char& c : out)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return out;
    }
    return SearchKey(std::wstring_view(Widen(utf8)));
}

uint16_t FlagsFromAttributes(DWORD a, DWORD reparseTag) noexcept {
    uint16_t f = EntryFlag_None;
    if (a & FILE_ATTRIBUTE_DIRECTORY) f |= EntryFlag_Directory;
    if (a & FILE_ATTRIBUTE_HIDDEN) f |= EntryFlag_Hidden;
    if (a & FILE_ATTRIBUTE_SYSTEM) f |= EntryFlag_System;
    if (a & FILE_ATTRIBUTE_READONLY) f |= EntryFlag_ReadOnly;
    // File placeholder (Cloud Files API, HSM): mở để đọc sẽ tải nội dung về. Thư mục placeholder thì không —
    // liệt kê nó chỉ lấy danh sách mục.
    if (!(a & FILE_ATTRIBUTE_DIRECTORY) && (a & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_OFFLINE)))
        f |= EntryFlag_Offline;
    if ((a & FILE_ATTRIBUTE_REPARSE_POINT) && (reparseTag == 0 || IsReparseTagNameSurrogate(reparseTag)))
        f |= EntryFlag_Symlink;
    return f;
}

std::optional<DWORD> ReparseTagOf(const std::wstring& native) {
    UniqueHandle h(CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!h.Valid()) return std::nullopt;
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(h.Get(), FileAttributeTagInfo, &info, sizeof(info))) return std::nullopt;
    return (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? info.ReparseTag : 0;
}

ComScope::ComScope() noexcept {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    needUninit_ = SUCCEEDED(hr);   // S_OK hoặc S_FALSE đều phải gọi CoUninitialize
}

ComScope::~ComScope() {
    if (needUninit_) CoUninitialize();
}

} // namespace win32
