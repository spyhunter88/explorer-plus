#pragma once
// Hằng số và hàm tiện ích dùng chung giữa các file MainWindow*.cpp (chỉ include từ các file đó).
// Mỗi file .cpp viết `using namespace mainwindow;` sau phần include.

#include <windows.h>

#include <shellapi.h>

#include <string>
#include <string_view>

#include "BackgroundRunner.h"
#include "FileNames.h"
#include "model/Path.h"
#include "win32/Win32Util.h"

float MinColumnWidth(int column);   // MainWindowPaint.cpp

namespace mainwindow {

inline constexpr UINT_PTR kJobTimer = 1;
inline constexpr UINT_PTR kClearJobsTimer = 2;
inline constexpr UINT_PTR kDrivesTimer = 3;       // cập nhật dung lượng ổ đĩa định kỳ
inline constexpr UINT_PTR kBackgroundTimer = 4;   // chế độ chạy nền: cập nhật tiến độ, kiểm tra đã xong chưa
inline constexpr UINT_PTR kMarqueeTimer = 5;      // kéo khung chọn ra ngoài danh sách: tự cuộn
inline constexpr UINT_PTR kLoadingTimer = 6;      // có tab đang tải: vẽ lại theo nhịp (chỉ báo đang tải / đang chờ)

// Chỉ báo khi tab chờ liệt kê (ổ mạng, điện thoại...): dưới kLoadingShowMs không hiện gì (SSD không nháy);
// tới kLoadingShowMs: "⋯" trên tab + thanh chạy dưới ô địa chỉ; tới kLoadingSlowMs: dòng báo "Đang chờ…" có nút Huỷ.
inline constexpr ULONGLONG kLoadingShowMs = 250;
inline constexpr ULONGLONG kLoadingSlowMs = 2000;

// Vùng của BackgroundRunner cho việc không gắn với một đường dẫn (xem BackgroundRunner.h).
inline const std::string kPlacesDomain = "shell:places";    // Quick access, Recent (Shell có thể chạm share chết)
inline const std::string kDrivesDomain = "shell:drives";    // danh sách ổ, thư mục đồng bộ, ổ mạng đã nhớ
inline const std::string kCleanupDomain = "cleanup";        // dọn file tạm copy dở (có thể chạm share chết)
inline constexpr UINT kShellOpDoneMessage = WM_APP + 20;      // ShellFileOperations báo xong một thao tác
inline constexpr UINT kBackgroundDoneMessage = WM_APP + 21;   // chạy nền xong hết → huỷ cửa sổ, thoát

inline constexpr float kTitleHeight = 40;     // phải khớp MainWindowPaint.cpp
inline constexpr UINT kAppIconId = 1;          // app.rc
inline constexpr size_t kCrumbMenuMax = 60;    // số thư mục con tối đa trong menu › của ô địa chỉ
inline constexpr float kSearchRowH = 26;       // hàng kết quả của ô tìm kiếm (MainWindowSearch.cpp, hit-test)

inline bool KeyDown(int vk) { return GetKeyState(vk) < 0; }

// So sánh đường dẫn không phân biệt hoa thường (theo quy tắc của hệ thống file Windows).
inline bool SamePathCI(std::string_view a, std::string_view b) {
    if (a.size() == b.size() && a == b) return true;
    const std::wstring wa = win32::Widen(a), wb = win32::Widen(b);
    return CompareStringOrdinal(wa.c_str(), static_cast<int>(wa.size()), wb.c_str(), static_cast<int>(wb.size()),
                                TRUE) == CSTR_EQUAL;
}

// `path` là `ancestor` hoặc nằm trong cây con của nó.
inline bool IsSameOrInside(const Path& path, const Path& ancestor) {
    const Utf8& p = path.Str();
    Utf8 prefix = ancestor.Str();
    if (SamePathCI(p, prefix)) return true;
    if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
    return p.size() > prefix.size() && SamePathCI(std::string_view(p).substr(0, prefix.size()), prefix);
}

// '&' trong menu Win32 là ký tự gạch chân phím tắt.
inline std::wstring MenuText(std::wstring s) {
    for (size_t i = s.find(L'&'); i != std::wstring::npos; i = s.find(L'&', i + 2)) s.insert(i, 1, L'&');
    return s;
}

// domain: IFileSystem::IoDomain(path) — Shell chạm tới thư mục; share chết chỉ giữ lại việc của vùng đó.
inline void OpenInExplorer(BackgroundRunner& runner, const std::string& domain, const Path& path, bool select) {
    const std::wstring shellPath = win32::ToShellPath(path);
    runner.Post(domain, [shellPath, select] {
        if (select) {
            const std::wstring args = L"/select,\"" + shellPath + L"\"";
            ShellExecuteW(nullptr, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        } else {
            ShellExecuteW(nullptr, L"explore", shellPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    });
}

// Tên người dùng gõ khi đổi tên / tạo thư mục: quy tắc ở core/FileNames (kWindowsNameRules — đường dẫn \\?\ của
// Win32FileSystem không tự cắt khoảng trắng / dấu chấm cuối như Win32, sẽ tạo ra mục Shell không mở được).
// Trả về rỗng và đặt `error` nếu tên không hợp lệ.
inline std::wstring CleanFileName(const std::wstring& typed, std::wstring& error) {
    const CleanedName c = ::CleanFileName(win32::Narrow(typed), kWindowsNameRules);
    const std::wstring name = win32::Widen(c.name);
    switch (c.problem) {
    case NameProblem::None: return name;
    case NameProblem::Empty: error = L"The name cannot be empty."; break;
    case NameProblem::InvalidChar:
        error = L"A name cannot contain any of these characters: / \\ : * ? \" < > |";
        break;
    case NameProblem::Reserved: error = L"\"" + name + L"\" is a name reserved by Windows."; break;
    }
    return {};
}

// Phần tên được bôi sẵn khi đổi tên (đơn vị UTF-16 cho ô EDIT).
inline std::wstring StemSelectionEnd(const std::wstring& name, bool isDirectory) {
    const Utf8 utf8 = win32::Narrow(name);
    return win32::Widen(StemForRename(utf8, isDirectory));
}

} // namespace mainwindow
