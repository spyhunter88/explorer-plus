#include "DragDrop.h"

#include <shellapi.h>
#include <shlobj.h>

#include "win32/Win32Util.h"

using Microsoft::WRL::ComPtr;

std::vector<Path> PathsFromDataObject(IDataObject* data) {
    std::vector<Path> out;
    if (!data) return out;
    FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&fmt, &medium))) return out;
    if (auto drop = static_cast<HDROP>(GlobalLock(medium.hGlobal))) {
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT len = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring name(len + 1, L'\0');
            DragQueryFileW(drop, i, name.data(), len + 1);
            name.resize(len);
            if (!name.empty()) out.push_back(win32::FromNativePath(name));
        }
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return out;
}

HRESULT StartFileDrag(HWND hwnd, const std::vector<Path>& items, DWORD allowedEffects, DWORD* effect) {
    *effect = DROPEFFECT_NONE;
    if (items.empty()) return E_INVALIDARG;

    std::vector<PIDLIST_ABSOLUTE> pidls;
    struct Cleanup {
        std::vector<PIDLIST_ABSOLUTE>& list;
        PIDLIST_ABSOLUTE parent = nullptr;
        ~Cleanup() {
            for (auto p : list) CoTaskMemFree(p);
            if (parent) ILFree(parent);
        }
    } cleanup{pidls};

    for (const Path& p : items) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        const HRESULT hr = SHParseDisplayName(win32::ToShellPath(p).c_str(), nullptr, &pidl, 0, nullptr);
        if (FAILED(hr) || !pidl) return FAILED(hr) ? hr : E_FAIL;
        pidls.push_back(pidl);
    }

    // PIDL cha (chung cho mọi mục) + PIDL con tương đối của từng mục.
    cleanup.parent = ILCloneFull(pidls[0]);
    if (!cleanup.parent) return E_OUTOFMEMORY;
    ILRemoveLastID(reinterpret_cast<PUIDLIST_RELATIVE>(cleanup.parent));
    std::vector<PCUITEMID_CHILD> children;
    for (auto pidl : pidls) children.push_back(ILFindLastID(pidl));

    ComPtr<IDataObject> data;
    HRESULT hr = SHCreateDataObject(cleanup.parent, static_cast<UINT>(children.size()), children.data(), nullptr,
                                    IID_PPV_ARGS(&data));
    if (FAILED(hr)) return hr;
    return SHDoDragDrop(hwnd, data.Get(), nullptr, allowedEffects, effect);
}

// ---------------------------------------------------------------------------
// DropTarget
// ---------------------------------------------------------------------------

DropTarget::DropTarget(HWND hwnd, Callbacks callbacks) : hwnd_(hwnd), callbacks_(std::move(callbacks)) {
    CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
}

HRESULT DropTarget::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppv = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG DropTarget::AddRef() {
    return ++refs_;
}

ULONG DropTarget::Release() {
    const ULONG n = --refs_;
    if (n == 0) delete this;
    return n;
}

HRESULT DropTarget::DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    paths_ = PathsFromDataObject(data);
    const DWORD allowed = *effect;
    *effect = paths_.empty() || !callbacks_.over ? DROPEFFECT_NONE : callbacks_.over(pt, keys, allowed, paths_);
    lastEffect_ = *effect;
    if (helper_) {
        POINT p{pt.x, pt.y};
        helper_->DragEnter(hwnd_, data, &p, *effect);
    }
    return S_OK;
}

HRESULT DropTarget::DragOver(DWORD keys, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    const DWORD allowed = *effect;
    *effect = paths_.empty() || !callbacks_.over ? DROPEFFECT_NONE : callbacks_.over(pt, keys, allowed, paths_);
    lastEffect_ = *effect;
    if (helper_) {
        POINT p{pt.x, pt.y};
        helper_->DragOver(&p, *effect);
    }
    return S_OK;
}

HRESULT DropTarget::DragLeave() {
    if (helper_) helper_->DragLeave();
    paths_.clear();
    if (callbacks_.leave) callbacks_.leave();
    return S_OK;
}

HRESULT DropTarget::Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    const DWORD allowed = *effect;
    if (helper_) {
        POINT p{pt.x, pt.y};
        helper_->Drop(data, &p, lastEffect_);
    }
    DWORD performed = DROPEFFECT_NONE;
    if (!paths_.empty() && callbacks_.drop) performed = callbacks_.drop(pt, keys, allowed, paths_);
    paths_.clear();

    if (performed == DROPEFFECT_MOVE) {
        // Optimized move: app tự di chuyển; báo nguồn KHÔNG xoá file gốc (nếu không, Explorer có thể
        // xoá file trước khi job copy xong).
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
            *static_cast<DWORD*>(GlobalLock(h)) = DROPEFFECT_NONE;
            GlobalUnlock(h);
            FORMATETC fmt{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT)), nullptr,
                          DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM medium{};
            medium.tymed = TYMED_HGLOBAL;
            medium.hGlobal = h;
            if (FAILED(data->SetData(&fmt, &medium, TRUE))) GlobalFree(h);
        }
        performed = DROPEFFECT_NONE;
    }
    *effect = performed;
    return S_OK;
}
