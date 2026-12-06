#import "SettingsWindow.h"

#include <algorithm>

#include "AppModel.h"
#include "BuildInfo.h"   // sinh khi build: phiên bản, ngày build, commit (cmake/BuildInfo.cmake)
#include "Format.h"
#include "UiTypes.h"

#import <CoreServices/CoreServices.h>
#import "IconCache.h"
#import "WindowController.h"

namespace {

NSStackView* SettingsColumn(NSArray<NSView*>* views) {
    NSStackView* s = [NSStackView stackViewWithViews:views];
    s.orientation = NSUserInterfaceLayoutOrientationVertical;
    s.alignment = NSLayoutAttributeLeading;
    s.spacing = 10;
    s.edgeInsets = NSEdgeInsetsMake(18, 20, 18, 20);
    return s;
}

NSTextField* Note(NSString* text) {
    NSTextField* t = [NSTextField wrappingLabelWithString:text];
    t.textColor = NSColor.secondaryLabelColor;
    t.font = [NSFont systemFontOfSize:11];
    [t.widthAnchor constraintLessThanOrEqualToConstant:520].active = YES;
    return t;
}

NSTextField* Heading(NSString* text) {
    NSTextField* t = [NSTextField labelWithString:text];
    t.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    return t;
}

// Danh sách đơn giản (một cột chữ, tuỳ chọn ô tick).
NSScrollView* ListScroll(NSTableView* table, CGFloat height) {
    table.headerView = nil;
    table.usesAlternatingRowBackgroundColors = YES;
    table.style = NSTableViewStyleInset;
    NSTableColumn* col = [[NSTableColumn alloc] initWithIdentifier:@"main"];
    col.width = 460;
    [table addTableColumn:col];
    NSScrollView* s = [[NSScrollView alloc] init];
    s.documentView = table;
    s.hasVerticalScroller = YES;
    s.borderType = NSBezelBorder;
    [s.widthAnchor constraintEqualToConstant:500].active = YES;
    [s.heightAnchor constraintEqualToConstant:height].active = YES;
    return s;
}

struct MenuToggle {
    uint32_t  bit;
    NSString* title;
};
const MenuToggle kMenuToggles[] = {
    {kMenuNewTab, @"Open in New Tab"},          {kMenuOtherPane, @"Open in Other Pane"},
    {kMenuPinSidebar, @"Pin to Sidebar"},       {kMenuJumpList, @"Add to Dock Menu"},
    {kMenuCopyPath, @"Copy as Pathname"},       {kMenuTerminal, @"Open in Terminal"},
    {kMenuCompress, @"Compress (ZIP)"},         {kMenuExtract, @"Extract archives"},
};

} // namespace

@interface EPSettingsWindow () <NSTableViewDataSource, NSTableViewDelegate, NSTabViewDelegate, NSTextViewDelegate>
@end

@implementation EPSettingsWindow {
    NSTabView* _tabs;
    // General / View
    NSButton* _confirmTrash;
    NSMutableArray<NSButton*>* _columnBoxes;
    // Recent
    NSPopUpButton* _recentShow;
    NSTextField* _recentCount;
    NSStepper* _recentStepper;
    NSTextView* _recentPaths;
    NSTextField* _recentTypes;
    // Workspaces
    NSButton* _wsEnabled;
    NSTextField* _wsMax;
    NSStepper* _wsStepper;
    NSTableView* _wsTable;
    // Dock
    NSMutableArray<NSButton*>* _dockBoxes;
    NSTableView* _shortcutTable;
    // Menu
    NSMutableArray<NSButton*>* _menuBoxes;
    // Tags
    NSTableView* _tagTable;
    // About
    NSString* _aboutText;
    BOOL _loading;
    NSTextField* _defaultViewerStatus;
    NSButton* _defaultViewerButton;
    NSButton* _defaultViewerRestore;
}

+ (instancetype)shared {
    static EPSettingsWindow* w = [[EPSettingsWindow alloc] init];
    return w;
}

