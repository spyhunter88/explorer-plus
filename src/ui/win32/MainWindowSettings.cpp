// MainWindow: thiết lập theo thư mục (folders.txt), cài đặt dùng chung (settings.txt), Gần đây, workspaces, jump list.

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
// Thiết lập theo từng thư mục (folders.txt — persist/FolderPrefs.h)
// ---------------------------------------------------------------------------

Path MainWindow::FolderPrefsFile() const { return env_.UserDataDirectory().Join("folders.txt"); }

PathKeyFn MainWindow::FolderKeyFn() const {
    return [this](const Path& p) { return fs_.PathKey(p); };
}

// Quick access (gồm cả thư mục Explorer thấy là "hay dùng") và thư mục đã ghim: luôn giữ trong cache.
std::vector<Utf8> MainWindow::KeptFolderKeys() const {
    std::vector<Utf8> keys;
    keys.reserve(places_.size() + pinned_.size());
    for (const KnownPlace& p : places_)
        if (p.directory && !p.path.Empty()) keys.push_back(fs_.PathKey(p.path));
    for (const Path& p : pinned_)
        if (!p.Empty()) keys.push_back(fs_.PathKey(p));
    return keys;
}

// TabManager gọi khi một tab đi tới thư mục khác: ghi nhận lần mở và trả về kiểu sắp xếp của thư mục đó
// (chưa có thiết lập riêng → mặc định, như Explorer).
SortSpec MainWindow::SortForFolder(const Path& dir) {
    if (dir.Empty() || win32::IsThisPc(dir)) return SortSpec{};
    const Utf8 key = fs_.PathKey(dir);
    folderPrefs_.NoteOpens(dir, key);
    auto& delta = folderOpens_[key];
    delta.first = dir;
    if (delta.second < 0xFFFFFFFFu) ++delta.second;
    return folderPrefs_.SortFor(key).value_or(SortSpec{});
}

// Số lần mở đang giữ trong bộ nhớ → cộng vào bản trên đĩa (cửa sổ khác cũng cộng phần của nó).
void MainWindow::FlushFolderPrefs() {
    if (folderOpens_.empty()) return;
    const Path dir = env_.UserDataDirectory();
    if (dir.Empty()) return;
    (void)fs_.MakeDirectory(dir);
    auto opens = std::move(folderOpens_);
    folderOpens_.clear();
    const auto keep = KeptFolderKeys();
    folderPrefs_ = UpdateFolderPrefs(FolderPrefsFile(), FolderKeyFn(), [&](FolderPrefs& p) {
        for (const auto& [key, entry] : opens) p.NoteOpens(entry.first, key, entry.second);
        p.Prune(keep);
    });
}

void MainWindow::StoreFolderSort(const Path& dir, const SortSpec& sort) {
    if (dir.Empty() || win32::IsThisPc(dir)) return;
    const Utf8 key = fs_.PathKey(dir);
    folderPrefs_.SetSort(dir, key, sort);
    const Path dataDir = env_.UserDataDirectory();
    if (dataDir.Empty()) return;
    (void)fs_.MakeDirectory(dataDir);
    auto opens = std::move(folderOpens_);
    folderOpens_.clear();
    const auto keep = KeptFolderKeys();
    folderPrefs_ = UpdateFolderPrefs(FolderPrefsFile(), FolderKeyFn(), [&](FolderPrefs& p) {
        for (const auto& [k, entry] : opens) p.NoteOpens(entry.first, k, entry.second);
        p.SetSort(dir, key, sort);
        p.Prune(keep);
    });
    BroadcastSettingsChanged();
}

// Cửa sổ khác vừa ghi folders.txt: lấy bản mới, giữ lại số lần mở chưa ghi của cửa sổ này.
void MainWindow::ReloadFolderPrefs() {
    FolderPrefs latest = LoadFolderPrefs(FolderPrefsFile(), FolderKeyFn());
    for (const auto& [key, entry] : folderOpens_) latest.NoteOpens(entry.first, key, entry.second);
    folderPrefs_ = std::move(latest);
}

