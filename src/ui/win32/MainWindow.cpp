// Vòng đời, window proc, khung cửa sổ tự vẽ và tra cứu chung của MainWindow. Các phần khác: xem MainWindow.h.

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
#include "WindowHandoff.h"
#include "win32/Win32Util.h"
#include "MainWindowInternal.h"

using namespace mainwindow;

namespace {

constexpr DWORD kShutdownGraceMs = 3000;   // đóng cửa sổ: thời gian tối đa chờ các luồng đọc dừng (OnDestroy)

// Kết thúc tiến trình nếu đối tượng chưa bị huỷ sau `ms` (xem MainWindow::OnDestroy).
class ShutdownWatchdog {
public:
    explicit ShutdownWatchdog(DWORD ms) : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        thread_ = std::thread([this, ms] {
            if (WaitForSingleObject(done_, ms) == WAIT_TIMEOUT) TerminateProcess(GetCurrentProcess(), 0);
        });
    }
    ~ShutdownWatchdog() {
        SetEvent(done_);
        thread_.join();
        CloseHandle(done_);
    }
    ShutdownWatchdog(const ShutdownWatchdog&) = delete;
    ShutdownWatchdog& operator=(const ShutdownWatchdog&) = delete;

private:
    HANDLE      done_;
    std::thread thread_;
};

} // namespace

// ---------------------------------------------------------------------------
// Vòng đời
// ---------------------------------------------------------------------------

MainWindow::MainWindow() = default;

MainWindow::~MainWindow() {
    if (editFont_) DeleteObject(editFont_);
}

bool MainWindow::Create(int showCmd, std::vector<Path> openPaths, bool freshWindow, std::optional<RECT> placeAt,
                        std::optional<uint64_t> workspace) {
    showCmd_ = showCmd;
    initialPaths_ = std::move(openPaths);
    freshWindow_ = freshWindow;
    placeAt_ = placeAt;
    startWorkspace_ = workspace;
    session_ = LoadSession(env_.UserDataDirectory().Join("session.txt"));
    workspaces_ = LoadWorkspaces(env_.UserDataDirectory().Join("workspaces.txt"));

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = StaticProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(kAppIconId));
    const UINT systemDpi = GetDpiForSystem();
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
                                               GetSystemMetricsForDpi(SM_CXSMICON, systemDpi),
                                               GetSystemMetricsForDpi(SM_CYSMICON, systemDpi), LR_DEFAULTCOLOR));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(0, kClassName, L"ExplorerPlus", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            1280, 800, nullptr, nullptr, instance, this);
    if (!hwnd_) return false;
    // Áp dụng WM_NCCALCSIZE (bỏ thanh tiêu đề chuẩn) ngay lập tức.
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    if (placeAt_) {   // cửa sổ tách ra từ tab: đặt tại chỗ thả
        const RECT& r = *placeAt_;
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(hwnd_, SW_SHOWNORMAL);
        SetForegroundWindow(hwnd_);
    } else if (session_.placement) {
        WINDOWPLACEMENT wp = ToWin32(*session_.placement);
        if (showCmd_ == SW_SHOWMINIMIZED || showCmd_ == SW_MINIMIZE) wp.showCmd = static_cast<UINT>(showCmd_);
        else if (wp.showCmd != SW_SHOWMAXIMIZED) wp.showCmd = SW_SHOWNORMAL;
        SetWindowPlacement(hwnd_, &wp);
    } else {
        ShowWindow(hwnd_, showCmd_);
    }
    UpdateWindow(hwnd_);
    return true;
}