+ (void)showPage:(NSInteger)page {
    EPSettingsWindow* w = [self shared];
    if (page >= 0 && page < w->_tabs.numberOfTabViewItems) [w->_tabs selectTabViewItemAtIndex:page];
    [w load];
    [w showWindow:nil];
}

- (instancetype)init {
    NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 600, 520)
                                                   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                     backing:NSBackingStoreBuffered
                                                       defer:YES];
    if (!(self = [super initWithWindow:window])) return nil;
    window.title = @"Settings";
    window.releasedWhenClosed = NO;
    [window center];
    _columnBoxes = [NSMutableArray array];
    _dockBoxes = [NSMutableArray array];
    _menuBoxes = [NSMutableArray array];

    _tabs = [[NSTabView alloc] initWithFrame:window.contentView.bounds];
    _tabs.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _tabs.delegate = self;
    [self addPage:@"General" view:[self generalPage]];
    [self addPage:@"View" view:[self viewPage]];
    [self addPage:@"Recent" view:[self recentPage]];
    [self addPage:@"Workspaces" view:[self workspacesPage]];
    [self addPage:@"Dock Menu" view:[self dockPage]];
    [self addPage:@"Context Menu" view:[self menuPage]];
    [self addPage:@"Tags" view:[self tagsPage]];
    [self addPage:@"About" view:[self aboutPage]];
    [window.contentView addSubview:_tabs];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(load)
                                                 name:kEPModelChangedNotification
                                               object:nil];
    return self;
}

- (void)addPage:(NSString*)title view:(NSView*)view {
    NSTabViewItem* item = [[NSTabViewItem alloc] initWithIdentifier:title];
    item.label = title;
    NSView* holder = [[NSView alloc] init];
    view.translatesAutoresizingMaskIntoConstraints = NO;
    [holder addSubview:view];
    [NSLayoutConstraint activateConstraints:@[
        [view.leadingAnchor constraintEqualToAnchor:holder.leadingAnchor],
        [view.topAnchor constraintEqualToAnchor:holder.topAnchor],
        [view.trailingAnchor constraintLessThanOrEqualToAnchor:holder.trailingAnchor],
    ]];
    item.view = holder;
    [_tabs addTabViewItem:item];
}

// ---------------------------------------------------------------------------
// Các thẻ
// ---------------------------------------------------------------------------

- (NSView*)generalPage {
    _confirmTrash = [NSButton checkboxWithTitle:@"Ask before moving items to the Trash" target:self action:@selector(changed:)];
    _defaultViewerStatus = [NSTextField labelWithString:@""];
    _defaultViewerButton = [NSButton buttonWithTitle:@"Use ExplorerPlus for Folders" target:self action:@selector(setDefaultViewer:)];
    _defaultViewerRestore = [NSButton buttonWithTitle:@"Restore Finder" target:self action:@selector(restoreDefaultViewer:)];
    NSStackView* buttons = [NSStackView stackViewWithViews:@[ _defaultViewerButton, _defaultViewerRestore ]];
    return SettingsColumn(@[
        Heading(@"File operations"), _confirmTrash,
        Note(@"Permanent delete (⌥⌘⌫ or ⇧ Forward Delete) always asks."),
        Heading(@"macOS integration"),
        Note(@"Finder › right-click an item › Services › “Open in ExplorerPlus” (folders) or “Reveal in ExplorerPlus” "
             @"(files and folders) shows it here. You can give these a keyboard shortcut in System Settings › Keyboard › "
             @"Keyboard Shortcuts › Services."),
        Heading(@"Default folder viewer"),
        _defaultViewerStatus, buttons,
        Note(@"Makes ExplorerPlus open folders for apps that ask macOS to open a folder (`open <folder>`, “Open” buttons "
             @"in other apps). macOS doesn't let another app replace Finder for “Show in Finder” / “Reveal in Finder”; "
             @"use the Reveal service above for that."),
        Note(@"If a folder shows “Access denied”, allow ExplorerPlus in System Settings › Privacy & Security › Files and "
             @"Folders (or Full Disk Access)."),
    ]);
}

