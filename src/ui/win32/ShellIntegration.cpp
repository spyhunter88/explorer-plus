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

namespace {

void AppendAppItems(HMENU menu, const std::vector<AppMenuItem>& items) {
    for (const AppMenuItem& it : items) {
        if (it.text.empty()) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        } else if (!it.submenu.empty()) {
            HMENU sub = CreatePopupMenu();   // DestroyMenu của menu gốc huỷ cả menu con
            AppendAppItems(sub, it.submenu);
            AppendMenuW(menu, MF_POPUP | it.flags, reinterpret_cast<UINT_PTR>(sub), it.text.c_str());
        } else {
            AppendMenuW(menu, MF_STRING | it.flags, it.id, it.text.c_str());
        }
    }
}

// Câu thông báo của Windows cho mã lỗi / HRESULT (rỗng → "Error <mã>").
std::wstring SystemMessage(DWORD code) {
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   code, 0, reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    std::wstring out = text ? std::wstring(text) : L"Error " + std::to_wstring(static_cast<unsigned long>(code));
    if (text) LocalFree(text);
    return out;
}

// Bỏ vạch ngăn thừa (đầu, cuối, hai vạch liền nhau) sau khi ghép menu app + Shell.
void TidySeparators(HMENU menu) {
    bool lastWasSep = true;
    for (int i = 0; i < GetMenuItemCount(menu);) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE;
        GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &mi);
        const bool sep = (mi.fType & MFT_SEPARATOR) != 0;
        if (sep && lastWasSep) {
            DeleteMenu(menu, static_cast<UINT>(i), MF_BYPOSITION);
            continue;
        }
        lastWasSep = sep;
        ++i;
    }
    const int n = GetMenuItemCount(menu);
    if (n > 0 && lastWasSep) DeleteMenu(menu, static_cast<UINT>(n - 1), MF_BYPOSITION);
}

bool ParsePath(const Path& p, PidlList& out) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(win32::ToShellPath(p).c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return false;
    out.items.push_back(pidl);
    return true;
}

} // namespace

UINT ShowShellContextMenu(HWND hwnd, const std::vector<Path>& items, POINT pt, bool extended,
                          const std::function<bool(const std::wstring& verb)>& intercept,
                          const std::vector<AppMenuItem>& top, const std::vector<AppMenuItem>& bottom) {
    if (items.empty()) return 0;

    PidlList pidls;
    for (const Path& p : items)
        if (!ParsePath(p, pidls)) return 0;

    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD firstChild = nullptr;
    if (FAILED(SHBindToParent(pidls.items[0], IID_PPV_ARGS(&parent), &firstChild))) return 0;
    std::vector<PCUITEMID_CHILD> children;
    for (auto pidl : pidls.items) children.push_back(ILFindLastID(pidl));

    ComPtr<IContextMenu> menu;
    if (FAILED(parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(), IID_IContextMenu,
                                     nullptr, reinterpret_cast<void**>(menu.GetAddressOf()))))
        return 0;

    HMENU popup = CreatePopupMenu();
    AppendAppItems(popup, top);
    if (!top.empty()) AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
    UINT flags = CMF_NORMAL | CMF_CANRENAME;
    if (extended) flags |= CMF_EXTENDEDVERBS;
    if (FAILED(menu->QueryContextMenu(popup, static_cast<UINT>(GetMenuItemCount(popup)), kFirstCommand, kLastCommand,
                                      flags))) {
        DestroyMenu(popup);
        return 0;
    }
    if (!bottom.empty()) {
        AppendMenuW(popup, MF_SEPARATOR, 0, nullptr);
        AppendAppItems(popup, bottom);
    }
    TidySeparators(popup);

    ComPtr<IContextMenu2> menu2;
    ComPtr<IContextMenu3> menu3;
    menu.As(&menu2);
    menu.As(&menu3);
    g_menu2 = menu2.Get();
    g_menu3 = menu3.Get();
    const int cmd = TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, nullptr);
    g_menu2 = nullptr;
    g_menu3 = nullptr;

    UINT appCommand = 0;
    if (cmd >= static_cast<int>(kAppMenuFirst)) {
        appCommand = static_cast<UINT>(cmd);
    } else if (cmd >= static_cast<int>(kFirstCommand)) {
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
    return appCommand;
}

