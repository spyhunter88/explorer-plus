// MainWindow: tab — kéo tab, tách / gộp cửa sổ, menu tab, mở / đóng tab.

#include "MainWindow.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>
#include <iterator>
#include <cmath>
#include <cwctype>

#include "ConflictDialog.h"
#include "DeviceEject.h"
#include "DragDrop.h"
#include "Format.h"
#include "Archive.h"
#include "DropPolicy.h"
#include "FileNames.h"
#include "JumpList.h"
#include "RecentFilter.h"
#include "Selection.h"
#include "SettingsDialog.h"
#include "ShellIntegration.h"
#include "win32/Win32Util.h"
#include "MainWindowInternal.h"

using namespace mainwindow;

// ---------------------------------------------------------------------------
// Kéo tab: đổi chỗ, sang panel kia, gộp sang cửa sổ khác, tách ra cửa sổ mới
// ---------------------------------------------------------------------------

// Khe chèn tab tại (x, y): trên thanh tab của một panel → khe gần nhất; trong thân panel → cuối panel đó.
std::optional<MainWindow::TabDropMark> MainWindow::TabDropAt(float x, float y) const {
    auto inside = [](const D2D1_RECT_F& r, float px, float py) {
        return px >= r.left && px < r.right && py >= r.top && py < r.bottom;
    };
    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (!L.visible) continue;
        const D2D1_RECT_F strip = D2D1::RectF(L.tabStrip.left, L.tabStrip.top, std::max(L.tabStrip.right, L.newTab.right),
                                              L.tabStrip.bottom);
        if (!inside(strip, x, y)) continue;
        size_t slot = L.tabRects.empty() ? L.tabCount : L.tabRects.back().index + 1;
        for (const auto& tr : L.tabRects) {
            if (x < (tr.rect.left + tr.rect.right) / 2) {
                slot = tr.index;
                break;
            }
        }
        return TabDropMark{static_cast<PaneSide>(s), slot};
    }
    for (int s = 0; s < 2; ++s) {
        const PaneLayout& L = layout_[s];
        if (L.visible && inside(L.bounds, x, y)) return TabDropMark{static_cast<PaneSide>(s), L.tabCount};
    }
    return std::nullopt;
}

