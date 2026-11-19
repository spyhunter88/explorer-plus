#pragma once
// Menu chuột phải kiểu Windows 11 (gọn): hàng icon ở trên (Cut, Copy, Rename, Share, Delete), rồi các lệnh hay
// dùng, cuối cùng là "Show more options" mở menu đầy đủ của Explorer.
// Windows không cho ứng dụng khác dùng menu XAML của Explorer, nên đây là bản tự vẽ (Direct2D) theo cùng bố cục.
//
// Popup không nhận focus (giống menu Win32): bắt chuột bằng SetCapture, đọc phím trong vòng lặp modal riêng.
// Cửa sổ và renderer được giữ lại giữa các lần mở để menu hiện tức thì.

#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "D2DRenderer.h"
#include "Theme.h"

struct CompactMenuItem {
    UINT           id = 0;
    std::wstring   text;               // hàng icon: hiện thành tooltip
    const wchar_t* glyph = nullptr;    // Segoe Fluent Icons / MDL2
    std::wstring   shortcut;           // chữ mờ bên phải ("Ctrl+Shift+C")
    bool           enabled = true;
    bool           bold = false;       // lệnh mặc định (Open)
    bool           separatorBefore = false;
    bool           checked = false;    // vạch nhấn bên trái (ví dụ: tab đang mở trong danh sách tab)
    UINT           closeId = 0;        // khác 0: nút ✕ bên phải (chuột giữa / Delete cũng vậy), xem Show()
    // Khác rỗng: mục mở menu con (mũi tên › bên phải; id của chính mục này không bao giờ được trả về).
    // Mở bằng cách rê chuột, bấm, Enter hoặc →; Esc / ← / rê chuột về menu cha đóng menu con.
    std::vector<CompactMenuItem> submenu;
};

class CompactMenu {
public:
    CompactMenu() = default;
    ~CompactMenu();
    CompactMenu(const CompactMenu&) = delete;
    CompactMenu& operator=(const CompactMenu&) = delete;

    // Modal. Trả id lệnh được chọn, hoặc 0 nếu huỷ. Shift+F10 / phím Menu trả `moreId` (nếu khác 0).
    // Bấm nút ✕ của một mục: gọi onClose(closeId) mà KHÔNG đóng menu; trả về true thì mục đó bị gỡ khỏi menu.
    // Menu cao hơn màn hình: cuộn bằng con lăn / phím mũi tên.
    UINT Show(HWND owner, POINT screen, const std::vector<CompactMenuItem>& iconRow,
              const std::vector<CompactMenuItem>& items, const Theme& theme, UINT dpi, UINT moreId,
              std::function<bool(UINT closeId)> onClose = {});
    // Đổi chữ của một mục khi menu đang mở (ví dụ trong onClose: cập nhật dòng "N tabs open").
    void SetItemText(UINT id, std::wstring text);

private:
    struct Slot {
        bool        icon;     // thuộc hàng icon
        size_t      index;    // vào iconRow_ / items_
        D2D1_RECT_F rect;     // toạ độ nội dung (chưa trừ scroll_)
        D2D1_RECT_F close{};  // nút ✕ (rỗng nếu không có)
    };

    static LRESULT CALLBACK StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Proc(UINT msg, WPARAM wp, LPARAM lp);
    bool EnsureWindow();
    void Layout();
    void Paint();
    int  SlotAt(float x, float y) const;
    int  SlotAtScreen(POINT screen) const;   // -1 nếu ngoài menu
    void SetHot(int slot, bool fromKeyboard);
    void MoveHot(int delta, bool horizontal);
    void Activate(int slot);
    bool HasSubmenu(int slot) const;
    // Mở menu con của `slot` (modal lồng nhau: cửa sổ riêng, vòng lặp riêng) và chờ nó đóng.
    void OpenSubmenu(int slot);
    void CloseItem(int slot);
    void EnsureHotVisible();
    void ScrollBy(float dy);
    void Resize();   // đặt lại kích thước cửa sổ theo nội dung (giữ góc trên-trái)
    void UpdateTooltip();
    float Scale() const { return static_cast<float>(dpi_) / 96.0f; }

    HWND hwnd_ = nullptr;
    HWND tooltip_ = nullptr;
    HWND owner_ = nullptr;
    UINT dpi_ = 96;
    D2DRenderer renderer_;
    bool rendererReady_ = false;
    Theme theme_ = MakeTheme(false);

    std::vector<CompactMenuItem> iconRow_;
    std::vector<CompactMenuItem> items_;
    std::vector<Slot>            slots_;
    float width_ = 0, height_ = 0, iconRowBottom_ = 0;
    float viewH_ = 0, scroll_ = 0;   // chiều cao cửa sổ (DIP) và độ cuộn khi nội dung cao hơn màn hình
    float maxViewH_ = 0;
    bool  hotClose_ = false;         // chuột đang ở trên nút ✕ của mục hot_
    std::function<bool(UINT)> onClose_;
    // Menu con: parent_ / child_ là cùng lớp này. `dismissAll_` = người dùng bấm ra ngoài cả cây menu
    // (menu cha cũng phải đóng); `reopenBlock_` = mục vừa đóng menu con, chưa mở lại khi chuột còn ở đó.
    CompactMenu*                 parent_ = nullptr;
    std::unique_ptr<CompactMenu> child_;
    bool  isSubmenu_ = false;
    bool  dismissAll_ = false;
    int   submenuSlot_ = -1;
    int   reopenBlock_ = -1;
    int   hot_ = -1;
    bool  pressed_ = false;
    bool  done_ = false;
    UINT  result_ = 0;
    UINT  moreId_ = 0;
    std::wstring tooltipText_;
};