bool ShellRename(HWND hwnd, const Path& item, const std::wstring& newName, std::wstring& error) {
    PidlList pidls;
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    if (!ParsePath(item, pidls) || FAILED(SHBindToParent(pidls.items[0], IID_PPV_ARGS(&parent), &child))) {
        error = L"Windows couldn't find this item.";
        return false;
    }
    PITEMID_CHILD renamed = nullptr;
    const HRESULT hr = parent->SetNameOf(hwnd, child, newName.c_str(), SHGDN_NORMAL, &renamed);
    if (renamed) CoTaskMemFree(renamed);
    if (SUCCEEDED(hr)) return true;
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return false;   // người dùng bấm "No" ở UAC
    error = SystemMessage(static_cast<DWORD>(hr));
    return false;
}

namespace {

// Tìm lệnh có verb `verb` trong menu (kể cả submenu), trả offset lệnh (id - kFirstCommand) hoặc -1.
int FindVerb(IContextMenu* menu, HMENU popup, const wchar_t* verb) {
    const int count = GetMenuItemCount(popup);
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mi{};
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_FTYPE;
        if (!GetMenuItemInfoW(popup, static_cast<UINT>(i), TRUE, &mi) || (mi.fType & MFT_SEPARATOR)) continue;
        if (mi.hSubMenu) {
            const int found = FindVerb(menu, mi.hSubMenu, verb);
            if (found >= 0) return found;
            continue;
        }
        if (mi.wID < kFirstCommand || mi.wID > kLastCommand) continue;
        const UINT offset = mi.wID - kFirstCommand;
        wchar_t name[256] = {};
        if (SUCCEEDED(menu->GetCommandString(offset, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(name), ARRAYSIZE(name))) &&
            _wcsicmp(name, verb) == 0)
            return static_cast<int>(offset);
    }
    return -1;
}

} // namespace

bool InvokeShellVerb(HWND hwnd, const std::vector<Path>& items, const wchar_t* verb) {
    if (items.empty()) return false;
    PidlList pidls;
    for (const Path& p : items)
        if (!ParsePath(p, pidls)) return false;
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD firstChild = nullptr;
    if (FAILED(SHBindToParent(pidls.items[0], IID_PPV_ARGS(&parent), &firstChild))) return false;
    std::vector<PCUITEMID_CHILD> children;
    for (auto pidl : pidls.items) children.push_back(ILFindLastID(pidl));
    ComPtr<IContextMenu> menu;
    if (FAILED(parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(), IID_IContextMenu,
                                     nullptr, reinterpret_cast<void**>(menu.GetAddressOf()))))
        return false;
    // Dựng menu (không hiện) để handler đăng ký lệnh của chúng, rồi tìm verb theo tên.
    HMENU popup = CreatePopupMenu();
    if (FAILED(menu->QueryContextMenu(popup, 0, kFirstCommand, kLastCommand, CMF_NORMAL | CMF_EXTENDEDVERBS))) {
        DestroyMenu(popup);
        return false;
    }
    const int offset = FindVerb(menu.Get(), popup, verb);
    bool ok = false;
    if (offset >= 0) {
        CMINVOKECOMMANDINFOEX info{};
        info.cbSize = sizeof(info);
        info.fMask = CMIC_MASK_UNICODE;
        info.hwnd = hwnd;
        info.lpVerb = MAKEINTRESOURCEA(offset);
        info.lpVerbW = MAKEINTRESOURCEW(offset);
        info.nShow = SW_SHOWNORMAL;
        ok = SUCCEEDED(menu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info)));
    }
    DestroyMenu(popup);
    return ok;
}

bool ShowOpenWithDialog(HWND hwnd, const Path& file) {
    const std::wstring path = win32::ToShellPath(file);
    OPENASINFO info{};
    info.pcszFile = path.c_str();
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_EXEC;
    const HRESULT hr = SHOpenWithDialog(hwnd, &info);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
}

