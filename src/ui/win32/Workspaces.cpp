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

const UINT kWorkspacesChangedMessage = RegisterWindowMessageW(L"DualNativeFileManager.WorkspacesChanged");

Workspace* WorkspaceStore::Find(uint64_t id) {
    for (Workspace& w : items)
        if (w.id == id) return &w;
    return nullptr;
}

const Workspace* WorkspaceStore::Find(uint64_t id) const {
    for (const Workspace& w : items)
        if (w.id == id) return &w;
    return nullptr;
}

uint64_t WorkspaceStore::Add(Utf8 name, std::vector<SessionTab> tabs) {
    Workspace w;
    w.id = nextId++;
    w.name = std::move(name);
    w.tabs = std::move(tabs);
    items.push_back(std::move(w));
    return items.back().id;
}

// Định dạng (mỗi dòng một khoá):
//   nextId=4
//   workspace=<id>,<bật 0/1>,<tên>     (bắt đầu một workspace; tên có thể chứa dấu phẩy)
//   tab=L,1,C:/Users/me               (tab của workspace ngay trên, giống session.txt)
WorkspaceStore LoadWorkspaces(const Path& file) {
    WorkspaceStore s;
    std::ifstream in(win32::ToNativePath(file));
    if (!in) return s;
    std::string line;
    Workspace* current = nullptr;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "nextId") {
            s.nextId = std::max<uint64_t>(s.nextId, std::strtoull(value.c_str(), nullptr, 10));
        } else if (key == "workspace") {
            const size_t c1 = value.find(',');
            const size_t c2 = c1 == std::string::npos ? std::string::npos : value.find(',', c1 + 1);
            if (c2 == std::string::npos) {
                current = nullptr;
                continue;
            }
            Workspace w;
            w.id = std::strtoull(value.substr(0, c1).c_str(), nullptr, 10);
            w.enabled = value.substr(c1 + 1, c2 - c1 - 1) != "0";
            w.name = value.substr(c2 + 1);
            if (w.id == 0 || s.Find(w.id)) {
                current = nullptr;
                continue;
            }
            s.nextId = std::max(s.nextId, w.id + 1);
            s.items.push_back(std::move(w));
            current = &s.items.back();
        } else if (key == "tab" && current && value.size() > 4 && value[1] == ',' && value[3] == ',') {
            SessionTab tab;
            tab.side = value[0] == 'R' ? PaneSide::Right : PaneSide::Left;
            tab.active = value[2] == '1';
            tab.path = Path(value.substr(4));
            if (!tab.path.Empty()) current->tabs.push_back(std::move(tab));
        }
    }
    return s;
}

void SaveWorkspaces(const Path& file, const WorkspaceStore& s) {
    std::ostringstream out;
    out << "nextId=" << s.nextId << "\n";
    for (const Workspace& w : s.items) {
        Utf8 name = w.name;
        for (char& c : name)
            if (c == '\r' || c == '\n') c = ' ';
        out << "workspace=" << w.id << "," << (w.enabled ? "1" : "0") << "," << name << "\n";
        for (const SessionTab& t : w.tabs)
            out << "tab=" << (t.side == PaneSide::Right ? "R" : "L") << "," << (t.active ? "1" : "0") << ","
                << t.path.Str() << "\n";
    }
    const std::wstring target = win32::ToNativePath(file);
    const std::wstring temp = target + L".tmp";
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        if (!f) return;
        f << out.str();
    }
    MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
}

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
