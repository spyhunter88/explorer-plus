#include "QuickSearch.h"

#include <commctrl.h>
#include <commoncontrols.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <unordered_set>

#include "Format.h"
#include "QuickMatch.h"
#include "ShellIntegration.h"
#include "win32/Win32FileSystem.h"
#include "win32/Win32Util.h"

namespace {

constexpr wchar_t kClassName[] = L"ExplorerPlus.QuickSearch";
constexpr UINT     kMsgResults = WM_APP + 61;
constexpr UINT_PTR kScanTimer = 1;
constexpr UINT     kScanDelayMs = 150;   // chờ gõ xong rồi mới duyệt thư mục
constexpr size_t   kMaxUsedShown = 30;
constexpr size_t   kMaxScanResults = 300;

// Kích thước (DIP).
constexpr int kWidth = 640;
constexpr int kInputH = 54;
constexpr int kCaptionH = 28;
constexpr int kRowH = 46;
constexpr int kMaxRows = 8;
constexpr int kFooterH = 30;
constexpr int kSide = 10;     // lề trái / phải của danh sách
constexpr int kIconBox = 32;

enum : UINT { kCmdOpen = 1, kCmdReveal, kCmdCopyPath, kCmdForget };

COLORREF ToColorRef(const D2D1_COLOR_F& c) {
    auto b = [](float v) { return static_cast<BYTE>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return RGB(b(c.r), b(c.g), b(c.b));
}
// Màu `top` (có alpha) phủ lên nền `under`.
COLORREF Over(const D2D1_COLOR_F& top, const D2D1_COLOR_F& under) {
    const float a = top.a;
    return ToColorRef(D2D1::ColorF(top.r * a + under.r * (1 - a), top.g * a + under.g * (1 - a),
                                   top.b * a + under.b * (1 - a)));
}

// Khoá tìm kiếm: bỏ dấu (tách tổ hợp NFD rồi bỏ dấu phụ, đ → d) và chữ thường, để "bao cao" khớp "Báo cáo".
Utf8 SearchKey(std::wstring_view s) {
    if (s.empty()) return {};
    std::wstring decomposed;
    int n = NormalizeString(NormalizationD, s.data(), static_cast<int>(s.size()), nullptr, 0);
    for (int attempt = 0; n > 0 && attempt < 3; ++attempt) {
        decomposed.resize(static_cast<size_t>(n));
        n = NormalizeString(NormalizationD, s.data(), static_cast<int>(s.size()), decomposed.data(), n);
        if (n > 0) {
            decomposed.resize(static_cast<size_t>(n));
            break;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
        n = -n;   // ước lượng mới
    }
    if (n <= 0) decomposed.assign(s);
    std::wstring stripped;
    stripped.reserve(decomposed.size());
    for (wchar_t c : decomposed) {
        if (c >= 0x0300 && c <= 0x036F) continue;   // dấu phụ tổ hợp
        if (c == L'\u0111' || c == L'\u0110') c = L'd';
        stripped.push_back(c);
    }
    if (stripped.empty()) return {};
    std::wstring lower(stripped.size(), L'\0');
    const int m = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, stripped.data(),
                                static_cast<int>(stripped.size()), lower.data(), static_cast<int>(lower.size()),
                                nullptr, nullptr, 0);
    if (m <= 0) return win32::Narrow(stripped);
    lower.resize(static_cast<size_t>(m));
    return win32::Narrow(lower);
}

// Ổ mạng (UNC hoặc ổ ánh xạ): không kiểm tra file còn hay không — có thể treo khi mạng mất.
bool IsRemote(const Path& p, std::map<wchar_t, bool>& driveCache) {
    const Utf8& s = p.Str();
    if (s.size() >= 2 && s[0] == '/' && s[1] == '/') return true;
    if (s.size() >= 2 && s[1] == ':') {
        const wchar_t letter = static_cast<wchar_t>(towupper(static_cast<wchar_t>(s[0])));
        auto it = driveCache.find(letter);
        if (it == driveCache.end()) {
            const wchar_t root[] = {letter, L':', L'\\', 0};
            it = driveCache.emplace(letter, GetDriveTypeW(root) == DRIVE_REMOTE).first;
        }
        return it->second;
    }
    return false;
}

HIMAGELIST LargeImageList() {
    static HIMAGELIST list = [] {
        HIMAGELIST l = nullptr;
        SHGetImageList(SHIL_LARGE, IID_IImageList, reinterpret_cast<void**>(&l));
        return l;
    }();
    return list;
}

bool g_registered = false;

} // namespace

struct QuickSearch::Shared {
    std::mutex             mutex;
    std::vector<SearchHit> pending;
    bool                   finished = false;
    SearchEnd              end = SearchEnd::Completed;
    bool                   posted = false;
    HWND                   notify = nullptr;   // nullptr: khung đã ẩn / lần duyệt đã bị thay
    CancellationSource     cancel;

