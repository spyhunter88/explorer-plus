#include "ConflictDialog.h"

#include <commctrl.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "DialogTemplate.h"
#include "Format.h"
#include "win32/Win32Util.h"

namespace {

enum : WORD {
    kIdTitle = 101,
    kIdSrcIcon, kIdSrcName, kIdSrcInfo,
    kIdDstIcon, kIdDstName, kIdDstInfo,
    kIdApplyAll,
    kIdReplace, kIdKeepBoth, kIdSkip,
};

struct ItemInfo {
    bool     exists = false;
    bool     directory = false;
    uint64_t size = 0;
    FILETIME modified{};
    HICON    icon = nullptr;
    bool     unavailable = false;   // đọc quá lâu (share chậm): không có thông tin
};

struct Context {
    const Path* source;
    const Path* target;
    JobType     type;
    HWND        avoid = nullptr;
    HWND*       openHwnd = nullptr;
    ItemInfo    src, dst;
    HFONT       titleFont = nullptr;
    HFONT       nameFont = nullptr;
    ConflictDecision result{ConflictAction::CancelJob, false};
};

ItemInfo Inspect(const Path& path) {
    ItemInfo info;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(win32::ToNativePath(path).c_str(), GetFileExInfoStandard, &data)) {
        info.exists = true;
        info.directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        info.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        info.modified = data.ftLastWriteTime;
    }
    // Icon 48 px của Shell (SHIL_EXTRALARGE); vẽ co giãn theo DPI trong WM_DRAWITEM.
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(win32::ToShellPath(path).c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX)) {
        IImageList* list = nullptr;
        if (SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, IID_IImageList, reinterpret_cast<void**>(&list))) && list) {
            info.icon = ImageList_GetIcon(reinterpret_cast<HIMAGELIST>(list), sfi.iIcon, ILD_TRANSPARENT);
            list->Release();
        }
    }
    return info;
}

// Đọc thông tin hai mục trên luồng phụ, chờ tối đa kInspectWaitMs: hộp thoại chạy trên UI thread, share / điện thoại
// chậm không được làm treo nó. Quá hạn: hiện "(details not available)", luồng phụ tự dọn kết quả đến muộn.
constexpr DWORD kInspectWaitMs = 1500;

void InspectBoth(const Path& source, const Path& target, ItemInfo& src, ItemInfo& dst) {
    struct State {
        std::mutex              mutex;
        std::condition_variable cv;
        bool                    done = false;
        bool                    taken = false;
        ItemInfo                src, dst;
        ~State() {   // không ai nhận (quá hạn): huỷ icon
            if (taken) return;
            if (src.icon) DestroyIcon(src.icon);
            if (dst.icon) DestroyIcon(dst.icon);
        }
    };
    auto state = std::make_shared<State>();
    std::thread([state, source, target] {
        win32::ComScope com;
        ItemInfo a = Inspect(source), b = Inspect(target);
        std::lock_guard lock(state->mutex);
        state->src = a;
        state->dst = b;
        state->done = true;
        state->cv.notify_all();
    }).detach();
    std::unique_lock lock(state->mutex);
    if (!state->cv.wait_for(lock, std::chrono::milliseconds(kInspectWaitMs), [&] { return state->done; })) {
        src = ItemInfo{};
        dst = ItemInfo{};
        src.unavailable = dst.unavailable = true;
        return;
    }
    state->taken = true;
    src = state->src;
    dst = state->dst;
}

// Ba dòng: kích thước, ngày sửa, rồi so sánh với bên kia ("Newer · Larger").
std::wstring InfoText(const ItemInfo& self, const ItemInfo& other) {
    if (self.unavailable) return L"(details not available)";
    if (!self.exists) return L"(not found)";
    const int64_t t = win32::FileTimeToUnix100ns(self.modified);
    std::wstring s = self.directory ? L"Folder" : FormatSize(self.size);
    s += L"\nModified " + FormatTime(t);
    std::wstring tags;
    if (other.exists) {
        // Lệch dưới 2 giây (FAT lưu giờ theo bước 2 giây) coi như bằng nhau.
        const int64_t diff = t - win32::FileTimeToUnix100ns(other.modified);
        if (diff > 20000000) tags = L"Newer";
        else if (diff < -20000000) tags = L"Older";
        if (!self.directory && !other.directory && self.size != other.size)
            tags += std::wstring(tags.empty() ? L"" : L" · ") + (self.size > other.size ? L"Larger" : L"Smaller");
        if (tags.empty() && !self.directory && !other.directory) tags = L"Same size and date";
    }
    if (!tags.empty()) s += L"\n" + tags;
    return s;
}