void MainWindow::OnCreated() {
    dpi_ = GetDpiForWindow(hwnd_);
    ApplyTheme();
    RecreateEditFont();
    renderer_.Initialize(hwnd_, static_cast<float>(dpi_));

    host_.Attach(hwnd_);
    // Mỗi tab lấy kiểu sắp xếp riêng của thư mục nó mở (folders.txt) — nạp trước khi tạo tab đầu tiên.
    folderPrefs_ = LoadFolderPrefs(FolderPrefsFile(), FolderKeyFn());
    AppControllerOptions appOptions;
    appOptions.tabs.sortForFolder = [this](const Path& dir) { return SortForFolder(dir); };
    app_ = std::make_unique<AppController>(fs_, watcher_, host_, &laneLock_, appOptions);
    tabs_ = &app_->Tabs();
    jobs_ = app_->Jobs();
    jobs_->SetConflictHandler([this](const ConflictRequest& r, ConflictReply reply) { OnConflict(r, std::move(reply)); });
    // Ctrl+Z (MainWindow::Undo): job hoàn tác hiện trong hộp thoại tiến độ như mọi job.
    app_->SetUndoSubmittedHandler([this](JobId id, const JobRequest& r) {
        const std::vector<Path>& shown = r.type == JobType::Restore ? r.targets : r.sources;
        Path target;
        if (!r.targets.empty())
            if (auto parent = r.targets.front().Parent()) target = *parent;
        jobTitles_[id] = JobTitle(r.type, shown, target);
        UpdateShutdownBlock();
        InvalidateRect(hwnd_, nullptr, FALSE);
    });
    // Icon / thumbnail xếp hàng theo vùng I/O: icon của file trên share chết không giữ icon của SSD lại.
    icons_ = std::make_unique<IconCache>(iconProvider_, host_, [this](const Path& p) { return fs_.IoDomain(p); });
    runner_ = std::make_unique<BackgroundRunner>();
    shellOps_ = std::make_unique<ShellFileOperations>(hwnd_, kShellOpDoneMessage);
    shellWindow_.Attach(hwnd_, [this](const Path& dir, const std::wstring& name, bool deselectOthers) {
        OnShellSelectItem(dir, name, deselectOthers);
    });

    // Khôi phục phiên làm việc.
    showHidden_ = session_.showHidden;
    dualPane_ = session_.dualPane;
    showSidebar_ = session_.showSidebar;
    showExtensions_ = session_.showExtensions;
    showPreview_ = session_.showPreview;
    viewMode_ = static_cast<ViewMode>(std::clamp(session_.viewMode, 0, 3));
    // Độ rộng cột: định dạng cũ (Tên / Kích thước / Ngày sửa), rồi định dạng mới theo id cột.
    const int legacy[3] = {kColName, kColSize, kColModified};
    for (int c = 0; c < 3; ++c)
        if (session_.columns[c] >= MinColumnWidth(legacy[c])) colWidth_[legacy[c]] = session_.columns[c];
    for (int c = 0; c < kColumnCount; ++c)
        if (session_.columnWidths[c] >= MinColumnWidth(c)) colWidth_[c] = session_.columnWidths[c];
    if (session_.columnOrder) {
        std::vector<int> order{kColName};   // cột Tên luôn hiện, luôn đứng đầu
        for (int c : *session_.columnOrder)
            if (c > kColName && c < kColumnCount && std::find(order.begin(), order.end(), c) == order.end())
                order.push_back(c);
        columns_ = std::move(order);
    }
    if (session_.previewWidth > 0) previewWidth_ = session_.previewWidth;
    if (session_.sidebarCollapsed) sidebarCollapsed_ = *session_.sidebarCollapsed & ((1u << kSectionCount) - 1);
    // Cài đặt dùng chung (settings.txt). Chưa có file: chuyển từ session.txt kiểu cũ (≤ 0.8.0) một lần.
    SharedSettings shared;
    if (!ReadSharedSettings(SharedSettingsFile(), shared)) {
        if (session_.hasLegacy) shared = session_.legacy;
        const Path dataDir = env_.UserDataDirectory();
        if (!dataDir.Empty()) {
            (void)fs_.MakeDirectory(dataDir);
            WriteSharedSettings(SharedSettingsFile(), shared);
        }
    }
    LoadSharedFields(shared);
    // Copy tới ổ mạng / cloud đi qua file tạm "*.eptmp" có ghi nhật ký (Win32FileSystem::Copy). Dọn file tạm mà
    // lần trước bỏ dở (app bị tắt, mất mạng) — trên vùng riêng vì có thể phải chờ share chưa nối lại.
    if (const Path dataDir = env_.UserDataDirectory(); !dataDir.Empty()) {
        (void)fs_.MakeDirectory(dataDir);
        fs_.SetStagingJournalDir(dataDir.Join("staging"));
        runner_->Post(kCleanupDomain, [this] { fs_.CleanupStaging(); });
    }

    if (freshWindow_) dualPane_ = false;   // cửa sổ tách ra: một panel, chỉ các tab được truyền vào
    std::vector<SessionTab> startTabs = freshWindow_ ? std::vector<SessionTab>{} : session_.tabs;
    if (startWorkspace_) {   // --workspace=<id>: chỉ các tab của workspace (hai panel nếu nó có tab bên phải)
        if (const Workspace* w = workspaces_.Find(*startWorkspace_)) {
            startTabs = w->tabs;
            dualPane_ = std::any_of(startTabs.begin(), startTabs.end(),
                                    [](const SessionTab& t) { return t.side == PaneSide::Right; });
            currentWorkspace_ = w->id;
        }
    }
    std::optional<TabId> active[2];
    for (const SessionTab& t : startTabs) {
        const TabId id = tabs_->NewTab(t.side, t.path);
        if (showHidden_) {
            FilterSpec f;
            f.showHidden = true;
            tabs_->SetFilter(id, f);
        }
        if (t.active) active[static_cast<int>(t.side)] = id;
    }
    const Path home = env_.HomeDirectory();
    // Thư mục Home chỉ khi không có tab nào khác sẽ mở (cửa sổ tách ra từ tab chỉ có đúng tab đó).
    if (tabs_->State().Pane(PaneSide::Left).tabs.empty() && initialPaths_.empty()) NewTab(PaneSide::Left, home, false);
    if (dualPane_ && tabs_->State().Pane(PaneSide::Right).tabs.empty()) NewTab(PaneSide::Right, home, false);
    for (int s = 0; s < 2; ++s)
        if (active[s]) tabs_->ActivateTab(*active[s]);
    tabs_->SetActivePane(dualPane_ ? session_.activePane : PaneSide::Left);
    for (const Path& p : initialPaths_) OpenTab(ActiveSide(), p, true);

    window_handoff::MarkActive(hwnd_);   // cửa sổ mới nhất nhận thư mục mở từ ngoài, kể cả khi chưa từng được kích hoạt
    ReloadPlaces();
    SetTimer(hwnd_, kDrivesTimer, 30000, nullptr);

    // Nhận file kéo từ Explorer / panel khác.
    DropTarget::Callbacks cb;
    cb.over = [this](POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths) {
        return OnDragOver(pt, keys, allowed, paths);
    };
    cb.leave = [this] { OnDragLeave(); };
    cb.drop = [this](POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths) {
        return OnDrop(pt, keys, allowed, paths);
    };
    cb.overTab = [this](POINTL pt, const TabDragInfo& tab) { return OnTabDragOver(pt, tab); };
    cb.dropTab = [this](POINTL pt, const TabDragInfo& tab) { return OnTabDrop(pt, tab); };
    cb.shellOver = [this](POINTL pt) { return ShellDropFolder(pt, false); };
    cb.shellDrop = [this](POINTL pt) { return ShellDropFolder(pt, true); };
    dropTarget_ = new DropTarget(hwnd_, std::move(cb));
    if (FAILED(RegisterDragDrop(hwnd_, dropTarget_))) {
        dropTarget_->Release();
        dropTarget_ = nullptr;
    }
    // Theo clipboard để vẽ mờ các mục bị cắt (ở app này hay ở Explorer).
    clipboardListener_ = AddClipboardFormatListener(hwnd_) != FALSE;
    ReadCutMarks();
    UpdateJumpListNow();   // Quick access về sau (ReloadPlaces) thì dựng lại lần nữa
}

