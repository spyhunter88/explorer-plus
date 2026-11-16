#include "Workspaces.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include <cwctype>

#include "DialogTemplate.h"
#include "MainWindow.h"
#include "win32/Win32Util.h"

const UINT kWorkspacesChangedMessage = RegisterWindowMessageW(L"ExplorerPlus.WorkspacesChanged");

WorkspaceStore LoadWorkspaces(const Path& file) {
    std::string text;
    if (!win32::ReadWholeFile(file, text)) return {};
    return ParseWorkspaces(text);
}

void SaveWorkspaces(const Path& file, const WorkspaceStore& s) { (void)win32::WriteFileAtomic(file, SerializeWorkspaces(s)); }

namespace {

struct PromptContext {
    const wchar_t* label;
    std::wstring   text;
};

constexpr WORD kIdPromptEdit = 100, kIdPromptLabel = 101;

INT_PTR CALLBACK PromptProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<PromptContext*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        ctx = reinterpret_cast<PromptContext*>(lp);
        if (HWND owner = GetWindow(dlg, GW_OWNER)) {   // căn giữa cửa sổ chính
            RECT o, d;
            GetWindowRect(owner, &o);
            GetWindowRect(dlg, &d);
            const int w = d.right - d.left, h = d.bottom - d.top;
            SetWindowPos(dlg, nullptr, o.left + ((o.right - o.left) - w) / 2, o.top + ((o.bottom - o.top) - h) / 3, 0,
                         0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        SetDlgItemTextW(dlg, kIdPromptLabel, ctx->label);
        HWND edit = GetDlgItem(dlg, kIdPromptEdit);
        SetWindowTextW(edit, ctx->text.c_str());
        SendMessageW(edit, EM_LIMITTEXT, 120, 0);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        SetFocus(edit);
        return FALSE;   // đã tự đặt focus
    }
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            HWND edit = GetDlgItem(dlg, kIdPromptEdit);
            std::wstring s(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
            s.resize(static_cast<size_t>(GetWindowTextW(edit, s.data(), static_cast<int>(s.size()))));
            while (!s.empty() && iswspace(s.back())) s.pop_back();
            while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
            if (s.empty()) {
                MessageBeep(MB_ICONWARNING);
                SetFocus(edit);
                return TRUE;
            }
            ctx->text = std::move(s);
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    default:
        return FALSE;
    }
}

} // namespace

std::optional<std::wstring> PromptText(HWND owner, const wchar_t* title, const wchar_t* label,
                                       const std::wstring& initial, const wchar_t* okText) {
    constexpr short kW = 230, kH = 70;
    DialogTemplate t(title, kW, kH);
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 7, 7, kW - 14, 10, kIdPromptLabel, L"");
    t.Add(DialogTemplate::kEdit, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 7, 20, kW - 14, 13, kIdPromptEdit, L"");
    t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, kW - 128, kH - 21, 58, 14, IDOK, okText);
    t.Add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, kW - 65, kH - 21, 58, 14, IDCANCEL, L"Cancel");
    PromptContext ctx{label, initial};
    if (DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, PromptProc, reinterpret_cast<LPARAM>(&ctx)) !=
        IDOK)
        return std::nullopt;
    return ctx.text;
}

void BroadcastWorkspacesChanged(HWND self) {
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            wchar_t cls[64];
            if (w != reinterpret_cast<HWND>(lp) && GetClassNameW(w, cls, 64) &&
                wcscmp(cls, MainWindow::kClassName) == 0)
                PostMessageW(w, kWorkspacesChangedMessage, 0, 0);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(self));
}
