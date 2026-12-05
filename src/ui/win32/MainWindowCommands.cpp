// MainWindow: lệnh (mở, copy/move, đổi tên, tạo thư mục, ô địa chỉ, tìm kiếm, bật/tắt), cây This PC, clipboard, hộp thoại.

#include "MainWindow.h"

#include <commctrl.h>
#include <dbt.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <unordered_set>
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
// Lệnh
// ---------------------------------------------------------------------------

void MainWindow::NavigateActive(const Path& path) {
    if (path.Empty()) return;
    const TabState* tab = ActiveTab();
    if (tab) tabs_->Navigate(tab->id, path);
    else NewTab(ActiveSide(), path, true);
}

void MainWindow::OpenRow(PaneSide side, size_t row, bool inNewTab) {
    const TabState* tab = ActiveTab(side);
    if (!tab || row >= tab->view.RowCount()) return;
    const uint32_t entry = tab->view.order[row];
    const FileEntry& e = tab->view.snapshot->entries[entry];
    const Path path = EntryPath(*tab, entry);
    if (e.IsDirectory()) {
        if (inNewTab) OpenTab(side, path, false);
        else tabs_->Navigate(tab->id, path);
        return;
    }
    if (inNewTab) return;
    OpenWithShell(path);
}

void MainWindow::OpenWithShell(const Path& path) {
    RecordFileUse(path);
    // Mở bằng ứng dụng mặc định trên luồng nền (Shell có thể chậm với file trên mạng).
    HWND owner = hwnd_;
    runner_->Post(fs_.IoDomain(path), [path, owner] {
        const std::wstring file = win32::ToShellPath(path);
        const std::wstring dir = path.Parent() ? win32::ToShellPath(*path.Parent()) : std::wstring();
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOASYNC | SEE_MASK_INVOKEIDLIST;
        info.hwnd = owner;
        info.lpFile = file.c_str();
        info.lpDirectory = dir.empty() ? nullptr : dir.c_str();
        info.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&info);
    });
}

void MainWindow::OpenFocused() {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->selection.focus) return;
    if (auto row = RowOfEntry(*tab, *tab->selection.focus)) OpenRow(ActiveSide(), *row);
}

void MainWindow::CopyOrMoveToOtherPane(bool move) {
    // Một panel: Shift+F5 / F6 mở panel thứ hai để người dùng chọn nơi đến.
    if (!dualPane_) {
        ToggleDualPane();
        return;
    }
    const TabState* src = ActiveTab();
    const TabState* dst = ActiveTab(Other(ActiveSide()));
    if (!src || !dst || dst->currentPath.Empty() || IsThisPcTab(*dst)) return;
    const bool searching = ActivePaneSearch(*src) != nullptr;   // nguồn là kết quả tìm kiếm đang chọn
    if (IsThisPcTab(*src) && !searching) return;
    std::vector<Path> sources = CommandPaths(*src);
    if (sources.empty()) return;
    if (move && dst->currentPath == src->currentPath) return;

    const std::wstring what = sources.size() == 1 ? L"\"" + TabTitle(sources[0]) + L"\""
                                                  : std::to_wstring(sources.size()) + L" items";
    const std::wstring verb = move ? L"Move" : L"Copy";
    if (!Confirm(verb + L" " + what, L"To: " + DisplayPath(dst->currentPath), verb)) return;
    if (move && searching)
        if (PaneSearchState* st = ActivePaneSearch(*src)) st->search->Remove(sources[0]);   // không còn ở chỗ cũ
    SubmitJob(move ? JobType::Move : JobType::Copy, std::move(sources), dst->currentPath);
}

void MainWindow::DeleteSelected(bool permanent) {
    const TabState* tab = ActiveTab();
    if (!tab) return;
    if (PaneSearchState* st = ActivePaneSearch(*tab)) {   // kết quả tìm kiếm đang chọn
        const auto path = SearchSelectedPath(*tab);
        if (!path) return;
        const TabId id = tab->id;
        if (!DeletePaths({*path}, permanent)) return;
        // Hỏi xong (cửa sổ chạy vòng lặp modal): tab / truy vấn có thể đã khác, tra lại.
        if (const TabState* t = ActiveTab(); t && t->id == id)
            if ((st = ActivePaneSearch(*t)) != nullptr) st->search->Remove(*path);
        return;
    }
    if (IsThisPcTab(*tab)) return;   // không bao giờ xoá cả ổ đĩa
    DeletePaths(SelectedPaths(*tab), permanent);
}

bool MainWindow::DeletePaths(std::vector<Path> sources, bool permanent) {
    if (sources.empty()) return false;
    const std::wstring what = sources.size() == 1 ? L"\"" + TabTitle(sources[0]) + L"\""
                                                  : std::to_wstring(sources.size()) + L" items";
    if (permanent) {
        if (!Confirm(L"Permanently delete " + what + L"?", L"This cannot be undone. The items will not go to the Recycle Bin.",
                     L"Delete permanently"))
            return false;
    } else if (confirmTrash_) {
        if (!Confirm(L"Move " + what + L" to the Recycle Bin?",
                     L"You can restore it from the Recycle Bin. Turn this question off in Settings.", L"Delete"))
            return false;
    }
    SubmitJob(permanent ? JobType::Delete : JobType::Trash, std::move(sources), Path());
    return true;
}