bool MainWindow::OnClose() {
    if (backgroundMode_) return false;   // đã ẩn, đang chờ thao tác xong
    if (!HasActiveOperations()) {
        SaveSessionNow();
        return true;
    }
    // Không bao giờ đóng âm thầm khi đang copy: mặc định là chạy tiếp ở nền.
    enum { kKeep = 100, kCancelQuit = 101 };
    const bool shellRunning = shellOps_ && shellOps_->Active() > 0;
    const TASKDIALOG_BUTTON buttons[] = {
        {kKeep, L"Keep running in the background\nThe window closes now; the app exits by itself when the "
                L"operations finish."},
        {kCancelQuit, shellRunning ? L"Cancel my operations and quit\nOperations in Windows progress windows "
                                     L"can only be cancelled there; the app waits for them."
                                   : L"Cancel the operations and quit"},
    };
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = hwnd_;
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW | TDF_USE_COMMAND_LINKS;
    cfg.pszWindowTitle = L"ExplorerPlus";
    cfg.pszMainIcon = TD_WARNING_ICON;
    cfg.pszMainInstruction = L"File operations are still running";
    cfg.pButtons = buttons;
    cfg.cButtons = ARRAYSIZE(buttons);
    cfg.nDefaultButton = kKeep;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    int button = IDCANCEL;
    TaskDialogIndirect(&cfg, &button, nullptr, nullptr);
    if (button == kCancelQuit) {
        if (jobs_) jobs_->CancelAll();
        if (!(shellOps_ && shellOps_->Active() > 0) && !conflictDialogOpen_) {
            SaveSessionNow();
            return true;
        }
        EnterBackgroundMode();
        return false;
    }
    if (button == kKeep) EnterBackgroundMode();
    return false;
}

bool MainWindow::HasActiveOperations() const {
    return (jobs_ && jobs_->HasActiveJobs()) || (shellOps_ && shellOps_->Active() > 0) || !conflicts_.empty() ||
           conflictDialogOpen_;
}

HWND MainWindow::DialogOwner() const {
    return backgroundMode_ && progress_.Hwnd() ? progress_.Hwnd() : hwnd_;
}

void MainWindow::EnterBackgroundMode() {
    SaveSessionNow();
    backgroundMode_ = true;
    shellWindow_.Revoke();   // cửa sổ sắp ẩn: "Show in folder" không được chọn vào đây nữa
    shellWantPath_ = Path();
    edit_.Cancel();
    UpdateProgressDialog();          // tạo hộp thoại nếu chưa có
    progress_.SetBackground(true);   // nút taskbar + ghi chú; vẫn hiện khi cửa sổ chính bị ẩn
    ShowWindow(hwnd_, SW_HIDE);
    SetTimer(hwnd_, kBackgroundTimer, 300, nullptr);
    CheckBackgroundDone();
}

void MainWindow::CheckBackgroundDone() {
    UpdateShutdownBlock();
    if (!backgroundMode_) return;
    if (HasActiveOperations()) {
        UpdateProgressDialog();
        return;
    }
    // Hộp thoại xung đột đang mở thì chưa được huỷ cửa sổ (đang ở trong vòng lặp modal của nó).
    KillTimer(hwnd_, kBackgroundTimer);
    PostMessageW(hwnd_, kBackgroundDoneMessage, 0, 0);
}

// Đăng xuất / tắt máy khi đang copy: Windows hiện lý do và cho người dùng chọn chờ.
void MainWindow::UpdateShutdownBlock() {
    const bool busy = HasActiveOperations();
    if (busy == shutdownBlocked_) return;
    shutdownBlocked_ = busy;
    if (busy) ShutdownBlockReasonCreate(hwnd_, L"ExplorerPlus is still copying, moving or deleting files.");
    else ShutdownBlockReasonDestroy(hwnd_);
}

void MainWindow::UpdateProgressDialog() {
    constexpr ULONGLONG kShowDelay = 300;   // ms: copy/move nhỏ xong trước khi hộp thoại kịp hiện
    const std::vector<JobProgress> all = jobs_ ? jobs_->Snapshot() : std::vector<JobProgress>{};
    const size_t shellOps = shellOps_ ? shellOps_->Active() : 0;
    const ULONGLONG now = GetTickCount64();

    std::vector<JobProgress> active;
    bool due = false;
    std::map<JobId, ULONGLONG> seen;
    for (const JobProgress& j : all) {
        if (IsFinished(j.state)) continue;
        active.push_back(j);
        auto it = jobSeen_.find(j.id);
        const ULONGLONG first = it != jobSeen_.end() ? it->second : now;
        seen[j.id] = first;
        if (now - first >= kShowDelay || j.state == JobState::WaitingForUser) due = true;
    }
    jobSeen_ = std::move(seen);
    for (auto it = jobTitles_.begin(); it != jobTitles_.end();) {   // bỏ tiêu đề của job đã bị xoá khỏi danh sách
        const bool known = std::any_of(all.begin(), all.end(), [&](const JobProgress& j) { return j.id == it->first; });
        it = known ? std::next(it) : jobTitles_.erase(it);
    }

    const bool want = backgroundMode_ ? (!active.empty() || shellOps > 0) : (due || (progress_.Visible() && !active.empty()));
    if (!want) {
        progress_.Destroy();
        return;
    }
    progress_.SetAvoid(conflictHwnd_);   // hộp thoại trùng tên đang mở: xếp dưới nó
    if (!progress_.Visible()) {
        ProgressDialog::Callbacks cb;
        cb.pause = [this](JobId id, bool pause) {
            if (!jobs_) return;
            if (pause) jobs_->Pause(id);
            else jobs_->Resume(id);
            UpdateProgressDialog();
        };
        cb.cancel = [this](JobId id) {
            if (jobs_) jobs_->Cancel(id);
        };
        cb.cancelAll = [this] {
            if (jobs_) jobs_->CancelAll();
        };
        cb.openFolder = [this](const Path& dir) {
            if (backgroundMode_ || !tabs_) {   // cửa sổ chính đã đóng, chỉ chờ job: mở như từ ngoài app
                SpawnProcess(QuoteArgument(win32::ToShellPath(dir)));
                return;
            }
            OpenPathsFromOutside({dir});
        };
        progress_.SetCallbacks(std::move(cb));
        if (!progress_.Create(hwnd_)) return;
        if (backgroundMode_) progress_.SetBackground(true);
    }
    progress_.Update(active, jobTitles_, shellOps);
}

