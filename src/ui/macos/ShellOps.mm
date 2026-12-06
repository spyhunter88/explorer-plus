#import "ShellOps.h"

#include <fts.h>
#include <sys/stat.h>
#include <atomic>
#include <memory>

#include "AppModel.h"
#include "Archive.h"
#include "Format.h"
#include "macos/MacTags.h"
#include "macos/MacUtil.h"

namespace {

bool Exists(const Path& p) {
    struct stat st;
    return lstat(p.Str().c_str(), &st) == 0;
}

// "<stem><ext>", "<stem> 2<ext>", ... chưa có trong dir.
Path UniqueIn(const Path& dir, const std::string& stem, const std::string& ext) {
    Path p = dir.Join(stem + ext);
    for (int i = 2; Exists(p) && i < 10000; ++i) p = dir.Join(stem + " " + std::to_string(i) + ext);
    return p;
}

struct FolderTotals {
    uint64_t bytes = 0;      // tổng kích thước logic của file
    uint64_t onDisk = 0;     // dung lượng thực tế trên đĩa (st_blocks)
    uint64_t files = 0;
    uint64_t folders = 0;
    bool     complete = true;
};
// Duyệt cả cây (không đi theo symlink, không qua ổ khác). Chạy trên luồng nền; dừng khi `cancel` được bật.
FolderTotals MeasureFolder(const std::string& root, const std::atomic<bool>& cancel) {
    FolderTotals t;
    char* paths[] = {const_cast<char*>(root.c_str()), nullptr};
    FTS* fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR | FTS_XDEV, nullptr);
    if (!fts) {
        t.complete = false;
        return t;
    }
    while (FTSENT* e = fts_read(fts)) {
        if (cancel.load(std::memory_order_relaxed)) {
            t.complete = false;
            break;
        }
        switch (e->fts_info) {
        case FTS_D:
            if (e->fts_level > 0) ++t.folders;
            break;
        case FTS_DNR:
        case FTS_ERR:
        case FTS_NS:
            t.complete = false;   // không đọc được (quyền…)
            break;
        case FTS_F:
        case FTS_SL:
        case FTS_SLNONE:
        case FTS_DEFAULT:
            if (e->fts_statp) {
                ++t.files;
                t.bytes += static_cast<uint64_t>(e->fts_statp->st_size);
                t.onDisk += static_cast<uint64_t>(e->fts_statp->st_blocks) * 512;
            }
            break;
        default:
            break;
        }
    }
    fts_close(fts);
    return t;
}
NSString* FolderSizeText(const FolderTotals& t) {
    NSString* s = [NSString stringWithFormat:@"%@ (%llu bytes), %@ on disk\nContains: %llu files, %llu folders",
                                             FormatSize(t.bytes), (unsigned long long)t.bytes, FormatSize(t.onDisk),
                                             (unsigned long long)t.files, (unsigned long long)t.folders];
    return t.complete ? s : [s stringByAppendingString:@"\nSome items couldn't be read, so the total may be too low."];
}
// Chạy chương trình (đường dẫn tuyệt đối) trên luồng nền; done(mã thoát, stderr) trên main thread.
void Run(NSString* tool, NSArray<NSString*>* args, NSString* cwd, void (^done)(int status, NSString* err)) {
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSTask* task = [[NSTask alloc] init];
        task.executableURL = [NSURL fileURLWithPath:tool];
        task.arguments = args;
        if (cwd) task.currentDirectoryURL = [NSURL fileURLWithPath:cwd isDirectory:YES];
        NSPipe* errPipe = [NSPipe pipe];
        task.standardError = errPipe;
        task.standardOutput = [NSFileHandle fileHandleWithNullDevice];
        NSError* launchError = nil;
        int status = -1;
        NSString* err = nil;
        if ([task launchAndReturnError:&launchError]) {
            NSData* data = [errPipe.fileHandleForReading readDataToEndOfFile];
            [task waitUntilExit];
            status = task.terminationStatus;
            err = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        } else {
            err = launchError.localizedDescription;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            done(status, err);
        });
    });
}

} // namespace

void EPOpenFile(const Path& file) { EPOpenFiles({file}, nil); }

void EPOpenFiles(const std::vector<Path>& files, NSURL* app) {
    NSArray<NSURL*>* urls = URLsFor(files);
    if (!urls.count) return;
    NSWorkspaceOpenConfiguration* cfg = [NSWorkspaceOpenConfiguration configuration];
    cfg.activates = YES;
    if (app) {
        [[NSWorkspace sharedWorkspace] openURLs:urls withApplicationAtURL:app configuration:cfg completionHandler:nil];
        return;
    }
    for (NSURL* u in urls) [[NSWorkspace sharedWorkspace] openURL:u configuration:cfg completionHandler:nil];
}

