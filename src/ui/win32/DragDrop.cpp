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

namespace {

bool HasFormat(IDataObject* data, CLIPFORMAT format) {
    FORMATETC fmt{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL | TYMED_ISTREAM | TYMED_ISTORAGE};
    return data->QueryGetData(&fmt) == S_OK;
}

CLIPFORMAT Registered(const wchar_t* name) {
    return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name));
}

} // namespace

bool DataObjectHasFiles(IDataObject* data) {
    if (!data) return false;
    static const CLIPFORMAT kDescriptorW = Registered(CFSTR_FILEDESCRIPTORW);
    static const CLIPFORMAT kDescriptorA = Registered(CFSTR_FILEDESCRIPTORA);
    static const CLIPFORMAT kIdList = Registered(CFSTR_SHELLIDLIST);
    return HasFormat(data, CF_HDROP) || HasFormat(data, kDescriptorW) || HasFormat(data, kDescriptorA) ||
           HasFormat(data, kIdList);
}

ComPtr<IDropTarget> FolderDropTarget(const Path& dir) {
    if (dir.Empty()) return nullptr;
    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromParsingName(win32::ToShellPath(dir).c_str(), nullptr, IID_PPV_ARGS(&item))))
        return nullptr;
    ComPtr<IDropTarget> target;
    if (FAILED(item->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&target)))) return nullptr;
    return target;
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
// Kéo tab
// ---------------------------------------------------------------------------

namespace {

CLIPFORMAT TabFormat() {
    static const CLIPFORMAT f = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"ExplorerPlus.Tab"));
    return f;
}

// Dữ liệu tab: phần đầu cố định rồi đường dẫn UTF-8 (kết thúc bằng 0).
struct TabBlobHeader {
    uint32_t version;
    uint32_t pid;
    uint64_t hwnd;
    uint64_t tabId;
};
constexpr uint32_t kTabBlobVersion = 1;

// Nguồn kéo tab: Esc huỷ, nhả chuột là thả. Không có nơi nhận (desktop, app khác) thì vẫn dùng con trỏ
// mũi tên thay cho "cấm" — thả ở đó nghĩa là tách tab ra cửa sổ mới.
class TabDropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        if (!(keys & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD effect) override {
        if (effect == DROPEFFECT_NONE) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return S_OK;
        }
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }

private:
    std::atomic<ULONG> refs_{1};
};

} // namespace

std::optional<TabDragInfo> TabFromDataObject(IDataObject* data) {
    if (!data) return std::nullopt;
    FORMATETC fmt{TabFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (FAILED(data->GetData(&fmt, &medium))) return std::nullopt;
    std::optional<TabDragInfo> out;
    const SIZE_T size = GlobalSize(medium.hGlobal);
    if (const auto* bytes = static_cast<const char*>(GlobalLock(medium.hGlobal))) {
        TabBlobHeader h{};
        if (size > sizeof(h)) {
            memcpy(&h, bytes, sizeof(h));
            const std::string_view rest(bytes + sizeof(h), size - sizeof(h));
            const std::string_view path = rest.substr(0, rest.find('\0'));
            if (h.version == kTabBlobVersion && !path.empty())
                out = TabDragInfo{h.pid, h.hwnd, h.tabId, Path(Utf8(path))};
        }
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return out;
}

HRESULT StartTabDrag(HWND hwnd, const TabDragInfo& tab, HBITMAP image, SIZE imageSize, POINT grab, DWORD* effect) {
    (void)hwnd;   // DoDragDrop không cần cửa sổ; giữ tham số cho cùng dạng với StartFileDrag
    *effect = DROPEFFECT_NONE;
    ComPtr<IDataObject> data;
    HRESULT hr = SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&data));
    if (FAILED(hr)) {
        if (image) DeleteObject(image);
        return hr;
    }
    const Utf8& path = tab.path.Str();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(TabBlobHeader) + path.size() + 1);
    if (!h) {
        if (image) DeleteObject(image);
        return E_OUTOFMEMORY;
    }
    auto* bytes = static_cast<char*>(GlobalLock(h));
    const TabBlobHeader header{kTabBlobVersion, tab.pid, tab.hwnd, tab.tabId};
    memcpy(bytes, &header, sizeof(header));
    memcpy(bytes + sizeof(header), path.data(), path.size());
    GlobalUnlock(h);
    FORMATETC fmt{TabFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = h;
    if (FAILED(hr = data->SetData(&fmt, &medium, TRUE))) {
        GlobalFree(h);
        if (image) DeleteObject(image);
        return hr;
    }

    if (image) {   // ảnh kéo: hình tab đi theo con trỏ
        ComPtr<IDragSourceHelper> helper;
        bool owned = false;
        if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper)))) {
            SHDRAGIMAGE shdi{};
            shdi.sizeDragImage = imageSize;
            shdi.ptOffset = grab;
            shdi.hbmpDragImage = image;
            shdi.crColorKey = CLR_NONE;
            owned = SUCCEEDED(helper->InitializeFromBitmap(&shdi, data.Get()));
        }
        if (!owned) DeleteObject(image);
    }

    auto* source = new TabDropSource();
    hr = DoDragDrop(data.Get(), source, DROPEFFECT_MOVE, effect);
    source->Release();
    return hr;
}

// ---------------------------------------------------------------------------
// DropTarget
// ---------------------------------------------------------------------------

DropTarget::DropTarget(HWND hwnd, Callbacks callbacks) : hwnd_(hwnd), callbacks_(std::move(callbacks)) {
    CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
}

DropTarget::~DropTarget() {
    ReleaseShellTarget();
}

