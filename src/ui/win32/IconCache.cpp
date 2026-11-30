#include "IconCache.h"

#include "D2DRenderer.h"
#include "ports/IAppHost.h"
#include "ports/IIconProvider.h"
#include "win32/Win32Util.h"

namespace {
constexpr size_t kMaxQueue = 512;           // mỗi vùng, mỗi hàng: chỉ giữ yêu cầu mới nhất (đang hiển thị)
constexpr size_t kMaxSlots = 8192;          // vượt quá thì xoá cache theo đường dẫn
constexpr ULONGLONG kOverlayTtlMs = 15000;  // trạng thái đồng bộ thay đổi → hỏi lại định kỳ
}

IconCache::IconCache(IIconProvider& provider, IAppHost& host, DomainFn domainOf)
    : provider_(provider), host_(host), domainOf_(std::move(domainOf)) {}

IconCache::~IconCache() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
        lanes_.clear();
    }
    cv_.notify_all();
    for (auto& t : threads_)
        if (t.joinable()) t.join();
}

void IconCache::Clear() {
    slots_.clear();
    requested_.clear();
    std::lock_guard lock(mutex_);
    for (auto& [domain, lane] : lanes_) {
        lane.fast.clear();
        lane.slow.clear();
    }
}

ID2D1Bitmap* IconCache::Resolve(const std::string& key, D2DRenderer& renderer) {
    auto it = slots_.find(key);
    if (it == slots_.end()) return nullptr;
    Slot& s = it->second;
    if (s.failed || !s.cpu) return nullptr;
    if (!s.gpu || s.gpuGeneration != renderer.DeviceGeneration()) {
        s.gpu = renderer.CreateBitmap(*s.cpu);
        s.gpuGeneration = renderer.DeviceGeneration();
    }
    return s.gpu.Get();
}

ID2D1Bitmap* IconCache::Icon(uint32_t iconClass, const Path& path, uint32_t px, D2DRenderer& renderer) {
    const std::string key = (iconClass != 0 ? "c:" + std::to_string(iconClass) : "p:" + path.Str()) + "@" +
                            std::to_string(px);
    if (slots_.count(key)) return Resolve(key, renderer);
    Enqueue(Request{key, iconClass != 0 ? Kind::ClassIcon : Kind::PathIcon, iconClass, path, 0, px}, false);
    return nullptr;
}

ID2D1Bitmap* IconCache::Thumbnail(const Path& path, uint32_t px, D2DRenderer& renderer) {
    const std::string key = "t:" + path.Str() + "@" + std::to_string(px);
    if (slots_.count(key)) return Resolve(key, renderer);
    Enqueue(Request{key, Kind::Thumbnail, 0, path, 0, px}, true);
    return nullptr;
}

bool IconCache::ThumbnailUnavailable(const Path& path, uint32_t px) const {
    auto it = slots_.find("t:" + path.Str() + "@" + std::to_string(px));
    return it != slots_.end() && it->second.failed;
}

ID2D1Bitmap* IconCache::Overlay(const Path& path, uint32_t px, D2DRenderer& renderer) {
    const std::string indexKey = "o:" + path.Str();
    auto it = slots_.find(indexKey);
    if (it == slots_.end()) {
        Enqueue(Request{indexKey, Kind::OverlayIndex, 0, path, 0, px}, false);
        return nullptr;
    }
    // Hỏi lại định kỳ (đồng bộ xong → overlay đổi), vẫn vẽ overlay cũ trong lúc chờ.
    if (GetTickCount64() - it->second.loadedAt > kOverlayTtlMs && !requested_.count(indexKey)) {
        it->second.loadedAt = GetTickCount64();
        Enqueue(Request{indexKey, Kind::OverlayIndex, 0, path, 0, px}, false);
    }
    const int overlay = it->second.overlay;
    if (overlay <= 0) return nullptr;

    const std::string imageKey = "oi:" + std::to_string(overlay) + "@" + std::to_string(px);
    if (slots_.count(imageKey)) return Resolve(imageKey, renderer);
    Enqueue(Request{imageKey, Kind::OverlayImage, 0, Path(), overlay, px}, false);
    return nullptr;
}

