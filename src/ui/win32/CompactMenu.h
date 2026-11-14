#pragma once
// Menu chuột phải kiểu Windows 11 (gọn): hàng icon ở trên (Cut, Copy, Rename, Share, Delete), rồi các lệnh hay
// dùng, cuối cùng là "Show more options" mở menu đầy đủ của Explorer.
// Windows không cho ứng dụng khác dùng menu XAML của Explorer, nên đây là bản tự vẽ (Direct2D) theo cùng bố cục.
//
// Popup không nhận focus (giống menu Win32): bắt chuột bằng SetCapture, đọc phím trong vòng lặp modal riêng.
// Cửa sổ và renderer được giữ lại giữa các lần mở để menu hiện tức thì.

#include <windows.h>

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
};

class CompactMenu {
public:
    CompactMenu() = default;
    ~CompactMenu();
    CompactMenu(const CompactMenu&) = delete;
    CompactMenu& operator=(const CompactMenu&) = delete;

    // Modal. Trả id lệnh được chọn, hoặc 0 nếu huỷ. Shift+F10 / phím Menu trả `moreId` (nếu khác 0).
    UINT Show(HWND owner, POINT screen, const std::vector<CompactMenuItem>& iconRow,
              const std::vector<CompactMenuItem>& items, const Theme& theme, UINT dpi, UINT moreId);

private:
    struct Slot {
        bool        icon;     // thuộc hàng icon
        size_t      index;    // vào iconRow_ / items_
        D2D1_RECT_F rect;
    };

    static LRESULT CALLBACK StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Proc(UINT msg, WPARAM wp, LPARAM lp);
    bool EnsureWindow();
    void Layout();
    void Paint();
    int  SlotAt(float x, float y) const;
    void SetHot(int slot, bool fromKeyboard);
    void MoveHot(int delta, bool horizontal);
    void Activate(int slot);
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
    int   hot_ = -1;
    bool  pressed_ = false;
    bool  done_ = false;
    UINT  result_ = 0;
    UINT  moreId_ = 0;
    std::wstring tooltipText_;
};