- (NSView*)viewPage {
    NSMutableArray* views = [NSMutableArray arrayWithObject:Heading(@"Columns in the Details view")];
    const std::pair<int, NSString*> cols[] = {{kColType, @"Kind"}, {kColSize, @"Size"}, {kColModified, @"Date Modified"}, {kColTags, @"Tags"}};
    for (const auto& [c, title] : cols) {
        NSButton* b = [NSButton checkboxWithTitle:title target:self action:@selector(columnToggled:)];
        b.tag = c;
        [_columnBoxes addObject:b];
        [views addObject:b];
    }
    [views addObject:Note(@"Applies to every open window. Column order and widths: drag the column headers.")];
    return SettingsColumn(views);
}

- (NSView*)recentPage {
    _recentShow = [[NSPopUpButton alloc] init];
    [_recentShow addItemsWithTitles:@[ @"Files and folders", @"Files only", @"Folders only" ]];
    _recentShow.target = self;
    _recentShow.action = @selector(changed:);
    _recentCount = [NSTextField textFieldWithString:@""];
    _recentCount.target = self;
    _recentCount.action = @selector(changed:);
    [_recentCount.widthAnchor constraintEqualToConstant:44].active = YES;
    _recentStepper = [[NSStepper alloc] init];
    _recentStepper.minValue = 1;
    _recentStepper.maxValue = kRecentCountMax;
    _recentStepper.target = self;
    _recentStepper.action = @selector(recentStepped:);
    NSScrollView* pathsScroll = [NSTextView scrollableTextView];
    _recentPaths = pathsScroll.documentView;
    _recentPaths.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _recentPaths.delegate = self;
    _recentPaths.richText = NO;
    [pathsScroll.widthAnchor constraintEqualToConstant:500].active = YES;
    [pathsScroll.heightAnchor constraintEqualToConstant:90].active = YES;
    pathsScroll.borderType = NSBezelBorder;
    _recentTypes = [NSTextField textFieldWithString:@""];
    _recentTypes.placeholderString = @".tmp; .log";
    _recentTypes.target = self;
    _recentTypes.action = @selector(changed:);
    [_recentTypes.widthAnchor constraintEqualToConstant:500].active = YES;
    NSButton* clear = [NSButton buttonWithTitle:@"Show Items I Removed Again" target:self action:@selector(clearHiddenRecent:)];
    NSStackView* countRow = [NSStackView stackViewWithViews:@[ [NSTextField labelWithString:@"Show at most"], _recentCount, _recentStepper,
                                                               [NSTextField labelWithString:@"items"] ]];
    return SettingsColumn(@[
        Heading(@"Recent in the sidebar"), _recentShow, countRow,
        Heading(@"Ignore items inside these folders (one per line, ~ and $HOME work)"), pathsScroll,
        Heading(@"Ignore these file types"), _recentTypes, clear,
        Note(@"Recent items come from Spotlight (files you opened in the last 30 days)."),
    ]);
}

- (NSView*)workspacesPage {
    _wsEnabled = [NSButton checkboxWithTitle:@"Show workspaces (sidebar and the save button)" target:self action:@selector(changed:)];
    _wsMax = [NSTextField textFieldWithString:@""];
    _wsMax.target = self;
    _wsMax.action = @selector(changed:);
    [_wsMax.widthAnchor constraintEqualToConstant:44].active = YES;
    _wsStepper = [[NSStepper alloc] init];
    _wsStepper.minValue = 1;
    _wsStepper.maxValue = kWorkspaceTabsLimit;
    _wsStepper.target = self;
    _wsStepper.action = @selector(wsStepped:);
    _wsTable = [[NSTableView alloc] init];
    _wsTable.dataSource = self;
    _wsTable.delegate = self;
    NSScrollView* scroll = ListScroll(_wsTable, 200);
    NSStackView* buttons = [NSStackView stackViewWithViews:@[
        [NSButton buttonWithTitle:@"Move Up" target:self action:@selector(wsUp:)],
        [NSButton buttonWithTitle:@"Move Down" target:self action:@selector(wsDown:)],
        [NSButton buttonWithTitle:@"Delete" target:self action:@selector(wsDelete:)],
    ]];
    NSStackView* maxRow = [NSStackView stackViewWithViews:@[ [NSTextField labelWithString:@"At most"], _wsMax, _wsStepper,
                                                             [NSTextField labelWithString:@"tabs per workspace"] ]];
    return SettingsColumn(@[ _wsEnabled, maxRow, Heading(@"Workspaces (untick to hide one from the sidebar and Dock menu)"), scroll, buttons ]);
}

