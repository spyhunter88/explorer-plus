#include "TabManager.h"

#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ports/IAppHost.h"

namespace {

// Ánh xạ selection từ snapshot cũ sang snapshot mới của CÙNG thư mục, theo tên. fromOrder / toOrder: thứ tự hiển
// thị (DirectoryView::order) cũ / mới.
Selection RemapSelection(const Selection& old, const DirectorySnapshot& from, const std::vector<uint32_t>& fromOrder,
                         const DirectorySnapshot& to, const std::vector<uint32_t>& toOrder) {
    Selection out;
    if (old.entries.empty() && !old.anchor && !old.focus) return out;

    std::unordered_map<std::string_view, uint32_t> indexByName;
    indexByName.reserve(to.entries.size());
    for (size_t i = 0; i < to.entries.size(); ++i)
        indexByName.emplace(to.Name(to.entries[i]), static_cast<uint32_t>(i));

    auto lookup = [&](uint32_t oldIndex) -> std::optional<uint32_t> {
        if (oldIndex >= from.entries.size()) return std::nullopt;
        auto it = indexByName.find(from.Name(from.entries[oldIndex]));
        if (it == indexByName.end()) return std::nullopt;
        return it->second;
    };

    std::unordered_set<uint32_t> selected;
    for (uint32_t idx : old.entries)
        if (auto mapped = lookup(idx)) selected.insert(*mapped);
    for (size_t i = 0; i < to.entries.size(); ++i)
        if (selected.count(static_cast<uint32_t>(i))) out.entries.push_back(static_cast<uint32_t>(i));

    if (old.anchor) out.anchor = lookup(*old.anchor);
    if (old.focus) out.focus = lookup(*old.focus);

    // Mục đang focus vừa biến mất (xoá, chuyển đi, đổi tên ở nơi khác): focus mục còn lại ngay trước nó trong thứ
    // tự hiển thị cũ (không có thì mục ngay sau), để phím mũi tên đi tiếp từ đó thay vì nhảy về đầu danh sách. Vùng
    // chọn mất hết thì chọn luôn mục đó (như File Explorer).
    if (old.focus && !out.focus) {
        std::vector<uint8_t> shown(to.entries.size(), 0);
        for (uint32_t e : toOrder)
            if (e < shown.size()) shown[e] = 1;
        auto survivor = [&](size_t row) -> std::optional<uint32_t> {
            auto mapped = lookup(fromOrder[row]);
            if (mapped && shown[*mapped]) return mapped;
            return std::nullopt;
        };
        std::optional<uint32_t> next;
        for (size_t pos = 0; pos < fromOrder.size(); ++pos) {
            if (fromOrder[pos] != *old.focus) continue;
            for (size_t r = pos; r-- > 0 && !next;) next = survivor(r);
            for (size_t r = pos + 1; r < fromOrder.size() && !next; ++r) next = survivor(r);
            break;
        }
        if (next) {
            out.focus = next;
            out.anchor = next;
            if (out.entries.empty() && !old.entries.empty()) out.entries = {*next};
        }
    }
    return out;
}

std::optional<Utf8> FocusNameWhenGoingTo(const Path& current, const Path& target) {
    if (current.Parent() == target) return Utf8(current.FileName());
    return std::nullopt;
}

} // namespace

TabManager::TabManager(VirtualFS& vfs, IAppHost& host, TabManagerOptions options)
    : vfs_(vfs), host_(host), options_(options) {}

TabManager::~TabManager() {
    for (auto& pane : state_.panes)
        for (auto& tab : pane.tabs) ReleaseTab(tab);
}

// ---------------------------------------------------------------------------
// Tra cứu
// ---------------------------------------------------------------------------

std::optional<TabManager::TabLocation> TabManager::Locate(TabId id) const {
    for (size_t p = 0; p < state_.panes.size(); ++p) {
        const auto& tabs = state_.panes[p].tabs;
        for (size_t i = 0; i < tabs.size(); ++i)
            if (tabs[i].id == id) return TabLocation{static_cast<PaneSide>(p), i};
    }
    return std::nullopt;
}

TabState* TabManager::Find(TabId id) {
    auto loc = Locate(id);
    return loc ? &state_.Pane(loc->side).tabs[loc->index] : nullptr;
}

const TabState* TabManager::FindTab(TabId id) const {
    auto loc = Locate(id);
    return loc ? &state_.Pane(loc->side).tabs[loc->index] : nullptr;
}

