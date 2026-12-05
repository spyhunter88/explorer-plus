// MainWindow: chuột, bàn phím, chọn mục, cuộn.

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
// Chuột
// ---------------------------------------------------------------------------

void MainWindow::SetHover(const Hit& hit) {
    if (hit == hover_) return;
    hover_ = hit;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::OnSetCursor() {
    if (!tabs_) return false;
    if (columnDrag_ || previewDrag_ || hover_.kind == HitKind::HeaderDivider ||
        hover_.kind == HitKind::PreviewSplitter) {
        SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        return true;
    }
    if (previewSelecting_ || hover_.kind == HitKind::PreviewText || hover_.kind == HitKind::SearchBox) {
        SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
        return true;
    }
    switch (hover_.kind) {
    case HitKind::Sidebar:
    case HitKind::SidebarRemove:
    case HitKind::SidebarExpand:
    case HitKind::SidebarSection:
    case HitKind::Crumb:
    case HitKind::CrumbChevron:
    case HitKind::CrumbOverflow:
    case HitKind::PreviewPlay:
    case HitKind::PreviewPlayPause:
    case HitKind::PreviewSeek:
    case HitKind::PreviewMute:
    case HitKind::SearchClear:
    case HitKind::SearchType:
    case HitKind::SearchDepth:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return true;
    default:
        return false;
    }
}

void MainWindow::OnLButtonDown(float x, float y, WPARAM keys) {
    if (!tabs_) return;
    SetFocus(hwnd_);
    ComputeLayout();
    const Hit hit = HitTest(x, y);
    const bool ctrl = (keys & MK_CONTROL) != 0;
    const bool shift = (keys & MK_SHIFT) != 0;
    const TabState* paneTab = ActiveTab(hit.pane);
    if (hit.kind != HitKind::PreviewText) previewFocus_ = false;   // Ctrl+C / Ctrl+A trở lại danh sách
    if (OnSearchLButtonDown(hit, x, y)) {   // ô tìm kiếm, kết quả (MainWindowSearch.cpp)
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    switch (hit.kind) {
    case HitKind::PreviewText:
        if (auto pos = PreviewTextPosAt(x, y)) {
            if (!shift) previewSelAnchor_ = *pos;
            previewSelCaret_ = *pos;
            previewFocus_ = true;
            previewSelecting_ = true;
            SetCapture(hwnd_);
        }
        break;
    case HitKind::Tab:
        tabs_->ActivateTab(hit.id);
        tabDragCandidate_ = TabDragCandidate{hit.id, hit.pane, x, y};   // kéo để đổi chỗ / tách cửa sổ
        break;
    case HitKind::TabClose:
        CloseTab(hit.id);
        break;
    case HitKind::NewTab:
        NewTab(hit.pane, paneTab ? paneTab->currentPath : env_.HomeDirectory(), true);
        break;
    case HitKind::TabList:
        ShowTabListMenu(hit.pane);
        break;
    case HitKind::TabScroll:
        ScrollTabs(hit.pane, hit.index == 1);
        break;
    case HitKind::DualToggle:
        ToggleDualPane();
        break;
    case HitKind::WorkspaceSave:
        ShowWorkspaceSaveMenu();
        break;
    case HitKind::Toolbar:
        for (const ToolButton& b : tools_)
            if (static_cast<size_t>(b.command) == hit.index && b.enabled) RunTool(b.command, b.rect);
        break;
    case HitKind::Sidebar: {
        const SidebarItem& item = sidebarItems_[hit.index];
        const bool disconnected =
            (item.kind == SidebarItem::Kind::Location && !item.location.connected &&
             item.location.kind == LocationKind::NetworkDrive) ||
            (item.kind == SidebarItem::Kind::Drive && item.drive.kind == VolumeKind::Network && !item.drive.ready);
        if (item.kind == SidebarItem::Kind::Recent) OpenRecent(item);
        else if (item.kind == SidebarItem::Kind::Workspace) OpenWorkspace(item.workspaceId, false);
        else if (disconnected) ReconnectAndOpen(item.path);   // ổ mạng có dấu X đỏ: nối lại như Explorer
        else NavigateActive(item.path);
        break;
    }
    case HitKind::SidebarRemove:
        if (hit.index < sidebarItems_.size()) HideRecent(sidebarItems_[hit.index].path);
        break;
    case HitKind::SidebarExpand:
        ToggleSidebarNode(hit.index);
        break;
    case HitKind::SidebarSection:
        sidebarCollapsed_ ^= 1u << hit.index;
        break;
    case HitKind::PreviewSplitter:
        edit_.Cancel();
        previewDrag_ = PreviewDrag{x, previewArea_.right - previewArea_.left};
        SetCapture(hwnd_);
        break;
    case HitKind::PreviewPlay: StartPreviewMedia(); break;
    case HitKind::PreviewPlayPause: if (media_) media_->TogglePause(); break;
    case HitKind::PreviewMute: if (media_) media_->ToggleMute(); break;
    case HitKind::PreviewSeek:
        mediaSeeking_ = true;
        SetCapture(hwnd_);
        SeekPreviewMedia(x);
        break;
    case HitKind::Crumb:
        ActivatePane(hit.pane);
        if (paneTab && hit.index < layout_[static_cast<int>(hit.pane)].crumbs.size()) {
            const Path target = layout_[static_cast<int>(hit.pane)].crumbs[hit.index].path;
            if (!(target == paneTab->currentPath)) tabs_->Navigate(paneTab->id, target);
            else ClearPaneSearch(paneTab->id);   // bấm thư mục đang mở: thoát kết quả tìm kiếm
        }
        break;
    case HitKind::CrumbChevron:
        ActivatePane(hit.pane);
        ShowCrumbChildrenMenu(hit.pane, hit.index);
        break;
    case HitKind::CrumbOverflow:
        ActivatePane(hit.pane);
        ShowCrumbOverflowMenu(hit.pane);
        break;
    case HitKind::NavBack:
        ActivatePane(hit.pane);
        if (paneTab) tabs_->GoBack(paneTab->id);
        break;
    case HitKind::NavForward:
        ActivatePane(hit.pane);
        if (paneTab) tabs_->GoForward(paneTab->id);
        break;
    case HitKind::NavUp:
        ActivatePane(hit.pane);
        if (paneTab) GoUp(*paneTab);
        break;
    case HitKind::NavRefresh:
        ActivatePane(hit.pane);
        RefreshActive();
        break;
    case HitKind::PathBar:
        ActivatePane(hit.pane);
        BeginEditPath(hit.pane);
        break;
    case HitKind::HeaderDivider:
        columnDrag_ = ColumnDrag{static_cast<int>(hit.index), x, colWidth_[hit.index]};
        SetCapture(hwnd_);
        break;
    case HitKind::Header: {
        ActivatePane(hit.pane);
        if (!paneTab) break;
        const SortColumn col = hit.index == kColType   ? SortColumn::Extension
                             : hit.index == kColSize   ? SortColumn::Size
                             : hit.index == kColModified ? SortColumn::Modified
                                                       : SortColumn::Name;
        SortSpec s = paneTab->sort;
        if (s.column == col) s.descending = !s.descending;
        else {
            s.column = col;
            s.descending = col == SortColumn::Size || col == SortColumn::Modified;   // lớn và mới nhất trước
        }
        tabs_->SetSort(paneTab->id, s);
        StoreFolderSort(paneTab->currentPath, s);   // nhớ cho riêng thư mục này (folders.txt)
        break;
    }
    case HitKind::Item: {
        ActivatePane(hit.pane);
        // Bấm vào phần trống của hàng (ngoài icon + tên, như Explorer): chưa đổi vùng chọn. Nhả chuột mà không
        // kéo → chọn hàng đó (OnLButtonUp); kéo quá ngưỡng → khung chọn bắt đầu từ đây.
        if (paneTab && !OnItemLabel(hit.pane, hit.index, x)) {
            StartMarquee(hit.pane, x, y, ctrl, shift, hit.index);
            break;
        }
        // Bấm vào mục đã chọn (không Ctrl/Shift): giữ nguyên vùng chọn để còn kéo cả nhóm;
        // nếu nhả chuột mà không kéo thì mới chọn riêng mục này (OnLButtonUp).
        bool deferSelect = false;
        if (paneTab && !ctrl && !shift && hit.index < paneTab->view.RowCount()) {
            const auto& sel = paneTab->selection.entries;
            deferSelect = std::binary_search(sel.begin(), sel.end(), paneTab->view.order[hit.index]);
        }
        if (!deferSelect) SelectRow(hit.pane, hit.index, ctrl, shift);
        dragCandidate_ = DragCandidate{hit.pane, hit.index, x, y, deferSelect};
        break;
    }
    case HitKind::ListEmpty: {
        ActivatePane(hit.pane);
        if (!ctrl && !shift) ClearSelection();
        if (paneTab) StartMarquee(hit.pane, x, y, ctrl, shift, std::nullopt);
        break;
    }
    case HitKind::ScrollBar: {
        ActivatePane(hit.pane);
        const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
        scrollDrag_ = hit.pane;
        if (L.rowMajor) {
            const bool onThumb = y >= L.scrollThumb.top && y < L.scrollThumb.bottom;
            scrollDragGrab_ = onThumb ? y - L.scrollThumb.top : (L.scrollThumb.bottom - L.scrollThumb.top) / 2;
        } else {
            const bool onThumb = x >= L.scrollThumb.left && x < L.scrollThumb.right;
            scrollDragGrab_ = onThumb ? x - L.scrollThumb.left : (L.scrollThumb.right - L.scrollThumb.left) / 2;
        }
        SetCapture(hwnd_);
        DragScroll(x, y);
        break;
    }
    case HitKind::BannerParent:
        if (!paneTab) break;
        if (paneTab->lost) {
            tabs_->ResolveLostDirectory(paneTab->id, LostDirectoryAction::GoToParent);
        } else if (paneTab->loadState == LoadState::Error && paneTab->lastError) {
            const Path retry = paneTab->lastError->path;   // "Try again" (ổ mạng vừa nối lại, điện thoại vừa bật Wi-Fi...)
            tabs_->Navigate(paneTab->id, retry);
        }
        break;
    case HitKind::BannerClose:
        if (paneTab) {
            if (SlowLoading(*paneTab)) tabs_->CancelLoad(paneTab->id);   // "Cancel": ở lại thư mục hiện tại
            else if (paneTab->lost) tabs_->ResolveLostDirectory(paneTab->id, LostDirectoryAction::CloseTab);
            else dismissedError_[paneTab->id] = paneTab->pendingGeneration;
        }
        break;
    case HitKind::JobPause:
        for (const auto& j : jobSnapshot_)
            if (j.id == hit.id) j.state == JobState::Paused ? jobs_->Resume(j.id) : jobs_->Pause(j.id);
        break;
    case HitKind::JobCancel:
        for (const auto& j : jobSnapshot_)
            if (j.id == hit.id) IsFinished(j.state) ? jobs_->ClearFinished() : jobs_->Cancel(j.id);
        break;
    case HitKind::Pane:
        ActivatePane(hit.pane);
        break;
    default:
        break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OnLButtonUp() {
    tabDragCandidate_.reset();
    searchDrag_.reset();
    if (marquee_) {
        const bool clicked = !marquee_->active && marquee_->pressRow.has_value();
        const PaneSide pane = marquee_->pane;
        const size_t row = marquee_->pressRow.value_or(0);
        const bool ctrl = marquee_->ctrl, shift = marquee_->shift;
        EndMarquee();
        if (clicked && tabs_) SelectRow(pane, row, ctrl, shift);   // bấm phần trống của hàng mà không kéo
    }
    if (previewSelecting_) {
        previewSelecting_ = false;
        ReleaseCapture();
    }
    if (mediaSeeking_) {
        mediaSeeking_ = false;
        ReleaseCapture();
    }
    if (dragCandidate_) {
        const DragCandidate c = *dragCandidate_;
        dragCandidate_.reset();
        if (c.deferSelect && tabs_) SelectRow(c.pane, c.index, false, false);
    }
    if (scrollDrag_ || columnDrag_ || previewDrag_) {
        scrollDrag_.reset();
        columnDrag_.reset();
        previewDrag_.reset();
        ReleaseCapture();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::OnLButtonDblClk(float x, float y) {
    if (!tabs_) return;
    ComputeLayout();
    const Hit hit = HitTest(x, y);
    if (OnSearchDoubleClick(hit)) return;
    if (hit.kind == HitKind::Item) OpenRow(hit.pane, hit.index);
    else if (hit.kind == HitKind::PreviewText) {
        PreviewSelectWordAt(x, y);
        previewFocus_ = true;
    } else if (hit.kind == HitKind::HeaderDivider) AutoFitColumn(static_cast<int>(hit.index));
    else if (hit.kind == HitKind::PreviewSplitter) {
        previewWidth_ = 300;
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hit.kind == HitKind::TabScroll) {
        ScrollTabs(hit.pane, hit.index == 1);   // bấm nhanh liên tiếp: lần bấm thứ hai đến dưới dạng nháy đúp
    } else if (hit.kind == HitKind::SidebarSection) {
        sidebarCollapsed_ ^= 1u << hit.index;   // nháy đúp = hai lần bấm
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (hit.kind == HitKind::Sidebar && hit.index < sidebarItems_.size() &&
               sidebarItems_[hit.index].section == kSectionComputer && sidebarItems_[hit.index].expandable) {
        ToggleSidebarNode(hit.index);   // nháy đúp nút cây: mở / đóng (lần bấm đầu đã mở thư mục)
    }
}

void MainWindow::OnMouseMove(float x, float y) {
    if (!tabs_) return;
    if (OnSearchMouseMove(x, y)) return;   // kéo một kết quả tìm kiếm
    if (mediaSeeking_) {
        if (KeyDown(VK_LBUTTON)) {
            SeekPreviewMedia(x);
            return;
        }
        mediaSeeking_ = false;   // nhả chuột ở ngoài / mất capture
        if (GetCapture() == hwnd_) ReleaseCapture();
    }
    if (previewDrag_) {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        previewWidth_ = previewDrag_->startWidth - (x - previewDrag_->startX);
        previewWidth_ = PreviewWidthFor(static_cast<float>(rc.right) / Scale());   // kẹp ngay để kéo ngược lại không bị trễ
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (marquee_) {
        if (!KeyDown(VK_LBUTTON)) {   // nhả chuột ở ngoài / mất capture
            EndMarquee();
        } else {
            marquee_->mouse = D2D1::Point2F(x, y);
            if (!marquee_->active) {
                const float dx = static_cast<float>(GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) / Scale();
                const float dy = static_cast<float>(GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) / Scale();
                marquee_->active = std::fabs(x - marquee_->down.x) > dx || std::fabs(y - marquee_->down.y) > dy;
            }
            if (marquee_->active) {
                UpdateMarquee();
                // Ra ngoài danh sách theo chiều cuộn: tự cuộn đều (timer), kể cả khi chuột đứng yên.
                const PaneLayout& L = layout_[static_cast<int>(marquee_->pane)];
                const bool outside = L.rowMajor ? (y < L.list.top || y > L.list.bottom)
                                                : (x < L.list.left || x > L.list.right);
                if (outside) SetTimer(hwnd_, kMarqueeTimer, 60, nullptr);
                else KillTimer(hwnd_, kMarqueeTimer);
            }
            return;
        }
    }
    if (previewSelecting_) {
        if (!KeyDown(VK_LBUTTON)) {
            previewSelecting_ = false;
            if (GetCapture() == hwnd_) ReleaseCapture();
        } else {
            // Kéo quá mép trên / dưới: cuộn theo.
            if (y < previewTextRect_.top) ScrollPreviewText(y - previewTextRect_.top);
            else if (y > previewTextRect_.bottom) ScrollPreviewText(y - previewTextRect_.bottom);
            const float cy = std::clamp(y, previewTextRect_.top, previewTextRect_.bottom - 1);
            if (auto pos = PreviewTextPosAt(x, cy); pos && *pos != previewSelCaret_) {
                previewSelCaret_ = *pos;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
    }
    if (tabDragCandidate_) {
        if (!KeyDown(VK_LBUTTON)) {
            tabDragCandidate_.reset();
        } else {
            const float dx = static_cast<float>(GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) / Scale();
            const float dy = static_cast<float>(GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) / Scale();
            if (std::fabs(x - tabDragCandidate_->x) > dx * 2 || std::fabs(y - tabDragCandidate_->y) > dy * 2) {
                BeginTabDrag();
                return;
            }
        }
    }
    if (dragCandidate_) {
        if (!KeyDown(VK_LBUTTON)) {
            dragCandidate_.reset();   // nhả chuột ở ngoài cửa sổ
        } else {
            const float dx = static_cast<float>(GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) / Scale();
            const float dy = static_cast<float>(GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) / Scale();
            if (std::fabs(x - dragCandidate_->x) > dx || std::fabs(y - dragCandidate_->y) > dy) {
                BeginDrag();
                return;
            }
        }
    }
    if (columnDrag_) {
        const int c = columnDrag_->column;
        colWidth_[c] = std::max(MinColumnWidth(c), columnDrag_->startWidth + (x - columnDrag_->startX));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (scrollDrag_) {
        DragScroll(x, y);
        return;
    }
    ComputeLayout();
    SetHover(HitTest(x, y));
}

void MainWindow::DragScroll(float x, float y) {
    const PaneSide side = *scrollDrag_;
    if (!ActiveTab(side)) return;
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (L.lineCount <= L.visibleLines) return;
    float t;
    if (L.rowMajor) {
        const float travel = (L.list.bottom - L.list.top) - (L.scrollThumb.bottom - L.scrollThumb.top);
        t = travel > 0 ? (y - scrollDragGrab_ - L.list.top) / travel : 0;
    } else {
        const float travel = (L.list.right - L.list.left) - (L.scrollThumb.right - L.scrollThumb.left);
        t = travel > 0 ? (x - scrollDragGrab_ - L.list.left) / travel : 0;
    }
    t = std::clamp(t, 0.0f, 1.0f);
    ScrollTo(side, static_cast<long>(t * static_cast<float>(L.lineCount - L.visibleLines) + 0.5f));
}

void MainWindow::OnRButtonUp(float x, float y) {
    if (!tabs_) return;
    ComputeLayout();
    const Hit hit = HitTest(x, y);
    const POINT pt = ToScreen(x, y);
    {   // Header cột (kể cả vùng trống bên phải các cột): menu cột giống Explorer.
        const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
        if (L.visible && !L.search && L.mode == ViewMode::Details && L.header.bottom > L.header.top && x >= L.header.left &&
            x < L.header.right && y >= L.header.top && y < L.header.bottom) {
            ActivatePane(hit.pane);
            std::optional<int> column;
            if (hit.kind == HitKind::Header || hit.kind == HitKind::HeaderDivider) column = static_cast<int>(hit.index);
            ShowHeaderMenu(hit.pane, column, pt);
            return;
        }
    }
    if (OnSearchRButtonUp(hit, pt)) return;
    switch (hit.kind) {
    case HitKind::PreviewText:
        previewFocus_ = true;
        ShowPreviewTextMenu(pt);
        return;
    case HitKind::Sidebar:
    case HitKind::SidebarRemove:
    case HitKind::SidebarExpand:
        ShowSidebarMenu(hit.index, pt);
        return;
    case HitKind::PathBar:
    case HitKind::Crumb:
    case HitKind::CrumbChevron:
    case HitKind::CrumbOverflow:
        ActivatePane(hit.pane);
        ShowPathMenu(hit.pane, pt);
        return;
    case HitKind::Tab:
    case HitKind::TabClose:
        ShowTabMenu(hit.id, hit.pane, pt);
        return;
    case HitKind::NavBack:
    case HitKind::NavForward: {
        // Menu lịch sử: chọn để nhảy thẳng tới thư mục đó.
        const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
        const D2D1_RECT_F& b = hit.kind == HitKind::NavBack ? L.navBack : L.navForward;
        ShowHistoryMenu(hit.pane, hit.kind == HitKind::NavBack, ToScreen(b.left, b.bottom));
        return;
    }
    case HitKind::Item:
    case HitKind::ListEmpty:
        break;
    default:
        return;
    }
    ActivatePane(hit.pane);
    const TabState* tab = ActiveTab(hit.pane);
    if (!tab) return;
    if (hit.kind == HitKind::Item) {
        const uint32_t entry = tab->view.order[hit.index];
        const auto& sel = tab->selection.entries;
        if (!std::binary_search(sel.begin(), sel.end(), entry)) SelectRow(hit.pane, hit.index, false, false);
        ShowItemMenu(pt);
    } else {
        ClearSelection();
        ShowBackgroundMenu(pt);
    }
}

void MainWindow::OnMButtonUp(float x, float y) {
    if (!tabs_) return;
    ComputeLayout();
    const Hit hit = HitTest(x, y);
    if (hit.kind == HitKind::Tab || hit.kind == HitKind::TabClose) tabs_->CloseTab(hit.id);
    else if (hit.kind == HitKind::Item) OpenRow(hit.pane, hit.index, true);   // chuột giữa: mở thư mục ở tab mới
    else if (hit.kind == HitKind::SearchItem) {
        ActivatePane(hit.pane);
        SelectSearchRow(hit.pane, static_cast<long>(hit.index));
        OpenSearchResult(hit.pane, false, true);
    }
    else if (hit.kind == HitKind::Sidebar) {
        const SidebarItem& item = sidebarItems_[hit.index];
        if (item.kind == SidebarItem::Kind::Workspace) {   // chuột giữa: mở workspace ở cửa sổ mới
            OpenWorkspace(item.workspaceId, true);
            return;
        }
        if (item.path.Empty()) return;
        const std::optional<Path> dir = item.directory ? std::optional<Path>(item.path) : item.path.Parent();
        if (dir) OpenTab(ActiveSide(), *dir, false);
    } else if (hit.kind == HitKind::Crumb) {
        const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
        if (hit.index < L.crumbs.size()) OpenTab(hit.pane, L.crumbs[hit.index].path, false);
    }
}

void MainWindow::OnXButtonUp(bool forward, float x, float y) {
    if (!tabs_) return;
    ComputeLayout();
    // Panel dưới con trỏ (nếu đang ở trong một panel), ngược lại panel đang hoạt động.
    PaneSide side = ActiveSide();
    const Hit hit = HitTest(x, y);
    if (hit.kind != HitKind::None && layout_[static_cast<int>(hit.pane)].visible &&
        x >= layout_[static_cast<int>(hit.pane)].bounds.left && x < layout_[static_cast<int>(hit.pane)].bounds.right &&
        y >= layout_[static_cast<int>(hit.pane)].bounds.top)
        side = hit.pane;
    ActivatePane(side);
    if (const TabState* tab = ActiveTab(side)) {
        if (forward) tabs_->GoForward(tab->id);
        else tabs_->GoBack(tab->id);
    }
}

void MainWindow::OnMouseWheel(int delta, float x, float y) {
    if (!tabs_) return;
    ComputeLayout();
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);

    if (showSidebar_ && x < sidebarArea_.right && y >= sidebarArea_.top && y < sidebarArea_.bottom) {
        sidebarScroll_ -= static_cast<float>(delta) / WHEEL_DELTA * 3 * 30;   // ComputeLayout sẽ kẹp lại
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const Hit hit = HitTest(x, y);
    if (hit.kind == HitKind::PreviewText) {
        const float step = lines == WHEEL_PAGESCROLL ? previewTextRect_.bottom - previewTextRect_.top
                                                     : static_cast<float>(lines) * 15.0f;
        ScrollPreviewText(-static_cast<float>(delta) / WHEEL_DELTA * step);
        return;
    }
    if (hit.kind == HitKind::None || hit.kind == HitKind::Caption || hit.kind == HitKind::Toolbar ||
        hit.kind == HitKind::Preview)
        return;
    if (!ActiveTab(hit.pane)) return;
    if (layout_[static_cast<int>(hit.pane)].search && OnSearchMouseWheel(hit.pane, delta)) return;
    const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
    long step;
    switch (L.mode) {
    case ViewMode::Details:
    case ViewMode::SmallIcons: step = static_cast<long>(lines == WHEEL_PAGESCROLL ? L.visibleLines : lines); break;
    default: step = 1; break;   // biểu tượng lớn: một hàng; danh sách: một cột
    }
    ScrollTo(hit.pane, static_cast<long>(L.topLine) - delta * step / WHEEL_DELTA);
    if (marquee_ && marquee_->active) UpdateMarquee();   // khung neo theo nội dung: cuộn thì khung giãn theo
}

// ---------------------------------------------------------------------------
// Bàn phím
// ---------------------------------------------------------------------------

bool MainWindow::OnKeyDown(UINT vk, bool alt) {
    if (!tabs_) return false;
    const bool ctrl = KeyDown(VK_CONTROL);
    const bool shift = KeyDown(VK_SHIFT);
    const TabState* tab = ActiveTab();
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(ActiveSide())];
    const long perLine = static_cast<long>(L.perLine);
    const long page = std::max(1L, static_cast<long>(L.visibleLines) - (L.rowMajor ? 1 : 0)) * perLine;

    // Vừa bấm vào văn bản xem trước: Ctrl+C / Ctrl+Insert / Ctrl+A / Esc thuộc về văn bản đó.
    if (previewFocus_ && previewText_ && previewLayout_ && !alt) {
        if (ctrl && (vk == 'C' || vk == VK_INSERT)) {
            CopyPreviewText(false);
            return true;
        }
        if (ctrl && vk == 'A') {
            previewSelAnchor_ = 0;
            previewSelCaret_ = static_cast<UINT32>(previewText_->text.size());
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
        if (vk == VK_ESCAPE) {
            previewSelAnchor_ = previewSelCaret_ = 0;
            previewFocus_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
        if (vk != VK_CONTROL && vk != VK_SHIFT) previewFocus_ = false;   // phím khác: về danh sách
    }

    // Panel đang hiện kết quả của ô tìm kiếm: phím điều hướng thuộc về kết quả (MainWindowSearch.cpp).
    if (!alt && ActivePaneSearch(ActiveSide()) && OnPaneSearchKey(ActiveSide(), vk, ctrl, shift, false)) return true;

    if (alt) {
        if (vk == 'P') {
            TogglePreview();
            return true;
        }
        if (vk == VK_RETURN) {   // giống Explorer: Properties của mục đang chọn (hoặc thư mục đang mở)
            if (tab) {
                const auto sel = CommandPaths(*tab);
                if (sel.size() == 1) ShowShellProperties(hwnd_, sel[0]);
                else if (sel.size() > 1) InvokeShellVerb(hwnd_, sel, L"properties");
                else if (!tab->currentPath.Empty()) ShowShellProperties(hwnd_, tab->currentPath);
            }
            return true;
        }
        if (vk == 'D') {   // giống Explorer: sửa ô địa chỉ
            BeginEditPath(ActiveSide());
            return true;
        }
        if (!tab) return false;
        switch (vk) {
        case VK_LEFT: tabs_->GoBack(tab->id); return true;
        case VK_RIGHT: tabs_->GoForward(tab->id); return true;
        case VK_UP: GoUp(*tab); return true;
        default: return false;   // Alt+F4... để Windows xử lý
        }
    }

    switch (vk) {
    case VK_UP: MoveFocus(L.rowMajor ? -perLine : -1, shift); return true;
    case VK_DOWN: MoveFocus(L.rowMajor ? perLine : 1, shift); return true;
    case VK_LEFT:
    case VK_RIGHT: {
        const long dir = vk == VK_LEFT ? -1 : 1;
        if (L.mode == ViewMode::Details) {
            if (dualPane_) ActivatePane(vk == VK_LEFT ? PaneSide::Left : PaneSide::Right);
        } else {
            MoveFocus(L.rowMajor ? dir : dir * perLine, shift);
        }
        return true;
    }
    case VK_PRIOR: MoveFocus(-page, shift); return true;
    case VK_NEXT: MoveFocus(page, shift); return true;
    case VK_HOME: MoveFocus(-0x7FFFFFFF, shift); return true;
    case VK_END: MoveFocus(0x7FFFFFFF, shift); return true;
    case VK_RETURN: OpenFocused(); return true;
    case VK_BACK: if (tab) GoUp(*tab); return true;
    case VK_BROWSER_BACK: if (tab) tabs_->GoBack(tab->id); return true;
    case VK_BROWSER_FORWARD: if (tab) tabs_->GoForward(tab->id); return true;
    case VK_TAB:
        if (ctrl) NextTab(shift ? -1 : 1);
        else if (dualPane_) ActivatePane(Other(ActiveSide()));
        return true;
    case VK_ESCAPE:
        // Đang chờ ổ chậm: Esc huỷ lần mở đó (giống nút Cancel), ở lại thư mục hiện tại.
        if (tab && tab->loadState == LoadState::Loading &&
            std::chrono::steady_clock::now() - tab->loadStartedAt >= std::chrono::milliseconds(mainwindow::kLoadingShowMs) &&
            tabs_->CancelLoad(tab->id))
            return true;
        typeAhead_.clear(); ClearCutMarks(); ClearSelection(); return true;
    case VK_F2: BeginRename(); return true;
    case VK_F3: ShowSearch(); return true;
    case VK_F4: BeginEditPath(ActiveSide()); return true;
    // Như Explorer: F5 làm mới. Copy sang panel kia chuyển sang Shift+F5.
    case VK_F5: if (shift && !ctrl) CopyOrMoveToOtherPane(false); else RefreshActive(); return true;
    case VK_F6: CopyOrMoveToOtherPane(true); return true;
    case VK_F7: BeginNewFolder(); return true;
    case VK_DELETE: DeleteSelected(shift); return true;
    default: break;
    }

    if (ctrl) {
        switch (vk) {
        case 'A': SelectAll(); return true;
        case 'B': ToggleSidebar(); return true;
        case 'C':
            if (shift && tab) {   // Copy as path (giống Explorer)
                std::wstring text;
                for (const Path& p : CommandPaths(*tab)) text += (text.empty() ? L"\"" : L"\r\n\"") + DisplayPath(p) + L"\"";
                if (!text.empty()) SetClipboardText(hwnd_, text);
            } else {
                ClipboardCopy(false);
            }
            return true;
        case 'X': ClipboardCopy(true); return true;
        case 'V': ClipboardPaste(); return true;
        case 'Z': if (!shift) Undo(); return !shift;
        case 'T': NewTab(ActiveSide(), tab ? tab->currentPath : env_.HomeDirectory(), true); return true;
        case 'W': CloseActiveTab(); return true;
        case 'R': RefreshActive(); return true;
        case 'H': ToggleHidden(); return true;
        case 'F': ShowQuickSearch(); return true;
        case 'E': ShowSearch(); return true;
        case 'L': BeginEditPath(ActiveSide()); return true;
        case 'N': if (shift) BeginNewFolder(); return true;
        case VK_OEM_5: ToggleDualPane(); return true;   // Ctrl + phím gạch chéo ngược
        case VK_OEM_COMMA: ShowSettings(); return true;
        // Ctrl+Shift+1..4: kiểu xem (giống Explorer: biểu tượng lớn, nhỏ, danh sách, chi tiết)
        case '1': if (shift) SetViewMode(ViewMode::LargeIcons); return shift;
        case '2': if (shift) SetViewMode(ViewMode::SmallIcons); return shift;
        case '3': if (shift) SetViewMode(ViewMode::List); return shift;
        case '4': if (shift) SetViewMode(ViewMode::Details); return shift;
        default: break;
        }
    }
    return false;
}

void MainWindow::OnChar(wchar_t ch) {
    if (!tabs_ || ch < 32 || KeyDown(VK_CONTROL)) return;
    const TabState* tab = ActiveTab();
    if (tab && ActivePaneSearch(*tab)) {   // đang xem kết quả: gõ tiếp vào ô tìm kiếm
        BeginPaneSearch(ActiveSide(), std::wstring(1, ch));
        return;
    }
    if (!tab || !tab->view.snapshot) return;

    // Gõ để nhảy tới tên bắt đầu bằng chuỗi vừa gõ (reset sau 1 giây).
    const ULONGLONG now = GetTickCount64();
    if (now - typeAheadTick_ > 1000) typeAhead_.clear();
    typeAheadTick_ = now;
    typeAhead_.push_back(static_cast<wchar_t>(std::towlower(ch)));

    Utf8 prefix = win32::Narrow(typeAhead_);
    FoldCaseUtf8(prefix);
    if (auto row = TypeAheadRow(tab->view, tab->selection, prefix, typeAhead_.size() == 1))
        SetFocusRow(ActiveSide(), *row, false);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Chọn / cuộn
// ---------------------------------------------------------------------------

D2D1_POINT_2F MainWindow::ToContent(const PaneLayout& L, float x, float y) const {
    const float scrolled = static_cast<float>(L.topLine) * (L.rowMajor ? L.itemH : L.itemW);
    return L.rowMajor ? D2D1::Point2F(x - L.itemsLeft, y - L.list.top + scrolled)
                      : D2D1::Point2F(x - L.itemsLeft + scrolled, y - L.list.top);
}

D2D1_POINT_2F MainWindow::FromContent(const PaneLayout& L, D2D1_POINT_2F c) const {
    const float scrolled = static_cast<float>(L.topLine) * (L.rowMajor ? L.itemH : L.itemW);
    return L.rowMajor ? D2D1::Point2F(c.x + L.itemsLeft, c.y + L.list.top - scrolled)
                      : D2D1::Point2F(c.x + L.itemsLeft - scrolled, c.y + L.list.top);
}

void MainWindow::UpdateMarquee() {
    if (!marquee_) return;
    const Marquee& m = *marquee_;
    const TabState* tab = ActiveTab(m.pane);
    if (!tab || !tab->view.snapshot) return;
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(m.pane)];
    const D2D1_POINT_2F cur = ToContent(L, m.mouse.x, m.mouse.y);
    const float x0 = std::min(m.start.x, cur.x), x1 = std::max(m.start.x, cur.x);
    const float y0 = std::min(m.start.y, cur.y), y1 = std::max(m.start.y, cur.y);

    // Lưới mục: "dòng" theo chiều cuộn, "vị trí" trong dòng (xem PaneLayout). Chỉ duyệt các ô giao với khung.
    std::vector<uint32_t> inside;   // theo thứ tự hiển thị
    const size_t rows = tab->view.RowCount();
    const float lineSize = L.rowMajor ? L.itemH : L.itemW, posSize = L.rowMajor ? L.itemW : L.itemH;
    const float l0 = L.rowMajor ? y0 : x0, l1 = L.rowMajor ? y1 : x1;
    const float p0 = L.rowMajor ? x0 : y0, p1 = L.rowMajor ? x1 : y1;
    const bool wholeLine = L.rowMajor && L.mode == ViewMode::Details && !L.drives;   // Chi tiết: cả hàng
    if (rows && L.lineCount && L.perLine && l1 >= 0 && lineSize > 0 && posSize > 0 &&
        (wholeLine || (p1 >= 0 && p0 < static_cast<float>(L.perLine) * posSize))) {
        const size_t la = static_cast<size_t>(std::max(0.0f, l0) / lineSize);
        const size_t lb = std::min(L.lineCount - 1, static_cast<size_t>(l1 / lineSize));
        size_t pa = 0, pb = L.perLine - 1;
        if (!wholeLine) {
            pa = static_cast<size_t>(std::max(0.0f, p0) / posSize);
            pb = std::min(L.perLine - 1, static_cast<size_t>(p1 / posSize));
        }
        for (size_t line = la; line <= lb; ++line)
            for (size_t pos = pa; pos <= pb; ++pos) {
                const size_t index = line * L.perLine + pos;
                if (index < rows) inside.push_back(tab->view.order[index]);
            }
    }

    Selection sel = ApplyMarquee(m.base, inside, m.toggle, tab->selection.focus);   // Ctrl: đảo trạng thái
    if (sel.entries != tab->selection.entries || sel.focus != tab->selection.focus)
        tabs_->SetSelection(tab->id, std::move(sel));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Kéo từ chỗ trống: khung chọn nhiều mục (Ctrl: đảo trạng thái, Shift: thêm vào vùng chọn).
// pressRow: bấm vào phần trống của một hàng — nhả chuột mà không kéo thì chọn hàng đó.
void MainWindow::StartMarquee(PaneSide pane, float x, float y, bool ctrl, bool shift, std::optional<size_t> pressRow) {
    const TabState* tab = ActiveTab(pane);
    if (!tab) return;
    Marquee m;
    m.pane = pane;
    m.start = ToContent(layout_[static_cast<int>(pane)], x, y);
    m.mouse = m.down = D2D1::Point2F(x, y);
    if (ctrl || shift) m.base = tab->selection.entries;
    m.toggle = ctrl;
    m.ctrl = ctrl;
    m.shift = shift;
    m.pressRow = pressRow;
    marquee_ = std::move(m);
    SetCapture(hwnd_);
}

// Điểm bấm có nằm trên "phần cầm được" của mục (icon + tên) không — như Explorer: ở đó bấm là chọn ngay và kéo
// là kéo-thả file; phần còn lại của hàng / ô là chỗ trống để kéo khung chọn.
bool MainWindow::OnItemLabel(PaneSide side, size_t index, float x) {
    const TabState* tab = ActiveTab(side);
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (!tab || L.drives || index >= tab->view.RowCount()) return true;
    float left, textLeft, right;
    switch (L.mode) {
    case ViewMode::Details:
        left = L.colLeft[kColName];
        textLeft = left + 26;
        right = L.colRight[kColName] - 6;
        break;
    case ViewMode::List:
    case ViewMode::SmallIcons: {
        const D2D1_RECT_F r = ItemRect(side, index);
        left = r.left;
        textLeft = r.left + 28;
        right = r.right - 6;
        break;
    }
    default:
        return true;   // biểu tượng lớn: cả ô là icon + tên
    }
    const float textW = renderer_.MeasureText(ItemLabel(*tab, tab->view.Row(index)), TextStyle::Normal);
    return x >= left && x < std::min(right, textLeft + textW + 6);
}

void MainWindow::EndMarquee() {
    marquee_.reset();
    KillTimer(hwnd_, kMarqueeTimer);
    if (GetCapture() == hwnd_) ReleaseCapture();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ActivatePane(PaneSide side) {
    if (!dualPane_ && side == PaneSide::Right) return;
    if (tabs_->State().activePane != side) tabs_->SetActivePane(side);
}

void MainWindow::SelectRow(PaneSide side, size_t row, bool ctrl, bool shift) {
    const TabState* tab = ActiveTab(side);
    if (!tab || row >= tab->view.RowCount()) return;
    if (shift) {
        SetFocusRow(side, row, true);
        return;
    }
    tabs_->SetSelection(tab->id, ctrl ? ToggleRow(tab->view, tab->selection, row) : SelectOnly(tab->view, row));
}

void MainWindow::SetFocusRow(PaneSide side, size_t row, bool extend) {
    const TabState* tab = ActiveTab(side);
    if (!tab || row >= tab->view.RowCount()) return;
    tabs_->SetSelection(tab->id, FocusRow(tab->view, tab->selection, row, extend));
    EnsureVisible(side, row);
}

void MainWindow::MoveFocus(long delta, bool extend) {
    const TabState* tab = ActiveTab();
    if (!tab) return;
    if (auto target = MoveTarget(tab->view, tab->selection, delta)) SetFocusRow(ActiveSide(), *target, extend);
}

void MainWindow::SelectAll() {
    const TabState* tab = ActiveTab();
    if (!tab) return;
    tabs_->SetSelection(tab->id, SelectAllRows(tab->view, tab->selection));
}

void MainWindow::ClearSelection() {
    const TabState* tab = ActiveTab();
    if (!tab || tab->selection.entries.empty()) return;
    tabs_->SetSelection(tab->id, ClearKeepFocus(tab->selection));
}

void MainWindow::ScrollTo(PaneSide side, long topLine) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const long maxTop = L.lineCount > L.visibleLines ? static_cast<long>(L.lineCount - L.visibleLines) : 0;
    tabs_->SetScrollTop(tab->id, static_cast<uint32_t>(std::clamp(topLine, 0L, maxTop)));
}

void MainWindow::EnsureVisible(PaneSide side, size_t row) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(side)];
    const size_t line = row / L.perLine;
    if (line < L.topLine) ScrollTo(side, static_cast<long>(line));
    else if (line >= L.topLine + L.visibleLines) ScrollTo(side, static_cast<long>(line + 1 - L.visibleLines));
}

