#include "ShellFileOperation.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>

#include "ShellIntegration.h"
#include "win32/Win32Util.h"

using Microsoft::WRL::ComPtr;

namespace {

void Run(JobType type, const std::vector<Path>& sources, const Path& targetDir) {
    ComPtr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) return;

    DWORD flags = 0;
    switch (type) {
    case JobType::Copy:
    case JobType::Move:
        flags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD;
        break;
    case JobType::Trash:
        // App đã hỏi trước (nếu bật). FOF_WANTNUKEWARNING: ổ không có Thùng rác → Windows hỏi xoá vĩnh viễn.
        flags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD;
        break;
    case JobType::Delete:
        flags = FOF_NOCONFIRMATION;   // app đã hỏi "xoá vĩnh viễn?"
        break;
    }
    op->SetOperationFlags(flags);

    ComPtr<IShellItem> dest;
    if (type == JobType::Copy || type == JobType::Move) {
        if (FAILED(SHCreateItemFromParsingName(win32::ToShellPath(targetDir).c_str(), nullptr, IID_PPV_ARGS(&dest))))
            return;
    }
    bool any = false;
    for (const Path& p : sources) {
        ComPtr<IShellItem> item;
        if (FAILED(SHCreateItemFromParsingName(win32::ToShellPath(p).c_str(), nullptr, IID_PPV_ARGS(&item)))) continue;
        HRESULT hr = E_FAIL;
        switch (type) {
        case JobType::Copy: hr = op->CopyItem(item.Get(), dest.Get(), nullptr, nullptr); break;
        case JobType::Move: hr = op->MoveItem(item.Get(), dest.Get(), nullptr, nullptr); break;
        case JobType::Trash:
        case JobType::Delete: hr = op->DeleteItem(item.Get(), nullptr); break;
        }
        any = any || SUCCEEDED(hr);
    }
    if (any) op->PerformOperations();   // chặn tới khi xong; Windows tự hiện tiến độ / trùng tên / lỗi
}

} // namespace

ShellFileOperations::~ShellFileOperations() {
    std::vector<std::thread> threads;
    {
        std::lock_guard lock(mutex_);
        threads.swap(threads_);
    }
    for (auto& t : threads)
        if (t.joinable()) t.join();
}

void ShellFileOperations::JoinFinished() {
    std::lock_guard lock(mutex_);
    for (auto it = threads_.begin(); it != threads_.end();) {
        if (std::find(finished_.begin(), finished_.end(), it->get_id()) != finished_.end()) {
            finished_.erase(std::find(finished_.begin(), finished_.end(), it->get_id()));
            it->join();   // luồng đã báo xong, join gần như tức thì
            it = threads_.erase(it);
        } else {
            ++it;
        }
    }
}

void ShellFileOperations::Launch(std::function<void()> work) {
    JoinFinished();
    ++active_;
    std::lock_guard lock(mutex_);
    threads_.emplace_back([this, work = std::move(work)] {
        // IFileOperation cần STA.
        const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        work();
        if (SUCCEEDED(init)) CoUninitialize();
        {
            std::lock_guard lock2(mutex_);
            finished_.push_back(std::this_thread::get_id());
        }
        --active_;
        PostMessageW(notify_, doneMessage_, 0, 0);
    });
}

void ShellFileOperations::Start(JobType type, std::vector<Path> sources, Path targetDir) {
    Launch([type, sources = std::move(sources), targetDir = std::move(targetDir)] {
        Run(type, sources, targetDir);
    });
}

void ShellFileOperations::StartExtract(Path archive, Path destDir) {
    Launch([archive = std::move(archive), destDir = std::move(destDir)] {
        std::wstring error;
        if (ExtractArchive(archive, destDir, error)) return;
        const std::wstring text = L"Couldn't extract \"" + win32::ToShellPath(archive) + L"\".\n\n" + error;
        MessageBoxW(nullptr, text.c_str(), L"ExplorerPlus", MB_OK | MB_ICONERROR);
    });
}