NSMenu* EPOpenWithMenu(const std::vector<Path>& files) {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@"Open With"];
    NSURL* first = files.empty() ? nil : URLFor(files.front());
    if (!first) return menu;
    NSWorkspace* ws = [NSWorkspace sharedWorkspace];
    NSURL* def = [ws URLForApplicationToOpenURL:first];
    NSArray<NSURL*>* apps = [ws URLsForApplicationsToOpenURL:first];
    std::vector<Path> copy = files;
    auto add = [&](NSURL* app, bool isDefault) {
        NSString* name = [[NSFileManager defaultManager] displayNameAtPath:app.path];
        if (isDefault) name = [name stringByAppendingString:@" (default)"];
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:name action:@selector(epOpenWith:) keyEquivalent:@""];
        NSImage* icon = [ws iconForFile:app.path];
        icon.size = NSMakeSize(16, 16);
        item.image = icon;
        item.representedObject = @{@"app" : app, @"urls" : URLsFor(copy)};
        item.target = [NSApp delegate];
        [menu addItem:item];
    };
    if (def) {
        add(def, true);
        [menu addItem:[NSMenuItem separatorItem]];
    }
    for (NSURL* app in apps)
        if (!def || ![app isEqual:def]) add(app, false);
    [menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* other = [[NSMenuItem alloc] initWithTitle:@"Other…" action:@selector(epOpenWithOther:) keyEquivalent:@""];
    other.representedObject = @{@"urls" : URLsFor(copy)};
    other.target = [NSApp delegate];
    [menu addItem:other];
    return menu;
}

void EPRevealInFinder(const std::vector<Path>& paths) {
    NSArray<NSURL*>* urls = URLsFor(paths);
    if (urls.count) [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:urls];
}

void EPOpenInTerminal(const Path& dir) {
    NSURL* url = URLFor(dir);
    if (!url) return;
    NSURL* terminal = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:@"com.apple.Terminal"];
    if (!terminal) return;
    [[NSWorkspace sharedWorkspace] openURLs:@[ url ]
                       withApplicationAtURL:terminal
                              configuration:[NSWorkspaceOpenConfiguration configuration]
                          completionHandler:nil];
}

void EPCopyPaths(const std::vector<Path>& paths) {
    NSMutableArray<NSString*>* lines = [NSMutableArray array];
    for (const Path& p : paths) [lines addObject:NS(p.Str())];
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:[lines componentsJoinedByString:@"\n"] forType:NSPasteboardTypeString];
}

void EPCompress(const std::vector<Path>& items, std::function<void(Path, NSString*)> done) {
    if (items.empty()) return;
    const auto parent = items.front().Parent();
    if (!parent) return;
    __block auto cb = std::move(done);
    if (items.size() == 1) {
        const Path zip = UniqueIn(*parent, Utf8(items.front().FileName()), ".zip");
        Run(@"/usr/bin/ditto", @[ @"-c", @"-k", @"--sequesterRsrc", @"--keepParent", NS(items.front().Str()), NS(zip.Str()) ],
            nil, ^(int status, NSString* err) {
              cb(status == 0 ? zip : Path(), status == 0 ? nil : err);
            });
        return;
    }
    const Path zip = UniqueIn(*parent, "Archive", ".zip");
    NSMutableArray<NSString*>* args = [NSMutableArray arrayWithObjects:@"-r", @"-y", @"-q", NS(zip.Str()), nil];
    for (const Path& p : items) [args addObject:NS(p.FileName())];   // tên tương đối: zip không ghi đường dẫn đầy đủ
    Run(@"/usr/bin/zip", args, NS(parent->Str()), ^(int status, NSString* err) {
      cb(status == 0 ? zip : Path(), status == 0 ? nil : err);
    });
}