void MainWindow::SubmitJob(JobType type, std::vector<Path> sources, Path target) {
    if (windowsFileDialogs_ && shellOps_) {   // hộp thoại của Windows (Cài đặt)
        shellOps_->Start(type, std::move(sources), std::move(target));
        UpdateShutdownBlock();
        return;
    }
    if (!app_) return;
    JobTitleParts title = JobTitle(type, sources, target);
    const JobId id = type == JobType::Copy || type == JobType::Move
                         ? app_->CopyOrMove(std::move(sources), target, type == JobType::Move)
                         : app_->Remove(std::move(sources), type == JobType::Delete);
    if (id == 0) return;   // không có gì để làm (ví dụ: di chuyển vào đúng thư mục đang chứa)
    jobTitles_[id] = std::move(title);
    UpdateShutdownBlock();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Ctrl+Z: hoàn tác thao tác gần nhất của cửa sổ này (AppController::Undo). Lịch sử trống: không làm gì, như Explorer.
// Thao tác chạy bằng hộp thoại của Windows (Cài đặt) nằm trong lịch sử hoàn tác của File Explorer, không ở đây.
void MainWindow::Undo() {
    if (!app_) return;
    const TabState* tab = ActiveTab();
    if (app_->Undo(tab ? tab->id : TabId{})) InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::BeginRename() {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->selection.focus) return;
    auto row = RowOfEntry(*tab, *tab->selection.focus);
    if (!row) return;
    const PaneSide side = ActiveSide();
    EnsureVisible(side, *row);
    ComputeLayout();
    const RECT px = ToPx(NameRect(side, *row));

    const uint32_t entry = *tab->selection.focus;
    const FileEntry& e = tab->view.snapshot->entries[entry];
    if (IsThisPcTab(*tab)) {   // đổi nhãn ổ đĩa qua Shell (Windows tự hỏi quyền quản trị nếu cần)
        const Path drive = EntryPath(*tab, entry);
        const DriveInfo* d = DriveFor(drive);
        std::wstring label = d ? win32::Widen(d->displayName) : L"";
        if (const size_t paren = label.rfind(L" ("); paren != std::wstring::npos) label.resize(paren);
        RenameViaShell(drive, label, px);
        return;
    }
    const std::wstring name = win32::Widen(tab->view.snapshot->Name(e));
    const int selEnd = static_cast<int>(StemSelectionEnd(name, e.IsDirectory()).size());
    const Path path = EntryPath(*tab, entry);
    const TabId id = tab->id;

    edit_.Show(hwnd_, px, name, 0, selEnd, editFont_, [this, path, name, id](const std::wstring& text) {
        if (text.empty() || text == name) return;
        std::wstring error;
        const std::wstring clean = CleanFileName(text, error);
        if (clean.empty()) {
            ShowError(L"Couldn't rename", error);
            return;
        }
        if (clean == name) return;
        if (!app_) return;
        app_->Rename(id, path, win32::Narrow(clean), [this](const Result<void>& r) {
            if (!r) ShowError(L"Couldn't rename", ErrorText(r.Error()));
        });
    });
}

void MainWindow::BeginNewFolder() {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty() || IsThisPcTab(*tab)) return;
    const PaneSide side = ActiveSide();
    ComputeLayout();
    const PaneLayout& L = layout_[static_cast<int>(side)];

    // Tên mặc định chưa có trong thư mục.
    std::wstring name = L"New folder";
    if (tab->view.snapshot) {
        auto exists = [&](const std::wstring& n) {
            const Utf8 u = win32::Narrow(n);
            for (const auto& e : tab->view.snapshot->entries)
                if (tab->view.snapshot->Name(e) == u) return true;
            return false;
        };
        for (int i = 2; exists(name); ++i) name = L"New folder (" + std::to_wstring(i) + L")";
    }
    const RECT px = ToPx(D2D1::RectF(L.list.left + 28, L.list.top + 1, std::min(L.list.left + 380, L.itemsRight),
                                     L.list.top + 27));
    const Path dir = tab->currentPath;
    const TabId id = tab->id;

    edit_.Show(hwnd_, px, name, 0, -1, editFont_, [this, dir, id](const std::wstring& text) {
        if (text.empty()) return;
        std::wstring error;
        const std::wstring clean = CleanFileName(text, error);
        if (clean.empty()) {
            ShowError(L"Couldn't create the folder", error);
            return;
        }
        if (!app_) return;
        app_->CreateFolder(id, dir, win32::Narrow(clean), [this](const Result<void>& r) {
            if (!r) ShowError(L"Couldn't create the folder", ErrorText(r.Error()));
        });
    });
}

void MainWindow::BeginEditPath(PaneSide side) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    ComputeLayout();
    const PaneLayout& pane = layout_[static_cast<int>(side)];
    const D2D1_RECT_F box = pane.pathBox;
    // Nút Làm mới nằm trong ô: ô sửa dừng trước nút.
    const float boxRight = pane.navRefresh.right > pane.navRefresh.left ? pane.navRefresh.left : box.right;
    const RECT px = ToPx(D2D1::RectF(box.left + 4, box.top + 3, std::max(box.left + 24, boxRight - 4), box.bottom - 3));
    const TabId id = tab->id;
    edit_.Show(hwnd_, px, DisplayPath(tab->currentPath), 0, -1, editFont_, [this, id](const std::wstring& text) {
        const Path p = ParseUserPath(text);
        if (!p.Empty()) tabs_->Navigate(id, p);
    });
}

