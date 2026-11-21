#import "SidebarController.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "AppModel.h"
#include "Format.h"
#include "UiTypes.h"
#include "VirtualFS.h"   // BuildOrder
#include "macos/MacUtil.h"

#import "IconCache.h"
#import "ShellOps.h"
#import "WindowController.h"
#import "PaneController.h"

typedef NS_ENUM(NSInteger, EPNodeKind) {
    EPNodeHeader,
    EPNodePlace,
    EPNodePinned,
    EPNodeWorkspace,
    EPNodeRecent,
    EPNodeComputer,   // gốc "Computer" (thư mục ảo)
    EPNodeVolume,
    EPNodeFolder,     // thư mục trong cây của một volume
    EPNodeTag,
    EPNodeHint,       // dòng chữ mờ ("Loading…", "Drop folders here to pin them")
};

@interface EPSidebarNode : NSObject
@property(nonatomic) EPNodeKind kind;
@property(nonatomic) int section;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* path;   // UTF-8 của Path; nil với tiêu đề / workspace / tag
@property(nonatomic) BOOL directory;
@property(nonatomic) uint64_t workspaceId;
@property(nonatomic, copy) NSString* tagName;
@property(nonatomic) int tagColor;
@property(nonatomic) BOOL ejectable;
@property(nonatomic) BOOL expandable;
@property(nonatomic) BOOL loading;
@property(nonatomic, strong) NSMutableArray<EPSidebarNode*>* children;
@end

@implementation EPSidebarNode
@end

@interface EPSidebarOutline : NSOutlineView
@property(nonatomic, copy) NSMenu* (^menuProvider)(id item);
@property(nonatomic, copy) void (^middleClick)(id item);
@end

@implementation EPSidebarOutline
- (NSMenu*)menuForEvent:(NSEvent*)event {
    const NSInteger row = [self rowAtPoint:[self convertPoint:event.locationInWindow fromView:nil]];
    return self.menuProvider ? self.menuProvider(row >= 0 ? [self itemAtRow:row] : nil) : nil;
}
- (void)otherMouseUp:(NSEvent*)event {
    const NSInteger row = [self rowAtPoint:[self convertPoint:event.locationInWindow fromView:nil]];
    if (event.buttonNumber == 2 && row >= 0 && self.middleClick) self.middleClick([self itemAtRow:row]);
    else [super otherMouseUp:event];
}
@end

namespace {

NSString* SectionTitle(int s) {
    switch (s) {
    case kSectionQuick: return @"Favorites";
    case kSectionPinned: return @"Pinned";
    case kSectionWorkspaces: return @"Workspaces";
    case kSectionRecent: return @"Recent";
    case kSectionComputer: return @"Locations";
    case kSectionTags: return @"Tags";
    default: return @"";
    }
}

NSImage* Symbol(NSString* name) {
    return [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
}

NSImage* TagDot(int color) {
    return [NSImage imageWithSize:NSMakeSize(12, 12)
                          flipped:NO
                   drawingHandler:^BOOL(NSRect r) {
                       NSBezierPath* dot = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(r, 1, 1)];
                       if (color == 0) {
                           [NSColor.secondaryLabelColor setStroke];
                           dot.lineWidth = 1.2;
                           [dot stroke];
                       } else {
                           [EPTagColor(color) setFill];
                           [dot fill];
                       }
                       return YES;
                   }];
}

} // namespace

@interface EPSidebarController () <NSOutlineViewDataSource, NSOutlineViewDelegate>
@end

@implementation EPSidebarController {
    __weak EPWindowController* _owner;
    EPSidebarOutline* _outline;
    NSMutableArray<EPSidebarNode*>* _roots;
    NSMutableDictionary<NSString*, NSArray<NSString*>*>* _treeCache;   // thư mục → tên thư mục con
    NSMutableSet<NSString*>* _expanded;                                // nút cây đang mở (theo path)
    BOOL _reloading;
    NSString* _highlight;
}

- (instancetype)initWithOwner:(EPWindowController*)owner {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        _owner = owner;
        _roots = [NSMutableArray array];
        _treeCache = [NSMutableDictionary dictionary];
        _expanded = [NSMutableSet set];
    }
    return self;
}

