#include "SearchWindow.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <thread>

#include "DialogTemplate.h"
#include "Format.h"
#include "ShellIntegration.h"
#include "win32/Win32FileSystem.h"
#include "win32/Win32Util.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kMsgResults = WM_APP + 41;

enum : WORD {
    kIdRoot = 201,
    kIdBrowse,
    kIdName,
    kIdContentOn,
    kIdContent,
    kIdMatchCase,
    kIdDepth,
    kIdDepthSpin,
    kIdAllLevels,
    kIdHidden,
    kIdFolders,
    kIdStop,
    kIdStatus,
    kIdList,
    kIdOpen,
    kIdLocation,
    kIdCopyPath,
    kIdClose,
    kIdLblRoot,
    kIdLblName,
    kIdLblDepth,
    // Menu chuột phải.
    kCmdOpen = 1,
    kCmdLocation,
    kCmdCopyPath,
};

enum : int { kColName = 0, kColFolder, kColSize, kColModified, kColMatch, kColCount };

// Tuỳ chọn lần trước (trong phiên chạy app).
struct LastOptions {
    std::wstring name;
    std::wstring content;
    bool contentOn = false;
    bool matchCase = false;
    bool allLevels = true;
    int  depth = 3;
    bool hidden = false;
    bool folders = true;
};
LastOptions g_last;

std::vector<HWND> g_windows;   // các cửa sổ tìm kiếm đang mở (cho PreTranslate)

std::wstring Grouped(uint64_t n) {
    std::wstring s = std::to_wstring(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), L",");
    return s;
}

std::wstring Trimmed(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

int CompareText(const std::wstring& a, const std::wstring& b) {
    return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(),
                           static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), nullptr, nullptr, 0) -
           CSTR_EQUAL;
}

} // namespace

struct SearchWindow::Shared {
    std::mutex             mutex;
    std::vector<SearchHit> pending;
    SearchProgress         progress;
    bool                   finished = false;
    SearchEnd              end = SearchEnd::Completed;
    bool                   posted = false;
    HWND                   notify = nullptr;   // nullptr: cửa sổ đã đóng / lần tìm đã bị thay
    CancellationSource     cancel;

    void Notify() {   // gọi khi đang giữ mutex
        if (!posted && notify) {
            posted = true;
            PostMessageW(notify, kMsgResults, 0, 0);
        }
    }
};

SearchWindow::~SearchWindow() {
    Destroy();
    Shutdown();
}

void SearchWindow::Destroy() {
    if (hwnd_) DestroyWindow(hwnd_);
}

void SearchWindow::Shutdown() {
    for (Worker& w : workers_) {
        std::lock_guard lock(w.shared->mutex);
        w.shared->notify = nullptr;
        w.shared->cancel.Cancel();
    }
    for (Worker& w : workers_)
        if (w.thread.joinable()) w.thread.join();
    workers_.clear();
}

void SearchWindow::ReapWorkers() {
    for (auto it = workers_.begin(); it != workers_.end();) {
        bool done;
        {
            std::lock_guard lock(it->shared->mutex);
            done = it->shared->finished;
        }
        if (!done) {
            ++it;
            continue;
        }
        it->thread.join();   // đã báo xong: chỉ còn thoát khỏi lambda, join gần như tức thì
        it = workers_.erase(it);
    }
}

bool SearchWindow::PreTranslate(MSG& msg) {
    for (HWND w : g_windows)
        if ((msg.hwnd == w || IsChild(w, msg.hwnd)) && IsDialogMessageW(w, &msg)) return true;
    return false;
}

