#include "macos/MacEnvironment.h"

#import <Foundation/Foundation.h>

#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>

#include "macos/MacSpotlight.h"
#include "macos/MacUtil.h"

namespace {

Path FromNS(NSString* p) {
    if (!p) return {};
    @try {
        return Path(p.fileSystemRepresentation);
    } @catch (NSException*) {
        return {};
    }
}

Utf8 Utf8Of(NSString* s) {
    const char* c = s.UTF8String;
    return c ? Utf8(c) : Utf8();
}

NSString* SearchPath(NSSearchPathDirectory which) {
    NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(which, NSUserDomainMask, YES);
    return dirs.count ? dirs.firstObject : nil;
}

bool IsDirectory(NSString* p) {
    BOOL dir = NO;
    return [[NSFileManager defaultManager] fileExistsAtPath:p isDirectory:&dir] && dir;
}

} // namespace

Path MacEnvironment::UserDataDirectory() const {
    if (const char* env = std::getenv("EXPLORERPLUS_DATA_DIR"); env && *env) return Path(env);
    @autoreleasepool {
        NSString* base = SearchPath(NSApplicationSupportDirectory);
        if (!base) return {};
        return FromNS([base stringByAppendingPathComponent:@"ExplorerPlus"]);
    }
}

Path MacEnvironment::HomeDirectory() const {
    @autoreleasepool {
        return FromNS(NSHomeDirectory());
    }
}

std::vector<KnownPlace> MacEnvironment::KnownPlaces() const {
    std::vector<KnownPlace> out;
    @autoreleasepool {
        NSFileManager* fm = [NSFileManager defaultManager];
        auto add = [&](NSString* path, NSString* name) {
            if (!path || !IsDirectory(path)) return;
            KnownPlace k;
            k.name = Utf8Of(name ? name : [fm displayNameAtPath:path]);
            k.path = FromNS(path);
            k.directory = true;
            if (!k.path.Empty()) out.push_back(std::move(k));
        };
        add(NSHomeDirectory(), nil);
        add(SearchPath(NSDesktopDirectory), nil);
        add(SearchPath(NSDocumentDirectory), nil);
        add(SearchPath(NSDownloadsDirectory), nil);
        add(@"/Applications", nil);
        add(SearchPath(NSPicturesDirectory), nil);
        add(SearchPath(NSMusicDirectory), nil);
        add(SearchPath(NSMoviesDirectory), nil);
        add([NSHomeDirectory() stringByAppendingPathComponent:@"Library/Mobile Documents/com~apple~CloudDocs"],
            @"iCloud Drive");
    }
    return out;
}

std::vector<DriveInfo> MacEnvironment::Drives() const { return macos::MountedVolumes(); }

namespace macos {

std::vector<DriveInfo> MountedVolumes() {
    std::vector<DriveInfo> out;
    @autoreleasepool {
        NSArray<NSURLResourceKey>* keys = @[
            NSURLVolumeLocalizedNameKey, NSURLVolumeTotalCapacityKey, NSURLVolumeAvailableCapacityKey,
            NSURLVolumeIsInternalKey, NSURLVolumeIsRemovableKey, NSURLVolumeIsEjectableKey, NSURLVolumeIsLocalKey,
            NSURLVolumeIsBrowsableKey, NSURLVolumeIsRootFileSystemKey
        ];
        NSArray<NSURL*>* urls =
            [[NSFileManager defaultManager] mountedVolumeURLsIncludingResourceValuesForKeys:keys
                                                                                    options:NSVolumeEnumerationSkipHiddenVolumes];
        for (NSURL* url in urls) {
            NSDictionary<NSURLResourceKey, id>* v = [url resourceValuesForKeys:keys error:nil];
            if (!v) continue;
            NSNumber* browsable = v[NSURLVolumeIsBrowsableKey];
            if (browsable && !browsable.boolValue) continue;

            DriveInfo d;
            d.root = FromNS(url.path);
            if (d.root.Empty()) continue;
            NSString* name = v[NSURLVolumeLocalizedNameKey];
            d.displayName = Utf8Of(name ? name : url.lastPathComponent);
            const bool local = [v[NSURLVolumeIsLocalKey] boolValue];
            const bool internal = [v[NSURLVolumeIsInternalKey] boolValue];
            const bool removable = [v[NSURLVolumeIsRemovableKey] boolValue];
            const bool ejectable = [v[NSURLVolumeIsEjectableKey] boolValue];
            if (!local) d.kind = VolumeKind::Network;
            else if (internal) d.kind = VolumeKind::Ssd;   // máy Mac Apple Silicon: ổ trong luôn là SSD
            else if (removable || ejectable) d.kind = VolumeKind::Removable;
            else d.kind = VolumeKind::Unknown;
            d.usb = local && !internal && (removable || ejectable) && ![v[NSURLVolumeIsRootFileSystemKey] boolValue];
            d.totalBytes = [v[NSURLVolumeTotalCapacityKey] unsignedLongLongValue];
            d.freeBytes = [v[NSURLVolumeAvailableCapacityKey] unsignedLongLongValue];
            if (local) {
                // Như Finder: tính cả dung lượng "có thể giải phóng" (purgeable) là còn trống.
                NSDictionary* important = [url resourceValuesForKeys:@[ NSURLVolumeAvailableCapacityForImportantUsageKey ]
                                                               error:nil];
                if (NSNumber* n = important[NSURLVolumeAvailableCapacityForImportantUsageKey]; n && n.longLongValue > 0)
                    d.freeBytes = static_cast<uint64_t>(n.longLongValue);
            }
            d.ready = true;
            out.push_back(std::move(d));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const DriveInfo& a, const DriveInfo& b) {
        return a.root.Str() == "/" && b.root.Str() != "/";
    });
    return out;
}

} // namespace macos

std::vector<KnownPlace> MacEnvironment::RecentItems(size_t maxCount) const {
    std::vector<KnownPlace> out;
    if (maxCount == 0) return out;
    auto hits = macos::SpotlightQuery("kMDItemLastUsedDate >= $time.today(-30)", true, 3000, CancellationToken{});
    std::sort(hits.begin(), hits.end(),
              [](const macos::SpotlightHit& a, const macos::SpotlightHit& b) { return a.lastUsed > b.lastUsed; });
    const Utf8 home = HomeDirectory().Str();
    const Utf8 library = home + "/Library/";
    for (const auto& h : hits) {
        if (out.size() >= maxCount) break;
        const Utf8& p = h.path.Str();
        if (p.compare(0, library.size(), library) == 0) continue;   // dữ liệu của ứng dụng
        if (p.find("/.") != Utf8::npos) continue;                    // nằm trong thư mục ẩn
        const std::string_view name = h.path.FileName();
        if (macos::IsPackageName(name) && name.size() > 4 &&
            (name.substr(name.size() - 4) == ".app" || name.substr(name.size() - 4) == ".APP"))
            continue;   // ứng dụng vừa mở: không phải "tài liệu gần đây"
        struct stat st;
        if (lstat(p.c_str(), &st) != 0) continue;
        KnownPlace k;
        k.path = h.path;
        k.name = Utf8(name);
        k.directory = S_ISDIR(st.st_mode) && !macos::IsPackageName(name);
        out.push_back(std::move(k));
    }
    return out;
}