- (void)loadView {
    _outline = [[EPSidebarOutline alloc] init];
    _outline.style = NSTableViewStyleSourceList;
    _outline.headerView = nil;
    _outline.floatsGroupRows = NO;
    _outline.rowSizeStyle = NSTableViewRowSizeStyleDefault;
    _outline.indentationPerLevel = 12;
    _outline.autosaveExpandedItems = NO;
    NSTableColumn* col = [[NSTableColumn alloc] initWithIdentifier:@"main"];
    [_outline addTableColumn:col];
    _outline.outlineTableColumn = col;
    _outline.dataSource = self;
    _outline.delegate = self;
    _outline.target = self;
    _outline.action = @selector(clicked:);
    [_outline registerForDraggedTypes:[EPWindowController fileDropTypes]];
    [_outline setDraggingDestinationFeedbackStyle:NSTableViewDraggingDestinationFeedbackStyleSourceList];
    __weak EPSidebarController* weakSelf = self;
    _outline.menuProvider = ^NSMenu*(id item) {
        return [weakSelf menuForNode:item];
    };
    _outline.middleClick = ^(id item) {
        [weakSelf openNode:item newTab:YES];
    };

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.documentView = _outline;
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = NO;
    self.view = scroll;
    [self reload];
}

// ---------------------------------------------------------------------------
// Dữ liệu
// ---------------------------------------------------------------------------

- (EPSidebarNode*)node:(EPNodeKind)kind section:(int)section title:(NSString*)title path:(const Path&)path {
    EPSidebarNode* n = [[EPSidebarNode alloc] init];
    n.kind = kind;
    n.section = section;
    n.title = title;
    n.path = path.Empty() ? nil : NS(path.Str());
    n.directory = YES;
    return n;
}

- (EPSidebarNode*)hint:(NSString*)text section:(int)section {
    EPSidebarNode* n = [self node:EPNodeHint section:section title:text path:Path()];
    n.directory = NO;
    return n;
}

// Con của một nút cây (volume / thư mục): từ cache, hoặc "Loading…" và nạp nền.
- (void)fillTreeChildren:(EPSidebarNode*)node {
    NSArray<NSString*>* names = _treeCache[node.path];
    node.children = [NSMutableArray array];
    if (!names) {
        [node.children addObject:[self hint:@"Loading…" section:node.section]];
        node.loading = YES;
        return;
    }
    node.loading = NO;
    const Path base(U8(node.path));
    for (NSString* name in names) {
        const Path child = base.Join(U8(name));
        EPSidebarNode* c = [self node:EPNodeFolder section:node.section title:name path:child];
        c.expandable = YES;
        if (_treeCache[c.path] || [_expanded containsObject:c.path]) [self fillTreeChildren:c];
        else c.children = [NSMutableArray arrayWithObject:[self hint:@"Loading…" section:node.section]];
        [node.children addObject:c];
    }
    if (names.count == 0) node.expandable = NO;
}

- (void)loadTree:(EPSidebarNode*)node {
    if (!node.path || _treeCache[node.path]) return;
    NSString* key = node.path;
    const Path dir(U8(key));
    __weak EPSidebarController* weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        auto snap = AppModel::Get().fs.Enumerate(dir, CancellationToken{});
        NSMutableArray<NSString*>* names = [NSMutableArray array];
        if (snap) {
            for (uint32_t i : BuildOrder(*snap, SortSpec{}, FilterSpec{})) {
                const FileEntry& e = snap->entries[i];
                if (e.IsDirectory() && !e.IsHidden() && !(e.flags & EntryFlag_Symlink)) [names addObject:NS(snap->Name(e))];
            }
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            EPSidebarController* s = weakSelf;
            if (!s) return;
            s->_treeCache[key] = names;
            [s reloadNodesWithPath:key];
        });
    });
}

