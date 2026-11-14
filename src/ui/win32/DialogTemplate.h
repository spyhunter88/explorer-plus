#pragma once
// Template hộp thoại dựng trong bộ nhớ (DLGTEMPLATE + DLGITEMTEMPLATE), font Segoe UI 9pt.
// Dùng cho các hộp thoại Win32 của app (Cài đặt, xung đột tên, tiến độ...) mà không cần file .rc.
// Toạ độ tính bằng đơn vị hộp thoại (DLU), nên tự co giãn theo font và DPI.

#include <windows.h>

#include <initializer_list>
#include <vector>

class DialogTemplate {
public:
    enum : WORD { kButton = 0x0080, kEdit = 0x0081, kStatic = 0x0082 };

    DialogTemplate(const wchar_t* title, short cx, short cy, DWORD extraStyle = 0, DWORD exStyle = 0) {
        Dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | DS_CENTER | extraStyle);
        Dword(exStyle);
        count_ = data_.size();
        data_.push_back(0);
        Words({0, 0, static_cast<WORD>(cx), static_cast<WORD>(cy), 0, 0});   // x, y, cx, cy, menu, class
        Str(title);
        data_.push_back(9);
        Str(L"Segoe UI");
    }

    // Điều khiển dựng sẵn (nút, nhãn, ô nhập) theo atom lớp.
    void Add(WORD cls, DWORD style, short x, short y, short cx, short cy, WORD id, const wchar_t* text) {
        Begin(style, x, y, cx, cy, id);
        Words({0xFFFF, cls});
        Str(text);
        End();
    }

    // Điều khiển theo tên lớp (ví dụ PROGRESS_CLASSW).
    void Add(const wchar_t* className, DWORD style, short x, short y, short cx, short cy, WORD id,
             const wchar_t* text) {
        Begin(style, x, y, cx, cy, id);
        Str(className);
        Str(text);
        End();
    }

    const DLGTEMPLATE* Get() const { return reinterpret_cast<const DLGTEMPLATE*>(data_.data()); }

private:
    void Begin(DWORD style, short x, short y, short cx, short cy, WORD id) {
        if (data_.size() % 2) data_.push_back(0);   // mỗi mục bắt đầu ở biên DWORD
        Dword(style | WS_CHILD | WS_VISIBLE);
        Dword(0);
        Words({static_cast<WORD>(x), static_cast<WORD>(y), static_cast<WORD>(cx), static_cast<WORD>(cy), id});
    }
    void End() {
        data_.push_back(0);   // không có creation data
        ++data_[count_];
    }
    void Dword(DWORD v) { Words({LOWORD(v), HIWORD(v)}); }
    void Words(std::initializer_list<WORD> w) { data_.insert(data_.end(), w); }
    void Str(const wchar_t* s) {
        while (*s) data_.push_back(static_cast<WORD>(*s++));
        data_.push_back(0);
    }

    std::vector<WORD> data_;
    size_t            count_ = 0;
};
