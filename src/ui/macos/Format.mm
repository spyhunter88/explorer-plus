#include "Format.h"

#import <Foundation/Foundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <cctype>
#include <cstdlib>

#include "AppModel.h"
#include "macos/MacUtil.h"

NSString* NS(std::string_view s) {
    NSString* out = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
    if (!out) out = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSISOLatin1StringEncoding];
    return out ? out : @"";
}

Utf8 U8(NSString* s) {
    if (!s) return {};
    const char* c = s.UTF8String;
    return c ? Utf8(c) : Utf8();
}

NSURL* URLFor(const Path& path) {
    if (path.Empty() || macos::IsVirtual(path)) return nil;
    return [NSURL fileURLWithFileSystemRepresentation:path.Str().c_str() isDirectory:NO relativeToURL:nil];
}

Path PathFromURL(NSURL* url) {
    if (!url) return {};
    if (url.isFileReferenceURL) url = url.filePathURL;
    if (!url.isFileURL) return {};
    const char* p = url.fileSystemRepresentation;
    if (!p) return {};
    std::string s(p);
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return Path(std::move(s));
}

std::vector<Path> PathsFromURLs(NSArray<NSURL*>* urls) {
    std::vector<Path> out;
    for (NSURL* u in urls) {
        Path p = PathFromURL(u);
        if (!p.Empty()) out.push_back(std::move(p));
    }
    return out;
}

NSArray<NSURL*>* URLsFor(const std::vector<Path>& paths) {
    NSMutableArray<NSURL*>* out = [NSMutableArray arrayWithCapacity:paths.size()];
    for (const Path& p : paths)
        if (NSURL* u = URLFor(p)) [out addObject:u];
    return out;
}

NSString* FormatSize(uint64_t bytes) {
    return [NSByteCountFormatter stringFromByteCount:static_cast<long long>(bytes)
                                          countStyle:NSByteCountFormatterCountStyleFile];
}

NSDate* DateFrom100ns(int64_t t) {
    return [NSDate dateWithTimeIntervalSince1970:static_cast<double>(t) / 1e7];
}

NSString* FormatTime(int64_t unix100ns) {
    if (unix100ns <= 0) return @"";
    static NSDateFormatter* formatter = [] {
        NSDateFormatter* f = [[NSDateFormatter alloc] init];
        f.dateStyle = NSDateFormatterMediumStyle;
        f.timeStyle = NSDateFormatterShortStyle;
        f.doesRelativeDateFormatting = YES;   // "Today at 14:05", như Finder
        return f;
    }();
    return [formatter stringFromDate:DateFrom100ns(unix100ns)];
}

NSString* DisplayPath(const Path& path) {
    if (macos::IsComputer(path)) return @"Computer";
    if (macos::IsTagPath(path)) return [NSString stringWithFormat:@"Tag: %@", NS(macos::TagOfPath(path))];
    return NS(path.Str());
}

NSString* TabTitle(const Path& path) {
    if (path.Empty()) return @"…";
    if (macos::IsComputer(path)) return @"Computer";
    if (macos::IsTagPath(path)) return NS(macos::TagOfPath(path));
    if (const DriveInfo* d = AppModel::Get().DriveFor(path)) return NS(d->displayName);
    if (path.IsRoot()) return @"Macintosh HD";
    const std::string_view name = path.FileName();
    return name.empty() ? NS(path.Str()) : NS(name);
}