// ---------------------------------------------------------------------------
// Tab
// ---------------------------------------------------------------------------

TabId TabManager::NewTab(PaneSide side, const Path& path) {
    PaneState& pane = state_.Pane(side);
    TabState tab;
    tab.id = nextTabId_++;
    const TabId id = tab.id;
    pane.tabs.push_back(std::move(tab));
    pane.activeTab = pane.tabs.size() - 1;
    StartLoad(pane.tabs.back(), path, NavKind::Open);
    SyncWatchActivity();
    return id;
}

bool TabManager::CanCloseTab(TabId id) const {
    auto loc = Locate(id);
    return loc && state_.Pane(loc->side).tabs.size() > 1;
}

bool TabManager::CloseTab(TabId id) {
    if (!CanCloseTab(id)) return false;
    auto loc = Locate(id);
    PaneState& pane = state_.Pane(loc->side);

    ReleaseTab(pane.tabs[loc->index]);
    pane.tabs.erase(pane.tabs.begin() + static_cast<std::ptrdiff_t>(loc->index));
    if (pane.activeTab > loc->index || pane.activeTab >= pane.tabs.size()) --pane.activeTab;
    SyncWatchActivity();
    host_.RequestRender();
    return true;
}

bool TabManager::MoveTab(TabId id, PaneSide side, size_t slot) {
    const auto loc = Locate(id);
    if (!loc) return false;
    PaneState& src = state_.Pane(loc->side);
    if (loc->side != side && src.tabs.size() == 1) return false;   // panel không được rỗng

    // Callback liệt kê / watcher tìm tab theo id nên di chuyển TabState giữa các vector là an toàn.
    TabState tab = std::move(src.tabs[loc->index]);
    src.tabs.erase(src.tabs.begin() + static_cast<std::ptrdiff_t>(loc->index));
    if (loc->side == side) {
        if (slot > loc->index) --slot;   // khe tính trước khi gỡ tab
    } else if (src.activeTab > loc->index || src.activeTab >= src.tabs.size()) {
        --src.activeTab;
    }
    PaneState& dst = state_.Pane(side);
    slot = std::min(slot, dst.tabs.size());
    dst.tabs.insert(dst.tabs.begin() + static_cast<std::ptrdiff_t>(slot), std::move(tab));
    dst.activeTab = slot;
    state_.activePane = side;
    SyncWatchActivity();
    host_.RequestRender();
    return true;
}

void TabManager::ActivateTab(TabId id) {
    auto loc = Locate(id);
    if (!loc) return;
    state_.Pane(loc->side).activeTab = loc->index;
    state_.activePane = loc->side;
    SyncWatchActivity();
    host_.RequestRender();
}

bool TabManager::IsShown(TabId id) const {
    auto loc = Locate(id);
    return loc && state_.Pane(loc->side).activeTab == loc->index;
}

void TabManager::SyncWatchActivity() {
    for (const auto& pane : state_.panes)
        for (size_t i = 0; i < pane.tabs.size(); ++i)
            if (pane.tabs[i].watchSubscription != 0)
                vfs_.SetSubscriptionActive(pane.tabs[i].watchSubscription, i == pane.activeTab);
}

void TabManager::SetActivePane(PaneSide side) {
    state_.activePane = side;
    host_.RequestRender();
}

void TabManager::ReleaseTab(TabState& tab) {
    tab.loadCancel.Cancel();
    if (tab.watchSubscription != 0) {
        vfs_.Unsubscribe(tab.watchSubscription);
        tab.watchSubscription = 0;
    }
}

// ---------------------------------------------------------------------------
// Điều hướng
// ---------------------------------------------------------------------------

void TabManager::Navigate(TabId id, const Path& path) {
    TabState* tab = Find(id);
    if (!tab) return;
    tab->pendingFocusName = FocusNameWhenGoingTo(tab->currentPath, path);
    StartLoad(*tab, path, NavKind::Open);
}

void TabManager::GoBack(TabId id, size_t steps) {
    TabState* tab = Find(id);
    if (!tab || steps == 0 || steps > tab->backStack.size()) return;
    const Path target = tab->backStack[tab->backStack.size() - steps];
    tab->pendingFocusName = FocusNameWhenGoingTo(tab->currentPath, target);
    StartLoad(*tab, target, NavKind::Back);
    tab->pendingNav->steps = steps;
}

