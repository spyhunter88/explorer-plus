#pragma once
// Hộp thoại tiến độ copy / di chuyển / xoá của chế độ "hộp thoại riêng" (Cài đặt → File operations).
//
//   - Hiện khi có job chạy lâu hơn ~0,3 giây (thao tác nhỏ không làm nháy cửa sổ), tự đóng khi hết job.
//   - Mỗi job một dòng: "Moving 3 items from A to B", thanh tiến độ, dung lượng / tốc độ / thời gian còn lại,
//     file đang xử lý, nút Pause/Resume và Cancel. A và B (thư mục nguồn / đích) vẽ màu liên kết: bấm để mở,
//     chuột phải để mở hoặc copy đường dẫn.
//   - Cửa sổ chủ là cửa sổ chính (luôn nằm trên nó). Khi người dùng đóng cửa sổ chính lúc còn job và chọn
//     chạy tiếp ở nền, hộp thoại chuyển sang chế độ nền: có nút trên taskbar, ghi chú "app tự đóng khi xong".
//   - Kết quả (xong / lỗi) vẫn hiện ở thanh đáy cửa sổ chính sau khi job kết thúc.

#include <windows.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "JobQueue.h"
#include "model/Path.h"

// Một đoạn của dòng tiêu đề job ("Copying ", "\"a.txt\"", " from ", "Downloads", …).
// `folder` khác rỗng: tên thư mục nguồn / đích — vẽ màu liên kết; bấm để mở, chuột phải: Open folder / Copy path.
struct JobTitlePart {
    std::wstring text;
    Path         folder;
    bool         shrink = false;   // thiếu chỗ thì rút gọn đoạn này bằng "…" (tên mục, tên thư mục)
    bool operator==(const JobTitlePart&) const = default;
};
using JobTitleParts = std::vector<JobTitlePart>;

class ProgressDialog {
public:
    struct Callbacks {
        std::function<void(JobId, bool pause)> pause;
        std::function<void(JobId)>             cancel;
        std::function<void()>                  cancelAll;    // ✕ / Esc, sau khi người dùng xác nhận
        std::function<void(const Path& dir)>   openFolder;   // tên thư mục trong tiêu đề: bấm / "Open folder"
    };

    ProgressDialog() = default;
    ~ProgressDialog() { Destroy(); }

    ProgressDialog(const ProgressDialog&) = delete;
    ProgressDialog& operator=(const ProgressDialog&) = delete;

    void SetCallbacks(Callbacks callbacks) { callbacks_ = std::move(callbacks); }

    // Hộp thoại xung đột tên đang mở (hoặc null): hộp thoại này xếp xuống dưới nó để không che nhau.
    void SetAvoid(HWND dialog) { avoid_ = dialog; }

    bool Create(HWND owner);
    void Destroy();
    HWND Hwnd() const { return hwnd_; }
    bool Visible() const { return hwnd_ != nullptr; }

    // Chế độ nền: nút trên taskbar + ghi chú. Gọi sau Create.
    void SetBackground(bool background);

    // jobs: chỉ các job chưa kết thúc. titles: "Moving 3 items from A to B" theo JobId.
    // shellOps: số thao tác đang chạy bằng hộp thoại Windows (chỉ ghi chú, không có tiến độ).
    void Update(const std::vector<JobProgress>& jobs, const std::map<JobId, JobTitleParts>& titles, size_t shellOps);

private:
    struct Row {
        JobId id = 0;
        HWND  title = nullptr, bar = nullptr, status = nullptr, file = nullptr, pause = nullptr, cancel = nullptr,
              line = nullptr;
    };
    static INT_PTR CALLBACK Proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp);
    void Rebuild(const std::vector<JobProgress>& jobs);
    void Layout(size_t rows, bool note);
    HWND Child(const wchar_t* cls, DWORD style, int id, HFONT font);

    HWND             hwnd_ = nullptr;
    HWND             note_ = nullptr;
    HWND             avoid_ = nullptr;
    HFONT            boldFont_ = nullptr;
    Callbacks        callbacks_;
    std::vector<Row> rows_;
    std::map<JobId, bool> paused_;
    bool             background_ = false;
    int              nextId_ = 1000;
};
