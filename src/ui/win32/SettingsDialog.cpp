#include "SettingsDialog.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>

#include <algorithm>
#include <vector>

#include "BuildInfo.h"   // sinh khi build: phiên bản, ngày build, commit (cmake/BuildInfo.cmake)
#include "DialogTemplate.h"
#include "ShellIntegration.h"
#include "WinEAgent.h"
#include "win32/Win32Environment.h"
#include "win32/Win32Util.h"

namespace {

constexpr const wchar_t* kWinEClsid = L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}";
constexpr const wchar_t* kWinEVerb =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow";
constexpr const wchar_t* kWinECommand =
    L"Software\\Classes\\CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command";

constexpr const wchar_t* kMenuVerb = L"ExplorerPlus";
constexpr const wchar_t* kMenuText = L"Open with ExplorerPlus";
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
    kIdWsEnabled,
    kIdWsMaxTabs,
    kIdWsMaxTabsSpin,
    kIdWsList,
    kIdWsUp,
    kIdWsDown,
    kIdWsDelete,
    kIdJumpPinned,
    kIdJumpWorkspaces,
    kIdJumpQuick,
    kIdJumpShortcuts,
    kIdJumpList,
    kIdJumpAdd,
    kIdJumpRemove,
    kIdJumpUp,
    kIdJumpDown,
    kIdAboutCopy,
    kIdMenuItemFirst,   // kMenuItemCount ô chọn liền nhau, theo thứ tự bit kMenu*
    kIdFirstLabel = 1000,   // nhãn / ghi chú: mỗi cái một id để ẩn / hiện theo trang
};

// Các trang (tab) của hộp thoại.
constexpr const wchar_t* kPageNames[] = {L"General", L"Windows integration", L"View", L"Recent", L"Workspaces",
                                         L"Taskbar", L"Menu", L"About"};
constexpr int kPageCount = 8;

// Nhãn các ô chọn của trang Menu, theo thứ tự bit kMenu* (SettingsDialog.h).
constexpr const wchar_t* kMenuItemNames[kMenuItemCount] = {
    L"Open in new tab", L"Open in other pane", L"Pin to Quick access", L"Pin to sidebar",
    L"Add to taskbar jump list", L"Copy as path", L"Open in Terminal", L"Compress to ZIP file",
    L"Extract (archives)"};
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

// --- Workspaces: danh sách có ô tick (bật / tắt) ---

// Ô tick của ListView → enabled trong values (trước khi đổi thứ tự / xoá / đóng hộp thoại).
void ReadWorkspaceChecks(HWND dlg, SettingsValues& v) {
    HWND list = GetDlgItem(dlg, kIdWsList);
    for (size_t i = 0; i < v.workspaces.size(); ++i)
        v.workspaces[i].enabled = ListView_GetCheckState(list, static_cast<int>(i)) != FALSE;
}

void FillWorkspaces(HWND dlg, const SettingsValues& v, int select) {
    HWND list = GetDlgItem(dlg, kIdWsList);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    for (size_t i = 0; i < v.workspaces.size(); ++i) {
        const SettingsWorkspace& w = v.workspaces[i];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = const_cast<wchar_t*>(w.name.c_str());
        ListView_InsertItem(list, &item);
        std::wstring tabs = std::to_wstring(w.tabCount);
        ListView_SetItemText(list, static_cast<int>(i), 1, tabs.data());
        ListView_SetCheckState(list, static_cast<int>(i), w.enabled ? TRUE : FALSE);
    }
    if (select >= 0 && select < static_cast<int>(v.workspaces.size())) {
        ListView_SetItemState(list, select, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, select, FALSE);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

int SelectedWorkspace(HWND dlg) {
    return ListView_GetNextItem(GetDlgItem(dlg, kIdWsList), -1, LVNI_SELECTED);
}

// --- Taskbar: danh sách thư mục riêng ---

void FillShortcuts(HWND dlg, const SettingsValues& v, int select) {
    HWND list = GetDlgItem(dlg, kIdJumpList);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (const std::wstring& p : v.jumpShortcuts)
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p.c_str()));
    if (select >= 0 && select < static_cast<int>(v.jumpShortcuts.size())) SendMessageW(list, LB_SETCURSEL, select, 0);
}