void SearchWindow::Show(HWND owner, const Path& root, const std::wstring* prefill) {
    if (!hwnd_) {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_UPDOWN_CLASS | ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&icc);

        constexpr DWORD kEdit = WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL;
        constexpr DWORD kCheck = BS_AUTOCHECKBOX | WS_TABSTOP;
        constexpr DWORD kPush = BS_PUSHBUTTON | WS_TABSTOP;
        DialogTemplate t(L"Search", 470, 300, WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        // Vị trí thật do Layout() đặt; thứ tự ở đây là thứ tự Tab.
        t.Add(DialogTemplate::kStatic, SS_LEFT, 0, 0, 10, 8, kIdLblRoot, L"&Look in:");
        t.Add(DialogTemplate::kEdit, kEdit, 0, 0, 10, 12, kIdRoot, L"");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdBrowse, L"&Browse…");
        t.Add(DialogTemplate::kStatic, SS_LEFT, 0, 0, 10, 8, kIdLblName, L"File &name:");
        t.Add(DialogTemplate::kEdit, kEdit, 0, 0, 10, 12, kIdName, L"");
        t.Add(DialogTemplate::kButton, kCheck, 0, 0, 10, 12, kIdContentOn, L"Con&tents:");
        t.Add(DialogTemplate::kEdit, kEdit, 0, 0, 10, 12, kIdContent, L"");
        t.Add(DialogTemplate::kButton, kCheck, 0, 0, 10, 12, kIdMatchCase, L"&Match case");
        t.Add(DialogTemplate::kStatic, SS_LEFT, 0, 0, 10, 8, kIdLblDepth, L"Sub&folders:");
        t.Add(DialogTemplate::kEdit, kEdit | ES_NUMBER, 0, 0, 10, 12, kIdDepth, L"");
        t.Add(UPDOWN_CLASSW, UDS_AUTOBUDDY | UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0,
              10, 12, kIdDepthSpin, L"");
        t.Add(DialogTemplate::kButton, kCheck, 0, 0, 10, 12, kIdAllLevels, L"&All levels");
        t.Add(DialogTemplate::kButton, kCheck, 0, 0, 10, 12, kIdHidden, L"&Hidden items");
        t.Add(DialogTemplate::kButton, kCheck, 0, 0, 10, 12, kIdFolders, L"Include f&olders");
        t.Add(DialogTemplate::kButton, BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 0, 10, 14, IDOK, L"&Search");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdStop, L"Sto&p");
        t.Add(DialogTemplate::kStatic, SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS | SS_NOPREFIX, 0, 0, 10, 8, kIdStatus, L"");
        t.Add(WC_LISTVIEWW,
              WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SHAREIMAGELISTS, 0, 0, 10,
              10, kIdList, L"");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdOpen, L"&Open");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdLocation, L"Open &location in new tab");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdCopyPath, L"&Copy path");
        t.Add(DialogTemplate::kButton, kPush, 0, 0, 10, 14, kIdClose, L"Close");
        hwnd_ = CreateDialogIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, Proc,
                                           reinterpret_cast<LPARAM>(this));
        if (!hwnd_) return;
    }
    if (!running_) SetRoot(root);
    if (!running_ && prefill && !prefill->empty()) SetDlgItemTextW(hwnd_, kIdName, prefill->c_str());
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    HWND name = GetDlgItem(hwnd_, kIdName);
    SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(name), TRUE);
    SendMessageW(name, EM_SETSEL, 0, -1);
}

INT_PTR CALLBACK SearchWindow::Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        auto* self = reinterpret_cast<SearchWindow*>(lp);
        self->hwnd_ = hwnd;
        self->OnInit();
        return FALSE;   // tiêu điểm do Show() đặt
    }
    auto* self = reinterpret_cast<SearchWindow*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    return self ? self->HandleMessage(msg, wp, lp) : FALSE;
}

