#include "SearchEdit.h"

#include <commctrl.h>

#include <algorithm>

namespace {
constexpr const wchar_t* kHostClass = L"ExplorerPlus.SearchEditHost";

std::wstring EditText(HWND edit) {
    const int n = GetWindowTextLengthW(edit);
    std::wstring s(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(edit, s.data(), n + 1);
    s.resize(static_cast<size_t>(n));
    return s;
}
} // namespace

SearchEdit::~SearchEdit() {
    if (edit_) RemoveWindowSubclass(edit_, EditProc, 1);
    if (host_) DestroyWindow(host_);   // huỷ luôn EDIT con
    if (brush_) DeleteObject(brush_);
}

LRESULT CALLBACK SearchEdit::HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<SearchEdit*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_ERASEBKGND:
        if (self && self->brush_) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, self->brush_);
        }
        return 1;
    case WM_LBUTTONDOWN:   // lề trên / dưới EDIT: vẫn đặt con trỏ vào ô
        if (self && self->edit_) SetFocus(self->edit_);
        return 0;
    case WM_CTLCOLOREDIT:
        if (self) {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, self->text_);
            SetBkColor(dc, self->back_);
            return reinterpret_cast<LRESULT>(self->brush_);
        }
        break;
    case WM_COMMAND:
        if (self && reinterpret_cast<HWND>(lp) == self->edit_ && HIWORD(wp) == EN_CHANGE && !self->settingText_ &&
            self->callbacks_.changed)
            self->callbacks_.changed(EditText(self->edit_));
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void SearchEdit::Show(HWND parent, const RECT& r, const std::wstring& text, HFONT font, COLORREF textColor,
                      COLORREF background, Callbacks callbacks) {
    HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
    if (!host_ || parent_ != parent) {
        if (host_) {
            RemoveWindowSubclass(edit_, EditProc, 1);
            DestroyWindow(host_);
        }
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = HostProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
        wc.lpszClassName = kHostClass;
        RegisterClassExW(&wc);   // lần sau trả về lỗi "đã tồn tại": bỏ qua

        parent_ = parent;
        host_ = CreateWindowExW(WS_EX_TOOLWINDOW, kHostClass, L"", WS_POPUP, 0, 0, 0, 0, parent, nullptr, instance,
                                nullptr);
        SetWindowLongPtrW(host_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, host_, nullptr,
                                instance, nullptr);
        SetWindowSubclass(edit_, EditProc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    callbacks_ = std::move(callbacks);
    text_ = textColor;
    if (!brush_ || back_ != background) {
        if (brush_) DeleteObject(brush_);
        brush_ = CreateSolidBrush(background);
        back_ = background;
    }
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    SendMessageW(edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search"));
    SetText(text);

    HDC dc = GetDC(edit_);
    HGDIOBJ old = SelectObject(dc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(edit_, dc);
    const int w = r.right - r.left, h = r.bottom - r.top;
    const int editH = std::min<int>(h, tm.tmHeight + 2);
    POINT origin{r.left, r.top};
    ClientToScreen(parent, &origin);
    SetWindowPos(edit_, nullptr, 0, (h - editH) / 2, w, editH, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(host_, HWND_TOP, origin.x, origin.y, w, h, SWP_SHOWWINDOW);
    InvalidateRect(host_, nullptr, TRUE);
    visible_ = true;
    SetFocus(edit_);   // kích hoạt popup; cửa sổ chính coi như vẫn active (MainWindow xử lý WM_NCACTIVATE)
    SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(text.size()), static_cast<LPARAM>(text.size()));
}

void SearchEdit::SetText(const std::wstring& text) {
    if (!edit_) return;
    settingText_ = true;
    SetWindowTextW(edit_, text.c_str());
    settingText_ = false;
}

void SearchEdit::Hide() {
    if (!visible_) return;
    visible_ = false;
    if (GetFocus() == edit_) SetFocus(parent_);
    ShowWindow(host_, SW_HIDE);
    if (callbacks_.closed) callbacks_.closed();
}

LRESULT CALLBACK SearchEdit::EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto* self = reinterpret_cast<SearchEdit*>(data);
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS;
    case WM_KEYDOWN:
        if (self->callbacks_.key &&
            self->callbacks_.key(static_cast<UINT>(wp), GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0))
            return 0;
        break;
    case WM_CHAR:
        if (wp == L'\r' || wp == 0x1B || wp == L'\t' || wp == L'\n') return 0;   // tránh tiếng "bíp"
        if (wp == 0x7F) {   // Ctrl+Backspace: xoá từ đứng trước con trỏ
            DWORD start = 0, end = 0;
            SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            const std::wstring s = EditText(hwnd);
            size_t i = std::min<size_t>(start, s.size());
            while (i > 0 && s[i - 1] == L' ') --i;
            while (i > 0 && s[i - 1] != L' ') --i;
            SendMessageW(hwnd, EM_SETSEL, i, end);
            SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
            return 0;
        }
        break;
    case WM_KILLFOCUS:
        self->Hide();
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}