- (NSView*)dockPage {
    NSMutableArray* views = [NSMutableArray arrayWithObject:Heading(@"Groups in the Dock icon's menu")];
    const std::pair<uint32_t, NSString*> groups[] = {
        {kJumpPinned, @"Pinned folders"}, {kJumpWorkspaces, @"Workspaces"}, {kJumpQuickAccess, @"Favorites"}, {kJumpShortcuts, @"My Shortcuts"}};
    for (const auto& [bit, title] : groups) {
        NSButton* b = [NSButton checkboxWithTitle:title target:self action:@selector(changed:)];
        b.tag = bit;
        [_dockBoxes addObject:b];
        [views addObject:b];
    }
    _shortcutTable = [[NSTableView alloc] init];
    _shortcutTable.dataSource = self;
    _shortcutTable.delegate = self;
    [views addObject:Heading(@"My Shortcuts")];
    [views addObject:ListScroll(_shortcutTable, 150)];
    [views addObject:[NSStackView stackViewWithViews:@[
               [NSButton buttonWithTitle:@"Add Folder…" target:self action:@selector(shortcutAdd:)],
               [NSButton buttonWithTitle:@"Remove" target:self action:@selector(shortcutRemove:)],
           ]]];
    [views addObject:Note(@"Right-click the ExplorerPlus icon in the Dock to use this menu. You can also right-click a folder › "
                          @"Add to Dock Menu.")];
    return SettingsColumn(views);
}

- (NSView*)menuPage {
    NSMutableArray* views = [NSMutableArray arrayWithObject:Heading(@"ExplorerPlus commands in the right-click menu")];
    for (const MenuToggle& t : kMenuToggles) {
        NSButton* b = [NSButton checkboxWithTitle:t.title target:self action:@selector(changed:)];
        b.tag = t.bit;
        [_menuBoxes addObject:b];
        [views addObject:b];
    }
    return SettingsColumn(views);
}

- (NSView*)tagsPage {
    _tagTable = [[NSTableView alloc] init];
    _tagTable.dataSource = self;
    _tagTable.delegate = self;
    return SettingsColumn(@[
        Heading(@"Tags in the sidebar"), ListScroll(_tagTable, 240),
        [NSButton buttonWithTitle:@"Remove from Sidebar" target:self action:@selector(tagRemove:)],
        Note(@"Tags are Finder tags: ExplorerPlus and Finder see the same ones. The seven color tags always stay. Tags "
             @"you add (right-click › Tags › New Tag…) or that appear on files you browse are added here. Click a tag in "
             @"the sidebar to list every file that has it; drop files on a tag to tag them."),
    ]);
}

