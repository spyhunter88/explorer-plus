#include "macos/MacUtil.h"

#import <Foundation/Foundation.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <vector>

namespace macos {

namespace {

bool IsAscii(std::string_view s) noexcept {
    return std::all_of(s.begin(), s.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

char AsciiLower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool EqualsCI(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
    return true;
}

NSString* ToNS(std::string_view s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
}

std::string FromNS(NSString* s) {
    if (!s) return {};
    const char* c = s.UTF8String;
    return c ? std::string(c) : std::string();
}

// Gập chuỗi theo các tuỳ chọn so sánh của Foundation; dạng NFC để byte ổn định.
std::string Fold(std::string_view s, NSStringCompareOptions options) {
    if (IsAscii(s)) {
        std::string out(s);
        for (char& c : out) c = AsciiLower(c);
        return out;
    }
    @autoreleasepool {
        NSString* ns = ToNS(s);
        if (!ns) {   // không phải UTF-8 hợp lệ (tên lạ trên ổ FAT...): chỉ gập ASCII
            std::string out(s);
            for (char& c : out) c = AsciiLower(c);
            return out;
        }
        NSString* folded = [ns stringByFoldingWithOptions:options locale:nil];
        return FromNS(folded.precomposedStringWithCanonicalMapping);
    }
}

// Dãy chữ số → '0' + độ dài (bỏ số 0 ở đầu, 1..255) + các chữ số: so bằng memcmp như so số.
// Ký tự '0'..'9' chỉ xuất hiện trong dãy số, nên byte đánh dấu '0' không lẫn với ký tự thường; độ dài ≥ 1
// nên khoá không bao giờ chứa byte 0 (dùng làm vạch ngăn giữa hai tầng khoá).
void AppendEncoded(std::string& out, std::string_view folded) {
    for (size_t i = 0; i < folded.size();) {
        const char c = folded[i];
        if (c < '0' || c > '9') {
            out.push_back(c);
            ++i;
            continue;
        }
        size_t end = i;
        while (end < folded.size() && folded[end] >= '0' && folded[end] <= '9') ++end;
        size_t start = i;
        while (start + 1 < end && folded[start] == '0') ++start;
        const size_t len = std::min<size_t>(end - start, 255);
        out.push_back('0');
        out.push_back(static_cast<char>(len));
        out.append(folded.substr(start, len));
        i = end;
    }
}

uint32_t Fnv1aLower(std::string_view s) noexcept {
    uint32_t h = 2166136261u;
    for (char c : s) {
        h ^= static_cast<unsigned char>(AsciiLower(c));
        h *= 16777619u;
    }
    return h;
}

} // namespace

Path TagPath(std::string_view tag) {
    Utf8 out(kTagPrefix);
    for (char c : tag) {
        if (c == '%') out += "%25";
        else if (c == '/') out += "%2F";
        else out.push_back(c);
    }
    return Path(std::move(out));
}

Utf8 TagOfPath(const Path& p) {
    if (!IsTagPath(p)) return {};
    const std::string_view s = std::string_view(p.Str()).substr(kTagPrefix.size());
    Utf8 out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const std::string_view code = s.substr(i + 1, 2);
            if (code == "25") { out.push_back('%'); i += 2; continue; }
            if (code == "2F" || code == "2f") { out.push_back('/'); i += 2; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

FsErrorCode MapErrno(int err) noexcept {
    switch (err) {
    case 0: return FsErrorCode::Unknown;
    case ENOENT:
    case ENOTDIR: return FsErrorCode::NotFound;
    case EACCES:
    case EPERM:
    case EROFS: return FsErrorCode::AccessDenied;
    case EBUSY:
    case ETXTBSY: return FsErrorCode::InUse;
    case EEXIST:
    case ENOTEMPTY: return FsErrorCode::AlreadyExists;
    case ENOSPC:
    case EDQUOT: return FsErrorCode::DiskFull;
    case ENAMETOOLONG: return FsErrorCode::PathTooLong;
    case EINVAL:
    case EILSEQ: return FsErrorCode::InvalidName;
    case ENOTSUP:
    case EXDEV: return FsErrorCode::NotSupported;
    case ENETDOWN:
    case ENETUNREACH:
    case ENETRESET:
    case ECONNABORTED:
    case ECONNRESET:
    case ENOTCONN:
    case ETIMEDOUT:
    case EHOSTDOWN:
    case EHOSTUNREACH:
    case ESTALE: return FsErrorCode::NetworkUnavailable;
    case ECANCELED: return FsErrorCode::Cancelled;
    default: return FsErrorCode::Unknown;
    }
}

FsError MakeErrnoError(int err, const Path& path) {
    FsError e;
    e.code = MapErrno(err);
    e.path = path;
    e.nativeCode = err;
    char buf[256] = {};
    if (err != 0 && strerror_r(err, buf, sizeof(buf)) == 0) e.nativeMessage = buf;
    return e;
}

Utf8 PathKeyOf(const Path& path) {
    const Utf8 trimmed = DefaultPathKey(path);
    if (IsAscii(trimmed)) {
        Utf8 out = trimmed;
        for (char& c : out) c = AsciiLower(c);
        return out;
    }
    @autoreleasepool {
        NSString* ns = ToNS(trimmed);
        if (!ns) {
            Utf8 out = trimmed;
            for (char& c : out) c = AsciiLower(c);
            return out;
        }
        NSString* folded = [ns stringByFoldingWithOptions:NSCaseInsensitiveSearch locale:nil];
        return FromNS(folded.decomposedStringWithCanonicalMapping);
    }
}

Utf8 SearchKey(std::string_view name) {
    if (IsAscii(name)) {   // phần lớn tên file: chỉ cần chữ thường
        Utf8 out(name);
        for (char& c : out) c = AsciiLower(c);
        return out;
    }
    @autoreleasepool {
        NSString* ns = ToNS(name);
        if (!ns) return Utf8(name);
        // Tách tổ hợp (NFD), bỏ dấu phụ tổ hợp U+0300–U+036F, đ → d, rồi ghép lại (NFC) — giống win32::SearchKey:
        // chữ Hàn được ghép lại thành âm tiết, kana giữ dấu ゛ ゜ (U+3099, U+309A không bị bỏ). Không dùng
        // NSDiacriticInsensitiveSearch vì nó cũng bỏ ゛ ゜ ("が" thành "か").
        NSString* decomposed = ns.decomposedStringWithCanonicalMapping;
        const NSUInteger n = decomposed.length;
        std::vector<unichar> buf(n);
        [decomposed getCharacters:buf.data() range:NSMakeRange(0, n)];
        std::vector<unichar> kept;
        kept.reserve(n);
        for (unichar c : buf) {
            if (c >= 0x0300 && c <= 0x036F) continue;
            if (c == 0x0111 || c == 0x0110) c = 'd';
            kept.push_back(c);
        }
        NSString* stripped = [NSString stringWithCharacters:kept.data() length:kept.size()];
        return FromNS(stripped.precomposedStringWithCanonicalMapping.lowercaseString);
    }
}

std::string SortKeyFor(std::string_view name) {
    std::string key;
    key.reserve(name.size() * 2 + 2);
    // Tầng 1: bỏ hoa/thường, dấu, độ rộng ký tự. Tầng 2 (khi tầng 1 bằng nhau): giữ dấu.
    AppendEncoded(key, Fold(name, NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch | NSWidthInsensitiveSearch));
    key.push_back('\0');
    AppendEncoded(key, Fold(name, NSCaseInsensitiveSearch | NSWidthInsensitiveSearch));
    return key;
}

bool IsPackageName(std::string_view name) noexcept {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return false;
    const std::string_view ext = name.substr(dot + 1);
    static constexpr std::string_view kPackages[] = {
        "app",       "bundle",   "framework",    "plugin",     "kext",       "appex",      "xpc",
        "pkg",       "mpkg",     "rtfd",         "photoslibrary", "xcodeproj", "xcworkspace", "playground",
        "prefpane",  "saver",    "qlgenerator",  "mdimporter", "component",  "vst",        "vst3",
        "scptd",     "wdgt",     "fcpbundle",    "logicx",     "band",       "imovielibrary", "photobooth",
        "xcarchive", "docset",   "systemextension", "dext",    "theater",    "aplibrary",  "musiclibrary",
    };
    for (std::string_view p : kPackages)
        if (EqualsCI(p, ext)) return true;
    return false;
}

uint32_t IconClassFor(std::string_view name, bool directory, bool package) noexcept {
    if (package) return kIconClassOwn;
    if (directory) {
        // Thư mục Finder vẽ icon riêng (thư mục hệ thống, thư mục đồng bộ đám mây).
        static constexpr std::string_view kSpecial[] = {
            "Applications", "Desktop", "Documents", "Downloads", "Library",  "Movies",   "Music",
            "Pictures",     "Public",  "Sites",     "Developer", "Users",    "System",   "Utilities",
            "Dropbox",      "OneDrive", "Google Drive", "iCloud Drive", "Creative Cloud Files",
        };
        for (std::string_view s : kSpecial)
            if (s == name) return kIconClassOwn;
        return kIconClassFolder;
    }
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return kIconClassNoExtension;
    const std::string_view ext = name.substr(dot + 1);
    if (EqualsCI(ext, "icns")) return kIconClassOwn;   // file icon: hiện chính hình của nó
    uint32_t h = Fnv1aLower(ext);
    if (h <= kIconClassNoExtension) h += kIconClassNoExtension + 1;
    return h;
}

bool ReadWholeFile(const Path& file, std::string& out) {
    const int fd = open(file.Str().c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    std::string data;
    char buf[64 * 1024];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) break;
        data.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    out = std::move(data);
    return true;
}

bool WriteFileAtomic(const Path& file, std::string_view content) {
    static std::atomic<unsigned> counter{0};
    const std::string tmp = file.Str() + ".tmp-" + std::to_string(getpid()) + "-" + std::to_string(++counter);
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < content.size()) {
        const ssize_t n = write(fd, content.data() + done, content.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        done += static_cast<size_t>(n);
    }
    if (close(fd) != 0 || rename(tmp.c_str(), file.Str().c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

} // namespace macos
