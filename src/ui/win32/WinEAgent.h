#pragma once
// Tiến trình nền bắt phím Win+E (docs/ARCHITECTURE.md §12).
//
// Trên các bản Windows 11 mới (đã thấy trên build 26340), Explorer xử lý Win+E ngay trong tiến trình của nó,
// không còn đi qua verb "opennewwindow" của CLSID {52205fd8-…} nữa, nên khoá registry ghi đè không có tác dụng.
// Cách thay: cùng file exe chạy với tham số `--wine-agent` (không có cửa sổ), cài hook bàn phím mức thấp
// (WH_KEYBOARD_LL), nuốt phím E khi đang giữ phím Windows rồi chạy app với `--win-e`.
// Agent tự chạy khi đăng nhập (HKCU\…\Run) — chỉ khi người dùng bật Win+E trong Cài đặt.
//
// `--win-e` (từ agent hoặc khoá registry ở trên): đã có cửa sổ thì thêm tab This PC vào cửa sổ dùng gần nhất
// (WindowHandoff.h); chưa có thì mở cửa sổ mới như khi mở app.

#include <string>

namespace wine_agent {

constexpr const wchar_t* kArgument = L"--wine-agent";
constexpr const wchar_t* kLaunchArgument = L"--win-e";

// Vòng lặp của agent (gọi từ wWinMain khi có `--wine-agent`). Trả về mã thoát.
int Run();

// Agent có được đăng ký chạy khi đăng nhập (trỏ tới đúng exe này) không.
bool IsRegistered();
// Ghi/xoá khoá Run, đồng thời khởi động/dừng agent ngay. false + error nếu không ghi được registry.
bool SetRegistered(bool enable, std::wstring& error);
// Khởi động agent nếu đã đăng ký mà chưa chạy (ví dụ vừa cập nhật exe). Gọi khi app mở.
void EnsureRunning();

std::wstring ThisExe();

// Bản cũ (tên "Dual File Manager"): xoá khoá Run cũ và dừng agent cũ nếu đang chạy.
// Trả true nếu bản cũ đã bật Win+E (để bật lại bằng tên mới).
bool RemoveLegacyRegistration();

} // namespace wine_agent