// Nút › sau một đoạn địa chỉ: menu các thư mục con. Liệt kê trên luồng nền rồi mới hiện menu.
void MainWindow::ShowCrumbChildrenMenu(PaneSide side, size_t crumb) {
    const TabState* tab = ActiveTab(side);
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (!tab || crumb >= L.crumbs.size()) return;
    const Path dir = L.crumbs[crumb].path;
    const Path current = tab->currentPath;
    const TabId id = tab->id;
    Utf8 onPath = crumb + 1 < L.crumbs.size() ? Utf8(L.crumbs[crumb + 1].path.FileName()) : Utf8();
    if (win32::IsThisPc(dir) && crumb + 1 < L.crumbs.size()) onPath = L.crumbs[crumb + 1].path.Str().substr(0, 2);
    const bool showHidden = showHidden_;
    const Hit request{HitKind::CrumbChevron, side, crumb, 0};
    crumbMenuOpen_ = request;
    InvalidateRect(hwnd_, nullptr, FALSE);

    runner_->Post(fs_.IoDomain(dir), [this, dir, current, id, onPath, showHidden, request] {
        std::vector<Utf8> names;
        auto listing = fs_.Enumerate(dir, CancellationToken{});
        if (listing) {
            FilterSpec filter;
            filter.showHidden = showHidden;
            for (uint32_t i : BuildOrder(*listing, SortSpec{}, filter)) {
                const FileEntry& e = listing->entries[i];
                if (e.IsDirectory()) names.emplace_back(listing->Name(e));
            }
        }
        host_.PostToUI([this, dir, current, id, onPath, request, names = std::move(names)] {
            if (!(crumbMenuOpen_ == request)) return;   // đã bấm chỗ khác
            const TabState* t = tabs_ ? tabs_->FindTab(id) : nullptr;
            const TabState* active = ActiveTab(request.pane);
            if (!t || !active || active->id != id || !(t->currentPath == current)) {
                crumbMenuOpen_.reset();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return;
            }
            ComputeLayout();
            const PaneLayout& L = layout_[static_cast<int>(request.pane)];
            const D2D1_RECT_F anchor = request.index < L.crumbs.size() ? L.crumbs[request.index].chevron : L.pathBox;

            HMENU menu = CreatePopupMenu();
            const size_t shown = std::min(names.size(), kCrumbMenuMax);
            for (size_t i = 0; i < shown; ++i) {
                const std::wstring label = MenuText(win32::IsThisPc(dir) ? FolderLabel(win32::ChildPath(dir, names[i]))
                                                                         : win32::Widen(names[i]));
                const UINT flags = MF_STRING | (!onPath.empty() && names[i] == onPath ? MF_DEFAULT : 0);
                AppendMenuW(menu, flags, static_cast<UINT>(i + 1), label.c_str());
            }
            if (names.empty())
                AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"(No subfolders)");
            else if (names.size() > shown)
                AppendMenuW(menu, MF_STRING | MF_GRAYED, 0,
                            (L"… " + std::to_wstring(names.size() - shown) + L" more folders").c_str());
            const POINT pt = ToScreen(anchor.left, anchor.bottom + 2);
            const UINT cmd = static_cast<UINT>(
                TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, hwnd_, nullptr));
            DestroyMenu(menu);
            crumbMenuOpen_.reset();
            InvalidateRect(hwnd_, nullptr, FALSE);
            if (cmd >= 1 && cmd <= shown && tabs_->FindTab(id)) tabs_->Navigate(id, win32::ChildPath(dir, names[cmd - 1]));
        });
    });
}

// Nút «: các đoạn đầu bị ẩn, thư mục cha gần nhất ở trên cùng (giống Explorer).
void MainWindow::ShowCrumbOverflowMenu(PaneSide side) {
    const TabState* tab = ActiveTab(side);
    const PaneLayout& L = layout_[static_cast<int>(side)];
    if (!tab || L.hiddenCrumbs.empty()) return;
    const std::vector<PaneLayout::Crumb> hidden = L.hiddenCrumbs;
    const TabId id = tab->id;
    HMENU menu = CreatePopupMenu();
    for (size_t i = hidden.size(); i-- > 0;)
        AppendMenuW(menu, MF_STRING, static_cast<UINT>(i + 1), MenuText(hidden[i].label).c_str());
    const POINT pt = ToScreen(L.crumbOverflow.left, L.crumbOverflow.bottom + 2);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= hidden.size() && tabs_->FindTab(id)) tabs_->Navigate(id, hidden[cmd - 1].path);
}

void MainWindow::ShowPathMenu(PaneSide side, POINT screen) {
    const TabState* tab = ActiveTab(side);
    if (!tab || tab->currentPath.Empty()) return;
    enum : UINT { kCopy = 1, kEdit };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCopy, L"Copy address");
    AppendMenuW(menu, MF_STRING, kEdit, L"Edit address\tAlt+D");
    const Path path = tab->currentPath;
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd == kCopy) SetClipboardText(hwnd_, DisplayPath(path));
    else if (cmd == kEdit) BeginEditPath(side);
}


void MainWindow::ShowSearch(const std::wstring* name) {
    edit_.Cancel();
    SearchWindow::Callbacks cb;
    cb.openFile = [this](const Path& p) { OpenWithShell(p); };
    cb.openFolderInNewTab = [this](const Path& p) { OpenTab(ActiveSide(), p, true); };
    cb.revealInNewTab = [this](const Path& p) {
        const auto parent = p.Parent();
        if (!parent) return;
        const TabId id = OpenTab(ActiveSide(), *parent, true);
        ExpectSelection(id, Utf8(p.FileName()), *parent);
    };
    cb.thisPcRoots = [this] { return SearchableDriveRoots(); };
    search_.SetCallbacks(std::move(cb));
    const TabState* tab = ActiveTab();
    search_.Show(hwnd_, tab && !tab->currentPath.Empty() ? tab->currentPath : env_.HomeDirectory(), name);
}

