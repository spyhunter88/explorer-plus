#pragma once
// Chế độ "hộp thoại Windows" (Cài đặt → File operations): copy / di chuyển / xoá bằng IFileOperation,
// tức đúng các hộp thoại tiến độ, trùng tên, xin quyền quản trị của File Explorer; Ctrl+Z trong Explorer
// hoàn tác được.
//
// Mỗi thao tác chạy trên một luồng STA riêng, hộp thoại không có cửa sổ chủ, nên không phụ thuộc vào
// cửa sổ chính: cửa sổ chính bị ẩn (đóng khi đang chạy) thì hộp thoại vẫn còn. IFileOperation không huỷ
// được từ bên ngoài, nên app chờ mọi thao tác xong rồi mới thoát (MainWindow::OnClose).

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "JobQueue.h"

class ShellFileOperations {
public:
    // Xong mỗi thao tác: PostMessage(notify, doneMessage, 0, 0) (để làm mới, kiểm tra thoát khi rảnh).
    ShellFileOperations(HWND notify, UINT doneMessage) : notify_(notify), doneMessage_(doneMessage) {}
    ~ShellFileOperations();   // chờ mọi thao tác xong

    ShellFileOperations(const ShellFileOperations&) = delete;
    ShellFileOperations& operator=(const ShellFileOperations&) = delete;

    void   Start(JobType type, std::vector<Path> sources, Path targetDir);
    // Giải nén `archive` vào `destDir` (tạo nếu chưa có) bằng Shell — xem ExtractArchive trong
    // ShellIntegration.h. Luôn đi qua đây (JobQueue riêng của app không đọc được file nén), kể cả khi
    // Cài đặt đang dùng hộp thoại riêng. Thất bại → báo lỗi bằng MessageBox từ luồng nền, như các hộp
    // thoại của IFileOperation (không có cửa sổ chủ).
    void   StartExtract(Path archive, Path destDir);
    size_t Active() const { return active_.load(); }

private:
    void Launch(std::function<void()> work);   // chạy `work` trên một luồng STA riêng, đếm vào Active()
    void JoinFinished();

    HWND                     notify_;
    UINT                     doneMessage_;
    std::atomic<size_t>      active_{0};
    std::mutex               mutex_;
    std::vector<std::thread> threads_;
    std::vector<std::thread::id> finished_;
};