void SearchWindow::OnInit() {
    g_windows.push_back(hwnd_);
    list_ = GetDlgItem(hwnd_, kIdList);
    rows_.clear();
    running_ = false;
    current_.reset();

    SendDlgItemMessageW(hwnd_, kIdName, EM_SETCUEBANNER, TRUE,
                        reinterpret_cast<LPARAM>(L"e.g. report; *.pdf; photo??.jpg (empty = any name)"));
    SendDlgItemMessageW(hwnd_, kIdContent, EM_SETCUEBANNER, TRUE,
                        reinterpret_cast<LPARAM>(L"Text inside files (UTF-8 / UTF-16 text files up to 32 MB)"));
    SendDlgItemMessageW(hwnd_, kIdRoot, EM_SETCUEBANNER, TRUE,
                        reinterpret_cast<LPARAM>(L"Folder to search in, or This PC"));
    SendDlgItemMessageW(hwnd_, kIdDepthSpin, UDM_SETRANGE32, 0, 99);
    SetDlgItemTextW(hwnd_, kIdName, g_last.name.c_str());
    SetDlgItemTextW(hwnd_, kIdContent, g_last.content.c_str());
    SetDlgItemInt(hwnd_, kIdDepth, static_cast<UINT>(g_last.depth), FALSE);
    CheckDlgButton(hwnd_, kIdContentOn, g_last.contentOn ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, kIdMatchCase, g_last.matchCase ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, kIdAllLevels, g_last.allLevels ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, kIdHidden, g_last.hidden ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd_, kIdFolders, g_last.folders ? BST_CHECKED : BST_UNCHECKED);

    // Danh sách kết quả.
    SetWindowTheme(list_, L"Explorer", nullptr);
    ListView_SetExtendedListViewStyle(list_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP |
                                                 LVS_EX_HEADERDRAGDROP);
    SHFILEINFOW sfi{};
    const auto images = reinterpret_cast<HIMAGELIST>(
        SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES));
    folderIcon_ = sfi.iIcon;
    if (images) ListView_SetImageList(list_, images, LVSIL_SMALL);
    const UINT dpi = GetDpiForWindow(hwnd_);
    struct {
        const wchar_t* title;
        int width;
        int fmt;
    } const cols[kColCount] = {{L"Name", 190, LVCFMT_LEFT},
                               {L"Folder", 220, LVCFMT_LEFT},
                               {L"Size", 70, LVCFMT_RIGHT},
                               {L"Date modified", 115, LVCFMT_LEFT},
                               {L"Match", 320, LVCFMT_LEFT}};
    for (int i = 0; i < kColCount; ++i) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        c.pszText = const_cast<wchar_t*>(cols[i].title);
        c.cx = MulDiv(cols[i].width, static_cast<int>(dpi), 96);
        c.fmt = cols[i].fmt;
        c.iSubItem = i;
        ListView_InsertColumn(list_, i, &c);
    }

    // Cỡ tối thiểu, cỡ ban đầu theo DPI.
    RECT minRect{0, 0, 330, 190};
    MapDialogRect(hwnd_, &minRect);
    RECT frame = minRect;
    AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE)), FALSE,
                             static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)), dpi);
    minSize_ = {frame.right - frame.left, frame.bottom - frame.top};

    // Icon cửa sổ = icon app.
    if (HWND owner = GetWindow(hwnd_, GW_OWNER)) {
        if (auto icon = reinterpret_cast<HICON>(SendMessageW(owner, WM_GETICON, ICON_SMALL, 0)))
            SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        if (auto icon = reinterpret_cast<HICON>(SendMessageW(owner, WM_GETICON, ICON_BIG, 0)))
            SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    }
    Layout();
    UpdateButtons();
    UpdateStatus();
}