NSString* ErrorText(const FsError& e) {
    NSString* what = @"Unknown error";
    switch (e.code) {
    case FsErrorCode::NotFound: what = @"Not found"; break;
    case FsErrorCode::AccessDenied: what = @"Access denied"; break;
    case FsErrorCode::InUse: what = @"The item is in use"; break;
    case FsErrorCode::AlreadyExists: what = @"Already exists"; break;
    case FsErrorCode::DiskFull: what = @"The disk is full"; break;
    case FsErrorCode::PathTooLong: what = @"The path is too long"; break;
    case FsErrorCode::InvalidName: what = @"Invalid name or path"; break;
    case FsErrorCode::NotSupported: what = @"Operation not supported"; break;
    case FsErrorCode::NetworkUnavailable: what = @"Network unavailable"; break;
    case FsErrorCode::Cancelled: what = @"Cancelled"; break;
    case FsErrorCode::Unknown: break;
    }
    if (e.code == FsErrorCode::AccessDenied && e.nativeCode == 1 /* EPERM */)
        what = @"Access denied (macOS privacy protection — allow ExplorerPlus in System Settings › Privacy & Security "
               @"› Files and Folders or Full Disk Access)";
    if (!e.nativeMessage.empty()) return [NSString stringWithFormat:@"%@ (%@)", what, NS(e.nativeMessage)];
    return what;
}

NSString* CountText(size_t n, NSString* noun) {
    return [NSString stringWithFormat:@"%zu %@%@", n, noun, n == 1 ? @"" : @"s"];
}

NSString* JobTitleText(JobType type, const std::vector<Path>& sources, const Path& target) {
    NSString* what = sources.size() == 1 ? [NSString stringWithFormat:@"“%@”", TabTitle(sources[0])]
                                         : CountText(sources.size(), @"item");
    NSString* from = @"";
    if (!sources.empty())
        if (auto parent = sources[0].Parent()) from = TabTitle(*parent);
    switch (type) {
    case JobType::Copy: return [NSString stringWithFormat:@"Copying %@ from %@ to %@", what, from, TabTitle(target)];
    case JobType::Move: return [NSString stringWithFormat:@"Moving %@ from %@ to %@", what, from, TabTitle(target)];
    case JobType::Trash: return [NSString stringWithFormat:@"Moving %@ from %@ to the Trash", what, from];
    case JobType::Delete: return [NSString stringWithFormat:@"Permanently deleting %@ from %@", what, from];
    case JobType::Rename: return [NSString stringWithFormat:@"Renaming %@ in %@", what, from];
    case JobType::Restore: return [NSString stringWithFormat:@"Restoring %@ from the Trash", what];
    }
    return what;
}

NSString* JobSummary(const JobProgress& j) {
    NSString* type = @"";
    switch (j.type) {
    case JobType::Copy: type = @"Copy"; break;
    case JobType::Move: type = @"Move"; break;
    case JobType::Trash: type = @"Trash"; break;
    case JobType::Delete: type = @"Permanent delete"; break;
    case JobType::Rename: type = @"Rename"; break;
    case JobType::Restore: type = @"Restore"; break;
    }
    NSMutableString* s = [NSMutableString stringWithString:type];
    switch (j.state) {
    case JobState::Queued: [s appendString:@" · queued"]; return s;
    case JobState::Scanning: [s appendFormat:@" · counting files… %llu", (unsigned long long)j.filesTotal]; return s;
    case JobState::Paused: [s appendString:@" · paused"]; break;
    case JobState::WaitingForUser: [s appendString:@" · waiting for you"]; break;
    case JobState::Completed:
        [s appendFormat:@" · done, %@", CountText(j.filesDone, @"item")];
        if (j.filesSkipped) [s appendFormat:@", %llu skipped", (unsigned long long)j.filesSkipped];
        return s;
    case JobState::Failed:
        [s appendFormat:@" · %@ failed", CountText(j.filesFailed, @"item")];
        if (j.lastError) [s appendFormat:@": %@", ErrorText(*j.lastError)];
        return s;
    case JobState::Cancelled: [s appendString:@" · cancelled"]; return s;
    case JobState::Running: break;
    }
    [s appendFormat:@" · %llu/%llu items", (unsigned long long)j.filesDone, (unsigned long long)j.filesTotal];
    if (j.bytesTotal > 0) [s appendFormat:@" · %@ / %@", FormatSize(j.bytesDone), FormatSize(j.bytesTotal)];
    if (j.bytesPerSecond > 0) [s appendFormat:@" · %@/s", FormatSize(static_cast<uint64_t>(j.bytesPerSecond))];
    if (j.bytesPerSecond > 0 && j.bytesTotal > j.bytesDone) {
        const uint64_t secs = static_cast<uint64_t>((j.bytesTotal - j.bytesDone) / j.bytesPerSecond);
        if (secs >= 60) [s appendFormat:@" · about %llu min left", (unsigned long long)(secs / 60 + 1)];
        else [s appendFormat:@" · %llu s left", (unsigned long long)secs];
    }
    if (!j.currentFile.empty()) [s appendFormat:@" · %@", TabTitle(Path(j.currentFile))];
    return s;
}