bool CompressToZip(HWND hwnd, const std::vector<Path>& items) {
    if (items.empty()) return false;
    PidlList pidls;
    for (const Path& p : items)
        if (!ParsePath(p, pidls)) return false;
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD firstChild = nullptr;
    if (FAILED(SHBindToParent(pidls.items[0], IID_PPV_ARGS(&parent), &firstChild))) return false;
    std::vector<PCUITEMID_CHILD> children;
    for (auto pidl : pidls.items) children.push_back(ILFindLastID(pidl));
    ComPtr<IDataObject> data;
    if (FAILED(parent->GetUIObjectOf(hwnd, static_cast<UINT>(children.size()), children.data(), IID_IDataObject,
                                     nullptr, reinterpret_cast<void**>(data.GetAddressOf()))))
        return false;
    // CLSID_ZFSendToTarget (zipfldr.dll): đích "Compressed (zipped) folder" trong menu Send to.
    static const CLSID kZipSendTo = {0x888DCA60, 0xFC0A, 0x11CF, {0x8F, 0x0F, 0x00, 0xC0, 0x4F, 0xD7, 0xD0, 0x62}};
    ComPtr<IDropTarget> target;
    if (FAILED(CoCreateInstance(kZipSendTo, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&target)))) return false;
    POINTL pt{0, 0};
    DWORD effect = DROPEFFECT_COPY;
    if (FAILED(target->DragEnter(data.Get(), MK_LBUTTON, pt, &effect)) || effect == DROPEFFECT_NONE) {
        target->DragLeave();
        return false;
    }
    effect = DROPEFFECT_COPY;
    return SUCCEEDED(target->Drop(data.Get(), MK_LBUTTON, pt, &effect));
}

namespace {

// Các mục con (pidl tương đối) của một thư mục Shell.
struct ChildPidls {
    std::vector<PITEMID_CHILD> items;
    ~ChildPidls() {
        for (auto p : items) CoTaskMemFree(p);
    }
};

} // namespace

bool ExtractArchive(const Path& archive, const Path& destDir, std::wstring& error) {
    PidlList pidls;
    if (!ParsePath(archive, pidls)) {
        error = L"Windows couldn't find this file.";
        return false;
    }
    // Bind file nén thành thư mục Shell: chỉ được nếu Windows có handler cho dạng nén đó.
    ComPtr<IShellFolder> folder;
    if (FAILED(SHBindToObject(nullptr, pidls.items[0], nullptr, IID_PPV_ARGS(&folder))) || !folder) {
        error = L"Windows can't open this file as an archive. Install a tool for this format, or use "
                L"\"Show more options\" for the full Windows menu.";
        return false;
    }
    ComPtr<IEnumIDList> list;
    if (FAILED(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN, &list)) ||
        !list) {
        error = L"Windows couldn't read the contents of this archive.";
        return false;
    }
    ChildPidls children;
    PITEMID_CHILD child = nullptr;
    while (list->Next(1, &child, nullptr) == S_OK && child) children.items.push_back(child);
    if (children.items.empty()) {
        error = L"This archive is empty.";
        return false;
    }

    const std::wstring dest = win32::ToShellPath(destDir);
    const int made = SHCreateDirectoryExW(nullptr, dest.c_str(), nullptr);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS && made != ERROR_FILE_EXISTS) {
        error = L"Couldn't create the destination folder: " + SystemMessage(static_cast<DWORD>(made));
        return false;
    }
    ComPtr<IShellItem> destItem;
    if (FAILED(SHCreateItemFromParsingName(dest.c_str(), nullptr, IID_PPV_ARGS(&destItem)))) {
        error = L"Couldn't open the destination folder.";
        return false;
    }
    std::vector<PCUITEMID_CHILD> readOnly(children.items.begin(), children.items.end());
    ComPtr<IShellItemArray> items;
    if (FAILED(SHCreateShellItemArray(pidls.items[0], folder.Get(), static_cast<UINT>(readOnly.size()),
                                      readOnly.data(), items.GetAddressOf()))) {
        error = L"Couldn't read the contents of this archive.";
        return false;
    }
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
        error = L"Windows couldn't start the copy operation.";
        return false;
    }
    // Không FOF_ALLOWUNDO: Explorer cũng không ghi bản hoàn tác cho giải nén (file mới, không có bản cũ).
    op->SetOperationFlags(FOF_NOCONFIRMMKDIR);
    if (FAILED(op->CopyItems(items.Get(), destItem.Get()))) {
        error = L"Windows couldn't start the copy operation.";
        return false;
    }
    const HRESULT hr = op->PerformOperations();
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        error = SystemMessage(static_cast<DWORD>(hr));
        return false;
    }
    return true;
}