void IconCache::Enqueue(Request request, bool slow) {
    if (!requested_.insert(request.key).second) return;
    if (slots_.size() > kMaxSlots) {
        // Đơn giản: bỏ cache theo đường dẫn khi quá nhiều (icon theo loại file giữ lại).
        for (auto s = slots_.begin(); s != slots_.end();) {
            if (s->first.rfind("c:", 0) != 0 && s->first.rfind("oi:", 0) != 0) s = slots_.erase(s);
            else ++s;
        }
    }
    // Icon theo loại file / ảnh overlay không đọc file cụ thể nào: vùng chung "". Còn lại theo vùng của đường dẫn.
    const bool perPath = request.kind == Kind::PathIcon || request.kind == Kind::Thumbnail ||
                         request.kind == Kind::OverlayIndex;
    const std::string domain = perPath && domainOf_ && !request.path.Empty() ? domainOf_(request.path) : std::string();
    {
        std::lock_guard lock(mutex_);
        if (stop_) return;
        Lane& lane = lanes_[domain];
        auto& q = slow ? lane.slow : lane.fast;
        q.push_front(std::move(request));   // mới nhất trước: hàng đang hiển thị
        while (q.size() > kMaxQueue) {
            requested_.erase(q.back().key);  // bị bỏ → cho phép yêu cầu lại sau (requested_ chỉ dùng trên UI thread)
            q.pop_back();
        }
        // Không còn luồng rảnh (kể cả vì luồng cũ đang kẹt ở share chết): tạo thêm, tối đa kMaxThreads.
        if (idle_ == 0 && threads_.size() < kMaxThreads) threads_.emplace_back([this] { LoaderLoop(); });
    }
    cv_.notify_one();
}

IconCache::Result IconCache::Load(const Request& r) {
    Result out;
    switch (r.kind) {
    case Kind::ClassIcon:
        if (auto b = provider_.GetClassIcon(r.iconClass, r.path, r.px)) out.bitmap = std::move(b).Value();
        break;
    case Kind::PathIcon:
        if (auto b = provider_.GetIcon(r.path, r.px)) out.bitmap = std::move(b).Value();
        break;
    case Kind::Thumbnail:
        if (auto b = provider_.GetThumbnail(r.path, r.px, CancellationToken{})) out.bitmap = std::move(b).Value();
        break;
    case Kind::OverlayIndex:
        out.overlay = provider_.GetOverlayIndex(r.path);
        break;
    case Kind::OverlayImage:
        if (auto b = provider_.GetOverlayImage(r.overlay, r.px)) out.bitmap = std::move(b).Value();
        break;
    }
    return out;
}

// Vùng rảnh tiếp theo có việc (xoay vòng giữa các vùng, icon trước thumbnail trong mỗi vùng). Gọi khi giữ mutex_.
bool IconCache::Take(std::string& domain, Request& req) {
    if (lanes_.empty()) return false;
    // Lượt 1: chỉ icon / overlay (nhanh). Lượt 2: cả thumbnail.
    for (int pass = 0; pass < 2; ++pass) {
        // Bắt đầu từ một vùng khác mỗi lần để không vùng nào bị bỏ đói.
        const size_t start = turn_++ % lanes_.size();
        auto it = lanes_.begin();
        std::advance(it, static_cast<std::ptrdiff_t>(start));
        for (size_t n = 0; n < lanes_.size(); ++n, ++it) {
            if (it == lanes_.end()) it = lanes_.begin();
            Lane& lane = it->second;
            if (lane.running) continue;
            auto* q = !lane.fast.empty() ? &lane.fast : (pass == 1 && !lane.slow.empty() ? &lane.slow : nullptr);
            if (!q) continue;
            domain = it->first;
            req = std::move(q->front());
            q->pop_front();
            lane.running = true;
            return true;
        }
    }
    return false;
}

void IconCache::LoaderLoop() {
    win32::ComScope com;   // Shell icon API cần STA
    std::unique_lock lock(mutex_);
    for (;;) {
        if (stop_) return;
        std::string domain;
        Request req;
        if (!Take(domain, req)) {
            ++idle_;
            cv_.wait(lock);
            --idle_;
            continue;
        }
        lock.unlock();
        Result result = Load(req);
        std::weak_ptr<int> weak = alive_;
        host_.PostToUI([this, weak, key = std::move(req.key), result = std::move(result)]() mutable {
            if (weak.expired()) return;
            OnLoaded(key, std::move(result));
        });
        lock.lock();
        if (auto it = lanes_.find(domain); it != lanes_.end()) {
            it->second.running = false;
            if (it->second.fast.empty() && it->second.slow.empty()) lanes_.erase(it);
        }
        cv_.notify_all();   // vùng này vừa rảnh
    }
}

void IconCache::OnLoaded(const std::string& key, Result result) {
    if (!requested_.erase(key)) return;   // đã Clear() (đổi DPI) trong lúc tải
    Slot& slot = slots_[key];
    slot.loadedAt = GetTickCount64();
    if (key.rfind("o:", 0) == 0) {
        slot.overlay = result.overlay;
        slot.failed = false;
    } else {
        slot.failed = !result.bitmap.has_value();
        slot.cpu = std::move(result.bitmap);
        slot.gpu.Reset();
    }
    host_.RequestRender();
}