JobTitleParts MainWindow::JobTitle(JobType type, const std::vector<Path>& sources, const Path& target) const {
    const bool one = sources.size() == 1;
    const JobTitlePart what{one ? L"\"" + TabTitle(sources[0]) + L"\"" : std::to_wstring(sources.size()) + L" items",
                            Path(), one};
    Path fromDir;
    if (!sources.empty())
        if (auto parent = sources[0].Parent()) fromDir = *parent;
    const auto folder = [this](const Path& dir) { return JobTitlePart{FolderLabel(dir), dir, true}; };
    const auto text = [](const wchar_t* s) { return JobTitlePart{s}; };
    JobTitleParts parts;
    switch (type) {
    case JobType::Copy: parts = {text(L"Copying "), what}; break;
    case JobType::Move:
    case JobType::Trash: parts = {text(L"Moving "), what}; break;
    case JobType::Delete: parts = {text(L"Permanently deleting "), what}; break;
    case JobType::Rename: parts = {text(L"Renaming "), what}; break;
    case JobType::Restore: parts = {text(L"Restoring "), what}; break;   // sources: chỗ cũ (tên gốc), không phải $R…
    }
    if (type == JobType::Restore) {
        parts.push_back(text(L" from the Recycle Bin"));
        if (!fromDir.Empty()) {
            parts.push_back(text(L" to "));
            parts.push_back(folder(fromDir));
        }
        return parts;
    }
    if (!fromDir.Empty()) {
        parts.push_back(text(type == JobType::Rename ? L" in " : L" from "));
        parts.push_back(folder(fromDir));
    }
    if (type == JobType::Copy || type == JobType::Move) {
        parts.push_back(text(L" to "));
        parts.push_back(folder(target));
    } else if (type == JobType::Trash) {
        parts.push_back(text(L" to the Recycle Bin"));
    }
    return parts;
}

void MainWindow::ApplySettings(const SettingsValues& v) {
    confirmTrash_ = v.confirmTrash;
    windowsFileDialogs_ = v.windowsFileDialogs;
    useCompactMenu_ = v.compactMenu;
    contextMenuItems_ = v.contextMenuItems;
    SetColumnVisible(kColType, v.showTypeColumn);
    SetColumnVisible(kColSize, v.showSizeColumn);
    SetColumnVisible(kColModified, v.showModifiedColumn);
    // Đường dẫn bỏ qua: mỗi dòng một mục, bỏ dòng trống.
    recentIgnorePaths_.clear();
    std::wstring line;
    for (size_t i = 0; i <= v.recentIgnorePaths.size(); ++i) {
        const wchar_t c = i < v.recentIgnorePaths.size() ? v.recentIgnorePaths[i] : L'\n';
        if (c == L'\r') continue;
        if (c != L'\n') {
            line.push_back(c);
            continue;
        }
        while (!line.empty() && (line.back() == L' ' || line.back() == L'\t')) line.pop_back();
        size_t start = 0;
        while (start < line.size() && (line[start] == L' ' || line[start] == L'\t')) ++start;
        if (start < line.size()) recentIgnorePaths_.push_back(win32::Narrow(line.substr(start)));
        line.clear();
    }
    recentIgnoreTypes_ = win32::Narrow(v.recentIgnoreTypes);
    recentShow_ = v.recentShow;
    recentCount_ = v.recentCount;
    ApplyRecentFilter();
    workspacesEnabled_ = v.workspacesEnabled;
    workspaceMaxTabs_ = std::clamp(v.workspaceMaxTabs, 1, kWorkspaceTabsLimit);
    jumpListSources_ = v.jumpListSources;
    jumpShortcuts_.clear();
    for (const std::wstring& s : v.jumpShortcuts) {
        const Path p = ParseUserPath(s);
        if (!p.Empty() && !IsJumpShortcut(p)) jumpShortcuts_.push_back(p);
    }
    // Workspaces: thứ tự mới, bật / tắt, mục đã xoá (tab không đổi trong Cài đặt).
    ReloadWorkspaces();   // bản mới nhất trên đĩa (cửa sổ khác có thể vừa lưu)
    std::vector<Workspace> reordered;
    for (const SettingsWorkspace& sw : v.workspaces) {
        if (Workspace* w = workspaces_.Find(sw.id)) {
            w->enabled = sw.enabled;
            reordered.push_back(*w);
        }
    }
    // Workspace được lưu ở cửa sổ khác trong lúc hộp thoại đang mở: giữ lại, xếp cuối.
    for (const Workspace& w : workspaces_.items)
        if (std::none_of(v.workspaces.begin(), v.workspaces.end(), [&](const SettingsWorkspace& sw) { return sw.id == w.id; }) &&
            w.id >= v.nextWorkspaceId)
            reordered.push_back(w);
    bool changed = reordered.size() != workspaces_.items.size();
    for (size_t i = 0; !changed && i < reordered.size(); ++i)
        changed = reordered[i].id != workspaces_.items[i].id || reordered[i].enabled != workspaces_.items[i].enabled;
    if (changed) {
        workspaces_.items = std::move(reordered);
        if (currentWorkspace_ && !workspaces_.Find(*currentWorkspace_)) currentWorkspace_.reset();
        StoreWorkspaces();
    }
    UpdateJumpListNow();
    InvalidateRect(hwnd_, nullptr, FALSE);
}