void ShowShellProperties(HWND hwnd, const Path& item) {
    // Verb "properties" qua PIDL: chạy được cho file, thư mục, ổ đĩa và cả This PC.
    PidlList pidls;
    if (!ParsePath(item, pidls)) return;
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_INVOKEIDLIST;
    info.hwnd = hwnd;
    info.lpVerb = L"properties";
    info.lpIDList = pidls.items[0];
    info.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&info);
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

namespace {

// Danh sách chuỗi kết thúc bằng '\0' của CF_HDROP, quét một lượt. Khối đến từ app bất kỳ nên chỉ đi trong phạm vi
// GlobalSize và không dựa vào dấu kết thúc kép (khối thiếu dấu đó vẫn phải dừng đúng).
template <typename Ch, typename Fn>
void ForEachListString(const BYTE* begin, const BYTE* end, Fn&& visit) {
    const auto* p = reinterpret_cast<const Ch*>(begin);
    const size_t count = static_cast<size_t>(end - begin) / sizeof(Ch);
    for (size_t i = 0; i < count && p[i] != Ch{};) {
        size_t len = 0;
        while (i + len < count && p[i + len] != Ch{}) ++len;
        visit(std::basic_string_view<Ch>(p + i, len));
        i += len + 1;   // bỏ qua '\0' kết thúc chuỗi
    }
}

// Clipboard phải đang mở. Không có CFSTR_PREFERREDDROPEFFECT → coi như "copy" (Explorer chỉ đặt cờ khi cắt).
bool ReadCutFlagLocked() {
    HANDLE h = GetClipboardData(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    if (!h) return false;
    bool cut = false;
    if (auto* effect = static_cast<DWORD*>(GlobalLock(h))) {
        cut = (*effect & DROPEFFECT_MOVE) != 0;
        GlobalUnlock(h);
    }
    return cut;
}

}   // namespace

std::vector<Path> PathsFromHDrop(HGLOBAL block) {
    std::vector<Path> out;
    if (!block) return out;
    const SIZE_T bytes = GlobalSize(block);
    const auto* base = static_cast<const BYTE*>(GlobalLock(block));
    if (!base) return out;
    const auto* df = reinterpret_cast<const DROPFILES*>(base);
    if (bytes > sizeof(DROPFILES) && df->pFiles >= sizeof(DROPFILES) && df->pFiles < bytes) {
        const BYTE* const begin = base + df->pFiles;
        const BYTE* const end = base + bytes;
        if (df->fWide) {
            ForEachListString<wchar_t>(begin, end, [&out](std::wstring_view name) {
                if (!name.empty()) out.push_back(win32::FromNativePath(name));
            });
        } else {
            // HDROP dạng ANSI (app cũ): chuyển theo code page hệ thống.
            ForEachListString<char>(begin, end, [&out](std::string_view name) {
                if (name.empty()) return;
                const int n = MultiByteToWideChar(CP_ACP, 0, name.data(), static_cast<int>(name.size()), nullptr, 0);
                if (n <= 0) return;
                std::wstring wide(static_cast<size_t>(n), L'\0');
                MultiByteToWideChar(CP_ACP, 0, name.data(), static_cast<int>(name.size()), wide.data(), n);
                out.push_back(win32::FromNativePath(wide));
            });
        }
    }
    GlobalUnlock(block);
    return out;
}

std::optional<bool> GetClipboardCut(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return std::nullopt;
    const bool cut = ReadCutFlagLocked();
    CloseClipboard();
    return cut;
}

std::optional<ClipboardFiles> GetClipboardFiles(HWND hwnd) {
    if (!IsClipboardFormatAvailable(CF_HDROP) || !OpenClipboard(hwnd)) return std::nullopt;
    ClipboardFiles out;
    out.paths = PathsFromHDrop(GetClipboardData(CF_HDROP));
    out.cut = ReadCutFlagLocked();
    CloseClipboard();
    if (out.paths.empty()) return std::nullopt;
    return out;
}