    void Notify() {   // gọi khi đang giữ mutex
        if (!posted && notify) {
            posted = true;
            PostMessageW(notify, kMsgResults, 0, 0);
        }
    }
};

QuickSearch::~QuickSearch() {
    if (hwnd_) DestroyWindow(hwnd_);
    Shutdown();
    for (HFONT f : {queryFont_, nameFont_, smallFont_})
        if (f) DeleteObject(f);
    if (editBrush_) DeleteObject(editBrush_);
}

void QuickSearch::Shutdown() {
    for (Worker& w : workers_) {
        std::lock_guard lock(w.shared->mutex);
        w.shared->notify = nullptr;
        w.shared->cancel.Cancel();
    }
    for (Worker& w : workers_)
        if (w.thread.joinable()) w.thread.join();
    workers_.clear();
    current_.reset();
}

void QuickSearch::ReapWorkers() {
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
        it->thread.join();
        it = workers_.erase(it);
    }
}

// ---------------------------------------------------------------------------
// Hiện / ẩn
// ---------------------------------------------------------------------------

void QuickSearch::Create(HWND owner) {
    if (!g_registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        g_registered = RegisterClassExW(&wc) != 0;
    }
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"Quick search", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 10, 10,
                            owner, nullptr, GetModuleHandleW(nullptr), this);
    if (!hwnd_) return;
    const DWORD corner = 2;   // DWMWCP_ROUND (Windows 11; Windows 10 bỏ qua)
    roundCorners_ = SUCCEEDED(DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner)));
    edit_ = CreateWindowExW(0, WC_EDITW, L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd_, nullptr,
                            GetModuleHandleW(nullptr), nullptr);
    SendMessageW(edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search files and folders by name"));
    SetWindowSubclass(edit_, EditProc, 1, reinterpret_cast<DWORD_PTR>(this));
}

void QuickSearch::Show(HWND owner, const Path& root, const Theme& theme) {
    if (hwnd_ && owner_ != owner) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    owner_ = owner;
    if (!hwnd_) Create(owner);
    if (!hwnd_) return;
    theme_ = theme;
    root_ = root;
    const UINT dpi = GetDpiForWindow(owner);
    if (dpi != dpi_ || !queryFont_) {
        dpi_ = dpi ? dpi : 96;
        UpdateFonts();
    }
    if (editBrush_) DeleteObject(editBrush_);
    editBrush_ = CreateSolidBrush(ToColorRef(theme_.pane));
    const COLORREF border = ToColorRef(theme_.border);
    DwmSetWindowAttribute(hwnd_, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));

    // Danh sách hay dùng: nạp mới mỗi lần mở (cửa sổ khác có thể vừa ghi usage.txt).
    usedAll_.clear();
    usedKeys_.clear();
    if (callbacks_.usedItems) {
        std::map<wchar_t, bool> remote;
        for (UsedItem& u : callbacks_.usedItems()) {
            if (!IsRemote(u.path, remote)) {
                const DWORD attrs = GetFileAttributesW(win32::ToNativePath(u.path).c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES) continue;   // đã xoá / ổ đã rút: ẩn, không quên
                u.directory = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            }
            usedKeys_.push_back(SearchKey(win32::Widen(u.path.FileName())));
            usedAll_.push_back(std::move(u));
        }
    }

    // Đặt phía trên cửa sổ chính, căn giữa, như Spotlight.
    RECT ownerRect{};
    GetWindowRect(owner, &ownerRect);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);
    const int width = std::min(Px(kWidth), static_cast<int>(mi.rcWork.right - mi.rcWork.left) - Px(20));
    int x = (ownerRect.left + ownerRect.right - width) / 2;
    int y = ownerRect.top + std::max(Px(70), static_cast<int>((ownerRect.bottom - ownerRect.top) / 7));
    x = std::clamp(x, static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - width);
    y = std::clamp(y, static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - Px(200));
    SetWindowPos(hwnd_, HWND_TOP, x, y, width, Px(kInputH), SWP_NOACTIVATE);

    OnQueryChanged();   // giữ chữ lần trước (như Spotlight), làm mới kết quả cho thư mục hiện tại
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(edit_);
    SendMessageW(edit_, EM_SETSEL, 0, -1);
}

