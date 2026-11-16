// Chuyển đổi chuỗi, đường dẫn và mã lỗi Win32.

#include "win32/Win32Util.h"

#include "TestHarness.h"

using namespace win32;

TEST(Win32Util_WidenNarrowRoundTrip) {
    const Utf8 s = "Tài liệu – 日本語 – emoji 😀";
    CHECK(Narrow(Widen(s)) == s);
    CHECK(Widen("").empty());
    CHECK(Narrow(L"").empty());
}

TEST(Win32Util_ToNativePath) {
    CHECK(ToNativePath(Path("C:/a/b")) == L"\\\\?\\C:\\a\\b");
    CHECK(ToNativePath(Path("C:/")) == L"\\\\?\\C:\\");
    CHECK(ToNativePath(Path("C:")) == L"\\\\?\\C:\\");
    CHECK(ToNativePath(Path("//srv/share/x")) == L"\\\\?\\UNC\\srv\\share\\x");
    CHECK(ToShellPath(Path("C:/a/b")) == L"C:\\a\\b");
    CHECK(ToShellPath(Path("//srv/share/x")) == L"\\\\srv\\share\\x");
}

TEST(Win32Util_FromNativePath) {
    CHECK(FromNativePath(L"\\\\?\\C:\\a\\b").Str() == "C:/a/b");
    CHECK(FromNativePath(L"C:\\a\\b\\").Str() == "C:/a/b");
    CHECK(FromNativePath(L"C:\\").Str() == "C:/");
    CHECK(FromNativePath(L"C:").Str() == "C:/");
    CHECK(FromNativePath(L"\\\\?\\UNC\\srv\\share\\x").Str() == "//srv/share/x");
    CHECK(FromNativePath(L"\\\\srv\\share\\").Str() == "//srv/share/");
    CHECK(FromNativePath(ToNativePath(Path("D:/Thư mục/con"))).Str() == "D:/Thư mục/con");
}

TEST(Win32Util_MapError) {
    CHECK(MapError(ERROR_FILE_NOT_FOUND) == FsErrorCode::NotFound);
    CHECK(MapError(ERROR_ACCESS_DENIED) == FsErrorCode::AccessDenied);
    CHECK(MapError(ERROR_SHARING_VIOLATION) == FsErrorCode::InUse);
    CHECK(MapError(ERROR_FILE_EXISTS) == FsErrorCode::AlreadyExists);
    CHECK(MapError(ERROR_DISK_FULL) == FsErrorCode::DiskFull);
    CHECK(MapError(ERROR_NOT_SAME_DEVICE) == FsErrorCode::NotSupported);
    CHECK(MapError(ERROR_REQUEST_ABORTED) == FsErrorCode::Cancelled);
    CHECK(MapError(ERROR_BAD_NETPATH) == FsErrorCode::NetworkUnavailable);

    const FsError e = MakeError(ERROR_ACCESS_DENIED, Path("C:/x"));
    CHECK(e.nativeCode == ERROR_ACCESS_DENIED);
    CHECK(!e.nativeMessage.empty());
    CHECK(e.nativeMessage.back() != '\n');
}

TEST(Win32Util_FileTime) {
    // 1970-01-01 00:00:00 UTC
    FILETIME epoch;
    epoch.dwLowDateTime = static_cast<DWORD>(116444736000000000ULL & 0xFFFFFFFF);
    epoch.dwHighDateTime = static_cast<DWORD>(116444736000000000ULL >> 32);
    CHECK(FileTimeToUnix100ns(epoch) == 0);
}

TEST(Win32Util_PathKey) {
    using win32::PathKeyOf;
    CHECK(PathKeyOf(Path("C:/Users/Foo")) == PathKeyOf(Path("c:/users/FOO/")));
    CHECK(PathKeyOf(Path("C:/")) == PathKeyOf(Path("c:/")));
    CHECK(PathKeyOf(Path("C:/")) == "C:/");   // root giữ dấu '/'
    CHECK(PathKeyOf(Path("//srv/Share/a")) == PathKeyOf(Path("//SRV/share/A")));
    CHECK(PathKeyOf(Path("C:/Tài liệu")) == PathKeyOf(Path("C:/TÀI LIỆU")));
    CHECK(PathKeyOf(Path("C:/a")) != PathKeyOf(Path("C:/ab")));
    CHECK(IsUnderKey(PathKeyOf(Path("C:/A/b")), PathKeyOf(Path("c:/a"))));
    CHECK(!IsUnderKey(PathKeyOf(Path("C:/ab")), PathKeyOf(Path("c:/a"))));
}
