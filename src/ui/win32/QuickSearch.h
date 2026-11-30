#pragma once
// Tìm nhanh (Ctrl+F): khung nổi kiểu Spotlight của macOS, đặt ở phía trên cửa sổ chính.
//
//   ┌──────────────────────────────────────────────────────────┐
//   │ 🔍  báo cáo                                              │
//   ├──────────────────────────────────────────────────────────┤
//   │ Frequently used                                          │
//   │ [icon] Báo cáo tháng 5.xlsx                     opened 12× │
//   │        D:\Work\2026                                      │
//   │ [icon] ...                                               │
//   ├──────────────────────────────────────────────────────────┤
//   │ ↵ Open   Ctrl+↵ Show in folder   F3 Advanced   Esc Close │
//   └──────────────────────────────────────────────────────────┘
//
// Ô trống: các file hay dùng nhất (usage.txt, xếp theo frecency — core/persist/FileUsage.h).
// Gõ chữ: lọc file / thư mục hay dùng và mục Gần đây (Recent của Windows) theo tên. Không duyệt thư mục hiện tại:
// việc đó là của ô tìm kiếm trên hàng điều hướng của panel (MainWindowSearch.cpp, core/PaneSearch.h).
// So khớp: mọi từ đều phải có trong tên, không phân biệt hoa thường và dấu ("bao cao" khớp "Báo cáo").
//
// Mất tiêu điểm (bấm ra ngoài) thì tự ẩn, như Spotlight.
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "Theme.h"
#include "model/Path.h"
class QuickSearch {
public:
    // Một mục "đã dùng" do MainWindow cung cấp (usage.txt, thư mục hay mở trong folders.txt, mục Gần đây).
    struct UsedItem {
        Path     path;
        bool     directory = false;
        double   weight = 0;   // càng lớn càng hay dùng
        uint32_t opens = 0;
    };
    struct Callbacks {
        std::function<std::vector<UsedItem>()>   usedItems;       // đã xếp hạng, file trước
        std::function<void(const Path&)>         openFile;        // mở bằng ứng dụng mặc định
        std::function<void(const Path&)>         openFolder;      // tab đang hoạt động đi tới thư mục
        std::function<void(const Path&)>         reveal;          // tab đang hoạt động → thư mục chứa, chọn mục
        std::function<void(const Path&)>         forget;          // bỏ khỏi danh sách hay dùng
        std::function<void(const std::wstring&)> advancedSearch;  // cửa sổ Tìm kiếm đầy đủ, điền sẵn tên
    };
    QuickSearch() = default;
    ~QuickSearch();
    QuickSearch(const QuickSearch&) = delete;
    QuickSearch& operator=(const QuickSearch&) = delete;
    void SetCallbacks(Callbacks callbacks) { callbacks_ = std::move(callbacks); }
    // Hiện (hoặc chọn lại chữ nếu đang hiện).
    void Show(HWND owner, const Theme& theme);
    void Hide();
    bool Visible() const { return hwnd_ && IsWindowVisible(hwnd_); }
private:
    struct Item {
        Path         path;
        Utf8         key;              // PathKey (giữ mục đang chọn khi dựng lại danh sách)
        bool         directory = false;
        bool         used = false;     // từ danh sách hay dùng
        uint32_t     opens = 0;
        double       weight = 0;
        int          score = 0;        // điểm khớp tên (QuickMatchScore)
        std::wstring name, folder;
        int          icon = -1;
    };
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    bool    HandleEditKey(UINT vk);
    void Create(HWND owner);
    void UpdateFonts();
    void Layout();
    void Paint(HDC dc);
    void OnQueryChanged();
    void RebuildUsedMatches();
    void Rebuild();   // used_ → items_, giữ mục đang chọn
    void MoveSelection(int delta);
    void EnsureVisible();
    void Activate(int index, bool reveal);
    void ShowContextMenu(int index, POINT screen);
    void Forget(int index);
    int  ItemAt(POINT client) const;
    int  IconFor(const Item& item);
    int  VisibleRows() const;
    int  Px(int dip) const { return MulDiv(dip, static_cast<int>(dpi_), 96); }
    std::wstring Query() const;
    HWND hwnd_ = nullptr;
    HWND edit_ = nullptr;
    HWND owner_ = nullptr;
    Callbacks callbacks_;
    Theme theme_ = MakeTheme(false);
    UINT  dpi_ = 96;
    bool  roundCorners_ = false;   // DWM bo góc + viền (Windows 11); không thì tự vẽ viền
    HFONT queryFont_ = nullptr, nameFont_ = nullptr, smallFont_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    std::vector<QuickSearch::UsedItem> usedAll_;   // nạp lại mỗi lần Show (bỏ file không còn)
    std::vector<Utf8>                  usedKeys_;  // khoá tìm kiếm của tên, song song với usedAll_
    std::vector<Item> used_;      // mục hay dùng khớp truy vấn
    std::vector<Item> items_;     // đang hiện
    Utf8 queryKey_;
    int  selected_ = -1, hover_ = -1, top_ = 0;
};