// Chỉ hiển thị: phiên bản, ngày build, commit hash (BuildInfo.h, sinh lúc build).
- (NSView*)aboutPage {
    NSString* version = [NSString stringWithUTF8String:EXPLORERPLUS_VERSION];
    NSString* buildDate = [NSString stringWithUTF8String:EXPLORERPLUS_BUILD_DATE];
    NSString* commit = [NSString stringWithUTF8String:EXPLORERPLUS_COMMIT];
    NSString* commitDate = [NSString stringWithUTF8String:EXPLORERPLUS_COMMIT_DATE];
    if (commitDate.length) commit = [NSString stringWithFormat:@"%@  (%@)", commit, commitDate];
    _aboutText = [NSString stringWithFormat:@"ExplorerPlus %@\nBuild date: %@\nCommit: %@\n", version, buildDate, commit];

    NSGridView* grid = [NSGridView gridViewWithViews:@[
        @[ [NSTextField labelWithString:@"Version"], [NSTextField labelWithString:version] ],
        @[ [NSTextField labelWithString:@"Build date"], [NSTextField labelWithString:buildDate] ],
        @[ [NSTextField labelWithString:@"Commit"], [NSTextField labelWithString:commit] ],
    ]];
    grid.columnSpacing = 14;
    grid.rowSpacing = 6;
    [grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    return SettingsColumn(@[
        Heading(@"ExplorerPlus — two-pane file manager"), grid,
        [NSButton buttonWithTitle:@"Copy Details" target:self action:@selector(copyAbout:)],
        Note(@"The commit hash is the exact source this build came from; “-dirty” means it was built with "
             @"uncommitted local changes. Copy these three lines into a bug report."),
    ]);
}

// ---------------------------------------------------------------------------
// Đọc / ghi
// ---------------------------------------------------------------------------

static NSString* const kFolderUTI = @"public.folder";
static NSString* DefaultFolderHandler() {
    CFStringRef h = LSCopyDefaultRoleHandlerForContentType((__bridge CFStringRef)kFolderUTI, kLSRolesViewer);
    return h ? (__bridge_transfer NSString*)h : nil;
}
- (void)refreshDefaultViewer {
    NSString* mine = NSBundle.mainBundle.bundleIdentifier;
    NSString* cur = DefaultFolderHandler();
    const BOOL isMine = cur && [cur caseInsensitiveCompare:mine] == NSOrderedSame;
    NSString* name = isMine ? @"ExplorerPlus" : (cur.length ? cur : @"Finder (system default)");
    _defaultViewerStatus.stringValue = [@"Folders open in: " stringByAppendingString:name];
    _defaultViewerButton.enabled = !isMine;
    _defaultViewerRestore.enabled = isMine;
}
- (void)setDefaultViewerTo:(NSString*)bundleId {
    const OSStatus st = LSSetDefaultRoleHandlerForContentType((__bridge CFStringRef)kFolderUTI, kLSRolesViewer | kLSRolesEditor,
                                                              (__bridge CFStringRef)bundleId);
    if (st != noErr) {
        NSAlert* a = [[NSAlert alloc] init];
        a.messageText = @"Couldn't change the default folder viewer";
        a.informativeText = [NSString stringWithFormat:@"macOS returned error %d.", static_cast<int>(st)];
        [a runModal];
    }
    [self refreshDefaultViewer];
}
- (void)setDefaultViewer:(id)sender { [self setDefaultViewerTo:NSBundle.mainBundle.bundleIdentifier]; }
- (void)restoreDefaultViewer:(id)sender { [self setDefaultViewerTo:@"com.apple.finder"]; }
- (void)load {
    [self refreshDefaultViewer];
    _loading = YES;
    const SharedSettings& s = AppModel::Get().Shared();
    _confirmTrash.state = s.confirmTrash;
    EPWindowController* front = [EPWindowController frontmost];
    for (NSButton* b in _columnBoxes) {
        const auto& cols = front ? front.columns : std::vector<int>{};
        b.state = std::find(cols.begin(), cols.end(), static_cast<int>(b.tag)) != cols.end();
    }
    [_recentShow selectItemAtIndex:std::clamp(s.recentShow, 0, 2)];
    _recentCount.integerValue = s.recentCount;
    _recentStepper.integerValue = s.recentCount;
    if (_recentPaths.window.firstResponder != _recentPaths) {
        NSMutableArray* lines = [NSMutableArray array];
        for (const Utf8& p : s.recentIgnorePaths) [lines addObject:NS(p)];
        _recentPaths.string = [lines componentsJoinedByString:@"\n"];
    }
    _recentTypes.stringValue = NS(s.recentIgnoreTypes);
    _wsEnabled.state = s.workspacesEnabled;
    _wsMax.integerValue = s.workspaceMaxTabs;
    _wsStepper.integerValue = s.workspaceMaxTabs;
    for (NSButton* b in _dockBoxes) b.state = (s.jumpListSources & static_cast<uint32_t>(b.tag)) != 0;
    for (NSButton* b in _menuBoxes) b.state = (s.contextMenuItems & static_cast<uint32_t>(b.tag)) != 0;
    [_wsTable reloadData];
    [_shortcutTable reloadData];
    [_tagTable reloadData];
    _loading = NO;
}

- (void)changed:(id)sender {
    if (_loading) return;
    AppModel::Get().EditShared([&](SharedSettings& s) {
        s.confirmTrash = _confirmTrash.state == NSControlStateValueOn;
        s.recentShow = static_cast<int>(_recentShow.indexOfSelectedItem);
        s.recentCount = std::clamp(static_cast<int>(_recentCount.integerValue), 1, kRecentCountMax);
        s.recentIgnoreTypes = U8(_recentTypes.stringValue);
        s.workspacesEnabled = _wsEnabled.state == NSControlStateValueOn;
        s.workspaceMaxTabs = std::clamp(static_cast<int>(_wsMax.integerValue), 1, kWorkspaceTabsLimit);
        uint32_t jump = 0;
        for (NSButton* b in _dockBoxes)
            if (b.state == NSControlStateValueOn) jump |= static_cast<uint32_t>(b.tag);
        s.jumpListSources = jump;
        uint32_t menu = s.contextMenuItems;
        for (NSButton* b in _menuBoxes) {
            if (b.state == NSControlStateValueOn) menu |= static_cast<uint32_t>(b.tag);
            else menu &= ~static_cast<uint32_t>(b.tag);
        }
        s.contextMenuItems = menu;
    });
}

- (void)textDidEndEditing:(NSNotification*)note {
    if (note.object != _recentPaths) return;
    std::vector<Utf8> paths;
    for (NSString* line in [_recentPaths.string componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString* t = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (t.length) paths.push_back(U8(t));
    }
    AppModel::Get().EditShared([&](SharedSettings& s) { s.recentIgnorePaths = paths; });
}

- (void)recentStepped:(NSStepper*)sender {
    _recentCount.integerValue = sender.integerValue;
    [self changed:sender];
}

- (void)wsStepped:(NSStepper*)sender {
    _wsMax.integerValue = sender.integerValue;
    [self changed:sender];
}

- (void)clearHiddenRecent:(id)sender {
    AppModel::Get().EditShared([](SharedSettings& s) { s.recentHidden.clear(); });
}

- (void)columnToggled:(NSButton*)sender {
    for (EPWindowController* w in [EPWindowController allWindows])
        [w setColumn:static_cast<int>(sender.tag) visible:sender.state == NSControlStateValueOn];
}

// --- Workspaces ---

- (void)wsMove:(NSInteger)delta {
    const NSInteger row = _wsTable.selectedRow;
    const auto& items = AppModel::Get().Workspaces().items;
    if (row < 0 || row + delta < 0 || row + delta >= static_cast<NSInteger>(items.size())) return;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        if (row + delta < static_cast<NSInteger>(s.items.size()))
            std::swap(s.items[static_cast<size_t>(row)], s.items[static_cast<size_t>(row + delta)]);
    });
    [_wsTable reloadData];
    [_wsTable selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(row + delta)] byExtendingSelection:NO];
}
- (void)wsUp:(id)sender { [self wsMove:-1]; }
- (void)wsDown:(id)sender { [self wsMove:1]; }
- (void)wsDelete:(id)sender {
    const NSInteger row = _wsTable.selectedRow;
    const auto& items = AppModel::Get().Workspaces().items;
    if (row < 0 || row >= static_cast<NSInteger>(items.size())) return;
    const uint64_t id = items[static_cast<size_t>(row)].id;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        s.items.erase(std::remove_if(s.items.begin(), s.items.end(), [&](const Workspace& w) { return w.id == id; }), s.items.end());
    });
}
- (void)wsToggled:(NSButton*)sender {
    const uint64_t id = static_cast<uint64_t>(sender.tag);
    const bool on = sender.state == NSControlStateValueOn;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        if (Workspace* w = s.Find(id)) w->enabled = on;
    });
}

