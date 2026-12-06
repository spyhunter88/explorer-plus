#import "AppDelegate.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <vector>

#include "AppModel.h"
#include "Format.h"
#include "UiTypes.h"
#include "macos/MacUtil.h"

#import "SettingsWindow.h"
#import "WindowController.h"

namespace {

NSMenuItem* Add(NSMenu* menu, NSString* title, SEL action, NSString* key,
                NSEventModifierFlags mods = NSEventModifierFlagCommand, NSInteger tag = 0) {
    NSMenuItem* item = [menu addItemWithTitle:title action:action keyEquivalent:key ?: @""];
    item.keyEquivalentModifierMask = mods;
    item.tag = tag;
    return item;
}

NSMenu* Submenu(NSMenu* bar, NSString* title) {
    NSMenuItem* top = [bar addItemWithTitle:title action:nil keyEquivalent:@""];
    NSMenu* menu = [[NSMenu alloc] initWithTitle:title];
    top.submenu = menu;
    return menu;
}

NSString* FKey(unichar f) { return [NSString stringWithCharacters:&f length:1]; }

constexpr NSEventModifierFlags kCmd = NSEventModifierFlagCommand;
constexpr NSEventModifierFlags kCmdShift = NSEventModifierFlagCommand | NSEventModifierFlagShift;
constexpr NSEventModifierFlags kCmdOpt = NSEventModifierFlagCommand | NSEventModifierFlagOption;

} // namespace

@implementation EPAppDelegate {
    std::vector<Path> _pendingOpen;   // đường dẫn đến trước khi app khởi động xong
    BOOL _launched;
    NSTimer* _placesTimer;
}

- (void)applicationWillFinishLaunching:(NSNotification*)note {
    AppModel::Get().Load();
    [self buildMainMenu];
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    _launched = YES;
    NSApp.servicesProvider = self;

    // Đường dẫn trên dòng lệnh (chạy thẳng file thực thi khi phát triển).
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    for (NSUInteger i = 1; i < args.count; ++i) {
        if ([args[i] hasPrefix:@"-"]) {
            if ([args[i] hasPrefix:@"-NS"] || [args[i] hasPrefix:@"-Apple"]) ++i;   // cặp khoá / giá trị của AppKit
            continue;
        }
        const Path p = ParseUserPath(U8(args[i]));
        if (!p.Empty()) _pendingOpen.push_back(p);
    }

    Session session = AppModel::Get().LoadSession();
    std::vector<SessionTab> extra;
    for (const Path& p : _pendingOpen) extra.push_back(SessionTab{PaneSide::Left, p, true});
    _pendingOpen.clear();
    EPWindowController* w = [[EPWindowController alloc] initWithSession:&session tabs:extra workspace:0 frame:std::nullopt];
    [w showWindow:nil];

    // Ổ được gắn / tháo, và làm mới sidebar mỗi 30 giây (mục Gần đây, dung lượng trống).
    NSNotificationCenter* wsc = [NSWorkspace sharedWorkspace].notificationCenter;
    for (NSNotificationName n in @[ NSWorkspaceDidMountNotification, NSWorkspaceDidUnmountNotification, NSWorkspaceDidRenameVolumeNotification ])
        [wsc addObserver:self selector:@selector(volumesChanged:) name:n object:nil];
    _placesTimer = [NSTimer scheduledTimerWithTimeInterval:30
                                                   repeats:YES
                                                     block:^(NSTimer*) {
                                                         AppModel::Get().ReloadPlaces();
                                                     }];
}