void TabManager::GoForward(TabId id, size_t steps) {
    TabState* tab = Find(id);
    if (!tab || steps == 0 || steps > tab->forwardStack.size()) return;
    const Path target = tab->forwardStack[tab->forwardStack.size() - steps];
    tab->pendingFocusName = FocusNameWhenGoingTo(tab->currentPath, target);
    StartLoad(*tab, target, NavKind::Forward);
    tab->pendingNav->steps = steps;
}

void TabManager::GoUp(TabId id) {
    TabState* tab = Find(id);
    if (!tab) return;
    auto parent = tab->currentPath.Parent();
    if (!parent) return;
    tab->pendingFocusName = Utf8(tab->currentPath.FileName());
    StartLoad(*tab, *parent, NavKind::Open);
}

void TabManager::Refresh(TabId id) {
    TabState* tab = Find(id);
    if (!tab || tab->currentPath.Empty()) return;
    tab->pendingFocusName.reset();
    StartLoad(*tab, tab->currentPath, NavKind::Refresh);
}

bool TabManager::CancelLoad(TabId id) {
    TabState* tab = Find(id);
    if (!tab || tab->loadState != LoadState::Loading) return false;
    tab->loadCancel.Cancel();
    tab->loadCancel = CancellationSource{};
    // Lời gọi OS đang kẹt không huỷ được và có thể vẫn trả về THÀNH CÔNG sau này: đổi generation để bỏ qua nó.
    tab->pendingGeneration = nextGeneration_++;
    tab->pendingNav.reset();
    tab->pendingFocusName.reset();
    tab->loadState = LoadState::Idle;
    host_.RequestRender();
    return true;
}

void TabManager::StartLoad(TabState& tab, const Path& path, NavKind kind) {
    // Thư mục khác: lấy kiểu sắp xếp riêng của nó, để lần vẽ đầu đã đúng thứ tự (không nháy).
    if (options_.sortForFolder && !path.Empty() && !(path == tab.currentPath)) tab.sort = options_.sortForFolder(path);

    // Huỷ lần liệt kê trước; kết quả của nó (nếu đến) sẽ bị bỏ qua nhờ generation.
    tab.loadCancel.Cancel();
    tab.loadCancel = CancellationSource{};

    const uint64_t generation = nextGeneration_++;
    tab.pendingGeneration = generation;
    tab.pendingNav = PendingNavigation{path, kind};
    tab.loadState = LoadState::Loading;
    tab.loadStartedAt = std::chrono::steady_clock::now();
    tab.lastError.reset();

    vfs_.Load(path, generation, tab.sort, tab.filter, tab.loadCancel.Token(), ViewCallbackFor(tab.id));
    host_.RequestRender();
}

VirtualFS::ViewCallback TabManager::ViewCallbackFor(TabId id) {
    std::weak_ptr<int> weak = alive_;
    return [this, weak, id](uint64_t generation, Result<DirectoryView> result) {
        if (weak.expired()) return;
        OnViewReady(id, generation, std::move(result));
    };
}

void TabManager::RequestView(TabState& tab, SnapshotPtr snapshot) {
    const uint64_t generation = nextGeneration_++;
    tab.pendingGeneration = generation;

    if (snapshot->entries.size() < options_.asyncSortThreshold) {
        DirectoryView view;
        view.order = BuildOrder(*snapshot, tab.sort, tab.filter);
        view.snapshot = std::move(snapshot);
        view.sort = tab.sort;
        view.filter = tab.filter;
        OnViewReady(tab.id, generation, std::move(view));
    } else {
        vfs_.BuildView(std::move(snapshot), generation, tab.sort, tab.filter, tab.loadCancel.Token(),
                       ViewCallbackFor(tab.id));
    }
}

