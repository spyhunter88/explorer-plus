// Chuyển đổi chuỗi, đường dẫn và mã lỗi Win32.

#include "win32/Win32Util.h"

#include "model/FileEntry.h"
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

TEST(Win32Util_SearchKey) {
    // Bỏ hoa thường và dấu Latin (tiếng Việt, Pháp, Đức...).
    CHECK(SearchKey(std::string_view("Báo Cáo THÁNG 5.xlsx")) == "bao cao thang 5.xlsx");
    CHECK(SearchKey(std::string_view("Đường Ưu Ơn")) == "duong uu on");
    CHECK(SearchKey(std::string_view("Crème Brûlée Ünïcode")) == "creme brulee unicode");
    CHECK(SearchKey(std::wstring_view(L"ÀÉ")) == "ae");
    CHECK(SearchKey(std::string_view("README.md")) == "readme.md");
    CHECK(SearchKey(std::string_view("")).empty());
    // Hàn: âm tiết được ghép lại sau NFD → không khớp nửa âm tiết.
    const Utf8 han = SearchKey(std::string_view("한국어 문서"));
    CHECK(han == "한국어 문서");
    CHECK(han.find(SearchKey(std::string_view("하"))) == Utf8::npos);
    CHECK(han.find(SearchKey(std::string_view("국어"))) != Utf8::npos);
    // Nhật: dấu ゛ ゜ là một phần của chữ, không bị bỏ ("が" ≠ "か"); chữ Hán, katakana giữ nguyên.
    CHECK(SearchKey(std::string_view("がぱ")) == "がぱ");
    CHECK(SearchKey(std::string_view("がっこう")).find(SearchKey(std::string_view("か"))) == Utf8::npos);
    CHECK(SearchKey(std::string_view("日本語のファイル")) == "日本語のファイル");
    // Dạng NFD (tên từ macOS / ổ mạng) cho cùng khoá với dạng NFC.
    CHECK(SearchKey(std::wstring_view(L"Ba\u0301o")) == SearchKey(std::wstring_view(L"B\u00E1o")));
    CHECK(SearchKey(std::wstring_view(L"\u1100\u1161")) == SearchKey(std::string_view("가")));
    // Cyrillic, Hy Lạp: chữ thường.
    CHECK(SearchKey(std::string_view("ДОКУМЕНТ")) == "документ");
}
TEST(Win32Util_PlaceholderFilesAreOffline) {
    constexpr DWORD kCloudTag = 0x9000601A;   // IO_REPARSE_TAG_CLOUD_6
    const uint16_t file = win32::FlagsFromAttributes(
        FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS, kCloudTag);
    CHECK((file & EntryFlag_Offline) != 0);
    CHECK((file & EntryFlag_Symlink) == 0);   // reparse point cloud không phải liên kết
    CHECK((win32::FlagsFromAttributes(FILE_ATTRIBUTE_OFFLINE) & EntryFlag_Offline) != 0);
    // Thư mục placeholder: liệt kê được, không phải "chưa tải về".
    const uint16_t dir = win32::FlagsFromAttributes(
        FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_RECALL_ON_OPEN, kCloudTag);
    CHECK((dir & EntryFlag_Offline) == 0);
    CHECK((dir & EntryFlag_Symlink) == 0);
    CHECK((win32::FlagsFromAttributes(FILE_ATTRIBUTE_ARCHIVE) & EntryFlag_Offline) == 0);
}