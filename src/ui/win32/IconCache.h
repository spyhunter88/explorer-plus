#pragma once
// Cache ảnh cho danh sách file (docs/ARCHITECTURE.md §11), mọi thứ lấy trên một luồng COM STA riêng:
//   - icon theo iconClass (dùng chung cho mọi file cùng phần mở rộng)
//   - icon riêng theo đường dẫn (iconClass == 0: exe, lnk, thư mục tuỳ biến, ổ đĩa...)
//   - thumbnail (chế độ biểu tượng lớn, panel xem trước)
//   - overlay của Shell (Dropbox, OneDrive, shortcut...) — index theo file, ảnh theo index
// Mỗi loại có thể ở nhiều cỡ (px). Chưa có thì trả nullptr và xếp hàng tải; không chặn frame.

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <d2d1.h>
#include <windows.h>
#include <wrl/client.h>

#include "model/Bitmap.h"
#include "model/Path.h"

class IIconProvider;
class IAppHost;
class D2DRenderer;

class IconCache {
public:
    IconCache(IIconProvider& provider, IAppHost& host);
    ~IconCache();

    IconCache(const IconCache&) = delete;
    IconCache& operator=(const IconCache&) = delete;

    // Tất cả: chỉ gọi trên UI thread.
    ID2D1Bitmap* Icon(uint32_t iconClass, const Path& path, uint32_t px, D2DRenderer& renderer);
    // nullptr khi chưa có hoặc file không có thumbnail — xem ThumbnailUnavailable().
    ID2D1Bitmap* Thumbnail(const Path& path, uint32_t px, D2DRenderer& renderer);
    bool         ThumbnailUnavailable(const Path& path, uint32_t px) const;
    // Overlay vẽ đè lên icon cùng cỡ; nullptr nếu file không có overlay.
    ID2D1Bitmap* Overlay(const Path& path, uint32_t px, D2DRenderer& renderer);

    void Clear();   // đổi DPI

private:
    enum class Kind { ClassIcon, PathIcon, Thumbnail, OverlayIndex, OverlayImage };
    struct Slot {
        std::optional<Bitmap>               cpu;
        bool                                failed = false;
        int                                 overlay = 0;          // Kind::OverlayIndex
        ULONGLONG                           loadedAt = 0;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> gpu;
        uint64_t                            gpuGeneration = 0;
    };
    struct Request {
        std::string key;
        Kind        kind;
        uint32_t    iconClass = 0;
        Path        path;
        int         overlay = 0;
        uint32_t    px = 16;
    };
    struct Result {
        std::optional<Bitmap> bitmap;
        int                   overlay = 0;
    };

    ID2D1Bitmap* Resolve(const std::string& key, D2DRenderer& renderer);
    void Enqueue(Request request, bool slow);
    void LoaderLoop();
    Result Load(const Request& request);
    void OnLoaded(const std::string& key, Result result);

    IIconProvider& provider_;
    IAppHost&      host_;
    std::unordered_map<std::string, Slot> slots_;     // UI thread
    std::unordered_set<std::string>       requested_; // UI thread
    std::shared_ptr<int>                  alive_ = std::make_shared<int>(0);

    std::mutex              mutex_;
    std::condition_variable cv_;
    std::deque<Request>     fast_;   // icon, overlay
    std::deque<Request>     slow_;   // thumbnail
    bool                    stop_ = false;
    std::thread             thread_;
};