DWORD MainWindow::OnTabDragOver(POINTL pt, const TabDragInfo& tab) {
    (void)tab;
    if (!tabs_) return DROPEFFECT_NONE;
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    if (hover_.kind != HitKind::None) SetHover(Hit{});
    ComputeLayout();
    const auto mark = TabDropAt(static_cast<float>(p.x) / Scale(), static_cast<float>(p.y) / Scale());
    if (mark != tabDropMark_) {
        tabDropMark_ = mark;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return mark ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
}

DWORD MainWindow::OnTabDrop(POINTL pt, const TabDragInfo& tab) {
    if (!tabs_) return DROPEFFECT_NONE;
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    ComputeLayout();
    const auto mark = TabDropAt(static_cast<float>(p.x) / Scale(), static_cast<float>(p.y) / Scale());
    tabDropMark_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (!mark) return DROPEFFECT_NONE;
    edit_.Cancel();
    const bool local = tab.pid == GetCurrentProcessId() && tab.hwnd == reinterpret_cast<uint64_t>(hwnd_);
    if (local) {
        // Cùng cửa sổ: giữ nguyên tab (lịch sử, vùng chọn). Panel nguồn không được rỗng (MoveTab từ chối).
        tabs_->MoveTab(tab.tabId, mark->pane, mark->slot);
        tabDropLocal_ = true;
        return DROPEFFECT_MOVE;
    }
    // Từ cửa sổ khác: mở tab mới ở khe được chọn; cửa sổ nguồn tự đóng tab khi nhận MOVE.
    const TabId id = tabs_->NewTab(mark->pane, tab.path);
    if (showHidden_) {
        FilterSpec f;
        f.showHidden = true;
        tabs_->SetFilter(id, f);
    }
    tabs_->MoveTab(id, mark->pane, mark->slot);
    SetForegroundWindow(hwnd_);
    return DROPEFFECT_MOVE;
}

// Ảnh kéo: hình chữ nhật bo góc nhỏ với icon thư mục giả lập và tên tab (GDI, 32bpp, alpha đầy đủ).
HBITMAP MainWindow::MakeTabDragImage(const std::wstring& title, SIZE& size) const {
    const int w = static_cast<int>(Px(220)), h = static_cast<int>(Px(34));
    size = SIZE{w, h};
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // từ trên xuống
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!bmp || !bits) return nullptr;
    auto colorRef = [](const D2D1_COLOR_F& c) {
        return RGB(static_cast<int>(c.r * 255), static_cast<int>(c.g * 255), static_cast<int>(c.b * 255));
    };
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HBRUSH fill = CreateSolidBrush(colorRef(theme_.pane));
    HPEN pen = CreatePen(PS_SOLID, 1, colorRef(theme_.accent));
    HGDIOBJ oldBrush = SelectObject(dc, fill), oldPen = SelectObject(dc, pen);
    Rectangle(dc, 0, 0, w, h);
    // Biểu tượng thư mục đơn giản (màu vàng của Explorer).
    HBRUSH folder = CreateSolidBrush(RGB(0xF2, 0xC2, 0x4F));
    const int fs = static_cast<int>(Px(16)), fx = static_cast<int>(Px(10)), fy = (h - fs) / 2;
    RECT fr{fx, fy + fs / 6, fx + fs, fy + fs};
    FillRect(dc, &fr, folder);
    DeleteObject(folder);
    HGDIOBJ oldFont = SelectObject(dc, editFont_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, colorRef(theme_.text));
    RECT tr{fx + fs + static_cast<int>(Px(8)), 0, w - static_cast<int>(Px(8)), h};
    DrawTextW(dc, title.c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBmp);
    DeleteObject(fill);
    DeleteObject(pen);
    DeleteDC(dc);
    GdiFlush();
    // GDI không ghi alpha: đặt đục hoàn toàn (màu đã là premultiplied với alpha = 255).
    auto* px = static_cast<uint32_t*>(bits);
    for (int i = 0; i < w * h; ++i) px[i] |= 0xFF000000u;
    return bmp;
}

void MainWindow::BeginTabDrag() {
    const TabDragCandidate c = *tabDragCandidate_;
    tabDragCandidate_.reset();
    const TabState* t = tabs_->FindTab(c.id);
    if (!t) return;
    const Path path = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
    if (path.Empty()) return;
    edit_.Cancel();
    SetHover(Hit{});
    SIZE size{};
    HBITMAP image = MakeTabDragImage(TabLabel(*t), size);
    const POINT grab{static_cast<LONG>(Px(24)), size.cy / 2};
    const TabDragInfo info{GetCurrentProcessId(), reinterpret_cast<uint64_t>(hwnd_), c.id, path};
    tabDropLocal_ = false;
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT hr = StartTabDrag(hwnd_, info, image, size, grab, &effect);
    tabDropMark_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (hr == DRAGDROP_S_CANCEL || tabDropLocal_ || !tabs_->FindTab(c.id)) return;
    if (effect & DROPEFFECT_MOVE) {   // cửa sổ khác đã mở tab này: đóng ở đây
        CloseTransferredTab(c.id);
        return;
    }
    // Không nơi nào nhận: thả lên cửa sổ khác của app (ngoài vùng tab) thì thôi, ngược lại tách cửa sổ mới.
    POINT cursor;
    GetCursorPos(&cursor);
    HWND under = GetAncestor(WindowFromPoint(cursor), GA_ROOT);
    wchar_t cls[96] = {};
    if (under && GetClassNameW(under, cls, ARRAYSIZE(cls)) && wcscmp(cls, kClassName) == 0) return;
    MoveTabToNewWindow(c.id, cursor);
}

