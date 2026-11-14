#include "SettingsDialog.h"

#include <shlobj.h>

#include <vector>

#include "DialogTemplate.h"
#include "WinEAgent.h"

namespace {

constexpr const wchar_t* kWinEClsid = L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}";
constexpr const wchar_t* kWinEVerb =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow";
constexpr const wchar_t* kWinECommand =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command";

constexpr const wchar_t* kMenuVerb = L"DualFileManager";
constexpr const wchar_t* kMenuText = L"Open with Dual File Manager";
// Lớp Shell nhận mục menu và tham số đường dẫn tương ứng (%V: thư mục đang mở khi bấm vào nền).
struct MenuTarget {
    const wchar_t* cls;
    const wchar_t* arg;
};
constexpr MenuTarget kMenuTargets[] = {
    {L"Software\\Classes\\Directory\\shell\\", L"%1"},
    {L"Software\\Classes\\Drive\\shell\\", L"%1"},
    {L"Software\\Classes\\Directory\\Background\\shell\\", L"%V"},
};

enum : WORD {
    kIdWinE = 101,
    kIdWinEStatus,
    kIdWinERestore,
    kIdMenu,
    kIdConfirmTrash,
    kIdDialogsOwn,
    kIdDialogsWindows,
};

std::wstring ThisExe() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

bool SameFile(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

std::wstring ReadString(HKEY root, const wchar_t* key, const wchar_t* value) {
    DWORD bytes = 0;
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, nullptr,
                     &bytes) != ERROR_SUCCESS)
        return {};
    std::wstring s(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, s.data(),
                     &bytes) != ERROR_SUCCESS)
        return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

bool KeyExists(const wchar_t* key) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

// File thực thi trong một dòng lệnh: phần trong ngoặc kép, hoặc tới khoảng trắng đầu tiên.
std::wstring ExeOfCommand(const std::wstring& command) {
    std::wstring exe;
    if (!command.empty() && command[0] == L'"') {
        const size_t end = command.find(L'"', 1);
        exe = command.substr(1, end == std::wstring::npos ? std::wstring::npos : end - 1);
    } else {
        exe = command.substr(0, command.find(L' '));
    }
    wchar_t expanded[MAX_PATH * 4];
    if (ExpandEnvironmentStringsW(exe.c_str(), expanded, ARRAYSIZE(expanded)) > 0) exe = expanded;
    return exe;
}

bool SetString(const wchar_t* key, const wchar_t* value, const std::wstring& data, std::wstring& error) {
    const LSTATUS r = RegSetKeyValueW(HKEY_CURRENT_USER, key, value, REG_SZ, data.c_str(),
                                      static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
    if (r != ERROR_SUCCESS) {
        error = L"Couldn't write to the registry (HKCU\\" + std::wstring(key) + L"), error " + std::to_wstring(r) + L".";
        return false;
    }
    return true;
}

// Xoá khoá cha nếu đã rỗng (không còn khoá con, không còn giá trị).
void DeleteIfEmpty(const wchar_t* key) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    DWORD subkeys = 0, values = 0;
    const bool empty = RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr,
                                        nullptr, nullptr, nullptr) == ERROR_SUCCESS &&
                       subkeys == 0 && values == 0;
    RegCloseKey(h);
    if (empty) RegDeleteKeyW(HKEY_CURRENT_USER, key);
}

