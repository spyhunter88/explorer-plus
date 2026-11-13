#pragma once
// Kéo-thả file bằng OLE, tương thích Explorer. Chạy trên UI thread (COM STA, OleInitialize trong WinMain).
//   - StartFileDrag: kéo các mục của app ra ngoài (hoặc sang panel khác).
//   - DropTarget: nhận file thả vào cửa sổ app. Đăng ký bằng RegisterDragDrop.

#include <windows.h>

#include <oleidl.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <vector>

#include "model/Path.h"

// Lấy danh sách đường dẫn từ data object (CF_HDROP). Rỗng nếu không phải file.
std::vector<Path> PathsFromDataObject(IDataObject* data);

// Kéo các mục (cùng thư mục cha) ra ngoài. Chặn tới khi thả (vòng lặp modal của OLE).
// Shell tự lo drop source và ảnh kéo.
HRESULT StartFileDrag(HWND hwnd, const std::vector<Path>& items, DWORD allowedEffects, DWORD* effect);

class DropTarget final : public IDropTarget {
public:
    struct Callbacks {
        // pt: toạ độ màn hình. Trả về hiệu ứng (DROPEFFECT_*) cho con trỏ.
        std::function<DWORD(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths)> over;
        std::function<void()> leave;
        // Trả về hiệu ứng đã thực hiện. DROPEFFECT_MOVE được báo lại cho nguồn dưới dạng
        // "optimized move" (app tự di chuyển, nguồn không được xoá file gốc).
        std::function<DWORD(POINTL pt, DWORD keys, DWORD allowed, const std::vector<Path>& paths)> drop;
    };

    // Đối tượng được tạo với số tham chiếu = 1; gọi Release() khi không dùng nữa.
    DropTarget(HWND hwnd, Callbacks callbacks);

    DropTarget(const DropTarget&) = delete;
    DropTarget& operator=(const DropTarget&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDropTarget
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragLeave() override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override;

private:
    ~DropTarget() = default;

    std::atomic<ULONG> refs_{1};
    HWND               hwnd_;
    Callbacks          callbacks_;
    Microsoft::WRL::ComPtr<IDropTargetHelper> helper_;   // ảnh kéo khi đi ngang cửa sổ app
    std::vector<Path>  paths_;                           // đọc một lần ở DragEnter
    DWORD              lastEffect_ = DROPEFFECT_NONE;   // hiệu ứng của lần DragOver gần nhất
};
