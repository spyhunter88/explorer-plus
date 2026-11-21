#import "ShellOps.h"

#include <sys/stat.h>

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
    NSMutableString* text = [NSMutableString string];
    [text appendFormat:@"Where: %@\n", path.Parent() ? DisplayPath(*path.Parent()) : @"—"];
    if (st) {
        [text appendFormat:@"Kind: %@\n", KindText(path.FileName(), st->flags)];
        if (!(st->flags & EntryFlag_Directory)) [text appendFormat:@"Size: %@ (%llu bytes)\n", FormatSize(st->size),
                                                                    (unsigned long long)st->size];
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
    if (window && !window.attachedSheet) [alert beginSheetModalForWindow:window completionHandler:nil];
    else [alert runModal];
}
