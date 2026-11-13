#pragma once
// Ô nhập một dòng đặt đè lên cửa sổ chính (đổi tên, tạo thư mục, sửa đường dẫn).
// Enter hoặc mất focus → xác nhận; Esc → huỷ. Dùng EDIT control thật của Windows để có
// đầy đủ IME, chọn chữ, Ctrl+Z, clipboard.

#include <windows.h>

#include <functional>
#include <string>

class InlineEdit {
public:
    using CommitFn = std::function<void(const std::wstring& text)>;
    using CancelFn = std::function<void()>;

    ~InlineEdit();

    void Show(HWND parent, const RECT& rectPx, const std::wstring& text, int selStart, int selEnd, HFONT font,
              CommitFn onCommit, CancelFn onCancel = {});
    void Cancel();
    bool Visible() const { return visible_; }

private:
    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void Finish(bool commit);

    HWND     edit_ = nullptr;
    HWND     parent_ = nullptr;
    bool     visible_ = false;
    bool     finishing_ = false;
    CommitFn commit_;
    CancelFn cancel_;
};