// Hộp thoại chọn thư mục của Windows. Rỗng nếu huỷ.
std::wstring PickFolder(HWND owner) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    std::wstring result;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(L"Add a folder to the taskbar jump list");
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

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
                                 : L"Currently: Win+E opens ExplorerPlus.";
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

// --- About ---

// Ngày của commit, rỗng nếu build ngoài repo git (BuildInfo.h để trống).
std::wstring CommitLine() {
    std::wstring s = EXPLORERPLUS_COMMIT_W;
    if (*EXPLORERPLUS_COMMIT_DATE_W) s += L"  (" EXPLORERPLUS_COMMIT_DATE_W L")";
    return s;
}

// Nội dung nút "Copy details": dán nguyên vào báo lỗi.
std::wstring AboutText() {
    return L"ExplorerPlus " EXPLORERPLUS_VERSION_W L"\r\nBuild date: " EXPLORERPLUS_BUILD_DATE_W L"\r\nCommit: " +
           CommitLine() + L"\r\n";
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
        for (int i = 0; i < kMenuItemCount; ++i)
            CheckDlgButton(dlg, kIdMenuItemFirst + i,
                           (ctx->values->contextMenuItems & (1u << i)) ? BST_CHECKED : BST_UNCHECKED);
        // Workspaces.
        CheckDlgButton(dlg, kIdWsEnabled, ctx->values->workspacesEnabled ? BST_CHECKED : BST_UNCHECKED);
        SendDlgItemMessageW(dlg, kIdWsMaxTabsSpin, UDM_SETRANGE32, 1, kWorkspaceTabsLimit);
        SendDlgItemMessageW(dlg, kIdWsMaxTabsSpin, UDM_SETPOS32, 0,
                            std::clamp(ctx->values->workspaceMaxTabs, 1, kWorkspaceTabsLimit));
        if (HWND list = GetDlgItem(dlg, kIdWsList)) {
            ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
            RECT rc;
            GetClientRect(list, &rc);
            const UINT dpi = GetDpiForWindow(dlg);
            const int tabsW = MulDiv(56, static_cast<int>(dpi), 96);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(L"Name");
            col.cx = rc.right - tabsW - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi);
            ListView_InsertColumn(list, 0, &col);
            col.pszText = const_cast<wchar_t*>(L"Tabs");
            col.cx = tabsW;
            ListView_InsertColumn(list, 1, &col);
            FillWorkspaces(dlg, *ctx->values, ctx->values->workspaces.empty() ? -1 : 0);
        }
        // Taskbar.
        CheckDlgButton(dlg, kIdJumpPinned, (ctx->values->jumpListSources & kJumpPinned) ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdJumpWorkspaces,
                       (ctx->values->jumpListSources & kJumpWorkspaces) ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdJumpQuick,
                       (ctx->values->jumpListSources & kJumpQuickAccess) ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dlg, kIdJumpShortcuts,
                       (ctx->values->jumpListSources & kJumpShortcuts) ? BST_CHECKED : BST_UNCHECKED);
        FillShortcuts(dlg, *ctx->values, -1);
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
        case kIdWsUp:
        case kIdWsDown: {
            auto& ws = ctx->values->workspaces;
            ReadWorkspaceChecks(dlg, *ctx->values);
            const int i = SelectedWorkspace(dlg);
            const int j = id == kIdWsUp ? i - 1 : i + 1;
            if (i < 0 || j < 0 || j >= static_cast<int>(ws.size())) return TRUE;
            std::swap(ws[static_cast<size_t>(i)], ws[static_cast<size_t>(j)]);
            FillWorkspaces(dlg, *ctx->values, j);
            SetFocus(GetDlgItem(dlg, kIdWsList));
            return TRUE;
        }
        case kIdWsDelete: {
            auto& ws = ctx->values->workspaces;
            ReadWorkspaceChecks(dlg, *ctx->values);
            const int i = SelectedWorkspace(dlg);
            if (i < 0 || i >= static_cast<int>(ws.size())) return TRUE;
            const std::wstring text = L"Delete the workspace \"" + ws[static_cast<size_t>(i)].name +
                                      L"\"?\n\nOnly the saved list of tabs is deleted, not the folders.";
            if (MessageBoxW(dlg, text.c_str(), L"Delete workspace", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) != IDOK)
                return TRUE;
            ws.erase(ws.begin() + i);
            FillWorkspaces(dlg, *ctx->values, std::min(i, static_cast<int>(ws.size()) - 1));
            return TRUE;
        }
        case kIdJumpAdd: {
            const std::wstring folder = PickFolder(dlg);
            if (folder.empty()) return TRUE;
            auto& list = ctx->values->jumpShortcuts;
            const auto same = [&](const std::wstring& p) { return _wcsicmp(p.c_str(), folder.c_str()) == 0; };
            if (std::none_of(list.begin(), list.end(), same)) list.push_back(folder);
            FillShortcuts(dlg, *ctx->values,
                          static_cast<int>(std::find_if(list.begin(), list.end(), same) - list.begin()));
            return TRUE;
        }
        case kIdJumpRemove:
        case kIdJumpUp:
        case kIdJumpDown: {
            auto& list = ctx->values->jumpShortcuts;
            const int i = static_cast<int>(SendDlgItemMessageW(dlg, kIdJumpList, LB_GETCURSEL, 0, 0));
            if (i < 0 || i >= static_cast<int>(list.size())) return TRUE;
            if (id == kIdJumpRemove) {
                list.erase(list.begin() + i);
                FillShortcuts(dlg, *ctx->values, std::min(i, static_cast<int>(list.size()) - 1));
                return TRUE;
            }
            const int j = id == kIdJumpUp ? i - 1 : i + 1;
            if (j < 0 || j >= static_cast<int>(list.size())) return TRUE;
            std::swap(list[static_cast<size_t>(i)], list[static_cast<size_t>(j)]);
            FillShortcuts(dlg, *ctx->values, j);
            return TRUE;
        }
        case kIdAboutCopy:
            SetClipboardText(dlg, AboutText());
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
            for (int i = 0; i < kMenuItemCount; ++i) {   // giữ nguyên các bit không có ô chọn
                const uint32_t bit = 1u << i;
                if (IsDlgButtonChecked(dlg, kIdMenuItemFirst + i) == BST_CHECKED) ctx->values->contextMenuItems |= bit;
                else ctx->values->contextMenuItems &= ~bit;
            }
            ctx->values->workspacesEnabled = IsDlgButtonChecked(dlg, kIdWsEnabled) == BST_CHECKED;
            {
                BOOL ok = FALSE;
                const UINT n = GetDlgItemInt(dlg, kIdWsMaxTabs, &ok, FALSE);
                if (ok) ctx->values->workspaceMaxTabs = std::clamp(static_cast<int>(n), 1, kWorkspaceTabsLimit);
            }
            ReadWorkspaceChecks(dlg, *ctx->values);
            ctx->values->jumpListSources =
                (IsDlgButtonChecked(dlg, kIdJumpPinned) == BST_CHECKED ? kJumpPinned : 0u) |
                (IsDlgButtonChecked(dlg, kIdJumpWorkspaces) == BST_CHECKED ? kJumpWorkspaces : 0u) |
                (IsDlgButtonChecked(dlg, kIdJumpQuick) == BST_CHECKED ? kJumpQuickAccess : 0u) |
                (IsDlgButtonChecked(dlg, kIdJumpShortcuts) == BST_CHECKED ? kJumpShortcuts : 0u);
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
        if (!SetString(kWinECommand, nullptr, L"\"" + exe + L"\" " + wine_agent::kLaunchArgument, error) ||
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
        // Verb "Open with ExplorerPlus" phải có trước (cũng là mục menu chuột phải).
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
// Chuyển từ bản cũ ("Dual File Manager" / DualNativeFileManager)
// ---------------------------------------------------------------------------

void MigrateLegacyInstall() {
    // 1. Dữ liệu người dùng: %APPDATA%\DualNativeFileManager → %APPDATA%\ExplorerPlus (copy, chỉ khi chưa có
    //    thư mục mới; bản cũ có thể vẫn đang chạy và ghi vào thư mục cũ).
    PWSTR roaming = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming))) {
        const std::wstring oldDir = std::wstring(roaming) + L"\\DualNativeFileManager";
        const std::wstring newDir = std::wstring(roaming) + L"\\ExplorerPlus";
        CoTaskMemFree(roaming);
        // Bản portable / EXPLORERPLUS_DATA_DIR không dùng %APPDATA%\ExplorerPlus: đừng tạo lại thư mục đó.
        const std::wstring dataDir = win32::ToShellPath(Win32Environment().UserDataDirectory());
        const bool usesAppData = _wcsicmp(dataDir.c_str(), newDir.c_str()) == 0;
        const DWORD oldAttr = GetFileAttributesW(oldDir.c_str());
        if (usesAppData && GetFileAttributesW(newDir.c_str()) == INVALID_FILE_ATTRIBUTES &&
            oldAttr != INVALID_FILE_ATTRIBUTES &&
            (oldAttr & FILE_ATTRIBUTE_DIRECTORY) && CreateDirectoryW(newDir.c_str(), nullptr)) {
            WIN32_FIND_DATAW fd;
            HANDLE find = FindFirstFileW((oldDir + L"\\*").c_str(), &fd);
            if (find != INVALID_HANDLE_VALUE) {
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    const std::wstring name = fd.cFileName;
                    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".tmp") == 0) continue;
                    CopyFileW((oldDir + L"\\" + name).c_str(), (newDir + L"\\" + name).c_str(), TRUE);
                } while (FindNextFileW(find, &fd));
                FindClose(find);
            }
        }
    }

    // 2. Tích hợp Windows dưới tên cũ: gỡ, rồi bật lại đúng các tuỳ chọn đó với tên mới và exe hiện tại.
    constexpr const wchar_t* kLegacyVerb = L"DualFileManager";
    bool menu = false, replaceDefault = false;
    for (const MenuTarget& t : kMenuTargets) {
        const std::wstring verb = std::wstring(t.cls) + kLegacyVerb;
        if (!KeyExists(verb.c_str())) continue;
        menu = true;
        if (RegDeleteTreeW(HKEY_CURRENT_USER, verb.c_str()) == ERROR_SUCCESS) RegDeleteKeyW(HKEY_CURRENT_USER, verb.c_str());
    }
    for (const wchar_t* key : kDefaultVerbKeys) {
        if (ReadString(HKEY_CURRENT_USER, key, nullptr) != kLegacyVerb) continue;
        replaceDefault = true;
        RegDeleteKeyValueW(HKEY_CURRENT_USER, key, nullptr);
        DeleteIfEmpty(key);
    }
    const bool winE = wine_agent::RemoveLegacyRegistration();
    std::wstring error;   // lỗi ở đây không chặn việc mở app; người dùng bật lại được trong Cài đặt
    if (menu || replaceDefault) SetFolderMenu(true, error);
    if (replaceDefault) SetDefaultFileManager(true, error);
    if (winE) SetWinE(true, error);
    if (menu || replaceDefault || winE) NotifyShell();

    // Bản 0.10.3 trở về trước: khoá Win+E chạy exe không kèm `--win-e` (luôn mở cửa sổ mới): ghi lại để Win+E thêm tab This PC.
    if (!winE) {
        const WinEStatus s = QueryWinE();
        if (s.kind == WinEStatus::Kind::ThisApp && s.command.find(wine_agent::kLaunchArgument) == std::wstring::npos) {
            SetString(kWinECommand, nullptr, L"\"" + s.exe + L"\" " + wine_agent::kLaunchArgument, error);
        }
    }
}

