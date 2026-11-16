#include "JumpList.h"

#include <objbase.h>
#include <objectarray.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring ThisExe() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

std::wstring FolderIconLibrary() {
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"shell32.dll";
    return std::wstring(dir) + L"\\shell32.dll";
}

ComPtr<IShellLinkW> MakeLink(const std::wstring& exe, const JumpItem& item) {
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return nullptr;
    link->SetPath(exe.c_str());
    link->SetArguments(item.arguments.c_str());
    if (!item.tooltip.empty()) link->SetDescription(item.tooltip.substr(0, INFOTIPSIZE - 1).c_str());
    if (item.folderIcon) link->SetIconLocation(FolderIconLibrary().c_str(), 3);   // thư mục (shell32, 3)
    else link->SetIconLocation(exe.c_str(), 0);
    ComPtr<IPropertyStore> props;
    if (FAILED(link.As(&props))) return nullptr;
    PROPVARIANT title;
    if (FAILED(InitPropVariantFromString(item.title.c_str(), &title))) return nullptr;
    const HRESULT hr = props->SetValue(PKEY_Title, title);
    PropVariantClear(&title);
    if (FAILED(hr) || FAILED(props->Commit())) return nullptr;
    return link;
}

std::wstring ArgumentsOf(IUnknown* object) {
    ComPtr<IShellLinkW> link;
    if (!object || FAILED(object->QueryInterface(IID_PPV_ARGS(&link)))) return {};
    wchar_t args[INFOTIPSIZE * 4] = {};
    if (FAILED(link->GetArguments(args, ARRAYSIZE(args)))) return {};
    return args;
}

} // namespace

std::wstring QuoteArgument(std::wstring path) {
    size_t slashes = 0;
    while (slashes < path.size() && path[path.size() - 1 - slashes] == L'\\') ++slashes;
    path.append(slashes, L'\\');   // dấu \ ở cuối đứng ngay trước dấu " đóng: phải nhân đôi
    return L"\"" + path + L"\"";
}

bool UpdateJumpList(const std::vector<JumpCategory>& categories, std::vector<std::wstring>& removed) {
    removed.clear();
    ComPtr<ICustomDestinationList> list;
    if (FAILED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))))
        return false;
    UINT minSlots = 0;
    ComPtr<IObjectArray> removedItems;
    if (FAILED(list->BeginList(&minSlots, IID_PPV_ARGS(&removedItems)))) return false;
    UINT count = 0;
    if (removedItems && SUCCEEDED(removedItems->GetCount(&count))) {
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IUnknown> obj;
            if (SUCCEEDED(removedItems->GetAt(i, IID_PPV_ARGS(&obj)))) {
                std::wstring args = ArgumentsOf(obj.Get());
                if (!args.empty()) removed.push_back(std::move(args));
            }
        }
    }
    const std::wstring exe = ThisExe();
    for (const JumpCategory& cat : categories) {
        ComPtr<IObjectCollection> items;
        if (FAILED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&items))))
            continue;
        UINT added = 0;
        for (const JumpItem& item : cat.items) {
            if (std::find(removed.begin(), removed.end(), item.arguments) != removed.end()) continue;
            if (ComPtr<IShellLinkW> link = MakeLink(exe, item)) {
                items->AddObject(link.Get());
                ++added;
            }
        }
        if (added == 0) continue;
        ComPtr<IObjectArray> array;
        if (SUCCEEDED(items.As(&array))) list->AppendCategory(cat.name.c_str(), array.Get());
    }
    // Tác vụ cố định: cửa sổ mới (phiên đã lưu).
    ComPtr<IObjectCollection> tasks;
    if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&tasks)))) {
        JumpItem task{L"New window", L"", L"Open a new Dual File Manager window", false};
        if (ComPtr<IShellLinkW> link = MakeLink(exe, task)) {
            tasks->AddObject(link.Get());
            ComPtr<IObjectArray> array;
            if (SUCCEEDED(tasks.As(&array))) list->AddUserTasks(array.Get());
        }
    }
    return SUCCEEDED(list->CommitList());
}

void ClearJumpList() {
    ComPtr<ICustomDestinationList> list;
    if (SUCCEEDED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list))))
        list->DeleteList(nullptr);
}