// ---------------------------------------------------------------------------
// Cài đặt dùng chung (settings.txt — Settings.h)
// ---------------------------------------------------------------------------

Path MainWindow::SharedSettingsFile() const { return env_.UserDataDirectory().Join("settings.txt"); }

void MainWindow::LoadSharedFields(const SharedSettings& s) {
    confirmTrash_ = s.confirmTrash;
    windowsFileDialogs_ = s.windowsFileDialogs;
    useCompactMenu_ = s.compactMenu;
    contextMenuItems_ = s.contextMenuItems;
    recentIgnorePaths_ = s.recentIgnorePaths;
    recentIgnoreTypes_ = s.recentIgnoreTypes;
    recentShow_ = s.recentShow;
    recentCount_ = s.recentCount;
    workspacesEnabled_ = s.workspacesEnabled;
    workspaceMaxTabs_ = std::clamp(s.workspaceMaxTabs, 1, kWorkspaceTabsLimit);
    jumpListSources_ = s.jumpListSources;
    jumpShortcuts_ = s.jumpShortcuts;
    pinned_ = s.pinned;
    recentHidden_ = s.recentHidden;
    searchDepth_ = s.searchDepth;
}

// Các trường do hộp thoại Cài đặt sửa (không gồm thư mục ghim và mục Gần đây đã ẩn).
void MainWindow::StoreSettingsFields(SharedSettings& s) const {
    s.confirmTrash = confirmTrash_;
    s.windowsFileDialogs = windowsFileDialogs_;
    s.compactMenu = useCompactMenu_;
    s.contextMenuItems = contextMenuItems_;
    s.recentIgnorePaths = recentIgnorePaths_;
    s.recentIgnoreTypes = recentIgnoreTypes_;
    s.recentShow = recentShow_;
    s.recentCount = recentCount_;
    s.workspacesEnabled = workspacesEnabled_;
    s.workspaceMaxTabs = workspaceMaxTabs_;
    s.jumpListSources = jumpListSources_;
    s.jumpShortcuts = jumpShortcuts_;
}

// Bản trong bộ nhớ: dùng khi settings.txt chưa có (ví dụ bị xoá trong lúc chạy).
SharedSettings MainWindow::CurrentShared() const {
    SharedSettings s;
    StoreSettingsFields(s);
    s.pinned = pinned_;
    s.recentHidden = recentHidden_;
    s.searchDepth = searchDepth_;
    return s;
}