// --- Dock: My Shortcuts ---

- (void)shortcutAdd:(id)sender {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.allowsMultipleSelection = YES;
    [panel beginSheetModalForWindow:self.window
                  completionHandler:^(NSModalResponse r) {
                      if (r != NSModalResponseOK) return;
                      const std::vector<Path> paths = PathsFromURLs(panel.URLs);
                      AppModel::Get().EditShared([&](SharedSettings& s) {
                          for (const Path& p : paths)
                              if (std::find(s.jumpShortcuts.begin(), s.jumpShortcuts.end(), p) == s.jumpShortcuts.end())
                                  s.jumpShortcuts.push_back(p);
                      });
                  }];
}

- (void)shortcutRemove:(id)sender {
    const NSInteger row = _shortcutTable.selectedRow;
    if (row < 0) return;
    AppModel::Get().EditShared([&](SharedSettings& s) {
        if (row < static_cast<NSInteger>(s.jumpShortcuts.size())) s.jumpShortcuts.erase(s.jumpShortcuts.begin() + row);
    });
}

// --- About ---

- (void)copyAbout:(id)sender {
    NSPasteboard* pb = NSPasteboard.generalPasteboard;
    [pb clearContents];
    [pb setString:_aboutText forType:NSPasteboardTypeString];
}