void MainWindow::ShowQuickSearch() {
    edit_.Cancel();
    QuickSearch::Callbacks cb;
    cb.usedItems = [this] {
        // File: usage.txt theo frecency. Thư mục: số lần mở trong folders.txt (chỉ hiện khi gõ chữ).
        // Sau cùng: mục Gần đây của Windows (lọc theo Cài đặt như sidebar, nhưng không giới hạn số mục).
        std::vector<QuickSearch::UsedItem> out;
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const FileUsage usage = LoadFileUsage(UsageFile(), FolderKeyFn());
        for (const FileUse* f : RankByFrecency(usage, now, FileUsage::kMaxItems))
            out.push_back({f->path, false, FrecencyScore(*f, now), f->opens});
        std::vector<QuickSearch::UsedItem> folders;
        for (const FolderPref& p : folderPrefs_.items)
            if (p.opens > 0 && !p.path.Empty() && !win32::IsThisPc(p.path) && !p.path.IsRoot())
                folders.push_back({p.path, true, static_cast<double>(p.opens) * 30.0, p.opens});
        std::stable_sort(folders.begin(), folders.end(),
                         [](const auto& a, const auto& b) { return a.weight > b.weight; });
        out.insert(out.end(), folders.begin(), folders.end());
        std::unordered_set<Utf8> seen;
        for (const auto& u : out) seen.insert(fs_.PathKey(u.path));
        RecentRules rules = RecentFilterRules();
        rules.maxCount = recentAll_.size();
        const std::vector<KnownPlace> recent = FilterRecent(recentAll_, rules, fs_);
        for (size_t i = 0; i < recent.size(); ++i) {
            if (!seen.insert(fs_.PathKey(recent[i].path)).second) continue;
            // Trọng số nhỏ, giảm dần theo thứ tự của Windows (mới nhất trước): xếp sau mục hay dùng cùng điểm khớp.
            const double weight = 1.0 - static_cast<double>(i) / static_cast<double>(recent.size() + 1);
            out.push_back({recent[i].path, recent[i].directory, weight, 0});
        }
        return out;
    };
    cb.openFile = [this](const Path& p) { OpenWithShell(p); };
    cb.openFolder = [this](const Path& p) { NavigateActive(p); };
    cb.reveal = [this](const Path& p) {
        const auto parent = p.Parent();
        if (!parent) return;
        NavigateActive(*parent);
        if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(p.FileName()), *parent);
    };
    cb.forget = [this](const Path& p) { ForgetFileUse(p); };
    cb.advancedSearch = [this](const std::wstring& q) { ShowSearch(&q); };
    quick_.SetCallbacks(std::move(cb));
    quick_.Show(hwnd_, theme_);
}

std::vector<Path> MainWindow::SearchableDriveRoots() const {   // This PC: các ổ sẵn sàng, bỏ ổ mạng (chậm)
    std::vector<Path> roots;
    for (const DriveInfo& d : drives_)
        if (d.ready && d.kind != VolumeKind::Network) roots.push_back(d.root);
    return roots;
}

Path MainWindow::UsageFile() const { return env_.UserDataDirectory().Join("usage.txt"); }

void MainWindow::RecordFileUse(const Path& file) {
    if (file.Empty() || win32::IsThisPc(file)) return;
    const Path dir = env_.UserDataDirectory();
    if (dir.Empty()) return;
    (void)fs_.MakeDirectory(dir);
    const Utf8 key = fs_.PathKey(file);
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    UpdateFileUsage(UsageFile(), FolderKeyFn(), [&](FileUsage& u) {
        u.NoteOpen(file, key, now);
        u.Prune(now);
    });
}

void MainWindow::ForgetFileUse(const Path& file) {
    const Utf8 key = fs_.PathKey(file);
    UpdateFileUsage(UsageFile(), FolderKeyFn(), [&](FileUsage& u) { u.Remove(key); });
}

void MainWindow::ShowSettings(int page) {
    edit_.Cancel();
    SettingsValues values;
    values.confirmTrash = confirmTrash_;
    values.windowsFileDialogs = windowsFileDialogs_;
    auto shown = [&](int c) { return std::find(columns_.begin(), columns_.end(), c) != columns_.end(); };
    values.showTypeColumn = shown(kColType);
    values.showSizeColumn = shown(kColSize);
    values.showModifiedColumn = shown(kColModified);
    for (const Utf8& p : recentIgnorePaths_) values.recentIgnorePaths += win32::Widen(p) + L"\r\n";
    values.recentIgnoreTypes = win32::Widen(recentIgnoreTypes_);
    values.recentShow = recentShow_;
    values.recentCount = recentCount_;
    values.compactMenu = useCompactMenu_;
    values.contextMenuItems = contextMenuItems_;
    values.workspacesEnabled = workspacesEnabled_;
    values.workspaceMaxTabs = workspaceMaxTabs_;
    ReloadWorkspaces();
    for (const Workspace& w : workspaces_.items)
        values.workspaces.push_back({w.id, win32::Widen(w.name), w.tabs.size(), w.enabled});
    values.nextWorkspaceId = workspaces_.nextId;
    values.jumpListSources = jumpListSources_;
    for (const Path& p : jumpShortcuts_) values.jumpShortcuts.push_back(DisplayPath(p));
    ShowSettingsDialog(hwnd_, values, page);
    ApplySettings(values);
    SaveSessionNow();   // cột đang hiện: bố cục riêng của cửa sổ này
    EditShared([this](SharedSettings& s) { StoreSettingsFields(s); });
}

void MainWindow::BroadcastSettingsChanged() { ::BroadcastSettingsChanged(hwnd_, kClassName); }