void EPExtract(const Path& archive, bool subfolder, std::function<void(Path, NSString*)> done) {
    const auto parent = archive.Parent();
    if (!parent) return;
    __block auto cb = std::move(done);
    Path dest = *parent;
    if (subfolder) {
        dest = UniqueIn(*parent, Utf8(ArchiveStem(archive.FileName())), "");
        if (auto r = AppModel::Get().fs.MakeDirectory(dest); !r) {
            cb(Path(), ErrorText(r.Error()));
            return;
        }
    }
    const std::string_view name = archive.FileName();
    const bool zip = name.size() > 4 && (name.substr(name.size() - 4) == ".zip" || name.substr(name.size() - 4) == ".ZIP");
    NSString* tool = zip ? @"/usr/bin/ditto" : @"/usr/bin/tar";
    NSArray* args = zip ? @[ @"-x", @"-k", NS(archive.Str()), NS(dest.Str()) ] : @[ @"-xf", NS(archive.Str()), @"-C", NS(dest.Str()) ];
    const Path destCopy = dest;
    Run(tool, args, nil, ^(int status, NSString* err) {
      cb(status == 0 ? destCopy : Path(), status == 0 ? nil : err);
    });
}

void EPEject(const Path& volumeRoot, std::function<void(NSString*)> done) {
    NSURL* url = [NSURL fileURLWithFileSystemRepresentation:volumeRoot.Str().c_str() isDirectory:YES relativeToURL:nil];
    __block auto cb = std::move(done);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSError* error = nil;
        const BOOL ok = [[NSWorkspace sharedWorkspace] unmountAndEjectDeviceAtURL:url error:&error];
        NSString* message = ok ? nil
                               : (error.localizedDescription ?: @"The volume couldn't be ejected because it's in use.");
        dispatch_async(dispatch_get_main_queue(), ^{
            cb(message);
        });
    });
}

void EPOpenDiskUtility() {
    NSURL* app = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:@"com.apple.DiskUtility"];
    if (app)
        [[NSWorkspace sharedWorkspace] openApplicationAtURL:app
                                              configuration:[NSWorkspaceOpenConfiguration configuration]
                                          completionHandler:nil];
}

void EPShowInfo(NSWindow* window, const Path& path) {
    auto st = AppModel::Get().fs.Stat(path);
    const bool measure = st && (st->flags & EntryFlag_Directory) && !macos::IsVirtual(path) && !path.IsRoot();
    NSMutableString* text = [NSMutableString string];
    [text appendFormat:@"Where: %@\n", path.Parent() ? DisplayPath(*path.Parent()) : @"—"];
    if (st) {
        [text appendFormat:@"Kind: %@\n", KindText(path.FileName(), st->flags)];
        if (!(st->flags & EntryFlag_Directory)) [text appendFormat:@"Size: %@ (%llu bytes)\n", FormatSize(st->size),
                                                                    (unsigned long long)st->size];
        if (measure) [text appendString:@"Size: Calculating…\n"];
        [text appendFormat:@"Created: %@\nModified: %@\n", FormatTime(st->createdTime), FormatTime(st->modifiedTime)];
        if (st->flags & EntryFlag_ReadOnly) [text appendString:@"Locked / read-only\n"];
    } else {
        [text appendFormat:@"%@\n", ErrorText(st.Error())];
    }
    const auto tags = macos::ReadTags(path);
    if (!tags.empty()) {
        NSMutableArray* names = [NSMutableArray array];
        for (const auto& t : tags) [names addObject:NS(t.name)];
        [text appendFormat:@"Tags: %@\n", [names componentsJoinedByString:@", "]];
    }
    if (const DriveInfo* d = AppModel::Get().DriveFor(path))
        [text appendFormat:@"Capacity: %@, available: %@\n", FormatSize(d->totalBytes), FormatSize(d->freeBytes)];
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = TabTitle(path);
    alert.informativeText = text;
    NSImage* icon = [[NSWorkspace sharedWorkspace] iconForFile:NS(path.Str())];
    if (icon) alert.icon = icon;
    [alert addButtonWithTitle:@"OK"];
    // Kích thước thư mục: tính nền, cập nhật dòng "Size" khi xong; đóng hộp thoại thì dừng.
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    if (measure) {
        const std::string root = path.Str();
        NSString* base = [text copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            const FolderTotals t = MeasureFolder(root, *cancel);
            if (cancel->load()) return;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (cancel->load()) return;
                NSString* line = [@"Size: " stringByAppendingString:FolderSizeText(t)];
                alert.informativeText = [base stringByReplacingOccurrencesOfString:@"Size: Calculating…" withString:line];
                [alert layout];
            });
        });
    }
    if (window && !window.attachedSheet) {
        [alert beginSheetModalForWindow:window completionHandler:^(NSModalResponse) { cancel->store(true); }];
    } else {
        [alert runModal];
        cancel->store(true);
    }
}