void TabManager::OnViewReady(TabId id, uint64_t generation, Result<DirectoryView> result) {
    TabState* tab = Find(id);
    if (!tab || generation != tab->pendingGeneration) return;   // tab đã đóng hoặc kết quả cũ

    if (!result) {
        if (result.Error().code == FsErrorCode::Cancelled) return;
        // Tải lại chính thư mục hiện tại mà thất bại → thư mục đã mất.
        const bool reloadingCurrent = tab->pendingNav && !tab->currentPath.Empty() &&
                                      tab->pendingNav->path == tab->currentPath;
        // Ở lại thư mục cũ, giữ nguyên lịch sử.
        tab->loadState = LoadState::Error;
        tab->lastError = result.Error();
        tab->pendingNav.reset();
        tab->pendingFocusName.reset();
        if (reloadingCurrent) MarkLost(*tab, result.Error());
        host_.RequestRender();
        return;
    }

    DirectoryView view = std::move(result).Value();

    // Người dùng đổi sort/filter trong lúc chờ → dựng lại view từ snapshot vừa nhận.
    if (!(view.sort == tab->sort) || !(view.filter == tab->filter)) {
        RequestView(*tab, view.snapshot);
        return;
    }

    if (tab->pendingNav) {
        const PendingNavigation nav = *tab->pendingNav;
        tab->pendingNav.reset();
        CommitNavigation(*tab, nav);
    }
    if (tab->watchSubscription == 0 && !tab->currentPath.Empty()) Resubscribe(*tab);   // ví dụ: sau khi thư mục bị mất được tạo lại
    ApplyView(*tab, std::move(view));
    tab->loadState = LoadState::Idle;
    tab->lost.reset();   // đã liệt kê thành công (thư mục khác, hoặc thư mục cũ được tạo lại)
    host_.RequestRender();
}

void TabManager::CommitNavigation(TabState& tab, const PendingNavigation& nav) {
    if (nav.path == tab.currentPath) return;   // Refresh, hoặc mở lại chính thư mục hiện tại

    switch (nav.kind) {
    case NavKind::Open:
        if (!tab.currentPath.Empty() && !nav.replaceCurrent) tab.backStack.push_back(tab.currentPath);
        tab.forwardStack.clear();
        break;
    case NavKind::Back:
    case NavKind::Forward: {
        // Lùi/tiến `steps` bước: các mục bị nhảy qua chuyển sang ngăn bên kia theo đúng thứ tự,
        // để Forward/Back sau đó đi lại đúng từng bước.
        auto& from = nav.kind == NavKind::Back ? tab.backStack : tab.forwardStack;
        auto& to = nav.kind == NavKind::Back ? tab.forwardStack : tab.backStack;
        to.push_back(tab.currentPath);
        const size_t steps = nav.steps;
        if (steps >= 1 && steps <= from.size() && from[from.size() - steps] == nav.path) {
            for (size_t i = 1; i < steps; ++i) {
                to.push_back(from.back());
                from.pop_back();
            }
            from.pop_back();   // chính đích đến
        }
        break;
    }
    case NavKind::Refresh:
        break;
    }
    tab.currentPath = nav.path;
    Resubscribe(tab);
}

void TabManager::ApplyView(TabState& tab, DirectoryView view) {
    const bool samePath = tab.view.snapshot && view.snapshot &&
                          tab.view.snapshot->path == view.snapshot->path;

    Selection selection;
    if (samePath) {
        selection = RemapSelection(tab.selection, *tab.view.snapshot, tab.view.order, *view.snapshot, view.order);
    } else if (tab.pendingFocusName) {
        const DirectorySnapshot& s = *view.snapshot;
        for (size_t i = 0; i < s.entries.size(); ++i) {
            if (s.Name(s.entries[i]) == *tab.pendingFocusName) {
                selection.focus = static_cast<uint32_t>(i);
                selection.anchor = static_cast<uint32_t>(i);
                break;
            }
        }
    }
    tab.pendingFocusName.reset();

    tab.view = std::move(view);
    tab.selection = std::move(selection);
    if (!samePath) {
        tab.scrollTopRow = 0;
    } else if (tab.scrollTopRow >= tab.view.RowCount()) {
        tab.scrollTopRow = tab.view.RowCount() == 0 ? 0 : static_cast<uint32_t>(tab.view.RowCount() - 1);
    }
}

void TabManager::Resubscribe(TabState& tab) {
    if (tab.watchSubscription != 0) vfs_.Unsubscribe(tab.watchSubscription);

    std::weak_ptr<int> weak = alive_;
    const TabId id = tab.id;
    tab.watchSubscription = vfs_.Subscribe(
        tab.currentPath,
        [this, weak, id](Result<SnapshotPtr> updated) {
            if (weak.expired()) return;
            OnChanged(id, std::move(updated));
        },
        IsShown(id));
}