void MainWindow::SaveSessionNow() {
    if (!tabs_) return;
    FlushFolderPrefs();   // số lần mở thư mục được gộp lại, chỉ ghi ở đây
    Session s;
    s.activePane = ActiveSide();
    s.showHidden = showHidden_;
    s.dualPane = dualPane_;
    s.showSidebar = showSidebar_;
    s.showExtensions = showExtensions_;
    s.showPreview = showPreview_;
    s.viewMode = static_cast<int>(viewMode_);
    for (int c = 0; c < kColumnCount; ++c) s.columnWidths[c] = colWidth_[c];
    s.columnOrder = columns_;
    s.previewWidth = previewWidth_;
    s.sidebarCollapsed = sidebarCollapsed_;
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (GetWindowPlacement(hwnd_, &wp)) s.placement = FromWin32(wp);
    for (int side = 0; side < 2; ++side) {
        const PaneState& pane = tabs_->State().Pane(static_cast<PaneSide>(side));
        for (size_t i = 0; i < pane.tabs.size(); ++i) {
            if (pane.tabs[i].currentPath.Empty()) continue;
            s.tabs.push_back(SessionTab{static_cast<PaneSide>(side), pane.tabs[i].currentPath, i == pane.activeTab});
        }
    }
    const Path dir = env_.UserDataDirectory();
    if (dir.Empty()) return;
    (void)fs_.MakeDirectory(dir);   // đã tồn tại cũng được
    SaveSession(dir.Join("session.txt"), s);
}

void MainWindow::OnDestroy() {
    window_handoff::Unmark(hwnd_);
    shellWindow_.Revoke();
    if (clipboardListener_) {
        RemoveClipboardFormatListener(hwnd_);
        clipboardListener_ = false;
    }
    // Trước khi giải phóng tabs_/jobs_: callback kéo-thả dùng chúng.
    if (dropTarget_) {
        RevokeDragDrop(hwnd_);
        dropTarget_->Release();
        dropTarget_ = nullptr;
    }
    edit_.Cancel();
    media_.reset();   // trước renderer: giữ thiết bị D3D11 và texture của nó
    KillTimer(hwnd_, kJobTimer);
    KillTimer(hwnd_, kClearJobsTimer);
    KillTimer(hwnd_, kDrivesTimer);
    KillTimer(hwnd_, kBackgroundTimer);
    KillTimer(hwnd_, kLoadingTimer);
    loadingTimer_ = false;
    progress_.Destroy();
    if (shutdownBlocked_) ShutdownBlockReasonDestroy(hwnd_);
    shellOps_.reset();   // chờ thao tác Windows còn chạy (không huỷ được từ ngoài)
    // Thứ tự: job (huỷ thao tác đang chạy) → tab → VirtualFS → icon → runner → host.
    // jobs_ KHÔNG nằm trong vùng canh giờ: phải chờ thao tác ghi dừng hẳn và file ghi dở được dọn.
    jobs_ = nullptr;
    if (app_) app_->StopJobs();
    {
        // Từ đây chỉ còn dừng các luồng đọc (liệt kê, icon, tìm kiếm, việc lẻ). Một luồng kẹt trong lời gọi OS
        // ở ổ mạng chết không huỷ được và giữ tiến trình hàng chục giây: hết hạn thì kết thúc tiến trình luôn
        // (phiên đã lưu trong OnClose / EnterBackgroundMode, không còn gì đang ghi).
        ShowWindow(hwnd_, SW_HIDE);
        ShutdownWatchdog watchdog(kShutdownGraceMs);
        search_.Shutdown();
        ShutdownPaneSearches();
        tabs_ = nullptr;
        app_.reset();
        icons_.reset();
        runner_.reset();
    }
    host_.Detach();
    PostQuitMessage(0);
}

