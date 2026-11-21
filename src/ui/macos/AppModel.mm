#include "AppModel.h"

#import <Foundation/Foundation.h>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <thread>

#include "Format.h"
#include "RecentFilter.h"
#include "UiTypes.h"
#include "macos/MacUtil.h"
#include "persist/KeyValue.h"

NSNotificationName const kEPModelChangedNotification = @"EPModelChangedNotification";

namespace {

// Khoá liên tiến trình cho một file cấu hình: flock trên "<file>.lock", chờ tối đa 2 giây — một tiến trình
// treo khi đang giữ khoá không được chặn mọi cửa sổ khác mãi mãi.
class FileLock {
public:
    explicit FileLock(const Path& file) {
        fd_ = open((file.Str() + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd_ < 0) return;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ~FileLock() {
        if (fd_ >= 0) {
            flock(fd_, LOCK_UN);
            close(fd_);
        }
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

private:
    int fd_ = -1;
};

PathKeyFn KeyFn() {
    return [](const Path& p) { return macos::PathKeyOf(p); };
}

} // namespace

AppModel& AppModel::Get() {
    static AppModel* model = new AppModel();   // không bao giờ huỷ: luồng watcher / icon có thể còn chạy lúc thoát
    return *model;
}

void AppModel::Load() {
    dataDir_ = env.UserDataDirectory();
    if (!dataDir_.Empty()) (void)fs.MakeDirectory(dataDir_);   // đã tồn tại cũng được

    std::string text;
    if (macos::ReadWholeFile(File("settings.txt"), text)) {
        shared_ = ParseSharedSettings(text);
    } else if (!dataDir_.Empty()) {
        (void)macos::WriteFileAtomic(File("settings.txt"), SerializeSharedSettings(shared_));
    }
    if (macos::ReadWholeFile(File("folders.txt"), text)) folderPrefs_ = ParseFolderPrefs(text, KeyFn());
    if (macos::ReadWholeFile(File("workspaces.txt"), text)) workspaces_ = ParseWorkspaces(text);

    tags_ = macos::StandardTags();
    if (macos::ReadWholeFile(File("tags.txt"), text)) {
        ForEachKeyValue(text, [&](std::string_view key, const std::string& value) {
            if (key != "tag") return;
            const size_t comma = value.find(',');
            if (comma == std::string::npos) return;
            macos::FinderTag t;
            t.color = std::clamp(std::atoi(value.substr(0, comma).c_str()), 0, 7);
            t.name = value.substr(comma + 1);
            if (t.name.empty()) return;
            if (std::none_of(tags_.begin(), tags_.end(), [&](const macos::FinderTag& x) { return x.name == t.name; }))
                tags_.push_back(std::move(t));
        });
    }
    ReloadPlaces();
}

// ---------------------------------------------------------------------------
// settings.txt
// ---------------------------------------------------------------------------

void AppModel::EditShared(const std::function<void(SharedSettings&)>& edit) {
    if (dataDir_.Empty()) {
        edit(shared_);
    } else {
        const Path file = File("settings.txt");
        FileLock lock(file);
        SharedSettings s = shared_;
        std::string text;
        if (macos::ReadWholeFile(file, text)) s = ParseSharedSettings(text);   // bản mới nhất trên đĩa
        edit(s);
        (void)macos::WriteFileAtomic(file, SerializeSharedSettings(s));
        shared_ = std::move(s);
    }
    ApplyRecentFilter();
    NotifyChanged();
}

// ---------------------------------------------------------------------------
// folders.txt
// ---------------------------------------------------------------------------

SortSpec AppModel::SortForFolder(const Path& dir) {
    if (dir.Empty() || macos::IsVirtual(dir)) return SortSpec{};
    const Utf8 key = macos::PathKeyOf(dir);
    folderPrefs_.NoteOpens(dir, key);
    auto& delta = folderOpens_[key];
    delta.first = dir;
    if (delta.second < 0xFFFFFFFFu) ++delta.second;
    return folderPrefs_.SortFor(key).value_or(SortSpec{});
}

void AppModel::StoreFolderSort(const Path& dir, const SortSpec& sort) {
    if (dir.Empty() || macos::IsVirtual(dir)) return;
    const Utf8 key = macos::PathKeyOf(dir);
    folderPrefs_.SetSort(dir, key, sort);
    if (dataDir_.Empty()) return;
    auto opens = std::move(folderOpens_);
    folderOpens_.clear();
    std::vector<Utf8> keep;
    for (const KnownPlace& p : places_) keep.push_back(macos::PathKeyOf(p.path));
    for (const Path& p : shared_.pinned) keep.push_back(macos::PathKeyOf(p));
    const Path file = File("folders.txt");
    FileLock lock(file);
    std::string text;
    FolderPrefs prefs = macos::ReadWholeFile(file, text) ? ParseFolderPrefs(text, KeyFn()) : FolderPrefs{};
    for (const auto& [k, entry] : opens) prefs.NoteOpens(entry.first, k, entry.second);
    prefs.SetSort(dir, key, sort);
    prefs.Prune(keep);
    (void)macos::WriteFileAtomic(file, SerializeFolderPrefs(prefs));
    folderPrefs_ = std::move(prefs);
}

void AppModel::FlushFolderPrefs() {
    if (folderOpens_.empty() || dataDir_.Empty()) return;
    auto opens = std::move(folderOpens_);
    folderOpens_.clear();
    std::vector<Utf8> keep;
    for (const KnownPlace& p : places_) keep.push_back(macos::PathKeyOf(p.path));
    for (const Path& p : shared_.pinned) keep.push_back(macos::PathKeyOf(p));
    const Path file = File("folders.txt");
    FileLock lock(file);
    std::string text;
    FolderPrefs prefs = macos::ReadWholeFile(file, text) ? ParseFolderPrefs(text, KeyFn()) : FolderPrefs{};
    for (const auto& [k, entry] : opens) prefs.NoteOpens(entry.first, k, entry.second);
    prefs.Prune(keep);
    (void)macos::WriteFileAtomic(file, SerializeFolderPrefs(prefs));
    folderPrefs_ = std::move(prefs);
}

// ---------------------------------------------------------------------------
// workspaces.txt / session.txt
// ---------------------------------------------------------------------------

void AppModel::EditWorkspaces(const std::function<void(WorkspaceStore&)>& edit) {
    if (dataDir_.Empty()) {
        edit(workspaces_);
    } else {
        const Path file = File("workspaces.txt");
        FileLock lock(file);
        std::string text;
        WorkspaceStore store = macos::ReadWholeFile(file, text) ? ParseWorkspaces(text) : workspaces_;
        edit(store);
        (void)macos::WriteFileAtomic(file, SerializeWorkspaces(store));
        workspaces_ = std::move(store);
    }
    NotifyChanged();
}

Session AppModel::LoadSession() const {
    std::string text;
    if (dataDir_.Empty() || !macos::ReadWholeFile(File("session.txt"), text)) return {};
    return ParseSession(text);
}

void AppModel::SaveSession(const Session& s) {
    if (dataDir_.Empty()) return;
    FlushFolderPrefs();
    (void)macos::WriteFileAtomic(File("session.txt"), SerializeSession(s));
}

// ---------------------------------------------------------------------------
// Sidebar
// ---------------------------------------------------------------------------

const DriveInfo* AppModel::DriveFor(const Path& root) const {
    const Utf8 key = macos::PathKeyOf(root);
    for (const DriveInfo& d : drives_)
        if (macos::PathKeyOf(d.root) == key) return &d;
    return nullptr;
}

const DriveInfo* AppModel::VolumeContaining(const Path& path) const {
    const Utf8 key = macos::PathKeyOf(path);
    const DriveInfo* best = nullptr;
    size_t bestLen = 0;
    for (const DriveInfo& d : drives_) {
        const Utf8 root = macos::PathKeyOf(d.root);
        if ((root == key || IsUnderKey(key, root)) && root.size() >= bestLen) {
            best = &d;
            bestLen = root.size();
        }
    }
    return best;
}

void AppModel::ReloadPlaces() {
    if (loadingPlaces_) return;
    loadingPlaces_ = true;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        auto places = std::make_shared<std::vector<KnownPlace>>(env.KnownPlaces());
        auto drives = std::make_shared<std::vector<DriveInfo>>(env.Drives());
        auto recent = std::make_shared<std::vector<KnownPlace>>(env.RecentItems(200));
        dispatch_async(dispatch_get_main_queue(), ^{
            places_ = std::move(*places);
            drives_ = std::move(*drives);
            recentAll_ = std::move(*recent);
            loadingPlaces_ = false;
            ApplyRecentFilter();
            NotifyChanged();
        });
    });
}

void AppModel::ApplyRecentFilter() {
    RecentRules rules;
    rules.show = static_cast<RecentShow>(std::clamp(shared_.recentShow, 0, 2));
    rules.maxCount = static_cast<size_t>(std::clamp(shared_.recentCount, 1, kRecentCountMax));
    rules.ignoreTypes = shared_.recentIgnoreTypes;
    rules.hidden = shared_.recentHidden;
    for (const Utf8& p : shared_.recentIgnorePaths) {
        const Path parsed = ParseUserPath(p);   // ~/... và $HOME/...
        if (!parsed.Empty()) rules.ignorePaths.push_back(parsed);
    }
    recent_ = FilterRecent(recentAll_, rules, fs);
}

void AppModel::HideRecent(const Path& path) {
    EditShared([&](SharedSettings& s) {
        auto& h = s.recentHidden;
        if (std::none_of(h.begin(), h.end(), [&](const Path& x) { return x == path; })) h.push_back(path);
        if (h.size() > 500) h.erase(h.begin());
    });
}

// ---------------------------------------------------------------------------
// Tag
// ---------------------------------------------------------------------------

int AppModel::ColorForTag(const Utf8& name) const {
    for (const auto& t : tags_)
        if (t.name == name) return t.color;
    return 0;
}

void AppModel::RememberTag(const macos::FinderTag& tag) {
    if (tag.name.empty()) return;
    for (auto& t : tags_) {
        if (t.name != tag.name) continue;
        if (t.color == 0 && tag.color != 0) {
            t.color = tag.color;
            SaveTags();
            NotifyChanged();
        }
        return;
    }
    tags_.push_back(tag);
    SaveTags();
    NotifyChanged();
}

void AppModel::ForgetTag(const Utf8& name) {
    const auto standard = macos::StandardTags();
    if (std::any_of(standard.begin(), standard.end(), [&](const macos::FinderTag& t) { return t.name == name; })) return;
    tags_.erase(std::remove_if(tags_.begin(), tags_.end(), [&](const macos::FinderTag& t) { return t.name == name; }),
                tags_.end());
    SaveTags();
    NotifyChanged();
}

void AppModel::SaveTags() {
    if (dataDir_.Empty()) return;
    const auto standard = macos::StandardTags();
    std::string out;
    for (const auto& t : tags_) {
        if (std::any_of(standard.begin(), standard.end(), [&](const macos::FinderTag& s) { return s.name == t.name; }))
            continue;
        out += "tag=" + std::to_string(t.color) + "," + t.name + "\n";
    }
    (void)macos::WriteFileAtomic(File("tags.txt"), out);
}

void AppModel::NotifyChanged() {
    if (notifyPending_) return;
    notifyPending_ = true;
    dispatch_async(dispatch_get_main_queue(), ^{
        notifyPending_ = false;
        [[NSNotificationCenter defaultCenter] postNotificationName:kEPModelChangedNotification object:nil];
    });
}