HFONT DeriveFont(HWND dlg, float scale, LONG weight) {
    LOGFONTW lf{};
    GetObjectW(reinterpret_cast<HFONT>(SendMessageW(dlg, WM_GETFONT, 0, 0)), sizeof(lf), &lf);
    lf.lfHeight = static_cast<LONG>(lf.lfHeight * scale);
    lf.lfWeight = weight;
    return CreateFontIndirectW(&lf);
}

INT_PTR CALLBACK DialogProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ctx = reinterpret_cast<Context*>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        ctx = reinterpret_cast<Context*>(lp);
        InspectBoth(*ctx->source, *ctx->target, ctx->src, ctx->dst);

        std::wstring folder;
        if (auto parent = ctx->target->Parent()) folder = TabTitle(*parent);
        const std::wstring title = L"\"" + TabTitle(*ctx->target) + L"\" already exists in \"" + folder + L"\"";
        SetDlgItemTextW(dlg, kIdTitle, title.c_str());
        // Khôi phục: nguồn mang tên nội bộ của Thùng rác ("$R1A2B3C.txt") → hiện tên gốc.
        SetDlgItemTextW(dlg, kIdSrcName, TabTitle(ctx->type == JobType::Restore ? *ctx->target : *ctx->source).c_str());
        SetDlgItemTextW(dlg, kIdDstName, TabTitle(*ctx->target).c_str());
        SetDlgItemTextW(dlg, kIdSrcInfo, InfoText(ctx->src, ctx->dst).c_str());
        SetDlgItemTextW(dlg, kIdDstInfo, InfoText(ctx->dst, ctx->src).c_str());
        if (ctx->src.directory && ctx->dst.directory) SetDlgItemTextW(dlg, kIdReplace, L"&Merge");

        ctx->titleFont = DeriveFont(dlg, 1.35f, FW_NORMAL);
        ctx->nameFont = DeriveFont(dlg, 1.0f, FW_SEMIBOLD);
        SendDlgItemMessageW(dlg, kIdTitle, WM_SETFONT, reinterpret_cast<WPARAM>(ctx->titleFont), FALSE);
        SendDlgItemMessageW(dlg, kIdSrcName, WM_SETFONT, reinterpret_cast<WPARAM>(ctx->nameFont), FALSE);
        SendDlgItemMessageW(dlg, kIdDstName, WM_SETFONT, reinterpret_cast<WPARAM>(ctx->nameFont), FALSE);

        if (HWND owner = GetWindow(dlg, GW_OWNER); owner && IsWindowVisible(owner)) {   // căn giữa cửa sổ chủ
            RECT o, d;
            GetWindowRect(owner, &o);
            GetWindowRect(dlg, &d);
            const int w = d.right - d.left, h = d.bottom - d.top;
            SetWindowPos(dlg, nullptr, o.left + ((o.right - o.left) - w) / 2, o.top + ((o.bottom - o.top) - h) / 2, 0,
                         0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        KeepDialogClear(dlg, ctx->avoid, true);   // không che hộp thoại tiến độ: xếp lên trên nó
        if (ctx->openHwnd) *ctx->openHwnd = dlg;
        SetForegroundWindow(dlg);
        return TRUE;
    }
    case WM_DRAWITEM: {
        const auto* di = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        const HICON icon = di->CtlID == kIdSrcIcon ? ctx->src.icon : di->CtlID == kIdDstIcon ? ctx->dst.icon : nullptr;
        FillRect(di->hDC, &di->rcItem, GetSysColorBrush(COLOR_BTNFACE));
        if (icon) {
            const int w = di->rcItem.right - di->rcItem.left, h = di->rcItem.bottom - di->rcItem.top;
            const int size = std::min(w, h);
            DrawIconEx(di->hDC, di->rcItem.left + (w - size) / 2, di->rcItem.top + (h - size) / 2, icon, size, size,
                       0, nullptr, DI_NORMAL);
        }
        return TRUE;
    }
    case WM_COMMAND: {
        const bool all = IsDlgButtonChecked(dlg, kIdApplyAll) == BST_CHECKED;
        switch (LOWORD(wp)) {
        case kIdReplace: ctx->result = {ConflictAction::Overwrite, all}; break;
        case kIdKeepBoth: ctx->result = {ConflictAction::Rename, all}; break;
        case kIdSkip: ctx->result = {ConflictAction::Skip, all}; break;
        case IDCANCEL: ctx->result = {ConflictAction::CancelJob, false}; break;
        default: return FALSE;
        }
        EndDialog(dlg, 0);
        return TRUE;
    }
    case WM_DESTROY:
        if (ctx) {
            if (ctx->openHwnd) *ctx->openHwnd = nullptr;
            if (ctx->titleFont) DeleteObject(ctx->titleFont);
            if (ctx->nameFont) DeleteObject(ctx->nameFont);
            if (ctx->src.icon) DestroyIcon(ctx->src.icon);
            if (ctx->dst.icon) DestroyIcon(ctx->dst.icon);
        }
        return FALSE;
    default:
        return FALSE;
    }
}

} // namespace

