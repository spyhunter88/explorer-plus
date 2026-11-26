#pragma once
// Cửa sổ Tìm kiếm (modeless, thuộc cửa sổ chính; F3 / Ctrl+E / nút kính lúp trên toolbar; Tìm nhanh Ctrl+F: QuickSearch.h trên toolbar).
//
//   Look in:     [C:\Users\me\Documents                ] [Browse…]
//   File name:   [report; *.pdf                                 ]
//   [x] Contents:[hoá đơn                              ] [ ] Match case
//   Subfolders:  [3 ▴▾] [x] All levels  [ ] Hidden items  [x] Include folders
//   [Search] [Stop]   Searching… 1.234 folders, 25 found — C:\Users\me\Documents\a
//   ┌ Name ─────────┬ Folder ─────────┬ Size ┬ Date modified ┬ Match ───────────────┐
//   │ ...           │                 │      │               │ 12: …dòng chứa chữ…  │
//   └───────────────┴─────────────────┴──────┴───────────────┴──────────────────────┘
//   [Open] [Open location in new tab] [Copy path]                              [Close]
//
// Việc tìm chạy trên một luồng riêng (RunFileSearch, core/FileSearch.h) với Win32FileSystem riêng của nó,
// nên cửa sổ đóng giữa chừng không phải chờ: luồng bị huỷ và tự kết thúc (detach).
// Kết quả về theo lô qua PostMessage; danh sách là ListView ảo (LVS_OWNERDATA) nên chục nghìn dòng vẫn nhẹ.

#include <windows.h>

#include <commctrl.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "FileSearch.h"
#include "model/Path.h"

class SearchWindow {
public:
    struct Callbacks {
        std::function<void(const Path&)> openFile;            // mở file bằng ứng dụng mặc định
        std::function<void(const Path&)> openFolderInNewTab;  // thư mục → tab mới
        std::function<void(const Path&)> revealInNewTab;      // tab mới ở thư mục chứa, chọn sẵn mục
        std::function<std::vector<Path>()> thisPcRoots;       // "This PC" → các ổ đĩa sẵn sàng
    };

    SearchWindow() = default;
    ~SearchWindow();
    SearchWindow(const SearchWindow&) = delete;
    SearchWindow& operator=(const SearchWindow&) = delete;

    void SetCallbacks(Callbacks callbacks) { callbacks_ = std::move(callbacks); }
    // Mở (hoặc đưa lên trước) với thư mục gốc `root`. Đang tìm thì giữ nguyên thư mục cũ.
    // `name` (khác rỗng): điền sẵn ô File name (từ Tìm nhanh, F3).
    void Show(HWND owner, const Path& root, const std::wstring* name = nullptr);
    void Destroy();
    // Huỷ mọi lần tìm và chờ luồng của chúng kết thúc (có thể lâu nếu đang kẹt ở ổ mạng — xem
    // MainWindow::OnDestroy, gọi trong vùng có canh giờ).
    void Shutdown();
    HWND Hwnd() const { return hwnd_; }

    // Vòng lặp message: Tab / Enter / Esc trong cửa sổ tìm kiếm (IsDialogMessage).
    static bool PreTranslate(MSG& msg);

private:
    struct Shared;
    struct Row {
        SearchHit    hit;
        std::wstring name, folder, size, modified, match;
        int          icon = -1;
    };

    static INT_PTR CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    INT_PTR HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void OnInit();
    void Layout();
    void StartSearch();
    void StopSearch();
    void DrainResults();
    void UpdateStatus();
    void UpdateButtons();
    void SetRoot(const Path& root);
    void Browse();
    void Activate(int index);
    void OpenLocation(int index);
    void CopyPaths();
    std::vector<int> SelectedIndices() const;
    void ShowContextMenu(POINT screen);
    void SortBy(int column);
    void ApplySort();
    void OnGetDispInfo(NMLVDISPINFOW& info);
    int  IconFor(const SearchHit& hit);
    std::wstring Text(int id) const;
    bool Checked(int id) const;

    HWND hwnd_ = nullptr;
    HWND list_ = nullptr;
    Callbacks callbacks_;
    std::shared_ptr<Shared> current_;   // lần tìm đang chạy (hoặc vừa xong)
    struct Worker {
        std::shared_ptr<Shared> shared;
        std::thread             thread;
    };
    std::vector<Worker> workers_;       // luồng của các lần tìm chưa được join (kể cả lần đã bị thay)
    void ReapWorkers();                 // join các luồng đã xong
    std::vector<Row> rows_;
    bool running_ = false;
    ULONGLONG startTick_ = 0, endTick_ = 0;
    SearchProgress progress_;
    SearchEnd end_ = SearchEnd::Completed;
    int  sortColumn_ = -1;   // -1: thứ tự tìm thấy
    bool sortAscending_ = true;
    std::wstring dispText_;   // bộ đệm cho LVN_GETDISPINFO
    std::map<std::wstring, int> iconCache_;   // đuôi file → chỉ số trong image list hệ thống
    int folderIcon_ = -1;
    SIZE minSize_{};
};