// --- Tags ---

- (void)tagRemove:(id)sender {
    const NSInteger row = _tagTable.selectedRow;
    const auto& tags = AppModel::Get().Tags();
    if (row >= 0 && row < static_cast<NSInteger>(tags.size())) AppModel::Get().ForgetTag(tags[static_cast<size_t>(row)].name);
}

// --- Bảng ---

- (NSInteger)numberOfRowsInTableView:(NSTableView*)table {
    if (table == _wsTable) return static_cast<NSInteger>(AppModel::Get().Workspaces().items.size());
    if (table == _shortcutTable) return static_cast<NSInteger>(AppModel::Get().Shared().jumpShortcuts.size());
    if (table == _tagTable) return static_cast<NSInteger>(AppModel::Get().Tags().size());
    return 0;
}

- (NSView*)tableView:(NSTableView*)table viewForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    const size_t r = static_cast<size_t>(row);
    if (table == _wsTable) {
        const Workspace& w = AppModel::Get().Workspaces().items[r];
        NSButton* b = [NSButton checkboxWithTitle:[NSString stringWithFormat:@"%@  —  %@", NS(w.name), CountText(w.tabs.size(), @"tab")]
                                           target:self
                                           action:@selector(wsToggled:)];
        b.state = w.enabled;
        b.tag = static_cast<NSInteger>(w.id);
        return b;
    }
    NSTableCellView* cell = [[NSTableCellView alloc] init];
    NSTextField* t = [NSTextField labelWithString:@""];
    t.translatesAutoresizingMaskIntoConstraints = NO;
    t.lineBreakMode = NSLineBreakByTruncatingMiddle;
    NSImageView* icon = [[NSImageView alloc] init];
    icon.translatesAutoresizingMaskIntoConstraints = NO;
    [cell addSubview:icon];
    [cell addSubview:t];
    [NSLayoutConstraint activateConstraints:@[
        [icon.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
        [icon.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
        [icon.widthAnchor constraintEqualToConstant:14],
        [icon.heightAnchor constraintEqualToConstant:14],
        [t.leadingAnchor constraintEqualToAnchor:icon.trailingAnchor constant:6],
        [t.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor],
        [t.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
    ]];
    if (table == _shortcutTable) {
        const Path& p = AppModel::Get().Shared().jumpShortcuts[r];
        t.stringValue = DisplayPath(p);
        icon.image = [[EPIconCache shared] iconForPath:p directory:YES size:14];
    } else {
        const macos::FinderTag& tag = AppModel::Get().Tags()[r];
        t.stringValue = NS(tag.name);
        const int color = tag.color;
        icon.image = [NSImage imageWithSize:NSMakeSize(12, 12)
                                    flipped:NO
                             drawingHandler:^BOOL(NSRect rect) {
                                 NSBezierPath* dot = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(rect, 1, 1)];
                                 if (color) {
                                     [EPTagColor(color) setFill];
                                     [dot fill];
                                 } else {
                                     [NSColor.secondaryLabelColor setStroke];
                                     [dot stroke];
                                 }
                                 return YES;
                             }];
    }
    return cell;
}

@end