void DropTarget::ReleaseShellTarget() {
    if (shellTarget_ && shellEntered_) shellTarget_->DragLeave();
    shellEntered_ = false;
    shellTarget_.Reset();
    shellDir_ = Path();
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

// Hiệu ứng cho vị trí hiện tại. Ba trường hợp: kéo tab, kéo file đã biết đường dẫn, và dữ liệu kiểu file mà
// app chưa đọc được đường dẫn — trường hợp cuối được chuyển cho IDropTarget của thư mục đích (Shell).
DWORD DropTarget::Over(DWORD keys, POINTL pt, DWORD allowed) {
    if (tab_) return callbacks_.overTab ? callbacks_.overTab(pt, *tab_) & allowed : DROPEFFECT_NONE;
    if (!paths_.empty()) return callbacks_.over ? callbacks_.over(pt, keys, allowed, paths_) : DROPEFFECT_NONE;
    if (!shellData_) return DROPEFFECT_NONE;

    const std::optional<Path> dir = callbacks_.shellOver ? callbacks_.shellOver(pt) : std::nullopt;
    if (!dir) {
        ReleaseShellTarget();
        return DROPEFFECT_NONE;
    }
    if (!shellTarget_ || !(shellDir_ == *dir)) {
        ReleaseShellTarget();
        shellTarget_ = FolderDropTarget(*dir);
        shellDir_ = *dir;
    }
    if (!shellTarget_) return DROPEFFECT_NONE;
    DWORD effect = allowed;
    if (!shellEntered_) {
        if (FAILED(shellTarget_->DragEnter(shellData_.Get(), keys, pt, &effect))) {
            ReleaseShellTarget();
            return DROPEFFECT_NONE;
        }
        shellEntered_ = true;
    } else if (FAILED(shellTarget_->DragOver(keys, pt, &effect))) {
        effect = DROPEFFECT_NONE;
    }
    return effect & allowed;
}

HRESULT DropTarget::DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    tab_ = TabFromDataObject(data);
    paths_ = tab_ ? std::vector<Path>{} : PathsFromDataObject(data);
    // Chưa có đường dẫn nhưng vẫn là file (WinRAR / 7-Zip dựng nội dung lúc thả, file ảo, PIDL): đi qua Shell.
    if (!tab_ && paths_.empty() && DataObjectHasFiles(data)) shellData_ = data;
    const DWORD allowed = *effect;
    *effect = Over(keys, pt, allowed);
    lastEffect_ = *effect;
    if (helper_) {
        POINT p{pt.x, pt.y};
        helper_->DragEnter(hwnd_, data, &p, *effect);
    }
    return S_OK;
}

HRESULT DropTarget::DragOver(DWORD keys, POINTL pt, DWORD* effect) {
    if (!effect) return E_INVALIDARG;
    *effect = Over(keys, pt, *effect);
    lastEffect_ = *effect;
    if (helper_) {
        POINT p{pt.x, pt.y};
        helper_->DragOver(&p, *effect);
    }
    return S_OK;
}

HRESULT DropTarget::DragLeave() {
    if (helper_) helper_->DragLeave();
    ReleaseShellTarget();
    shellData_.Reset();
    paths_.clear();
    tab_.reset();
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
    if (tab_) {   // tab: nguồn tự đóng tab khi nhận DROPEFFECT_MOVE
        const TabDragInfo tab = *tab_;
        tab_.reset();
        *effect = callbacks_.dropTab ? callbacks_.dropTab(pt, tab) & allowed : DROPEFFECT_NONE;
        return S_OK;
    }
    if (shellData_) {   // file ảo / nội dung dựng lúc thả: Shell copy vào thư mục đích (xem DragDrop.h)
        const std::optional<Path> dir = callbacks_.shellDrop ? callbacks_.shellDrop(pt) : std::nullopt;
        DWORD performed = DROPEFFECT_NONE;
        if (dir) {
            if (!shellTarget_ || !shellEntered_ || !(shellDir_ == *dir)) {
                ReleaseShellTarget();
                shellTarget_ = FolderDropTarget(*dir);
                shellDir_ = *dir;
                DWORD over = allowed;
                if (shellTarget_ && SUCCEEDED(shellTarget_->DragEnter(shellData_.Get(), keys, pt, &over)))
                    shellEntered_ = true;
            }
            if (shellTarget_ && shellEntered_) {
                DWORD done = allowed;
                if (SUCCEEDED(shellTarget_->Drop(shellData_.Get(), keys, pt, &done))) performed = done & allowed;
                shellEntered_ = false;   // Drop đã kết thúc phiên của target: không gọi DragLeave nữa
            }
        }
        ReleaseShellTarget();
        shellData_.Reset();
        *effect = performed;
        return S_OK;
    }
    // Đọc lại CF_HDROP lúc thả: WinRAR chỉ đưa tên trần ("a.txt") ở DragEnter, tới Drop mới giải nén vào
    // %TEMP%\Rar$DRa…\ và trả đường dẫn đầy đủ. Dùng danh sách cũ thì job báo "không tìm thấy đường dẫn".
    // Nguồn đổi đường dẫn lúc thả là bản tạm của nó: luôn copy (không move file tạm của nguồn).
    DWORD dropAllowed = allowed;
    if (!paths_.empty()) {
        std::vector<Path> fresh = PathsFromDataObject(data);
        if (!fresh.empty() && fresh != paths_) {
            paths_ = std::move(fresh);
            if (allowed & DROPEFFECT_COPY) dropAllowed = DROPEFFECT_COPY;
        }
    }
    DWORD performed = DROPEFFECT_NONE;
    if (!paths_.empty() && callbacks_.drop) performed = callbacks_.drop(pt, keys, dropAllowed, paths_);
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
