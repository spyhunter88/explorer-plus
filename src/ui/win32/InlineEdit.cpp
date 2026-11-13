#include "InlineEdit.h"

#include <commctrl.h>

InlineEdit::~InlineEdit() {
    if (edit_) {
        RemoveWindowSubclass(edit_, Proc, 1);
        DestroyWindow(edit_);
    }
}

void InlineEdit::Show(HWND parent, const RECT& r, const std::wstring& text, int selStart, int selEnd, HFONT font,
                      CommitFn onCommit, CancelFn onCancel) {
    if (visible_) Finish(false);
    if (!edit_ || parent_ != parent) {
        if (edit_) DestroyWindow(edit_);
        parent_ = parent;
        edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_BORDER | ES_AUTOHSCROLL, 0, 0, 0, 0, parent, nullptr,
                                reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(parent, GWLP_HINSTANCE)), nullptr);
        SetWindowSubclass(edit_, Proc, 1, reinterpret_cast<DWORD_PTR>(this));
    }
    commit_ = std::move(onCommit);
    cancel_ = std::move(onCancel);
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    SetWindowTextW(edit_, text.c_str());
    SetWindowPos(edit_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_SHOWWINDOW);
    SendMessageW(edit_, EM_SETSEL, static_cast<WPARAM>(selStart), static_cast<LPARAM>(selEnd));
    visible_ = true;
    SetFocus(edit_);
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
    ShowWindow(edit_, SW_HIDE);
    if (GetFocus() == edit_ || GetFocus() == nullptr) SetFocus(parent_);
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