void RemoveShellIntegration() {
    std::wstring error;   // gỡ cài đặt: cố gỡ hết, lỗi từng phần không chặn phần còn lại
    if (IsFolderMenuInstalled()) SetFolderMenu(false, error);   // gỡ luôn "Replace default"
    if (IsDefaultFileManager()) SetDefaultFileManager(false, error);
    if (QueryWinE().kind == WinEStatus::Kind::ThisApp) SetWinE(false, error);
    else wine_agent::SetRegistered(false, error);   // chỉ gỡ khoá Run + dừng agent của app này
    NotifyShell();
}

// ---------------------------------------------------------------------------
// Hộp thoại
// ---------------------------------------------------------------------------

void ShowSettingsDialog(HWND owner, SettingsValues& values, int startPage) {
    if (startPage >= 0 && startPage < kPageCount) g_lastPage = startPage;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_TAB_CLASSES | ICC_UPDOWN_CLASS | ICC_LISTVIEW_CLASSES};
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
    auto add = [&](auto cls, DWORD style, short x, short y, short cx, short cy, WORD id, const wchar_t* text) {
        if (id == 0xFFFF) id = nextLabel++;
        t.Add(cls, style, x, y, cx, cy, id, text);
        ctx.pages.emplace_back(id, page);
    };
    constexpr short L = 18, W = kW - 36;   // lề trái và độ rộng nội dung trong thẻ

    // --- General ---
    page = 0;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF, L"Copy, move and delete using:");
    add(DialogTemplate::kButton, BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP, L, 42, W, 10, kIdDialogsOwn,
        L"ExplorerPlus dialogs (recommended)");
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
    add(DialogTemplate::kButton, kCheck, L, 30, W, 10, kIdWinE, L"Win+E opens ExplorerPlus instead of Explorer");
    add(DialogTemplate::kStatic, kNote, L + 12, 43, W - 12, 26, kIdWinEStatus, L"");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + 12, 71, 110, 14, kIdWinERestore,
        L"Restore Win+E to Explorer");
    add(DialogTemplate::kButton, kCheck, L, 96, W, 10, kIdMenu,
        L"Add \"Open with ExplorerPlus\" to the folder right-click menu");
    add(DialogTemplate::kButton, kCheck, L, 112, W, 10, kIdReplaceDefault,
        L"Replace default: open folders and drives with ExplorerPlus");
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

    // --- Workspaces ---
    page = 4;
    add(DialogTemplate::kButton, kCheck, L, 30, W, 10, kIdWsEnabled,
        L"Enable workspaces (sidebar list and the Save button on the tab bar)");
    add(DialogTemplate::kStatic, kNote | WS_GROUP, L, 47, 124, 10, 0xFFFF, L"Maximum tabs in a workspace (1–50):");
    add(DialogTemplate::kEdit, ES_NUMBER | WS_BORDER | WS_TABSTOP | WS_GROUP, L + 126, 45, 30, 13, kIdWsMaxTabs, L"");
    t.Add(UPDOWN_CLASSW, UDS_AUTOBUDDY | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0, 0,
          0, kIdWsMaxTabsSpin, L"");
    ctx.pages.emplace_back(kIdWsMaxTabsSpin, page);
    add(DialogTemplate::kStatic, kNote, L, 66, W, 10, 0xFFFF,
        L"Workspaces (untick to hide one from the sidebar and the jump list):");
    constexpr short kBtnW = 60;
    add(WC_LISTVIEWW, LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_BORDER | WS_TABSTOP, L, 78,
        W - kBtnW - 6, 108, kIdWsList, L"");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 78, kBtnW, 14, kIdWsUp, L"Move up");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 95, kBtnW, 14, kIdWsDown, L"Move down");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 118, kBtnW, 14, kIdWsDelete, L"Delete…");
    add(DialogTemplate::kStatic, kNote, L, 191, W, 26, 0xFFFF,
        L"Save the open tabs with the button on the tab bar. Click a workspace in the sidebar to open its tabs; "
        L"right-click it to open it in a new window, update, rename or delete it.");

    // --- Taskbar ---
    page = 5;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF,
        L"Show in the jump list (right-click the app's button on the taskbar):");
    add(DialogTemplate::kButton, kCheck | WS_GROUP, L, 43, 140, 10, kIdJumpPinned, L"Pinned folders");
    add(DialogTemplate::kButton, kCheck, L + 150, 43, 140, 10, kIdJumpWorkspaces, L"Workspaces");
    add(DialogTemplate::kButton, kCheck, L, 56, 140, 10, kIdJumpQuick, L"Quick access");
    add(DialogTemplate::kButton, kCheck, L + 150, 56, 140, 10, kIdJumpShortcuts, L"My shortcuts (the list below)");
    add(DialogTemplate::kStatic, kNote, L, 74, W, 10, 0xFFFF, L"My shortcuts:");
    add(L"LISTBOX", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_BORDER | WS_TABSTOP | WS_GROUP, L, 86,
        W - kBtnW - 6, 98, kIdJumpList, L"");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 86, kBtnW, 14, kIdJumpAdd, L"Add folder…");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 103, kBtnW, 14, kIdJumpRemove, L"Remove");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 126, kBtnW, 14, kIdJumpUp, L"Move up");
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L + W - kBtnW, 143, kBtnW, 14, kIdJumpDown, L"Move down");
    add(DialogTemplate::kStatic, kNote, L, 189, W, 26, 0xFFFF,
        L"Right-click a folder → \"Add to taskbar jump list\" also adds it here. Windows shows only as many items "
        L"as its own jump list setting allows.");

    // --- Menu ---
    page = 6;
    add(DialogTemplate::kStatic, kNote, L, 30, W, 18, 0xFFFF,
        L"ExplorerPlus commands to show when you right-click a file, folder, drive or an empty part of a folder:");
    for (int i = 0; i < kMenuItemCount; ++i) {
        const short x = static_cast<short>(i % 2 == 0 ? L : L + 150);
        const short y = static_cast<short>(52 + (i / 2) * 14);
        add(DialogTemplate::kButton, kCheck | (i == 0 ? WS_GROUP : 0), x, y, 140, 10,
            static_cast<WORD>(kIdMenuItemFirst + i), kMenuItemNames[i]);
    }
    add(DialogTemplate::kStatic, kNote, L, static_cast<short>(52 + ((kMenuItemCount + 1) / 2) * 14 + 6), W, 34, 0xFFFF,
        L"Open, Cut, Copy, Rename, Delete, Properties and \"Show more options\" are always shown. "
        L"Unticking a command only hides it from the menu; its keyboard shortcut, if any, still works. "
        L"The menu style (compact or classic) is on the General tab.");

    // --- About ---
    page = 7;
    constexpr short kValueX = L + 64;   // cột giá trị, thẳng hàng cho cả ba dòng
    const std::wstring commit = CommitLine();
    add(DialogTemplate::kStatic, kNote, L, 30, W, 10, 0xFFFF, L"ExplorerPlus — two-pane file manager for Windows");
    add(DialogTemplate::kStatic, kNote, L, 50, 60, 10, 0xFFFF, L"Version:");
    add(DialogTemplate::kStatic, kNote, kValueX, 50, W - 64, 10, 0xFFFF, EXPLORERPLUS_VERSION_W);
    add(DialogTemplate::kStatic, kNote, L, 64, 60, 10, 0xFFFF, L"Build date:");
    add(DialogTemplate::kStatic, kNote, kValueX, 64, W - 64, 10, 0xFFFF, EXPLORERPLUS_BUILD_DATE_W);
    add(DialogTemplate::kStatic, kNote, L, 78, 60, 10, 0xFFFF, L"Commit:");
    add(DialogTemplate::kStatic, kNote, kValueX, 78, W - 64, 10, 0xFFFF, commit.c_str());
    add(DialogTemplate::kButton, BS_PUSHBUTTON | WS_TABSTOP, L, 96, 70, 14, kIdAboutCopy, L"Copy details");
    add(DialogTemplate::kStatic, kNote, L, 120, W, 44, 0xFFFF,
        L"The commit hash is the exact source this build came from; \"-dirty\" means it was built with "
        L"uncommitted local changes. Copy these three lines into a bug report. "
        L"What changed in each version: CHANGELOG.md next to the app.");

    // Ngoài thẻ: nút đóng (không thuộc trang nào).
    t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, kW - 67, kH - 21, 60, 14, IDOK, L"Close");

    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, DialogProc, reinterpret_cast<LPARAM>(&ctx));
}
