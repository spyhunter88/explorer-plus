#include "InlineEdit.h"

#include <commctrl.h>

namespace {
constexpr const wchar_t* kHostClass = L"DualNativeFileManager.InlineEditHost";
}

InlineEdit::~InlineEdit() {
    if (edit_) RemoveWindowSubclass(edit_, Proc, 1);
    if (host_) DestroyWindow(host_);   // huỷ luôn EDIT con
}

LRESULT CALLBACK InlineEdit::HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_ERASEBKGND:
        return 1;   // EDIT phủ kín popup
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void InlineEdit::Show(HWND parent, const RECT& r, const std::wstring& text, int selStart, int selEnd, HFONT font,
                      CommitFn onCommit, CancelFn onCancel) {
    if (visible_) Finish(false);
    HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE));
    if (!host_ || parent_ != parent) {
        if (host_) {
            RemoveWindowSubclass(edit_, Proc, 1);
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
        // Popup được `parent` sở hữu: luôn nằm trên cửa sổ chính, không có nút trên taskbar.
        host_ = CreateWindowExW(WS_EX_TOOLWINDOW, kHostClass, L"", WS_POPUP, 0, 0, 0, 0, parent, nullptr, instance,
                                nullptr);
        edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0,
                                host_, nullptr, instance, nullptr);
        SetWindowSubclass(edit_, Proc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    commit_ = std::move(onCommit);
    cancel_ = std::move(onCancel);
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    SetWindowTextW(edit_, text.c_str());

    POINT origin{r.left, r.top};
    ClientToScreen(parent, &origin);
    const int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowPos(edit_, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(host_, HWND_TOP, origin.x, origin.y, w, h, SWP_SHOWWINDOW);
    SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(selStart), static_cast<LPARAM>(selEnd));
    visible_ = true;
    SetFocus(edit_);   // kích hoạt popup; cửa sổ chính coi như vẫn đang active (MainWindow xử lý WM_NCACTIVATE)
}

void InlineEdit::Cancel() {
    if (visible_) Finish(false);
}

void InlineEdit::Finish(bool commit) {
    if (!visible_ || finishing_) return;
    finishing_ = true;
    std::wstring text;
    if (commit) {
        const int len = GetWindowTextLengthW(edit_);
        text.resize(static_cast<size_t>(len) + 1);
        GetWindowTextW(edit_, text.data(), len + 1);
        text.resize(static_cast<size_t>(len));
    }
    visible_ = false;
    const bool hadFocus = GetFocus() == edit_ || GetFocus() == nullptr;
    ShowWindow(host_, SW_HIDE);
    if (hadFocus) SetFocus(parent_);
    auto commitFn = std::move(commit_);
    auto cancelFn = std::move(cancel_);
    finishing_ = false;
    if (commit) {
        if (commitFn) commitFn(text);
    } else if (cancelFn) {
        cancelFn();
    }
}

LRESULT CALLBACK InlineEdit::Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto* self = reinterpret_cast<InlineEdit*>(data);
    switch (msg) {
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS;
    case WM_KEYDOWN:
        if (wp == VK_RETURN) {
            self->Finish(true);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            self->Finish(false);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == L'\r' || wp == 0x1B) return 0;   // tránh tiếng "bíp"
        break;
    case WM_KILLFOCUS:
        if (self->visible_) self->Finish(true);   // như Explorer: bấm ra ngoài là xác nhận
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}