// Đặt vị trí các điều khiển theo cỡ cửa sổ (đơn vị hộp thoại → pixel).
void SearchWindow::Layout() {
    if (!hwnd_) return;
    RECT unit{0, 0, 400, 800};
    MapDialogRect(hwnd_, &unit);
    const double sx = unit.right / 400.0, sy = unit.bottom / 800.0;
    RECT client;
    GetClientRect(hwnd_, &client);
    const int W = static_cast<int>(client.right / sx), H = static_cast<int>(client.bottom / sy);
    auto place = [&](int id, int x, int y, int w, int h) {
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        MoveWindow(GetDlgItem(hwnd_, id), static_cast<int>(x * sx), static_cast<int>(y * sy),
                   static_cast<int>(w * sx), static_cast<int>(h * sy), FALSE);
    };
    constexpr int M = 7, L = 56;   // lề, độ rộng nhãn
    const int right = W - M;
    int y = M;
    place(kIdLblRoot, M, y + 2, L - 4, 8);
    place(kIdBrowse, right - 50, y - 1, 50, 14);
    place(kIdRoot, M + L, y, right - 54 - (M + L), 12);
    y += 17;
    place(kIdLblName, M, y + 2, L - 4, 8);
    place(kIdName, M + L, y, right - (M + L), 12);
    y += 17;
    place(kIdContentOn, M, y, L - 2, 12);
    place(kIdMatchCase, right - 54, y, 54, 12);
    place(kIdContent, M + L, y, right - 58 - (M + L), 12);
    y += 17;
    place(kIdLblDepth, M, y + 2, L - 4, 8);
    place(kIdDepth, M + L, y, 34, 12);
    SendDlgItemMessageW(hwnd_, kIdDepthSpin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(GetDlgItem(hwnd_, kIdDepth)), 0);
    place(kIdAllLevels, M + L + 40, y, 52, 12);
    place(kIdHidden, M + L + 96, y, 62, 12);
    place(kIdFolders, M + L + 162, y, 72, 12);
    y += 19;
    place(IDOK, M, y, 50, 14);
    place(kIdStop, M + 54, y, 50, 14);
    place(kIdStatus, M + 112, y + 3, right - (M + 112), 8);
    y += 19;
    const int bottomY = H - M - 14;
    place(kIdList, M, y, right - M, bottomY - 5 - y);
    place(kIdOpen, M, bottomY, 50, 14);
    place(kIdLocation, M + 54, bottomY, 96, 14);
    place(kIdCopyPath, M + 154, bottomY, 54, 14);
    place(kIdClose, right - 50, bottomY, 50, 14);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

INT_PTR SearchWindow::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: Layout(); return TRUE;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = {minSize_.cx, minSize_.cy};
        return TRUE;
    }
    case kMsgResults: DrainResults(); return TRUE;
    case WM_CLOSE: DestroyWindow(hwnd_); return TRUE;
    case WM_DESTROY:
        if (current_) {
            std::lock_guard lock(current_->mutex);
            current_->notify = nullptr;
            current_->cancel.Cancel();
        }
        current_.reset();
        running_ = false;
        std::erase(g_windows, hwnd_);
        hwnd_ = nullptr;
        list_ = nullptr;
        return TRUE;
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wp) == list_) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.x == -1 && pt.y == -1) {   // phím Menu / Shift+F10: dưới mục đang focus
                RECT r{};
                const int focus = ListView_GetNextItem(list_, -1, LVNI_FOCUSED);
                if (focus >= 0) ListView_GetItemRect(list_, focus, &r, LVIR_LABEL);
                pt = {r.left + 8, r.bottom};
                ClientToScreen(list_, &pt);
            }
            ShowContextMenu(pt);
            return TRUE;
        }
        return FALSE;
    case WM_COMMAND: {
        const WORD id = LOWORD(wp);
        switch (id) {
        case IDOK:   // Enter: trong danh sách → mở mục; chỗ khác → tìm
            if (GetFocus() == list_) {
                const int focus = ListView_GetNextItem(list_, -1, LVNI_FOCUSED);
                if (focus >= 0) Activate(focus);
            } else {
                StartSearch();
            }
            return TRUE;
        case IDCANCEL:   // Esc: đang tìm → dừng; không thì đóng
            if (running_) StopSearch();
            else DestroyWindow(hwnd_);
            return TRUE;
        case kIdClose: DestroyWindow(hwnd_); return TRUE;
        case kIdStop: StopSearch(); return TRUE;
        case kIdBrowse: Browse(); return TRUE;
        case kIdContentOn:
        case kIdAllLevels: UpdateButtons(); return TRUE;
        case kIdOpen:
            for (int i : SelectedIndices()) Activate(i);
            return TRUE;
        case kIdLocation:
            if (const auto sel = SelectedIndices(); !sel.empty()) OpenLocation(sel.front());
            return TRUE;
        case kIdCopyPath: CopyPaths(); return TRUE;
        default: return FALSE;
        }
    }
    case WM_NOTIFY: {
        const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
        if (hdr->hwndFrom != list_) return FALSE;
        switch (hdr->code) {
        case LVN_GETDISPINFOW: OnGetDispInfo(*reinterpret_cast<NMLVDISPINFOW*>(lp)); return TRUE;
        case LVN_ITEMACTIVATE: {
            const auto* a = reinterpret_cast<const NMITEMACTIVATE*>(lp);
            if (a->iItem >= 0) Activate(a->iItem);
            return TRUE;
        }
        case LVN_ITEMCHANGED:
        case LVN_ODSTATECHANGED: UpdateButtons(); return TRUE;
        case LVN_COLUMNCLICK: SortBy(reinterpret_cast<const NMLISTVIEW*>(lp)->iSubItem); return TRUE;
        case LVN_KEYDOWN: {
            const auto* k = reinterpret_cast<const NMLVKEYDOWN*>(lp);
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            if (ctrl && k->wVKey == 'C') CopyPaths();
            else if (ctrl && k->wVKey == 'A') ListView_SetItemState(list_, -1, LVIS_SELECTED, LVIS_SELECTED);
            return TRUE;
        }
        default: return FALSE;
        }
    }
    default: return FALSE;
    }
}

