#pragma once
// Đăng ký cửa sổ vào danh sách cửa sổ Shell (IShellWindows) như một cửa sổ Explorer đang hiện thư mục của tab đang
// mở, để SHOpenFolderAndSelectItems chọn được file trong app. Đó là hàm mà "Show in folder" của Chrome / Edge /
// Firefox, "Open file location", trình tải torrent... gọi:
//   1. Tìm trong IShellWindows một cửa sổ đang hiện thư mục đó. Có → hỏi IShellBrowser (IServiceProvider) →
//      QueryActiveShellView → IShellView::SelectItem(pidl con) cho từng mục.
//   2. Không có → mở thư mục bằng trình mở thư mục mặc định (ExplorerPlus khi bật "Replace default"; instance mới
//      chuyển thư mục sang cửa sổ đang chạy, xem WindowHandoff.h), rồi chờ một cửa sổ đăng ký thư mục đó và làm
//      như bước 1.
// Không đăng ký thì app chỉ nhận được đường dẫn thư mục, không biết file nào cần chọn.
//
// Mỗi cửa sổ một mục đăng ký (IShellWindows gắn mục với HWND), vị trí = thư mục của tab đang mở; đổi tab / điều hướng
// → SetLocation (IShellWindows::OnNavigate). Chỉ dùng trên UI thread (COM STA): lời gọi SelectItem từ tiến trình
// khác đến qua vòng lặp thông điệp của thread này.

#include <windows.h>

#include <ole2.h>   // WIN32_LEAN_AND_MEAN bỏ phần OLE mà exdisp.h cần
#include <exdisp.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "model/Path.h"

class ShellWindowRegistration {
public:
    // folder: thư mục đang đăng ký; name: tên mục (trong folder) cần chọn; deselectOthers: mục đầu của một lần
    // "Show in folder" (bỏ chọn các mục khác), false: chọn thêm.
    using SelectHandler = std::function<void(const Path& folder, const std::wstring& name, bool deselectOthers)>;

    ShellWindowRegistration();
    ~ShellWindowRegistration();   // Revoke

    ShellWindowRegistration(const ShellWindowRegistration&) = delete;
    ShellWindowRegistration& operator=(const ShellWindowRegistration&) = delete;

    void Attach(HWND hwnd, SelectHandler onSelect);
    // PIDL đầy đủ của thư mục (SHParseDisplayName; PIDL "đơn giản" dựng từ chuỗi không khớp khi IShellWindows so
    // vị trí). Có thể chặn (ổ mạng): gọi trên luồng nền. Rỗng: không chuyển được.
    static std::vector<uint8_t> ParseFolder(const Path& folder);
    // Đăng ký lần đầu, hoặc báo đã sang thư mục khác (pidl: ParseFolder(folder)). pidl rỗng → Revoke.
    void SetLocation(const Path& folder, std::vector<uint8_t> pidl);
    void Revoke();
    const Path& Location() const { return location_; }

private:
    class Bridge;

    HWND                                 hwnd_ = nullptr;
    SelectHandler                        onSelect_;
    Microsoft::WRL::ComPtr<IShellWindows> windows_;
    Bridge*                              bridge_ = nullptr;   // COM, đếm tham chiếu
    long                                 cookie_ = 0;
    bool                                 registered_ = false;
    Path                                 location_;
    std::vector<uint8_t>                 pidl_;   // PIDL của location_
};