void MainWindow::NextTab(int direction) {
    const PaneState& pane = tabs_->State().Pane(ActiveSide());
    if (pane.tabs.size() < 2) return;
    const size_t n = pane.tabs.size();
    const size_t next = (pane.activeTab + n + static_cast<size_t>(direction + static_cast<int>(n))) % n;
    tabs_->ActivateTab(pane.tabs[next].id);
}

void MainWindow::ToggleHidden() {
    showHidden_ = !showHidden_;
    std::vector<std::pair<TabId, FilterSpec>> updates;
    for (int s = 0; s < 2; ++s)
        for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs) {
            FilterSpec f = t.filter;
            f.showHidden = showHidden_;
            updates.emplace_back(t.id, f);
        }
    for (auto& [id, f] : updates) tabs_->SetFilter(id, f);
    RefreshTree();   // thư mục ẩn trong cây This PC
    RestartPaneSearches();   // ô tìm kiếm cũng theo cài đặt file ẩn
}

void MainWindow::ToggleExtensions() {
    showExtensions_ = !showExtensions_;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::TogglePreview() {
    showPreview_ = !showPreview_;
    edit_.Cancel();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SetViewMode(ViewMode mode) {
    if (mode == viewMode_) return;
    edit_.Cancel();
    viewMode_ = mode;
    // Đơn vị cuộn đổi (hàng ↔ cột / số mục mỗi hàng): giữ mục đang focus trong tầm nhìn.
    for (int s = 0; s < 2; ++s) {
        const PaneSide side = static_cast<PaneSide>(s);
        const TabState* tab = ActiveTab(side);
        if (!tab) continue;
        tabs_->SetScrollTop(tab->id, 0);
        if (tab->selection.focus)
            if (auto row = RowOfEntry(*tab, *tab->selection.focus)) EnsureVisible(side, *row);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::AutoFitColumn(int column) {
    if (column == kColType) {   // loại: vừa với tên loại dài nhất đang hiện
        float widest = 0;
        for (int s = 0; s < 2; ++s) {
            const TabState* tab = layout_[s].visible ? ActiveTab(static_cast<PaneSide>(s)) : nullptr;
            if (!tab || !tab->view.snapshot) continue;
            const size_t n = std::min<size_t>(tab->view.RowCount(), 3000);
            for (size_t i = 0; i < n; ++i)
                widest = std::max(widest, renderer_.MeasureText(TypeName(*tab, tab->view.Row(i)), TextStyle::Small));
        }
        colWidth_[column] = std::max(MinColumnWidth(column), widest > 0 ? widest + 24 : 140.0f);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (column != kColName) {   // kích thước / ngày: về độ rộng mặc định
        colWidth_[column] = column == kColSize ? 96.0f : 150.0f;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    // Cột tên: vừa với tên dài nhất (đo tối đa 3000 mục để nhanh).
    float widest = 0;
    for (int s = 0; s < 2; ++s) {
        const TabState* tab = layout_[s].visible ? ActiveTab(static_cast<PaneSide>(s)) : nullptr;
        if (!tab || !tab->view.snapshot) continue;
        const size_t n = std::min<size_t>(tab->view.RowCount(), 3000);
        for (size_t i = 0; i < n; ++i) {
            const FileEntry& e = tab->view.Row(i);
            widest = std::max(widest, renderer_.MeasureText(DisplayName(tab->view.snapshot->Name(e), e.IsDirectory()),
                                                            TextStyle::Normal));
        }
    }
    if (widest > 0) colWidth_[kColName] = std::max(MinColumnWidth(kColName), widest + 40);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::RunTool(ToolCommand command, const D2D1_RECT_F& buttonRect) {
    switch (command) {
    case ToolCommand::NewFolder: BeginNewFolder(); break;
    case ToolCommand::Cut: ClipboardCopy(true); break;
    case ToolCommand::Copy: ClipboardCopy(false); break;
    case ToolCommand::Paste: ClipboardPaste(); break;
    case ToolCommand::Rename: BeginRename(); break;
    case ToolCommand::Delete: DeleteSelected(KeyDown(VK_SHIFT)); break;
    case ToolCommand::View: ShowViewMenu(ToScreen(buttonRect.left, buttonRect.bottom + 2)); break;
    case ToolCommand::Extensions: ToggleExtensions(); break;
    case ToolCommand::Hidden: ToggleHidden(); break;
    case ToolCommand::Preview: TogglePreview(); break;
    case ToolCommand::Settings: ShowSettings(); break;
    case ToolCommand::Search: ShowSearch(); break;
    }
}

void MainWindow::ToggleDualPane() {
    edit_.Cancel();
    dualPane_ = !dualPane_;
    if (dualPane_) {
        // Lần đầu mở panel thứ hai: mở cùng thư mục với panel chính.
        if (tabs_->State().Pane(PaneSide::Right).tabs.empty()) {
            const TabState* left = ActiveTab(PaneSide::Left);
            NewTab(PaneSide::Right, left ? left->currentPath : env_.HomeDirectory(), true);
        }
        tabs_->SetActivePane(PaneSide::Right);
    } else {
        tabs_->SetActivePane(PaneSide::Left);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ToggleSidebar() {
    showSidebar_ = !showSidebar_;
    edit_.Cancel();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::PinFolder(const Path& path) {
    if (path.Empty()) return;
    EditShared([&](SharedSettings& s) {
        if (std::find(s.pinned.begin(), s.pinned.end(), path) == s.pinned.end()) s.pinned.push_back(path);
    });
}

void MainWindow::UnpinFolder(const Path& path) {
    EditShared([&](SharedSettings& s) {
        s.pinned.erase(std::remove(s.pinned.begin(), s.pinned.end(), path), s.pinned.end());
    });
}

// ---------------------------------------------------------------------------
// Cây This PC ở sidebar
// ---------------------------------------------------------------------------

// Khoá so sánh không phân biệt hoa thường (ASCII), bỏ '/' cuối (trừ gốc ổ "C:/").
Utf8 MainWindow::TreeKey(const Path& p) {
    Utf8 k = p.Str();
    while (k.size() > 3 && k.back() == '/') k.pop_back();
    for (char& c : k)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return k;
}

void MainWindow::ToggleSidebarNode(size_t index) {
    if (index >= sidebarItems_.size()) return;
    const SidebarItem item = sidebarItems_[index];
    if (item.kind == SidebarItem::Kind::ThisPc) {
        sidebarCollapsed_ ^= 1u << kSectionComputer;
    } else if (item.expandable && !item.path.Empty()) {
        const Utf8 key = TreeKey(item.path);
        if (treeExpanded_.erase(key) == 0) {
            treeExpanded_[key] = item.path;
            if (!treeChildren_.count(key)) LoadTreeChildren(item.path);
        }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Liệt kê thư mục con của `dir` trên luồng nền (theo cài đặt hiện file ẩn), rồi vẽ lại cây.
void MainWindow::LoadTreeChildren(const Path& dir) {
    const Utf8 key = TreeKey(dir);
    if (treeLoading_.count(key)) return;
    treeLoading_[key] = true;
    const bool showHidden = showHidden_;
    runner_->Post(fs_.IoDomain(dir), [this, dir, key, showHidden] {
        std::vector<Path> children;
        auto listing = fs_.Enumerate(dir, CancellationToken{});
        if (listing) {
            FilterSpec filter;
            filter.showHidden = showHidden;
            for (uint32_t i : BuildOrder(*listing, SortSpec{}, filter)) {
                const FileEntry& e = listing->entries[i];
                if (e.IsDirectory()) children.push_back(win32::ChildPath(dir, listing->Name(e)));
            }
        }
        host_.PostToUI([this, key, children = std::move(children)]() mutable {
            treeLoading_.erase(key);
            treeChildren_[key] = std::move(children);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

// Làm mới mọi nút đang mở (F5, cắm/rút USB, đổi tên, bật/tắt file ẩn). Danh sách cũ giữ nguyên tới khi có mới.
void MainWindow::RefreshTree() {
    for (const auto& [key, path] : treeExpanded_) LoadTreeChildren(path);
    // Nút đã đóng: bỏ cache để lần mở sau liệt kê lại.
    for (auto it = treeChildren_.begin(); it != treeChildren_.end();)
        it = treeExpanded_.count(it->first) ? std::next(it) : treeChildren_.erase(it);
}

void MainWindow::ReloadPlaces() {
    RefreshTree();
    // Shell và ổ mạng/CD có thể chậm: lấy trên luồng nền. Danh sách ổ và Quick access ở hai vùng riêng, để Shell
    // chậm (Quick access ghim thư mục trên share chết) không giữ danh sách ổ lại.
    runner_->Post(kPlacesDomain, [this] {
        // "Truy cập nhanh" = Quick access của Explorer (ghim / bỏ ghim ở đâu cũng thấy ở cả hai);
        // không đọc được thì dùng các thư mục quen thuộc.
        auto places = env_.QuickAccess(30);
        if (places.empty()) places = env_.KnownPlaces();
        auto recent = env_.RecentItems(200);   // lấy dư để còn đủ mục sau khi lọc (ApplyRecentFilter)
        host_.PostToUI([this, places = std::move(places), recent = std::move(recent)]() mutable {
            places_ = std::move(places);
            recentAll_ = std::move(recent);
            ApplyRecentFilter();
            UpdateJumpListNow();   // Quick access có thể đã đổi (chỉ dựng lại khi nội dung khác)
        });
    });
    runner_->Post(kDrivesDomain, [this] {
        auto drives = env_.Drives();         // không chạm ổ mạng
        auto locations = env_.Locations();   // thư mục đồng bộ cloud / điện thoại, ổ mạng chưa nối lại
        host_.PostToUI([this, drives = std::move(drives), locations = std::move(locations)]() mutable {
            // Giữ dung lượng đã biết của ổ mạng tới khi có số mới (thanh dung lượng không nháy mỗi 30 giây).
            for (DriveInfo& d : drives)
                for (const DriveInfo& old : drives_)
                    if (d.spacePending && SamePathCI(old.root.Str(), d.root.Str())) {
                        d.ready = old.ready;
                        d.totalBytes = old.totalBytes;
                        d.freeBytes = old.freeBytes;
                    }
            drives_ = std::move(drives);
            locations_ = std::move(locations);
            for (const DriveInfo& d : drives_)
                if (d.spacePending) QueryDriveSpace(d.root);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

void MainWindow::ReconnectAndOpen(const Path& root) {
    if (root.Str().size() < 2 || root.Str()[1] != ':') return;
    const wchar_t letter = static_cast<wchar_t>(towupper(static_cast<wchar_t>(root.Str()[0])));
    if (!reconnecting_.insert(letter).second) return;   // đang nối: bấm lặp không mở thêm hộp thoại
    HWND owner = hwnd_;
    // Có thể chờ server (và hộp thoại mật khẩu): chạy trên vùng của chính ổ đó.
    runner_->Post(fs_.IoDomain(root), [this, owner, letter, root] {
        const DWORD err = Win32Environment::ReconnectNetworkDrive(owner, letter);
        host_.PostToUI([this, letter, root, err] {
            reconnecting_.erase(letter);
            if (err == NO_ERROR) {
                ReloadPlaces();
                NavigateActive(root);
            } else if (err != ERROR_CANCELLED) {
                ShowError(L"Couldn't reconnect " + std::wstring(1, letter) + L":", ErrorText(win32::MakeError(err, root)));
            }
        });
    });
}

bool MainWindow::SlowLoading(const TabState& tab) const {
    return tab.loadState == LoadState::Loading &&
           std::chrono::steady_clock::now() - tab.loadStartedAt >= std::chrono::milliseconds(kLoadingSlowMs);
}

void MainWindow::UpdateLoadingTimer() {
    bool loading = false;
    if (tabs_)
        for (int s = 0; s < 2 && !loading; ++s)
            for (const TabState& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
                if (t.loadState == LoadState::Loading) loading = true;
    if (loading == loadingTimer_) return;
    loadingTimer_ = loading;
    if (loading) SetTimer(hwnd_, kLoadingTimer, 80, nullptr);   // thanh chạy ~12 khung/giây
    else KillTimer(hwnd_, kLoadingTimer);
}

// Dung lượng ổ mạng: hỏi trên vùng của chính ổ đó (server chết chỉ giữ việc này lại). Mỗi ổ tối đa một câu hỏi
// đang chờ, nên hẹn giờ 30 giây không dồn việc khi server không trả lời.
void MainWindow::QueryDriveSpace(const Path& root) {
    const Utf8 key = fs_.PathKey(root);
    if (!driveSpaceInFlight_.insert(key).second) return;
    runner_->Post(fs_.IoDomain(root), [this, root, key] {
        uint64_t total = 0, free = 0;
        const bool ok = env_.DriveSpace(root, total, free);
        host_.PostToUI([this, root, key, ok, total, free] {
            driveSpaceInFlight_.erase(key);
            for (DriveInfo& d : drives_) {
                if (!SamePathCI(d.root.Str(), root.Str())) continue;
                d.ready = ok;
                d.totalBytes = ok ? total : 0;
                d.freeBytes = ok ? free : 0;
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}


void MainWindow::ClipboardCopy(bool cut) {
    const TabState* tab = ActiveTab();
    if (!tab || (IsThisPcTab(*tab) && !ActivePaneSearch(*tab))) return;
    const auto paths = CommandPaths(*tab);
    if (paths.empty()) return;
    SetClipboardFiles(hwnd_, paths, cut);
    ReadCutMarks();   // WM_CLIPBOARDUPDATE cũng tới, nhưng vẽ mờ ngay cho khỏi trễ
}

// Đọc clipboard: mục nào đang ở dạng "cắt" thì vẽ mờ. Clipboard trống hoặc dạng "copy" → bỏ dấu mờ.
void MainWindow::ReadCutMarks() {
    std::vector<Utf8> keys;
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        // Đọc cờ trước: dạng "copy" (phổ biến nhất) không có mục nào vẽ mờ, nên khỏi đọc danh sách đường dẫn —
        // thông điệp này tới mỗi lần BẤT KỲ app nào đổi clipboard, kể cả khi vừa copy 100.000 file ở Explorer.
        const std::optional<bool> cut = GetClipboardCut(hwnd_);
        if (!cut) return;   // app khác đang giữ clipboard: giữ nguyên dấu cũ, lần đổi sau sẽ đọc lại
        if (*cut) {
            auto files = GetClipboardFiles(hwnd_);
            if (!files) return;
            keys.reserve(files->paths.size());
            for (const Path& p : files->paths) keys.push_back(fs_.PathKey(p));
            std::sort(keys.begin(), keys.end());
        }
    }
    if (keys == cutKeys_) return;
    cutKeys_ = std::move(keys);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ClearCutMarks() {
    if (cutKeys_.empty()) return;
    cutKeys_.clear();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::IsCutItem(const TabState& tab, const FileEntry& e) const {
    if (cutKeys_.empty() || !tab.view.snapshot) return false;
    const Utf8 key = fs_.PathKey(win32::ChildPath(tab.currentPath, tab.view.snapshot->Name(e)));
    return std::binary_search(cutKeys_.begin(), cutKeys_.end(), key);
}

void MainWindow::ClipboardPaste() {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty() || IsThisPcTab(*tab)) return;
    auto files = GetClipboardFiles(hwnd_);
    if (!files) return;
    SubmitJob(files->cut ? JobType::Move : JobType::Copy, std::move(files->paths), tab->currentPath);
}


// Mục "Gần đây": thư mục → mở; file → mở thư mục chứa nó và chọn sẵn file.
void MainWindow::OpenRecent(const SidebarItem& item) {
    if (item.directory) {
        NavigateActive(item.path);
        return;
    }
    const auto parent = item.path.Parent();
    if (!parent) return;
    NavigateActive(*parent);
    if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(item.path.FileName()), *parent);
}

void MainWindow::RefreshActive() {
    if (const TabState* tab = ActiveTab()) {
        tabs_->Refresh(tab->id);
        if (ActivePaneSearch(*tab)) StartPaneSearch(tab->id);   // đang xem kết quả: tìm lại
    }
    ReloadPlaces();   // cập nhật luôn ổ đĩa và "Gần đây"
}

void MainWindow::ExpectSelection(TabId tab, Utf8 name, Path dir) {
    if (app_) app_->ExpectSelection(tab, std::move(name), std::move(dir));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Mục chờ chọn vừa xuất hiện (core: AppController) → cuộn tới nếu tab đang hiện.
void MainWindow::ApplyPendingSelections() {
    if (!app_ || !app_->HasPendingSelections()) return;
    for (const auto& [id, entry] : app_->ApplyPendingSelections()) {
        for (int p = 0; p < 2; ++p) {
            const PaneSide side = static_cast<PaneSide>(p);
            if (const TabState* active = ActiveTab(side); active && active->id == id)
                if (auto row = RowOfEntry(*active, entry)) EnsureVisible(side, *row);
        }
    }
}

// ---------------------------------------------------------------------------
// Hộp thoại
// ---------------------------------------------------------------------------

void MainWindow::OnConflict(const ConflictRequest& request, ConflictReply reply) {
    conflicts_.push_back(PendingConflict{request, std::move(reply)});
    if (!conflictDialogOpen_) ProcessConflicts();
}

void MainWindow::ProcessConflicts() {
    conflictDialogOpen_ = true;
    while (!conflicts_.empty() && hwnd_ && jobs_) {
        PendingConflict c = std::move(conflicts_.front());
        conflicts_.pop_front();
        const ConflictRequest& r = c.request;

        // Ổ không có Thùng rác → hỏi xoá vĩnh viễn.
        JobType type = JobType::Copy;
        for (const auto& j : jobs_->Snapshot())
            if (j.id == r.job) type = j.type;
        if (type == JobType::Trash && r.error.code == FsErrorCode::NotSupported) {
            const std::wstring why = r.error.nativeMessage.empty() ? L"This drive has no Recycle Bin"
                                                                 : win32::Widen(r.error.nativeMessage);
            // Một câu hỏi cho mọi mục cùng lý do (JobQueue gom lại); "xoá vĩnh viễn" chạy ngay trong job đó.
            const std::wstring what = r.itemCount > 1
                                          ? std::to_wstring(r.itemCount) + L" items (\"" + TabTitle(r.source) +
                                                L"\" and others)"
                                          : L"\"" + TabTitle(r.source) + L"\"";
            const bool nuke = Confirm(why, L"Permanently delete " + what + L"? This cannot be undone.",
                                      L"Delete permanently");
            c.reply(ConflictDecision{nuke ? ConflictAction::Overwrite : ConflictAction::Skip, false});
            continue;
        }

        const bool nameConflict = r.IsNameConflict();
        if (nameConflict) {   // hộp thoại so sánh hai mục cạnh nhau
            c.reply(ShowNameConflictDialog(DialogOwner(), r.source, r.target, type, progress_.Hwnd(),
                                           &conflictHwnd_));
            continue;
        }
        std::wstring instruction = nameConflict ? L"\"" + TabTitle(r.target) + L"\" already exists in the destination"
                                                : ErrorText(r.error);
        std::wstring content;
        if (type == JobType::Restore) {   // nguồn là tên nội bộ của Thùng rác: hiện chỗ sẽ khôi phục về
            content = L"Restoring from the Recycle Bin to: " + DisplayPath(r.target);
        } else {
            content = L"Source: " + DisplayPath(r.source);
            if (!r.target.Empty() && !(r.target == r.source)) content += L"\nDestination: " + DisplayPath(r.target);
        }

        const TASKDIALOG_BUTTON conflictButtons[] = {{100, L"Replace"}, {101, L"Keep both (rename)"}, {102, L"Skip"}};
        const TASKDIALOG_BUTTON errorButtons[] = {{200, L"Try again"}, {201, L"Skip"}};
        TASKDIALOGCONFIG cfg{};
        cfg.cbSize = sizeof(cfg);
        cfg.hwndParent = DialogOwner();
        cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
        cfg.pszWindowTitle = nameConflict ? L"Name conflict" : L"Operation failed";
        cfg.pszMainIcon = nameConflict ? TD_WARNING_ICON : TD_ERROR_ICON;
        cfg.pszMainInstruction = instruction.c_str();
        cfg.pszContent = content.c_str();
        cfg.pButtons = nameConflict ? conflictButtons : errorButtons;
        cfg.cButtons = nameConflict ? ARRAYSIZE(conflictButtons) : ARRAYSIZE(errorButtons);
        cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        cfg.pszVerificationText = L"Do this for all remaining conflicts";

        int button = IDCANCEL;
        BOOL applyAll = FALSE;
        TaskDialogIndirect(&cfg, &button, nullptr, &applyAll);

        ConflictDecision d;
        d.applyToAll = applyAll != FALSE;
        switch (button) {
        case 100: d.action = ConflictAction::Overwrite; break;
        case 101: d.action = ConflictAction::Rename; break;
        case 102: case 201: d.action = ConflictAction::Skip; break;
        case 200: d.action = ConflictAction::Retry; break;
        default: d.action = ConflictAction::CancelJob; break;
        }
        c.reply(d);
    }
    conflictDialogOpen_ = false;
    CheckBackgroundDone();
}

bool MainWindow::Confirm(const std::wstring& title, const std::wstring& text, const std::wstring& okText) {
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, okText.c_str()}};
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = DialogOwner();
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    cfg.pszWindowTitle = L"ExplorerPlus";
    cfg.pszMainInstruction = title.c_str();
    cfg.pszContent = text.c_str();
    cfg.pButtons = buttons;
    cfg.cButtons = 1;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    int button = IDCANCEL;
    TaskDialogIndirect(&cfg, &button, nullptr, nullptr);
    return button == IDOK;
}

void MainWindow::ShowError(const std::wstring& title, const std::wstring& text) {
    TaskDialog(hwnd_, nullptr, L"ExplorerPlus", title.c_str(), text.c_str(), TDCBF_OK_BUTTON, TD_ERROR_ICON,
               nullptr);
}