bool SearchWindow::Checked(int id) const { return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED; }

std::wstring SearchWindow::Text(int id) const {
    HWND w = GetDlgItem(hwnd_, id);
    std::wstring s(static_cast<size_t>(GetWindowTextLengthW(w)) + 1, L'\0');
    s.resize(static_cast<size_t>(GetWindowTextW(w, s.data(), static_cast<int>(s.size()))));
    return s;
}

void SearchWindow::SetRoot(const Path& root) {
    SetDlgItemTextW(hwnd_, kIdRoot, root.Empty() ? L"" : DisplayPath(root).c_str());
    const std::wstring folder = root.Empty() ? std::wstring() : TabTitle(root);
    SetWindowTextW(hwnd_, folder.empty() ? L"Search" : (L"Search in " + folder).c_str());
}

void SearchWindow::UpdateButtons() {
    if (!hwnd_) return;
    const bool content = Checked(kIdContentOn);
    EnableWindow(GetDlgItem(hwnd_, kIdContent), content);
    EnableWindow(GetDlgItem(hwnd_, kIdMatchCase), content);
    EnableWindow(GetDlgItem(hwnd_, kIdFolders), !content);   // tìm theo nội dung: chỉ file
    const bool limited = !Checked(kIdAllLevels);
    EnableWindow(GetDlgItem(hwnd_, kIdDepth), limited);
    EnableWindow(GetDlgItem(hwnd_, kIdDepthSpin), limited);
    EnableWindow(GetDlgItem(hwnd_, kIdStop), running_);
    const bool any = ListView_GetSelectedCount(list_) > 0;
    EnableWindow(GetDlgItem(hwnd_, kIdOpen), any);
    EnableWindow(GetDlgItem(hwnd_, kIdLocation), any);
    EnableWindow(GetDlgItem(hwnd_, kIdCopyPath), any);
}

void SearchWindow::Browse() {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(L"Search in folder");
    const std::wstring current = Trimmed(Text(kIdRoot));
    if (!current.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(current.c_str(), nullptr, IID_PPV_ARGS(&folder))))
            dialog->SetFolder(folder.Get());
    }
    if (FAILED(dialog->Show(hwnd_))) return;
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) return;
    PWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        SetRoot(ParseUserPath(path));
        CoTaskMemFree(path);
    }
}

