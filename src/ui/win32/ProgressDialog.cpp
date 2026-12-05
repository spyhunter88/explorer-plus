#include "ProgressDialog.h"

#include <commctrl.h>
#include <windowsx.h>

#include <algorithm>

#include "AnimatedProgress.h"
#include "DialogTemplate.h"
#include "Format.h"
#include "ShellIntegration.h"

namespace {

// ---------------------------------------------------------------------------
// Dòng tiêu đề job: chữ thường + tên thư mục nguồn / đích màu liên kết (gạch chân khi rê chuột).
// Bấm tên thư mục: mở nó; chuột phải: Open folder / Copy path. Thiếu chỗ thì các đoạn `shrink` chia nhau phần còn
// lại (đoạn ngắn giữ nguyên, đoạn dài bị cắt "…"), chữ cố định ("Copying ", " from "…) không bị cắt.
// ---------------------------------------------------------------------------

constexpr const wchar_t* kTitleClass = L"ExplorerPlus.JobTitle";
constexpr UINT kSetPartsMessage = WM_APP + 1;     // tới ô tiêu đề; lp: const JobTitleParts*
constexpr UINT kOpenFolderMessage = WM_APP + 2;   // ô tiêu đề → hộp thoại; lp: const Path*
constexpr UINT kCmdOpenFolder = 1, kCmdCopyPath = 2;

struct TitleView {
    JobTitleParts     parts;
    HFONT             font = nullptr;        // font của hộp thoại (không sở hữu)
    HFONT             underline = nullptr;   // bản gạch chân của `font` (sở hữu)
    std::vector<RECT> rects;                 // vị trí từng đoạn, tính lại khi đổi chữ / font / cỡ
    int               hover = -1;            // đoạn thư mục dưới chuột
    int               pressed = -1;          // đoạn thư mục nhấn chuột trái
    bool              tracking = false;      // đã đăng ký WM_MOUSELEAVE
};

TitleView* ViewOf(HWND hwnd) { return reinterpret_cast<TitleView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)); }

void LayoutTitle(HWND hwnd, TitleView& v) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const size_t n = v.parts.size();
    v.rects.assign(n, RECT{});
    if (n == 0) return;
    HDC dc = GetDC(hwnd);
    HGDIOBJ old = SelectObject(dc, v.font ? v.font : GetStockObject(DEFAULT_GUI_FONT));
    std::vector<int> want(n), width(n);
    std::vector<size_t> shrink;
    int fixed = 0;
    for (size_t i = 0; i < n; ++i) {
        SIZE sz{};
        GetTextExtentPoint32W(dc, v.parts[i].text.c_str(), static_cast<int>(v.parts[i].text.size()), &sz);
        want[i] = sz.cx;
        if (v.parts[i].shrink) {
            shrink.push_back(i);
        } else {
            width[i] = sz.cx;
            fixed += sz.cx;
        }
    }
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    // Chia đều phần còn lại, đoạn ngắn hơn phần chia giữ nguyên và nhường chỗ thừa cho đoạn sau.
    std::sort(shrink.begin(), shrink.end(), [&](size_t a, size_t b) { return want[a] < want[b]; });
    int remaining = std::max(0, static_cast<int>(rc.right) - fixed);
    for (size_t k = 0; k < shrink.size(); ++k) {
        const size_t i = shrink[k];
        width[i] = std::min(want[i], remaining / static_cast<int>(shrink.size() - k));
        remaining -= width[i];
    }
    int x = 0;
    for (size_t i = 0; i < n; ++i) {
        v.rects[i] = RECT{x, 0, std::min<LONG>(x + width[i], rc.right), rc.bottom};
        x += width[i];
    }
}

int TitleHit(const TitleView& v, POINT pt) {
    for (size_t i = 0; i < v.parts.size() && i < v.rects.size(); ++i)
        if (!v.parts[i].folder.Empty() && PtInRect(&v.rects[i], pt)) return static_cast<int>(i);
    return -1;
}