void TabManager::OnChanged(TabId id, Result<SnapshotPtr> updated) {
    TabState* tab = Find(id);
    if (!tab) return;
    // Đang chuyển sang thư mục khác: thay đổi của thư mục hiện tại không còn quan trọng.
    if (tab->pendingNav && !(tab->pendingNav->path == tab->currentPath)) return;

    if (!updated) {
        if (updated.Error().code == FsErrorCode::Cancelled) return;
        if (!(updated.Error().path.Empty() || updated.Error().path == tab->currentPath)) return;
        tab->loadState = LoadState::Error;
        tab->lastError = updated.Error();
        MarkLost(*tab, updated.Error());
        host_.RequestRender();
        return;
    }

    SnapshotPtr snapshot = std::move(updated).Value();
    if (!(snapshot->path == tab->currentPath)) return;

    // Snapshot mới này thay thế mọi lần Refresh đang chạy.
    tab->loadCancel.Cancel();
    tab->loadCancel = CancellationSource{};
    tab->pendingNav.reset();
    RequestView(*tab, std::move(snapshot));
}

void TabManager::MarkLost(TabState& tab, const FsError& error) {
    DirectoryLost lost;
    lost.error = error;
    lost.parent = tab.currentPath.Parent();
    lost.parentStatus = lost.parent ? ParentStatus::Checking : ParentStatus::Missing;
    tab.lost = lost;

    // Ngừng theo dõi: trên Windows, handle theo dõi giữ thư mục ở trạng thái "đang chờ xoá"
    // và có thể chặn việc xoá thư mục cha. Refresh thành công sẽ đăng ký lại.
    if (tab.watchSubscription != 0) {
        vfs_.Unsubscribe(tab.watchSubscription);
        tab.watchSubscription = 0;
    }

    if (!lost.parent) return;
    std::weak_ptr<int> weak = alive_;
    const TabId id = tab.id;
    const Path lostPath = tab.currentPath;
    vfs_.ProbeDirectory(*lost.parent, [this, weak, id, lostPath](bool exists) {
        if (weak.expired()) return;
        TabState* t = Find(id);
        // Bỏ qua nếu tab đã rời thư mục đó hoặc thư mục đã được khôi phục.
        if (!t || !t->lost || !(t->currentPath == lostPath)) return;
        t->lost->parentStatus = exists ? ParentStatus::Available : ParentStatus::Missing;
        host_.RequestRender();
    });
}

bool TabManager::ResolveLostDirectory(TabId id, LostDirectoryAction action) {
    TabState* tab = Find(id);
    if (!tab || !tab->lost) return false;
    switch (action) {
    case LostDirectoryAction::GoToParent:
        if (tab->lost->parentStatus != ParentStatus::Available || !tab->lost->parent) return false;
        tab->pendingFocusName.reset();
        StartLoad(*tab, *tab->lost->parent, NavKind::Open);
        tab->pendingNav->replaceCurrent = true;   // không đẩy thư mục đã mất vào lịch sử Back
        return true;
    case LostDirectoryAction::CloseTab:
        return CloseTab(id);
    }
    return false;
}

// ---------------------------------------------------------------------------
// Sort / filter / selection
// ---------------------------------------------------------------------------

void TabManager::SetSort(TabId id, const SortSpec& sort) {
    TabState* tab = Find(id);
    if (!tab || tab->sort == sort) return;
    tab->sort = sort;
    // Đang tải: kết quả sẽ được dựng lại theo sort mới khi đến (xem OnViewReady).
    if (tab->loadState != LoadState::Loading && tab->view.snapshot) RequestView(*tab, tab->view.snapshot);
    host_.RequestRender();
}

void TabManager::SetFilter(TabId id, const FilterSpec& filter) {
    TabState* tab = Find(id);
    if (!tab || tab->filter == filter) return;
    tab->filter = filter;
    if (tab->loadState != LoadState::Loading && tab->view.snapshot) RequestView(*tab, tab->view.snapshot);
    host_.RequestRender();
}

void TabManager::SetSelection(TabId id, Selection selection) {
    TabState* tab = Find(id);
    if (!tab) return;
    tab->selection = std::move(selection);
    host_.RequestRender();
}

void TabManager::SetScrollTop(TabId id, uint32_t row) {
    TabState* tab = Find(id);
    if (!tab) return;
    tab->scrollTopRow = row;
    host_.RequestRender();
}