// Tách tab ra cửa sổ mới (tiến trình mới) tại `screenAt` (hoặc lệch so với cửa sổ này), rồi đóng tab ở đây.
void MainWindow::MoveTabToNewWindow(TabId id, std::optional<POINT> screenAt) {
    const TabState* t = tabs_->FindTab(id);
    if (!t) return;
    const size_t total = tabs_->State().Pane(PaneSide::Left).tabs.size() +
                         (dualPane_ ? tabs_->State().Pane(PaneSide::Right).tabs.size() : 0);
    if (total <= 1) return;   // tab duy nhất của cửa sổ: không có gì để tách
    const Path path = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    GetWindowPlacement(hwnd_, &wp);
    const int w = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
    const int h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
    RECT r;
    if (screenAt) {   // con trỏ nằm trên tab của cửa sổ mới, như trình duyệt
        const int left = screenAt->x - static_cast<int>(Px(120)), top = screenAt->y - static_cast<int>(Px(20));
        r = RECT{left, top, left + w, top + h};
    } else {
        RECT cur;
        GetWindowRect(hwnd_, &cur);
        r = RECT{cur.left + 40, cur.top + 40, cur.left + 40 + w, cur.top + 40 + h};
    }
    if (!SpawnWindow(path, r)) {
        ShowError(L"Couldn't open a new window", L"Windows couldn't start another copy of the app.");
        return;
    }
    CloseTransferredTab(id);
}

// Tab cuối của panel trái mà panel phải còn tab: đưa một tab bên phải sang trái trước (đóng tab cuối của
// panel trái sẽ đóng cả cửa sổ). Các trường hợp khác giống CloseTab.
void MainWindow::CloseTransferredTab(TabId id) {
    const PaneState& left = tabs_->State().Pane(PaneSide::Left);
    const PaneState& right = tabs_->State().Pane(PaneSide::Right);
    if (left.tabs.size() == 1 && left.tabs[0].id == id && dualPane_ && !right.tabs.empty()) {
        if (right.tabs.size() > 1) {
            tabs_->MoveTab(right.tabs[std::min(right.activeTab, right.tabs.size() - 1)].id, PaneSide::Left, 1);
        } else {
            NewTab(PaneSide::Left, right.tabs[0].currentPath, true);   // tab bên phải giữ nguyên, panel phải ẩn đi
            ToggleDualPane();
        }
    }
    CloseTab(id);
}

bool MainWindow::SpawnWindow(const Path& path, const RECT& rect) {
    return SpawnProcess(L"--new-window --rect=" + std::to_wstring(rect.left) + L"," + std::to_wstring(rect.top) + L"," +
                        std::to_wstring(rect.right) + L"," + std::to_wstring(rect.bottom) + L" " +
                        QuoteArgument(win32::ToShellPath(path)));
}

