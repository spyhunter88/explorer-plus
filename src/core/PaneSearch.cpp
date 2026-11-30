#include "PaneSearch.h"

#include <algorithm>
#include <chrono>
#include <mutex>

#include "QuickMatch.h"
#include "util/CancellationToken.h"

Utf8 FileExtensionKey(std::string_view name) {
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 == name.size()) return {};
    std::string ext(name.substr(dot + 1));
    FoldCaseUtf8(ext);
    return ext;
}

bool MatchesTypeFilter(const SearchHit& hit, const SearchTypeFilter& filter) {
    switch (filter.kind) {
    case SearchTypeFilter::Kind::All: return true;
    case SearchTypeFilter::Kind::Folders: return IsFolderHit(hit);
    case SearchTypeFilter::Kind::Extension:
        return !IsFolderHit(hit) && FileExtensionKey(hit.path.FileName()) == filter.extension;
    }
    return true;
}

// Trạng thái chung giữa UI thread và luồng của MỘT lần tìm. Mọi trường (trừ cancel) đọc / ghi dưới `mutex`.
struct PaneSearch::Shared {
    std::mutex             mutex;
    std::vector<SearchHit> pending;
    SearchProgress         progress;
    bool                   finished = false;
    bool                   posted = false;   // đã có task Drain đang chờ trên UI thread
    SearchEnd              end = SearchEnd::Completed;
    CancellationSource     cancel;
};

PaneSearch::PaneSearch(IAppHost& host, FsFactory fs, KeyFn key)
    : host_(host), fs_(std::move(fs)), key_(std::move(key)) {}

PaneSearch::~PaneSearch() {
    life_.reset();
    Shutdown();
}

void PaneSearch::Cancel() {
    if (current_) current_->cancel.Cancel();
    current_.reset();
    running_ = false;
}

void PaneSearch::Clear() {
    Cancel();
    ReapWorkers(false);
    active_ = false;
    end_ = SearchEnd::Completed;
    params_ = Params{};
    progress_ = SearchProgress{};
    hits_.clear();
    order_.clear();
    folders_ = 0;
    extensions_.clear();
    filter_ = SearchTypeFilter::All();
}

void PaneSearch::Shutdown() {
    Cancel();
    ReapWorkers(true);
}

void PaneSearch::Start(Params params) {
    const Utf8 queryKey = key_ ? key_(params.query) : params.query;
    if (LongestQueryToken(queryKey).empty()) {
        Clear();
        return;
    }
    Cancel();
    ReapWorkers(false);
    params_ = std::move(params);
    if (params_.roots.empty()) params_.roots = {params_.root};
    active_ = true;
    running_ = true;
    end_ = SearchEnd::Completed;
    progress_ = SearchProgress{};
    hits_.clear();
    order_.clear();
    folders_ = 0;
    extensions_.clear();

    SearchOptions options;
    options.roots = params_.roots;
    options.maxDepth = params_.maxDepth;
    options.includeHidden = params_.includeHidden;
    options.includeFolders = true;
    options.descendPackages = params_.descendPackages;
    options.maxResults = params_.maxResults;
    options.nameFilter = [key = key_, queryKey](std::string_view name) {
        return QuickMatchScore(key ? key(name) : Utf8(name), queryKey).has_value();
    };

    auto shared = std::make_shared<Shared>();
    current_ = shared;
    std::shared_ptr<IFileSystem> fs = fs_ ? fs_() : nullptr;
    if (!fs) {
        running_ = false;
        return;
    }
    // Báo UI thread (gọi dưới shared->mutex): mỗi lúc chỉ một task Drain đang chờ.
    IAppHost* host = &host_;
    std::weak_ptr<int> life = life_;
    auto notify = [host, life, self = this, shared] {
        if (shared->posted) return;
        shared->posted = true;
        host->PostToUI([life, self, shared] {
            if (life.lock()) self->Drain(shared);
        });
    };
    const int delayMs = params_.delayMs;
    std::thread thread([shared, fs = std::move(fs), options = std::move(options), notify, delayMs] {
        const CancellationToken cancel = shared->cancel.Token();
        // Chờ gõ xong: lần tìm bị thay thế trong lúc chờ thì không chạm tới đĩa.
        for (int waited = 0; waited < delayMs && !cancel.IsCancelled(); waited += 10)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        SearchEnd end = SearchEnd::Cancelled;
        if (!cancel.IsCancelled()) {
            end = RunFileSearch(*fs, options, cancel, [&](std::vector<SearchHit>&& hits, const SearchProgress& p) {
                std::lock_guard lock(shared->mutex);
                for (SearchHit& h : hits) shared->pending.push_back(std::move(h));
                shared->progress = p;
                notify();
            });
        }
        std::lock_guard lock(shared->mutex);
        shared->finished = true;
        shared->end = end;
        notify();
    });
    workers_.push_back(Worker{shared, std::move(thread)});
}

void PaneSearch::Drain(const std::shared_ptr<Shared>& shared) {
    std::vector<SearchHit> hits;
    bool finished = false;
    SearchEnd end = SearchEnd::Completed;
    SearchProgress progress;
    {
        std::lock_guard lock(shared->mutex);
        shared->posted = false;
        hits.swap(shared->pending);
        finished = shared->finished;
        end = shared->end;
        progress = shared->progress;
    }
    if (finished) ReapWorkers(false);
    if (shared != current_) return;   // lần tìm đã bị thay
    for (SearchHit& h : hits) Append(std::move(h));
    progress_ = progress;
    if (finished) {
        running_ = false;
        end_ = end;
        progress_.current = Path();
    }
    if (onChanged_) onChanged_();
}

void PaneSearch::Append(SearchHit&& hit) {
    if (IsFolderHit(hit)) ++folders_;
    else ++extensions_[FileExtensionKey(hit.path.FileName())];
    if (MatchesTypeFilter(hit, filter_)) order_.push_back(static_cast<uint32_t>(hits_.size()));
    hits_.push_back(std::move(hit));
}

void PaneSearch::RebuildOrder() {
    order_.clear();
    for (size_t i = 0; i < hits_.size(); ++i)
        if (MatchesTypeFilter(hits_[i], filter_)) order_.push_back(static_cast<uint32_t>(i));
}

void PaneSearch::Remove(const Path& path) {
    const auto it = std::find_if(hits_.begin(), hits_.end(), [&](const SearchHit& h) { return h.path == path; });
    if (it == hits_.end()) return;
    if (IsFolderHit(*it)) {
        --folders_;
    } else if (auto e = extensions_.find(FileExtensionKey(it->path.FileName())); e != extensions_.end()) {
        if (--e->second == 0) extensions_.erase(e);
    }
    hits_.erase(it);
    RebuildOrder();
}

void PaneSearch::SetTypeFilter(SearchTypeFilter filter) {
    if (filter == filter_) return;
    filter_ = std::move(filter);
    RebuildOrder();
}

std::vector<ExtensionCount> PaneSearch::Extensions() const {
    std::vector<ExtensionCount> out;
    out.reserve(extensions_.size());
    for (const auto& [ext, count] : extensions_) out.push_back({ext, count});
    std::stable_sort(out.begin(), out.end(), [](const ExtensionCount& a, const ExtensionCount& b) {
        return a.count > b.count;   // std::map đã xếp theo tên
    });
    return out;
}

void PaneSearch::ReapWorkers(bool all) {
    for (auto it = workers_.begin(); it != workers_.end();) {
        bool done = all;
        if (!done) {
            std::lock_guard lock(it->shared->mutex);
            done = it->shared->finished;
        }
        if (done) {
            if (it->thread.joinable()) it->thread.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
}
