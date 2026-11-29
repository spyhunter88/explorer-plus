// Vòng đời, window proc, khung cửa sổ tự vẽ, bàn phím/chuột, lệnh và hộp thoại của MainWindow.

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

float MinColumnWidth(int column);   // MainWindowPaint.cpp

namespace {

constexpr UINT_PTR kJobTimer = 1;
constexpr UINT_PTR kClearJobsTimer = 2;
constexpr UINT_PTR kDrivesTimer = 3;   // cập nhật dung lượng ổ đĩa định kỳ
constexpr UINT_PTR kBackgroundTimer = 4;   // chế độ chạy nền: cập nhật tiến độ, kiểm tra đã xong chưa
constexpr UINT_PTR kMarqueeTimer = 5;      // kéo khung chọn ra ngoài danh sách: tự cuộn
constexpr UINT kShellOpDoneMessage = WM_APP + 20;      // ShellFileOperations báo xong một thao tác
constexpr UINT kBackgroundDoneMessage = WM_APP + 21;   // chạy nền xong hết → huỷ cửa sổ, thoát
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

constexpr float kTitleHeight = 40;     // phải khớp MainWindowPaint.cpp
constexpr size_t kPreviewTextBytes = 32 * 1024;
constexpr size_t kPreviewTextLines = 400;
constexpr size_t kPreviewSvgBytes = 4 * 1024 * 1024;   // SVG lớn hơn: không vẽ (chỉ icon)

constexpr UINT kAppIconId = 1;          // app.rc
constexpr size_t kCrumbMenuMax = 60;    // số thư mục con tối đa trong menu › của ô địa chỉ

bool KeyDown(int vk) { return GetKeyState(vk) < 0; }

// So sánh đường dẫn không phân biệt hoa thường (theo quy tắc của hệ thống file Windows).
bool SamePathCI(std::string_view a, std::string_view b) {
    if (a.size() == b.size() && a == b) return true;
    const std::wstring wa = win32::Widen(a), wb = win32::Widen(b);
    return CompareStringOrdinal(wa.c_str(), static_cast<int>(wa.size()), wb.c_str(), static_cast<int>(wb.size()),
                                TRUE) == CSTR_EQUAL;
}

// `path` là `ancestor` hoặc nằm trong cây con của nó.
bool IsSameOrInside(const Path& path, const Path& ancestor) {
    const Utf8& p = path.Str();
    Utf8 prefix = ancestor.Str();
    if (SamePathCI(p, prefix)) return true;
    if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
    return p.size() > prefix.size() && SamePathCI(std::string_view(p).substr(0, prefix.size()), prefix);
}

// '&' trong menu Win32 là ký tự gạch chân phím tắt.
std::wstring MenuText(std::wstring s) {
    for (size_t i = s.find(L'&'); i != std::wstring::npos; i = s.find(L'&', i + 2)) s.insert(i, 1, L'&');
    return s;
}

void OpenInExplorer(BackgroundRunner& runner, const Path& path, bool select) {
    const std::wstring shellPath = win32::ToShellPath(path);
    runner.Post([shellPath, select] {
        if (select) {
            const std::wstring args = L"/select,\"" + shellPath + L"\"";
            ShellExecuteW(nullptr, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        } else {
            ShellExecuteW(nullptr, L"explore", shellPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    });
}

// Tên người dùng gõ khi đổi tên / tạo thư mục: quy tắc ở core/FileNames (kWindowsNameRules — đường dẫn \\?\ của
// Win32FileSystem không tự cắt khoảng trắng / dấu chấm cuối như Win32, sẽ tạo ra mục Shell không mở được).
// Trả về rỗng và đặt `error` nếu tên không hợp lệ.
std::wstring CleanFileName(const std::wstring& typed, std::wstring& error) {
    const CleanedName c = ::CleanFileName(win32::Narrow(typed), kWindowsNameRules);
    const std::wstring name = win32::Widen(c.name);
    switch (c.problem) {
    case NameProblem::None: return name;
    case NameProblem::Empty: error = L"The name cannot be empty."; break;
    case NameProblem::InvalidChar:
        error = L"A name cannot contain any of these characters: / \\ : * ? \" < > |";
        break;
    case NameProblem::Reserved: error = L"\"" + name + L"\" is a name reserved by Windows."; break;
    }
    return {};
}

// Phần tên được bôi sẵn khi đổi tên (đơn vị UTF-16 cho ô EDIT).
std::wstring StemSelectionEnd(const std::wstring& name, bool isDirectory) {
    const Utf8 utf8 = win32::Narrow(name);
    return win32::Widen(StemForRename(utf8, isDirectory));
}

// Đọc phần đầu file để xem trước: UTF-16 (có BOM), UTF-8, hoặc mã ANSI của hệ thống.
// binary = true nếu có byte 0 (không phải văn bản). Chỉ đọc tối đa kPreviewTextBytes / kPreviewTextLines dòng
// đầu nên file lớn cỡ nào cũng tốn như nhau; truncated = true nếu file còn nội dung không được hiện.
void ReadTextPreview(const Path& path, std::wstring& text, bool& binary, bool& truncated, uint64_t& fileSize) {
    binary = false;
    truncated = false;
    fileSize = 0;
    win32::UniqueHandle file(CreateFileW(win32::ToNativePath(path).c_str(), GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.Valid()) {
        binary = true;
        return;
    }
    std::string bytes(kPreviewTextBytes, '\0');
    DWORD read = 0;
    if (!ReadFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) read = 0;
    bytes.resize(read);
    LARGE_INTEGER size{};
    if (GetFileSizeEx(file.Get(), &size)) fileSize = static_cast<uint64_t>(size.QuadPart);
    truncated = fileSize > read;

    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / sizeof(wchar_t));
    } else {
        if (bytes.find('\0') != std::string::npos) {
            binary = true;
            return;
        }
        size_t start = 0;
        if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) start = 3;
        const char* p = bytes.data() + start;
        const int len = static_cast<int>(bytes.size() - start);
        // Phần cuối có thể cắt giữa một ký tự UTF-8: thử bỏ tối đa 3 byte cuối.
        int n = 0;
        int used = len;
        for (int trim = 0; trim <= 3 && trim <= len; ++trim) {
            used = len - trim;
            n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, used, nullptr, 0);
            if (n > 0 || used == 0) break;
        }
        const UINT codePage = n > 0 || used == 0 ? CP_UTF8 : CP_ACP;
        if (codePage == CP_ACP) used = len;
        n = MultiByteToWideChar(codePage, 0, p, used, nullptr, 0);
        text.resize(static_cast<size_t>(n));
        MultiByteToWideChar(codePage, 0, p, used, text.data(), n);
    }
    // Giới hạn số dòng để vẽ nhanh; tab → 4 khoảng trắng.
    std::wstring out;
    size_t lines = 0;
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n' && ++lines >= kPreviewTextLines) {
            truncated = true;
            break;
        }
        if (c == L'\t') out += L"    ";
        else out.push_back(c);
    }
    text = std::move(out);
}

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
    icons_ = std::make_unique<IconCache>(iconProvider_, host_);
    runner_ = std::make_unique<BackgroundRunner>();
    shellOps_ = std::make_unique<ShellFileOperations>(hwnd_, kShellOpDoneMessage);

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
        progress_.SetCallbacks(std::move(cb));
        if (!progress_.Create(hwnd_)) return;
        if (backgroundMode_) progress_.SetBackground(true);
    }
    progress_.Update(active, jobTitles_, shellOps);
}

