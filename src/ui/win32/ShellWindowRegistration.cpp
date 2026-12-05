#include "ShellWindowRegistration.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wininet.h>

#include <atomic>
#include <memory>

#include "win32/Win32Util.h"

using Microsoft::WRL::ComPtr;

namespace {

struct PidlDeleter {
    using pointer = PIDLIST_ABSOLUTE;   // giữ nguyên __unaligned của kiểu PIDL
    void operator()(PIDLIST_ABSOLUTE p) const noexcept { ILFree(p); }
};
using UniquePidl = std::unique_ptr<ITEMIDLIST, PidlDeleter>;

// VARIANT chứa PIDL dạng mảng byte (VT_ARRAY | VT_UI1) — dạng IShellWindows nhận cho vị trí.
bool PidlVariant(const std::vector<uint8_t>& pidl, VARIANT& v) {
    VariantInit(&v);
    const UINT size = static_cast<UINT>(pidl.size());
    SAFEARRAY* sa = SafeArrayCreateVector(VT_UI1, 0, size);
    if (!sa) return false;
    void* data = nullptr;
    if (FAILED(SafeArrayAccessData(sa, &data))) {
        SafeArrayDestroy(sa);
        return false;
    }
    CopyMemory(data, pidl.data(), size);
    SafeArrayUnaccessData(sa);
    V_VT(&v) = VT_ARRAY | VT_UI1;
    V_ARRAY(&v) = sa;
    return true;
}

} // namespace

