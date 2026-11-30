// MainWindow: kéo-thả file (OLE).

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
// Kéo-thả
// ---------------------------------------------------------------------------

void MainWindow::BeginDrag() {
    const DragCandidate c = *dragCandidate_;
    dragCandidate_.reset();
    const TabState* tab = ActiveTab(c.pane);
    if (!tab || IsThisPcTab(*tab)) return;   // không kéo ổ đĩa
    const std::vector<Path> paths = SelectedPaths(*tab);
    if (paths.empty()) return;
    edit_.Cancel();
    SetHover(Hit{});
    // Vòng lặp modal của OLE: chạy tới khi thả. Thả vào thư mục khác trong app → OnDrop tạo job;
    // thả ra Explorer → Explorer tự copy/di chuyển. App không tự xoá file nguồn dù kết quả là MOVE.
    DWORD effect = DROPEFFECT_NONE;
    StartFileDrag(hwnd_, paths, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
    dropHover_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::optional<MainWindow::DropDest> MainWindow::DropTargetAt(float x, float y) {
    ComputeLayout();
    const Hit hit = HitTest(x, y);
    auto paneDir = [&](PaneSide side) -> std::optional<DropDest> {
        const TabState* t = ActiveTab(side);
        if (!t || t->currentPath.Empty() || IsThisPcTab(*t)) return std::nullopt;
        return DropDest{t->currentPath, std::nullopt};
    };
    // Mục "Đã ghim": thả lên tiêu đề hoặc dòng gợi ý → ghim thư mục (thả lên một mục đã ghim vẫn là copy vào đó).
    const DropDest pinDest{Path(), Hit{HitKind::SidebarSection, PaneSide::Left, static_cast<size_t>(kSectionPinned), 0},
                           true};
    if (hit.kind == HitKind::SidebarSection && hit.index == static_cast<size_t>(kSectionPinned)) return pinDest;
    if (hit.kind == HitKind::None && showSidebar_)
        for (const auto& row : sidebarRows_)
            if (x >= row.rect.left && x < row.rect.right && y >= row.rect.top && y < row.rect.bottom &&
                sidebarItems_[row.item].kind == SidebarItem::Kind::Hint &&
                sidebarItems_[row.item].section == kSectionPinned)
                return pinDest;
    switch (hit.kind) {
    case HitKind::Item: {
        const TabState* t = ActiveTab(hit.pane);
        if (t && t->view.snapshot && hit.index < t->view.RowCount()) {
            const uint32_t entry = t->view.order[hit.index];
            if (t->view.snapshot->entries[entry].IsDirectory()) return DropDest{EntryPath(*t, entry), hit};
        }
        return paneDir(hit.pane);   // thả lên file: vào thư mục đang mở
    }
    case HitKind::SearchItem: {   // kết quả tìm kiếm: thả lên thư mục → vào thư mục đó; lên file → thư mục đang mở
        const TabState* t = ActiveTab(hit.pane);
        if (const PaneSearchState* st = t ? ActivePaneSearch(*t) : nullptr; st && hit.index < st->search->Order().size()) {
            const SearchHit& h = st->search->Hits()[st->search->Order()[hit.index]];
            if (IsFolderHit(h)) return DropDest{h.path, hit};
        }
        return paneDir(hit.pane);
    }
    case HitKind::SearchEmpty:
    case HitKind::SearchType:
    case HitKind::SearchDepth:
    case HitKind::SearchBox:
    case HitKind::ListEmpty:
    case HitKind::Pane:
    case HitKind::Header:
    case HitKind::HeaderDivider:
    case HitKind::ScrollBar:
    case HitKind::PathBar:
        return paneDir(hit.pane);
    case HitKind::Crumb: {
        const PaneLayout& L = layout_[static_cast<int>(hit.pane)];
        if (hit.index < L.crumbs.size()) return DropDest{L.crumbs[hit.index].path, hit};
        return std::nullopt;
    }
    case HitKind::Tab:
    case HitKind::TabClose: {
        const TabState* t = tabs_->FindTab(hit.id);
        if (!t || t->currentPath.Empty()) return std::nullopt;
        return DropDest{t->currentPath, Hit{HitKind::Tab, hit.pane, 0, hit.id}};
    }
    case HitKind::Sidebar:
    case HitKind::SidebarExpand: {
        const SidebarItem& item = sidebarItems_[hit.index];
        const bool folder = item.kind == SidebarItem::Kind::Place || item.kind == SidebarItem::Kind::Pinned ||
                            item.kind == SidebarItem::Kind::TreeFolder ||
                            (item.kind == SidebarItem::Kind::Drive && item.drive.ready) ||
                            (item.kind == SidebarItem::Kind::Location && item.location.connected) ||
                            (item.kind == SidebarItem::Kind::Recent && item.directory);
        if (!folder || item.path.Empty()) return std::nullopt;
        return DropDest{item.path, Hit{HitKind::Sidebar, hit.pane, hit.index, 0}};
    }
    default:
        return std::nullopt;   // toolbar, xem trước, thanh tiêu đề...
    }
}

// Quy tắc ở core/DropPolicy (giống Explorer; Alt chưa tạo shortcut). `dir` rỗng = thả vào "Đã ghim".
// Không kiểm tra "có thư mục không" ở đây: hàm này chạy mỗi lần chuột di chuyển trên UI thread, hỏi đĩa
// (ổ mạng) có thể treo; OnDrop lọc thư mục trên luồng nền, file bị bỏ qua.
DWORD MainWindow::ChooseDropEffect(const Path& dir, DWORD keys, DWORD allowed, const std::vector<Path>& paths) const {
    DropQuery q;
    q.ctrl = (keys & MK_CONTROL) != 0;
    q.shift = (keys & MK_SHIFT) != 0;
    q.alt = (keys & MK_ALT) != 0;
    q.allowed = static_cast<uint8_t>(((allowed & DROPEFFECT_COPY) ? static_cast<uint8_t>(DropEffect::Copy) : 0) |
                                     ((allowed & DROPEFFECT_MOVE) ? static_cast<uint8_t>(DropEffect::Move) : 0) |
                                     ((allowed & DROPEFFECT_LINK) ? static_cast<uint8_t>(DropEffect::Link) : 0));
    switch (DecideDropEffect(dir, paths, q, fs_)) {
    case DropEffect::Copy: return DROPEFFECT_COPY;
    case DropEffect::Move: return DROPEFFECT_MOVE;
    case DropEffect::Link: return DROPEFFECT_LINK;
    case DropEffect::None: break;
    }
    return DROPEFFECT_NONE;
}

DWORD MainWindow::OnDragOver(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths) {
    if (!tabs_) return DROPEFFECT_NONE;
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    const float x = static_cast<float>(p.x) / Scale(), y = static_cast<float>(p.y) / Scale();
    if (hover_.kind != HitKind::None) SetHover(Hit{});   // không nhận WM_MOUSEMOVE trong lúc kéo
    const auto dest = DropTargetAt(x, y);   // tính lại bố cục
    SpringLoad(HitTest(x, y));
    const DWORD effect = dest ? ChooseDropEffect(dest->dir, keys, allowed, paths) : DROPEFFECT_NONE;
    std::optional<Hit> highlight = dest && effect != DROPEFFECT_NONE ? dest->highlight : std::nullopt;
    if (!highlight && springHit_.kind != HitKind::None) highlight = springHit_;   // vẫn tô nút + / tiêu đề mục
    if (highlight != dropHover_) {
        dropHover_ = highlight;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    return effect;
}

// Nguồn kéo chưa cho biết đường dẫn (WinRAR / 7-Zip giải nén khi thả, file ảo, đính kèm mail): app chỉ xác
// định thư mục nhận và vẫn tô sáng / spring-load như thường; việc lấy nội dung do Shell làm (DragDrop.h).
std::optional<Path> MainWindow::ShellDropFolder(POINTL pt, bool drop) {
    if (!tabs_) return std::nullopt;
    if (drop) OnDragLeave();
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    const float x = static_cast<float>(p.x) / Scale(), y = static_cast<float>(p.y) / Scale();
    if (!drop && hover_.kind != HitKind::None) SetHover(Hit{});
    const auto dest = DropTargetAt(x, y);   // tính lại bố cục
    if (!drop) {
        SpringLoad(HitTest(x, y));
        std::optional<Hit> highlight = dest && !dest->pin ? dest->highlight : std::nullopt;
        if (!highlight && springHit_.kind != HitKind::None) highlight = springHit_;
        if (highlight != dropHover_) {
            dropHover_ = highlight;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    if (!dest || dest->pin || dest->dir.Empty() || win32::IsThisPc(dest->dir)) return std::nullopt;
    return dest->dir;
}

// OLE gọi DragOver liên tục (cả khi chuột đứng yên), nên đo thời gian ngay tại đây, không cần timer.
void MainWindow::SpringLoad(const Hit& hit) {
    constexpr ULONGLONG kDelay = 600;   // ms, gần với Explorer
    Hit target;
    switch (hit.kind) {
    case HitKind::Tab:
    case HitKind::TabClose: {
        const auto& pane = tabs_->State().Pane(hit.pane);
        const bool active = !pane.tabs.empty() && pane.tabs[pane.activeTab].id == hit.id;
        if (!active || ActiveSide() != hit.pane) target = Hit{HitKind::Tab, hit.pane, 0, hit.id};
        break;
    }
    case HitKind::NewTab:
        target = Hit{HitKind::NewTab, hit.pane};
        break;
    case HitKind::SidebarSection:
        if (sidebarCollapsed_ & (1u << hit.index)) target = hit;
        break;
    case HitKind::Sidebar:
    case HitKind::SidebarExpand:
        if (hit.index < sidebarItems_.size() && sidebarItems_[hit.index].section == kSectionComputer &&
            sidebarItems_[hit.index].expandable && !sidebarItems_[hit.index].expanded)
            target = Hit{HitKind::SidebarExpand, PaneSide::Left, hit.index, 0};
        break;
    default:
        break;
    }
    if (!(target == springHit_)) {
        springHit_ = target;
        springStart_ = GetTickCount64();
        springFired_ = false;
        return;
    }
    // Chỉ một lần cho mỗi lần dừng chuột; phải rời khỏi rồi quay lại mới kích hoạt tiếp.
    if (target.kind == HitKind::None || springFired_ || GetTickCount64() - springStart_ < kDelay) return;
    springFired_ = true;

    switch (target.kind) {
    case HitKind::Tab:
        tabs_->ActivateTab(target.id);
        ActivatePane(target.pane);
        break;
    case HitKind::NewTab: {
        const TabState* t = ActiveTab(target.pane);
        NewTab(target.pane, t ? t->currentPath : env_.HomeDirectory(), true);
        ActivatePane(target.pane);
        break;
    }
    case HitKind::SidebarSection:
        sidebarCollapsed_ &= ~(1u << target.index);
        break;
    case HitKind::SidebarExpand:
        ToggleSidebarNode(target.index);
        break;
    default:
        break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OnDragLeave() {
    springHit_ = Hit{};
    if (tabDropMark_) {
        tabDropMark_.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (dropHover_) {
        dropHover_.reset();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

DWORD MainWindow::OnDrop(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths) {
    if (!tabs_) return DROPEFFECT_NONE;
    OnDragLeave();
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    const auto dest = DropTargetAt(static_cast<float>(p.x) / Scale(), static_cast<float>(p.y) / Scale());
    if (!dest) return DROPEFFECT_NONE;
    const DWORD effect = ChooseDropEffect(dest->dir, keys, allowed, paths);
    if (dest->pin) {
        if (effect == DROPEFFECT_NONE) return effect;
        // Chỉ ghim thư mục; kiểm tra trên luồng nền (đường dẫn có thể ở ổ mạng).
        runner_->Post(paths.empty() ? std::string() : fs_.IoDomain(paths[0]), [this, paths] {
            std::vector<Path> folders;
            for (const Path& src : paths) {
                const DWORD a = GetFileAttributesW(win32::ToNativePath(src).c_str());
                if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) folders.push_back(src);
            }
            if (folders.empty()) return;
            host_.PostToUI([this, folders = std::move(folders)] {
                for (const Path& f : folders) PinFolder(f);
                sidebarCollapsed_ &= ~(1u << kSectionPinned);
                InvalidateRect(hwnd_, nullptr, FALSE);
            });
        });
        return effect;
    }
    // Xung đột tên đi qua hộp thoại xung đột của JobQueue.
    if (effect == DROPEFFECT_COPY) SubmitJob(JobType::Copy, paths, dest->dir);
    else if (effect == DROPEFFECT_MOVE) SubmitJob(JobType::Move, paths, dest->dir);
    return effect;
}