- (void)reloadNodesWithPath:(NSString*)path {
    // Tìm nút có path này (có thể nhiều: Favorites và cây) và nạp lại con của nó.
    NSMutableArray<EPSidebarNode*>* stack = [NSMutableArray arrayWithArray:_roots];
    while (stack.count) {
        EPSidebarNode* n = stack.lastObject;
        [stack removeLastObject];
        if ((n.kind == EPNodeVolume || n.kind == EPNodeFolder) && [n.path isEqualToString:path]) {
            [self fillTreeChildren:n];
            _reloading = YES;
            [_outline reloadItem:n reloadChildren:YES];
            if ([_expanded containsObject:path]) [_outline expandItem:n];
            _reloading = NO;
        }
        if (n.children) [stack addObjectsFromArray:n.children];
    }
}

- (void)reload {
    if (!self.isViewLoaded) return;
    EPWindowController* owner = _owner;
    AppModel& m = AppModel::Get();
    const SharedSettings& shared = m.Shared();
    NSMutableArray<EPSidebarNode*>* roots = [NSMutableArray array];

    auto section = [&](int s) {
        EPSidebarNode* h = [self node:EPNodeHeader section:s title:SectionTitle(s) path:Path()];
        h.children = [NSMutableArray array];
        [roots addObject:h];
        return h;
    };

    EPSidebarNode* quick = section(kSectionQuick);
    for (const KnownPlace& p : m.Places()) [quick.children addObject:[self node:EPNodePlace section:kSectionQuick title:NS(p.name) path:p.path]];

    EPSidebarNode* pinned = section(kSectionPinned);
    for (const Path& p : shared.pinned)
        [pinned.children addObject:[self node:EPNodePinned section:kSectionPinned title:TabTitle(p) path:p]];
    if (shared.pinned.empty()) [pinned.children addObject:[self hint:@"Drop folders here to pin them" section:kSectionPinned]];

    if (shared.workspacesEnabled) {
        EPSidebarNode* ws = section(kSectionWorkspaces);
        for (const Workspace& w : m.Workspaces().items) {
            if (!w.enabled) continue;
            EPSidebarNode* n = [self node:EPNodeWorkspace section:kSectionWorkspaces title:NS(w.name) path:Path()];
            n.workspaceId = w.id;
            n.directory = NO;
            [ws.children addObject:n];
        }
        if (ws.children.count == 0) [ws.children addObject:[self hint:@"Save tabs with the 💾 button" section:kSectionWorkspaces]];
    }

    EPSidebarNode* recent = section(kSectionRecent);
    for (const KnownPlace& p : m.Recent()) {
        EPSidebarNode* n = [self node:EPNodeRecent section:kSectionRecent title:NS(p.name) path:p.path];
        n.directory = p.directory;
        [recent.children addObject:n];
    }

    EPSidebarNode* locations = section(kSectionComputer);
    EPSidebarNode* computer = [self node:EPNodeComputer section:kSectionComputer title:@"Computer" path:macos::ComputerPath()];
    [locations.children addObject:computer];
    for (const DriveInfo& d : m.Drives()) {
        EPSidebarNode* v = [self node:EPNodeVolume section:kSectionComputer title:NS(d.displayName) path:d.root];
        v.ejectable = d.usb || d.kind == VolumeKind::Removable || d.kind == VolumeKind::Network;
        v.expandable = YES;
        [self fillTreeChildren:v];
        [locations.children addObject:v];
    }

    EPSidebarNode* tags = section(kSectionTags);
    for (const macos::FinderTag& t : m.Tags()) {
        EPSidebarNode* n = [self node:EPNodeTag section:kSectionTags title:NS(t.name) path:macos::TagPath(t.name)];
        n.tagName = NS(t.name);
        n.tagColor = t.color;
        [tags.children addObject:n];
    }

    _roots = roots;
    _reloading = YES;
    [_outline reloadData];
    const uint32_t collapsed = owner ? owner.sidebarCollapsed : (1u << kSectionRecent);
    for (EPSidebarNode* h in _roots) {
        if (!(collapsed & (1u << h.section))) [_outline expandItem:h];
    }
    // Mở lại các nút cây đang mở (từ trên xuống).
    NSMutableArray<EPSidebarNode*>* queue = [NSMutableArray arrayWithObject:locations];
    while (queue.count) {
        EPSidebarNode* n = queue.firstObject;
        [queue removeObjectAtIndex:0];
        for (EPSidebarNode* c in n.children) {
            if ((c.kind == EPNodeVolume || c.kind == EPNodeFolder) && [_expanded containsObject:c.path]) {
                [_outline expandItem:c];
                [self loadTree:c];
                [queue addObject:c];
            }
        }
    }
    _reloading = NO;
    if (_highlight) [self highlightPath:Path(U8(_highlight))];
}