bool MainWindow::SpawnProcess(const std::wstring& arguments) {
    std::wstring exe(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (n == 0) return false;
        if (n < exe.size()) {
            exe.resize(n);
            break;
        }
        exe.resize(exe.size() * 2);
    }
    std::wstring cmd = L"\"" + exe + L"\" " + arguments;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Chuột phải trên tab.
void MainWindow::ShowTabMenu(TabId id, PaneSide side, POINT screen) {
    const TabState* t = tabs_->FindTab(id);
    if (!t) return;
    edit_.Cancel();
    const PaneState& pane = tabs_->State().Pane(side);
    size_t index = 0;
    while (index < pane.tabs.size() && pane.tabs[index].id != id) ++index;
    const size_t total = tabs_->State().Pane(PaneSide::Left).tabs.size() +
                         (dualPane_ ? tabs_->State().Pane(PaneSide::Right).tabs.size() : 0);
    const Path path = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
    enum : UINT { kNew = 1, kDuplicate, kOtherPane, kNewWindow, kClose, kCloseOthers, kCloseRight };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kNew, L"New tab\tCtrl+T");
    AppendMenuW(menu, MF_STRING, kDuplicate, L"Duplicate tab");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (pane.tabs.size() > 1 ? 0 : MF_GRAYED), kOtherPane,
                side == PaneSide::Left ? L"Move to right pane" : L"Move to left pane");
    AppendMenuW(menu, MF_STRING | (total > 1 ? 0 : MF_GRAYED), kNewWindow, L"Move to new window");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kClose, L"Close tab\tCtrl+W");
    AppendMenuW(menu, MF_STRING | (pane.tabs.size() > 1 ? 0 : MF_GRAYED), kCloseOthers, L"Close other tabs");
    AppendMenuW(menu, MF_STRING | (index + 1 < pane.tabs.size() ? 0 : MF_GRAYED), kCloseRight,
                L"Close tabs to the right");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    auto closeWhere = [&](auto pred) {
        std::vector<TabId> ids;
        const PaneState& now = tabs_->State().Pane(side);
        for (size_t i = 0; i < now.tabs.size(); ++i)
            if (pred(i, now.tabs[i].id)) ids.push_back(now.tabs[i].id);
        for (TabId x : ids) tabs_->CloseTab(x);
    };
    switch (cmd) {
    case kNew: NewTab(side, path.Empty() ? env_.HomeDirectory() : path, true); break;
    case kDuplicate:
        if (!path.Empty()) {
            NewTab(side, path, true);
            const PaneState& now = tabs_->State().Pane(side);
            tabs_->MoveTab(now.tabs.back().id, side, index + 1);   // ngay sau tab gốc
        }
        break;
    case kOtherPane: {
        const PaneSide other = Other(side);
        std::optional<TabId> autoTab;   // tab ToggleDualPane tự mở cho panel phải đang rỗng
        if (!dualPane_) {
            const bool empty = tabs_->State().Pane(other).tabs.empty();
            ToggleDualPane();
            if (empty && !tabs_->State().Pane(other).tabs.empty()) autoTab = tabs_->State().Pane(other).tabs.front().id;
        }
        if (tabs_->MoveTab(id, other, tabs_->State().Pane(other).tabs.size()) && autoTab) tabs_->CloseTab(*autoTab);
        break;
    }
    case kNewWindow: MoveTabToNewWindow(id, std::nullopt); break;
    case kClose: CloseTab(id); break;
    case kCloseOthers: closeWhere([&](size_t, TabId x) { return x != id; }); break;
    case kCloseRight: closeWhere([&](size_t i, TabId) { return i > index; }); break;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::NewTab(PaneSide side, const Path& path, bool activate) {
    const auto& before = tabs_->State().Pane(side);
    const std::optional<TabId> previous =
        before.tabs.empty() ? std::nullopt : std::optional<TabId>(before.tabs[before.activeTab].id);
    const TabId id = tabs_->NewTab(side, path);
    if (showHidden_) {
        FilterSpec f;
        f.showHidden = true;
        tabs_->SetFilter(id, f);
    }
    if (activate) tabs_->ActivateTab(id);
    else if (previous) tabs_->ActivateTab(*previous);   // mở nền: giữ tab đang xem
    if (!dualPane_) tabs_->SetActivePane(PaneSide::Left);
}

void MainWindow::CloseTabsWhere(PaneSide side, const std::function<bool(size_t index, TabId id)>& pred) {
    edit_.Cancel();
    std::vector<TabId> ids;
    const PaneState& pane = tabs_->State().Pane(side);
    for (size_t i = 0; i < pane.tabs.size(); ++i)
        if (pred(i, pane.tabs[i].id)) ids.push_back(pane.tabs[i].id);
    for (TabId x : ids) tabs_->CloseTab(x);   // tab cuối của panel không bị đóng (TabManager từ chối)
}

// Nút "N ⌄" cuối thanh tab: danh sách mọi tab của panel (kể cả tab không vẽ được vì thiếu chỗ).
// Bấm một tab → chuyển sang; ✕ / chuột giữa / Delete → đóng tab đó mà menu vẫn mở.
// Nút ‹ / ›: dời đoạn tab đang vẽ một tab, không đổi tab đang mở. Tab đang mở được phép bị cuộn khuất
// tới khi chuyển sang tab khác.
void MainWindow::ScrollTabs(PaneSide side, bool right) {
    const int s = static_cast<int>(side);
    const PaneLayout& L = layout_[s];
    if (!L.CanScrollTabs(right)) return;
    const PaneState& pane = tabs_->State().Pane(side);
    if (pane.tabs.empty()) return;
    tabFirst_[s] = right ? tabFirst_[s] + 1 : tabFirst_[s] - 1;   // ComputeLayout kẹp lại theo số tab vẽ được
    tabScrollPin_[s] = pane.tabs[std::min(pane.activeTab, pane.tabs.size() - 1)].id;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ShowTabListMenu(PaneSide side) {
    edit_.Cancel();
    ActivatePane(side);
    const PaneState& pane = tabs_->State().Pane(side);
    if (pane.tabs.empty()) return;
    enum : UINT { kCloseAll = 1, kCloseOthers, kHeader, kTabBase = 0x1000, kCloseBase = 0x100000 };
    std::vector<TabId> ids;
    std::vector<CompactMenuItem> items;
    CompactMenuItem header;
    header.id = kHeader;
    header.text = CountText(pane.tabs.size(), L"tab") + L" open";
    header.enabled = false;
    items.push_back(header);
    for (size_t i = 0; i < pane.tabs.size(); ++i) {
        const TabState& t = pane.tabs[i];
        ids.push_back(t.id);
        CompactMenuItem it;
        it.id = kTabBase + static_cast<UINT>(i);
        it.text = TabLabel(t);
        it.glyph = Glyph::FolderOpen;
        it.checked = it.bold = i == pane.activeTab;
        it.closeId = kCloseBase + static_cast<UINT>(i);
        // Thư mục cha (chữ mờ) để phân biệt các tab cùng tên.
        const Path& p = t.currentPath.Empty() && t.pendingNav ? t.pendingNav->path : t.currentPath;
        if (auto parent = p.Parent(); parent && !p.IsRoot()) it.shortcut = FolderLabel(*parent);
        items.push_back(std::move(it));
    }
    CompactMenuItem closeOthers;
    closeOthers.id = kCloseOthers;
    closeOthers.text = L"Close all except current tab";
    closeOthers.enabled = pane.tabs.size() > 1;
    closeOthers.separatorBefore = true;
    items.push_back(closeOthers);
    CompactMenuItem closeAll;
    closeAll.id = kCloseAll;
    closeAll.text = L"Close all tabs";
    closeAll.glyph = Glyph::Cancel;
    items.push_back(closeAll);

    const PaneLayout& L = layout_[static_cast<int>(side)];
    const POINT at = ToScreen(L.tabList.left, L.tabList.bottom + 2);
    const UINT cmd = contextMenu_.Show(hwnd_, at, {}, items, theme_, dpi_, 0, [&](UINT closeId) {
        const size_t i = closeId - kCloseBase;
        if (i >= ids.size() || !tabs_->CanCloseTab(ids[i])) return false;   // tab cuối: giữ lại
        tabs_->CloseTab(ids[i]);
        contextMenu_.SetItemText(kHeader, CountText(tabs_->State().Pane(side).tabs.size(), L"tab") + L" open");
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    });
    if (cmd >= kTabBase && cmd < kTabBase + ids.size()) {
        tabScrollPin_[static_cast<int>(side)].reset();   // chọn lại chính tab đang mở mà đang bị cuộn khuất: hiện nó
        if (tabs_->FindTab(ids[cmd - kTabBase])) tabs_->ActivateTab(ids[cmd - kTabBase]);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (cmd == kCloseOthers) {
        if (const TabState* active = ActiveTab(side)) {
            const TabId keep = active->id;
            CloseTabsWhere(side, [keep](size_t, TabId x) { return x != keep; });
        }
    } else if (cmd == kCloseAll) {
        if (side == PaneSide::Right && dualPane_) {
            // Như đóng tab cuối của panel phải: còn đúng một tab (được giữ lại, ẩn) và tắt hai panel.
            if (const TabState* active = ActiveTab(side)) {
                const TabId keep = active->id;
                CloseTabsWhere(side, [keep](size_t, TabId x) { return x != keep; });
            }
            ToggleDualPane();
        } else {
            // Panel chính không được rỗng: thay toàn bộ bằng một tab thư mục Home.
            NewTab(side, env_.HomeDirectory(), true);
            const TabId keep = tabs_->State().Pane(side).tabs.back().id;
            CloseTabsWhere(side, [keep](size_t, TabId x) { return x != keep; });
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::optional<TabId> MainWindow::FindTabByPath(const Path& path, PaneSide prefer) const {
    if (path.Empty()) return std::nullopt;
    const PaneSide order[2] = {prefer, Other(prefer)};
    for (PaneSide side : order) {
        if (side == PaneSide::Right && !dualPane_) continue;
        for (const TabState& t : tabs_->State().Pane(side).tabs) {
            const Path& shown = t.pendingNav ? t.pendingNav->path : t.currentPath;
            if (SamePathCI(shown.Str(), path.Str())) return t.id;
        }
    }
    return std::nullopt;
}

TabId MainWindow::OpenTab(PaneSide side, const Path& path, bool activate) {
    if (auto existing = FindTabByPath(path, side)) {
        if (activate) {
            tabs_->ActivateTab(*existing);
            if (!dualPane_) tabs_->SetActivePane(PaneSide::Left);
        }
        return *existing;
    }
    NewTab(side, path, activate);
    return tabs_->State().Pane(side).tabs.back().id;
}

void MainWindow::OpenPathsFromOutside(const std::vector<Path>& paths) {
    edit_.Cancel();
    for (const Path& p : paths)
        if (!p.Empty()) OpenTab(ActiveSide(), p, true);
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    SetForegroundWindow(hwnd_);   // instance gửi đã AllowSetForegroundWindow cho tiến trình này
    SyncShellWindow();            // ngay: app gọi SHOpenFolderAndSelectItems đang chờ thư mục này xuất hiện
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SyncShellWindow() {
    if (backgroundMode_ || !tabs_ || !runner_) return;
    const TabState* tab = ActiveTab();
    if (!tab) return;
    const Path want = tab->pendingNav ? tab->pendingNav->path : tab->currentPath;
    if (want == shellWantPath_) return;   // đã gửi yêu cầu cho thư mục này
    shellWantPath_ = want;
    if (want.Empty()) {
        shellWindow_.Revoke();
        return;
    }
    // PIDL đầy đủ cần SHParseDisplayName, có thể chặn ở ổ mạng: dựng trên luồng nền của vùng I/O đó.
    runner_->Post(fs_.IoDomain(want), [this, want] {
        std::vector<uint8_t> pidl = ShellWindowRegistration::ParseFolder(want);
        host_.PostToUI([this, want, pidl = std::move(pidl)]() mutable {
            if (want == shellWantPath_ && !backgroundMode_) shellWindow_.SetLocation(want, std::move(pidl));
        });
    });
}

// Mỗi mục là một lời gọi; mục đầu có deselectOthers. Chọn khi tab đang mở đã hiện thư mục đó (có thể đang tải).
void MainWindow::OnShellSelectItem(const Path& dir, const std::wstring& name, bool deselectOthers) {
    const TabState* tab = ActiveTab();
    if (!app_ || !tab || name.empty()) return;
    if (deselectOthers || fs_.PathKey(dir) != fs_.PathKey(shellSelectDir_)) shellSelectNames_.clear();
    shellSelectDir_ = dir;
    shellSelectNames_.push_back(win32::Narrow(name));
    app_->ExpectSelection(tab->id, shellSelectNames_, dir);
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    SetForegroundWindow(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring MainWindow::TabLabel(const TabState& t) const {
    const Path& shown = !t.currentPath.Empty() ? t.currentPath
                      : t.pendingNav           ? t.pendingNav->path
                      : t.lastError            ? t.lastError->path   // mở lần đầu thất bại: vẫn hiện tên thư mục
                                               : t.currentPath;
    return FolderLabel(shown);
}

void MainWindow::CloseActiveTab() {
    if (const TabState* tab = ActiveTab()) CloseTab(tab->id);
}

// Đóng tab cuối cùng của một panel (như trình duyệt): panel phải → tắt chế độ hai panel;
// panel trái (panel chính) → đóng ứng dụng.
void MainWindow::CloseTab(TabId id) {
    edit_.Cancel();
    if (tabs_->CloseTab(id)) return;
    PaneSide side = PaneSide::Left;
    for (const auto& t : tabs_->State().Pane(PaneSide::Right).tabs)
        if (t.id == id) side = PaneSide::Right;
    if (side == PaneSide::Right && dualPane_) ToggleDualPane();
    else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
}