void NotifyShell() {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

struct DialogContext {
    SettingsValues* values;
};

void SyncIntegration(HWND dlg) {
    const WinEStatus s = QueryWinE();
    CheckDlgButton(dlg, kIdWinE, s.kind == WinEStatus::Kind::ThisApp && !s.helperMissing ? BST_CHECKED : BST_UNCHECKED);
    std::wstring status;
    switch (s.kind) {
    case WinEStatus::Kind::Explorer: status = L"Currently: Win+E opens Explorer."; break;
    case WinEStatus::Kind::ThisApp:
        status = s.helperMissing ? L"⚠ Win+E is only half set up (newer Windows 11 builds ignore the registry key). "
                                   L"Tick the box again to finish."
                                 : L"Currently: Win+E opens Dual File Manager.";
        break;
    case WinEStatus::Kind::OtherApp:
        status = s.exeExists ? L"Currently: Win+E opens another app:\n" + s.exe
                             : L"⚠ Win+E points to an app that no longer exists, so pressing Win+E opens nothing:\n" +
                                   s.exe;
        break;
    }
    SetDlgItemTextW(dlg, kIdWinEStatus, status.c_str());
    EnableWindow(GetDlgItem(dlg, kIdWinERestore), s.kind != WinEStatus::Kind::Explorer);
    CheckDlgButton(dlg, kIdMenu, IsFolderMenuInstalled() ? BST_CHECKED : BST_UNCHECKED);
}

void ReportError(HWND dlg, const std::wstring& error) {
    MessageBoxW(dlg, error.c_str(), L"Settings", MB_OK | MB_ICONERROR);
}

INT_PTR CALLBACK DialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<DialogContext*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        ctx = reinterpret_cast<DialogContext*>(lp);
        if (HWND owner = GetWindow(dlg, GW_OWNER)) {   // căn giữa cửa sổ chính (DS_CENTER căn theo màn hình)
            RECT o, d;
            GetWindowRect(owner, &o);
            GetWindowRect(dlg, &d);
            const int w = d.right - d.left, h = d.bottom - d.top;
            SetWindowPos(dlg, nullptr, o.left + ((o.right - o.left) - w) / 2, o.top + ((o.bottom - o.top) - h) / 2, 0,
                         0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        CheckDlgButton(dlg, kIdConfirmTrash, ctx->values->confirmTrash ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, kIdDialogsOwn, kIdDialogsWindows,
                         ctx->values->windowsFileDialogs ? kIdDialogsWindows : kIdDialogsOwn);
        SyncIntegration(dlg);
        return TRUE;
    case WM_COMMAND: {
        const WORD id = LOWORD(wp);
        std::wstring error;
        switch (id) {
        case kIdWinE:
            if (!SetWinE(IsDlgButtonChecked(dlg, kIdWinE) == BST_CHECKED, error)) ReportError(dlg, error);
            SyncIntegration(dlg);
            return TRUE;
        case kIdWinERestore:
            if (!SetWinE(false, error)) ReportError(dlg, error);
            SyncIntegration(dlg);
            return TRUE;
        case kIdMenu:
            if (!SetFolderMenu(IsDlgButtonChecked(dlg, kIdMenu) == BST_CHECKED, error)) ReportError(dlg, error);
            SyncIntegration(dlg);
            return TRUE;
        case IDOK:
        case IDCANCEL:
            ctx->values->confirmTrash = IsDlgButtonChecked(dlg, kIdConfirmTrash) == BST_CHECKED;
            ctx->values->windowsFileDialogs = IsDlgButtonChecked(dlg, kIdDialogsWindows) == BST_CHECKED;
            EndDialog(dlg, IDOK);
            return TRUE;
        default:
            return FALSE;
        }
    }
    default:
        return FALSE;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Win+E
// ---------------------------------------------------------------------------

WinEStatus QueryWinE() {
    WinEStatus s;
    if (!KeyExists(kWinECommand)) return s;
    s.command = ReadString(HKEY_CURRENT_USER, kWinECommand, nullptr);
    if (s.command.empty()) return s;   // khoá rỗng: Explorer vẫn xử lý (DelegateExecute của HKLM)
    s.exe = ExeOfCommand(s.command);
    s.exeExists = !s.exe.empty() && GetFileAttributesW(s.exe.c_str()) != INVALID_FILE_ATTRIBUTES;
    s.kind = SameFile(s.exe, ThisExe()) ? WinEStatus::Kind::ThisApp : WinEStatus::Kind::OtherApp;
    // Có khoá registry nhưng thiếu tiến trình nền: trên Windows 11 mới, Win+E vẫn mở Explorer.
    if (s.kind == WinEStatus::Kind::ThisApp && !wine_agent::IsRegistered()) s.helperMissing = true;
    return s;
}

bool SetWinE(bool useThisApp, std::wstring& error) {
    if (useThisApp) {
        const std::wstring exe = ThisExe();
        if (exe.empty()) {
            error = L"Couldn't get the application's path.";
            return false;
        }
        // DelegateExecute rỗng: bắt Shell chạy lệnh (default) thay vì handler COM của Explorer.
        if (!SetString(kWinECommand, nullptr, L"\"" + exe + L"\"", error) ||
            !SetString(kWinECommand, L"DelegateExecute", L"", error))
            return false;
        // Windows 11 mới bỏ qua khoá trên → cần thêm tiến trình nền bắt phím (WinEAgent.h).
        if (!wine_agent::SetRegistered(true, error)) return false;
    } else {
        if (!wine_agent::SetRegistered(false, error)) return false;
        const LSTATUS r = RegDeleteTreeW(HKEY_CURRENT_USER, kWinEVerb);
        if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) {
            error = L"Couldn't delete the Win+E registry key, error " + std::to_wstring(r) + L".";
            return false;
        }
        DeleteIfEmpty(kWinEVerb);   // RegDeleteTree chỉ xoá nội dung, chừa lại chính khoá
        DeleteIfEmpty((std::wstring(kWinEClsid) + L"\\shell").c_str());
        DeleteIfEmpty(kWinEClsid);
    }
    NotifyShell();
    return true;
}

// ---------------------------------------------------------------------------
// Menu chuột phải
// ---------------------------------------------------------------------------

bool IsFolderMenuInstalled() {
    return KeyExists((std::wstring(kMenuTargets[0].cls) + kMenuVerb + L"\\command").c_str());
}

bool SetFolderMenu(bool install, std::wstring& error) {
    const std::wstring exe = ThisExe();
    for (const MenuTarget& t : kMenuTargets) {
        const std::wstring verb = std::wstring(t.cls) + kMenuVerb;
        if (install) {
            if (!SetString(verb.c_str(), nullptr, kMenuText, error) ||
                !SetString(verb.c_str(), L"Icon", L"\"" + exe + L"\",0", error) ||
                !SetString((verb + L"\\command").c_str(), nullptr, L"\"" + exe + L"\" \"" + t.arg + L"\"", error))
                return false;
        } else {
            const LSTATUS r = RegDeleteTreeW(HKEY_CURRENT_USER, verb.c_str());
            if (r == ERROR_SUCCESS) RegDeleteKeyW(HKEY_CURRENT_USER, verb.c_str());
            else if (r != ERROR_FILE_NOT_FOUND) {
                error = L"Couldn't delete the registry key HKCU\\" + verb + L", error " + std::to_wstring(r) + L".";
                return false;
            }
        }
    }
    NotifyShell();
    return true;
}

// ---------------------------------------------------------------------------
// Hộp thoại
// ---------------------------------------------------------------------------

void ShowSettingsDialog(HWND owner, SettingsValues& values) {
    constexpr DWORD kCheck = BS_AUTOCHECKBOX | WS_TABSTOP;
    DialogTemplate t(L"Settings", 300, 272);
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 6, 286, 122, 0xFFFF, L"Windows integration");
    t.Add(DialogTemplate::kButton, kCheck, 16, 20, 270, 10, kIdWinE, L"Win+E opens Dual File Manager instead of Explorer");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 28, 33, 258, 26, kIdWinEStatus, L"");
    t.Add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, 28, 61, 110, 14, kIdWinERestore,
          L"Restore Win+E to Explorer");
    t.Add(DialogTemplate::kButton, kCheck, 16, 84, 270, 10, kIdMenu,
          L"Add \"Open with Dual File Manager\" to the folder right-click menu");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 28, 98, 258, 26, 0xFFFF,
          L"Applied immediately, for the current Windows account only (no administrator rights needed). "
          L"If you move the app to another folder, turn these options on again.");
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 136, 286, 108, 0xFFFF, L"File operations");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 16, 150, 270, 10, 0xFFFF,
          L"Copy, move and delete using:");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, 16, 162, 270, 10, kIdDialogsOwn,
          L"Dual File Manager dialogs (recommended)");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 28, 173, 258, 18, 0xFFFF,
          L"Progress inside the window with pause and queue; name clashes compare both files side by side.");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, 16, 193, 270, 10, kIdDialogsWindows,
          L"Windows dialogs (the same as File Explorer)");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 28, 204, 258, 18, 0xFFFF,
          L"Can be undone with Ctrl+Z in File Explorer; asks for administrator rights when needed.");
    t.Add(DialogTemplate::kButton, kCheck | WS_GROUP, 16, 228, 270, 10, kIdConfirmTrash,
          L"Ask before moving files to the Recycle Bin (Del)");
    t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, 233, 251, 60, 14, IDOK, L"Close");

    DialogContext ctx{&values};
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, DialogProc, reinterpret_cast<LPARAM>(&ctx));
}