// Đối tượng COM mà app gọi SHOpenFolderAndSelectItems nhận từ IShellWindows. Nó hỏi IWebBrowserApp (như với cửa sổ
// Explorer), rồi IServiceProvider → IShellBrowser → QueryActiveShellView → IShellView::SelectItem. Chỉ các phần đó
// và vài thuộc tính chỉ đọc (HWND, LocationURL, LocationName, Visible) có hiện thực; còn lại E_NOTIMPL.
class ShellWindowRegistration::Bridge final : public IWebBrowser2,
                                              public IServiceProvider,
                                              public IShellBrowser,
                                              public IShellView {
public:
    explicit Bridge(ShellWindowRegistration* owner) : owner_(owner) {}
    void Detach() { owner_ = nullptr; }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IWebBrowser || riid == IID_IWebBrowserApp ||
            riid == IID_IWebBrowser2)
            *ppv = static_cast<IWebBrowser2*>(this);
        else if (riid == IID_IServiceProvider) *ppv = static_cast<IServiceProvider*>(this);
        else if (riid == IID_IShellBrowser || riid == IID_IOleWindow) *ppv = static_cast<IShellBrowser*>(this);
        else if (riid == IID_IShellView) *ppv = static_cast<IShellView*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }

    // IDispatch: không có phương thức nào để gọi qua tên.
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* n) override {
        if (!n) return E_POINTER;
        *n = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override {
        return DISP_E_UNKNOWNNAME;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override {
        return DISP_E_MEMBERNOTFOUND;
    }

    // IWebBrowser / IWebBrowserApp / IWebBrowser2
    HRESULT STDMETHODCALLTYPE GoBack() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoForward() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoHome() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GoSearch() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Navigate(BSTR, VARIANT*, VARIANT*, VARIANT*, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Refresh2(VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stop() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Application(IDispatch** d) override { return Self(d); }
    HRESULT STDMETHODCALLTYPE get_Parent(IDispatch** d) override { return Self(d); }
    HRESULT STDMETHODCALLTYPE get_Container(IDispatch** d) override { return Null(d); }
    HRESULT STDMETHODCALLTYPE get_Document(IDispatch** d) override { return Self(d); }   // SHOpenFolderAndSelectItems hỏi IServiceProvider từ đây
    HRESULT STDMETHODCALLTYPE get_TopLevelContainer(VARIANT_BOOL* b) override { return Bool(b, true); }
    HRESULT STDMETHODCALLTYPE get_Type(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Left(long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_Left(long) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Top(long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_Top(long) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Width(long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_Width(long) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Height(long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_Height(long) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_LocationName(BSTR* s) override {
        if (!s) return E_POINTER;
        *s = owner_ ? SysAllocString(win32::Widen(owner_->location_.FileName()).c_str()) : nullptr;
        return *s ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE get_LocationURL(BSTR* s) override {
        if (!s) return E_POINTER;
        *s = nullptr;
        if (!owner_) return E_FAIL;
        wchar_t url[INTERNET_MAX_URL_LENGTH];
        DWORD n = ARRAYSIZE(url);
        if (FAILED(UrlCreateFromPathW(win32::ToShellPath(owner_->location_).c_str(), url, &n, 0))) return E_FAIL;
        *s = SysAllocString(url);
        return *s ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_Busy(VARIANT_BOOL* b) override { return Bool(b, false); }
    HRESULT STDMETHODCALLTYPE Quit() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ClientToWindow(int*, int*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PutProperty(BSTR, VARIANT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetProperty(BSTR, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Name(BSTR* s) override {
        if (!s) return E_POINTER;
        *s = SysAllocString(L"ExplorerPlus");
        return *s ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE get_HWND(SHANDLE_PTR* h) override {
        if (!h) return E_POINTER;
        *h = owner_ ? reinterpret_cast<SHANDLE_PTR>(owner_->hwnd_) : 0;
        return *h ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE get_FullName(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Path(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Visible(VARIANT_BOOL* b) override {
        return Bool(b, owner_ && owner_->hwnd_ && IsWindowVisible(owner_->hwnd_));
    }
    HRESULT STDMETHODCALLTYPE put_Visible(VARIANT_BOOL) override { return S_OK; }   // cửa sổ đã hiện
    HRESULT STDMETHODCALLTYPE get_StatusBar(VARIANT_BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_StatusBar(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_StatusText(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_StatusText(BSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_ToolBar(int*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_ToolBar(int) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_MenuBar(VARIANT_BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_MenuBar(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_FullScreen(VARIANT_BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_FullScreen(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Navigate2(VARIANT*, VARIANT*, VARIANT*, VARIANT*, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryStatusWB(OLECMDID, OLECMDF*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ExecWB(OLECMDID, OLECMDEXECOPT, VARIANT*, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShowBrowserBar(VARIANT*, VARIANT*, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_ReadyState(READYSTATE* r) override {
        if (!r) return E_POINTER;
        *r = READYSTATE_COMPLETE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Offline(VARIANT_BOOL* b) override { return Bool(b, false); }
    HRESULT STDMETHODCALLTYPE put_Offline(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Silent(VARIANT_BOOL* b) override { return Bool(b, true); }
    HRESULT STDMETHODCALLTYPE put_Silent(VARIANT_BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_RegisterAsBrowser(VARIANT_BOOL* b) override { return Bool(b, true); }
    HRESULT STDMETHODCALLTYPE put_RegisterAsBrowser(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_RegisterAsDropTarget(VARIANT_BOOL* b) override { return Bool(b, false); }
    HRESULT STDMETHODCALLTYPE put_RegisterAsDropTarget(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_TheaterMode(VARIANT_BOOL* b) override { return Bool(b, false); }
    HRESULT STDMETHODCALLTYPE put_TheaterMode(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_AddressBar(VARIANT_BOOL* b) override { return Bool(b, true); }
    HRESULT STDMETHODCALLTYPE put_AddressBar(VARIANT_BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_Resizable(VARIANT_BOOL* b) override { return Bool(b, true); }
    HRESULT STDMETHODCALLTYPE put_Resizable(VARIANT_BOOL) override { return E_NOTIMPL; }

    // IServiceProvider: SID_STopLevelBrowser / SID_SShellBrowser… đều là chính đối tượng này.
    HRESULT STDMETHODCALLTYPE QueryService(REFGUID, REFIID riid, void** ppv) override { return QueryInterface(riid, ppv); }

    // IOleWindow (chung cho IShellBrowser và IShellView)
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* hwnd) override {
        if (!hwnd) return E_POINTER;
        *hwnd = owner_ ? owner_->hwnd_ : nullptr;
        return *hwnd ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    // IShellBrowser
    HRESULT STDMETHODCALLTYPE InsertMenusSB(HMENU, LPOLEMENUGROUPWIDTHS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMenuSB(HMENU, HOLEMENU, HWND) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RemoveMenusSB(HMENU) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetStatusTextSB(LPCWSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnableModelessSB(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TranslateAcceleratorSB(MSG*, WORD) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE BrowseObject(PCUIDLIST_RELATIVE, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetViewStateStream(DWORD, IStream**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetControlWindow(UINT, HWND*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SendControlMsg(UINT, UINT, WPARAM, LPARAM, LRESULT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryActiveShellView(IShellView** view) override {
        if (!view) return E_POINTER;
        *view = static_cast<IShellView*>(this);
        AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnViewWindowActive(IShellView*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetToolbarItems(LPTBBUTTONSB, UINT, UINT) override { return E_NOTIMPL; }

    // IShellView
    HRESULT STDMETHODCALLTYPE TranslateAccelerator(MSG*) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE EnableModeless(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UIActivate(UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Refresh() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateViewWindow(IShellView*, LPCFOLDERSETTINGS, IShellBrowser*, RECT*, HWND*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DestroyViewWindow() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCurrentInfo(LPFOLDERSETTINGS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddPropertySheetPages(DWORD, LPFNSVADDPROPSHEETPAGE, LPARAM) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SaveViewState() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetItemObject(UINT, REFIID, void** ppv) override {
        if (ppv) *ppv = nullptr;
        return E_NOTIMPL;
    }
    // child: mục cần chọn, tương đối so với thư mục đã đăng ký.
    HRESULT STDMETHODCALLTYPE SelectItem(PCUITEMID_CHILD child, SVSIF flags) override {
        if (!owner_ || !child) return E_FAIL;
        if (!(flags & (SVSI_SELECT | SVSI_FOCUSED))) return S_OK;   // bỏ chọn / chỉ cuộn: không cần làm gì
        if (owner_->pidl_.empty()) return E_FAIL;
        UniquePidl full(ILCombine(reinterpret_cast<PCIDLIST_ABSOLUTE>(owner_->pidl_.data()), child));
        if (!full) return E_OUTOFMEMORY;
        PWSTR parsing = nullptr;
        if (FAILED(SHGetNameFromIDList(full.get(), SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) || !parsing) return E_FAIL;
        const Path item = win32::FromNativePath(parsing);
        CoTaskMemFree(parsing);
        const auto dir = item.Parent();
        if (!dir || item.FileName().empty()) return E_FAIL;
        if (owner_->onSelect_)
            owner_->onSelect_(*dir, win32::Widen(item.FileName()), (flags & SVSI_DESELECTOTHERS) != 0);
        return S_OK;
    }

private:
    HRESULT Self(IDispatch** d) {
        if (!d) return E_POINTER;
        *d = static_cast<IWebBrowser2*>(this);
        AddRef();
        return S_OK;
    }
    static HRESULT Null(IDispatch** d) {
        if (!d) return E_POINTER;
        *d = nullptr;
        return E_NOTIMPL;
    }
    static HRESULT Bool(VARIANT_BOOL* b, bool value) {
        if (!b) return E_POINTER;
        *b = value ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }

    std::atomic<ULONG>       refs_{1};
    ShellWindowRegistration* owner_;
};

ShellWindowRegistration::ShellWindowRegistration() = default;

ShellWindowRegistration::~ShellWindowRegistration() {
    Revoke();
    if (bridge_) {
        bridge_->Detach();   // app khác có thể còn giữ tham chiếu
        bridge_->Release();
        bridge_ = nullptr;
    }
}

void ShellWindowRegistration::Attach(HWND hwnd, SelectHandler onSelect) {
    hwnd_ = hwnd;
    onSelect_ = std::move(onSelect);
    if (!bridge_) bridge_ = new Bridge(this);
}

std::vector<uint8_t> ShellWindowRegistration::ParseFolder(const Path& folder) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    const HRESULT hr = win32::IsThisPc(folder)
                           ? SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &pidl)
                           : SHParseDisplayName(win32::ToShellPath(folder).c_str(), nullptr, &pidl, 0, nullptr);
    if (FAILED(hr) || !pidl) return {};
    UniquePidl own(pidl);
    std::vector<uint8_t> bytes(ILGetSize(pidl));
    CopyMemory(bytes.data(), pidl, bytes.size());
    return bytes;
}

void ShellWindowRegistration::SetLocation(const Path& folder, std::vector<uint8_t> pidl) {
    if (!hwnd_ || !bridge_) return;
    if (registered_ && folder == location_ && pidl == pidl_) return;
    if (pidl.size() < sizeof(USHORT)) {   // không có PIDL (thư mục ảo lạ, lỗi): không ai chọn được vào đây
        Revoke();
        location_ = folder;
        pidl_.clear();
        return;
    }
    VARIANT loc;
    if (!PidlVariant(pidl, loc)) return;
    location_ = folder;
    pidl_ = std::move(pidl);
    if (!windows_ && FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows_)))) {
        VariantClear(&loc);
        return;
    }
    if (registered_) {
        windows_->OnNavigate(cookie_, &loc);
    } else {
        // RegisterPending nhận vị trí, Register gắn đối tượng với HWND: hai nửa của cùng một mục (cùng cookie).
        VARIANT root;
        VariantInit(&root);
        long cookie = 0;
        HRESULT hr = windows_->RegisterPending(static_cast<long>(GetCurrentThreadId()), &loc, &root, SWC_BROWSER, &cookie);
        if (SUCCEEDED(hr))
            hr = windows_->Register(static_cast<IWebBrowser2*>(bridge_),
                                    static_cast<long>(reinterpret_cast<LONG_PTR>(hwnd_)), SWC_BROWSER, &cookie);
        if (SUCCEEDED(hr)) {
            cookie_ = cookie;
            registered_ = true;
        }
    }
    VariantClear(&loc);
}

void ShellWindowRegistration::Revoke() {
    if (registered_ && windows_) windows_->Revoke(cookie_);
    registered_ = false;
    cookie_ = 0;
}
