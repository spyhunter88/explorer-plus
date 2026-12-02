#pragma once
// Mở thư mục từ ngoài app (bấm thư mục ở desktop / Explorer / app khác, jump list, menu chuột phải):
// nếu đã có cửa sổ ExplorerPlus đang mở thì chuyển đường dẫn sang cửa sổ được dùng gần nhất để nó mở thêm tab,
// thay vì mỗi lần lại mở một cửa sổ mới kèm toàn bộ tab của phiên trước.
//
// Cơ chế: mỗi cửa sổ chính ghi thời điểm được kích hoạt gần nhất vào một thuộc tính cửa sổ (MarkActive).
// Tiến trình mới tìm cửa sổ cùng lớp, cùng exe, đang hiện và không bị khoá bởi hộp thoại modal, chọn cửa sổ có
// thời điểm mới nhất rồi gửi đường dẫn qua WM_COPYDATA. Cửa sổ nhận trả TRUE thì tiến trình mới thoát;
// không cửa sổ nào nhận (không có, đang chạy nền, bản cũ không hiểu gói, khác quyền quản trị) thì mở như cũ.

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace window_handoff {

// COPYDATASTRUCT::dwData của gói "mở các đường dẫn này". Dữ liệu: các chuỗi UTF-16, mỗi chuỗi kết thúc bằng L'\0'.
inline constexpr ULONG_PTR kOpenPathsData = 0x45504F50;   // 'EPOP'

// Gọi khi cửa sổ chính được kích hoạt (WM_ACTIVATE) và khi vừa tạo.
void MarkActive(HWND hwnd);
// Gọi trước khi huỷ cửa sổ (thuộc tính phải được gỡ trước WM_NCDESTROY).
void Unmark(HWND hwnd);

// Gửi `paths` (đường dẫn tuyệt đối hoặc "This PC") tới cửa sổ lớp `className` của cùng exe được dùng gần nhất.
// true = một cửa sổ đã nhận và mở các tab; tiến trình gọi không cần tạo cửa sổ.
bool SendToRunningWindow(const wchar_t* className, const std::vector<std::wstring>& paths);

// Đọc gói WM_COPYDATA. nullopt nếu không phải gói kOpenPathsData hợp lệ. Gói đến từ tiến trình bất kỳ:
// chỉ đọc trong phạm vi cbData.
std::optional<std::vector<std::wstring>> ReadPaths(const COPYDATASTRUCT& data);

} // namespace window_handoff