void MainWindow::ApplyShared(const SharedSettings& s) {
    LoadSharedFields(s);
    ApplyRecentFilter();
    UpdateJumpListNow();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Đọc lại bản mới nhất trên đĩa → sửa đúng phần đổi → ghi → áp dụng → báo các cửa sổ khác.
// Không bao giờ ghi cả danh sách từ bộ nhớ đè lên: cửa sổ khác có thể vừa thêm một mục.
void MainWindow::EditShared(const std::function<void(SharedSettings&)>& edit) {
    const Path dir = env_.UserDataDirectory();
    if (dir.Empty()) return;
    (void)fs_.MakeDirectory(dir);   // đã tồn tại cũng được
    ApplyShared(UpdateSharedSettings(SharedSettingsFile(), CurrentShared(), edit));
    BroadcastSettingsChanged();
}

// Cửa sổ khác vừa ghi settings.txt.
void MainWindow::ReloadSharedSettings() {
    SharedSettings s = CurrentShared();
    if (ReadSharedSettings(SharedSettingsFile(), s)) ApplyShared(s);
    ReloadFolderPrefs();   // cùng một thông điệp cũng báo folders.txt vừa đổi
}

bool MainWindow::IsThisPcTab(const TabState& tab) const {
    const Path& p = tab.currentPath.Empty() && tab.pendingNav ? tab.pendingNav->path : tab.currentPath;
    return win32::IsThisPc(p);
}

// Lọc danh sách "Gần đây" của Windows theo Cài đặt (file / thư mục, số mục) và các mục người dùng đã bấm ×.
RecentRules MainWindow::RecentFilterRules() const {
    RecentRules rules;
    rules.show = static_cast<RecentShow>(std::clamp(recentShow_, 0, 2));
    rules.maxCount = static_cast<size_t>(std::clamp(recentCount_, 1, kRecentCountMax));
    rules.ignoreTypes = recentIgnoreTypes_;
    rules.hidden = recentHidden_;
    for (const Utf8& p : recentIgnorePaths_) {   // mở rộng %USERPROFILE%... (Windows) trước khi đưa cho Core
        const Path parsed = ParseUserPath(win32::Widen(p));
        if (!parsed.Empty()) rules.ignorePaths.push_back(parsed);
    }
    return rules;
}

void MainWindow::ApplyRecentFilter() {
    recent_ = FilterRecent(recentAll_, RecentFilterRules(), fs_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::HideRecent(const Path& path) {
    EditShared([&](SharedSettings& s) {
        auto& h = s.recentHidden;
        if (std::none_of(h.begin(), h.end(), [&](const Path& x) { return x == path; })) h.push_back(path);
        if (h.size() > 500) h.erase(h.begin());   // giữ file gọn
    });
}


// ---------------------------------------------------------------------------
// Workspaces
// ---------------------------------------------------------------------------

void MainWindow::ReloadWorkspaces() {
    workspaces_ = LoadWorkspaces(env_.UserDataDirectory().Join("workspaces.txt"));
    if (currentWorkspace_ && !workspaces_.Find(*currentWorkspace_)) currentWorkspace_.reset();
}

void MainWindow::StoreWorkspaces() {
    const Path dir = env_.UserDataDirectory();
    if (!dir.Empty()) {
        (void)fs_.MakeDirectory(dir);
        SaveWorkspaces(dir.Join("workspaces.txt"), workspaces_);
    }
    BroadcastWorkspacesChanged(hwnd_);
    UpdateJumpListNow();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::vector<SessionTab> MainWindow::TabsForWorkspace(bool& truncated) const {
    std::vector<SessionTab> out;
    for (int s = 0; s < (dualPane_ ? 2 : 1); ++s) {
        const PaneState& pane = tabs_->State().Pane(static_cast<PaneSide>(s));
        for (size_t i = 0; i < pane.tabs.size(); ++i) {
            const TabState& t = pane.tabs[i];
            const Path& p = t.currentPath.Empty() && t.pendingNav ? t.pendingNav->path : t.currentPath;
            if (!p.Empty()) out.push_back(SessionTab{static_cast<PaneSide>(s), p, i == pane.activeTab});
        }
    }
    const size_t limit = static_cast<size_t>(std::clamp(workspaceMaxTabs_, 1, kWorkspaceTabsLimit));
    truncated = out.size() > limit;
    if (truncated) out.resize(limit);
    return out;
}

std::wstring MainWindow::WorkspaceSummary(const Workspace& w) const {
    std::wstring s = CountText(w.tabs.size(), L"tab");
    for (size_t i = 0; i < w.tabs.size() && i < 6; ++i) s += (i ? L", " : L": ") + FolderLabel(w.tabs[i].path);
    if (w.tabs.size() > 6) s += L", …";
    return s;
}

// Mở các tab của workspace. Cửa sổ này: thêm vào sau các tab đang có (tab trùng thư mục thì dùng lại), bật
// hai panel nếu workspace có tab bên phải. Cửa sổ mới: một instance khác với --workspace=<id>.
void MainWindow::OpenWorkspace(uint64_t id, bool newWindow) {
    edit_.Cancel();
    ReloadWorkspaces();
    const Workspace* w = workspaces_.Find(id);
    if (!w) return;
    if (newWindow) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        GetWindowPlacement(hwnd_, &wp);
        RECT cur;
        GetWindowRect(hwnd_, &cur);
        const LONG width = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
        const LONG height = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        const LONG left = IsZoomed(hwnd_) ? wp.rcNormalPosition.left + 40 : cur.left + 40;
        const LONG top = IsZoomed(hwnd_) ? wp.rcNormalPosition.top + 40 : cur.top + 40;
        const std::wstring args = L"--new-window --workspace=" + std::to_wstring(id) + L" --rect=" +
                                  std::to_wstring(left) + L"," + std::to_wstring(top) + L"," +
                                  std::to_wstring(left + width) + L"," + std::to_wstring(top + height);
        if (!SpawnProcess(args)) ShowError(L"Couldn't open a new window", L"Windows couldn't start another copy of the app.");
        return;
    }
    const std::vector<SessionTab> tabs = w->tabs;
    if (tabs.empty()) return;
    std::optional<TabId> autoTab;   // tab ToggleDualPane tự mở cho panel phải đang rỗng
    if (!dualPane_ && std::any_of(tabs.begin(), tabs.end(), [](const SessionTab& t) { return t.side == PaneSide::Right; })) {
        const bool empty = tabs_->State().Pane(PaneSide::Right).tabs.empty();
        ToggleDualPane();
        if (empty && !tabs_->State().Pane(PaneSide::Right).tabs.empty())
            autoTab = tabs_->State().Pane(PaneSide::Right).tabs.front().id;
    }
    std::optional<TabId> activate[2], first[2];
    for (const SessionTab& t : tabs) {
        const PaneSide side = t.side == PaneSide::Right && dualPane_ ? PaneSide::Right : PaneSide::Left;
        std::optional<TabId> tabId;
        for (const TabState& existing : tabs_->State().Pane(side).tabs) {
            if (autoTab && existing.id == *autoTab) continue;
            const Path& p = existing.currentPath.Empty() && existing.pendingNav ? existing.pendingNav->path
                                                                                 : existing.currentPath;
            if (SamePathCI(p.Str(), t.path.Str())) {
                tabId = existing.id;
                break;
            }
        }
        if (!tabId) {
            NewTab(side, t.path, false);
            tabId = tabs_->State().Pane(side).tabs.back().id;
        }
        const int s = static_cast<int>(side);
        if (!first[s]) first[s] = tabId;
        if (t.active) activate[s] = tabId;
    }
    if (autoTab) tabs_->CloseTab(*autoTab);
    for (int s = 0; s < 2; ++s)
        if (const auto& target = activate[s] ? activate[s] : first[s]) tabs_->ActivateTab(*target);
    tabs_->SetActivePane(PaneSide::Left);
    currentWorkspace_ = id;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SaveNewWorkspace() {
    edit_.Cancel();
    bool truncated = false;
    std::vector<SessionTab> tabs = TabsForWorkspace(truncated);
    if (tabs.empty()) return;
    ReloadWorkspaces();
    auto exists = [&](const std::wstring& name) -> Workspace* {
        for (Workspace& w : workspaces_.items)
            if (SamePathCI(w.name, win32::Narrow(name))) return &w;
        return nullptr;
    };
    std::wstring suggestion;
    for (size_t n = workspaces_.items.size() + 1;; ++n) {
        suggestion = L"Workspace " + std::to_wstring(n);
        if (!exists(suggestion)) break;
    }
    const auto name = PromptText(hwnd_, L"Save as workspace", L"Name of the new workspace:", suggestion, L"Save");
    if (!name) return;
    ReloadWorkspaces();   // hộp thoại có thể mở lâu
    if (Workspace* same = exists(*name)) {
        if (!Confirm(L"Replace workspace", L"A workspace named \"" + *name + L"\" already exists. Replace its tabs?",
                     L"Replace"))
            return;
        same->tabs = std::move(tabs);
        currentWorkspace_ = same->id;
    } else {
        currentWorkspace_ = workspaces_.Add(win32::Narrow(*name), std::move(tabs));
    }
    StoreWorkspaces();
    if (truncated)
        MessageBoxW(hwnd_,
                    (L"Only the first " + std::to_wstring(workspaceMaxTabs_) +
                     L" tabs were saved. You can raise the limit in Settings → Workspaces.")
                        .c_str(),
                    L"ExplorerPlus", MB_OK | MB_ICONINFORMATION);
}

void MainWindow::UpdateWorkspace(uint64_t id) {
    edit_.Cancel();
    bool truncated = false;
    std::vector<SessionTab> tabs = TabsForWorkspace(truncated);
    if (tabs.empty()) return;
    ReloadWorkspaces();
    Workspace* w = workspaces_.Find(id);
    if (!w) return;
    w->tabs = std::move(tabs);
    currentWorkspace_ = id;
    StoreWorkspaces();
    if (truncated)
        MessageBoxW(hwnd_,
                    (L"Only the first " + std::to_wstring(workspaceMaxTabs_) +
                     L" tabs were saved. You can raise the limit in Settings → Workspaces.")
                        .c_str(),
                    L"ExplorerPlus", MB_OK | MB_ICONINFORMATION);
}

// Nút lưu trên thanh tab: chưa có workspace → hỏi tên ngay; có rồi → menu lưu mới / cập nhật.
void MainWindow::ShowWorkspaceSaveMenu() {
    edit_.Cancel();
    ReloadWorkspaces();
    if (workspaces_.items.empty()) {
        SaveNewWorkspace();
        return;
    }
    enum : UINT { kNew = 1, kManage, kUpdateBase = 100 };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kNew, L"Save tabs as a new workspace…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const size_t count = std::min<size_t>(workspaces_.items.size(), 200);
    std::vector<uint64_t> ids;
    for (size_t i = 0; i < count; ++i) {
        const Workspace& w = workspaces_.items[i];
        std::wstring text = L"Update \"" + MenuText(win32::Widen(w.name)) + L"\"";
        if (!w.enabled) text += L"  (hidden)";
        const bool current = currentWorkspace_ && *currentWorkspace_ == w.id;
        AppendMenuW(menu, MF_STRING | (current ? MF_CHECKED : 0), kUpdateBase + i, text.c_str());
        ids.push_back(w.id);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kManage, L"Manage workspaces…");
    const POINT pt = ToScreen(workspaceButton_.left, workspaceButton_.bottom + 2);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd == kNew) SaveNewWorkspace();
    else if (cmd == kManage) ShowSettings(4);
    else if (cmd >= kUpdateBase && cmd < kUpdateBase + ids.size()) UpdateWorkspace(ids[cmd - kUpdateBase]);
}

// Chuột phải một workspace ở sidebar.
void MainWindow::ShowWorkspaceMenu(uint64_t id, POINT screen) {
    edit_.Cancel();
    ReloadWorkspaces();
    const Workspace* found = workspaces_.Find(id);
    if (!found) return;
    const std::wstring name = win32::Widen(found->name);
    enum : UINT { kOpen = 1, kNewWindow, kUpdate, kRename, kHide, kDelete, kManage };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_DEFAULT, kOpen, L"Open in this window");
    AppendMenuW(menu, MF_STRING, kNewWindow, L"Open in new window");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kUpdate, L"Update with the open tabs");
    AppendMenuW(menu, MF_STRING, kRename, L"Rename…");
    AppendMenuW(menu, MF_STRING, kHide, L"Hide from sidebar");
    AppendMenuW(menu, MF_STRING, kDelete, L"Delete…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kManage, L"Manage workspaces…");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    switch (cmd) {
    case kOpen: OpenWorkspace(id, false); break;
    case kNewWindow: OpenWorkspace(id, true); break;
    case kUpdate: UpdateWorkspace(id); break;
    case kRename: {
        const auto newName = PromptText(hwnd_, L"Rename workspace", L"New name:", name, L"Rename");
        if (!newName || *newName == name) break;
        ReloadWorkspaces();
        if (Workspace* w = workspaces_.Find(id)) {
            w->name = win32::Narrow(*newName);
            StoreWorkspaces();
        }
        break;
    }
    case kHide:
        ReloadWorkspaces();
        if (Workspace* w = workspaces_.Find(id)) {
            w->enabled = false;   // bật lại trong Cài đặt → Workspaces
            StoreWorkspaces();
        }
        break;
    case kDelete:
        if (!Confirm(L"Delete workspace", L"Delete the workspace \"" + name +
                                              L"\"? Only the saved list of tabs is deleted, not the folders.",
                     L"Delete"))
            break;
        ReloadWorkspaces();
        workspaces_.items.erase(std::remove_if(workspaces_.items.begin(), workspaces_.items.end(),
                                               [&](const Workspace& w) { return w.id == id; }),
                                workspaces_.items.end());
        if (currentWorkspace_ == id) currentWorkspace_.reset();
        StoreWorkspaces();
        break;
    case kManage: ShowSettings(4); break;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Jump list của taskbar
// ---------------------------------------------------------------------------

void MainWindow::UpdateJumpListNow() {
    std::vector<JumpCategory> categories;
    auto folder = [&](const Path& p, std::wstring title) {
        return JumpItem{std::move(title), QuoteArgument(win32::ToShellPath(p)), DisplayPath(p), true};
    };
    if (jumpListSources_ & kJumpPinned) {
        JumpCategory c{L"Pinned", {}};
        for (const Path& p : pinned_) c.items.push_back(folder(p, FolderLabel(p)));
        categories.push_back(std::move(c));
    }
    if ((jumpListSources_ & kJumpWorkspaces) && workspacesEnabled_) {
        JumpCategory c{L"Workspaces", {}};
        for (const Workspace& w : workspaces_.items)
            if (w.enabled && !w.tabs.empty())
                c.items.push_back({win32::Widen(w.name), L"--new-window --workspace=" + std::to_wstring(w.id),
                                   WorkspaceSummary(w), false});
        categories.push_back(std::move(c));
    }
    if (jumpListSources_ & kJumpQuickAccess) {
        JumpCategory c{L"Quick access", {}};
        for (const KnownPlace& p : places_)
            if (!p.path.Empty() && !win32::IsThisPc(p.path)) c.items.push_back(folder(p.path, win32::Widen(p.name)));
        categories.push_back(std::move(c));
    }
    if (jumpListSources_ & kJumpShortcuts) {
        JumpCategory c{L"My shortcuts", {}};
        for (const Path& p : jumpShortcuts_) c.items.push_back(folder(p, FolderLabel(p)));
        categories.push_back(std::move(c));
    }
    std::wstring signature;
    for (const JumpCategory& c : categories) {
        signature += L"\x1e" + c.name;
        for (const JumpItem& it : c.items) signature += L"\x1f" + it.title + L"\x1d" + it.arguments + L"\x1d" + it.tooltip;
    }
    if (signature == jumpSignature_) return;
    std::vector<std::wstring> removed;
    if (!UpdateJumpList(categories, removed)) return;   // lần sau thử lại
    jumpSignature_ = signature;
    // Người dùng gỡ một mục "My shortcuts" khỏi jump list (Remove from this list): bỏ khỏi danh sách riêng luôn.
    auto gone = [&](const Path& p) {
        return std::find(removed.begin(), removed.end(), QuoteArgument(win32::ToShellPath(p))) != removed.end();
    };
    if (std::any_of(jumpShortcuts_.begin(), jumpShortcuts_.end(), gone))
        EditShared([&](SharedSettings& s) {
            s.jumpShortcuts.erase(std::remove_if(s.jumpShortcuts.begin(), s.jumpShortcuts.end(), gone),
                                  s.jumpShortcuts.end());
        });
}

bool MainWindow::IsJumpShortcut(const Path& path) const {
    return std::any_of(jumpShortcuts_.begin(), jumpShortcuts_.end(),
                       [&](const Path& p) { return SamePathCI(p.Str(), path.Str()); });
}

void MainWindow::ToggleJumpShortcut(const Path& path) {
    if (path.Empty() || win32::IsThisPc(path)) return;
    const bool remove = IsJumpShortcut(path);
    EditShared([&](SharedSettings& s) {
        auto same = [&](const Path& p) { return SamePathCI(p.Str(), path.Str()); };
        s.jumpShortcuts.erase(std::remove_if(s.jumpShortcuts.begin(), s.jumpShortcuts.end(), same),
                              s.jumpShortcuts.end());
        if (!remove) {
            s.jumpShortcuts.push_back(path);
            s.jumpListSources |= kJumpShortcuts;   // vừa thêm thì phải thấy được
        }
    });
}