void SearchWindow::StartSearch() {
    const std::wstring rootText = Trimmed(Text(kIdRoot));
    std::wstring name = Trimmed(Text(kIdName));
    const bool contentOn = Checked(kIdContentOn);
    const std::wstring content = contentOn ? Text(kIdContent) : std::wstring();

    SearchOptions options;
    const Path root = ParseUserPath(rootText);
    if (rootText.empty()) {
        MessageBoxW(hwnd_, L"Choose a folder to search in.", L"Search", MB_ICONINFORMATION);
        return;
    }
    if (win32::IsThisPc(root)) {
        if (callbacks_.thisPcRoots) options.roots = callbacks_.thisPcRoots();
    } else {
        // Kiểm tra nhanh thư mục có tồn tại — chỉ với ổ cục bộ. Share / ổ mạng chết làm lời gọi này treo cửa sổ hàng
        // chục giây; với chúng, lỗi (nếu có) hiện trong kết quả khi luồng tìm kiếm nền liệt kê thư mục gốc.
        const Utf8& s = root.Str();
        bool remote = s.rfind("//", 0) == 0;
        if (!remote && s.size() >= 2 && s[1] == ':') {
            const wchar_t drive[] = {static_cast<wchar_t>(s[0]), L':', L'\\', 0};
            const UINT type = GetDriveTypeW(drive);
            remote = type == DRIVE_REMOTE || type == DRIVE_NO_ROOT_DIR;
        }
        const DWORD attrs = remote ? FILE_ATTRIBUTE_DIRECTORY : GetFileAttributesW(win32::ToNativePath(root).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            MessageBoxW(hwnd_, (L"Couldn't find the folder \"" + rootText + L"\".").c_str(), L"Search",
                        MB_ICONWARNING);
            return;
        }
        options.roots = {root};
    }
    if (name.empty() && content.empty()) {
        MessageBoxW(hwnd_, L"Type part of a file name (or a pattern such as *.pdf), or text to find inside files.",
                    L"Search", MB_ICONINFORMATION);
        return;
    }
    options.namePattern = win32::Narrow(name);
    options.contentText = win32::Narrow(content);
    options.caseSensitive = Checked(kIdMatchCase);
    BOOL ok = FALSE;
    const UINT depth = GetDlgItemInt(hwnd_, kIdDepth, &ok, FALSE);
    options.maxDepth = Checked(kIdAllLevels) ? -1 : static_cast<int>(ok ? std::min(depth, 99u) : 0u);
    options.includeHidden = Checked(kIdHidden);
    options.includeFolders = Checked(kIdFolders);

    g_last = {name, Text(kIdContent), contentOn, options.caseSensitive, Checked(kIdAllLevels),
              ok ? static_cast<int>(depth) : g_last.depth, options.includeHidden, options.includeFolders};

    // Huỷ lần tìm cũ (luồng của nó tự kết thúc, kết quả muộn bị bỏ).
    if (current_) {
        std::lock_guard lock(current_->mutex);
        current_->notify = nullptr;
        current_->cancel.Cancel();
    }
    rows_.clear();
    ListView_SetItemCountEx(list_, 0, 0);
    progress_ = {};
    end_ = SearchEnd::Completed;
    running_ = true;
    startTick_ = GetTickCount64();
    SetRoot(options.roots.size() == 1 ? options.roots.front() : root);

    ReapWorkers();
    auto shared = std::make_shared<Shared>();
    shared->notify = hwnd_;
    current_ = shared;
    std::thread worker([shared, options = std::move(options)] {
        Win32FileSystem fs;
        const SearchEnd end = RunFileSearch(fs, options, shared->cancel.Token(),
                                            [&](std::vector<SearchHit>&& hits, const SearchProgress& progress) {
                                                std::lock_guard lock(shared->mutex);
                                                for (SearchHit& h : hits) shared->pending.push_back(std::move(h));
                                                shared->progress = progress;
                                                shared->Notify();
                                            });
        std::lock_guard lock(shared->mutex);
        shared->finished = true;
        shared->end = end;
        shared->Notify();
    });
    workers_.push_back(Worker{shared, std::move(worker)});
    UpdateButtons();
    UpdateStatus();
}

void SearchWindow::StopSearch() {
    if (current_) current_->cancel.Cancel();
    SetDlgItemTextW(hwnd_, kIdStatus, L"Stopping…");
}

