#include "BackgroundProgress.h"

#include <commctrl.h>

#include <string>

#include "DialogTemplate.h"
#include "Format.h"
#include "win32/Win32Util.h"

namespace {

enum : WORD { kIdSummary = 101, kIdBar, kIdDetail, kIdPause, kIdCancelAll };

const wchar_t* Verb(JobType t) {
    switch (t) {
    case JobType::Copy: return L"Copying";
    case JobType::Move: return L"Moving";
    case JobType::Trash: return L"Moving to the Recycle Bin";
    case JobType::Delete: return L"Deleting";
    }
    return L"";
}

} // namespace

bool BackgroundProgress::Create(Callbacks callbacks) {
    if (hwnd_) return true;
    callbacks_ = std::move(callbacks);
    constexpr DWORD kPush = BS_PUSHBUTTON | WS_TABSTOP;
    DialogTemplate t(L"Dual File Manager — finishing file operations", 300, 92, WS_MINIMIZEBOX, WS_EX_APPWINDOW);
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX, 8, 8, 284, 20, kIdSummary, L"");
    t.Add(PROGRESS_CLASSW, 0, 8, 32, 284, 10, kIdBar, L"");
    t.Add(DialogTemplate::kStatic, SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 8, 47, 284, 10, kIdDetail, L"");
    t.Add(DialogTemplate::kButton, kPush, 158, 70, 64, 15, kIdPause, L"&Pause");
    t.Add(DialogTemplate::kButton, kPush, 228, 70, 64, 15, kIdCancelAll, L"&Cancel all");
    hwnd_ = CreateDialogIndirectParamW(GetModuleHandleW(nullptr), t.Get(), nullptr, Proc,
                                       reinterpret_cast<LPARAM>(this));
    if (!hwnd_) return false;
    // Icon của app cho nút taskbar.
    if (HICON icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1))) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    }
    SendDlgItemMessageW(hwnd_, kIdBar, PBM_SETRANGE32, 0, 1000);
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    return true;
}

void BackgroundProgress::Destroy() {
    if (hwnd_) {
        SetWindowLongPtrW(hwnd_, DWLP_USER, 0);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void BackgroundProgress::Update(const std::vector<JobProgress>& jobs, size_t shellOps) {
    if (!hwnd_) return;
    uint64_t bytesDone = 0, bytesTotal = 0, filesDone = 0, filesTotal = 0;
    double speed = 0;
    size_t active = 0, paused = 0, waiting = 0;
    const JobProgress* current = nullptr;
    for (const JobProgress& j : jobs) {
        if (IsFinished(j.state)) continue;
        ++active;
        if (j.state == JobState::Paused) ++paused;
        if (j.state == JobState::WaitingForUser) ++waiting;
        bytesDone += j.bytesDone;
        bytesTotal += j.bytesTotal;
        filesDone += j.filesDone;
        filesTotal += j.filesTotal;
        speed += j.bytesPerSecond;
        if (!current || (current->state != JobState::Running && j.state == JobState::Running)) current = &j;
    }

    std::wstring summary;
    if (current) {
        summary = std::wstring(Verb(current->type)) + L" " + std::to_wstring(filesDone) + L" of " +
                  std::to_wstring(filesTotal) + L" items";
        if (bytesTotal > 0) summary += L" (" + FormatSize(bytesDone) + L" of " + FormatSize(bytesTotal) + L")";
        if (active > 1) summary += L" · " + std::to_wstring(active) + L" operations";
        if (paused == active) summary += L" · paused";
        else if (waiting > 0) summary += L" · waiting for your answer";
        else if (speed > 0) summary += L" · " + FormatSize(static_cast<uint64_t>(speed)) + L"/s";
    }
    if (shellOps > 0) {
        if (!summary.empty()) summary += L"\n";
        summary += std::to_wstring(shellOps) + (shellOps == 1 ? L" operation" : L" operations") +
                   L" running in a Windows progress window.";
    }
    summary += L"\nThe app closes by itself when everything is done.";
    SetDlgItemTextW(hwnd_, kIdSummary, summary.c_str());

    const int pos = bytesTotal > 0 ? static_cast<int>(bytesDone * 1000 / bytesTotal)
                    : filesTotal > 0 ? static_cast<int>(filesDone * 1000 / filesTotal)
                                     : 0;
    SendDlgItemMessageW(hwnd_, kIdBar, PBM_SETPOS, pos, 0);
    SendDlgItemMessageW(hwnd_, kIdBar, PBM_SETSTATE, paused == active && active ? PBST_PAUSED : PBST_NORMAL, 0);
    SetDlgItemTextW(hwnd_, kIdDetail, current ? DisplayPath(Path(current->currentFile)).c_str() : L"");

    paused_ = active > 0 && paused == active;
    SetDlgItemTextW(hwnd_, kIdPause, paused_ ? L"&Resume" : L"&Pause");
    EnableWindow(GetDlgItem(hwnd_, kIdPause), active > 0);
    EnableWindow(GetDlgItem(hwnd_, kIdCancelAll), active > 0);
}

INT_PTR CALLBACK BackgroundProgress::Proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        return TRUE;
    }
    auto* self = reinterpret_cast<BackgroundProgress*>(GetWindowLongPtrW(dlg, DWLP_USER));
    if (!self || msg != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case kIdPause:
        if (self->callbacks_.pause) self->callbacks_.pause(!self->paused_);
        return TRUE;
    case kIdCancelAll:
    case IDCANCEL:   // ✕ hoặc Esc: hỏi trước khi huỷ
        if (MessageBoxW(dlg, L"Cancel the remaining file operations?", L"Dual File Manager",
                        MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES &&
            self->callbacks_.cancelAll)
            self->callbacks_.cancelAll();
        return TRUE;
    default:
        return FALSE;
    }
}
