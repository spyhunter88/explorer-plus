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
    kIdReplaceDefault,
    kIdColType,
    kIdColSize,
    kIdColModified,
    kIdRecentPaths,
    kIdRecentTypes,
    kIdRecentFolders,
    kIdMenuCompact,
    kIdMenuClassic,
};

// Khoá chứa verb mặc định khi mở thư mục / ổ đĩa.
constexpr const wchar_t* kDefaultVerbKeys[] = {L"Software\\Classes\\Directory\\shell",
                                               L"Software\\Classes\\Drive\\shell"};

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
    CheckDlgButton(dlg, kIdReplaceDefault, IsDefaultFileManager() ? BST_CHECKED : BST_UNCHECKED);
}

std::wstring DlgText(HWND dlg, int id) {
    HWND h = GetDlgItem(dlg, id);
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(h)) + 1, L'\0');
    s.resize(static_cast<size_t>(GetWindowTextW(h, s.data(), static_cast<int>(s.size()))));
    return s;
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
        CheckDlgButton(dlg, kIdColType, ctx->values->showTypeColumn ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdColSize, ctx->values->showSizeColumn ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdColModified, ctx->values->showModifiedColumn ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(dlg, kIdRecentPaths, ctx->values->recentIgnorePaths.c_str());
        SetDlgItemTextW(dlg, kIdRecentTypes, ctx->values->recentIgnoreTypes.c_str());
        CheckDlgButton(dlg, kIdRecentFolders, ctx->values->recentHideFolders ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, kIdMenuCompact, kIdMenuClassic, ctx->values->compactMenu ? kIdMenuCompact : kIdMenuClassic);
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
        case kIdReplaceDefault:
            if (!SetDefaultFileManager(IsDlgButtonChecked(dlg, kIdReplaceDefault) == BST_CHECKED, error))
                ReportError(dlg, error);
            SyncIntegration(dlg);
            return TRUE;
        case IDOK:
        case IDCANCEL:
            ctx->values->confirmTrash = IsDlgButtonChecked(dlg, kIdConfirmTrash) == BST_CHECKED;
            ctx->values->windowsFileDialogs = IsDlgButtonChecked(dlg, kIdDialogsWindows) == BST_CHECKED;
            ctx->values->showTypeColumn = IsDlgButtonChecked(dlg, kIdColType) == BST_CHECKED;
            ctx->values->showSizeColumn = IsDlgButtonChecked(dlg, kIdColSize) == BST_CHECKED;
            ctx->values->showModifiedColumn = IsDlgButtonChecked(dlg, kIdColModified) == BST_CHECKED;
            ctx->values->recentIgnorePaths = DlgText(dlg, kIdRecentPaths);
            ctx->values->recentIgnoreTypes = DlgText(dlg, kIdRecentTypes);
            ctx->values->recentHideFolders = IsDlgButtonChecked(dlg, kIdRecentFolders) == BST_CHECKED;
            ctx->values->compactMenu = IsDlgButtonChecked(dlg, kIdMenuCompact) == BST_CHECKED;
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
    if (!install && !SetDefaultFileManager(false, error)) return false;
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
// Trình quản lý file mặc định
// ---------------------------------------------------------------------------

bool IsDefaultFileManager() {
    for (const wchar_t* key : kDefaultVerbKeys)
        if (ReadString(HKEY_CURRENT_USER, key, nullptr) != kMenuVerb) return false;
    return IsFolderMenuInstalled();
}

bool SetDefaultFileManager(bool on, std::wstring& error) {
    if (on) {
        // Verb "Open with Dual File Manager" phải có trước (cũng là mục menu chuột phải).
        if (!IsFolderMenuInstalled() && !SetFolderMenu(true, error)) return false;
        for (const wchar_t* key : kDefaultVerbKeys)
            if (!SetString(key, nullptr, kMenuVerb, error)) return false;
    } else {
        // Chỉ gỡ khi verb mặc định đang là của app (không đụng tới lựa chọn của ứng dụng khác).
        for (const wchar_t* key : kDefaultVerbKeys) {
            if (ReadString(HKEY_CURRENT_USER, key, nullptr) != kMenuVerb) continue;
            const LSTATUS r = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, nullptr);
            if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) {
                error = L"Couldn't reset HKCU\\" + std::wstring(key) + L", error " + std::to_wstring(r) + L".";
                return false;
            }
            DeleteIfEmpty(key);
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
    constexpr DWORD kNote = SS_LEFT | SS_NOPREFIX;
    DialogTemplate t(L"Settings", 600, 352);
    // --- Cột trái: tích hợp Windows, thao tác file ---
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 6, 286, 150, 0xFFFF, L"Windows integration");
    t.Add(DialogTemplate::kButton, kCheck, 16, 20, 270, 10, kIdWinE, L"Win+E opens Dual File Manager instead of Explorer");
    t.Add(DialogTemplate::kStatic, kNote, 28, 33, 258, 26, kIdWinEStatus, L"");
    t.Add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, 28, 61, 110, 14, kIdWinERestore,
          L"Restore Win+E to Explorer");
    t.Add(DialogTemplate::kButton, kCheck, 16, 84, 270, 10, kIdMenu,
          L"Add \"Open with Dual File Manager\" to the folder right-click menu");
    t.Add(DialogTemplate::kButton, kCheck, 16, 98, 270, 10, kIdReplaceDefault,
          L"Replace default: open folders and drives with Dual File Manager");
    t.Add(DialogTemplate::kStatic, kNote, 28, 110, 258, 18, 0xFFFF,
          L"Double-clicking a folder on the Desktop or in Explorer opens it here. Untick to give it back to Explorer.");
    t.Add(DialogTemplate::kStatic, kNote, 16, 130, 270, 24, 0xFFFF,
          L"Applied immediately, for the current Windows account only (no administrator rights needed). "
          L"If you move the app to another folder, turn these options on again.");
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 162, 286, 108, 0xFFFF, L"File operations");
    t.Add(DialogTemplate::kStatic, kNote, 16, 176, 270, 10, 0xFFFF, L"Copy, move and delete using:");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, 16, 188, 270, 10, kIdDialogsOwn,
          L"Dual File Manager dialogs (recommended)");
    t.Add(DialogTemplate::kStatic, kNote, 28, 199, 258, 18, 0xFFFF,
          L"Progress inside the window with pause and queue; name clashes compare both files side by side.");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, 16, 219, 270, 10, kIdDialogsWindows,
          L"Windows dialogs (the same as File Explorer)");
    t.Add(DialogTemplate::kStatic, kNote, 28, 230, 258, 18, 0xFFFF,
          L"Can be undone with Ctrl+Z in File Explorer; asks for administrator rights when needed.");
    t.Add(DialogTemplate::kButton, kCheck | WS_GROUP, 16, 254, 270, 10, kIdConfirmTrash,
          L"Ask before moving files to the Recycle Bin (Del)");
    // --- Cột phải: cột danh sách, "Gần đây" ---
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 300, 6, 293, 58, 0xFFFF, L"Columns (Details view)");
    t.Add(DialogTemplate::kButton, kCheck | WS_GROUP, 309, 20, 90, 10, kIdColType, L"Type");
    t.Add(DialogTemplate::kButton, kCheck, 400, 20, 90, 10, kIdColSize, L"Size");
    t.Add(DialogTemplate::kButton, kCheck, 491, 20, 98, 10, kIdColModified, L"Date modified");
    t.Add(DialogTemplate::kStatic, kNote, 309, 34, 278, 26, 0xFFFF,
          L"Name is always shown. Right-click a column header to show, hide or reorder columns; drag its edge to "
          L"resize.");
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 300, 70, 293, 200, 0xFFFF, L"Recent (sidebar)");
    t.Add(DialogTemplate::kStatic, kNote, 309, 84, 278, 10, 0xFFFF,
          L"Never show items inside these folders (one path per line):");
    t.Add(DialogTemplate::kEdit, ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_BORDER | WS_TABSTOP,
          309, 96, 278, 70, kIdRecentPaths, L"");
    t.Add(DialogTemplate::kStatic, kNote, 309, 172, 278, 10, 0xFFFF,
          L"Never show files of these types (for example: .tmp; .log; .ini):");
    t.Add(DialogTemplate::kEdit, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 309, 184, 278, 13, kIdRecentTypes, L"");
    t.Add(DialogTemplate::kButton, kCheck, 309, 204, 278, 10, kIdRecentFolders, L"Don't show folders in Recent");
    t.Add(DialogTemplate::kStatic, kNote, 309, 220, 278, 44, 0xFFFF,
          L"Hover a Recent item and click × to hide just that item. Recent comes from Windows' own list "
          L"(the same as File Explorer); hiding only affects this app.");
    // --- Hàng dưới: kiểu menu chuột phải ---
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 276, 586, 52, 0xFFFF, L"Right-click menu");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, 16, 290, 270, 10, kIdMenuCompact,
          L"Compact, like Windows 11 (recommended)");
    t.Add(DialogTemplate::kStatic, kNote, 28, 301, 258, 24, 0xFFFF,
          L"Common commands with an icon row for Cut, Copy, Rename, Share, Delete. "
          L"\"Show more options\" or Shift+right-click opens the full menu.");
    t.Add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, 309, 290, 278, 10, kIdMenuClassic,
          L"Classic: every File Explorer command");
    t.Add(DialogTemplate::kStatic, kNote, 321, 301, 266, 24, 0xFFFF,
          L"The full menu of File Explorer, including commands added by other apps (7-Zip, Git...).");
    t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, 533, 333, 60, 14, IDOK, L"Close");

    DialogContext ctx{&values};
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, DialogProc, reinterpret_cast<LPARAM>(&ctx));
}