void SearchWindow::DrainResults() {
    if (!current_) return;
    std::vector<SearchHit> hits;
    bool finished = false;
    {
        std::lock_guard lock(current_->mutex);
        current_->posted = false;
        hits.swap(current_->pending);
        progress_ = current_->progress;
        finished = current_->finished;
        end_ = current_->end;
    }
    if (finished) ReapWorkers();
    if (!hits.empty()) {
        rows_.reserve(rows_.size() + hits.size());
        for (SearchHit& h : hits) {
            Row r;
            r.name = win32::Widen(h.path.FileName());
            if (const auto parent = h.path.Parent()) r.folder = DisplayPath(*parent);
            if (!h.directory) r.size = FormatSize(h.size);
            if (h.modifiedTime) r.modified = FormatTime(h.modifiedTime);
            if (h.line) r.match = std::to_wstring(h.line) + L": " + win32::Widen(h.snippet);
            r.hit = std::move(h);
            rows_.push_back(std::move(r));
        }
        if (sortColumn_ >= 0) {
            ApplySort();
            ListView_SetItemCountEx(list_, static_cast<int>(rows_.size()), LVSICF_NOSCROLL);
        } else {
            ListView_SetItemCountEx(list_, static_cast<int>(rows_.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        }
    }
    if (finished && running_) {
        running_ = false;
        endTick_ = GetTickCount64();
        UpdateButtons();
    }
    UpdateStatus();
}

void SearchWindow::UpdateStatus() {
    if (!hwnd_) return;
    const std::wstring found = Grouped(rows_.size()) + (rows_.size() == 1 ? L" item" : L" items");
    const std::wstring folders = Grouped(progress_.foldersScanned) + (progress_.foldersScanned == 1 ? L" folder" : L" folders");
    std::wstring text;
    if (running_) {
        if (current_ && current_->cancel.IsCancelled()) {
            text = L"Stopping…";
        } else {
            text = L"Searching… " + found + L" found in " + folders;
            if (!progress_.current.Empty()) text += L" — " + DisplayPath(progress_.current);
        }
    } else if (current_) {
        const ULONGLONG ms = endTick_ - startTick_;
        wchar_t secs[32];
        swprintf_s(secs, L"%.1f s", static_cast<double>(ms) / 1000.0);
        switch (end_) {
        case SearchEnd::Completed:
            text = rows_.empty() ? L"No items match. Searched " + folders + L" (" + secs + L")."
                                 : found + L" found in " + folders + L" (" + secs + L").";
            break;
        case SearchEnd::Cancelled: text = L"Stopped. " + found + L" found in " + folders + L"."; break;
        case SearchEnd::LimitReached:
            text = L"Stopped at " + found + L" (limit). Narrow the search to see everything.";
            break;
        }
        if (progress_.errors) text += L" " + Grouped(progress_.errors) + L" couldn't be read.";
    }
    SetDlgItemTextW(hwnd_, kIdStatus, text.c_str());
}

void SearchWindow::OnGetDispInfo(NMLVDISPINFOW& info) {
    const int index = info.item.iItem;
    if (index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
    Row& row = rows_[static_cast<size_t>(index)];
    if (info.item.mask & LVIF_IMAGE) {
        if (row.icon < 0) row.icon = IconFor(row.hit);
        info.item.iImage = row.icon;
    }
    if (info.item.mask & LVIF_TEXT) {
        const std::wstring* s = nullptr;
        switch (info.item.iSubItem) {
        case kColName: s = &row.name; break;
        case kColFolder: s = &row.folder; break;
        case kColSize: s = &row.size; break;
        case kColModified: s = &row.modified; break;
        case kColMatch: s = &row.match; break;
        default: break;
        }
        if (s && info.item.pszText && info.item.cchTextMax > 0)
            wcsncpy_s(info.item.pszText, static_cast<size_t>(info.item.cchTextMax), s->c_str(), _TRUNCATE);
    }
}

int SearchWindow::IconFor(const SearchHit& hit) {
    if (hit.directory) return folderIcon_;
    const std::string_view name = hit.path.FileName();
    const size_t dot = name.rfind('.');
    std::wstring ext = dot == std::string_view::npos ? std::wstring() : win32::Widen(name.substr(dot));
    for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
    if (auto it = iconCache_.find(ext); it != iconCache_.end()) return it->second;
    SHFILEINFOW sfi{};
    SHGetFileInfoW((L"file" + ext).c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                   SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
    iconCache_[ext] = sfi.iIcon;
    return sfi.iIcon;
}

std::vector<int> SearchWindow::SelectedIndices() const {
    std::vector<int> out;
    for (int i = ListView_GetNextItem(list_, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(list_, i, LVNI_SELECTED))
        out.push_back(i);
    return out;
}

void SearchWindow::Activate(int index) {
    if (index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
    const SearchHit& hit = rows_[static_cast<size_t>(index)].hit;
    if (hit.directory) {
        if (callbacks_.openFolderInNewTab) callbacks_.openFolderInNewTab(hit.path);
    } else if (callbacks_.openFile) {
        callbacks_.openFile(hit.path);
    }
}

void SearchWindow::OpenLocation(int index) {
    if (index < 0 || static_cast<size_t>(index) >= rows_.size()) return;
    if (callbacks_.revealInNewTab) callbacks_.revealInNewTab(rows_[static_cast<size_t>(index)].hit.path);
}

void SearchWindow::CopyPaths() {
    std::wstring text;
    for (int i : SelectedIndices()) {
        if (!text.empty()) text += L"\r\n";
        text += DisplayPath(rows_[static_cast<size_t>(i)].hit.path);
    }
    if (!text.empty()) SetClipboardText(hwnd_, text);
}

void SearchWindow::ShowContextMenu(POINT screen) {
    const std::vector<int> sel = SelectedIndices();
    if (sel.empty()) return;
    const bool folder = rows_[static_cast<size_t>(sel.front())].hit.directory;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdOpen, folder ? L"Open in new tab\tEnter" : L"Open\tEnter");
    AppendMenuW(menu, MF_STRING, kCmdLocation, L"Open file location in new tab");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdCopyPath, L"Copy path\tCtrl+C");
    SetMenuDefaultItem(menu, kCmdOpen, FALSE);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    switch (cmd) {
    case kCmdOpen:
        for (int i : sel) Activate(i);
        break;
    case kCmdLocation: OpenLocation(sel.front()); break;
    case kCmdCopyPath: CopyPaths(); break;
    default: break;
    }
}

void SearchWindow::SortBy(int column) {
    if (sortColumn_ == column) sortAscending_ = !sortAscending_;
    else {
        sortColumn_ = column;
        sortAscending_ = column != kColSize && column != kColModified;   // cỡ / ngày: lớn, mới trước
    }
    HWND header = ListView_GetHeader(list_);
    for (int i = 0; i < kColCount; ++i) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        Header_GetItem(header, i, &item);
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == sortColumn_) item.fmt |= sortAscending_ ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &item);
    }
    ApplySort();
    InvalidateRect(list_, nullptr, FALSE);
}

// Sắp xếp lại, giữ nguyên các mục đang chọn / focus (danh sách ảo chọn theo chỉ số).
void SearchWindow::ApplySort() {
    if (sortColumn_ < 0 || rows_.empty()) return;
    std::set<std::string> selected;
    for (int i : SelectedIndices()) selected.insert(rows_[static_cast<size_t>(i)].hit.path.Str());
    const int focusIndex = ListView_GetNextItem(list_, -1, LVNI_FOCUSED);
    const std::string focused = focusIndex >= 0 && static_cast<size_t>(focusIndex) < rows_.size()
                                    ? rows_[static_cast<size_t>(focusIndex)].hit.path.Str()
                                    : std::string();

    const int col = sortColumn_;
    const bool asc = sortAscending_;
    std::stable_sort(rows_.begin(), rows_.end(), [col, asc](const Row& a, const Row& b) {
        int c = 0;
        switch (col) {
        case kColName: c = CompareText(a.name, b.name); break;
        case kColFolder:
            c = CompareText(a.folder, b.folder);
            if (c == 0) c = CompareText(a.name, b.name);
            break;
        case kColSize:
            if (a.hit.directory != b.hit.directory) c = a.hit.directory ? -1 : 1;
            else c = a.hit.size < b.hit.size ? -1 : a.hit.size > b.hit.size ? 1 : 0;
            break;
        case kColModified:
            c = a.hit.modifiedTime < b.hit.modifiedTime ? -1 : a.hit.modifiedTime > b.hit.modifiedTime ? 1 : 0;
            break;
        case kColMatch: c = a.hit.line < b.hit.line ? -1 : a.hit.line > b.hit.line ? 1 : 0; break;
        default: break;
        }
        return asc ? c < 0 : c > 0;
    });

    if (selected.empty() && focused.empty()) return;
    ListView_SetItemState(list_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    for (size_t i = 0; i < rows_.size(); ++i) {
        const std::string& p = rows_[i].hit.path.Str();
        UINT state = 0;
        if (selected.count(p)) state |= LVIS_SELECTED;
        if (p == focused) state |= LVIS_FOCUSED;
        if (state) ListView_SetItemState(list_, static_cast<int>(i), state, state);
    }
}