void QuickSearch::Hide() {
    if (!hwnd_ || !IsWindowVisible(hwnd_)) return;
    CancelScan();
    KillTimer(hwnd_, kScanTimer);
    const bool active = GetForegroundWindow() == hwnd_;
    ShowWindow(hwnd_, SW_HIDE);
    if (active && owner_) SetForegroundWindow(owner_);   // bấm ra ngoài: không giành lại tiêu điểm
}

void QuickSearch::UpdateFonts() {
    for (HFONT* f : {&queryFont_, &nameFont_, &smallFont_}) {
        if (*f) DeleteObject(*f);
        *f = nullptr;
    }
    auto make = [&](int dip, int weight) {
        return CreateFontW(-Px(dip), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    queryFont_ = make(20, FW_NORMAL);
    nameFont_ = make(14, FW_NORMAL);
    smallFont_ = make(12, FW_NORMAL);
    if (edit_) SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(queryFont_), TRUE);
}

int QuickSearch::VisibleRows() const {
    return std::clamp(static_cast<int>(items_.size()), 1, kMaxRows);
}

void QuickSearch::Layout() {
    if (!hwnd_) return;
    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    const int width = rc.right - rc.left;
    const int height = Px(kInputH) + 1 + Px(kCaptionH) + VisibleRows() * Px(kRowH) + Px(6) + 1 + Px(kFooterH);
    if (rc.bottom - rc.top != height)
        SetWindowPos(hwnd_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    // Ô nhập: căn giữa theo chiều dọc của dòng nhập.
    HDC dc = GetDC(edit_);
    HGDIOBJ old = SelectObject(dc, queryFont_);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(edit_, dc);
    const int editH = tm.tmHeight + Px(4);
    const int left = Px(48);
    MoveWindow(edit_, left, (Px(kInputH) - editH) / 2, width - left - Px(16), editH, TRUE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Truy vấn và kết quả
// ---------------------------------------------------------------------------

std::wstring QuickSearch::Query() const {
    if (!edit_) return {};
    const int n = GetWindowTextLengthW(edit_);
    std::wstring s(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(edit_, s.data(), n + 1);
    s.resize(static_cast<size_t>(n));
    return s;
}

void QuickSearch::OnQueryChanged() {
    queryKey_ = SearchKey(Query());
    CancelScan();
    scanned_.clear();
    scanLimited_ = false;
    RebuildUsedMatches();
    top_ = 0;
    selected_ = -1;
    Rebuild();
    KillTimer(hwnd_, kScanTimer);
    if (!LongestQueryToken(queryKey_).empty() && !root_.Empty()) {
        scanning_ = true;   // hiện "Searching…" ngay, việc duyệt bắt đầu sau khi gõ xong
        SetTimer(hwnd_, kScanTimer, kScanDelayMs, nullptr);
    }
}

void QuickSearch::RebuildUsedMatches() {
    used_.clear();
    const bool empty = LongestQueryToken(queryKey_).empty();
    for (size_t i = 0; i < usedAll_.size(); ++i) {
        const UsedItem& u = usedAll_[i];
        int score = 0;
        if (empty) {
            if (u.directory) continue;   // ô trống: chỉ file hay dùng
            if (used_.size() >= kMaxUsedShown) break;
        } else {
            const auto s = QuickMatchScore(usedKeys_[i], queryKey_);
            if (!s) continue;
            score = *s;
        }
        Item it;
        it.path = u.path;
        it.key = win32::PathKeyOf(u.path);
        it.directory = u.directory;
        it.used = true;
        it.opens = u.opens;
        it.weight = u.weight;
        it.score = score;
        it.name = win32::Widen(u.path.FileName());
        if (const auto parent = u.path.Parent()) it.folder = DisplayPath(*parent);
        used_.push_back(std::move(it));
    }
    if (!empty) {
        std::stable_sort(used_.begin(), used_.end(), [](const Item& a, const Item& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.weight > b.weight;
        });
        if (used_.size() > kMaxUsedShown) used_.resize(kMaxUsedShown);
    }
}

void QuickSearch::CancelScan() {
    if (current_) {
        std::lock_guard lock(current_->mutex);
        current_->notify = nullptr;
        current_->cancel.Cancel();
    }
    current_.reset();
    scanning_ = false;
}

void QuickSearch::StartScan() {
    CancelScan();
    if (LongestQueryToken(queryKey_).empty() || root_.Empty()) return;
    SearchOptions options;
    if (win32::IsThisPc(root_)) {
        if (callbacks_.thisPcRoots) options.roots = callbacks_.thisPcRoots();
    } else {
        options.roots = {root_};
    }
    if (options.roots.empty()) return;
    options.maxResults = kMaxScanResults;
    options.includeFolders = true;
    options.nameFilter = [query = queryKey_](std::string_view name) {
        return QuickMatchScore(SearchKey(win32::Widen(name)), query).has_value();
    };
    ReapWorkers();
    auto shared = std::make_shared<Shared>();
    shared->notify = hwnd_;
    current_ = shared;
    scanning_ = true;
    std::thread worker([shared, options = std::move(options)] {
        Win32FileSystem fs;
        const SearchEnd end = RunFileSearch(fs, options, shared->cancel.Token(),
                                            [&](std::vector<SearchHit>&& hits, const SearchProgress&) {
                                                if (hits.empty()) return;
                                                std::lock_guard lock(shared->mutex);
                                                for (SearchHit& h : hits) shared->pending.push_back(std::move(h));
                                                shared->Notify();
                                            });
        std::lock_guard lock(shared->mutex);
        shared->finished = true;
        shared->end = end;
        shared->Notify();
    });
    workers_.push_back(Worker{shared, std::move(worker)});
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void QuickSearch::DrainResults() {
    if (!current_) return;
    std::vector<SearchHit> hits;
    bool finished = false;
    SearchEnd end = SearchEnd::Completed;
    {
        std::lock_guard lock(current_->mutex);
        current_->posted = false;
        hits.swap(current_->pending);
        finished = current_->finished;
        end = current_->end;
    }
    if (finished) {
        ReapWorkers();
        scanning_ = false;
        scanLimited_ = end == SearchEnd::LimitReached;
    }
    if (!hits.empty()) {
        std::unordered_set<Utf8> seen;
        for (const Item& u : used_) seen.insert(u.key);
        for (SearchHit& h : hits) {
            Item it;
            it.key = win32::PathKeyOf(h.path);
            if (seen.count(it.key)) continue;   // đã có trong phần hay dùng
            it.name = win32::Widen(h.path.FileName());
            it.score = QuickMatchScore(SearchKey(it.name), queryKey_).value_or(0);
            it.directory = h.directory;
            it.depth = h.depth;
            if (const auto parent = h.path.Parent()) it.folder = DisplayPath(*parent);
            it.path = std::move(h.path);
            scanned_.push_back(std::move(it));
        }
        std::stable_sort(scanned_.begin(), scanned_.end(), [](const Item& a, const Item& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.depth < b.depth;   // nông trước
        });
    }
    Rebuild();
}

void QuickSearch::Rebuild() {
    const Utf8 keep = selected_ >= 0 && static_cast<size_t>(selected_) < items_.size()
                          ? items_[static_cast<size_t>(selected_)].key
                          : Utf8();
    // Giữ icon đã tra (mỗi lần gõ đều dựng lại danh sách).
    std::map<Utf8, int> icons;
    for (const Item& it : items_)
        if (it.icon >= 0) icons[it.key] = it.icon;
    items_.clear();
    items_.reserve(used_.size() + scanned_.size());
    for (const Item& it : used_) items_.push_back(it);
    for (const Item& it : scanned_) items_.push_back(it);
    selected_ = items_.empty() ? -1 : 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (auto ic = icons.find(items_[i].key); ic != icons.end()) items_[i].icon = ic->second;
        if (!keep.empty() && items_[i].key == keep) selected_ = static_cast<int>(i);
    }
    hover_ = -1;
    EnsureVisible();
    Layout();
}

// ---------------------------------------------------------------------------
// Chọn / mở
// ---------------------------------------------------------------------------

void QuickSearch::MoveSelection(int delta) {
    if (items_.empty()) return;
    const int n = static_cast<int>(items_.size());
    if (selected_ < 0) selected_ = 0;
    else if (delta == 1 || delta == -1) selected_ = (selected_ + delta + n) % n;   // vòng quanh, như Spotlight
    else selected_ = std::clamp(selected_ + delta, 0, n - 1);
    EnsureVisible();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void QuickSearch::EnsureVisible() {
    const int rows = VisibleRows();
    const int n = static_cast<int>(items_.size());
    if (selected_ >= 0) {
        if (selected_ < top_) top_ = selected_;
        if (selected_ >= top_ + rows) top_ = selected_ - rows + 1;
    }
    top_ = std::clamp(top_, 0, std::max(0, n - rows));
}

void QuickSearch::Activate(int index, bool reveal) {
    if (index < 0 || static_cast<size_t>(index) >= items_.size()) return;
    const Item item = items_[static_cast<size_t>(index)];
    Hide();
    if (reveal) {
        if (callbacks_.reveal) callbacks_.reveal(item.path);
    } else if (item.directory) {
        if (callbacks_.openFolder) callbacks_.openFolder(item.path);
    } else if (callbacks_.openFile) {
        callbacks_.openFile(item.path);
    }
}

void QuickSearch::Forget(int index) {
    if (index < 0 || static_cast<size_t>(index) >= items_.size()) return;
    const Item& item = items_[static_cast<size_t>(index)];
    if (!item.used || item.directory) return;
    if (callbacks_.forget) callbacks_.forget(item.path);
    for (size_t i = 0; i < usedAll_.size(); ++i) {
        if (usedAll_[i].path == item.path) {
            usedAll_.erase(usedAll_.begin() + static_cast<std::ptrdiff_t>(i));
            usedKeys_.erase(usedKeys_.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    RebuildUsedMatches();
    Rebuild();
    if (!items_.empty()) selected_ = std::min(index, static_cast<int>(items_.size()) - 1);   // ở yên vị trí cũ
    EnsureVisible();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void QuickSearch::ShowContextMenu(int index, POINT screen) {
    if (index < 0 || static_cast<size_t>(index) >= items_.size()) return;
    selected_ = index;
    InvalidateRect(hwnd_, nullptr, FALSE);
    const Item& item = items_[static_cast<size_t>(index)];
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdOpen, L"&Open\tEnter");
    AppendMenuW(menu, MF_STRING, kCmdReveal, L"Show in &folder\tCtrl+Enter");
    AppendMenuW(menu, MF_STRING, kCmdCopyPath, L"&Copy path");
    if (item.used && !item.directory) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kCmdForget, L"&Remove from frequently used\tShift+Del");
    }
    SetMenuDefaultItem(menu, kCmdOpen, FALSE);
    const UINT cmd = static_cast<UINT>(
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x, screen.y, 0, hwnd_, nullptr));
    DestroyMenu(menu);
    switch (cmd) {
    case kCmdOpen: Activate(index, false); break;
    case kCmdReveal: Activate(index, true); break;
    case kCmdCopyPath: SetClipboardText(hwnd_, DisplayPath(item.path)); break;
    case kCmdForget: Forget(index); break;
    default: break;
    }
}

int QuickSearch::ItemAt(POINT pt) const {
    const int listTop = Px(kInputH) + 1 + Px(kCaptionH);
    if (pt.y < listTop) return -1;
    const int row = (pt.y - listTop) / Px(kRowH);
    if (row >= VisibleRows()) return -1;
    const int index = top_ + row;
    return index < static_cast<int>(items_.size()) ? index : -1;
}

int QuickSearch::IconFor(const Item& item) {
    static std::map<std::wstring, int> byExt;
    SHFILEINFOW sfi{};
    if (item.directory) {
        static const int folder = [] {
            SHFILEINFOW f{};
            SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &f, sizeof(f),
                           SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES);
            return f.iIcon;
        }();
        return folder;
    }
    const size_t dot = item.name.rfind(L'.');
    std::wstring ext = dot == std::wstring::npos ? std::wstring() : item.name.substr(dot);
    for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
    // Các loại có icon riêng từng file: hỏi chính file đó (chỉ ổ cục bộ — tra Shell trên ổ mạng có thể chậm).
    const bool own = ext == L".exe" || ext == L".lnk" || ext == L".ico" || ext == L".url" || ext == L".appref-ms";
    std::map<wchar_t, bool> remote;
    if (own && !IsRemote(item.path, remote)) {
        if (SHGetFileInfoW(win32::ToShellPath(item.path).c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX))
            return sfi.iIcon;
    }
    if (auto it = byExt.find(ext); it != byExt.end()) return it->second;
    SHGetFileInfoW((L"file" + ext).c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                   SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES);
    byExt[ext] = sfi.iIcon;
    return sfi.iIcon;
}

// ---------------------------------------------------------------------------
// Vẽ
// ---------------------------------------------------------------------------

void QuickSearch::Paint(HDC target) {
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int W = client.right, H = client.bottom;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, W, H);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    HGDIOBJ oldFont = SelectObject(dc, smallFont_);
    SetBkMode(dc, TRANSPARENT);

    const COLORREF bg = ToColorRef(theme_.pane), text = ToColorRef(theme_.text), dim = ToColorRef(theme_.textDim);
    const COLORREF line = ToColorRef(theme_.border);
    auto fill = [&](const RECT& r, COLORREF c) {
        SetDCBrushColor(dc, c);
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    };
    fill(client, bg);

    // Kính lúp.
    {
        const int cx = Px(24), cy = Px(kInputH) / 2 - Px(2), r = Px(7);
        HPEN pen = CreatePen(PS_SOLID, std::max(1, Px(2)), dim);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
        MoveToEx(dc, cx + r * 7 / 10, cy + r * 7 / 10, nullptr);
        LineTo(dc, cx + r * 7 / 10 + Px(6), cy + r * 7 / 10 + Px(6));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }
    int y = Px(kInputH);
    fill(RECT{0, y, W, y + 1}, line);
    y += 1;

    // Dòng chú thích: nhóm đang hiện + trạng thái duyệt.
    const bool emptyQuery = LongestQueryToken(queryKey_).empty();
    std::wstring caption, status;
    if (emptyQuery) {
        caption = L"Frequently used";
    } else {
        caption = root_.Empty() ? L"Results" : L"Results in " + TabTitle(root_);
        if (scanning_) status = L"Searching…";
        else if (scanLimited_) status = L"First " + std::to_wstring(kMaxScanResults) + L" matches";
        else status = CountText(items_.size(), L"result");
    }
    SetTextColor(dc, dim);
    RECT cap{Px(kSide + 6), y, W - Px(kSide + 6), y + Px(kCaptionH)};
    DrawTextW(dc, caption.c_str(), -1, &cap, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    DrawTextW(dc, status.c_str(), -1, &cap, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    y += Px(kCaptionH);

    // Danh sách.
    const int rows = VisibleRows();
    const int listTop = y, rowH = Px(kRowH);
    if (items_.empty()) {
        std::wstring msg;
        if (emptyQuery) {
            msg = L"Files you open will show up here. Type to search";
            msg += root_.Empty() ? L"." : L" in \u201C" + TabTitle(root_) + L"\u201D.";
        } else {
            msg = scanning_ ? L"Searching…" : L"No matches. Press F3 for advanced search.";
        }
        SelectObject(dc, nameFont_);
        RECT r{Px(kSide + 6), listTop, W - Px(kSide + 6), listTop + rowH};
        DrawTextW(dc, msg.c_str(), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    HIMAGELIST images = LargeImageList();
    int iconW = Px(kIconBox), iconH = Px(kIconBox);
    if (images) ImageList_GetIconSize(images, &iconW, &iconH);
    const bool scroll = static_cast<int>(items_.size()) > rows;
    const int right = W - Px(kSide) - (scroll ? Px(6) : 0);
    for (int i = 0; i < rows; ++i) {
        const int index = top_ + i;
        if (index >= static_cast<int>(items_.size())) break;
        Item& it = items_[static_cast<size_t>(index)];
        const RECT row{Px(kSide), listTop + i * rowH, right, listTop + (i + 1) * rowH};
        if (index == selected_ || index == hover_) {
            const COLORREF c = index == selected_ ? Over(theme_.selection, theme_.pane) : Over(theme_.hover, theme_.pane);
            SetDCBrushColor(dc, c);
            SetDCPenColor(dc, c);
            HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
            HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
            RoundRect(dc, row.left, row.top + Px(1), row.right, row.bottom - Px(1), Px(8), Px(8));
            SelectObject(dc, oldPen);
            SelectObject(dc, oldBrush);
        }
        const int boxX = row.left + Px(8), boxY = row.top + (rowH - Px(kIconBox)) / 2;
        if (images) {
            if (it.icon < 0) it.icon = IconFor(it);
            ImageList_Draw(images, it.icon, dc, boxX + (Px(kIconBox) - iconW) / 2, boxY + (Px(kIconBox) - iconH) / 2,
                           ILD_TRANSPARENT);
        }
        const int textX = boxX + Px(kIconBox) + Px(10);
        // Bên phải: số lần đã mở (file hay dùng).
        int textRight = row.right - Px(10);
        if (it.used && !it.directory && it.opens > 0) {
            SelectObject(dc, smallFont_);
            SetTextColor(dc, dim);
            const std::wstring badge = L"opened " + std::to_wstring(it.opens) + L"\u00D7";
            RECT b{textX, row.top, textRight, row.top + rowH / 2 + Px(4)};
            DrawTextW(dc, badge.c_str(), -1, &b, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
            SIZE sz{};
            GetTextExtentPoint32W(dc, badge.c_str(), static_cast<int>(badge.size()), &sz);
            textRight -= sz.cx + Px(12);
        }
        SelectObject(dc, nameFont_);
        SetTextColor(dc, text);
        RECT nr{textX, row.top + Px(4), textRight, row.top + rowH / 2 + Px(4)};
        DrawTextW(dc, it.name.c_str(), -1, &nr, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, smallFont_);
        SetTextColor(dc, dim);
        RECT fr{textX, row.top + rowH / 2 + Px(4), row.right - Px(10), row.bottom - Px(4)};
        DrawTextW(dc, it.folder.c_str(), -1, &fr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
    }
    // Thanh cuộn mảnh (chỉ báo vị trí).
    if (scroll) {
        const int n = static_cast<int>(items_.size());
        const int trackTop = listTop + Px(4), trackH = rows * rowH - Px(8);
        const int thumbH = std::max(Px(20), trackH * rows / n);
        const int thumbY = trackTop + (trackH - thumbH) * top_ / std::max(1, n - rows);
        fill(RECT{W - Px(kSide) - Px(3), thumbY, W - Px(kSide), thumbY + thumbH}, ToColorRef(theme_.scrollThumb));
    }
    y = listTop + rows * rowH + Px(6);
    fill(RECT{0, y, W, y + 1}, line);
    y += 1;

    // Gợi ý phím.
    SelectObject(dc, smallFont_);
    SetTextColor(dc, dim);
    RECT foot{Px(kSide + 6), y, W - Px(kSide + 6), H};
    const wchar_t* hints = emptyQuery
        ? L"\u21B5 Open    Ctrl+\u21B5 Show in folder    Shift+Del Remove from list    Esc Close"
        : L"\u21B5 Open    Ctrl+\u21B5 Show in folder    F3 Advanced search    Esc Close";
    DrawTextW(dc, hints, -1, &foot, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // Windows 10 không bo góc / không có viền DWM: tự vẽ viền.
    if (!roundCorners_) {
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        SetDCPenColor(dc, line);
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(DC_PEN));
        Rectangle(dc, 0, 0, W, H);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
    }

    BitBlt(target, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// ---------------------------------------------------------------------------
// Thông điệp
// ---------------------------------------------------------------------------

LRESULT CALLBACK QuickSearch::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<QuickSearch*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    auto* self = reinterpret_cast<QuickSearch*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->HandleMessage(msg, wp, lp);
}

LRESULT QuickSearch::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd_, &ps);
        Paint(dc);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, ToColorRef(theme_.text));
        SetBkColor(dc, ToColorRef(theme_.pane));
        return reinterpret_cast<LRESULT>(editBrush_);
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == edit_ && HIWORD(wp) == EN_CHANGE) OnQueryChanged();
        return 0;
    case WM_TIMER:
        if (wp == kScanTimer) {
            KillTimer(hwnd_, kScanTimer);
            StartScan();
        }
        return 0;
    case kMsgResults: DrainResults(); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) Hide();   // bấm ra ngoài: đóng như Spotlight
        else if (edit_) SetFocus(edit_);
        return 0;
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    case WM_MOUSEMOVE: {
        const int h = ItemAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (h != hover_) {
            hover_ = h;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (hover_ >= 0) {
            hover_ = -1;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        const int i = ItemAt({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (i >= 0) Activate(i, (wp & MK_CONTROL) != 0);
        else SetFocus(edit_);
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        const int i = ItemAt(pt);
        ClientToScreen(hwnd_, &pt);
        ShowContextMenu(i, pt);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        const int rows = VisibleRows();
        top_ = std::clamp(top_ - delta / WHEEL_DELTA * 3, 0, std::max(0, static_cast<int>(items_.size()) - rows));
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_DPICHANGED:
        dpi_ = HIWORD(wp);
        UpdateFonts();
        Layout();
        return 0;
    case WM_DESTROY:
        CancelScan();
        hwnd_ = nullptr;
        edit_ = nullptr;
        return 0;
    default: return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

LRESULT CALLBACK QuickSearch::EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    auto* self = reinterpret_cast<QuickSearch*>(ref);
    switch (msg) {
    case WM_KEYDOWN:
        if (self->HandleEditKey(static_cast<UINT>(wp))) return 0;
        break;
    case WM_CHAR:
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == L'\n') return 0;   // không kêu "bíp"
        if (wp == 0x7F) {   // Ctrl+Backspace: xoá từ trước con trỏ
            DWORD start = 0, end = 0;
            SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            const std::wstring q = self->Query();
            size_t i = std::min<size_t>(start, q.size());
            if (start == end) {
                while (i > 0 && iswspace(q[i - 1])) --i;
                while (i > 0 && !iswspace(q[i - 1])) --i;
            }
            SendMessageW(hwnd, EM_SETSEL, i, end);
            SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L""));
            return 0;
        }
        break;
    case WM_NCDESTROY: RemoveWindowSubclass(hwnd, EditProc, 1); break;
    default: break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

bool QuickSearch::HandleEditKey(UINT vk) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    switch (vk) {
    case VK_DOWN: MoveSelection(1); return true;
    case VK_UP: MoveSelection(-1); return true;
    case VK_NEXT: MoveSelection(VisibleRows()); return true;
    case VK_PRIOR: MoveSelection(-VisibleRows()); return true;
    case VK_RETURN: Activate(selected_, ctrl); return true;
    case VK_ESCAPE:
        if (GetWindowTextLengthW(edit_) > 0) SetWindowTextW(edit_, L"");   // lần đầu: xoá chữ; lần hai: đóng
        else Hide();
        return true;
    case VK_F3: {
        const std::wstring q = Query();
        Hide();
        if (callbacks_.advancedSearch) callbacks_.advancedSearch(q);
        return true;
    }
    case VK_DELETE: {
        DWORD start = 0, end = 0;
        SendMessageW(edit_, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        if (shift && start == end && selected_ >= 0 && items_[static_cast<size_t>(selected_)].used) {
            Forget(selected_);
            return true;
        }
        return false;
    }
    case VK_F10:
        if (!shift) return false;
        [[fallthrough]];
    case VK_APPS:   // phím Menu / Shift+F10: menu của mục đang chọn
        if (selected_ >= 0) {
            const int row = selected_ - top_;
            POINT pt{Px(kSide + 48), Px(kInputH) + 1 + Px(kCaptionH) + (row + 1) * Px(kRowH)};
            ClientToScreen(hwnd_, &pt);
            ShowContextMenu(selected_, pt);
        }
        return true;
    case 'F':
        if (ctrl) {   // Ctrl+F lần nữa: chọn lại toàn bộ chữ
            SendMessageW(edit_, EM_SETSEL, 0, -1);
            return true;
        }
        return false;
    case 'A':
        if (ctrl) {
            SendMessageW(edit_, EM_SETSEL, 0, -1);
            return true;
        }
        return false;
    default: return false;
    }
}
