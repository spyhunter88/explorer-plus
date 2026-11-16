#include "SettingsDialog.h"

#include <commctrl.h>
#include <shlobj.h>
#include <uxtheme.h>

#include <algorithm>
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
    kIdRecentAll,           // ba nút radio liền nhau (CheckRadioButton)
    kIdRecentFilesOnly,
    kIdRecentFoldersOnly,
    kIdRecentCount,
    kIdRecentCountSpin,
    kIdMenuCompact,
    kIdMenuClassic,
    kIdTabs,
    kIdFirstLabel = 1000,   // nhãn / ghi chú: mỗi cái một id để ẩn / hiện theo trang
};

// Các trang (tab) của hộp thoại.
constexpr const wchar_t* kPageNames[] = {L"General", L"Windows integration", L"View", L"Recent"};
constexpr int kPageCount = 4;
int g_lastPage = 0;   // mở lại đúng trang lần trước (trong phiên)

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
    SettingsValues*                    values;
    std::vector<std::pair<WORD, int>>  pages;   // id điều khiển → trang
};

void ShowPage(HWND dlg, const DialogContext& ctx, int page) {
    for (const auto& [id, p] : ctx.pages)
        if (HWND h = GetDlgItem(dlg, id)) ShowWindow(h, p == page ? SW_SHOW : SW_HIDE);
    g_lastPage = page;
}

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
        // Nền hộp thoại theo màu trang của thẻ tab (theme), để nhãn / ô chọn không thành dải màu khác.
        EnableThemeDialogTexture(dlg, ETDT_ENABLETAB);
        if (HWND tabs = GetDlgItem(dlg, kIdTabs)) {
            for (int i = 0; i < kPageCount; ++i) {
                TCITEMW item{};
                item.mask = TCIF_TEXT;
                item.pszText = const_cast<wchar_t*>(kPageNames[i]);
                SendMessageW(tabs, TCM_INSERTITEMW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&item));
            }
            SendMessageW(tabs, TCM_SETCURSEL, static_cast<WPARAM>(g_lastPage), 0);
        }
        ShowPage(dlg, *ctx, g_lastPage);
        CheckDlgButton(dlg, kIdConfirmTrash, ctx->values->confirmTrash ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, kIdDialogsOwn, kIdDialogsWindows,
                         ctx->values->windowsFileDialogs ? kIdDialogsWindows : kIdDialogsOwn);
        CheckDlgButton(dlg, kIdColType, ctx->values->showTypeColumn ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdColSize, ctx->values->showSizeColumn ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdColModified, ctx->values->showModifiedColumn ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(dlg, kIdRecentPaths, ctx->values->recentIgnorePaths.c_str());
        SetDlgItemTextW(dlg, kIdRecentTypes, ctx->values->recentIgnoreTypes.c_str());
        CheckRadioButton(dlg, kIdRecentAll, kIdRecentFoldersOnly,
                         ctx->values->recentShow == kRecentShowFiles     ? kIdRecentFilesOnly
                         : ctx->values->recentShow == kRecentShowFolders ? kIdRecentFoldersOnly
                                                                         : kIdRecentAll);
        SendDlgItemMessageW(dlg, kIdRecentCountSpin, UDM_SETRANGE32, 1, kRecentCountMax);
        SendDlgItemMessageW(dlg, kIdRecentCountSpin, UDM_SETPOS32, 0,
                            std::clamp(ctx->values->recentCount, 1, kRecentCountMax));
        CheckRadioButton(dlg, kIdMenuCompact, kIdMenuClassic, ctx->values->compactMenu ? kIdMenuCompact : kIdMenuClassic);
        SyncIntegration(dlg);
        return TRUE;
    case WM_NOTIFY: {
        const auto* nm = reinterpret_cast<const NMHDR*>(lp);
        if (ctx && nm->idFrom == kIdTabs && nm->code == TCN_SELCHANGE) {
            ShowPage(dlg, *ctx, static_cast<int>(SendMessageW(nm->hwndFrom, TCM_GETCURSEL, 0, 0)));
            return TRUE;
        }
        return FALSE;
    }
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
            ctx->values->recentShow = IsDlgButtonChecked(dlg, kIdRecentFilesOnly) == BST_CHECKED     ? kRecentShowFiles
                                      : IsDlgButtonChecked(dlg, kIdRecentFoldersOnly) == BST_CHECKED ? kRecentShowFolders
                                                                                                     : kRecentShowAll;
            {
                BOOL ok = FALSE;
                const UINT n = GetDlgItemInt(dlg, kIdRecentCount, &ok, FALSE);
                if (ok) ctx->values->recentCount = std::clamp(static_cast<int>(n), 1, kRecentCountMax);
            }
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
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES | ICC_UPDOWN_CLASS};
    InitCommonControlsEx(&icc);
    constexpr DWORD kCheck = BS_AUTOCHECKBOX | WS_TABSTOP;
    constexpr DWORD kNote = SS_LEFT | SS_NOPREFIX;
    constexpr short kW = 340, kH = 262;
    DialogContext ctx{&values, {}};
    WORD nextLabel = kIdFirstLabel;
    DialogTemplate t(L"Settings", kW, kH);
    // Thẻ tab đứng trước (dưới cùng trong thứ tự z) để các điều khiển của trang vẽ đè lên.
    t.Add(WC_TABCONTROLW, WS_TABSTOP | WS_CLIPSIBLINGS, 7, 7, kW - 14, kH - 36, kIdTabs, L"");
    int page = 0;
    // Thêm điều khiển vào trang hiện tại; id 0xFFFF → id riêng cho nhãn.
    auto add = [&](WORD cls, DWORD style, short x, short y, short cx, short cy, WORD id, const wchar_t* text) {
        if (id == 0xFFFF) id = nextLabel++;
        t.Add(cls, style, x, y, cx, cy, id, text);
        ctx.pages.emplace_back(id, page);
    };
    constexpr short L = 18, W = kW - 36;   // lề trái và độ rộng nội dung trong thẻ

    // --- General ---
    page = 0;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF, L"Copy, move and delete using:");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, L, 42, W, 10, kIdDialogsOwn,
        L"Dual File Manager dialogs (recommended)");
    add(DialogTemplate::kStatic, kNote, L + 12, 53, W - 12, 18, 0xFFFF,
        L"Progress inside the window with pause and queue; name clashes compare both files side by side.");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, L, 73, W, 10, kIdDialogsWindows,
        L"Windows dialogs (the same as File Explorer)");
    add(DialogTemplate::kStatic, kNote, L + 12, 84, W - 12, 18, 0xFFFF,
        L"Can be undone with Ctrl+Z in File Explorer; asks for administrator rights when needed.");
    add(DialogTemplate::kButton, kCheck | WS_GROUP, L, 106, W, 10, kIdConfirmTrash,
        L"Ask before moving files to the Recycle Bin (Del)");
    add(DialogTemplate::kStatic, kNote, L, 128, W, 10, 0xFFFF, L"Right-click menu:");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, L, 140, W, 10, kIdMenuCompact,
        L"Compact, like Windows 11 (recommended)");
    add(DialogTemplate::kStatic, kNote, L + 12, 151, W - 12, 18, 0xFFFF,
        L"Common commands with an icon row for Cut, Copy, Rename, Share, Delete. "
        L"\"Show more options\" or Shift+right-click opens the full menu.");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, L, 171, W, 10, kIdMenuClassic,
        L"Classic: every File Explorer command");
    add(DialogTemplate::kStatic, kNote, L + 12, 182, W - 12, 18, 0xFFFF,
        L"The full menu of File Explorer, including commands added by other apps (7-Zip, Git...).");

    // --- Windows integration ---
    page = 1;
    add(DialogTemplate::kButton, kCheck, L, 30, W, 10, kIdWinE, L"Win+E opens Dual File Manager instead of Explorer");
    add(DialogTemplate::kStatic, kNote, L + 12, 43, W - 12, 26, kIdWinEStatus, L"");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + 12, 71, 110, 14, kIdWinERestore,
        L"Restore Win+E to Explorer");
    add(DialogTemplate::kButton, kCheck, L, 96, W, 10, kIdMenu,
        L"Add \"Open with Dual File Manager\" to the folder right-click menu");
    add(DialogTemplate::kButton, kCheck, L, 112, W, 10, kIdReplaceDefault,
        L"Replace default: open folders and drives with Dual File Manager");
    add(DialogTemplate::kStatic, kNote, L + 12, 124, W - 12, 18, 0xFFFF,
        L"Double-clicking a folder on the Desktop or in Explorer opens it here. Untick to give it back to Explorer.");
    add(DialogTemplate::kStatic, kNote, L, 150, W, 26, 0xFFFF,
        L"Applied immediately, for the current Windows account only (no administrator rights needed). "
        L"If you move the app to another folder, turn these options on again.");

    // --- View ---
    page = 2;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF, L"Columns in the Details view (Name is always shown):");
    add(DialogTemplate::kButton, kCheck | WS_GROUP, L, 44, W, 10, kIdColType, L"Type");
    add(DialogTemplate::kButton, kCheck, L, 58, W, 10, kIdColSize, L"Size");
    add(DialogTemplate::kButton, kCheck, L, 72, W, 10, kIdColModified, L"Date modified");
    add(DialogTemplate::kStatic, kNote, L, 92, W, 26, 0xFFFF,
        L"Right-click a column header to show, hide or reorder columns; drag its edge to resize, "
        L"double-click the edge to fit.");

    // --- Recent ---
    page = 3;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF,
        L"Never show items inside these folders (one path per line):");
    add(DialogTemplate::kEdit, ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_BORDER | WS_TABSTOP,
        L, 42, W, 70, kIdRecentPaths, L"");
    add(DialogTemplate::kStatic, kNote, L, 118, W, 10, 0xFFFF,
        L"Never show files of these types (for example: .tmp; .log; .ini):");
    add(DialogTemplate::kEdit, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, L, 130, W, 13, kIdRecentTypes, L"");
    add(DialogTemplate::kStatic, kNote, L, 151, 30, 10, 0xFFFF, L"Show:");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, L + 34, 150, 82, 10, kIdRecentAll,
        L"Files and folders");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, L + 120, 150, 58, 10, kIdRecentFilesOnly, L"Only files");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON, L + 182, 150, 66, 10, kIdRecentFoldersOnly, L"Only folders");
    add(DialogTemplate::kStatic, kNote | WS_GROUP, L, 168, 92, 10, 0xFFFF, L"Number of items (1–20):");
    add(DialogTemplate::kEdit, ES_NUMBER | WS_BORDER | WS_TABSTOP | WS_GROUP, L + 94, 166, 30, 13, kIdRecentCount, L"");
    // Nút tăng/giảm bám vào ô số ngay trước nó (UDS_AUTOBUDDY).
    t.Add(UPDOWN_CLASSW, UDS_AUTOBUDDY | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0, 0,
          0, kIdRecentCountSpin, L"");
    ctx.pages.emplace_back(kIdRecentCountSpin, page);
    add(DialogTemplate::kStatic, kNote, L, 188, W, 34, 0xFFFF,
        L"Hover a Recent item and click × to hide just that item. Recent comes from Windows' own list "
        L"(the same as File Explorer); hiding only affects this app.");

    // Ngoài thẻ: nút đóng (không thuộc trang nào).
    t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, kW - 67, kH - 21, 60, 14, IDOK, L"Close");

    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, DialogProc, reinterpret_cast<LPARAM>(&ctx));
}