std::wstring MainWindow::JobTitle(JobType type, const std::vector<Path>& sources, const Path& target) const {
    const std::wstring what = sources.size() == 1 ? L"\"" + TabTitle(sources[0]) + L"\""
                                                  : std::to_wstring(sources.size()) + L" items";
    std::wstring from;
    if (!sources.empty())
        if (auto parent = sources[0].Parent()) from = TabTitle(*parent);
    switch (type) {
    case JobType::Copy: return L"Copying " + what + L" from " + from + L" to " + TabTitle(target);
    case JobType::Move: return L"Moving " + what + L" from " + from + L" to " + TabTitle(target);
    case JobType::Trash: return L"Moving " + what + L" from " + from + L" to the Recycle Bin";
    case JobType::Delete: return L"Permanently deleting " + what + L" from " + from;
    }
    return what;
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
void MainWindow::ApplyRecentFilter() {
    RecentRules rules;
    rules.show = static_cast<RecentShow>(std::clamp(recentShow_, 0, 2));
    rules.maxCount = static_cast<size_t>(std::clamp(recentCount_, 1, kRecentCountMax));
    rules.ignoreTypes = recentIgnoreTypes_;
    rules.hidden = recentHidden_;
    for (const Utf8& p : recentIgnorePaths_) {   // mở rộng %USERPROFILE%... (Windows) trước khi đưa cho Core
        const Path parsed = ParseUserPath(win32::Widen(p));
        if (!parsed.Empty()) rules.ignorePaths.push_back(parsed);
    }
    recent_ = FilterRecent(recentAll_, rules, fs_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::HideRecent(const Path& path) {
    EditShared([&](SharedSettings& s) {
        auto& h = s.recentHidden;
        if (std::none_of(h.begin(), h.end(), [&](const Path& x) { return x == path; })) h.push_back(path);
        if (h.size() > 500) h.erase(h.begin());   // giữ file gọn
    });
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
        quick_.Shutdown();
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
    case WM_ACTIVATE:
        // Ô sửa tên là popup riêng: khi nó nhận focus, cửa sổ chính vẫn vẽ như đang active.
        windowActive_ = LOWORD(wp) != WA_INACTIVE ||
                        (edit_.Visible() && reinterpret_cast<HWND>(lp) == edit_.Window());
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_NCACTIVATE:
        if (!wp && edit_.Visible()) return DefWindowProcW(hwnd_, WM_NCACTIVATE, TRUE, lp);
        break;
    case WM_MOVE:
        edit_.Cancel();   // ô sửa tên là popup, không tự đi theo cửa sổ chính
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
    if (previewSelecting_ || hover_.kind == HitKind::PreviewText) {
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
        if (item.kind == SidebarItem::Kind::Recent) OpenRecent(item);
        else if (item.kind == SidebarItem::Kind::Workspace) OpenWorkspace(item.workspaceId, false);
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
        if (paneTab) tabs_->ResolveLostDirectory(paneTab->id, LostDirectoryAction::GoToParent);
        break;
    case HitKind::BannerClose:
        if (paneTab) {
            if (paneTab->lost) tabs_->ResolveLostDirectory(paneTab->id, LostDirectoryAction::CloseTab);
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
    if (hit.kind == HitKind::Item) OpenRow(hit.pane, hit.index);
    else if (hit.kind == HitKind::PreviewText) {
        PreviewSelectWordAt(x, y);
        previewFocus_ = true;
    } else if (hit.kind == HitKind::HeaderDivider) AutoFitColumn(static_cast<int>(hit.index));
    else if (hit.kind == HitKind::PreviewSplitter) {
        previewWidth_ = 300;
        InvalidateRect(hwnd_, nullptr, FALSE);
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
        if (L.visible && L.mode == ViewMode::Details && L.header.bottom > L.header.top && x >= L.header.left &&
            x < L.header.right && y >= L.header.top && y < L.header.bottom) {
            ActivatePane(hit.pane);
            std::optional<int> column;
            if (hit.kind == HitKind::Header || hit.kind == HitKind::HeaderDivider) column = static_cast<int>(hit.index);
            ShowHeaderMenu(hit.pane, column, pt);
            return;
        }
    }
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

    if (alt) {
        if (vk == 'P') {
            TogglePreview();
            return true;
        }
        if (vk == VK_RETURN) {   // giống Explorer: Properties của mục đang chọn (hoặc thư mục đang mở)
            if (tab) {
                const auto sel = SelectedPaths(*tab);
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
    case VK_ESCAPE: typeAhead_.clear(); ClearCutMarks(); ClearSelection(); return true;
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
                for (const Path& p : SelectedPaths(*tab)) text += (text.empty() ? L"\"" : L"\r\n\"") + DisplayPath(p) + L"\"";
                if (!text.empty()) SetClipboardText(hwnd_, text);
            } else {
                ClipboardCopy(false);
            }
            return true;
        case 'X': ClipboardCopy(true); return true;
        case 'V': ClipboardPaste(); return true;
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
    runner_->Post([path, owner] {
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
    if (!src || !dst || dst->currentPath.Empty() || IsThisPcTab(*src) || IsThisPcTab(*dst)) return;
    std::vector<Path> sources = SelectedPaths(*src);
    if (sources.empty()) return;
    if (move && dst->currentPath == src->currentPath) return;

    const std::wstring what = sources.size() == 1 ? L"\"" + TabTitle(sources[0]) + L"\""
                                                  : std::to_wstring(sources.size()) + L" items";
    const std::wstring verb = move ? L"Move" : L"Copy";
    if (!Confirm(verb + L" " + what, L"To: " + DisplayPath(dst->currentPath), verb)) return;
    SubmitJob(move ? JobType::Move : JobType::Copy, std::move(sources), dst->currentPath);
}

void MainWindow::DeleteSelected(bool permanent) {
    const TabState* tab = ActiveTab();
    if (!tab || IsThisPcTab(*tab)) return;   // không bao giờ xoá cả ổ đĩa
    std::vector<Path> sources = SelectedPaths(*tab);
    if (sources.empty()) return;
    const std::wstring what = sources.size() == 1 ? L"\"" + TabTitle(sources[0]) + L"\""
                                                  : std::to_wstring(sources.size()) + L" items";
    if (permanent) {
        if (!Confirm(L"Permanently delete " + what + L"?", L"This cannot be undone. The items will not go to the Recycle Bin.",
                     L"Delete permanently"))
            return;
    } else if (confirmTrash_) {
        if (!Confirm(L"Move " + what + L" to the Recycle Bin?",
                     L"You can restore it from the Recycle Bin. Turn this question off in Settings.", L"Delete"))
            return;
    }
    SubmitJob(permanent ? JobType::Delete : JobType::Trash, std::move(sources), Path());
}

void MainWindow::SubmitJob(JobType type, std::vector<Path> sources, Path target) {
    if (windowsFileDialogs_ && shellOps_) {   // hộp thoại của Windows (Cài đặt)
        shellOps_->Start(type, std::move(sources), std::move(target));
        UpdateShutdownBlock();
        return;
    }
    if (!app_) return;
    const std::wstring title = JobTitle(type, sources, target);
    const JobId id = type == JobType::Copy || type == JobType::Move
                         ? app_->CopyOrMove(std::move(sources), target, type == JobType::Move)
                         : app_->Remove(std::move(sources), type == JobType::Delete);
    if (id == 0) return;   // không có gì để làm (ví dụ: di chuyển vào đúng thư mục đang chứa)
    jobTitles_[id] = title;
    UpdateShutdownBlock();
    InvalidateRect(hwnd_, nullptr, FALSE);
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
    const D2D1_RECT_F box = layout_[static_cast<int>(side)].pathBox;
    const RECT px = ToPx(D2D1::RectF(box.left + 4, box.top + 3, box.right - 4, box.bottom - 3));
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

    runner_->Post([this, dir, current, id, onPath, showHidden, request] {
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
        runner_->Post([this, paths] {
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
        if (tabs_->FindTab(ids[cmd - kTabBase])) tabs_->ActivateTab(ids[cmd - kTabBase]);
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
    cb.thisPcRoots = [this] {   // This PC: các ổ sẵn sàng, bỏ ổ mạng (chậm)
        std::vector<Path> roots;
        for (const DriveInfo& d : drives_)
            if (d.ready && d.kind != VolumeKind::Network) roots.push_back(d.root);
        return roots;
    };
    search_.SetCallbacks(std::move(cb));
    const TabState* tab = ActiveTab();
    search_.Show(hwnd_, tab && !tab->currentPath.Empty() ? tab->currentPath : env_.HomeDirectory(), name);
}

void MainWindow::ShowQuickSearch() {
    edit_.Cancel();
    QuickSearch::Callbacks cb;
    cb.usedItems = [this] {
        // File: usage.txt theo frecency. Thư mục: số lần mở trong folders.txt (chỉ hiện khi gõ chữ).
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
    cb.thisPcRoots = [this] {
        std::vector<Path> roots;
        for (const DriveInfo& d : drives_)
            if (d.ready && d.kind != VolumeKind::Network) roots.push_back(d.root);
        return roots;
    };
    quick_.SetCallbacks(std::move(cb));
    const TabState* tab = ActiveTab();
    quick_.Show(hwnd_, tab && !tab->currentPath.Empty() ? tab->currentPath : env_.HomeDirectory(), theme_);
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
    runner_->Post([this, dir, key, showHidden] {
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
    // Shell và ổ mạng/CD có thể chậm: lấy trên luồng nền.
    runner_->Post([this] {
        // "Truy cập nhanh" = Quick access của Explorer (ghim / bỏ ghim ở đâu cũng thấy ở cả hai);
        // không đọc được thì dùng các thư mục quen thuộc.
        auto places = env_.QuickAccess(30);
        if (places.empty()) places = env_.KnownPlaces();
        auto drives = env_.Drives();
        auto recent = env_.RecentItems(200);   // lấy dư để còn đủ mục sau khi lọc (ApplyRecentFilter)
        host_.PostToUI([this, places = std::move(places), drives = std::move(drives),
                        recent = std::move(recent)]() mutable {
            places_ = std::move(places);
            drives_ = std::move(drives);
            recentAll_ = std::move(recent);
            ApplyRecentFilter();
            UpdateJumpListNow();   // Quick access có thể đã đổi (chỉ dựng lại khi nội dung khác)
        });
    });
}

void MainWindow::LoadPreviewText(const Path& path) {
    previewText_ = PreviewText{path};
    ResetPreviewTextView();
    runner_->Post([this, path] {
        std::wstring text;
        bool binary = false, truncated = false;
        uint64_t size = 0;
        ReadTextPreview(path, text, binary, truncated, size);
        host_.PostToUI([this, path, text = std::move(text), binary, truncated, size]() mutable {
            if (!previewText_ || !(previewText_->path == path)) return;   // đã chuyển sang mục khác
            previewText_->loading = false;
            previewText_->binary = binary;
            previewText_->truncated = truncated;
            previewText_->fileSize = size;
            previewText_->text = std::move(text);
            ResetPreviewTextView();
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

void MainWindow::LoadPreviewSvg(const Path& path) {
    previewSvg_ = PreviewSvg{path};
    runner_->Post([this, path] {
        std::string bytes;
        win32::UniqueHandle file(CreateFileW(win32::ToNativePath(path).c_str(), GENERIC_READ,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        LARGE_INTEGER size{};
        if (file.Valid() && GetFileSizeEx(file.Get(), &size) && size.QuadPart > 0 &&
            static_cast<uint64_t>(size.QuadPart) <= kPreviewSvgBytes) {
            bytes.resize(static_cast<size_t>(size.QuadPart));
            DWORD read = 0;
            if (!ReadFile(file.Get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) read = 0;
            bytes.resize(read);
        }
        host_.PostToUI([this, path, bytes = std::move(bytes)]() mutable {
            if (!previewSvg_ || !(previewSvg_->path == path)) return;
            previewSvg_->loading = false;
            previewSvg_->failed = bytes.empty();
            previewSvg_->bytes = std::move(bytes);
            InvalidateRect(hwnd_, nullptr, FALSE);
        });
    });
}

void MainWindow::StartPreviewMedia() {
    if (previewMediaPath_.Empty() || previewMediaKind_ == MediaPreview::Kind::None) return;
    if (!media_) media_ = std::make_unique<MediaPreview>([this] { InvalidateRect(hwnd_, nullptr, FALSE); });
    media_->Start(previewMediaPath_, previewMediaKind_, renderer_.D3DDevice(), renderer_.DeviceGeneration());
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SeekPreviewMedia(float x) {
    if (!media_ || previewSeek_.right <= previewSeek_.left) return;
    media_->SeekTo((x - previewSeek_.left) / (previewSeek_.right - previewSeek_.left));
}

void MainWindow::ResetPreviewTextView() {
    previewLayout_.Reset();
    previewLayoutW_ = 0;
    previewScroll_ = previewMaxScroll_ = 0;
    previewSelAnchor_ = previewSelCaret_ = 0;
    previewSelecting_ = false;
    previewFocus_ = false;
}

std::optional<UINT32> MainWindow::PreviewTextPosAt(float x, float y) const {
    if (!previewLayout_) return std::nullopt;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    if (FAILED(previewLayout_->HitTestPoint(x - previewTextOrigin_.x, y - previewTextOrigin_.y, &trailing, &inside, &m)))
        return std::nullopt;
    return m.textPosition + (trailing ? m.length : 0);
}

void MainWindow::PreviewSelectWordAt(float x, float y) {
    if (!previewText_) return;
    const auto pos = PreviewTextPosAt(x, y);
    if (!pos) return;
    const std::wstring& t = previewText_->text;
    auto word = [](wchar_t c) { return std::iswalnum(c) || c == L'_'; };
    size_t a = std::min<size_t>(*pos, t.size()), b = a;
    if (a < t.size() && !word(t[a]) && a > 0 && word(t[a - 1])) --a, --b;   // bấm ngay sau một từ
    if (a < t.size() && word(t[a])) {
        while (a > 0 && word(t[a - 1])) --a;
        while (b < t.size() && word(t[b])) ++b;
    } else if (b < t.size()) {
        ++b;   // ký tự đơn (dấu, khoảng trắng)
    }
    previewSelAnchor_ = static_cast<UINT32>(a);
    previewSelCaret_ = static_cast<UINT32>(b);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::CopyPreviewText(bool all) {
    if (!previewText_) return;
    const std::wstring& t = previewText_->text;
    size_t a = std::min(previewSelAnchor_, previewSelCaret_), b = std::max(previewSelAnchor_, previewSelCaret_);
    if (all) a = 0, b = t.size();
    b = std::min(b, t.size());
    if (a >= b) return;
    // Văn bản xem trước dùng '\n'; clipboard của Windows dùng "\r\n".
    std::wstring out;
    out.reserve(b - a + 64);
    for (size_t i = a; i < b; ++i) {
        if (t[i] == L'\n') out += L'\r';
        out += t[i];
    }
    SetClipboardText(hwnd_, out);
}

void MainWindow::ScrollPreviewText(float dy) {
    const float next = std::clamp(previewScroll_ + dy, 0.0f, previewMaxScroll_);
    if (next == previewScroll_) return;
    previewScroll_ = next;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ShowPreviewTextMenu(POINT screen) {
    if (!previewText_) return;
    enum : UINT { kCopy = 1, kSelectAll, kCopyAll };
    const bool hasSel = previewSelAnchor_ != previewSelCaret_;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (hasSel ? 0 : MF_GRAYED), kCopy, L"Copy\tCtrl+C");
    AppendMenuW(menu, MF_STRING, kSelectAll, L"Select all\tCtrl+A");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCopyAll, previewText_->truncated ? L"Copy shown text" : L"Copy all text");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    switch (cmd) {
    case kCopy: CopyPreviewText(false); break;
    case kSelectAll:
        previewSelAnchor_ = 0;
        previewSelCaret_ = static_cast<UINT32>(previewText_->text.size());
        previewFocus_ = true;
        break;
    case kCopyAll: CopyPreviewText(true); break;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ClipboardCopy(bool cut) {
    const TabState* tab = ActiveTab();
    if (!tab || IsThisPcTab(*tab)) return;
    const auto paths = SelectedPaths(*tab);
    if (paths.empty()) return;
    SetClipboardFiles(hwnd_, paths, cut);
    ReadCutMarks();   // WM_CLIPBOARDUPDATE cũng tới, nhưng vẽ mờ ngay cho khỏi trễ
}

// Đọc clipboard: mục nào đang ở dạng "cắt" thì vẽ mờ. Clipboard trống hoặc dạng "copy" → bỏ dấu mờ.
void MainWindow::ReadCutMarks() {
    std::vector<Utf8> keys;
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        auto files = GetClipboardFiles(hwnd_);
        if (!files) return;   // app khác đang giữ clipboard: giữ nguyên dấu cũ, lần đổi sau sẽ đọc lại
        if (files->cut)
            for (const Path& p : files->paths) keys.push_back(fs_.PathKey(p));
        std::sort(keys.begin(), keys.end());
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

// Chuột phải trên mục trong danh sách: menu gọn hoặc menu Explorer đầy đủ (Cài đặt; Shift → luôn menu đầy đủ).
void MainWindow::ShowItemMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->view.snapshot) return;
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicItemMenu(screen);
        return;
    }
    MenuSubject s;
    s.paths = SelectedPaths(*tab);
    if (s.paths.empty()) return;
    const DirectorySnapshot& snap = *tab->view.snapshot;
    std::vector<uint32_t> entries = tab->selection.entries;
    if (entries.empty() && tab->selection.focus) entries.push_back(*tab->selection.focus);
    size_t dirs = 0;
    for (uint32_t e : entries)
        if (e < snap.entries.size() && snap.entries[e].IsDirectory()) ++dirs;
    s.singleDir = s.paths.size() == 1 && dirs == 1;
    s.allFiles = dirs == 0;
    s.drive = IsThisPcTab(*tab);
    if (ShowCompactMenu(s, screen)) ShowClassicItemMenu(screen);
}

void MainWindow::ShowSidebarMenu(size_t index, POINT screen) {
    if (index >= sidebarItems_.size()) return;
    if (sidebarItems_[index].kind == SidebarItem::Kind::Workspace) {
        ShowWorkspaceMenu(sidebarItems_[index].workspaceId, screen);
        return;
    }
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicSidebarMenu(index, screen);
        return;
    }
    const SidebarItem& item = sidebarItems_[index];
    if (item.path.Empty()) return;
    MenuSubject s;
    s.paths = {item.path};
    s.singleDir = item.directory;
    s.allFiles = !item.directory;
    s.drive = item.kind == SidebarItem::Kind::Drive;
    s.thisPc = item.kind == SidebarItem::Kind::ThisPc;
    s.recent = item.kind == SidebarItem::Kind::Recent;
    s.sidebarIndex = index;
    if (ShowCompactMenu(s, screen)) ShowClassicSidebarMenu(index, screen);
}

// Menu gọn kiểu Windows 11. Lệnh của Shell (Share, Open with, Pin to Quick access, Eject, Properties) chạy qua
// đúng verb trong menu Explorer, nên kết quả giống hệt Explorer.
bool MainWindow::ShowCompactMenu(const MenuSubject& s, POINT screen) {
    enum : UINT {
        kCut = 1, kCopy, kRename, kShare, kDelete,
        kOpen, kNewTab, kOtherPane, kOpenWith, kParent, kPinSidebar, kPinQuick, kJumpList, kCopyPath, kTerminal,
        kCompress, kExtract, kExtractTo, kExtractHere, kEject, kFormat, kRemoveRecent, kProperties, kMore
    };
    const bool inList = !s.sidebarIndex;
    const Path first = s.paths[0];
    const bool pinned = s.singleDir && std::find(pinned_.begin(), pinned_.end(), first) != pinned_.end();
    const bool inQuick = s.singleDir && std::any_of(places_.begin(), places_.end(), [&](const KnownPlace& p) {
                             return SamePathCI(p.path.Str(), first.Str());
                         });
    const DriveInfo* drive = s.drive ? DriveFor(first) : nullptr;
    const bool removable = drive && drive->kind == VolumeKind::Removable;
    const bool usb = drive && drive->usb && s.paths.size() == 1;   // USB flash, ổ cứng / SSD ngoài
    const bool fileItems = !s.drive && !s.thisPc;   // file / thư mục thật (cắt, xoá, chia sẻ được)

    // Hàng icon.
    std::vector<CompactMenuItem> icons;
    if (fileItems) {
        if (inList) icons.push_back({kCut, L"Cut (Ctrl+X)", Glyph::Cut});
        icons.push_back({kCopy, L"Copy (Ctrl+C)", Glyph::Copy});
    }
    if (!s.thisPc && s.paths.size() == 1) icons.push_back({kRename, L"Rename (F2)", Glyph::Rename});
    if (fileItems && s.allFiles) icons.push_back({kShare, L"Share", Glyph::Share});
    if (fileItems && inList) icons.push_back({kDelete, L"Delete (Del)", Glyph::Delete});

    // Các lệnh.
    std::vector<CompactMenuItem> items;
    auto add = [&](UINT id, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}, bool sep = false) {
        CompactMenuItem it;
        it.id = id;
        it.text = std::move(text);
        it.glyph = glyph;
        it.shortcut = std::move(shortcut);
        it.separatorBefore = sep;
        items.push_back(std::move(it));
    };
    add(kOpen, L"Open", Glyph::OpenFile, L"Enter");
    items.back().bold = true;
    if (s.singleDir) {
        if (MenuOn(kMenuNewTab)) add(kNewTab, L"Open in new tab", Glyph::NewTab);
        if (MenuOn(kMenuOtherPane)) add(kOtherPane, L"Open in other pane", Glyph::OpenPane);
    }
    if (s.allFiles && s.paths.size() == 1) add(kOpenWith, L"Open with…", Glyph::OpenWith);
    if (s.recent && first.Parent()) add(kParent, L"Open file location", Glyph::FolderOpen);
    // Nhóm lệnh phụ: một vạch ngăn trước mục đầu tiên còn hiện (các mục bật / tắt được trong Cài đặt → Menu).
    bool groupStart = true;
    auto addExtra = [&](UINT id, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}) {
        add(id, std::move(text), glyph, std::move(shortcut), groupStart);
        groupStart = false;
    };
    const bool folder = s.singleDir && !s.thisPc;
    if (folder && MenuOn(kMenuPinQuick))
        addExtra(kPinQuick, inQuick ? L"Unpin from Quick access" : L"Pin to Quick access",
                 inQuick ? Glyph::Unpin : Glyph::Star);
    if (folder && !s.drive && MenuOn(kMenuPinSidebar))
        addExtra(kPinSidebar, pinned ? L"Unpin from sidebar" : L"Pin to sidebar", pinned ? Glyph::Unpin : Glyph::Pin);
    if (folder && MenuOn(kMenuJumpList))
        addExtra(kJumpList, IsJumpShortcut(first) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list",
                 Glyph::JumpList);
    if (!s.thisPc && MenuOn(kMenuCopyPath)) addExtra(kCopyPath, L"Copy as path", Glyph::Link, L"Ctrl+Shift+C");
    if (folder && MenuOn(kMenuTerminal)) addExtra(kTerminal, L"Open in Terminal", Glyph::Terminal);
    else if (fileItems && s.allFiles && s.paths.size() == 1 && first.Parent() && MenuOn(kMenuTerminal))
        addExtra(kTerminal, L"Open Terminal Here", Glyph::Terminal);
    if (fileItems && MenuOn(kMenuCompress)) addExtra(kCompress, L"Compress to ZIP file", Glyph::Zip);
    // Một file nén: "Extract" với menu con (thư mục con theo tên file / ngay tại đây).
    if (fileItems && s.allFiles && s.paths.size() == 1 && IsArchiveName(first.FileName()) && MenuOn(kMenuExtract)) {
        addExtra(kExtract, L"Extract", Glyph::Extract);
        items.back().submenu = {{kExtractTo, ExtractToLabel(first), Glyph::NewFolder},
                                {kExtractHere, L"Extract here", Glyph::FolderOpen}};
    }
    if (removable || usb) addExtra(kEject, L"Eject", nullptr);
    if (usb) addExtra(kFormat, L"Format…", nullptr);
    if (s.recent) addExtra(kRemoveRecent, L"Remove from Recent", Glyph::Cancel);
    add(kProperties, L"Properties", Glyph::Info, L"Alt+Enter", true);
    add(kMore, L"Show more options", Glyph::More, L"Shift+F10", true);

    edit_.Cancel();
    const UINT cmd = contextMenu_.Show(hwnd_, screen, icons, items, theme_, dpi_, kMore);
    auto shellVerb = [&](const wchar_t* verb, const wchar_t* what) {
        if (!InvokeShellVerb(hwnd_, s.paths, verb))
            ShowError(std::wstring(what) + L" isn't available here", L"Use \"Show more options\" for the full Windows menu.");
    };
    switch (cmd) {
    case kCut: ClipboardCopy(true); break;
    case kCopy:
        if (inList) ClipboardCopy(false);
        else SetClipboardFiles(hwnd_, s.paths, false);
        break;
    case kRename:
        if (inList) BeginRename();
        else BeginRenameSidebar(*s.sidebarIndex);
        break;
    case kShare: shellVerb(L"Windows.ModernShare", L"Sharing"); break;
    case kDelete: DeleteSelected(KeyDown(VK_SHIFT)); break;
    case kOpen:
        if (s.singleDir || s.thisPc) {
            NavigateActive(first);
        } else if (s.recent || !inList) {
            const Path file = first;
            HWND owner = hwnd_;
            runner_->Post([file, owner] {
                ShellExecuteW(owner, nullptr, win32::ToShellPath(file).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            });
        } else {
            // Nhiều mục: file mở bằng ứng dụng mặc định, thư mục mở thành tab mới (tối đa 15 mục, như Explorer hỏi).
            // Loại mục lấy từ snapshot đang hiển thị — không hỏi đĩa trên UI thread (ổ mạng có thể treo).
            const TabState* tab = ActiveTab();
            if (!tab || !tab->view.snapshot) break;
            std::vector<uint32_t> ids = tab->selection.entries;   // như SelectedPaths: không chọn gì → mục focus
            if (ids.empty() && tab->selection.focus) ids.push_back(*tab->selection.focus);
            size_t opened = 0;
            for (uint32_t entry : ids) {
                if (entry >= tab->view.snapshot->entries.size()) continue;
                if (++opened > 15) break;
                const Path p = EntryPath(*tab, entry);
                if (tab->view.snapshot->entries[entry].IsDirectory()) {
                    OpenTab(ActiveSide(), p, false);
                    continue;
                }
                HWND owner = hwnd_;
                runner_->Post([p, owner] {
                    ShellExecuteW(owner, nullptr, win32::ToShellPath(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                });
            }
        }
        break;
    case kNewTab: OpenTab(ActiveSide(), first, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        if (const TabState* t = ActiveTab(Other(ActiveSide()))) tabs_->Navigate(t->id, first);
        break;
    }
    case kOpenWith:
        if (!ShowOpenWithDialog(hwnd_, first)) shellVerb(L"openas", L"\"Open with\"");
        break;
    case kParent:
        NavigateActive(*first.Parent());
        if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(first.FileName()), *first.Parent());
        break;
    case kPinSidebar: pinned ? UnpinFolder(first) : PinFolder(first); break;
    case kJumpList: ToggleJumpShortcut(first); break;
    case kPinQuick:
        shellVerb(inQuick ? L"unpinfromhome" : L"pintohome", inQuick ? L"Unpinning" : L"Pinning to Quick access");
        ReloadPlaces();
        break;
    case kCopyPath: {
        std::wstring text;
        for (const Path& p : s.paths) text += (text.empty() ? L"\"" : L"\r\n\"") + DisplayPath(p) + L"\"";
        SetClipboardText(hwnd_, text);
        break;
    }
    case kTerminal:
        if (s.allFiles && first.Parent()) OpenInTerminal(*first.Parent());
        else OpenInTerminal(first);
        break;
    case kCompress:
        if (!CompressToZip(hwnd_, s.paths))
            ShowError(L"Couldn't create the ZIP file", L"Windows' built-in ZIP support isn't available here.");
        break;
    case kExtractTo: ExtractArchiveTo(first, true); break;
    case kExtractHere: ExtractArchiveTo(first, false); break;
    case kEject:
        if (usb) {
            EjectDrive(first);
        } else {   // ổ CD, thẻ nhớ trong đầu đọc gắn sẵn: verb của Explorer (đẩy khay / tháo đĩa)
            shellVerb(L"eject", L"Eject");
            ReloadPlaces();
        }
        break;
    case kFormat: FormatDrive(first); break;
    case kRemoveRecent: HideRecent(first); break;
    case kProperties:
        if (s.paths.size() == 1) ShowShellProperties(hwnd_, first);
        else shellVerb(L"properties", L"Properties");
        break;
    case kMore: return true;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return false;
}

// Nhãn lệnh giải nén vào thư mục con, như Explorer: Extract to "photos\".
std::wstring MainWindow::ExtractToLabel(const Path& archive) const {
    return L"Extract to \"" + win32::Widen(ArchiveStem(archive.FileName())) + L"\\\"";
}

// Mục "Extract" (có menu con) cho menu Explorer đầy đủ và menu sidebar.
AppMenuItem MainWindow::ArchiveMenuItem(UINT toFolderId, UINT hereId, const Path& archive) const {
    AppMenuItem extract;
    extract.text = L"Extract";
    extract.submenu = {{toFolderId, MenuText(ExtractToLabel(archive))}, {hereId, L"Extract here"}};
    return extract;
}

// Giải nén bằng Shell trên luồng nền (hộp thoại tiến độ / trùng tên của Windows).
// subfolder: thư mục con cạnh file nén, tên = tên file bỏ đuôi; ngược lại: ngay thư mục đang chứa file nén.
void MainWindow::ExtractArchiveTo(const Path& archive, bool subfolder) {
    const std::optional<Path> parent = archive.Parent();
    if (!parent || !shellOps_) return;
    Path dest = *parent;
    if (subfolder) {
        const Utf8 name(ArchiveStem(archive.FileName()));
        dest = parent->Join(name);
        // Thư mục mới được tạo ngay, trước khi copy: chọn nó khi nó hiện ra trong danh sách.
        if (const TabState* tab = ActiveTab()) ExpectSelection(tab->id, name, *parent);
    }
    shellOps_->StartExtract(archive, dest);
    UpdateShutdownBlock();
}

// Mọi tab (hai panel) đang ở trong ổ `root` chuyển về This PC, chọn sẵn ổ đó: watcher bỏ handle thư mục
// trên ổ, nên Windows gỡ / format được ổ mà không báo "đang được dùng" vì chính app.
void MainWindow::LeaveDrive(const Path& root) {
    if (!tabs_ || root.Str().size() < 2 || root.Str()[1] != ':') return;
    const std::string drive = root.Str().substr(0, 2);   // "E:"
    std::vector<TabId> inside;
    for (int s = 0; s < 2; ++s)
        for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
            if (t.currentPath.Str().size() >= 2 && SamePathCI(t.currentPath.Str().substr(0, 2), drive))
                inside.push_back(t.id);
    for (TabId id : inside) {
        tabs_->Navigate(id, win32::ThisPcPath());
        ExpectSelection(id, drive, win32::ThisPcPath());
    }
}

// Gỡ an toàn thiết bị USB của ổ trên luồng nền (có thể mất vài giây); lỗi báo bằng hộp thoại của app.
void MainWindow::EjectDrive(const Path& root) {
    const DriveInfo* d = DriveFor(root);
    if (!d || root.Str().empty()) return;
    const std::wstring name = win32::Widen(d->displayName);
    const wchar_t letter = static_cast<wchar_t>(root.Str()[0]);
    LeaveDrive(root);
    runner_->Post([this, letter, name] {
        std::wstring error;
        const bool ok = EjectUsbDrive(letter, error);
        host_.PostToUI([this, ok, name, error] {
            if (!ok) ShowError(L"Couldn't eject " + name, error);
            ReloadPlaces();
        });
    });
}

// Hộp thoại Format của Windows (verb "format" trong menu Explorer của ổ): giống hệt Explorer, kể cả việc
// tự xin quyền quản trị với ổ cứng USB.
void MainWindow::FormatDrive(const Path& root) {
    LeaveDrive(root);
    if (!InvokeShellVerb(hwnd_, {root}, L"format"))
        ShowError(L"Format isn't available here", L"Use \"Show more options\" for the full Windows menu.");
    ReloadPlaces();
}

// Windows Terminal nếu có, ngược lại PowerShell — mở tại thư mục `dir`.
void MainWindow::OpenInTerminal(const Path& dir) {
    const std::wstring path = win32::ToShellPath(dir);
    HWND owner = hwnd_;
    runner_->Post([path, owner] {
        const std::wstring args = L"-d \"" + (path.size() > 3 && path.back() == L'\\' ? path.substr(0, path.size() - 1) : path) + L"\"";
        const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(owner, nullptr, L"wt.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
        if (r <= 32) ShellExecuteW(owner, nullptr, L"powershell.exe", nullptr, path.c_str(), SW_SHOWNORMAL);
    });
}

void MainWindow::ShowClassicItemMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || !tab->view.snapshot) return;
    const auto paths = SelectedPaths(*tab);
    if (paths.empty()) return;
    // Một thư mục (hoặc ổ đĩa trong This PC), hay một file: thêm lệnh của app lên đầu menu Explorer.
    bool singleDir = false, singleFile = false;
    if (paths.size() == 1) {
        const auto& sel = tab->selection.entries;
        const std::optional<uint32_t> entry = sel.size() == 1 ? std::optional<uint32_t>(sel[0]) : tab->selection.focus;
        if (entry && *entry < tab->view.snapshot->entries.size()) {
            singleDir = tab->view.snapshot->entries[*entry].IsDirectory();
            singleFile = !singleDir;
        }
    }
    enum : UINT { kNewTab = kAppMenuFirst, kOtherPane, kPin, kJump, kTerminal, kExtractTo, kExtractHere };
    std::vector<AppMenuItem> top;
    const bool pinned = singleDir && std::find(pinned_.begin(), pinned_.end(), paths[0]) != pinned_.end();
    if (singleDir) {
        if (MenuOn(kMenuNewTab)) top.push_back({kNewTab, L"Open in new tab"});
        if (MenuOn(kMenuOtherPane)) top.push_back({kOtherPane, L"Open in other pane"});
        if (!IsThisPcTab(*tab) && MenuOn(kMenuPinSidebar))
            top.push_back({kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar"});
        if (MenuOn(kMenuJumpList))
            top.push_back({kJump, IsJumpShortcut(paths[0]) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list"});
        if (MenuOn(kMenuTerminal)) top.push_back({kTerminal, L"Open in Terminal"});
    } else if (singleFile && paths[0].Parent() && MenuOn(kMenuTerminal)) {
        top.push_back({kTerminal, L"Open Terminal Here"});
    }
    if (singleFile && IsArchiveName(paths[0].FileName()) && MenuOn(kMenuExtract))
        top.push_back(ArchiveMenuItem(kExtractTo, kExtractHere, paths[0]));
    const Path first = paths[0];
    const UINT cmd = ShowShellContextMenu(hwnd_, paths, screen, KeyDown(VK_SHIFT), [&](const std::wstring& verb) {
        if (_wcsicmp(verb.c_str(), L"rename") == 0) {
            BeginRename();
            return true;
        }
        // "Open" / "Open with ExplorerPlus" của một thư mục: mở ngay trong app.
        if (singleDir && (_wcsicmp(verb.c_str(), L"open") == 0 || _wcsicmp(verb.c_str(), L"ExplorerPlus") == 0)) {
            NavigateActive(first);
            return true;
        }
        return false;
    }, top);
    switch (cmd) {
    case kNewTab: OpenTab(ActiveSide(), first, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        if (const TabState* t = ActiveTab(Other(ActiveSide()))) tabs_->Navigate(t->id, first);
        break;
    }
    case kPin: pinned ? UnpinFolder(first) : PinFolder(first); break;
    case kJump: ToggleJumpShortcut(first); break;
    case kTerminal:
        if (singleFile && first.Parent()) OpenInTerminal(*first.Parent());
        else OpenInTerminal(first);
        break;
    case kExtractTo: ExtractArchiveTo(first, true); break;
    case kExtractHere: ExtractArchiveTo(first, false); break;
    default: break;
    }
    ReloadPlaces();   // lệnh Shell có thể đã ghim / bỏ ghim Quick access, đổi nhãn ổ...
}

// Chuột phải vào vùng trống: cùng kiểu menu với menu của mục (Cài đặt → Menu; Shift → luôn menu cổ điển).
void MainWindow::ShowBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty()) return;
    if (!useCompactMenu_ || KeyDown(VK_SHIFT)) {
        ShowClassicBackgroundMenu(screen);
        return;
    }
    if (ShowCompactBackgroundMenu(screen)) ShowClassicBackgroundMenu(screen);
}

// Menu gọn cho vùng trống. Trả true nếu người dùng chọn "Show more options" (chỉ có ở This PC: menu của Windows).
bool MainWindow::ShowCompactBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab) return false;
    const TabId id = tab->id;
    const bool thisPc = IsThisPcTab(*tab);
    const Path dir = tab->currentPath;
    enum : UINT {
        kNewFolder = 1, kPaste, kRefresh, kPin, kJump, kCopyPath, kTerminal, kHidden, kDual, kExplorer, kProperties,
        kView, kMore, kViewBase = 100
    };
    const bool pinned = !thisPc && std::find(pinned_.begin(), pinned_.end(), dir) != pinned_.end();
    const bool canPaste = IsClipboardFormatAvailable(CF_HDROP) != 0;

    std::vector<CompactMenuItem> icons;
    if (!thisPc) {
        icons.push_back({kNewFolder, L"New folder (F7)", Glyph::NewFolder});
        CompactMenuItem paste{kPaste, L"Paste (Ctrl+V)", Glyph::Paste};
        paste.enabled = canPaste;
        icons.push_back(std::move(paste));
    }
    icons.push_back({kRefresh, L"Refresh (F5)", Glyph::Refresh});

    std::vector<CompactMenuItem> items;
    auto add = [&](UINT cmdId, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}, bool sep = false,
                   bool checked = false) {
        CompactMenuItem it;
        it.id = cmdId;
        it.text = std::move(text);
        it.glyph = glyph;
        it.shortcut = std::move(shortcut);
        it.separatorBefore = sep;
        it.checked = checked;
        items.push_back(std::move(it));
    };
    add(kView, L"View", Glyph::View);
    {
        const wchar_t* names[4] = {L"Details", L"List", L"Small icons", L"Large icons"};
        const wchar_t* glyphs[4] = {Glyph::ViewDetails, Glyph::ViewList, Glyph::ViewSmallIcons, Glyph::ViewLargeIcons};
        const wchar_t* keys[4] = {L"Ctrl+Shift+4", L"Ctrl+Shift+3", L"Ctrl+Shift+2", L"Ctrl+Shift+1"};
        for (UINT i = 0; i < 4; ++i) {
            CompactMenuItem v{kViewBase + i, names[i], glyphs[i], keys[i]};
            v.checked = v.bold = static_cast<int>(viewMode_) == static_cast<int>(i);
            items.back().submenu.push_back(std::move(v));
        }
    }
    bool groupStart = true;
    auto addExtra = [&](UINT cmdId, std::wstring text, const wchar_t* glyph, std::wstring shortcut = {}) {
        add(cmdId, std::move(text), glyph, std::move(shortcut), groupStart);
        groupStart = false;
    };
    if (!thisPc) {
        if (MenuOn(kMenuPinSidebar))
            addExtra(kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar", pinned ? Glyph::Unpin : Glyph::Pin);
        if (MenuOn(kMenuJumpList))
            addExtra(kJump, IsJumpShortcut(dir) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list",
                     Glyph::JumpList);
        if (MenuOn(kMenuCopyPath)) addExtra(kCopyPath, L"Copy address", Glyph::Link);
        if (MenuOn(kMenuTerminal)) addExtra(kTerminal, L"Open in Terminal", Glyph::Terminal);
    }
    add(kHidden, L"Show hidden files", Glyph::Hidden, L"Ctrl+H", true, showHidden_);
    add(kDual, L"Two panes", Glyph::OpenPane, L"Ctrl+\\", false, dualPane_);
    if (!thisPc) add(kExplorer, L"Open in Explorer", Glyph::FolderOpen);
    add(kProperties, L"Properties", Glyph::Info, {}, true);
    if (thisPc) add(kMore, L"Show more options", Glyph::More, L"Shift+F10", true);

    edit_.Cancel();
    const UINT cmd = contextMenu_.Show(hwnd_, screen, icons, items, theme_, dpi_, thisPc ? UINT(kMore) : 0u);
    if (cmd >= kViewBase && cmd < kViewBase + 4) {
        SetViewMode(static_cast<ViewMode>(cmd - kViewBase));
        return false;
    }
    switch (cmd) {
    case kNewFolder: BeginNewFolder(); break;
    case kPaste: ClipboardPaste(); break;
    case kRefresh: tabs_->Refresh(id); break;
    case kPin: pinned ? UnpinFolder(dir) : PinFolder(dir); break;
    case kJump: ToggleJumpShortcut(dir); break;
    case kCopyPath: SetClipboardText(hwnd_, DisplayPath(dir)); break;
    case kTerminal: OpenInTerminal(dir); break;
    case kHidden: ToggleHidden(); break;
    case kDual: ToggleDualPane(); break;
    case kExplorer: OpenInExplorer(*runner_, dir, false); break;
    case kProperties:
        if (thisPc) {
            if (!InvokeShellVerb(hwnd_, {win32::ThisPcPath()}, L"properties"))
                ShowError(L"Properties isn't available here", L"Use \"Show more options\" for the full Windows menu.");
        } else {
            ShowShellProperties(hwnd_, dir);
        }
        break;
    case kMore: return true;
    default: break;
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    return false;
}

void MainWindow::ShowClassicBackgroundMenu(POINT screen) {
    const TabState* tab = ActiveTab();
    if (!tab || tab->currentPath.Empty()) return;
    if (IsThisPcTab(*tab)) {
        // Nền của This PC: menu Explorer của This PC (Manage, Map network drive, Properties...).
        enum : UINT { kRefresh = kAppMenuFirst, kDual };
        const std::vector<AppMenuItem> top = {{kRefresh, L"Refresh\tF5"},
                                              {kDual, L"Two panes\tCtrl+\\", dualPane_ ? UINT(MF_CHECKED) : 0u}};
        const TabId id = tab->id;
        const UINT cmd = ShowShellContextMenu(hwnd_, {win32::ThisPcPath()}, screen, KeyDown(VK_SHIFT),
                                              [](const std::wstring& verb) {
                                                  return _wcsicmp(verb.c_str(), L"open") == 0;   // đang ở đây rồi
                                              },
                                              top);
        if (cmd == kRefresh) tabs_->Refresh(id);
        else if (cmd == kDual) ToggleDualPane();
        ReloadPlaces();
        return;
    }
    enum : UINT {
        kNewFolder = 1, kPaste, kRefresh, kPin, kJump, kCopyPath, kTerminal, kHidden, kDual, kExplorer, kProperties,
        kViewBase = 100
    };
    const bool pinned = std::find(pinned_.begin(), pinned_.end(), tab->currentPath) != pinned_.end();
    HMENU view = CreatePopupMenu();
    const wchar_t* viewNames[4] = {L"Details", L"List", L"Small icons", L"Large icons"};
    for (UINT i = 0; i < 4; ++i)
        AppendMenuW(view, MF_STRING | (static_cast<int>(viewMode_) == static_cast<int>(i) ? MF_CHECKED : 0), kViewBase + i,
                    viewNames[i]);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"View");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kNewFolder, L"New folder\tF7");
    AppendMenuW(menu, MF_STRING | (IsClipboardFormatAvailable(CF_HDROP) ? 0 : MF_GRAYED), kPaste, L"Paste\tCtrl+V");
    AppendMenuW(menu, MF_STRING, kRefresh, L"Refresh\tF5");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (MenuOn(kMenuPinSidebar)) AppendMenuW(menu, MF_STRING, kPin, pinned ? L"Unpin from sidebar" : L"Pin to sidebar");
    if (MenuOn(kMenuJumpList))
        AppendMenuW(menu, MF_STRING, kJump,
                    IsJumpShortcut(tab->currentPath) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list");
    if (MenuOn(kMenuCopyPath)) AppendMenuW(menu, MF_STRING, kCopyPath, L"Copy address");
    if (MenuOn(kMenuTerminal)) AppendMenuW(menu, MF_STRING, kTerminal, L"Open in Terminal");
    AppendMenuW(menu, MF_STRING | (showHidden_ ? MF_CHECKED : 0), kHidden, L"Show hidden files\tCtrl+H");
    AppendMenuW(menu, MF_STRING | (dualPane_ ? MF_CHECKED : 0), kDual, L"Two panes\tCtrl+\\");
    AppendMenuW(menu, MF_STRING, kExplorer, L"Open in Explorer");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kProperties, L"Properties");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);   // huỷ cả submenu
    const Path dir = tab->currentPath;
    if (cmd >= kViewBase && cmd < kViewBase + 4) {
        SetViewMode(static_cast<ViewMode>(cmd - kViewBase));
        return;
    }
    switch (cmd) {
    case kNewFolder: BeginNewFolder(); break;
    case kPaste: ClipboardPaste(); break;
    case kRefresh: tabs_->Refresh(tab->id); break;
    case kPin: pinned ? UnpinFolder(dir) : PinFolder(dir); break;
    case kJump: ToggleJumpShortcut(dir); break;
    case kCopyPath: SetClipboardText(hwnd_, DisplayPath(dir)); break;
    case kTerminal: OpenInTerminal(dir); break;
    case kHidden: ToggleHidden(); break;
    case kDual: ToggleDualPane(); break;
    case kExplorer: OpenInExplorer(*runner_, dir, false); break;
    case kProperties: ShowShellProperties(hwnd_, dir); break;
    default: break;
    }
}

void MainWindow::ShowViewMenu(POINT screen) {
    const wchar_t* names[4] = {L"Details\tCtrl+Shift+4", L"List\tCtrl+Shift+3", L"Small icons\tCtrl+Shift+2",
                               L"Large icons\tCtrl+Shift+1"};
    HMENU menu = CreatePopupMenu();
    for (UINT i = 0; i < 4; ++i) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_STRING;
        mi.fType = MFT_RADIOCHECK;
        mi.fState = static_cast<int>(viewMode_) == static_cast<int>(i) ? MFS_CHECKED : 0;
        mi.wID = i + 1;
        mi.dwTypeData = const_cast<wchar_t*>(names[i]);
        InsertMenuItemW(menu, i, TRUE, &mi);
    }
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= 1 && cmd <= 4) SetViewMode(static_cast<ViewMode>(cmd - 1));
}

void MainWindow::ShowHistoryMenu(PaneSide side, bool back, POINT screen) {
    const TabState* tab = ActiveTab(side);
    if (!tab) return;
    const auto& stack = back ? tab->backStack : tab->forwardStack;
    if (stack.empty()) return;
    HMENU menu = CreatePopupMenu();
    // Mục gần nhất ở trên cùng (giống trình duyệt / Explorer).
    const size_t count = std::min<size_t>(stack.size(), 20);
    for (size_t i = 1; i <= count; ++i) {
        const Path& p = stack[stack.size() - i];
        // Chỉ tên thư mục / tên ổ đĩa. Lệnh trả về số bước nhảy nên tên trùng không gây nhầm.
        const std::wstring label = MenuText(FolderLabel(p));
        AppendMenuW(menu, MF_STRING, static_cast<UINT>(i), label.c_str());
    }
    ActivatePane(side);
    const UINT steps = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (steps == 0) return;
    if (back) tabs_->GoBack(tab->id, steps);
    else tabs_->GoForward(tab->id, steps);
}

// Chuột phải header cột (giống Explorer): bật/tắt cột, đổi thứ tự, chỉnh độ rộng.
void MainWindow::ShowHeaderMenu(PaneSide side, std::optional<int> column, POINT screen) {
    (void)side;
    enum : UINT { kColBase = 1, kLeft = 20, kRight, kFit, kFitAll, kReset, kSettings };
    const wchar_t* names[kColumnCount] = {L"Name", L"Type", L"Size", L"Date modified"};
    auto pos = [&](int c) { return std::find(columns_.begin(), columns_.end(), c) - columns_.begin(); };
    HMENU menu = CreatePopupMenu();
    for (int c = 0; c < kColumnCount; ++c) {
        const bool shown = static_cast<size_t>(pos(c)) < columns_.size();
        AppendMenuW(menu, MF_STRING | (shown ? MF_CHECKED : 0) | (c == kColName ? MF_GRAYED : 0), kColBase + static_cast<UINT>(c), names[c]);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (column && *column != kColName) {
        const auto p = pos(*column);
        AppendMenuW(menu, MF_STRING | (p <= 1 ? MF_GRAYED : 0), kLeft, L"Move column left");
        AppendMenuW(menu, MF_STRING | (static_cast<size_t>(p) + 1 >= columns_.size() ? MF_GRAYED : 0), kRight,
                    L"Move column right");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    if (column) AppendMenuW(menu, MF_STRING, kFit, L"Size column to fit");
    AppendMenuW(menu, MF_STRING, kFitAll, L"Size all columns to fit");
    AppendMenuW(menu, MF_STRING, kReset, L"Reset columns");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettings, L"Settings…");
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd >= kColBase && cmd < kColBase + static_cast<UINT>(kColumnCount)) {
        const int c = static_cast<int>(cmd - kColBase);
        SetColumnVisible(c, static_cast<size_t>(pos(c)) >= columns_.size());
    } else if ((cmd == kLeft || cmd == kRight) && column) {
        const auto p = pos(*column);
        const auto q = cmd == kLeft ? p - 1 : p + 1;
        if (q >= 1 && static_cast<size_t>(q) < columns_.size()) std::swap(columns_[p], columns_[q]);
    } else if (cmd == kFit && column) {
        AutoFitColumn(*column);
    } else if (cmd == kFitAll) {
        for (int c : std::vector<int>(columns_)) AutoFitColumn(c);
    } else if (cmd == kReset) {
        columns_ = {kColName, kColModified, kColType, kColSize};
        const float defaults[kColumnCount] = {360, 140, 96, 150};
        for (int c = 0; c < kColumnCount; ++c) colWidth_[c] = defaults[c];
    } else if (cmd == kSettings) {
        ShowSettings();
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::SetColumnVisible(int column, bool visible) {
    if (column <= kColName || column >= kColumnCount) return;   // cột Tên luôn hiện
    const auto it = std::find(columns_.begin(), columns_.end(), column);
    if (visible && it == columns_.end()) columns_.push_back(column);
    else if (!visible && it != columns_.end()) columns_.erase(it);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Sidebar: menu Explorer của mục (Rename, Properties, Eject, Format, Pin to Quick access...) kèm lệnh của app.
void MainWindow::ShowClassicSidebarMenu(size_t index, POINT screen) {
    if (index >= sidebarItems_.size()) return;
    const SidebarItem item = sidebarItems_[index];
    if (item.path.Empty()) return;
    using Kind = SidebarItem::Kind;
    enum : UINT {
        kNewTab = kAppMenuFirst, kOtherPane, kParent, kPin, kUnpin, kRemoveRecent, kJump, kTerminal,
        kExtractTo, kExtractHere
    };
    const bool dir = item.directory;
    const bool pinned = std::find(pinned_.begin(), pinned_.end(), item.path) != pinned_.end();
    std::vector<AppMenuItem> top;
    if (dir) {
        if (MenuOn(kMenuNewTab)) top.push_back({kNewTab, L"Open in new tab"});
        if (MenuOn(kMenuOtherPane)) top.push_back({kOtherPane, L"Open in other pane"});
    }
    if (dir && item.kind != Kind::ThisPc && MenuOn(kMenuJumpList))
        top.push_back({kJump, IsJumpShortcut(item.path) ? L"Remove from taskbar jump list" : L"Add to taskbar jump list"});
    if (dir && item.kind != Kind::ThisPc && MenuOn(kMenuTerminal)) top.push_back({kTerminal, L"Open in Terminal"});
    if (!dir && IsArchiveName(item.path.FileName()) && MenuOn(kMenuExtract))
        top.push_back(ArchiveMenuItem(kExtractTo, kExtractHere, item.path));
    if (item.kind == Kind::Recent && item.path.Parent()) top.push_back({kParent, L"Open containing folder"});
    if (item.kind == Kind::Pinned) top.push_back({kUnpin, L"Unpin from sidebar"});   // mục đã ghim: luôn gỡ được
    else if (dir && item.kind != Kind::ThisPc && item.kind != Kind::Drive && !pinned && MenuOn(kMenuPinSidebar))
        top.push_back({kPin, L"Pin to sidebar"});
    if (item.kind == Kind::Recent) top.push_back({kRemoveRecent, L"Remove from Recent"});

    const UINT cmd = ShowShellContextMenu(hwnd_, {item.path}, screen, KeyDown(VK_SHIFT), [&](const std::wstring& verb) {
        if (_wcsicmp(verb.c_str(), L"rename") == 0) {
            BeginRenameSidebar(index);
            return true;
        }
        if (dir && (_wcsicmp(verb.c_str(), L"open") == 0 || _wcsicmp(verb.c_str(), L"ExplorerPlus") == 0)) {
            NavigateActive(item.path);
            return true;
        }
        return false;
    }, top);
    switch (cmd) {
    case kNewTab: OpenTab(ActiveSide(), item.path, true); break;
    case kOtherPane: {
        if (!dualPane_) ToggleDualPane();
        const PaneSide other = Other(ActiveSide());
        if (const TabState* t = ActiveTab(other)) tabs_->Navigate(t->id, item.path);
        break;
    }
    case kParent:
        NavigateActive(*item.path.Parent());
        if (const TabState* t = ActiveTab()) ExpectSelection(t->id, Utf8(item.path.FileName()), *item.path.Parent());
        break;
    case kPin: PinFolder(item.path); break;
    case kUnpin: UnpinFolder(item.path); break;
    case kRemoveRecent: HideRecent(item.path); break;
    case kJump: ToggleJumpShortcut(item.path); break;
    case kTerminal: OpenInTerminal(item.path); break;
    case kExtractTo: ExtractArchiveTo(item.path, true); break;
    case kExtractHere: ExtractArchiveTo(item.path, false); break;
    default: break;
    }
    ReloadPlaces();   // Shell có thể đã ghim / bỏ ghim Quick access, đổi nhãn ổ, đẩy USB ra...
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// Đổi tên một mục sidebar ngay tại dòng của nó: ổ đĩa → nhãn ổ; thư mục → tên thư mục.
void MainWindow::BeginRenameSidebar(size_t index) {
    if (index >= sidebarItems_.size()) return;
    const SidebarItem item = sidebarItems_[index];
    if (item.kind == SidebarItem::Kind::ThisPc || item.path.Empty()) return;
    ComputeLayout();
    const SidebarRow* row = nullptr;
    for (const auto& r : sidebarRows_)
        if (r.item == index) row = &r;
    if (!row) return;
    std::wstring old;
    D2D1_RECT_F box = D2D1::RectF(SidebarTextLeft(item, row->rect) - 4, row->rect.top + 3, row->rect.right - 4,
                                  row->rect.bottom - 3);
    if (item.kind == SidebarItem::Kind::Drive) {
        old = win32::Widen(item.drive.displayName);
        if (const size_t paren = old.rfind(L" ("); paren != std::wstring::npos) old.resize(paren);
        box.bottom = row->rect.top + 24;
    } else {
        old = win32::Widen(item.path.FileName());
    }
    RenameViaShell(item.path, old, ToPx(box));
}

// Ô sửa tên → IShellFolder::SetNameOf (UAC cho nhãn ổ hệ thống, giống Explorer).
void MainWindow::RenameViaShell(const Path& item, const std::wstring& oldName, const RECT& px) {
    edit_.Show(hwnd_, px, oldName, 0, -1, editFont_, [this, item, oldName](const std::wstring& text) {
        std::wstring name = text;
        while (!name.empty() && name.back() == L' ') name.pop_back();
        if (name == oldName) return;
        const bool drive = item.IsRoot();
        if (!drive) {   // thư mục: cùng quy tắc tên với đổi tên trong danh sách
            std::wstring error;
            name = CleanFileName(name, error);
            if (name.empty()) {
                ShowError(L"Couldn't rename", error);
                return;
            }
        }
        std::wstring error;
        if (!ShellRename(hwnd_, item, name, error)) {
            if (!error.empty()) ShowError(L"Couldn't rename", error);
            return;
        }
        if (!drive) {   // thư mục đã ghim: cập nhật đường dẫn
            if (const auto parent = item.Parent()) {
                const Path renamed = parent->Join(win32::Narrow(name));
                if (std::find(pinned_.begin(), pinned_.end(), item) != pinned_.end())
                    EditShared([&](SharedSettings& s) {
                        for (Path& p : s.pinned)
                            if (p == item) p = renamed;
                    });
            }
        }
        ReloadPlaces();
        if (tabs_)
            for (int s = 0; s < 2; ++s)
                for (const auto& t : tabs_->State().Pane(static_cast<PaneSide>(s)).tabs)
                    if (win32::IsThisPc(t.currentPath)) tabs_->Refresh(t.id);
    });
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
    if (const TabState* tab = ActiveTab()) tabs_->Refresh(tab->id);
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
        std::wstring content = L"Source: " + DisplayPath(r.source);
        if (!r.target.Empty() && !(r.target == r.source)) content += L"\nDestination: " + DisplayPath(r.target);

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