NSString* DisplayName(std::string_view name, bool isDirectory, bool showExtensions) {
    if (!showExtensions && !isDirectory) {
        const size_t dot = name.rfind('.');
        if (dot != std::string_view::npos && dot > 0) name = name.substr(0, dot);
    }
    return NS(name);
}

NSString* KindText(std::string_view name, uint16_t flags) {
    if (flags & EntryFlag_Symlink) return (flags & EntryFlag_Directory) ? @"Alias (folder)" : @"Alias";
    if (flags & EntryFlag_Directory) return @"Folder";
    const size_t dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0) return @"Document";
    static NSMutableDictionary<NSString*, NSString*>* cache = [NSMutableDictionary dictionary];
    NSString* ext = NS(name.substr(dot + 1)).lowercaseString;
    if (NSString* hit = cache[ext]) return hit;
    UTType* type = [UTType typeWithFilenameExtension:ext];
    NSString* kind = type.localizedDescription;
    if (!kind.length || type.dynamic) kind = [NSString stringWithFormat:@"%@ file", ext.uppercaseString];
    cache[ext] = kind;
    return kind;
}

Path ParseUserPath(std::string_view text) {
    std::string t(text);
    while (!t.empty() && (t.back() == ' ' || t.back() == '"' || t.back() == '\'' || t.back() == '\n')) t.pop_back();
    size_t start = 0;
    while (start < t.size() && (t[start] == ' ' || t[start] == '"' || t[start] == '\'')) ++start;
    t = t.substr(start);
    if (t.empty()) return {};
    if (t == "Computer" || t == "computer") return macos::ComputerPath();
    if (t.compare(0, macos::kVirtualPrefix.size(), macos::kVirtualPrefix) == 0) return Path(t);
    @autoreleasepool {
        NSString* s = NS(t);
        if ([s hasPrefix:@"file://"]) return PathFromURL([NSURL URLWithString:s]);
        // $HOME, ${HOME}
        NSMutableString* expanded = [NSMutableString string];
        for (NSUInteger i = 0; i < s.length;) {
            const unichar c = [s characterAtIndex:i];
            if (c != '$') {
                [expanded appendFormat:@"%C", c];
                ++i;
                continue;
            }
            NSUInteger j = i + 1;
            const bool braces = j < s.length && [s characterAtIndex:j] == '{';
            if (braces) ++j;
            const NSUInteger nameStart = j;
            while (j < s.length) {
                const unichar d = [s characterAtIndex:j];
                if (!((d < 128 && isalnum(static_cast<int>(d))) || d == '_')) break;
                ++j;
            }
            NSString* var = [s substringWithRange:NSMakeRange(nameStart, j - nameStart)];
            if (braces && j < s.length && [s characterAtIndex:j] == '}') ++j;
            const char* value = var.length ? std::getenv(var.UTF8String) : nullptr;
            if (value) [expanded appendString:NS(value)];
            else [expanded appendString:[s substringWithRange:NSMakeRange(i, j - i)]];
            i = j;
        }
        NSString* path = expanded.stringByExpandingTildeInPath.stringByStandardizingPath;
        if (![path hasPrefix:@"/"]) return {};
        return Path(U8(path));
    }
}
