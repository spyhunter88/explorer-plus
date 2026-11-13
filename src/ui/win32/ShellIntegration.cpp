#include "ShellIntegration.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include "win32/Win32Util.h"

using Microsoft::WRL::ComPtr;

namespace {

// Menu đang mở (chỉ một tại một thời điểm, trên UI thread).
IContextMenu2* g_menu2 = nullptr;
IContextMenu3* g_menu3 = nullptr;

constexpr UINT kFirstCommand = 1;
constexpr UINT kLastCommand = 0x7FFF;

struct PidlList {
    std::vector<PIDLIST_ABSOLUTE> items;
    ~PidlList() {
        for (auto p : items) CoTaskMemFree(p);
    }
};

} // namespace

bool HandleShellMenuMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT* result) {
    if (!g_menu2 && !g_menu3) return false;
    switch (msg) {
    case WM_INITMENUPOPUP:
    case WM_DRAWITEM:
    case WM_MEASUREITEM:
    case WM_MENUCHAR:
        break;
    default:
        return false;
    }
    LRESULT r = 0;
    if (g_menu3 && SUCCEEDED(g_menu3->HandleMenuMsg2(msg, wp, lp, &r))) {
        *result = r;
        return true;
    }
    if (g_menu2 && SUCCEEDED(g_menu2->HandleMenuMsg(msg, wp, lp))) {
        *result = 0;
        return true;
    }
    return false;
}

void ShowShellContextMenu(HWND hwnd, const std::vector<Path>& items, POINT pt, bool extended,
                          const std::function<bool(const std::wstring& verb)>& intercept) {
    if (items.empty()) return;

    PidlList pidls;
    for (const Path& p : items) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(win32::ToShellPath(p).c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return;
        pidls.items.push_back(pidl);
    }

    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD firstChild = nullptr;
    if (FAILED(SHBindToParent(pidls.items[0], IID_PPV_ARGS(&parent), &firstChild))) return;
    std::vector<PCUITEMID_CHILD> children;
    for (auto pidl : pidls.items) children.push_back(ILFindLastID(pidl));

    ComPtr<IContextMenu> menu;
    if (FAILED(parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(), IID_IContextMenu,
                                     nullptr, reinterpret_cast<void**>(menu.GetAddressOf()))))
        return;

    HMENU popup = CreatePopupMenu();
    UINT flags = CMF_NORMAL | CMF_CANRENAME;
    if (extended) flags |= CMF_EXTENDEDVERBS;
    if (FAILED(menu->QueryContextMenu(popup, 0, kFirstCommand, kLastCommand, flags))) {
        DestroyMenu(popup);
        return;
    }

    ComPtr<IContextMenu2> menu2;
    ComPtr<IContextMenu3> menu3;
    menu.As(&menu2);
    menu.As(&menu3);
    g_menu2 = menu2.Get();
    g_menu3 = menu3.Get();
    const int cmd = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, nullptr);
    g_menu2 = nullptr;
    g_menu3 = nullptr;

    if (cmd >= static_cast<int>(kFirstCommand)) {
        const UINT offset = static_cast<UINT>(cmd) - kFirstCommand;
        wchar_t verb[256] = {};
        const bool hasVerb = SUCCEEDED(menu->GetCommandString(offset, GCS_VERBW, nullptr,
                                                              reinterpret_cast<LPSTR>(verb), ARRAYSIZE(verb)));
        if (!(hasVerb && intercept && intercept(verb))) {
            CMINVOKECOMMANDINFOEX info{};
            info.cbSize = sizeof(info);
            info.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
            if (GetKeyState(VK_CONTROL) < 0) info.fMask |= CMIC_MASK_CONTROL_DOWN;
            if (GetKeyState(VK_SHIFT) < 0) info.fMask |= CMIC_MASK_SHIFT_DOWN;
            info.hwnd = hwnd;
            info.lpVerb = MAKEINTRESOURCEA(offset);
            info.lpVerbW = MAKEINTRESOURCEW(offset);
            info.nShow = SW_SHOWNORMAL;
            info.ptInvoke = pt;
            menu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info));
        }
    }
    DestroyMenu(popup);
}

bool SetClipboardFiles(HWND hwnd, const std::vector<Path>& paths, bool cut) {
    if (paths.empty()) return false;
    std::wstring list;
    for (const Path& p : paths) {
        list += win32::ToShellPath(p);
        list.push_back(L'\0');
    }
    list.push_back(L'\0');

    const size_t bytes = sizeof(DROPFILES) + list.size() * sizeof(wchar_t);
    HGLOBAL drop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!drop) return false;
    auto* df = static_cast<DROPFILES*>(GlobalLock(drop));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    memcpy(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    GlobalUnlock(drop);

    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (effect) {
        *static_cast<DWORD*>(GlobalLock(effect)) = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        GlobalUnlock(effect);
    }

    if (!OpenClipboard(hwnd)) {
        GlobalFree(drop);
        if (effect) GlobalFree(effect);
        return false;
    }
    EmptyClipboard();
    SetClipboardData(CF_HDROP, drop);
    if (effect) SetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), effect);
    CloseClipboard();
    return true;
}

bool SetClipboardText(HWND hwnd, const std::wstring& text) {
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!h) return false;
    memcpy(GlobalLock(h), text.c_str(), bytes);
    GlobalUnlock(h);
    if (!OpenClipboard(hwnd)) {
        GlobalFree(h);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(h);
    return ok;
}

std::optional<ClipboardFiles> GetClipboardFiles(HWND hwnd) {
    if (!IsClipboardFormatAvailable(CF_HDROP) || !OpenClipboard(hwnd)) return std::nullopt;
    ClipboardFiles out;
    if (HANDLE h = GetClipboardData(CF_HDROP)) {
        auto drop = static_cast<HDROP>(h);
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring name(len + 1, L'\0');
            DragQueryFileW(drop, i, name.data(), len + 1);
            name.resize(len);
            out.paths.push_back(win32::FromNativePath(name));
        }
    }
    if (HANDLE h = GetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT))) {
        if (auto* effect = static_cast<DWORD*>(GlobalLock(h))) {
            out.cut = (*effect & DROPEFFECT_MOVE) != 0;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (out.paths.empty()) return std::nullopt;
    return out;
}
