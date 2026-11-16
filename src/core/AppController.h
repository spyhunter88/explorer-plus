#pragma once
// Điểm nối Core cho một cửa sổ: sở hữu VirtualFS, TabManager, JobQueue (đúng thứ tự tạo / huỷ) và các lệnh
// thao tác file không cần UI. Xem docs/ARCHITECTURE.md §2, §12.
//
// UI giữ: cửa sổ, input, bố cục, vẽ, hộp thoại xác nhận, kéo-thả OLE, clipboard, menu Shell, chế độ thao tác
// bằng hộp thoại của hệ điều hành. Lệnh trong UI = hỏi xác nhận (nếu cần) → gọi AppController.
//
// LUỒNG: mọi hàm chỉ gọi từ UI thread; callback chạy trên UI thread (IAppHost::PostToUI); không hàm nào chặn I/O.

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "JobQueue.h"
#include "TabManager.h"
#include "VirtualFS.h"

class IFileSystem;
class IDirectoryWatcher;
class IAppHost;
class ILaneLock;

struct AppControllerOptions {
    VirtualFSOptions          vfs;
    TabManagerOptions         tabs;
    std::chrono::milliseconds pendingSelectionTimeout{5000};   // ExpectSelection: chờ mục xuất hiện tối đa
};

class AppController {
public:
    AppController(IFileSystem& fs, IDirectoryWatcher& watcher, IAppHost& host, ILaneLock* laneLock = nullptr,
                  AppControllerOptions options = {});
    ~AppController();   // huỷ theo thứ tự: việc lẻ → job → tab → VirtualFS

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    VirtualFS&  Vfs() { return *vfs_; }
    TabManager& Tabs() { return *tabs_; }
    JobQueue*   Jobs() { return jobs_.get(); }   // nullptr sau StopJobs()

    // Huỷ JobQueue trước phần còn lại (chờ thao tác ghi dừng hẳn, file ghi dở được dọn). Dùng khi đóng cửa sổ:
    // phần còn lại (luồng đọc) có thể kẹt ở ổ mạng và được huỷ dưới watchdog — xem ui/win32 OnDestroy.
    void StopJobs();

    // --- Thao tác file (đi qua JobQueue) ---
    // 0 = không có gì để làm: không có nguồn, đích rỗng, hoặc di chuyển vào đúng thư mục đang chứa mọi nguồn.
    JobId CopyOrMove(std::vector<Path> sources, const Path& targetDir, bool move);
    JobId Remove(std::vector<Path> sources, bool permanent);   // Trash hoặc Delete (xoá vĩnh viễn)

    // --- Việc lẻ (luồng nền riêng), xong thì chọn mục mới trong tab ---
    // `name` đã được làm sạch (core/FileNames). done(Result) chạy trên UI thread.
    using Done = std::function<void(const Result<void>&)>;
    void CreateFolder(TabId tab, const Path& dir, Utf8 name, Done done);
    void Rename(TabId tab, const Path& item, Utf8 newName, Done done);

    // --- Chọn một mục khi nó xuất hiện trong tab (sau khi tạo, đổi tên, mở thư mục cha...) ---
    // dir rỗng: thư mục nào cũng được; ngược lại chỉ khi tab đang hiển thị đúng thư mục này (so bằng PathKey).
    void ExpectSelection(TabId tab, Utf8 name, Path dir = {});
    // Gọi mỗi frame / khi snapshot đổi. Trả về (tab, entry) vừa được chọn để UI cuộn tới.
    std::vector<std::pair<TabId, uint32_t>> ApplyPendingSelections();
    bool HasPendingSelections() const { return !pending_.empty(); }

private:
    struct Pending {
        Utf8                                  name;
        Path                                  dir;
        std::chrono::steady_clock::time_point deadline;
    };
    class Worker;

    IFileSystem&                 fs_;
    IAppHost&                    host_;
    AppControllerOptions         options_;
    std::unique_ptr<VirtualFS>   vfs_;
    std::unique_ptr<TabManager>  tabs_;
    std::unique_ptr<JobQueue>    jobs_;
    std::unique_ptr<Worker>      worker_;
    std::map<TabId, Pending>     pending_;
    std::shared_ptr<int>         alive_ = std::make_shared<int>(0);   // chặn callback sau khi bị huỷ
};