- (void)highlightPath:(const Path&)path {
    _highlight = NS(path.Str());
    if (!self.isViewLoaded) return;
    const Utf8 key = macos::PathKeyOf(path);
    NSInteger best = -1;
    for (NSInteger r = 0; r < _outline.numberOfRows; ++r) {
        EPSidebarNode* n = [_outline itemAtRow:r];
        if (!n.path || n.kind == EPNodeRecent || n.kind == EPNodeHint) continue;
        if (macos::PathKeyOf(Path(U8(n.path))) == key) {
            best = r;
            break;
        }
    }
    _reloading = YES;
    if (best >= 0) [_outline selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(best)] byExtendingSelection:NO];
    else [_outline deselectAll:nil];
    _reloading = NO;
}

// ---------------------------------------------------------------------------
// NSOutlineView
// ---------------------------------------------------------------------------

- (NSInteger)outlineView:(NSOutlineView*)outlineView numberOfChildrenOfItem:(id)item {
    if (!item) return static_cast<NSInteger>(_roots.count);
    return static_cast<NSInteger>(((EPSidebarNode*)item).children.count);
}

- (id)outlineView:(NSOutlineView*)outlineView child:(NSInteger)index ofItem:(id)item {
    NSArray* list = item ? ((EPSidebarNode*)item).children : _roots;
    return list[static_cast<NSUInteger>(index)];
}

- (BOOL)outlineView:(NSOutlineView*)outlineView isItemExpandable:(id)item {
    EPSidebarNode* n = item;
    return n.kind == EPNodeHeader || n.expandable;
}

- (BOOL)outlineView:(NSOutlineView*)outlineView isGroupItem:(id)item {
    return ((EPSidebarNode*)item).kind == EPNodeHeader;
}

- (BOOL)outlineView:(NSOutlineView*)outlineView shouldSelectItem:(id)item {
    const EPNodeKind k = ((EPSidebarNode*)item).kind;
    return k != EPNodeHeader && k != EPNodeHint;
}

