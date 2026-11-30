#pragma once
// Ô nhập của ô tìm kiếm trên hàng điều hướng của panel (MainWindowSearch.cpp).
//
// Như InlineEdit: EDIT thật của Windows (IME, chọn chữ, Ctrl+Z, clipboard) đặt trong một popup top-level do
// cửa sổ chính sở hữu, vì swap chain flip model che mất cửa sổ con GDI. Khác InlineEdit: báo mỗi lần chữ đổi
// (tìm khi đang gõ), chuyển phím điều hướng (↑ ↓ Enter Esc...) cho cửa sổ chính, và chỉ hiện khi đang có
// focus — lúc khác cửa sổ chính tự vẽ chữ của ô bằng Direct2D.

#include <windows.h>

#include <functional>
#include <string>

class SearchEdit {
public:
    struct Callbacks {
        std::function<void(const std::wstring& text)> changed;   // mỗi lần chữ đổi (gõ, dán, xoá)
        // Phím trong ô (WM_KEYDOWN). true: cửa sổ chính đã xử lý, EDIT bỏ qua phím đó.
        std::function<bool(UINT vk, bool ctrl, bool shift)> key;
        std::function<void()> closed;   // ô vừa ẩn (mất focus, Hide)
    };

    ~SearchEdit();

    // rectPx: toạ độ client (pixel) của `parent`; chữ căn giữa theo chiều dọc trong khung này.
    void Show(HWND parent, const RECT& rectPx, const std::wstring& text, HFONT font, COLORREF textColor,
              COLORREF background, Callbacks callbacks);
    void Hide();
    void SetText(const std::wstring& text);   // không gọi `changed`
    bool Visible() const { return visible_; }
    HWND Window() const { return host_; }

private:
    static LRESULT CALLBACK EditProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK HostProc(HWND, UINT, WPARAM, LPARAM);

    HWND      host_ = nullptr;   // popup chứa EDIT
    HWND      edit_ = nullptr;
    HWND      parent_ = nullptr;
    HBRUSH    brush_ = nullptr;
    COLORREF  text_ = 0, back_ = 0;
    bool      visible_ = false;
    bool      settingText_ = false;
    Callbacks callbacks_;
};