std::wstring JoinParts(const JobTitleParts& parts) {
    std::wstring s;
    for (const JobTitlePart& p : parts) s += p.text;
    return s;
}

// Menu chuột phải của một tên thư mục. Trong vòng lặp menu, job có thể xong làm ô tiêu đề (hoặc cả hộp thoại)
// bị huỷ: hàm chỉ dùng bản sao đường dẫn và kiểm tra hộp thoại còn sống trước khi làm gì.
void ShowFolderMenu(HWND dialog, Path folder, POINT screen) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdOpenFolder, L"&Open folder");
    AppendMenuW(menu, MF_STRING, kCmdCopyPath, L"&Copy path");
    SetMenuDefaultItem(menu, kCmdOpenFolder, FALSE);
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x,
                                                      screen.y, 0, dialog, nullptr));
    DestroyMenu(menu);
    if (!IsWindow(dialog)) return;
    if (cmd == kCmdOpenFolder) SendMessageW(dialog, kOpenFolderMessage, 0, reinterpret_cast<LPARAM>(&folder));
    else if (cmd == kCmdCopyPath) SetClipboardText(dialog, DisplayPath(folder));
}

void PaintTitle(HWND hwnd, const TitleView& v) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    // Nền và màu chữ như STATIC của hộp thoại.
    auto bg = reinterpret_cast<HBRUSH>(
        SendMessageW(GetParent(hwnd), WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(hwnd)));
    FillRect(dc, &rc, bg ? bg : GetSysColorBrush(COLOR_3DFACE));
    const COLORREF textColor = GetTextColor(dc);
    const COLORREF linkColor = GetSysColor(COLOR_HOTLIGHT);
    SetBkMode(dc, TRANSPARENT);
    HFONT base = v.font ? v.font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    HGDIOBJ old = SelectObject(dc, base);
    for (size_t i = 0; i < v.parts.size() && i < v.rects.size(); ++i) {
        const JobTitlePart& p = v.parts[i];
        RECT r = v.rects[i];
        if (r.right <= r.left) continue;
        const bool link = !p.folder.Empty();
        SelectObject(dc, link && static_cast<int>(i) == v.hover && v.underline ? v.underline : base);
        SetTextColor(dc, link ? linkColor : textColor);
        DrawTextW(dc, p.text.c_str(), static_cast<int>(p.text.size()), &r,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    SelectObject(dc, old);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK TitleProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(new TitleView));
    TitleView* v = ViewOf(hwnd);
    if (!v) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_NCDESTROY:
        if (v->underline) DeleteObject(v->underline);
        delete v;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SETFONT: {
        v->font = reinterpret_cast<HFONT>(wp);
        if (v->underline) DeleteObject(v->underline);
        v->underline = nullptr;
        LOGFONTW lf{};
        if (v->font && GetObjectW(v->font, sizeof(lf), &lf)) {
            lf.lfUnderline = TRUE;
            v->underline = CreateFontIndirectW(&lf);
        }
        LayoutTitle(hwnd, *v);
        if (LOWORD(lp)) InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }
    case WM_GETFONT:
        return reinterpret_cast<LRESULT>(v->font);
    case kSetPartsMessage: {
        const auto& parts = *reinterpret_cast<const JobTitleParts*>(lp);
        if (parts == v->parts) return 0;   // không vẽ lại khi không đổi (đỡ nháy)
        v->parts = parts;
        v->hover = v->pressed = -1;
        SetWindowTextW(hwnd, JoinParts(parts).c_str());   // cho trình đọc màn hình / GetWindowText
        LayoutTitle(hwnd, *v);
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }
    case WM_SIZE:
        LayoutTitle(hwnd, *v);
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    case WM_ERASEBKGND:
        return 1;   // WM_PAINT tô nền
    case WM_PAINT:
        PaintTitle(hwnd, *v);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (TitleHit(*v, pt) >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_MOUSEMOVE: {
        if (!v->tracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            v->tracking = TrackMouseEvent(&tme) != FALSE;
        }
        const int hit = TitleHit(*v, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (hit != v->hover) {
            v->hover = hit;
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        v->tracking = false;
        v->pressed = -1;
        if (v->hover >= 0) {
            v->hover = -1;
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        v->pressed = TitleHit(*v, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_LBUTTONUP: {
        const int hit = TitleHit(*v, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        const bool click = hit >= 0 && hit == v->pressed;
        v->pressed = -1;
        if (click) {
            const Path folder = v->parts[static_cast<size_t>(hit)].folder;
            SendMessageW(GetParent(hwnd), kOpenFolderMessage, 0, reinterpret_cast<LPARAM>(&folder));
        }
        return 0;   // không dùng `v` sau khi gửi: hộp thoại có thể dựng lại các dòng
    }
    case WM_CONTEXTMENU: {
        POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (screen.x == -1 && screen.y == -1) return 0;   // bàn phím: ô tiêu đề không nhận focus
        POINT pt = screen;
        ScreenToClient(hwnd, &pt);
        const int hit = TitleHit(*v, pt);
        if (hit < 0) return 0;
        ShowFolderMenu(GetParent(hwnd), v->parts[static_cast<size_t>(hit)].folder, screen);
        return 0;   // ô tiêu đề có thể đã bị huỷ trong vòng lặp menu
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void RegisterTitleClass() {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = TitleProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTitleClass;
    registered = RegisterClassExW(&wc) != 0;
}

// ---------------------------------------------------------------------------

// Bố cục theo đơn vị hộp thoại (DLU).
constexpr int kWidth = 300, kMargin = 8, kRowH = 52, kNoteH = 22;
constexpr size_t kMaxRows = 6;
constexpr int kIdBase = 1000, kIdStride = 10, kPauseOffset = 1, kCancelOffset = 2;

void SetText(HWND h, const std::wstring& text) {
    wchar_t current[512];
    GetWindowTextW(h, current, ARRAYSIZE(current));
    if (text != current) SetWindowTextW(h, text.c_str());   // không vẽ lại khi không đổi (đỡ nháy)
}

std::wstring TimeLeft(double seconds) {
    if (seconds < 1) return {};
    const auto s = static_cast<uint64_t>(seconds + 0.5);
    if (s < 60) return L"About " + std::to_wstring(s) + L" s left";
    if (s < 3600) return L"About " + std::to_wstring((s + 30) / 60) + L" min left";
    return L"About " + std::to_wstring(s / 3600) + L" h " + std::to_wstring((s % 3600) / 60) + L" min left";
}

std::wstring StatusText(const JobProgress& j) {
    const std::wstring items =
        std::to_wstring(j.filesDone) + L" of " + std::to_wstring(j.filesTotal) + (j.filesTotal == 1 ? L" item" : L" items");
    const std::wstring bytes =
        j.bytesTotal > 0 ? FormatSize(j.bytesDone) + L" of " + FormatSize(j.bytesTotal) : std::wstring();
    switch (j.state) {
    case JobState::Queued: return L"Waiting for another operation on the same drive to finish";
    case JobState::Scanning: return L"Counting items… " + std::to_wstring(j.filesTotal) + L" found";
    case JobState::WaitingForUser: return L"Waiting for your answer";
    case JobState::Paused: return L"Paused · " + (bytes.empty() ? items : bytes + L" · " + items);
    default: break;
    }
    std::wstring s = bytes.empty() ? items : bytes;
    if (j.bytesPerSecond > 0) {
        s += L" · " + FormatSize(static_cast<uint64_t>(j.bytesPerSecond)) + L"/s";
        if (j.bytesTotal > j.bytesDone) {
            const std::wstring left = TimeLeft(static_cast<double>(j.bytesTotal - j.bytesDone) / j.bytesPerSecond);
            if (!left.empty()) s += L" · " + left;
        }
    }
    if (!bytes.empty() && j.filesTotal > 1) s += L" · " + items;
    return s;
}

int Percent(const JobProgress& j) {
    if (j.bytesTotal > 0) return static_cast<int>(std::min<uint64_t>(1000, j.bytesDone * 1000 / j.bytesTotal));
    if (j.filesTotal > 0) return static_cast<int>(std::min<uint64_t>(1000, j.filesDone * 1000 / j.filesTotal));
    return 0;
}

} // namespace

bool ProgressDialog::Create(HWND owner) {
    if (hwnd_) return true;
    animated_progress::Register();
    RegisterTitleClass();
    DialogTemplate t(L"File operations", kWidth, 40);
    hwnd_ = CreateDialogIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, Proc, reinterpret_cast<LPARAM>(this));
    if (!hwnd_) return false;

    LOGFONTW lf{};
    GetObjectW(reinterpret_cast<HFONT>(SendMessageW(hwnd_, WM_GETFONT, 0, 0)), sizeof(lf), &lf);
    lf.lfWeight = FW_SEMIBOLD;
    boldFont_ = CreateFontIndirectW(&lf);
    note_ = Child(L"STATIC", SS_LEFT | SS_NOPREFIX, 0xFFFF, nullptr);
    if (HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1))) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    }
    Layout(0, false);

    // Đặt gần đáy-giữa cửa sổ chủ (không che danh sách file ở giữa).
    RECT o{}, d{};
    if (owner && IsWindowVisible(owner) && GetWindowRect(owner, &o)) {
        GetWindowRect(hwnd_, &d);
        const int w = d.right - d.left;
        SetWindowPos(hwnd_, nullptr, o.left + ((o.right - o.left) - w) / 2, o.top + (o.bottom - o.top) / 2, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    KeepDialogClear(hwnd_, avoid_, false);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);   // không lấy focus khỏi danh sách file
    return true;
}

void ProgressDialog::Destroy() {
    if (hwnd_) {
        SetWindowLongPtrW(hwnd_, DWLP_USER, 0);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (boldFont_) {
        DeleteObject(boldFont_);
        boldFont_ = nullptr;
    }
    rows_.clear();
    paused_.clear();
    note_ = nullptr;
    background_ = false;
}

void ProgressDialog::SetBackground(bool background) {
    if (!hwnd_ || background == background_) return;
    background_ = background;
    // Đổi WS_EX_APPWINDOW cần ẩn rồi hiện lại để taskbar nhận.
    ShowWindow(hwnd_, SW_HIDE);
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    ex = background ? (ex | WS_EX_APPWINDOW) : (ex & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW));
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
    ShowWindow(hwnd_, SW_SHOW);
    if (background) SetForegroundWindow(hwnd_);
}

HWND ProgressDialog::Child(const wchar_t* cls, DWORD style, int id, HFONT font) {
    HWND h = CreateWindowExW(0, cls, L"", style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT,
                 reinterpret_cast<WPARAM>(font ? font : reinterpret_cast<HFONT>(SendMessageW(hwnd_, WM_GETFONT, 0, 0))),
                 FALSE);
    return h;
}

void ProgressDialog::Rebuild(const std::vector<JobProgress>& jobs) {
    const size_t want = std::min(jobs.size(), kMaxRows);
    bool same = rows_.size() == want;
    for (size_t i = 0; same && i < want; ++i) same = rows_[i].id == jobs[i].id;
    if (same) return;

    for (Row& r : rows_)
        for (HWND h : {r.title, r.bar, r.status, r.file, r.pause, r.cancel, r.line})
            if (h) DestroyWindow(h);
    rows_.clear();
    for (size_t i = 0; i < want; ++i) {
        Row r;
        r.id = jobs[i].id;
        const int base = kIdBase + static_cast<int>(i) * kIdStride;
        r.title = Child(kTitleClass, 0, 0xFFFF, boldFont_);
        r.bar = Child(animated_progress::kClassName, 0, 0xFFFF, nullptr);
        r.status = Child(L"STATIC", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0xFFFF, nullptr);
        r.file = Child(L"STATIC", SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 0xFFFF, nullptr);
        r.pause = Child(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, base + kPauseOffset, nullptr);
        r.cancel = Child(L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP, base + kCancelOffset, nullptr);
        SetWindowTextW(r.pause, L"Pause");
        SetWindowTextW(r.cancel, L"Cancel");
        if (i + 1 < want) r.line = Child(L"STATIC", SS_ETCHEDHORZ, 0xFFFF, nullptr);
        rows_.push_back(r);
    }
}

void ProgressDialog::Layout(size_t rows, bool note) {
    auto px = [&](int x, int y, int w, int h) {
        RECT r{x, y, x + w, y + h};
        MapDialogRect(hwnd_, &r);
        return r;
    };
    auto place = [&](HWND h, int x, int y, int w, int hgt) {
        const RECT r = px(x, y, w, hgt);
        SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    };
    const int inner = kWidth - 2 * kMargin;
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& r = rows_[i];
        const int y = kMargin + static_cast<int>(i) * kRowH;
        place(r.title, kMargin, y, inner, 10);
        place(r.bar, kMargin, y + 14, inner - 84, 9);
        place(r.pause, kMargin + inner - 78, y + 11, 38, 14);
        place(r.cancel, kMargin + inner - 38, y + 11, 38, 14);
        place(r.status, kMargin, y + 28, inner, 10);
        place(r.file, kMargin, y + 38, inner, 10);
        if (r.line) place(r.line, kMargin, y + kRowH - 2, inner, 1);
    }
    const int noteY = kMargin + static_cast<int>(rows) * kRowH;
    place(note_, kMargin, noteY, inner, note ? kNoteH - 4 : 0);
    ShowWindow(note_, note ? SW_SHOWNA : SW_HIDE);

    const int height = noteY + (note ? kNoteH : 0) + (rows == 0 && !note ? kMargin : 0);
    RECT client = px(0, 0, kWidth, std::max(height, 16));
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD ex = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    AdjustWindowRectExForDpi(&client, style, FALSE, ex, GetDpiForWindow(hwnd_));
    RECT now{};
    GetWindowRect(hwnd_, &now);
    if (now.bottom - now.top != client.bottom - client.top || now.right - now.left != client.right - client.left) {
        SetWindowPos(hwnd_, nullptr, 0, 0, client.right - client.left, client.bottom - client.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        // Thêm dòng job làm cửa sổ cao thêm (giãn xuống): kiểm lại để không trùm lên hộp thoại xung đột.
        KeepDialogClear(hwnd_, avoid_, false);
    }
}

void ProgressDialog::Update(const std::vector<JobProgress>& jobs, const std::map<JobId, JobTitleParts>& titles,
                            size_t shellOps) {
    if (!hwnd_) return;
    Rebuild(jobs);

    uint64_t done = 0, total = 0;
    for (size_t i = 0; i < rows_.size(); ++i) {
        const Row& r = rows_[i];
        const JobProgress& j = jobs[i];
        auto t = titles.find(j.id);
        static const JobTitleParts kUntitled{{L"File operation"}};
        SendMessageW(r.title, kSetPartsMessage, 0,
                     reinterpret_cast<LPARAM>(t != titles.end() ? &t->second : &kUntitled));
        SetText(r.status, StatusText(j));
        SetText(r.file, j.state == JobState::Running || j.state == JobState::Paused
                            ? DisplayPath(Path(j.currentFile))
                            : std::wstring());

        // Đang đếm: thanh chạy qua lại (marquee); còn lại: phần trăm.
        const bool marquee = j.state == JobState::Scanning || j.state == JobState::Queued;
        SendMessageW(r.bar, PBM_SETMARQUEE, marquee, 0);
        SendMessageW(r.bar, PBM_SETPOS, marquee ? 0 : Percent(j), 0);
        SendMessageW(r.bar, PBM_SETSTATE,
                     j.state == JobState::Paused ? PBST_PAUSED
                     : j.state == JobState::WaitingForUser ? PBST_ERROR
                                                           : PBST_NORMAL,
                     0);

        const bool paused = j.state == JobState::Paused;
        paused_[j.id] = paused;
        SetText(r.pause, paused ? L"Resume" : L"Pause");
        EnableWindow(r.pause, j.state == JobState::Running || paused);
    }
    for (const JobProgress& j : jobs) {
        if (j.bytesTotal > 0) {
            done += j.bytesDone;
            total += j.bytesTotal;
        }
    }

    // Tiêu đề kiểu Explorer: "45% — Moving" / "45% — 3 operations".
    std::wstring title = L"File operations";
    if (!jobs.empty()) {
        const std::wstring what = jobs.size() == 1
                                      ? (jobs[0].type == JobType::Copy     ? L"Copying"
                                         : jobs[0].type == JobType::Move    ? L"Moving"
                                         : jobs[0].type == JobType::Trash   ? L"Moving to the Recycle Bin"
                                         : jobs[0].type == JobType::Rename  ? L"Renaming"
                                         : jobs[0].type == JobType::Restore ? L"Restoring from the Recycle Bin"
                                                                            : L"Deleting")
                                      : std::to_wstring(jobs.size()) + L" operations";
        title = total > 0 ? std::to_wstring(done * 100 / total) + L"% — " + what : what;
    }
    SetText(hwnd_, title);

    std::wstring note;
    if (jobs.size() > rows_.size()) note = L"+" + std::to_wstring(jobs.size() - rows_.size()) + L" more waiting.";
    if (shellOps > 0) {
        if (!note.empty()) note += L" ";
        note += std::to_wstring(shellOps) + (shellOps == 1 ? L" operation" : L" operations") +
                L" running in a Windows progress window.";
    }
    if (background_) {
        if (!note.empty()) note += L"\n";
        note += L"The main window is closed; the app exits by itself when everything is done.";
    }
    SetText(note_, note);
    Layout(rows_.size(), !note.empty());
}

INT_PTR CALLBACK ProgressDialog::Proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        return FALSE;   // không lấy focus
    }
    auto* self = reinterpret_cast<ProgressDialog*>(GetWindowLongPtrW(dlg, DWLP_USER));
    if (self && msg == kOpenFolderMessage) {   // tên thư mục trong tiêu đề job: bấm / "Open folder"
        if (self->callbacks_.openFolder) self->callbacks_.openFolder(*reinterpret_cast<const Path*>(lp));
        return TRUE;
    }
    if (!self || msg != WM_COMMAND) return FALSE;
    const int id = LOWORD(wp);
    if (id == IDCANCEL) {   // ✕ hoặc Esc: hỏi trước khi huỷ hết
        if (MessageBoxW(dlg, L"Cancel all running file operations?", L"ExplorerPlus",
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES &&
            self->callbacks_.cancelAll)
            self->callbacks_.cancelAll();
        return TRUE;
    }
    if (id >= kIdBase) {
        const size_t index = static_cast<size_t>((id - kIdBase) / kIdStride);
        const int kind = (id - kIdBase) % kIdStride;
        if (index >= self->rows_.size()) return FALSE;
        const JobId job = self->rows_[index].id;
        if (kind == kPauseOffset && self->callbacks_.pause) self->callbacks_.pause(job, !self->paused_[job]);
        if (kind == kCancelOffset && self->callbacks_.cancel) self->callbacks_.cancel(job);
        return TRUE;
    }
    return FALSE;
}