- (NSView*)outlineView:(NSOutlineView*)outlineView viewForTableColumn:(NSTableColumn*)col item:(id)item {
    EPSidebarNode* n = item;
    if (n.kind == EPNodeHeader) {
        NSTableCellView* cell = [outlineView makeViewWithIdentifier:@"HeaderCell" owner:self];
        if (!cell) {
            cell = [[NSTableCellView alloc] init];
            cell.identifier = @"HeaderCell";
            NSTextField* t = [NSTextField labelWithString:@""];
            t.translatesAutoresizingMaskIntoConstraints = NO;
            t.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
            t.textColor = NSColor.secondaryLabelColor;
            [cell addSubview:t];
            cell.textField = t;
            [NSLayoutConstraint activateConstraints:@[
                [t.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
                [t.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            ]];
        }
        cell.textField.stringValue = n.title;
        return cell;
    }
    NSTableCellView* cell = [outlineView makeViewWithIdentifier:@"DataCell" owner:self];
    NSButton* eject = nil;
    if (!cell) {
        cell = [[NSTableCellView alloc] init];
        cell.identifier = @"DataCell";
        NSImageView* icon = [[NSImageView alloc] init];
        icon.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField* t = [NSTextField labelWithString:@""];
        t.translatesAutoresizingMaskIntoConstraints = NO;
        t.lineBreakMode = NSLineBreakByTruncatingTail;
        [t setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
        eject = [NSButton buttonWithImage:Symbol(@"eject.fill") target:self action:@selector(ejectClicked:)];
        eject.bordered = NO;
        eject.translatesAutoresizingMaskIntoConstraints = NO;
        eject.identifier = @"eject";
        eject.toolTip = @"Eject";
        [cell addSubview:icon];
        [cell addSubview:t];
        [cell addSubview:eject];
        cell.imageView = icon;
        cell.textField = t;
        [NSLayoutConstraint activateConstraints:@[
            [icon.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
            [icon.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            [icon.widthAnchor constraintEqualToConstant:16],
            [icon.heightAnchor constraintEqualToConstant:16],
            [t.leadingAnchor constraintEqualToAnchor:icon.trailingAnchor constant:6],
            [t.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            [eject.leadingAnchor constraintGreaterThanOrEqualToAnchor:t.trailingAnchor constant:4],
            [eject.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-4],
            [eject.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            [eject.widthAnchor constraintEqualToConstant:16],
        ]];
    } else {
        for (NSView* v in cell.subviews)
            if ([v.identifier isEqualToString:@"eject"]) eject = (NSButton*)v;
    }
    cell.textField.stringValue = n.title ?: @"";
    cell.textField.textColor = n.kind == EPNodeHint ? NSColor.tertiaryLabelColor : NSColor.labelColor;
    cell.textField.font = n.kind == EPNodeHint ? [NSFont systemFontOfSize:11] : [NSFont systemFontOfSize:13];
    eject.hidden = !n.ejectable;
    eject.tag = [outlineView rowForItem:item];
    cell.toolTip = n.path && !macos::IsVirtual(Path(U8(n.path))) ? n.path : nil;

    NSImage* image = nil;
    switch (n.kind) {
    case EPNodeHint: image = nil; break;
    case EPNodeWorkspace: image = Symbol(@"rectangle.stack"); break;
    case EPNodeTag: image = TagDot(n.tagColor); break;
    case EPNodeComputer: image = [NSImage imageNamed:NSImageNameComputer]; break;
    case EPNodeRecent:
        image = [[EPIconCache shared] iconForPath:Path(U8(n.path)) directory:n.directory size:16];
        break;
    default: image = [[EPIconCache shared] iconForPath:Path(U8(n.path)) directory:YES size:16]; break;
    }
    if (n.kind == EPNodeWorkspace) {
        const Workspace* w = AppModel::Get().Workspaces().Find(n.workspaceId);
        if (w) {
            NSMutableArray* names = [NSMutableArray array];
            for (const SessionTab& t : w->tabs) [names addObject:TabTitle(t.path)];
            cell.toolTip = [NSString stringWithFormat:@"%@: %@", CountText(w->tabs.size(), @"tab"),
                                                      [names componentsJoinedByString:@", "]];
        }
    }
    cell.imageView.image = image;
    return cell;
}

- (void)outlineViewItemDidExpand:(NSNotification*)note {
    if (_reloading) return;
    EPSidebarNode* n = note.userInfo[@"NSObject"];
    if (n.kind == EPNodeHeader) {
        _owner.sidebarCollapsed = _owner.sidebarCollapsed & ~(1u << n.section);
    } else if (n.path) {
        [_expanded addObject:n.path];
        [self loadTree:n];
    }
}

- (void)outlineViewItemDidCollapse:(NSNotification*)note {
    if (_reloading) return;
    EPSidebarNode* n = note.userInfo[@"NSObject"];
    if (n.kind == EPNodeHeader) _owner.sidebarCollapsed = _owner.sidebarCollapsed | (1u << n.section);
    else if (n.path) [_expanded removeObject:n.path];
}

// ---------------------------------------------------------------------------
// Bấm / mở
// ---------------------------------------------------------------------------

- (void)clicked:(id)sender {
    if (_reloading) return;
    const NSInteger row = _outline.clickedRow;
    if (row < 0) return;
    const BOOL newTab = (NSApp.currentEvent.modifierFlags & NSEventModifierFlagCommand) != 0;
    [self openNode:[_outline itemAtRow:row] newTab:newTab];
}

- (void)openNode:(EPSidebarNode*)n newTab:(BOOL)newTab {
    EPWindowController* owner = _owner;
    if (!n || !owner) return;
    switch (n.kind) {
    case EPNodeHeader:
    case EPNodeHint: return;
    case EPNodeWorkspace: [owner openWorkspace:n.workspaceId newWindow:newTab]; return;
    case EPNodeRecent:
        if (!n.directory) {   // file: mở thư mục chứa và chọn sẵn file
            [owner revealPath:Path(U8(n.path))];
            return;
        }
        break;
    default: break;
    }
    if (!n.path) return;
    const Path p(U8(n.path));
    if (newTab) [owner openTab:p side:owner.activeSide activate:YES];
    else [owner navigateActive:p];
    [[owner paneFor:owner.activeSide] focusList];
}

- (void)ejectClicked:(NSButton*)sender {
    EPSidebarNode* n = [_outline itemAtRow:sender.tag];
    if (n.path) [_owner ejectVolume:Path(U8(n.path))];
}

// ---------------------------------------------------------------------------
// Menu chuột phải
// ---------------------------------------------------------------------------

- (NSMenuItem*)add:(NSMenu*)menu title:(NSString*)title action:(SEL)action node:(EPSidebarNode*)n {
    NSMenuItem* item = [menu addItemWithTitle:title action:action keyEquivalent:@""];
    item.target = self;
    item.representedObject = n;
    return item;
}

- (NSMenu*)menuForNode:(EPSidebarNode*)n {
    EPWindowController* owner = _owner;
    if (!n || !owner || n.kind == EPNodeHeader || n.kind == EPNodeHint) return nil;
    if (n.kind == EPNodeWorkspace) {
        NSPoint p = [_outline convertPoint:[_outline.window mouseLocationOutsideOfEventStream] fromView:nil];
        [owner showWorkspaceMenu:n.workspaceId at:p inView:_outline];
        return nil;
    }
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    const Path path(U8(n.path));
    if (n.kind == EPNodeRecent && !n.directory) {
        [self add:menu title:@"Open" action:@selector(menuOpenFile:) node:n];
        [self add:menu title:@"Show in Enclosing Folder" action:@selector(menuOpen:) node:n];
    } else {
        [self add:menu title:@"Open" action:@selector(menuOpen:) node:n];
        [self add:menu title:@"Open in New Tab" action:@selector(menuOpenNewTab:) node:n];
        if (owner.dualPane) [self add:menu title:@"Open in Other Pane" action:@selector(menuOpenOtherPane:) node:n];
    }
    if (!macos::IsVirtual(path)) {
        [menu addItem:[NSMenuItem separatorItem]];
        [self add:menu title:@"Show in Finder" action:@selector(menuReveal:) node:n];
        [self add:menu title:@"Copy Path" action:@selector(menuCopyPath:) node:n];
        if (n.kind == EPNodePinned) {
            [self add:menu title:@"Unpin from Sidebar" action:@selector(menuUnpin:) node:n];
        } else if (n.directory && n.kind != EPNodeVolume) {
            [self add:menu title:@"Pin to Sidebar" action:@selector(menuPin:) node:n];
        }
    }
    if (n.kind == EPNodeRecent) [self add:menu title:@"Remove from Recent" action:@selector(menuHideRecent:) node:n];
    if (n.kind == EPNodeVolume) {
        const DriveInfo* d = AppModel::Get().DriveFor(path);
        if (n.ejectable) [self add:menu title:[NSString stringWithFormat:@"Eject “%@”", n.title] action:@selector(menuEject:) node:n];
        if (d && d->usb) [self add:menu title:@"Erase… (Disk Utility)" action:@selector(menuErase:) node:n];
        [self add:menu title:@"Get Info" action:@selector(menuInfo:) node:n];
    }
    if (n.kind == EPNodeTag) {
        const auto standard = macos::StandardTags();
        const Utf8 name = U8(n.tagName);
        const bool isStandard = std::any_of(standard.begin(), standard.end(), [&](const macos::FinderTag& t) { return t.name == name; });
        if (!isStandard) [self add:menu title:@"Remove from Sidebar" action:@selector(menuForgetTag:) node:n];
    }
    return menu;
}

- (void)menuOpen:(NSMenuItem*)item {
    EPSidebarNode* n = item.representedObject;
    if (n.kind == EPNodeRecent && !n.directory) [_owner revealPath:Path(U8(n.path))];
    else [self openNode:n newTab:NO];
}
- (void)menuOpenFile:(NSMenuItem*)item {
    EPSidebarNode* n = item.representedObject;
    [_owner openPaths:std::vector<Path>{Path(U8(n.path))} inNewTab:NO];
}
- (void)menuOpenNewTab:(NSMenuItem*)item { [self openNode:item.representedObject newTab:YES]; }
- (void)menuOpenOtherPane:(NSMenuItem*)item {
    EPSidebarNode* n = item.representedObject;
    const PaneSide other = _owner.activeSide == PaneSide::Left ? PaneSide::Right : PaneSide::Left;
    [_owner openTab:Path(U8(n.path)) side:other activate:YES];
}
- (void)menuReveal:(NSMenuItem*)item {
    EPSidebarNode* n = item.representedObject;
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:n.path] ]];
}
- (void)menuCopyPath:(NSMenuItem*)item {
    EPSidebarNode* n = item.representedObject;
    [[NSPasteboard generalPasteboard] clearContents];
    [[NSPasteboard generalPasteboard] setString:n.path forType:NSPasteboardTypeString];
}
- (void)menuPin:(NSMenuItem*)item { [_owner pinFolder:Path(U8(((EPSidebarNode*)item.representedObject).path))]; }
- (void)menuUnpin:(NSMenuItem*)item { [_owner unpinFolder:Path(U8(((EPSidebarNode*)item.representedObject).path))]; }
- (void)menuHideRecent:(NSMenuItem*)item { AppModel::Get().HideRecent(Path(U8(((EPSidebarNode*)item.representedObject).path))); }
- (void)menuEject:(NSMenuItem*)item { [_owner ejectVolume:Path(U8(((EPSidebarNode*)item.representedObject).path))]; }
- (void)menuErase:(NSMenuItem*)item { EPOpenDiskUtility(); }
- (void)menuInfo:(NSMenuItem*)item {
    EPShowInfo(self.view.window, Path(U8(((EPSidebarNode*)item.representedObject).path)));
}
- (void)menuForgetTag:(NSMenuItem*)item { AppModel::Get().ForgetTag(U8(((EPSidebarNode*)item.representedObject).tagName)); }

// ---------------------------------------------------------------------------
// Thả file
// ---------------------------------------------------------------------------

- (NSDragOperation)outlineView:(NSOutlineView*)outlineView
                  validateDrop:(id<NSDraggingInfo>)info
                  proposedItem:(id)item
            proposedChildIndex:(NSInteger)index {
    EPSidebarNode* n = item;
    if (!n) return NSDragOperationNone;
    // Thả vào mục Pinned (tiêu đề hoặc giữa các mục ghim): ghim thư mục.
    if (n.section == kSectionPinned && (n.kind == EPNodeHeader || index != NSOutlineViewDropOnItemIndex)) {
        EPSidebarNode* header = nil;
        for (EPSidebarNode* r in _roots)
            if (r.section == kSectionPinned) header = r;
        [outlineView setDropItem:header dropChildIndex:NSOutlineViewDropOnItemIndex];
        return [_owner dropOperationFor:info targetDir:Path()];
    }
    if (index != NSOutlineViewDropOnItemIndex) return NSDragOperationNone;
    if (n.kind == EPNodeTag) {
        NSArray* urls = [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                               options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        return urls.count ? NSDragOperationLink : NSDragOperationNone;
    }
    if (!n.path || !n.directory || n.kind == EPNodeRecent || n.kind == EPNodeComputer) return NSDragOperationNone;
    return [_owner dropOperationFor:info targetDir:Path(U8(n.path))];
}

- (BOOL)outlineView:(NSOutlineView*)outlineView acceptDrop:(id<NSDraggingInfo>)info item:(id)item childIndex:(NSInteger)index {
    EPSidebarNode* n = item;
    if (!n) return NO;
    if (n.kind == EPNodeHeader && n.section == kSectionPinned) return [_owner performDrop:info targetDir:Path()];
    if (n.kind == EPNodeTag) {
        NSArray<NSURL*>* urls = [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                                       options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
        macos::FinderTag tag{U8(n.tagName), n.tagColor};
        [_owner applyTag:tag toPaths:PathsFromURLs(urls) add:YES];
        return urls.count > 0;
    }
    if (!n.path) return NO;
    return [_owner performDrop:info targetDir:Path(U8(n.path))];
}

@end