- (void)volumesChanged:(NSNotification*)note {
    AppModel::Get().ReloadPlaces();
    for (EPWindowController* w in [EPWindowController allWindows])
        if (w.tabs)
            for (int s = 0; s < 2; ++s)
                if (const TabState* t = [w activeTab:static_cast<PaneSide>(s)]; t && macos::IsComputer(t->currentPath))
                    w.tabs->Refresh(t->id);
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app { return YES; }

- (BOOL)applicationSupportsSecureRestorableState:(NSApplication*)app { return YES; }

- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible {
    if (!visible) [self newWindow:nil];
    return YES;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    bool busy = false;
    for (EPWindowController* w in [EPWindowController allWindows]) busy = busy || [w hasActiveOperations];
    if (!busy) return NSTerminateNow;
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"File operations are still running";
    alert.informativeText = @"Quitting cancels them. Files being written are cleaned up; items already copied stay.";
    [alert addButtonWithTitle:@"Don't Quit"];
    [alert addButtonWithTitle:@"Cancel Operations and Quit"].hasDestructiveAction = YES;
    return [alert runModal] == NSAlertSecondButtonReturn ? NSTerminateNow : NSTerminateCancel;
}

- (void)applicationWillTerminate:(NSNotification*)note {
    // Cửa sổ đóng sau cùng thắng: lưu cửa sổ trên cùng (các cửa sổ khác sẽ ghi trước trong windowWillClose).
    if (EPWindowController* front = [EPWindowController frontmost]) [front saveSession];
    for (EPWindowController* w in [EPWindowController allWindows])
        if (w != [EPWindowController frontmost]) [w.window close];
    if (EPWindowController* front = [EPWindowController frontmost]) [front.window close];
}

// --- Mở từ Finder / Dock / dòng lệnh `open -a ExplorerPlus <thư mục>` ---

- (void)openPathsFromOutside:(const std::vector<Path>&)paths {
    [self openPathsFromOutside:paths reveal:NO];
}
// reveal = YES: mọi mục (kể cả thư mục) được mở ở thư mục chứa và chọn sẵn, như "Reveal in Finder".
- (void)openPathsFromOutside:(const std::vector<Path>&)paths reveal:(BOOL)reveal {
    if (!_launched) {
        _pendingOpen.insert(_pendingOpen.end(), paths.begin(), paths.end());
        return;
    }
    EPWindowController* w = [EPWindowController frontmost];
    if (!w) {
        std::vector<SessionTab> tabs;
        for (const Path& p : paths) {
            auto parent = p.Parent();
            tabs.push_back(SessionTab{PaneSide::Left, reveal && parent ? *parent : p, true});
        }
        Session layout = AppModel::Get().LoadSession();
        layout.tabs.clear();
        w = [[EPWindowController alloc] initWithSession:&layout tabs:tabs workspace:0 frame:std::nullopt];
        [w showWindow:nil];
        return;
    }
    for (const Path& p : paths) {
        auto st = AppModel::Get().fs.Stat(p);
        if (reveal || (st && !(st->flags & EntryFlag_Directory))) [w revealPath:p];   // file: mở thư mục chứa, chọn sẵn
        else [w openTab:p side:w.activeSide activate:YES];
    }
    [w.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)application:(NSApplication*)app openURLs:(NSArray<NSURL*>*)urls {
    [self openPathsFromOutside:PathsFromURLs(urls)];
}

// NSServices (Info.plist): Finder › chuột phải thư mục › Services › Open in ExplorerPlus.
- (void)openFolderService:(NSPasteboard*)pb userData:(NSString*)userData error:(NSString* __autoreleasing*)error {
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[ [NSURL class] ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (!urls.count) {
        if (error) *error = @"No folder was selected.";
        return;
    }
    [self openPathsFromOutside:PathsFromURLs(urls)];
}

// NSServices (Info.plist): chuột phải file / thư mục › Services › Reveal in ExplorerPlus.
- (void)revealItemService:(NSPasteboard*)pb userData:(NSString*)userData error:(NSString* __autoreleasing*)error {
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[ [NSURL class] ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (!urls.count) {
        if (error) *error = @"No item was selected.";
        return;
    }
    [self openPathsFromOutside:PathsFromURLs(urls) reveal:YES];
}

// --- Dock menu (như jump list của taskbar Windows) ---

- (NSMenu*)applicationDockMenu:(NSApplication*)sender {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    const AppModel& m = AppModel::Get();
    const SharedSettings& s = m.Shared();
    auto section = [&](NSString* title) {
        if (menu.numberOfItems) [menu addItem:[NSMenuItem separatorItem]];
        NSMenuItem* h = [menu addItemWithTitle:title action:nil keyEquivalent:@""];
        h.enabled = NO;
    };
    auto folder = [&](const Path& p, NSString* title) {
        NSMenuItem* item = [menu addItemWithTitle:title ?: TabTitle(p) action:@selector(dockOpenFolder:) keyEquivalent:@""];
        item.target = self;
        item.representedObject = NS(p.Str());
        item.toolTip = DisplayPath(p);
    };
    if ((s.jumpListSources & kJumpPinned) && !s.pinned.empty()) {
        section(@"Pinned");
        for (const Path& p : s.pinned) folder(p, nil);
    }
    if ((s.jumpListSources & kJumpWorkspaces) && s.workspacesEnabled) {
        bool any = false;
        for (const Workspace& w : m.Workspaces().items) {
            if (!w.enabled) continue;
            if (!any) section(@"Workspaces");
            any = true;
            NSMenuItem* item = [menu addItemWithTitle:NS(w.name) action:@selector(dockOpenWorkspace:) keyEquivalent:@""];
            item.target = self;
            item.tag = static_cast<NSInteger>(w.id);
        }
    }
    if ((s.jumpListSources & kJumpQuickAccess) && !m.Places().empty()) {
        section(@"Favorites");
        for (const KnownPlace& p : m.Places()) folder(p.path, NS(p.name));
    }
    if ((s.jumpListSources & kJumpShortcuts) && !s.jumpShortcuts.empty()) {
        section(@"My Shortcuts");
        for (const Path& p : s.jumpShortcuts) folder(p, nil);
    }
    if (menu.numberOfItems) [menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* nw = [menu addItemWithTitle:@"New Window" action:@selector(newWindow:) keyEquivalent:@""];
    nw.target = self;
    return menu;
}

- (void)dockOpenFolder:(NSMenuItem*)item {
    const Path p(U8(item.representedObject));
    Session layout = AppModel::Get().LoadSession();
    layout.tabs.clear();
    layout.placement.reset();
    EPWindowController* w = [[EPWindowController alloc] initWithSession:&layout
                                                                   tabs:std::vector<SessionTab>{SessionTab{PaneSide::Left, p, true}}
                                                              workspace:0
                                                                  frame:std::nullopt];
    [w showWindow:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)dockOpenWorkspace:(NSMenuItem*)item {
    Session layout = AppModel::Get().LoadSession();
    layout.tabs.clear();
    layout.placement.reset();
    EPWindowController* w = [[EPWindowController alloc] initWithSession:&layout
                                                                   tabs:std::vector<SessionTab>{}
                                                              workspace:static_cast<uint64_t>(item.tag)
                                                                  frame:std::nullopt];
    [w showWindow:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)updateDockBadge {
    size_t active = 0;
    for (EPWindowController* w in [EPWindowController allWindows]) {
        if (!w.app || !w.app->Jobs()) continue;
        for (const JobProgress& j : w.app->Jobs()->Snapshot())
            if (!IsFinished(j.state)) ++active;
    }
    NSApp.dockTile.badgeLabel = active ? [NSString stringWithFormat:@"%zu", active] : nil;
}

// --- Lệnh cấp ứng dụng ---

- (IBAction)newWindow:(id)sender {
    Session layout = AppModel::Get().LoadSession();
    layout.tabs.clear();
    if (EPWindowController* front = [EPWindowController frontmost]) {
        layout = [front currentSession];
        layout.tabs.clear();
        layout.placement.reset();
    }
    std::optional<NSRect> frame;
    if (EPWindowController* front = [EPWindowController frontmost]) frame = NSOffsetRect(front.window.frame, 30, -30);
    EPWindowController* w = [[EPWindowController alloc] initWithSession:&layout
                                                                   tabs:std::vector<SessionTab>{}
                                                              workspace:0
                                                                  frame:frame];
    [w showWindow:nil];
}

- (IBAction)showSettings:(id)sender { [EPSettingsWindow showPage:-1]; }
- (IBAction)showWorkspaceSettings:(id)sender { [EPSettingsWindow showPage:EPSettingsPageWorkspaces]; }

// "Open With" (ShellOps): mở các file bằng ứng dụng được chọn.
- (void)epOpenWith:(NSMenuItem*)item {
    NSDictionary* d = item.representedObject;
    NSWorkspaceOpenConfiguration* cfg = [NSWorkspaceOpenConfiguration configuration];
    [[NSWorkspace sharedWorkspace] openURLs:d[@"urls"] withApplicationAtURL:d[@"app"] configuration:cfg completionHandler:nil];
}

- (void)epOpenWithOther:(NSMenuItem*)item {
    NSArray<NSURL*>* urls = ((NSDictionary*)item.representedObject)[@"urls"];
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.directoryURL = [NSURL fileURLWithPath:@"/Applications" isDirectory:YES];
    panel.allowedContentTypes = @[ UTTypeApplicationBundle ];
    panel.prompt = @"Open";
    panel.message = @"Choose an application to open the document with.";
    if ([panel runModal] != NSModalResponseOK || !panel.URL) return;
    [[NSWorkspace sharedWorkspace] openURLs:urls
                       withApplicationAtURL:panel.URL
                              configuration:[NSWorkspaceOpenConfiguration configuration]
                          completionHandler:nil];
}

- (BOOL)validateMenuItem:(NSMenuItem*)item { return YES; }

// ---------------------------------------------------------------------------
// Menu chính. Lệnh của cửa sổ có target = nil → responder chain → EPWindowController.
// Phím tắt theo Windows khi không trùng quy ước macOS; ngoài ra theo Finder.
// ---------------------------------------------------------------------------

- (void)buildMainMenu {
    NSMenu* bar = [[NSMenu alloc] initWithTitle:@""];

    NSMenu* app = Submenu(bar, @"ExplorerPlus");
    Add(app, @"About ExplorerPlus", @selector(orderFrontStandardAboutPanel:), nil, 0);
    [app addItem:[NSMenuItem separatorItem]];
    Add(app, @"Settings…", @selector(showSettings:), @",");
    [app addItem:[NSMenuItem separatorItem]];
    NSMenuItem* services = [app addItemWithTitle:@"Services" action:nil keyEquivalent:@""];
    services.submenu = [[NSMenu alloc] initWithTitle:@"Services"];
    NSApp.servicesMenu = services.submenu;
    [app addItem:[NSMenuItem separatorItem]];
    Add(app, @"Hide ExplorerPlus", @selector(hide:), @"h");
    Add(app, @"Hide Others", @selector(hideOtherApplications:), @"h", kCmdOpt);
    Add(app, @"Show All", @selector(unhideAllApplications:), nil, 0);
    [app addItem:[NSMenuItem separatorItem]];
    Add(app, @"Quit ExplorerPlus", @selector(terminate:), @"q");

    NSMenu* file = Submenu(bar, @"File");
    Add(file, @"New Window", @selector(newWindow:), @"n");
    Add(file, @"New Tab", @selector(newTab:), @"t");
    Add(file, @"New Folder", @selector(newFolder:), @"n", kCmdShift);
    [file addItem:[NSMenuItem separatorItem]];
    Add(file, @"Open", @selector(openSelection:), FKey(NSDownArrowFunctionKey));
    Add(file, @"Open in New Tab", @selector(openInNewTab:), FKey(NSDownArrowFunctionKey), kCmdOpt);
    Add(file, @"Quick Look", @selector(quickLook:), @"y");
    [file addItem:[NSMenuItem separatorItem]];
    Add(file, @"Close Tab", @selector(closeActiveTab:), @"w");
    Add(file, @"Close Window", @selector(performClose:), @"w", kCmdShift);
    [file addItem:[NSMenuItem separatorItem]];
    Add(file, @"Get Info", @selector(getInfo:), @"i");
    Add(file, @"Rename", @selector(rename:), FKey(NSF2FunctionKey), 0);
    Add(file, @"Compress", @selector(compress:), nil, 0);
    Add(file, @"Copy to Other Pane", @selector(copyToOtherPane:), FKey(NSF5FunctionKey), NSEventModifierFlagShift);
    Add(file, @"Move to Other Pane", @selector(moveToOtherPane:), FKey(NSF6FunctionKey), 0);
    [file addItem:[NSMenuItem separatorItem]];
    Add(file, @"Move to Trash", @selector(moveToTrash:), @"\b");
    Add(file, @"Delete Immediately…", @selector(deleteImmediately:), @"\b", kCmdOpt);
    [file addItem:[NSMenuItem separatorItem]];
    Add(file, @"Find…", @selector(showSearch:), @"f");
    Add(file, @"Open in Terminal", @selector(openInTerminal:), nil, 0);

    NSMenu* edit = Submenu(bar, @"Edit");
    Add(edit, @"Undo", @selector(undo:), @"z");
    Add(edit, @"Redo", @selector(redo:), @"z", kCmdShift);
    [edit addItem:[NSMenuItem separatorItem]];
    Add(edit, @"Cut", @selector(cut:), @"x");
    Add(edit, @"Copy", @selector(copy:), @"c");
    Add(edit, @"Paste", @selector(paste:), @"v");
    Add(edit, @"Move Item Here", @selector(moveItemHere:), @"v", kCmdOpt);
    Add(edit, @"Copy as Pathname", @selector(copyAsPathname:), @"c", kCmdOpt);
    Add(edit, @"Select All", @selector(selectAll:), @"a");

    NSMenu* view = Submenu(bar, @"View");
    Add(view, @"as Large Icons", @selector(setViewMode:), @"1", kCmd, 100 + static_cast<int>(ViewMode::LargeIcons));
    Add(view, @"as Small Icons", @selector(setViewMode:), @"2", kCmd, 100 + static_cast<int>(ViewMode::SmallIcons));
    Add(view, @"as List", @selector(setViewMode:), @"3", kCmd, 100 + static_cast<int>(ViewMode::List));
    Add(view, @"as Details", @selector(setViewMode:), @"4", kCmd, 100 + static_cast<int>(ViewMode::Details));
    [view addItem:[NSMenuItem separatorItem]];
    NSMenuItem* sortTop = [view addItemWithTitle:@"Sort By" action:nil keyEquivalent:@""];
    NSMenu* sort = [[NSMenu alloc] initWithTitle:@"Sort By"];
    sortTop.submenu = sort;
    Add(sort, @"Name", @selector(sortBy:), nil, 0, static_cast<NSInteger>(SortColumn::Name));
    Add(sort, @"Kind", @selector(sortBy:), nil, 0, static_cast<NSInteger>(SortColumn::Extension));
    Add(sort, @"Size", @selector(sortBy:), nil, 0, static_cast<NSInteger>(SortColumn::Size));
    Add(sort, @"Date Modified", @selector(sortBy:), nil, 0, static_cast<NSInteger>(SortColumn::Modified));
    [view addItem:[NSMenuItem separatorItem]];
    Add(view, @"Show Hidden Files", @selector(toggleHidden:), @".", kCmdShift);
    Add(view, @"Show Filename Extensions", @selector(toggleExtensions:), nil, 0);
    [view addItem:[NSMenuItem separatorItem]];
    Add(view, @"Show Sidebar", @selector(toggleSidebar:), @"s", kCmdOpt);
    Add(view, @"Show Preview", @selector(togglePreview:), @"p", kCmdShift);
    Add(view, @"Two Panes", @selector(toggleDualPane:), @"\\");
    Add(view, @"Switch Pane", @selector(switchPane:), @"\t", NSEventModifierFlagControl | NSEventModifierFlagOption);
    [view addItem:[NSMenuItem separatorItem]];
    Add(view, @"Refresh", @selector(refresh:), @"r");
    Add(view, @"Enter Full Screen", @selector(toggleFullScreen:), @"f", NSEventModifierFlagCommand | NSEventModifierFlagControl);

    NSMenu* go = Submenu(bar, @"Go");
    Add(go, @"Back", @selector(goBack:), @"[");
    Add(go, @"Forward", @selector(goForward:), @"]");
    Add(go, @"Enclosing Folder", @selector(goEnclosing:), FKey(NSUpArrowFunctionKey));
    [go addItem:[NSMenuItem separatorItem]];
    Add(go, @"Computer", @selector(goComputer:), @"c", kCmdShift);
    Add(go, @"Home", @selector(goHome:), @"h", kCmdShift);
    Add(go, @"Desktop", @selector(goDesktop:), @"d", kCmdShift);
    Add(go, @"Documents", @selector(goDocuments:), @"o", kCmdShift);
    Add(go, @"Downloads", @selector(goDownloads:), @"l", kCmdOpt);
    Add(go, @"Applications", @selector(goApplications:), @"a", kCmdShift);
    [go addItem:[NSMenuItem separatorItem]];
    Add(go, @"Go to Folder…", @selector(goToFolder:), @"g", kCmdShift);
    Add(go, @"Edit Address", @selector(editAddress:), @"l");

    NSMenu* window = Submenu(bar, @"Window");
    Add(window, @"Minimize", @selector(performMiniaturize:), @"m");
    Add(window, @"Zoom", @selector(performZoom:), nil, 0);
    [window addItem:[NSMenuItem separatorItem]];
    Add(window, @"Show Next Tab", @selector(nextTab:), @"\t", NSEventModifierFlagControl);
    Add(window, @"Show Previous Tab", @selector(previousTab:), @"\t", NSEventModifierFlagControl | NSEventModifierFlagShift);
    [window addItem:[NSMenuItem separatorItem]];
    Add(window, @"Save Tabs as Workspace…", @selector(saveNewWorkspace:), @"s", kCmdShift);
    Add(window, @"Manage Workspaces…", @selector(showWorkspaceSettings:), nil, 0);
    [window addItem:[NSMenuItem separatorItem]];
    Add(window, @"Bring All to Front", @selector(arrangeInFront:), nil, 0);
    NSApp.windowsMenu = window;

    NSMenu* help = Submenu(bar, @"Help");
    NSApp.helpMenu = help;

    NSApp.mainMenu = bar;
}

@end