void MainWindow::ApplyTheme() {
    theme_ = MakeTheme(SystemPrefersDark());
    const BOOL dark = theme_.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::RecreateEditFont() {
    if (editFont_) DeleteObject(editFont_);
    editFont_ = CreateFontW(-MulDiv(13, static_cast<int>(dpi_), 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH, L"Segoe UI");
}

void MainWindow::OnDpiChanged(UINT dpi, const RECT* suggested) {
    dpi_ = dpi;
    edit_.Cancel();
    RecreateEditFont();
    renderer_.SetDpi(static_cast<float>(dpi));
    if (icons_) icons_->Clear();
    if (suggested)
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

RECT MainWindow::ToPx(const D2D1_RECT_F& r) const {
    const float s = Scale();
    return RECT{static_cast<LONG>(r.left * s), static_cast<LONG>(r.top * s), static_cast<LONG>(r.right * s),
                static_cast<LONG>(r.bottom * s)};
}

POINT MainWindow::ToScreen(float x, float y) const {
    POINT p{static_cast<LONG>(x * Scale()), static_cast<LONG>(y * Scale())};
    ClientToScreen(hwnd_, &p);
    return p;
}

std::wstring MainWindow::FolderLabel(const Path& path) const {
    if (!path.IsRoot()) return TabTitle(path);
    for (const DriveInfo& d : drives_)
        if (SamePathCI(d.root.Str(), path.Str()) && !d.displayName.empty()) return win32::Widen(d.displayName);
    std::wstring s = DisplayPath(path);   // "C:\" hoặc "\\server\share\"
    if (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

std::wstring MainWindow::DisplayName(std::string_view name, bool isDirectory) const {
    std::wstring w = win32::Widen(name);
    if (isDirectory) return w;
    const size_t dot = w.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return w;
    // Shortcut (.lnk): Explorer luôn ẩn đuôi, kể cả khi đang bật "File name extensions".
    const bool shortcut = _wcsicmp(w.c_str() + dot, L".lnk") == 0;
    return (showExtensions_ && !shortcut) ? w : w.substr(0, dot);
}

// ---------------------------------------------------------------------------
// Khung cửa sổ tự vẽ: tab nằm trên thanh tiêu đề
// ---------------------------------------------------------------------------

int MainWindow::ResizeBorderPx() const {
    return GetSystemMetricsForDpi(SM_CYFRAME, dpi_) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
}

// Giữ viền trái/phải/dưới chuẩn của Windows (bóng đổ, kéo đổi cỡ, góc bo Windows 11),
// chỉ bỏ thanh tiêu đề: vùng client kéo lên tới mép trên cửa sổ.
LRESULT MainWindow::OnNcCalcSize(WPARAM wp, LPARAM lp) {
    if (!wp) return DefWindowProcW(hwnd_, WM_NCCALCSIZE, wp, lp);
    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
    const LONG originalTop = params->rgrc[0].top;
    const LRESULT r = DefWindowProcW(hwnd_, WM_NCCALCSIZE, wp, lp);
    if (r != 0) return r;
    params->rgrc[0].top = originalTop;
    // Khi phóng to, Windows đặt cửa sổ tràn ra ngoài màn hình đúng bằng độ dày viền.
    if (IsZoomed(hwnd_)) params->rgrc[0].top += ResizeBorderPx();
    return 0;
}

LRESULT MainWindow::OnNcHitTest(LPARAM lp) {
    // Viền trái/phải/dưới do Windows xử lý.
    const LRESULT def = DefWindowProcW(hwnd_, WM_NCHITTEST, 0, lp);
    if (def != HTCLIENT) return def;

    POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(hwnd_, &pt);
    // Viền trên (đã bị gộp vào client) — kéo để đổi chiều cao.
    if (!IsZoomed(hwnd_) && pt.y < ResizeBorderPx()) {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        const int corner = ResizeBorderPx() * 2;
        if (pt.x < corner) return HTTOPLEFT;
        if (pt.x >= rc.right - corner) return HTTOPRIGHT;
        return HTTOP;
    }

    const float x = static_cast<float>(pt.x) / Scale();
    const float y = static_cast<float>(pt.y) / Scale();
    if (y >= kTitleHeight || !tabs_) return HTCLIENT;
    ComputeLayout();
    switch (HitTest(x, y).kind) {
    case HitKind::CaptionMin: return HTMINBUTTON;
    case HitKind::CaptionMax: return HTMAXBUTTON;   // Windows 11 hiện Snap Layouts khi rê chuột
    case HitKind::CaptionClose: return HTCLOSE;
    case HitKind::AppIcon: return HTSYSMENU;        // bấm: menu hệ thống; nháy đúp: đóng
    case HitKind::Caption: return HTCAPTION;        // kéo cửa sổ, nháy đúp để phóng to, chuột phải: menu hệ thống
    default: return HTCLIENT;                       // tab, nút "+", nút panel
    }
}

// ---------------------------------------------------------------------------
// Window proc
// ---------------------------------------------------------------------------

LRESULT CALLBACK MainWindow::StaticProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Proc(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MainWindow::Proc(UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT shellResult = 0;
    if (HandleShellMenuMessage(msg, wp, lp, &shellResult)) return shellResult;

    const auto dipX = [&] { return static_cast<float>(GET_X_LPARAM(lp)) / Scale(); };
    const auto dipY = [&] { return static_cast<float>(GET_Y_LPARAM(lp)) / Scale(); };
    const auto screenToDip = [&](float& x, float& y) {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &p);
        x = static_cast<float>(p.x) / Scale();
        y = static_cast<float>(p.y) / Scale();
    };
    const auto isCaptionButton = [](WPARAM ht) { return ht == HTMINBUTTON || ht == HTMAXBUTTON || ht == HTCLOSE; };

    if (msg == kSettingsChangedMessage && msg != 0) {
        ReloadSharedSettings();
        return 0;
    }
    if (msg == kWorkspacesChangedMessage && msg != 0) {
        ReloadWorkspaces();
        UpdateJumpListNow();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    switch (msg) {
    case WM_CREATE:
        OnCreated();
        return 0;
    case WM_CLOSE:
        if (OnClose()) DestroyWindow(hwnd_);
        return 0;
    case WM_QUERYENDSESSION:
        UpdateShutdownBlock();
        return HasActiveOperations() ? FALSE : TRUE;
    case kShellOpDoneMessage:
        CheckBackgroundDone();
        return 0;
    case kBackgroundDoneMessage:
        if (backgroundMode_ && !HasActiveOperations()) {
            progress_.Destroy();
            DestroyWindow(hwnd_);
        } else if (backgroundMode_) {
            SetTimer(hwnd_, kBackgroundTimer, 300, nullptr);   // có việc mới chen vào: chờ tiếp
        }
        return 0;
    case WM_DESTROY:
        OnDestroy();
        return 0;

    // --- Khung cửa sổ ---
    case WM_NCCALCSIZE:
        return OnNcCalcSize(wp, lp);
    case WM_NCHITTEST:
        return OnNcHitTest(lp);
    case WM_COPYDATA: {   // instance mới mở thư mục từ ngoài app: thêm tab ở đây (WindowHandoff.h)
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        const auto paths = data ? window_handoff::ReadPaths(*data) : std::nullopt;
        if (!paths || !tabs_ || backgroundMode_) return FALSE;
        std::vector<Path> parsed;
        for (const std::wstring& s : *paths) parsed.push_back(ParseUserPath(s));
        OpenPathsFromOutside(parsed);
        return TRUE;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) window_handoff::MarkActive(hwnd_);
        // Ô sửa tên là popup riêng: khi nó nhận focus, cửa sổ chính vẫn vẽ như đang active.
        windowActive_ = LOWORD(wp) != WA_INACTIVE ||
                        (edit_.Visible() && reinterpret_cast<HWND>(lp) == edit_.Window()) ||
                        (searchEdit_.Visible() && reinterpret_cast<HWND>(lp) == searchEdit_.Window());
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_NCACTIVATE:
        if (!wp && (edit_.Visible() || searchEdit_.Visible())) return DefWindowProcW(hwnd_, WM_NCACTIVATE, TRUE, lp);
        break;
    case WM_MOVE:
        edit_.Cancel();   // ô sửa tên / ô tìm kiếm là popup, không tự đi theo cửa sổ chính
        searchEdit_.Hide();
        break;
    case WM_NCMOUSEMOVE: {
        if (!trackingNcMouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
            trackingNcMouse_ = TrackMouseEvent(&tme) != FALSE;
        }
        float x, y;
        screenToDip(x, y);
        if (tabs_) {
            ComputeLayout();
            SetHover(HitTest(x, y));
        }
        break;   // để Windows 11 xử lý Snap Layouts trên nút phóng to
    }
    case WM_NCMOUSELEAVE:
        trackingNcMouse_ = false;
        captionPressed_ = 0;
        if (hover_.kind == HitKind::CaptionMin || hover_.kind == HitKind::CaptionMax ||
            hover_.kind == HitKind::CaptionClose || hover_.kind == HitKind::Caption || hover_.kind == HitKind::AppIcon)
            SetHover(Hit{});
        break;
    case WM_NCLBUTTONDOWN:
        if (isCaptionButton(wp)) {
            captionPressed_ = wp;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_NCLBUTTONUP:
        if (isCaptionButton(wp)) {
            const WPARAM pressed = captionPressed_;
            captionPressed_ = 0;
            if (pressed == wp) {
                if (wp == HTMINBUTTON) ShowWindow(hwnd_, SW_MINIMIZE);
                else if (wp == HTMAXBUTTON) ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
                else PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && OnSetCursor()) return TRUE;
        break;

    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        Paint();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_SIZE:
        renderer_.Resize(LOWORD(lp), HIWORD(lp));
        edit_.Cancel();
        searchEdit_.Hide();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED:
        OnDpiChanged(HIWORD(wp), reinterpret_cast<const RECT*>(lp));
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = POINT{static_cast<LONG>(720 * Scale()), static_cast<LONG>(420 * Scale())};
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) ApplyTheme();
        break;
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) {   // cắm/rút USB
            ReloadPlaces();
            if (tabs_)   // tab đang ở This PC: liệt kê lại ổ đĩa
                for (int s = 0; s < 2; ++s)
                    for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
                        if (win32::IsThisPc(t.currentPath)) tabs_->Refresh(t.id);
        }
        break;
    case WM_TIMER:
        if (wp == kJobTimer) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateProgressDialog();
        }
        if (wp == kDrivesTimer) ReloadPlaces();
        if (wp == kLoadingTimer) InvalidateRect(hwnd_, nullptr, FALSE);   // Paint tự tắt timer khi hết tab đang tải
        if (wp == kMarqueeTimer) {
            if (!marquee_ || !marquee_->active || !KeyDown(VK_LBUTTON)) {
                KillTimer(hwnd_, kMarqueeTimer);
            } else if (ActiveTab(marquee_->pane)) {
                ComputeLayout();
                const PaneLayout& L = layout_[static_cast<int>(marquee_->pane)];
                const float pos = L.rowMajor ? marquee_->mouse.y : marquee_->mouse.x;
                const float lo = L.rowMajor ? L.list.top : L.list.left, hi = L.rowMajor ? L.list.bottom : L.list.right;
                const long dir = pos < lo ? -1 : pos > hi ? 1 : 0;
                if (dir) ScrollTo(marquee_->pane, static_cast<long>(L.topLine) + dir);
                UpdateMarquee();
            }
        }
        if (wp == kBackgroundTimer) CheckBackgroundDone();
        if (wp == kClearJobsTimer) {
            KillTimer(hwnd_, kClearJobsTimer);
            clearTimer_ = false;
            if (jobs_ && !jobs_->HasActiveJobs()) jobs_->ClearFinished();
        }
        return 0;
    case WM_CLIPBOARDUPDATE:   // ai cũng có thể đổi clipboard: cập nhật dấu mờ của các mục bị cắt
        ReadCutMarks();
        return 0;
    case Win32AppHost::kDispatchMessage:
        host_.Dispatch();
        return 0;
    case Win32AppHost::kRenderMessage:
        host_.OnRenderMessage();
        return 0;

    // --- Chuột ---
    case WM_LBUTTONDOWN:
        OnLButtonDown(dipX(), dipY(), wp);
        return 0;
    case WM_LBUTTONDBLCLK:
        OnLButtonDblClk(dipX(), dipY());
        return 0;
    case WM_LBUTTONUP:
        OnLButtonUp();
        return 0;
    case WM_MOUSEMOVE:
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            trackingMouse_ = TrackMouseEvent(&tme) != FALSE;
        }
        OnMouseMove(dipX(), dipY());
        return 0;
    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        if (hover_.kind != HitKind::None && hover_.kind != HitKind::CaptionMin &&
            hover_.kind != HitKind::CaptionMax && hover_.kind != HitKind::CaptionClose)
            SetHover(Hit{});
        return 0;
    case WM_RBUTTONUP:
        OnRButtonUp(dipX(), dipY());
        return 0;
    case WM_MBUTTONUP:
        OnMButtonUp(dipX(), dipY());
        return 0;
    case WM_XBUTTONUP:   // nút Back/Forward bên hông chuột
        OnXButtonUp(GET_XBUTTON_WPARAM(wp) == XBUTTON2, dipX(), dipY());
        return TRUE;
    case WM_APPCOMMAND: {   // phím Back/Forward trên bàn phím, chuột gửi qua driver
        const int cmd = GET_APPCOMMAND_LPARAM(lp);
        if (cmd == APPCOMMAND_BROWSER_BACKWARD || cmd == APPCOMMAND_BROWSER_FORWARD) {
            if (const TabState* tab = tabs_ ? ActiveTab() : nullptr) {
                if (cmd == APPCOMMAND_BROWSER_BACKWARD) tabs_->GoBack(tab->id);
                else tabs_->GoForward(tab->id);
            }
            return TRUE;
        }
        break;
    }
    case WM_MOUSEWHEEL: {
        float x, y;
        screenToDip(x, y);
        OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wp), x, y);
        return 0;
    }
    case WM_CONTEXTMENU:
        if (lp == static_cast<LPARAM>(-1)) {   // phím Menu / Shift+F10: menu tại mục đang focus
            const TabState* tab = ActiveTab();
            if (!tab) return 0;
            ComputeLayout();
            D2D1_RECT_F r = layout_[static_cast<int>(ActiveSide())].list;
            if (ActivePaneSearch(*tab)) {   // kết quả của ô tìm kiếm: menu của kết quả đang chọn
                if (SearchSelectedPath(*tab)) ShowSearchItemMenu(ActiveSide(), ToScreen(r.left + 40, r.top + 20));
                return 0;
            }
            if (tab->selection.focus) {
                if (auto row = RowOfEntry(*tab, *tab->selection.focus)) {
                    EnsureVisible(ActiveSide(), *row);
                    ComputeLayout();
                    r = ItemRect(ActiveSide(), *row);
                }
            }
            const POINT pt = ToScreen(r.left + 40, r.bottom);
            if (SelectedPaths(*tab).empty()) ShowBackgroundMenu(pt);
            else ShowItemMenu(pt);
            return 0;
        }
        break;   // chuột phải trên thanh tiêu đề: menu hệ thống của Windows

    // --- Bàn phím ---
    case WM_KEYDOWN:
        if (OnKeyDown(static_cast<UINT>(wp), false)) return 0;
        break;
    case WM_SYSKEYDOWN:
        if (OnKeyDown(static_cast<UINT>(wp), true)) return 0;
        break;
    case WM_SYSCHAR:   // Alt+D / Alt+P đã xử lý ở WM_SYSKEYDOWN; không để Windows kêu "bíp"
        if (wp == 'd' || wp == 'D' || wp == 'p' || wp == 'P' || wp == '\r') return 0;
        break;
    case WM_CHAR:
        OnChar(static_cast<wchar_t>(wp));
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Tra cứu
// ---------------------------------------------------------------------------

const TabState* MainWindow::ActiveTab(PaneSide side) const {
    if (!tabs_) return nullptr;
    const PaneState& pane = tabs_->State().Pane(side);
    if (pane.tabs.empty()) return nullptr;
    return &pane.tabs[std::min(pane.activeTab, pane.tabs.size() - 1)];
}

std::optional<size_t> MainWindow::RowOfEntry(const TabState& tab, uint32_t entry) const {
    return ::RowOfEntry(tab.view, entry);
}

Path MainWindow::EntryPath(const TabState& tab, uint32_t entry) const {
    const DirectorySnapshot& s = *tab.view.snapshot;
    return win32::ChildPath(tab.currentPath, s.Name(s.entries[entry]));
}

// Lên một cấp. Từ thư mục gốc của một ổ có ký tự → This PC (giống Explorer), chọn sẵn ổ vừa rời.
void MainWindow::GoUp(const TabState& tab) {
    const Path& p = tab.currentPath;
    if (p.IsRoot() && p.Str().size() >= 2 && p.Str()[1] == ':') {
        const TabId id = tab.id;
        tabs_->Navigate(id, win32::ThisPcPath());
        ExpectSelection(id, p.Str().substr(0, 2), win32::ThisPcPath());
        return;
    }
    tabs_->GoUp(tab.id);
}

std::vector<Path> MainWindow::SelectedPaths(const TabState& tab) const {
    std::vector<Path> out;
    if (!tab.view.snapshot) return out;
    const auto& entries = tab.selection.entries;
    if (!entries.empty()) {
        for (uint32_t e : entries)
            if (e < tab.view.snapshot->entries.size()) out.push_back(EntryPath(tab, e));
    } else if (tab.selection.focus && *tab.selection.focus < tab.view.snapshot->entries.size()) {
        out.push_back(EntryPath(tab, *tab.selection.focus));
    }
    return out;
}

