#include "macos/MacSpotlight.h"

#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>

namespace macos {

std::string SpotlightQuote(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

namespace {

std::vector<SpotlightHit> Run(const std::string& query, NSArray* scope, size_t maxCount,
                              const CancellationToken& cancel) {
    std::vector<SpotlightHit> hits;
    if (cancel.IsCancelled()) return hits;
    NSString* text = [NSString stringWithUTF8String:query.c_str()];
    if (!text) return hits;
    MDQueryRef q = MDQueryCreate(kCFAllocatorDefault, (__bridge CFStringRef)text, nullptr, nullptr);
    if (!q) return hits;
    MDQuerySetSearchScope(q, (__bridge CFArrayRef)scope, 0);
    if (maxCount > 0) MDQuerySetMaxCount(q, static_cast<CFIndex>(maxCount));
    if (MDQueryExecute(q, kMDQuerySynchronous)) {
        MDQueryDisableUpdates(q);
        const CFIndex count = MDQueryGetResultCount(q);
        hits.reserve(static_cast<size_t>(count));
        for (CFIndex i = 0; i < count; ++i) {
            if ((i & 63) == 0 && cancel.IsCancelled()) break;
            MDItemRef item = (MDItemRef)MDQueryGetResultAtIndex(q, i);
            if (!item) continue;
            CFStringRef path = (CFStringRef)MDItemCopyAttribute(item, kMDItemPath);
            if (!path) continue;
            SpotlightHit h;
            if (const char* c = [(__bridge NSString*)path fileSystemRepresentation]) h.path = Path(c);
            CFRelease(path);
            if (CFDateRef used = (CFDateRef)MDItemCopyAttribute(item, kMDItemLastUsedDate)) {
                h.lastUsed = CFDateGetAbsoluteTime(used);
                CFRelease(used);
            }
            if (!h.path.Empty()) hits.push_back(std::move(h));
        }
    }
    CFRelease(q);
    return hits;
}

} // namespace

std::vector<SpotlightHit> SpotlightQuery(const std::string& query, bool home, size_t maxCount,
                                         const CancellationToken& cancel) {
    @autoreleasepool {
        NSArray* scope = home ? @[ (__bridge id)kMDQueryScopeHome ] : @[ (__bridge id)kMDQueryScopeComputer ];
        return Run(query, scope, maxCount, cancel);
    }
}

std::vector<SpotlightHit> SpotlightQueryIn(const std::string& query, const std::vector<Path>& scopes, size_t maxCount,
                                           const CancellationToken& cancel) {
    @autoreleasepool {
        NSMutableArray* scope = [NSMutableArray array];
        for (const Path& p : scopes)
            if (NSString* s = [NSString stringWithUTF8String:p.Str().c_str()]) [scope addObject:s];
        if (scope.count == 0) [scope addObject:(__bridge id)kMDQueryScopeComputer];
        return Run(query, scope, maxCount, cancel);
    }
}

} // namespace macos