ConflictDecision ShowNameConflictDialog(HWND owner, const Path& source, const Path& target, JobType type,
                                        HWND avoid, HWND* openHwnd) {
    constexpr DWORD kText = SS_LEFT | SS_NOPREFIX;
    constexpr DWORD kName = SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS;
    constexpr DWORD kPush = BS_PUSHBUTTON | WS_TABSTOP;
    const wchar_t* srcLabel = type == JobType::Move      ? L"Moving"
                              : type == JobType::Rename  ? L"Renaming"
                              : type == JobType::Restore ? L"Restoring"
                                                         : L"Copying";

    DialogTemplate t(L"Replace or skip", 330, 148);
    t.Add(DialogTemplate::kStatic, kName, 10, 8, 310, 16, kIdTitle, L"");
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 7, 30, 155, 62, 0xFFFF, srcLabel);
    t.Add(DialogTemplate::kStatic, SS_OWNERDRAW, 14, 44, 30, 30, kIdSrcIcon, L"");
    t.Add(DialogTemplate::kStatic, kName, 50, 44, 106, 10, kIdSrcName, L"");
    t.Add(DialogTemplate::kStatic, kText, 50, 57, 106, 30, kIdSrcInfo, L"");
    t.Add(DialogTemplate::kButton, BS_GROUPBOX, 168, 30, 155, 62, 0xFFFF, L"Already in the destination");
    t.Add(DialogTemplate::kStatic, SS_OWNERDRAW, 175, 44, 30, 30, kIdDstIcon, L"");
    t.Add(DialogTemplate::kStatic, kName, 211, 44, 106, 10, kIdDstName, L"");
    t.Add(DialogTemplate::kStatic, kText, 211, 57, 106, 30, kIdDstInfo, L"");
    t.Add(DialogTemplate::kButton, BS_AUTOCHECKBOX | WS_TABSTOP, 10, 101, 310, 10, kIdApplyAll,
          L"&Do this for all remaining conflicts");
    t.Add(DialogTemplate::kButton, kPush | BS_DEFPUSHBUTTON, 7, 125, 74, 15, kIdReplace, L"&Replace");
    t.Add(DialogTemplate::kButton, kPush, 86, 125, 74, 15, kIdKeepBoth, L"&Keep both");
    t.Add(DialogTemplate::kButton, kPush, 165, 125, 74, 15, kIdSkip, L"&Skip");
    t.Add(DialogTemplate::kButton, kPush, 249, 125, 74, 15, IDCANCEL, L"Cancel");

    Context ctx{&source, &target, type, avoid, openHwnd};
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.Get(), owner, DialogProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.result;
}
