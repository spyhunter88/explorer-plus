#pragma once
// Tích hợp Shell của Windows, chạy trên UI thread (COM STA):
//   - Menu chuột phải của Explorer cho các mục đang chọn
//   - Clipboard dạng file (CF_HDROP), tương thích copy/dán với Explorer
//   - Mở file bằng ứng dụng mặc định

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "model/Path.h"

// Mục menu của app chèn vào menu Shell. Chữ rỗng = vạch ngăn. id phải >= kAppMenuFirst.
struct AppMenuItem {
    UINT         id = 0;
    std::wstring text;
    UINT         flags = 0;   // MF_CHECKED, MF_GRAYED, MF_DEFAULT...
    std::vector<AppMenuItem> submenu;   // khác rỗng: mục mở menu con (id của chính nó không được dùng)
};
constexpr UINT kAppMenuFirst = 0x8000;   // lệnh Shell dùng 1..0x7FFF

// Hiện menu ngữ cảnh của Explorer (giống "Show more options" của Windows 11). Mọi mục phải cùng thư mục cha.
// `top` / `bottom`: lệnh riêng của app đặt trên / dưới các lệnh Shell.
// `intercept(verb)` trả true nếu app tự xử lý verb đó (ví dụ "rename"); khi đó Shell không chạy lệnh.
// Trả về id lệnh của app được chọn, hoặc 0 (Shell đã chạy lệnh / người dùng huỷ).
UINT ShowShellContextMenu(HWND hwnd, const std::vector<Path>& items, POINT screenPoint, bool extended,
                          const std::function<bool(const std::wstring& verb)>& intercept,
                          const std::vector<AppMenuItem>& top = {}, const std::vector<AppMenuItem>& bottom = {});

// Đổi tên qua Shell (IShellFolder::SetNameOf) — dùng cho ổ đĩa (nhãn ổ): Windows tự hỏi quyền quản trị
// khi cần, giống Explorer. Trả false và đặt `error` nếu thất bại (huỷ UAC: false, error rỗng).
bool ShellRename(HWND hwnd, const Path& item, const std::wstring& newName, std::wstring& error);
// Hộp thoại Properties của Shell (file, thư mục, ổ đĩa, This PC).
void ShowShellProperties(HWND hwnd, const Path& item);
// Chạy một verb trong menu Shell của các mục (cùng thư mục cha), như khi chọn nó trong menu Explorer:
// "properties", "openas", "pintohome", "unpinfromhome", "eject", "Windows.ModernShare"...
// Trả false nếu menu của các mục không có verb đó.
bool InvokeShellVerb(HWND hwnd, const std::vector<Path>& items, const wchar_t* verb);
// Hộp thoại "Open with" của Windows (chọn ứng dụng, tuỳ chọn "Always use this app") cho một file, rồi mở file.
// Không đi qua verb "openas": khi loại file đã có ứng dụng gợi ý, menu Shell chỉ có menu con "Open with" do
// handler dựng lười (IContextMenu3, lúc menu con mở ra) nên không tìm được verb. Huỷ hộp thoại vẫn trả true.
bool ShowOpenWithDialog(HWND hwnd, const Path& file);
// Nén các mục (cùng thư mục cha) thành file .zip cạnh chúng, bằng engine zip của Windows — như
// "Send to → Compressed (zipped) folder": Windows đặt tên theo mục đầu tiên, tự hiện tiến trình, chạy nền.
bool CompressToZip(HWND hwnd, const std::vector<Path>& items);

// Giải nén `archive` vào `destDir` bằng chính Shell: mở file nén như một thư mục ảo (zipfldr cho .zip,
// cabview cho .cab, Windows 11 còn .7z / .rar / .tar…) rồi copy toàn bộ nội dung bằng IFileOperation —
// tiến trình, trùng tên, xin quyền quản trị đều là hộp thoại của Windows. Tạo `destDir` nếu chưa có.
// CHẶN tới khi xong: chỉ gọi từ luồng STA nền (ShellFileOperations::StartExtract).
// false + `error` (câu thông báo cho người dùng): Shell không mở được file nén, không tạo được thư mục đích,
// hoặc thao tác thất bại.
bool ExtractArchive(const Path& archive, const Path& destDir, std::wstring& error);

// Window proc gọi hàm này trước tiên; trả true nếu thông điệp thuộc về menu Shell đang mở
// (submenu "Gửi tới", "Mở bằng"... cần IContextMenu2/3).
bool HandleShellMenuMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);

struct ClipboardFiles {
    std::vector<Path> paths;
    bool              cut = false;
};

bool SetClipboardFiles(HWND hwnd, const std::vector<Path>& paths, bool cut);
bool SetClipboardText(HWND hwnd, const std::wstring& text);   // CF_UNICODETEXT
std::optional<ClipboardFiles> GetClipboardFiles(HWND hwnd);
// Chỉ đọc cờ "cắt" (CFSTR_PREFERREDDROPEFFECT), KHÔNG đọc danh sách đường dẫn: dùng khi chỉ cần biết clipboard
// có phải dạng "cắt" hay không. nullopt = không mở được clipboard (app khác đang giữ).
std::optional<bool> GetClipboardCut(HWND hwnd);
// Đọc danh sách đường dẫn trong một khối CF_HDROP bằng MỘT lượt quét (O(tổng số ký tự)).
// Đừng dùng DragQueryFileW theo chỉ số: danh sách là các chuỗi gói liền không có bảng chỉ số, nên lấy mục thứ i
// phải quét lại từ đầu → O(n²). Đo thực tế: 102.000 mục mất 251 giây theo chỉ số, 18 ms khi quét một lượt.
// Khối đến từ app bất kỳ: hàm chỉ đọc trong phạm vi GlobalSize và chịu được khối thiếu dấu kết thúc.
std::vector<Path> PathsFromHDrop(HGLOBAL block);
