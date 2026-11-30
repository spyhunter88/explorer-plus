#import "WindowController.h"

#import <Quartz/Quartz.h>   // QLPreviewView, QLPreviewPanel

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <memory>

#include "AppModel.h"
#include "Archive.h"
#include "FileNames.h"
#include "Format.h"
#include "MacAppHost.h"
#include "Selection.h"
#include "macos/MacUtil.h"

#import "AppDelegate.h"
#import "Dialogs.h"
#import "IconCache.h"
#import "JobsView.h"
#import "PaneController.h"
#import "SearchWindow.h"
#import "ShellOps.h"
#import "SidebarController.h"
#import "TabBarView.h"

namespace {

NSMutableArray<EPWindowController*>* g_windows = [[NSMutableArray alloc] init];

// Clipboard "cắt" dùng chung mọi cửa sổ: hợp lệ khi changeCount của pasteboard còn đúng lần ghi của app.
std::vector<Path> g_cutPaths;
NSInteger         g_cutChange = -1;
NSPasteboardType const kCutMarker = @"com.explorerplus.cut";

NSString* ToolId(NSString* name) { return [@"ep." stringByAppendingString:name]; }

NSArray<NSString*>* Strings(const std::vector<Path>& paths) {
    NSMutableArray* out = [NSMutableArray arrayWithCapacity:paths.size()];
    for (const Path& p : paths) [out addObject:NS(p.Str())];
    return out;
}

std::vector<Path> PathsOf(id represented) {
    std::vector<Path> out;
    if ([represented isKindOfClass:[NSArray class]])
        for (NSString* s in (NSArray*)represented) out.push_back(Path(U8(s)));
    else if ([represented isKindOfClass:[NSString class]])
        out.push_back(Path(U8(represented)));
    return out;
}

bool IsDir(const Path& p) {
    if (macos::IsVirtual(p)) return true;
    auto st = AppModel::Get().fs.Stat(p);
    return st && (st->flags & EntryFlag_Directory);
}

constexpr NSInteger kViewTagBase = 100;   // menu Kiểu xem: tag = 100 + ViewMode

} // namespace

@interface EPWindowController () <QLPreviewPanelDataSource, QLPreviewPanelDelegate, NSMenuDelegate>
@end

@implementation EPWindowController {
    std::unique_ptr<MacAppHost>    _host;
    std::unique_ptr<AppController> _app;
    TabManager*                    _tabs;
    EPPaneController*              _panes[2];
    EPSidebarController*           _sidebar;
    NSSplitView*                   _mainSplit;
    NSSplitView*                   _paneSplit;
    NSView*                        _previewHost;
    QLPreviewView*                 _preview;
    NSTextField*                   _previewInfo;
    EPJobsView*                    _jobsView;
    NSTimer*                       _jobTimer;
    std::map<JobId, NSString*>     _jobTitles;
    std::map<JobId, std::chrono::steady_clock::time_point> _finishedAt;
    std::deque<std::pair<ConflictRequest, ConflictReply>> _conflicts;
    BOOL                           _conflictOpen;
    BOOL                           _backgroundMode;
    BOOL                           _closing;

    ViewMode         _viewMode;
    BOOL             _showHidden, _showExtensions, _dualPane, _showSidebar, _showPreview;
    std::vector<int> _columns;
    float            _colWidth[kColumnCount];
    float            _previewWidth;
    uint32_t         _sidebarCollapsed;
    std::optional<uint64_t> _currentWorkspace;
    std::optional<NSRect> _startFrame;
    BOOL             _startZoomed;

    // Toolbar
    NSSegmentedControl* _viewControl;
    NSButton* _extButton;
    NSButton* _hiddenButton;
    NSButton* _previewButton;
    NSButton* _dualButton;
    NSButton* _sidebarButton;
}

+ (NSArray<EPWindowController*>*)allWindows { return [g_windows copy]; }

+ (EPWindowController*)frontmost {
    for (NSWindow* w in NSApp.orderedWindows)
        for (EPWindowController* c in g_windows)
            if (c.window == w && w.visible) return c;
    for (EPWindowController* c in g_windows)
        if (c.window.visible) return c;
    return nil;
}

- (AppController*)app { return _app.get(); }
- (TabManager*)tabs { return _app ? _tabs : nullptr; }
- (ViewMode)viewMode { return _viewMode; }
- (BOOL)showHidden { return _showHidden; }
- (BOOL)showExtensions { return _showExtensions; }
- (BOOL)dualPane { return _dualPane; }
- (const std::vector<int>&)columns { return _columns; }
- (float)columnWidth:(int)c { return c >= 0 && c < kColumnCount ? _colWidth[c] : 0; }
- (uint32_t)sidebarCollapsed { return _sidebarCollapsed; }
- (void)setSidebarCollapsed:(uint32_t)v { _sidebarCollapsed = v; }

// ---------------------------------------------------------------------------
// Tạo
// ---------------------------------------------------------------------------

- (instancetype)initWithSession:(const Session*)session
                           tabs:(const std::vector<SessionTab>&)extraTabs
                      workspace:(uint64_t)workspaceId
                          frame:(std::optional<NSRect>)frame {
    NSWindow* window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 1280, 800)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                            NSWindowStyleMaskResizable | NSWindowStyleMaskUnifiedTitleAndToolbar
                    backing:NSBackingStoreBuffered
                      defer:NO];
    if (!(self = [super initWithWindow:window])) return nil;
    window.delegate = self;
    window.tabbingMode = NSWindowTabbingModeDisallowed;   // tab riêng của app trong từng panel
    window.minSize = NSMakeSize(640, 400);
    window.releasedWhenClosed = NO;
    window.title = @"ExplorerPlus";

    // Mặc định: như bản Windows; có phiên thì khôi phục.
    _viewMode = ViewMode::Details;
    _showExtensions = YES;
    _showSidebar = YES;
    _columns = {kColName, kColType, kColSize, kColModified, kColTags};
    for (float& w : _colWidth) w = 0;
    _previewWidth = 320;
    _sidebarCollapsed = 1u << kSectionRecent;
    if (session) {
        _viewMode = static_cast<ViewMode>(std::clamp(session->viewMode, 0, 3));
        _showHidden = session->showHidden;
        _showExtensions = session->showExtensions;
        _dualPane = session->dualPane;
        _showSidebar = session->showSidebar;
        _showPreview = session->showPreview;
        for (int c = 0; c < 4; ++c)
            if (session->columnWidths[c] >= 40) _colWidth[c] = session->columnWidths[c];
        if (session->columnOrder) {
            std::vector<int> order{kColName};
            for (int c : *session->columnOrder)
                if (c > kColName && c < kColumnCount && std::find(order.begin(), order.end(), c) == order.end())
                    order.push_back(c);
            _columns = std::move(order);
        }
        if (session->previewWidth >= 200) _previewWidth = session->previewWidth;
        if (session->sidebarCollapsed) _sidebarCollapsed = *session->sidebarCollapsed & ((1u << kSectionCount) - 1);
        if (session->placement && !frame) {
            const WindowPlacement& p = *session->placement;
            // Mac: left/top = gốc toạ độ màn hình (góc dưới trái), right/bottom = left + rộng / top + cao.
            NSRect r = NSMakeRect(p.left, p.top, p.right - p.left, p.bottom - p.top);
            for (NSScreen* s in NSScreen.screens)
                if (NSIntersectsRect(s.visibleFrame, r) && r.size.width >= 400 && r.size.height >= 300) _startFrame = r;
            _startZoomed = p.showCmd == 3;
        }
    }
    if (frame) _startFrame = frame;

    __weak EPWindowController* weakSelf = self;
    _host = std::make_unique<MacAppHost>([weakSelf] { [weakSelf render]; });
    AppControllerOptions options;
    options.tabs.sortForFolder = [](const Path& dir) { return AppModel::Get().SortForFolder(dir); };
    AppModel& m = AppModel::Get();
    _app = std::make_unique<AppController>(m.fs, m.watcher, *_host, &m.laneLock, options);
    _tabs = &_app->Tabs();
    _app->Jobs()->SetConflictHandler([weakSelf](const ConflictRequest& r, ConflictReply reply) {
        EPWindowController* s = weakSelf;
        if (!s) {
            reply(ConflictDecision{ConflictAction::CancelJob, true});
            return;
        }
        [s enqueueConflict:r reply:std::move(reply)];
    });

    [self buildContent];
    [self buildToolbar];

    // Tab: phiên (hoặc workspace), rồi các đường dẫn được truyền vào.
    std::vector<SessionTab> start = session ? session->tabs : std::vector<SessionTab>{};
    if (workspaceId) {
        if (const Workspace* w = m.Workspaces().Find(workspaceId)) {
            start = w->tabs;
            _dualPane = std::any_of(start.begin(), start.end(), [](const SessionTab& t) { return t.side == PaneSide::Right; });
            _currentWorkspace = w->id;
        }
    }
    std::optional<TabId> active[2];
    for (const SessionTab& t : start) {
        const TabId id = [self addTab:t.side path:t.path];
        if (t.active) active[static_cast<int>(t.side)] = id;
    }
    const Path home = m.env.HomeDirectory();
    if (_tabs->State().Pane(PaneSide::Left).tabs.empty() && extraTabs.empty()) [self addTab:PaneSide::Left path:home];
    if (_dualPane && _tabs->State().Pane(PaneSide::Right).tabs.empty()) [self addTab:PaneSide::Right path:home];
    for (int s = 0; s < 2; ++s)
        if (active[s]) _tabs->ActivateTab(*active[s]);
    _tabs->SetActivePane(_dualPane && session ? session->activePane : PaneSide::Left);
    for (const SessionTab& t : extraTabs) [self openTab:t.path side:t.side activate:YES];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(modelChanged:)
                                                 name:kEPModelChangedNotification
                                               object:nil];
    [g_windows addObject:self];
    [self applyLayoutVisibility];
    return self;
}

- (TabId)addTab:(PaneSide)side path:(const Path&)path {
    const TabId id = _tabs->NewTab(side, path);
    if (_showHidden) {
        FilterSpec f;
        f.showHidden = true;
        _tabs->SetFilter(id, f);
    }
    return id;
}

- (void)showWindow:(id)sender {
    if (_startFrame) [self.window setFrame:*_startFrame display:NO];
    else [self.window center];
    [super showWindow:sender];
    if (_startZoomed && !self.window.zoomed) [self.window zoom:nil];
    _startFrame.reset();
    _startZoomed = NO;
    // Vị trí vạch chia sau khi cửa sổ có kích thước thật.
    dispatch_async(dispatch_get_main_queue(), ^{
        [self applySplitPositions];
        [[self paneFor:[self activeSide]] focusList];
    });
}

- (void)buildContent {
    _panes[0] = [[EPPaneController alloc] initWithOwner:self side:PaneSide::Left];
    _panes[1] = [[EPPaneController alloc] initWithOwner:self side:PaneSide::Right];
    _sidebar = [[EPSidebarController alloc] initWithOwner:self];

    _paneSplit = [[NSSplitView alloc] init];
    _paneSplit.vertical = YES;
    _paneSplit.dividerStyle = NSSplitViewDividerStyleThin;
    _paneSplit.delegate = self;
    [_paneSplit addArrangedSubview:_panes[0].view];
    [_paneSplit addArrangedSubview:_panes[1].view];

    _previewHost = [[NSView alloc] init];
    _preview = [[QLPreviewView alloc] initWithFrame:NSMakeRect(0, 0, 300, 400) style:QLPreviewViewStyleNormal];
    _preview.autostarts = YES;
    _preview.shouldCloseWithWindow = NO;
    _preview.translatesAutoresizingMaskIntoConstraints = NO;
    _previewInfo = [NSTextField wrappingLabelWithString:@""];
    _previewInfo.font = [NSFont systemFontOfSize:11];
    _previewInfo.textColor = NSColor.secondaryLabelColor;
    _previewInfo.translatesAutoresizingMaskIntoConstraints = NO;
    [_previewHost addSubview:_preview];
    [_previewHost addSubview:_previewInfo];
    [NSLayoutConstraint activateConstraints:@[
        [_preview.leadingAnchor constraintEqualToAnchor:_previewHost.leadingAnchor],
        [_preview.trailingAnchor constraintEqualToAnchor:_previewHost.trailingAnchor],
        [_preview.topAnchor constraintEqualToAnchor:_previewHost.topAnchor],
        [_previewInfo.topAnchor constraintEqualToAnchor:_preview.bottomAnchor constant:6],
        [_previewInfo.leadingAnchor constraintEqualToAnchor:_previewHost.leadingAnchor constant:10],
        [_previewInfo.trailingAnchor constraintEqualToAnchor:_previewHost.trailingAnchor constant:-10],
        [_previewInfo.bottomAnchor constraintEqualToAnchor:_previewHost.bottomAnchor constant:-8],
    ]];

    _mainSplit = [[NSSplitView alloc] init];
    _mainSplit.vertical = YES;
    _mainSplit.dividerStyle = NSSplitViewDividerStyleThin;
    _mainSplit.delegate = self;
    _mainSplit.translatesAutoresizingMaskIntoConstraints = NO;
    [_mainSplit addArrangedSubview:_sidebar.view];
    [_mainSplit addArrangedSubview:_paneSplit];
    [_mainSplit addArrangedSubview:_previewHost];
    [_mainSplit setHoldingPriority:260 forSubviewAtIndex:0];
    [_mainSplit setHoldingPriority:200 forSubviewAtIndex:1];
    [_mainSplit setHoldingPriority:260 forSubviewAtIndex:2];

    _jobsView = [[EPJobsView alloc] initWithFrame:NSZeroRect];
    _jobsView.translatesAutoresizingMaskIntoConstraints = NO;
    _jobsView.hidden = YES;
    __weak EPWindowController* weakSelf = self;
    _jobsView.onPause = [weakSelf](JobId id, bool pause) {
        EPWindowController* s = weakSelf;
        if (!s || !s->_app || !s->_app->Jobs()) return;
        if (pause) s->_app->Jobs()->Pause(id);
        else s->_app->Jobs()->Resume(id);
        [s updateJobs];
    };
    _jobsView.onCancel = [weakSelf](JobId id) {
        EPWindowController* s = weakSelf;
        if (s && s->_app && s->_app->Jobs()) s->_app->Jobs()->Cancel(id);
    };

    NSStackView* root = [NSStackView stackViewWithViews:@[ _mainSplit, _jobsView ]];
    root.orientation = NSUserInterfaceLayoutOrientationVertical;
    root.spacing = 0;
    [NSLayoutConstraint activateConstraints:@[
        [_mainSplit.widthAnchor constraintEqualToAnchor:root.widthAnchor],
        [_jobsView.widthAnchor constraintEqualToAnchor:root.widthAnchor],
    ]];
    self.window.contentView = root;
}

- (void)applySplitPositions {
    const CGFloat total = _mainSplit.bounds.size.width;
    if (_showSidebar) [_mainSplit setPosition:200 ofDividerAtIndex:0];
    if (_showPreview) {
        const CGFloat w = std::clamp<CGFloat>(_previewWidth, 200, total * 0.6);
        [_mainSplit setPosition:total - w ofDividerAtIndex:_mainSplit.arrangedSubviews.count - 2];
    }
    if (_dualPane) [_paneSplit setPosition:_paneSplit.bounds.size.width / 2 ofDividerAtIndex:0];
}

// Panel đang tắt được gỡ hẳn khỏi NSSplitView thay vì chỉ đặt `hidden`: trên macOS 15 divider là một CALayer
// riêng (zPosition cao) không được cập nhật khi subview bị ẩn từ bên ngoài, để lại vạch dọc mờ; kéo divider
// của subview ẩn còn làm nó hiện lại.
static void EPSetArranged(NSSplitView* split, NSView* view, BOOL shown, NSInteger index) {
    const BOOL arranged = [split.arrangedSubviews containsObject:view];
    if (shown && !arranged) {
        view.hidden = NO;
        [split insertArrangedSubview:view atIndex:std::min<NSInteger>(index, split.arrangedSubviews.count)];
    } else if (!shown && arranged) {
        [split removeArrangedSubview:view];
        [view removeFromSuperview];
    }
}

- (void)applyLayoutVisibility {
    EPSetArranged(_mainSplit, _sidebar.view, _showSidebar, 0);
    EPSetArranged(_mainSplit, _previewHost, _showPreview, _mainSplit.arrangedSubviews.count);
    EPSetArranged(_paneSplit, _panes[1].view, _dualPane, 1);
    NSArray<NSView*>* views = _mainSplit.arrangedSubviews;
    for (NSUInteger i = 0; i < views.count; ++i)
        [_mainSplit setHoldingPriority:(views[i] == _paneSplit ? 200 : 260) forSubviewAtIndex:i];
    [_mainSplit adjustSubviews];
    [_paneSplit adjustSubviews];
    [self applySplitPositions];
    [self updateToolbarState];
    [self render];
    if (_showPreview) [self selectionChanged:[self activeSide]];
}

// NSSplitViewDelegate: giới hạn độ rộng sidebar / xem trước. `index` là chỉ số divider; số divider thay đổi theo
// panel nào đang hiện nên xác định bằng view kề bên.
- (BOOL)isSidebarDivider:(NSInteger)index {
    NSArray<NSView*>* v = _mainSplit.arrangedSubviews;
    return index >= 0 && index < (NSInteger)v.count && v[index] == _sidebar.view;
}

- (BOOL)isPreviewDivider:(NSInteger)index {
    NSArray<NSView*>* v = _mainSplit.arrangedSubviews;
    return index >= 0 && index + 1 < (NSInteger)v.count && v[index + 1] == _previewHost;
}

- (CGFloat)splitView:(NSSplitView*)splitView constrainMinCoordinate:(CGFloat)proposed ofSubviewAt:(NSInteger)index {
    if (splitView == _mainSplit && [self isSidebarDivider:index]) return 140;
    if (splitView == _paneSplit) return 260;
    return proposed + 300;
}

- (CGFloat)splitView:(NSSplitView*)splitView constrainMaxCoordinate:(CGFloat)proposed ofSubviewAt:(NSInteger)index {
    if (splitView == _mainSplit && [self isSidebarDivider:index]) return 420;
    if (splitView == _mainSplit && [self isPreviewDivider:index]) return proposed - 200;
    if (splitView == _paneSplit) return proposed - 260;
    return proposed;
}

- (void)splitViewDidResizeSubviews:(NSNotification*)note {
    if (note.object == _mainSplit && _showPreview && _previewHost.superview && _previewHost.frame.size.width >= 200)
        _previewWidth = static_cast<float>(_previewHost.frame.size.width);
}

// ---------------------------------------------------------------------------
// Toolbar
// ---------------------------------------------------------------------------

- (void)buildToolbar {
    NSToolbar* toolbar = [[NSToolbar alloc] initWithIdentifier:@"ExplorerPlus.Main"];
    toolbar.delegate = self;
    toolbar.displayMode = NSToolbarDisplayModeIconOnly;
    toolbar.allowsUserCustomization = YES;
    toolbar.autosavesConfiguration = YES;
    self.window.toolbar = toolbar;
    self.window.toolbarStyle = NSWindowToolbarStyleUnified;
}

- (NSArray<NSToolbarItemIdentifier>*)toolbarDefaultItemIdentifiers:(NSToolbar*)toolbar {
    return @[
        ToolId(@"sidebar"), NSToolbarSpaceItemIdentifier, ToolId(@"newFolder"), NSToolbarSpaceItemIdentifier, ToolId(@"cut"),
        ToolId(@"copy"), ToolId(@"paste"), ToolId(@"rename"), ToolId(@"trash"), NSToolbarSpaceItemIdentifier, ToolId(@"view"),
        ToolId(@"extensions"), ToolId(@"hidden"), ToolId(@"preview"), NSToolbarFlexibleSpaceItemIdentifier, ToolId(@"dual"),
        ToolId(@"workspace"), ToolId(@"search"), ToolId(@"settings")
    ];
}

- (NSArray<NSToolbarItemIdentifier>*)toolbarAllowedItemIdentifiers:(NSToolbar*)toolbar {
    NSMutableArray* ids = [[self toolbarDefaultItemIdentifiers:toolbar] mutableCopy];
    [ids addObjectsFromArray:@[ ToolId(@"terminal"), ToolId(@"share") ]];
    return ids;
}

- (NSButton*)toolButton:(NSString*)symbol action:(SEL)action toggle:(BOOL)toggle {
    NSButton* b = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil]
                                     target:nil
                                     action:action];
    b.bezelStyle = NSBezelStyleTexturedRounded;
    if (toggle) [b setButtonType:NSButtonTypePushOnPushOff];
    return b;
}

- (NSToolbarItem*)toolbar:(NSToolbar*)toolbar itemForItemIdentifier:(NSToolbarItemIdentifier)ident willBeInsertedIntoToolbar:(BOOL)flag {
    struct Def {
        NSString* name;
        NSString* symbol;
        NSString* label;
        NSString* tip;
        SEL       action;
        BOOL      toggle;
    };
    static const Def defs[] = {
        {@"sidebar", @"sidebar.left", @"Sidebar", @"Show / hide the sidebar (⌥⌘S)", @selector(toggleSidebar:), YES},
        {@"newFolder", @"folder.badge.plus", @"New Folder", @"New folder (⇧⌘N, F7)", @selector(newFolder:), NO},
        {@"cut", @"scissors", @"Cut", @"Cut (⌘X)", @selector(cut:), NO},
        {@"copy", @"doc.on.doc", @"Copy", @"Copy (⌘C)", @selector(copy:), NO},
        {@"paste", @"doc.on.clipboard", @"Paste", @"Paste (⌘V) — ⌥⌘V moves", @selector(paste:), NO},
        {@"rename", @"pencil", @"Rename", @"Rename (F2)", @selector(rename:), NO},
        {@"trash", @"trash", @"Move to Trash", @"Move to Trash (⌘⌫) — ⌥⌘⌫ deletes immediately", @selector(moveToTrash:), NO},
        {@"extensions", @"textformat.abc.dottedunderline", @"Extensions", @"Show filename extensions", @selector(toggleExtensions:), YES},
        {@"hidden", @"eye", @"Hidden", @"Show hidden files (⇧⌘.)", @selector(toggleHidden:), YES},
        {@"preview", @"sidebar.right", @"Preview", @"Show / hide the preview pane (⇧⌘P)", @selector(togglePreview:), YES},
        {@"dual", @"rectangle.split.2x1", @"Two Panes", @"Two panes (⌘\\)", @selector(toggleDualPane:), YES},
        {@"workspace", @"square.and.arrow.down.on.square", @"Workspace", @"Save the open tabs as a workspace", @selector(workspaceButton:), NO},
        {@"search", @"magnifyingglass", @"Search", @"Search by name and content (⌘F)", @selector(showSearch:), NO},
        {@"settings", @"gearshape", @"Settings", @"Settings (⌘,)", @selector(showSettings:), NO},
        {@"terminal", @"terminal", @"Terminal", @"Open the folder in Terminal", @selector(openInTerminal:), NO},
        {@"share", @"square.and.arrow.up", @"Share", @"Share the selected items", @selector(shareButton:), NO},
    };
    NSToolbarItem* item = [[NSToolbarItem alloc] initWithItemIdentifier:ident];
    if ([ident isEqualToString:ToolId(@"view")]) {
        _viewControl = [NSSegmentedControl
            segmentedControlWithImages:@[
                [NSImage imageWithSystemSymbolName:@"square.grid.2x2" accessibilityDescription:@"Large icons"],
                [NSImage imageWithSystemSymbolName:@"square.grid.3x3" accessibilityDescription:@"Small icons"],
                [NSImage imageWithSystemSymbolName:@"list.bullet" accessibilityDescription:@"List"],
                [NSImage imageWithSystemSymbolName:@"list.bullet.rectangle" accessibilityDescription:@"Details"],
            ]
                          trackingMode:NSSegmentSwitchTrackingSelectOne
                                target:self
                                action:@selector(viewSegment:)];
        [_viewControl setToolTip:@"Large icons (⌘1)" forSegment:0];
        [_viewControl setToolTip:@"Small icons (⌘2)" forSegment:1];
        [_viewControl setToolTip:@"List (⌘3)" forSegment:2];
        [_viewControl setToolTip:@"Details (⌘4)" forSegment:3];
        item.view = _viewControl;
        item.label = @"View";
        item.paletteLabel = @"View";
        [self updateToolbarState];
        return item;
    }
    for (const Def& d : defs) {
        if (![ident isEqualToString:ToolId(d.name)]) continue;
        NSButton* b = [self toolButton:d.symbol action:d.action toggle:d.toggle];
        b.toolTip = d.tip;
        item.view = b;
        item.label = d.label;
        item.paletteLabel = d.label;
        item.toolTip = d.tip;
        if ([d.name isEqualToString:@"extensions"]) _extButton = b;
        if ([d.name isEqualToString:@"hidden"]) _hiddenButton = b;
        if ([d.name isEqualToString:@"preview"]) _previewButton = b;
        if ([d.name isEqualToString:@"dual"]) _dualButton = b;
        if ([d.name isEqualToString:@"sidebar"]) _sidebarButton = b;
        [self updateToolbarState];
        return item;
    }
    return nil;
}

- (void)updateToolbarState {
    static const int segmentOf[] = {3, 2, 1, 0};   // ViewMode → segment
    _viewControl.selectedSegment = segmentOf[static_cast<int>(_viewMode)];
    _extButton.state = _showExtensions ? NSControlStateValueOn : NSControlStateValueOff;
    _hiddenButton.state = _showHidden ? NSControlStateValueOn : NSControlStateValueOff;
    _previewButton.state = _showPreview ? NSControlStateValueOn : NSControlStateValueOff;
    _dualButton.state = _dualPane ? NSControlStateValueOn : NSControlStateValueOff;
    _sidebarButton.state = _showSidebar ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)viewSegment:(NSSegmentedControl*)sender {
    static const ViewMode modeOf[] = {ViewMode::LargeIcons, ViewMode::SmallIcons, ViewMode::List, ViewMode::Details};
    [self setViewModeTo:modeOf[std::clamp<NSInteger>(sender.selectedSegment, 0, 3)]];
}

// ---------------------------------------------------------------------------
// Vẽ lại theo Core
// ---------------------------------------------------------------------------

- (void)render {
    if (!_app) return;
    if (_app->HasPendingSelections()) _app->ApplyPendingSelections();   // pane tự cuộn tới khi vùng chọn đổi
    [_panes[0] refresh];
    if (_dualPane) [_panes[1] refresh];
    const TabState* tab = [self activeTab:[self activeSide]];
    if (tab) {
        const Path p = tab->currentPath.Empty() && tab->pendingNav ? tab->pendingNav->path : tab->currentPath;
        self.window.title = TabTitle(p);
        self.window.subtitle = macos::IsVirtual(p) ? @"" : DisplayPath(p);
        self.window.representedURL = URLFor(p);   // biểu tượng proxy trên thanh tiêu đề (kéo thư mục ra Finder)
        [_sidebar highlightPath:p];
    }
    if (!_jobTimer && _app->Jobs() && _app->Jobs()->HasActiveJobs()) [self startJobTimer];
}

- (void)requestRender { [self render]; }

- (void)modelChanged:(NSNotification*)note {
    [_sidebar reload];
    [_panes[0] refresh];
    [_panes[1] refresh];
}

// ---------------------------------------------------------------------------
// Panel / tab
// ---------------------------------------------------------------------------

- (EPPaneController*)paneFor:(PaneSide)side { return _panes[static_cast<int>(side)]; }

- (PaneSide)activeSide { return _dualPane && _tabs ? _tabs->State().activePane : PaneSide::Left; }

- (void)activatePane:(PaneSide)side {
    if (!_tabs || !_dualPane || _tabs->State().activePane == side) return;
    _tabs->SetActivePane(side);
    [self selectionChanged:side];
}

- (const TabState*)activeTab:(PaneSide)side {
    if (!_app) return nullptr;
    const PaneState& pane = _tabs->State().Pane(side);
    if (pane.tabs.empty()) return nullptr;
    return &pane.tabs[std::min(pane.activeTab, pane.tabs.size() - 1)];
}

- (void)newTab:(PaneSide)side path:(const Path&)path activate:(BOOL)activate {
    if (!_app) return;
    const TabState* prev = [self activeTab:side];
    const std::optional<TabId> prevId = prev ? std::optional<TabId>(prev->id) : std::nullopt;
    const PaneSide prevPane = _tabs->State().activePane;
    const TabId id = [self addTab:side path:path];
    if (activate) {
        _tabs->ActivateTab(id);
        [self activatePane:side];
    } else if (prevId) {
        _tabs->ActivateTab(*prevId);
        _tabs->SetActivePane(prevPane);
    }
}

- (std::optional<TabId>)findTabByPath:(const Path&)path prefer:(PaneSide)prefer {
    const Utf8 key = AppModel::Get().fs.PathKey(path);
    for (int i = 0; i < 2; ++i) {
        const PaneSide side = i == 0 ? prefer : (prefer == PaneSide::Left ? PaneSide::Right : PaneSide::Left);
        if (side == PaneSide::Right && !_dualPane) continue;
        for (const TabState& t : _tabs->State().Pane(side).tabs) {
            const Path& p = t.currentPath.Empty() && t.pendingNav ? t.pendingNav->path : t.currentPath;
            if (AppModel::Get().fs.PathKey(p) == key) return t.id;
        }
    }
    return std::nullopt;
}

- (TabId)openTab:(const Path&)path side:(PaneSide)side activate:(BOOL)activate {
    if (!_app || path.Empty()) return 0;
    if (side == PaneSide::Right && !_dualPane) side = PaneSide::Left;
    if (auto existing = [self findTabByPath:path prefer:side]) {
        if (activate) _tabs->ActivateTab(*existing);
        return *existing;
    }
    [self newTab:side path:path activate:activate];
    return _tabs->State().Pane(side).tabs.back().id;
}

- (void)closeTab:(TabId)tabId {
    if (!_app) return;
    if (_tabs->CanCloseTab(tabId)) {
        _tabs->CloseTab(tabId);
        return;
    }
    const TabState* left = [self activeTab:PaneSide::Left];
    const bool isLeft = std::any_of(_tabs->State().Pane(PaneSide::Left).tabs.begin(), _tabs->State().Pane(PaneSide::Left).tabs.end(),
                                    [&](const TabState& t) { return t.id == tabId; });
    (void)left;
    if (isLeft) [self.window performClose:nil];
    else [self toggleDualPane:nil];
}

- (void)navigate:(TabId)tabId to:(const Path&)path {
    if (_app && !path.Empty()) _tabs->Navigate(tabId, path);
}

- (void)navigateActive:(const Path&)path {
    if (!_app || path.Empty()) return;
    if (const TabState* tab = [self activeTab:[self activeSide]]) _tabs->Navigate(tab->id, path);
    else [self newTab:[self activeSide] path:path activate:YES];
}

- (void)goUp:(TabId)tabId {
    const TabState* tab = _app ? _tabs->FindTab(tabId) : nullptr;
    if (!tab) return;
    const Path p = tab->currentPath;
    // Gốc một volume ("/" hoặc /Volumes/X) → Computer, chọn sẵn volume vừa rời (như This PC của Windows).
    if (!macos::IsVirtual(p) && (p.IsRoot() || AppModel::Get().DriveFor(p))) {
        _tabs->Navigate(tabId, macos::ComputerPath());
        [self expectSelection:tabId name:p.Str() dir:macos::ComputerPath()];
        return;
    }
    _tabs->GoUp(tabId);
}

- (void)revealPath:(const Path&)path {
    const auto parent = path.Parent();
    if (!parent || !_app) return;
    const PaneSide side = [self activeSide];
    const TabState* tab = [self activeTab:side];
    if (!tab) return;
    _tabs->Navigate(tab->id, *parent);
    [self expectSelection:tab->id name:Utf8(path.FileName()) dir:*parent];
}

- (void)expectSelection:(TabId)tabId name:(const Utf8&)name dir:(const Path&)dir {
    if (_app) _app->ExpectSelection(tabId, name, dir);
    [self render];
}

- (void)moveTab:(TabId)tabId toSide:(PaneSide)side slot:(size_t)slot {
    if (!_app) return;
    if (side == PaneSide::Right && !_dualPane) {
        _dualPane = YES;
        [self applyLayoutVisibility];
    }
    _tabs->MoveTab(tabId, side, slot);
}

- (NSString*)dragTokenForTab:(TabId)tabId {
    return [NSString stringWithFormat:@"%ld:%llu", (long)self.window.windowNumber, (unsigned long long)tabId];
}

// Tab vừa sang cửa sổ khác: đóng ở đây (tab cuối của panel trái → đóng cửa sổ).
- (void)closeTransferredTab:(TabId)tabId {
    if (!_app) return;
    if (_tabs->CanCloseTab(tabId)) _tabs->CloseTab(tabId);
    else [self closeTab:tabId];
}

- (BOOL)acceptTabToken:(NSString*)token side:(PaneSide)side slot:(size_t)slot {
    NSArray<NSString*>* parts = [token componentsSeparatedByString:@":"];
    if (parts.count != 2) return NO;
    const NSInteger windowNumber = parts[0].integerValue;
    const TabId tabId = static_cast<TabId>(strtoull(parts[1].UTF8String, nullptr, 10));
    if (windowNumber == self.window.windowNumber) {
        [self moveTab:tabId toSide:side slot:slot];
        return YES;
    }
    for (EPWindowController* other in g_windows) {
        if (other.window.windowNumber != windowNumber || !other.tabs) continue;
        const TabState* t = other.tabs->FindTab(tabId);
        if (!t) return NO;
        const Path path = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
        [self newTab:side path:path activate:YES];
        const TabId added = _tabs->State().Pane(side).tabs.back().id;
        _tabs->MoveTab(added, side, slot);
        [other closeTransferredTab:tabId];
        [self.window makeKeyAndOrderFront:nil];
        return YES;
    }
    return NO;
}

- (void)detachTab:(TabId)tabId toScreenPoint:(NSPoint)point {
    if (!_app) return;
    const TabState* t = _tabs->FindTab(tabId);
    if (!t) return;
    size_t total = _tabs->State().Pane(PaneSide::Left).tabs.size() + (_dualPane ? _tabs->State().Pane(PaneSide::Right).tabs.size() : 0);
    if (total <= 1) return;   // tab duy nhất: kéo ra ngoài không có gì để tách
    const Path path = t->currentPath.Empty() && t->pendingNav ? t->pendingNav->path : t->currentPath;
    NSRect frame = self.window.frame;
    frame.origin = NSMakePoint(point.x - 80, point.y - frame.size.height + 20);
    Session layout = [self currentSession];
    layout.tabs.clear();
    layout.dualPane = false;
    layout.placement.reset();
    EPWindowController* w = [[EPWindowController alloc] initWithSession:&layout
                                                                   tabs:std::vector<SessionTab>{SessionTab{PaneSide::Left, path, true}}
                                                              workspace:0
                                                                  frame:frame];
    [w showWindow:nil];
    [self closeTransferredTab:tabId];
}

- (NSMenuItem*)item:(NSMenu*)menu title:(NSString*)title action:(SEL)action rep:(id)rep {
    NSMenuItem* item = [menu addItemWithTitle:title action:action keyEquivalent:@""];
    item.target = self;
    item.representedObject = rep;
    return item;
}

- (NSMenu*)menuForTab:(TabId)tabId {
    const TabState* t = _app ? _tabs->FindTab(tabId) : nullptr;
    if (!t) return nil;
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    NSNumber* rep = @(tabId);
    [self item:menu title:@"New Tab" action:@selector(tabMenuNew:) rep:rep];
    [self item:menu title:@"Duplicate Tab" action:@selector(tabMenuDuplicate:) rep:rep];
    [self item:menu title:_dualPane ? @"Move to Other Pane" : @"Move to Second Pane" action:@selector(tabMenuOtherPane:) rep:rep];
    [self item:menu title:@"Move to New Window" action:@selector(tabMenuNewWindow:) rep:rep];
    [menu addItem:[NSMenuItem separatorItem]];
    if (!macos::IsVirtual(t->currentPath)) {
        [self item:menu title:@"Copy Path" action:@selector(menuCopyPath:) rep:NS(t->currentPath.Str())];
        [self item:menu title:@"Show in Finder" action:@selector(menuReveal:) rep:NS(t->currentPath.Str())];
        [self item:menu title:@"Pin to Sidebar" action:@selector(menuPin:) rep:NS(t->currentPath.Str())];
        [menu addItem:[NSMenuItem separatorItem]];
    }
    [self item:menu title:@"Close Tab" action:@selector(tabMenuClose:) rep:rep];
    [self item:menu title:@"Close Other Tabs" action:@selector(tabMenuCloseOthers:) rep:rep];
    [self item:menu title:@"Close Tabs to the Right" action:@selector(tabMenuCloseRight:) rep:rep];
    return menu;
}

- (PaneSide)sideOfTab:(TabId)tabId {
    for (const TabState& t : _tabs->State().Pane(PaneSide::Right).tabs)
        if (t.id == tabId) return PaneSide::Right;
    return PaneSide::Left;
}

- (void)tabMenuNew:(NSMenuItem*)item {
    const PaneSide side = [self sideOfTab:[item.representedObject unsignedLongLongValue]];
    const TabState* t = [self activeTab:side];
    [self newTab:side path:t ? t->currentPath : AppModel::Get().env.HomeDirectory() activate:YES];
}
- (void)tabMenuDuplicate:(NSMenuItem*)item {
    const TabId id = [item.representedObject unsignedLongLongValue];
    if (const TabState* t = _tabs->FindTab(id)) [self newTab:[self sideOfTab:id] path:t->currentPath activate:YES];
}
- (void)tabMenuOtherPane:(NSMenuItem*)item {
    const TabId id = [item.representedObject unsignedLongLongValue];
    const PaneSide side = [self sideOfTab:id];
    const PaneSide other = side == PaneSide::Left ? PaneSide::Right : PaneSide::Left;
    if (!_tabs->CanCloseTab(id)) {   // tab cuối của panel: mở bản sao ở panel kia
        if (const TabState* t = _tabs->FindTab(id)) {
            if (!_dualPane) [self toggleDualPane:nil];
            [self openTab:t->currentPath side:other activate:YES];
        }
        return;
    }
    [self moveTab:id toSide:other slot:_tabs->State().Pane(other).tabs.size()];
}
- (void)tabMenuNewWindow:(NSMenuItem*)item {
    NSRect f = self.window.frame;
    [self detachTab:[item.representedObject unsignedLongLongValue] toScreenPoint:NSMakePoint(NSMinX(f) + 120, NSMaxY(f) - 40)];
}
- (void)tabMenuClose:(NSMenuItem*)item { [self closeTab:[item.representedObject unsignedLongLongValue]]; }
- (void)closeTabsWhere:(PaneSide)side keep:(TabId)keep rightOnly:(BOOL)rightOnly {
    std::vector<TabId> doomed;
    bool after = false;
    for (const TabState& t : _tabs->State().Pane(side).tabs) {
        if (t.id == keep) {
            after = true;
            continue;
        }
        if (!rightOnly || after) doomed.push_back(t.id);
    }
    for (TabId id : doomed) _tabs->CloseTab(id);
    _tabs->ActivateTab(keep);
}
- (void)tabMenuCloseOthers:(NSMenuItem*)item {
    const TabId id = [item.representedObject unsignedLongLongValue];
    [self closeTabsWhere:[self sideOfTab:id] keep:id rightOnly:NO];
}
- (void)tabMenuCloseRight:(NSMenuItem*)item {
    const TabId id = [item.representedObject unsignedLongLongValue];
    [self closeTabsWhere:[self sideOfTab:id] keep:id rightOnly:YES];
}

- (NSMenu*)tabListMenu:(PaneSide)side {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    const PaneState& pane = _tabs->State().Pane(side);
    for (size_t i = 0; i < pane.tabs.size(); ++i) {
        const TabState& t = pane.tabs[i];
        NSMenuItem* mi = [self item:menu title:TabTitle(t.currentPath) action:@selector(tabListActivate:) rep:@(t.id)];
        mi.toolTip = DisplayPath(t.currentPath);
        mi.state = i == pane.activeTab ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [menu addItem:[NSMenuItem separatorItem]];
    if (const TabState* active = [self activeTab:side])
        [self item:menu title:@"Close Other Tabs" action:@selector(tabMenuCloseOthers:) rep:@(active->id)];
    return menu;
}

- (void)tabListActivate:(NSMenuItem*)item { _tabs->ActivateTab([item.representedObject unsignedLongLongValue]); }

// ---------------------------------------------------------------------------
// Mục đang chọn
// ---------------------------------------------------------------------------

- (std::vector<Path>)selectedPaths:(PaneSide)side {
    std::vector<Path> out;
    // Panel đang hiện kết quả của ô tìm kiếm: lệnh (copy, xoá, Quick Look, xem trước...) áp dụng cho kết quả đang chọn.
    if ([[self paneFor:side] searchSelection:&out]) return out;
    const TabState* tab = [self activeTab:side];
    if (!tab || !tab->view.snapshot) return out;
    const DirectorySnapshot& s = *tab->view.snapshot;
    auto add = [&](uint32_t e) {
        if (e < s.entries.size()) out.push_back(macos::ChildPath(s.path, s.Name(s.entries[e])));
    };
    for (uint32_t e : tab->selection.entries) add(e);
    if (out.empty() && tab->selection.focus) add(*tab->selection.focus);
    return out;
}

- (std::vector<Path>)selection { return [self selectedPaths:[self activeSide]]; }

- (void)openPaths:(const std::vector<Path>&)paths inNewTab:(BOOL)newTab {
    std::vector<Path> files;
    bool navigated = false;
    for (const Path& p : paths) {
        if (IsDir(p)) {
            if (newTab || navigated) [self openTab:p side:[self activeSide] activate:!navigated];
            else [self navigateActive:p];
            navigated = true;
        } else {
            files.push_back(p);
        }
    }
    if (!files.empty() && !newTab) EPOpenFiles(files, nil);
}

- (void)submitJob:(JobType)type sources:(std::vector<Path>)sources target:(const Path&)target {
    if (!_app || sources.empty()) return;
    NSString* title = JobTitleText(type, sources, target);
    const JobId id = type == JobType::Copy || type == JobType::Move
                         ? _app->CopyOrMove(std::move(sources), target, type == JobType::Move)
                         : _app->Remove(std::move(sources), type == JobType::Delete);
    if (id == 0) return;
    _jobTitles[id] = title;
    [self startJobTimer];
}

- (void)deletePaths:(std::vector<Path>)paths permanent:(BOOL)permanent {
    paths.erase(std::remove_if(paths.begin(), paths.end(),
                               [](const Path& p) { return macos::IsVirtual(p) || p.IsRoot() || AppModel::Get().DriveFor(p); }),
                paths.end());   // không bao giờ xoá cả volume
    if (paths.empty()) return;
    NSString* what = paths.size() == 1 ? [NSString stringWithFormat:@"“%@”", TabTitle(paths[0])] : CountText(paths.size(), @"item");
    if (permanent) {
        if (!EPConfirm(self.window, [NSString stringWithFormat:@"Delete %@ immediately?", what],
                       @"This can't be undone. The items won't go to the Trash.", @"Delete", true))
            return;
    } else if (AppModel::Get().Shared().confirmTrash) {
        if (!EPConfirm(self.window, [NSString stringWithFormat:@"Move %@ to the Trash?", what],
                       @"You can put it back from the Trash. Turn this question off in Settings.", @"Move to Trash"))
            return;
    }
    [self submitJob:permanent ? JobType::Delete : JobType::Trash sources:std::move(paths) target:Path()];
}

- (void)renamePath:(const Path&)path tab:(TabId)tabId to:(NSString*)newName {
    if (!_app) return;
    const CleanedName clean = CleanFileName(U8(newName), kPosixNameRules);
    if (clean.problem != NameProblem::None) {
        EPShowError(self.window, @"Couldn't rename",
                    clean.problem == NameProblem::InvalidChar ? @"A name can't contain “/”." : @"Type a name.");
        return;
    }
    if (clean.name == path.FileName()) return;
    NSWindow* window = self.window;
    _app->Rename(tabId, path, clean.name, [window](const Result<void>& r) {
        if (!r) EPShowError(window, @"Couldn't rename", ErrorText(r.Error()));
    });
}

- (BOOL)isCut:(const Path&)path {
    if (g_cutPaths.empty() || [NSPasteboard generalPasteboard].changeCount != g_cutChange) return NO;
    return std::find(g_cutPaths.begin(), g_cutPaths.end(), path) != g_cutPaths.end();
}

+ (void)refreshAllPanes {
    for (EPWindowController* w in g_windows) [w modelChanged:nil];
}

// ---------------------------------------------------------------------------
// Lệnh menu (responder chain)
// ---------------------------------------------------------------------------

- (void)writeToPasteboard:(const std::vector<Path>&)paths cut:(BOOL)cut {
    if (paths.empty()) return;
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb writeObjects:URLsFor(paths)];
    if (cut) {
        [pb setString:@"1" forType:kCutMarker];
        g_cutPaths = paths;
        g_cutChange = pb.changeCount;
    } else {
        g_cutPaths.clear();
    }
    [EPWindowController refreshAllPanes];
}

- (IBAction)copy:(id)sender { [self writeToPasteboard:[self selection] cut:NO]; }
- (IBAction)cut:(id)sender { [self writeToPasteboard:[self selection] cut:YES]; }

- (void)pasteInto:(const Path&)dir move:(BOOL)forceMove {
    if (dir.Empty() || macos::IsVirtual(dir)) return;
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[ [NSURL class] ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    std::vector<Path> sources = PathsFromURLs(urls);
    if (sources.empty()) return;
    const bool cut = [pb.types containsObject:kCutMarker] && pb.changeCount == g_cutChange;
    const bool move = forceMove || cut;
    [self submitJob:move ? JobType::Move : JobType::Copy sources:std::move(sources) target:dir];
    if (cut) {   // như Explorer: dán xong thì clipboard không còn là "cắt"
        [pb clearContents];
        g_cutPaths.clear();
        [EPWindowController refreshAllPanes];
    }
}

- (Path)activeDir {
    const TabState* tab = [self activeTab:[self activeSide]];
    return tab ? tab->currentPath : Path();
}

- (IBAction)paste:(id)sender { [self pasteInto:[self activeDir] move:NO]; }
- (IBAction)moveItemHere:(id)sender { [self pasteInto:[self activeDir] move:YES]; }
- (IBAction)clearCutMarks:(id)sender {
    if (g_cutPaths.empty()) return;
    g_cutPaths.clear();
    [EPWindowController refreshAllPanes];
}
- (IBAction)copyAsPathname:(id)sender {
    auto paths = [self selection];
    if (paths.empty() && !macos::IsVirtual([self activeDir])) paths.push_back([self activeDir]);
    EPCopyPaths(paths);
}

- (IBAction)newTab:(id)sender {
    const Path dir = [self activeDir];
    [self newTab:[self activeSide] path:dir.Empty() ? AppModel::Get().env.HomeDirectory() : dir activate:YES];
}
- (IBAction)closeActiveTab:(id)sender {
    if (const TabState* t = [self activeTab:[self activeSide]]) [self closeTab:t->id];
}
- (IBAction)nextTab:(id)sender { [self cycleTab:1]; }
- (IBAction)previousTab:(id)sender { [self cycleTab:-1]; }
- (void)cycleTab:(int)dir {
    const PaneState& pane = _tabs->State().Pane([self activeSide]);
    if (pane.tabs.size() < 2) return;
    const size_t n = pane.tabs.size();
    _tabs->ActivateTab(pane.tabs[(pane.activeTab + n + static_cast<size_t>(dir + static_cast<int>(n))) % n].id);
}
- (IBAction)newFolder:(id)sender { [[self paneFor:[self activeSide]] beginNewFolder]; }
- (IBAction)rename:(id)sender { [[self paneFor:[self activeSide]] beginRename]; }
- (IBAction)openSelection:(id)sender { [self openPaths:[self selection] inNewTab:NO]; }
- (IBAction)openInNewTab:(id)sender { [self openPaths:[self selection] inNewTab:YES]; }
- (IBAction)moveToTrash:(id)sender { [self deletePaths:[self selection] permanent:NO]; }
- (IBAction)deleteImmediately:(id)sender { [self deletePaths:[self selection] permanent:YES]; }
- (IBAction)getInfo:(id)sender {
    auto paths = [self selection];
    if (paths.empty()) paths.push_back([self activeDir]);
    if (!paths.empty() && !macos::IsVirtual(paths.front())) EPShowInfo(self.window, paths.front());
}
- (IBAction)compress:(id)sender { [self compressPaths:[self selection]]; }
- (IBAction)editAddress:(id)sender { [[self paneFor:[self activeSide]] beginEditPath]; }
- (IBAction)goToFolder:(id)sender { [[self paneFor:[self activeSide]] beginEditPath]; }
- (IBAction)refresh:(id)sender {
    if (const TabState* t = [self activeTab:[self activeSide]]) _tabs->Refresh(t->id);
    AppModel::Get().ReloadPlaces();
}
- (IBAction)goBack:(id)sender {
    if (const TabState* t = [self activeTab:[self activeSide]]) _tabs->GoBack(t->id);
}
- (IBAction)goForward:(id)sender {
    if (const TabState* t = [self activeTab:[self activeSide]]) _tabs->GoForward(t->id);
}
- (IBAction)goEnclosing:(id)sender {
    if (const TabState* t = [self activeTab:[self activeSide]]) [self goUp:t->id];
}
- (IBAction)goHome:(id)sender { [self navigateActive:AppModel::Get().env.HomeDirectory()]; }
- (IBAction)goComputer:(id)sender { [self navigateActive:macos::ComputerPath()]; }
- (IBAction)goApplications:(id)sender { [self navigateActive:Path("/Applications")]; }
- (IBAction)goDesktop:(id)sender { [self navigateActive:AppModel::Get().env.HomeDirectory().Join("Desktop")]; }
- (IBAction)goDownloads:(id)sender { [self navigateActive:AppModel::Get().env.HomeDirectory().Join("Downloads")]; }
- (IBAction)goDocuments:(id)sender { [self navigateActive:AppModel::Get().env.HomeDirectory().Join("Documents")]; }

- (void)setViewModeTo:(ViewMode)mode {
    if (_viewMode == mode) return;
    _viewMode = mode;
    [_panes[0] reloadLayout];
    [_panes[1] reloadLayout];
    [self updateToolbarState];
    [[self paneFor:[self activeSide]] focusList];
}
- (IBAction)setViewMode:(NSMenuItem*)sender {
    [self setViewModeTo:static_cast<ViewMode>(std::clamp<NSInteger>(sender.tag - kViewTagBase, 0, 3))];
}

- (IBAction)toggleHidden:(id)sender {
    _showHidden = !_showHidden;
    for (int s = 0; s < 2; ++s)
        for (const TabState& t : _tabs->State().Pane(static_cast<PaneSide>(s)).tabs) {
            FilterSpec f = t.filter;
            f.showHidden = _showHidden;
            _tabs->SetFilter(t.id, f);
        }
    [_panes[0] restartSearch];   // ô tìm kiếm cũng theo cài đặt file ẩn
    [_panes[1] restartSearch];
    [self updateToolbarState];
}

- (IBAction)toggleExtensions:(id)sender {
    _showExtensions = !_showExtensions;
    [_panes[0] reloadLayout];
    [_panes[1] reloadLayout];
    [self updateToolbarState];
}

- (IBAction)toggleSidebar:(id)sender {
    _showSidebar = !_showSidebar;
    [self applyLayoutVisibility];
}

- (IBAction)togglePreview:(id)sender {
    _showPreview = !_showPreview;
    [self applyLayoutVisibility];
}

- (IBAction)toggleDualPane:(id)sender {
    _dualPane = !_dualPane;
    if (_dualPane && _tabs->State().Pane(PaneSide::Right).tabs.empty()) {
        const Path dir = [self activeDir];
        [self addTab:PaneSide::Right path:dir.Empty() ? AppModel::Get().env.HomeDirectory() : dir];
    }
    if (!_dualPane) _tabs->SetActivePane(PaneSide::Left);
    [self applyLayoutVisibility];
    [_panes[1] reloadLayout];
}

- (IBAction)switchPane:(id)sender {
    if (!_dualPane) return;
    [self activatePane:[self activeSide] == PaneSide::Left ? PaneSide::Right : PaneSide::Left];
    [[self paneFor:[self activeSide]] focusList];
}

- (void)toOtherPane:(BOOL)move {
    if (!_dualPane) {   // một panel: mở panel thứ hai để chọn nơi đến (như Windows)
        [self toggleDualPane:nil];
        return;
    }
    const PaneSide src = [self activeSide];
    const TabState* dst = [self activeTab:src == PaneSide::Left ? PaneSide::Right : PaneSide::Left];
    if (!dst || dst->currentPath.Empty() || macos::IsVirtual(dst->currentPath)) return;
    std::vector<Path> sources = [self selectedPaths:src];
    if (sources.empty()) return;
    NSString* what = sources.size() == 1 ? [NSString stringWithFormat:@"“%@”", TabTitle(sources[0])] : CountText(sources.size(), @"item");
    NSString* verb = move ? @"Move" : @"Copy";
    if (!EPConfirm(self.window, [NSString stringWithFormat:@"%@ %@", verb, what],
                   [NSString stringWithFormat:@"To: %@", DisplayPath(dst->currentPath)], verb))
        return;
    [self submitJob:move ? JobType::Move : JobType::Copy sources:std::move(sources) target:dst->currentPath];
}
- (IBAction)copyToOtherPane:(id)sender { [self toOtherPane:NO]; }
- (IBAction)moveToOtherPane:(id)sender { [self toOtherPane:YES]; }

- (IBAction)sortBy:(NSMenuItem*)sender {
    const TabState* t = [self activeTab:[self activeSide]];
    if (!t) return;
    SortSpec s = t->sort;
    const SortColumn col = static_cast<SortColumn>(sender.tag);
    if (s.column == col) s.descending = !s.descending;
    else {
        s.column = col;
        s.descending = col == SortColumn::Modified || col == SortColumn::Size;   // mới nhất / lớn nhất trước
    }
    _tabs->SetSort(t->id, s);
    AppModel::Get().StoreFolderSort(t->currentPath, s);
}

- (IBAction)showSearch:(id)sender {
    const Path dir = [self activeDir];
    [EPSearchWindow showWithRoot:dir.Empty() || macos::IsTagPath(dir) ? AppModel::Get().env.HomeDirectory() : dir];
}

- (IBAction)openInTerminal:(id)sender {
    auto paths = [self selection];
    Path dir = paths.size() == 1 && IsDir(paths[0]) ? paths[0] : [self activeDir];
    if (!macos::IsVirtual(dir)) EPOpenInTerminal(dir);
}

- (IBAction)shareButton:(NSButton*)sender {
    NSArray* urls = URLsFor([self selection]);
    if (!urls.count) return;
    NSSharingServicePicker* picker = [[NSSharingServicePicker alloc] initWithItems:urls];
    [picker showRelativeToRect:sender.bounds ofView:sender preferredEdge:NSRectEdgeMinY];
}

- (IBAction)quickLook:(id)sender { [self toggleQuickLook]; }

- (BOOL)validateMenuItem:(NSMenuItem*)item {
    const SEL a = item.action;
    const bool hasSelection = !self.selection.empty();
    const Path dir = [self activeDir];
    const bool realDir = !dir.Empty() && !macos::IsVirtual(dir);
    if (a == @selector(setViewMode:)) item.state = item.tag - kViewTagBase == static_cast<NSInteger>(_viewMode);
    else if (a == @selector(toggleHidden:)) item.state = _showHidden;
    else if (a == @selector(toggleExtensions:)) item.state = _showExtensions;
    else if (a == @selector(toggleSidebar:)) item.state = _showSidebar;
    else if (a == @selector(togglePreview:)) item.state = _showPreview;
    else if (a == @selector(toggleDualPane:)) item.state = _dualPane;
    else if (a == @selector(sortBy:)) {
        const TabState* t = [self activeTab:[self activeSide]];
        item.state = t && static_cast<NSInteger>(t->sort.column) == item.tag;
    }
    if (a == @selector(copy:) || a == @selector(cut:) || a == @selector(moveToTrash:) || a == @selector(deleteImmediately:) ||
        a == @selector(rename:) || a == @selector(openSelection:) || a == @selector(compress:) ||
        a == @selector(copyToOtherPane:) || a == @selector(moveToOtherPane:) || a == @selector(quickLook:))
        return hasSelection;
    if (a == @selector(paste:) || a == @selector(moveItemHere:)) {
        NSPasteboard* pb = [NSPasteboard generalPasteboard];
        return realDir && [pb canReadObjectForClasses:@[ [NSURL class] ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    }
    if (a == @selector(newFolder:)) return realDir;
    if (a == @selector(switchPane:)) return _dualPane;
    return YES;
}

// ---------------------------------------------------------------------------
// Menu chuột phải
// ---------------------------------------------------------------------------

- (BOOL)menuOn:(uint32_t)bit { return (AppModel::Get().Shared().contextMenuItems & bit) != 0; }

- (NSMenu*)menuForItems:(const std::vector<Path>&)paths side:(PaneSide)side {
    if (paths.empty()) return nil;
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    NSArray* rep = Strings(paths);
    bool allDirs = true, allFiles = true;
    for (const Path& p : paths) {
        const bool d = IsDir(p);
        allDirs = allDirs && d;
        allFiles = allFiles && !d;
    }
    const bool single = paths.size() == 1;
    const Path& first = paths.front();
    const DriveInfo* volume = single ? AppModel::Get().DriveFor(first) : nullptr;

    [self item:menu title:@"Open" action:@selector(menuOpen:) rep:rep];
    if (allDirs && [self menuOn:kMenuNewTab]) [self item:menu title:@"Open in New Tab" action:@selector(menuOpenNewTab:) rep:rep];
    if (allDirs && _dualPane && [self menuOn:kMenuOtherPane])
        [self item:menu title:@"Open in Other Pane" action:@selector(menuOpenOtherPane:) rep:rep];
    if (allFiles) {
        NSMenuItem* openWith = [menu addItemWithTitle:@"Open With" action:nil keyEquivalent:@""];
        openWith.submenu = EPOpenWithMenu(paths);
    }
    [self item:menu title:@"Quick Look" action:@selector(quickLook:) rep:nil].target = nil;
    [menu addItem:[NSMenuItem separatorItem]];

    if (single) [self item:menu title:@"Get Info" action:@selector(menuInfo:) rep:rep];
    if (single && !volume) [self item:menu title:@"Rename…" action:@selector(rename:) rep:nil].target = nil;
    if (!volume && [self menuOn:kMenuCompress])
        [self item:menu title:single ? [NSString stringWithFormat:@"Compress “%@”", TabTitle(first)]
                                     : [NSString stringWithFormat:@"Compress %zu Items", paths.size()]
            action:@selector(menuCompress:)
               rep:rep];
    if (single && allFiles && IsArchiveName(first.FileName()) && [self menuOn:kMenuExtract]) {
        [self item:menu title:[NSString stringWithFormat:@"Extract to “%@/”", NS(ArchiveStem(first.FileName()))]
            action:@selector(menuExtractFolder:)
               rep:rep];
        [self item:menu title:@"Extract Here" action:@selector(menuExtractHere:) rep:rep];
    }
    [menu addItem:[NSMenuItem separatorItem]];
    if (!volume) {
        [self item:menu title:@"Cut" action:@selector(menuCut:) rep:rep];
        [self item:menu title:@"Copy" action:@selector(menuCopy:) rep:rep];
    }
    if (single && allDirs && !macos::IsVirtual(first))
        [self item:menu title:@"Paste Into Folder" action:@selector(menuPasteInto:) rep:rep];
    if ([self menuOn:kMenuCopyPath]) [self item:menu title:@"Copy as Pathname" action:@selector(menuCopyPath:) rep:rep];
    [menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem* tags = [menu addItemWithTitle:@"Tags" action:nil keyEquivalent:@""];
    tags.submenu = [self tagsMenuFor:paths];
    NSSharingServicePicker* picker = [[NSSharingServicePicker alloc] initWithItems:URLsFor(paths)];
    [menu addItem:picker.standardShareMenuItem];
    [menu addItem:[NSMenuItem separatorItem]];

    if (single && allDirs && !macos::IsVirtual(first)) {
        const auto& pinned = AppModel::Get().Shared().pinned;
        const bool isPinned = std::find(pinned.begin(), pinned.end(), first) != pinned.end();
        if ([self menuOn:kMenuPinSidebar])
            [self item:menu title:isPinned ? @"Unpin from Sidebar" : @"Pin to Sidebar"
                action:isPinned ? @selector(menuUnpin:) : @selector(menuPin:)
                   rep:rep];
        if ([self menuOn:kMenuJumpList]) {
            const auto& sc = AppModel::Get().Shared().jumpShortcuts;
            const bool inDock = std::find(sc.begin(), sc.end(), first) != sc.end();
            [self item:menu title:inDock ? @"Remove from Dock Menu" : @"Add to Dock Menu" action:@selector(menuToggleDock:) rep:rep];
        }
        if ([self menuOn:kMenuTerminal]) [self item:menu title:@"Open in Terminal" action:@selector(menuTerminal:) rep:rep];
    } else if (single && !allDirs && !macos::IsVirtual(first) && [self menuOn:kMenuTerminal]) {
        [self item:menu title:@"Open Terminal Here" action:@selector(menuTerminal:) rep:rep];
    }
    [self item:menu title:@"Show in Finder" action:@selector(menuReveal:) rep:rep];
    if (volume) {
        [menu addItem:[NSMenuItem separatorItem]];
        if (volume->usb || volume->kind == VolumeKind::Removable || volume->kind == VolumeKind::Network)
            [self item:menu title:[NSString stringWithFormat:@"Eject “%@”", NS(volume->displayName)] action:@selector(menuEject:) rep:rep];
        if (volume->usb) [self item:menu title:@"Erase… (Disk Utility)" action:@selector(menuErase:) rep:rep];
    } else {
        [menu addItem:[NSMenuItem separatorItem]];
        [self item:menu title:@"Move to Trash" action:@selector(menuTrash:) rep:rep];
        [self item:menu title:@"Delete Immediately…" action:@selector(menuDelete:) rep:rep];
    }
    return menu;
}

- (NSMenu*)backgroundMenu:(PaneSide)side {
    const TabState* tab = [self activeTab:side];
    if (!tab) return nil;
    const Path dir = tab->currentPath;
    const bool real = !macos::IsVirtual(dir);
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    NSString* rep = NS(dir.Str());
    if (real) {
        [self item:menu title:@"New Folder" action:@selector(newFolder:) rep:nil].target = nil;
        [self item:menu title:@"Paste" action:@selector(paste:) rep:nil].target = nil;
        [menu addItem:[NSMenuItem separatorItem]];
    }
    NSMenuItem* view = [menu addItemWithTitle:@"View" action:nil keyEquivalent:@""];
    view.submenu = [[NSMenu alloc] initWithTitle:@"View"];
    const std::pair<ViewMode, NSString*> modes[] = {{ViewMode::LargeIcons, @"Large Icons"},
                                                    {ViewMode::SmallIcons, @"Small Icons"},
                                                    {ViewMode::List, @"List"},
                                                    {ViewMode::Details, @"Details"}};
    for (const auto& [m, title] : modes) {
        NSMenuItem* mi = [view.submenu addItemWithTitle:title action:@selector(setViewMode:) keyEquivalent:@""];
        mi.tag = kViewTagBase + static_cast<NSInteger>(m);
        mi.target = self;
    }
    NSMenuItem* sort = [menu addItemWithTitle:@"Sort By" action:nil keyEquivalent:@""];
    sort.submenu = [[NSMenu alloc] initWithTitle:@"Sort By"];
    const std::pair<SortColumn, NSString*> cols[] = {{SortColumn::Name, @"Name"},
                                                     {SortColumn::Extension, @"Kind"},
                                                     {SortColumn::Size, @"Size"},
                                                     {SortColumn::Modified, @"Date Modified"}};
    for (const auto& [c, title] : cols) {
        NSMenuItem* mi = [sort.submenu addItemWithTitle:title action:@selector(sortBy:) keyEquivalent:@""];
        mi.tag = static_cast<NSInteger>(c);
        mi.target = self;
    }
    [self item:menu title:@"Show Hidden Files" action:@selector(toggleHidden:) rep:nil];
    [self item:menu title:@"Show Filename Extensions" action:@selector(toggleExtensions:) rep:nil];
    [self item:menu title:@"Refresh" action:@selector(refresh:) rep:nil];
    if (real) {
        [menu addItem:[NSMenuItem separatorItem]];
        const auto& pinned = AppModel::Get().Shared().pinned;
        const bool isPinned = std::find(pinned.begin(), pinned.end(), dir) != pinned.end();
        if ([self menuOn:kMenuPinSidebar])
            [self item:menu title:isPinned ? @"Unpin from Sidebar" : @"Pin to Sidebar"
                action:isPinned ? @selector(menuUnpin:) : @selector(menuPin:)
                   rep:rep];
        if ([self menuOn:kMenuJumpList]) [self item:menu title:@"Add to / Remove from Dock Menu" action:@selector(menuToggleDock:) rep:rep];
        if ([self menuOn:kMenuCopyPath]) [self item:menu title:@"Copy Path" action:@selector(menuCopyPath:) rep:rep];
        if ([self menuOn:kMenuTerminal]) [self item:menu title:@"Open in Terminal" action:@selector(menuTerminal:) rep:rep];
        [self item:menu title:@"Show in Finder" action:@selector(menuReveal:) rep:rep];
        [self item:menu title:@"Get Info" action:@selector(menuInfo:) rep:rep];
    }
    return menu;
}

- (void)menuOpen:(NSMenuItem*)item { [self openPaths:PathsOf(item.representedObject) inNewTab:NO]; }
- (void)menuOpenNewTab:(NSMenuItem*)item {
    for (const Path& p : PathsOf(item.representedObject)) [self openTab:p side:[self activeSide] activate:NO];
}
- (void)menuOpenOtherPane:(NSMenuItem*)item {
    const PaneSide other = [self activeSide] == PaneSide::Left ? PaneSide::Right : PaneSide::Left;
    for (const Path& p : PathsOf(item.representedObject)) [self openTab:p side:other activate:YES];
}
- (void)menuInfo:(NSMenuItem*)item {
    auto paths = PathsOf(item.representedObject);
    if (!paths.empty()) EPShowInfo(self.window, paths.front());
}
- (void)menuCut:(NSMenuItem*)item { [self writeToPasteboard:PathsOf(item.representedObject) cut:YES]; }
- (void)menuCopy:(NSMenuItem*)item { [self writeToPasteboard:PathsOf(item.representedObject) cut:NO]; }
- (void)menuPasteInto:(NSMenuItem*)item {
    auto paths = PathsOf(item.representedObject);
    if (!paths.empty()) [self pasteInto:paths.front() move:NO];
}
- (void)menuCopyPath:(NSMenuItem*)item { EPCopyPaths(PathsOf(item.representedObject)); }
- (void)menuReveal:(NSMenuItem*)item { EPRevealInFinder(PathsOf(item.representedObject)); }
- (void)menuTerminal:(NSMenuItem*)item {
    auto paths = PathsOf(item.representedObject);
    if (paths.empty()) return;
    // Với file thì mở Terminal tại thư mục chứa nó.
    if (IsDir(paths.front())) {
        EPOpenInTerminal(paths.front());
    } else if (auto parent = paths.front().Parent()) {
        EPOpenInTerminal(*parent);
    }
}
- (void)menuPin:(NSMenuItem*)item {
    for (const Path& p : PathsOf(item.representedObject)) [self pinFolder:p];
}
- (void)menuUnpin:(NSMenuItem*)item {
    for (const Path& p : PathsOf(item.representedObject)) [self unpinFolder:p];
}
- (void)menuToggleDock:(NSMenuItem*)item {
    auto paths = PathsOf(item.representedObject);
    if (paths.empty()) return;
    const Path p = paths.front();
    AppModel::Get().EditShared([&](SharedSettings& s) {
        auto it = std::find(s.jumpShortcuts.begin(), s.jumpShortcuts.end(), p);
        if (it != s.jumpShortcuts.end()) s.jumpShortcuts.erase(it);
        else s.jumpShortcuts.push_back(p);
    });
}
- (void)menuTrash:(NSMenuItem*)item { [self deletePaths:PathsOf(item.representedObject) permanent:NO]; }
- (void)menuDelete:(NSMenuItem*)item { [self deletePaths:PathsOf(item.representedObject) permanent:YES]; }
- (void)menuEject:(NSMenuItem*)item {
    auto paths = PathsOf(item.representedObject);
    if (!paths.empty()) [self ejectVolume:paths.front()];
}
- (void)menuErase:(NSMenuItem*)item { EPOpenDiskUtility(); }
- (void)menuCompress:(NSMenuItem*)item { [self compressPaths:PathsOf(item.representedObject)]; }
- (void)menuExtractFolder:(NSMenuItem*)item { [self extract:PathsOf(item.representedObject) subfolder:YES]; }
- (void)menuExtractHere:(NSMenuItem*)item { [self extract:PathsOf(item.representedObject) subfolder:NO]; }

- (void)compressPaths:(const std::vector<Path>&)paths {
    if (paths.empty()) return;
    const TabState* tab = [self activeTab:[self activeSide]];
    const TabId tabId = tab ? tab->id : 0;
    __weak EPWindowController* weakSelf = self;
    EPCompress(paths, [weakSelf, tabId](Path zip, NSString* error) {
        EPWindowController* s = weakSelf;
        if (!s) return;
        if (error || zip.Empty()) EPShowError(s.window, @"Couldn't compress", error ?: @"");
        else if (auto parent = zip.Parent()) [s expectSelection:tabId name:Utf8(zip.FileName()) dir:*parent];
    });
}

- (void)extract:(const std::vector<Path>&)paths subfolder:(BOOL)subfolder {
    if (paths.empty()) return;
    const TabState* tab = [self activeTab:[self activeSide]];
    const TabId tabId = tab ? tab->id : 0;
    __weak EPWindowController* weakSelf = self;
    EPExtract(paths.front(), subfolder, [weakSelf, tabId, subfolder](Path dest, NSString* error) {
        EPWindowController* s = weakSelf;
        if (!s) return;
        if (error || dest.Empty()) EPShowError(s.window, @"Couldn't extract", error ?: @"");
        else if (subfolder)
            if (auto parent = dest.Parent()) [s expectSelection:tabId name:Utf8(dest.FileName()) dir:*parent];
    });
}

- (void)pinFolder:(const Path&)path {
    if (path.Empty() || macos::IsVirtual(path)) return;
    AppModel::Get().EditShared([&](SharedSettings& s) {
        if (std::find(s.pinned.begin(), s.pinned.end(), path) == s.pinned.end()) s.pinned.push_back(path);
    });
}

- (void)unpinFolder:(const Path&)path {
    AppModel::Get().EditShared([&](SharedSettings& s) { s.pinned.erase(std::remove(s.pinned.begin(), s.pinned.end(), path), s.pinned.end()); });
}

- (void)leaveVolume:(const Path&)root {
    const Utf8 key = macos::PathKeyOf(root);
    for (EPWindowController* w in g_windows) {
        if (!w.tabs) continue;
        std::vector<TabId> ids;
        for (int s = 0; s < 2; ++s)
            for (const TabState& t : w.tabs->State().Pane(static_cast<PaneSide>(s)).tabs) {
                const Utf8 k = macos::PathKeyOf(t.currentPath);
                if (k == key || IsUnderKey(k, key)) ids.push_back(t.id);
            }
        for (TabId id : ids) w.tabs->Navigate(id, macos::ComputerPath());
    }
}

- (void)ejectVolume:(const Path&)root {
    [self leaveVolume:root];
    __weak EPWindowController* weakSelf = self;
    // Cho các tab kịp rời volume (đóng theo dõi thư mục) rồi mới tháo.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 400 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        EPEject(root, [weakSelf, root](NSString* error) {
            EPWindowController* s = weakSelf;
            if (error && s) EPShowError(s.window, [NSString stringWithFormat:@"Couldn't eject “%@”", TabTitle(root)], error);
            AppModel::Get().ReloadPlaces();
        });
    });
}

// ---------------------------------------------------------------------------
// Tag Finder
// ---------------------------------------------------------------------------

- (NSMenu*)tagsMenuFor:(const std::vector<Path>&)paths {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@"Tags"];
    NSArray* rep = Strings(paths);
    for (const macos::FinderTag& t : AppModel::Get().Tags()) {
        bool all = !paths.empty();
        for (const Path& p : paths) {
            const auto* tags = [[EPIconCache shared] tagsForPath:p];
            all = all && tags && std::any_of(tags->begin(), tags->end(), [&](const macos::FinderTag& x) { return x.name == t.name; });
        }
        NSMenuItem* mi = [self item:menu title:NS(t.name) action:@selector(menuToggleTag:) rep:@{@"paths" : rep, @"name" : NS(t.name), @"color" : @(t.color)}];
        mi.state = all ? NSControlStateValueOn : NSControlStateValueOff;
        const int color = t.color;
        mi.image = [NSImage imageWithSize:NSMakeSize(12, 12)
                                  flipped:NO
                           drawingHandler:^BOOL(NSRect r) {
                               NSBezierPath* dot = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(r, 1, 1)];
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
    [menu addItem:[NSMenuItem separatorItem]];
    [self item:menu title:@"New Tag…" action:@selector(menuNewTag:) rep:rep];
    [self item:menu title:@"Remove All Tags" action:@selector(menuClearTags:) rep:rep];
    return menu;
}

- (void)menuToggleTag:(NSMenuItem*)item {
    NSDictionary* d = item.representedObject;
    macos::FinderTag tag{U8(d[@"name"]), [d[@"color"] intValue]};
    [self applyTag:tag toPaths:PathsOf(d[@"paths"]) add:item.state != NSControlStateValueOn];
}

- (void)menuNewTag:(NSMenuItem*)item {
    NSString* name = EPPrompt(self.window, @"New Tag", @"Tag name:", @"", @"Add");
    if (!name) return;
    macos::FinderTag tag{U8(name), 0};
    AppModel::Get().RememberTag(tag);
    [self applyTag:tag toPaths:PathsOf(item.representedObject) add:YES];
}

- (void)menuClearTags:(NSMenuItem*)item {
    const std::vector<Path> paths = PathsOf(item.representedObject);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        for (const Path& p : paths) (void)macos::WriteTags(p, {});
        dispatch_async(dispatch_get_main_queue(), ^{
            for (const Path& p : paths) [[EPIconCache shared] setTags:std::vector<macos::FinderTag>{} forPath:p];
        });
    });
}

- (void)applyTag:(const macos::FinderTag&)tag toPaths:(const std::vector<Path>&)paths add:(BOOL)add {
    if (paths.empty() || tag.name.empty()) return;
    const std::vector<Path> copy = paths;
    const macos::FinderTag t = tag;
    __weak EPWindowController* weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        auto results = std::make_shared<std::vector<std::pair<Path, std::vector<macos::FinderTag>>>>();
        auto error = std::make_shared<std::optional<FsError>>();
        for (const Path& p : copy) {
            std::vector<macos::FinderTag> tags = macos::ReadTags(p);
            tags.erase(std::remove_if(tags.begin(), tags.end(), [&](const macos::FinderTag& x) { return x.name == t.name; }), tags.end());
            if (add) tags.push_back(t);
            if (auto r = macos::WriteTags(p, tags); !r) {
                if (!*error) *error = r.Error();
                continue;
            }
            results->emplace_back(p, std::move(tags));
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            for (const auto& [p, tags] : *results) [[EPIconCache shared] setTags:tags forPath:p];
            if (*error) EPShowError(weakSelf.window, @"Couldn't change tags", ErrorText(**error));
            // Thư mục tag đang mở có thể vừa thêm / bớt mục.
            for (EPWindowController* w in g_windows)
                for (int s = 0; s < 2; ++s)
                    if (const TabState* tab = [w activeTab:static_cast<PaneSide>(s)]; tab && macos::IsTagPath(tab->currentPath))
                        w.tabs->Refresh(tab->id);
        });
    });
}

// ---------------------------------------------------------------------------
// Kéo-thả
// ---------------------------------------------------------------------------

+ (NSArray<NSPasteboardType>*)fileDropTypes {
    NSMutableArray* types = [NSMutableArray arrayWithObject:NSPasteboardTypeFileURL];
    [types addObjectsFromArray:NSFilePromiseReceiver.readableDraggedTypes];
    return types;
}

- (DropEffect)effectFor:(id<NSDraggingInfo>)info targetDir:(const Path&)targetDir sources:(std::vector<Path>&)sources {
    NSArray<NSURL*>* urls = [info.draggingPasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                                   options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    sources = PathsFromURLs(urls);
    if (sources.empty()) return DropEffect::None;
    const NSEventModifierFlags mods = NSEvent.modifierFlags;
    const NSDragOperation mask = info.draggingSourceOperationMask;
    DropQuery q;
    // Như Finder: ⌥ = copy, ⌘ = di chuyển (Core: ctrl = copy, shift = move, như Explorer).
    q.ctrl = (mods & NSEventModifierFlagOption) != 0;
    q.shift = (mods & NSEventModifierFlagCommand) != 0;
    if (mask & NSDragOperationCopy) q.allowed |= static_cast<uint8_t>(DropEffect::Copy);
    if (mask & (NSDragOperationMove | NSDragOperationGeneric)) q.allowed |= static_cast<uint8_t>(DropEffect::Move);
    if (mask & NSDragOperationLink) q.allowed |= static_cast<uint8_t>(DropEffect::Link);
    return DecideDropEffect(targetDir, sources, q, AppModel::Get().fs);
}

- (NSDragOperation)dropOperationFor:(id<NSDraggingInfo>)info targetDir:(const Path&)targetDir {
    std::vector<Path> sources;
    switch ([self effectFor:info targetDir:targetDir sources:sources]) {
    case DropEffect::Copy: return NSDragOperationCopy;
    case DropEffect::Move: return NSDragOperationMove;
    case DropEffect::Link: return NSDragOperationLink;
    case DropEffect::None: break;
    }
    // File hứa hẹn (Mail, Photos, trình duyệt, trình giải nén...): ứng dụng nguồn tự ghi file vào thư mục đích.
    if (sources.empty() && !targetDir.Empty() &&
        [info.draggingPasteboard canReadObjectForClasses:@[ [NSFilePromiseReceiver class] ] options:@{}])
        return NSDragOperationCopy;
    return NSDragOperationNone;
}

- (BOOL)performDrop:(id<NSDraggingInfo>)info targetDir:(const Path&)targetDir {
    std::vector<Path> sources;
    const DropEffect effect = [self effectFor:info targetDir:targetDir sources:sources];
    if (targetDir.Empty()) {   // thả vào Pinned: ghim các thư mục
        for (const Path& p : sources)
            if (IsDir(p)) [self pinFolder:p];
        return effect != DropEffect::None;
    }
    if (effect == DropEffect::Copy || effect == DropEffect::Move) {
        [self submitJob:effect == DropEffect::Move ? JobType::Move : JobType::Copy sources:std::move(sources) target:targetDir];
        return YES;
    }
    if (sources.empty()) {
        NSArray<NSFilePromiseReceiver*>* promises = [info.draggingPasteboard readObjectsForClasses:@[ [NSFilePromiseReceiver class] ]
                                                                                           options:@{}];
        NSURL* dest = URLFor(targetDir);
        if (!promises.count || !dest) return NO;
        static NSOperationQueue* queue = [] {
            NSOperationQueue* q = [[NSOperationQueue alloc] init];
            q.qualityOfService = NSQualityOfServiceUserInitiated;
            return q;
        }();
        __weak EPWindowController* weakSelf = self;
        for (NSFilePromiseReceiver* r in promises) {
            [r receivePromisedFilesAtDestination:dest
                                         options:@{}
                                  operationQueue:queue
                                          reader:^(NSURL* file, NSError* error) {
                                              if (!error) return;
                                              dispatch_async(dispatch_get_main_queue(), ^{
                                                  EPShowError(weakSelf.window, @"Couldn't receive the dropped item",
                                                              error.localizedDescription);
                                              });
                                          }];
        }
        return YES;
    }
    return NO;
}

// ---------------------------------------------------------------------------
// Xem trước / Quick Look
// ---------------------------------------------------------------------------

- (void)selectionChanged:(PaneSide)side {
    if (side != [self activeSide] || !_showPreview) return;
    const auto paths = [self selectedPaths:side];
    if (paths.size() == 1 && !macos::IsVirtual(paths[0])) {
        _preview.previewItem = URLFor(paths[0]);
        auto st = AppModel::Get().fs.Stat(paths[0]);
        _previewInfo.stringValue = st ? [NSString stringWithFormat:@"%@\n%@%@", TabTitle(paths[0]),
                                                                   KindText(paths[0].FileName(), st->flags),
                                                                   (st->flags & EntryFlag_Directory)
                                                                       ? @""
                                                                       : [NSString stringWithFormat:@" · %@ · %@", FormatSize(st->size),
                                                                                                    FormatTime(st->modifiedTime)]]
                                      : TabTitle(paths[0]);
    } else {
        _preview.previewItem = nil;
        uint64_t bytes = 0;
        const TabState* tab = [self activeTab:side];
        if (tab && tab->view.snapshot)
            for (uint32_t e : tab->selection.entries)
                if (e < tab->view.snapshot->entries.size()) bytes += tab->view.snapshot->entries[e].size;
        _previewInfo.stringValue = paths.empty() ? @"No selection"
                                                 : [NSString stringWithFormat:@"%@ · %@", CountText(paths.size(), @"item"), FormatSize(bytes)];
    }
    if ([QLPreviewPanel sharedPreviewPanelExists] && [QLPreviewPanel sharedPreviewPanel].visible)
        [[QLPreviewPanel sharedPreviewPanel] reloadData];
}

- (void)toggleQuickLook {
    QLPreviewPanel* panel = [QLPreviewPanel sharedPreviewPanel];
    if (panel.visible) [panel orderOut:nil];
    else [panel makeKeyAndOrderFront:nil];
}

- (BOOL)acceptsPreviewPanelControl:(QLPreviewPanel*)panel { return YES; }
- (void)beginPreviewPanelControl:(QLPreviewPanel*)panel {
    panel.dataSource = self;
    panel.delegate = self;
}
- (void)endPreviewPanelControl:(QLPreviewPanel*)panel {
    panel.dataSource = nil;
    panel.delegate = nil;
}
- (NSInteger)numberOfPreviewItemsInPreviewPanel:(QLPreviewPanel*)panel {
    return static_cast<NSInteger>([self selection].size());
}
- (id<QLPreviewItem>)previewPanel:(QLPreviewPanel*)panel previewItemAtIndex:(NSInteger)index {
    const auto paths = [self selection];
    return index >= 0 && static_cast<size_t>(index) < paths.size() ? URLFor(paths[static_cast<size_t>(index)]) : nil;
}
- (BOOL)previewPanel:(QLPreviewPanel*)panel handleEvent:(NSEvent*)event {
    // Mũi tên trong Quick Look: chuyển sang danh sách để đổi mục, như Finder.
    if (event.type == NSEventTypeKeyDown) {
        [[self paneFor:[self activeSide]] focusList];
        [self.window sendEvent:event];
        return YES;
    }
    return NO;
}
- (NSRect)previewPanel:(QLPreviewPanel*)panel sourceFrameOnScreenForPreviewItem:(id<QLPreviewItem>)item {
    const TabState* tab = [self activeTab:[self activeSide]];
    if (!tab || !tab->selection.focus) return NSZeroRect;
    auto row = RowOfEntry(tab->view, *tab->selection.focus);
    return row ? [[self paneFor:[self activeSide]] screenRectForRow:*row] : NSZeroRect;
}

// ---------------------------------------------------------------------------
// Job, xung đột
// ---------------------------------------------------------------------------

- (void)startJobTimer {
    if (_jobTimer) return;
    __weak EPWindowController* weakSelf = self;
    _jobTimer = [NSTimer scheduledTimerWithTimeInterval:0.25
                                                repeats:YES
                                                  block:^(NSTimer*) {
                                                      [weakSelf updateJobs];
                                                  }];
    [self updateJobs];
}

- (void)updateJobs {
    JobQueue* jobs = _app ? _app->Jobs() : nullptr;
    const std::vector<JobProgress> all = jobs ? jobs->Snapshot() : std::vector<JobProgress>{};
    const auto now = std::chrono::steady_clock::now();
    std::vector<JobProgress> shown;
    bool active = false, pendingClear = false;
    for (const JobProgress& j : all) {
        if (!IsFinished(j.state)) {
            active = true;
            shown.push_back(j);
            continue;
        }
        auto [it, inserted] = _finishedAt.emplace(j.id, now);
        // Kết quả hiện 4 giây (lỗi: 10 giây).
        const auto keep = j.state == JobState::Failed ? std::chrono::seconds(10) : std::chrono::seconds(4);
        if (now - it->second < keep) {
            shown.push_back(j);
            pendingClear = true;
        }
    }
    if (!active && !pendingClear && !all.empty() && jobs) {
        jobs->ClearFinished();
        _finishedAt.clear();
        _jobTitles.clear();
    }
    [_jobsView update:shown titles:_jobTitles];
    _jobsView.hidden = shown.empty();
    [(EPAppDelegate*)NSApp.delegate updateDockBadge];
    if (!active && !pendingClear && _conflicts.empty() && !_conflictOpen) {
        [_jobTimer invalidate];
        _jobTimer = nil;
        if (_backgroundMode) [self finishBackgroundClose];
    }
}

- (BOOL)hasActiveOperations {
    return (_app && _app->Jobs() && _app->Jobs()->HasActiveJobs()) || !_conflicts.empty() || _conflictOpen;
}

- (void)enqueueConflict:(const ConflictRequest&)r reply:(ConflictReply)reply {
    _conflicts.emplace_back(r, std::move(reply));
    [self processConflicts];
}

- (void)processConflicts {
    if (_conflictOpen || _conflicts.empty() || !_app || !_app->Jobs()) return;
    auto [request, reply] = std::move(_conflicts.front());
    _conflicts.pop_front();
    JobType type = JobType::Copy;
    for (const JobProgress& j : _app->Jobs()->Snapshot())
        if (j.id == request.job) type = j.type;
    _conflictOpen = YES;
    if (_backgroundMode) [self.window makeKeyAndOrderFront:nil];   // cần người dùng trả lời
    __weak EPWindowController* weakSelf = self;
    EPAskConflict(self.window, request, type, [weakSelf, r = std::move(reply)](ConflictDecision d) mutable {
        r(d);
        EPWindowController* s = weakSelf;
        if (!s) return;
        s->_conflictOpen = NO;
        [s processConflicts];
    });
}

- (NSWindow*)dialogOwner { return self.window; }

// ---------------------------------------------------------------------------
// Workspaces
// ---------------------------------------------------------------------------

- (std::vector<SessionTab>)tabsForWorkspace:(bool&)truncated {
    std::vector<SessionTab> out;
    for (int s = 0; s < (_dualPane ? 2 : 1); ++s) {
        const PaneState& pane = _tabs->State().Pane(static_cast<PaneSide>(s));
        for (size_t i = 0; i < pane.tabs.size(); ++i) {
            const TabState& t = pane.tabs[i];
            const Path& p = t.currentPath.Empty() && t.pendingNav ? t.pendingNav->path : t.currentPath;
            if (!p.Empty()) out.push_back(SessionTab{static_cast<PaneSide>(s), p, i == pane.activeTab});
        }
    }
    const size_t limit = static_cast<size_t>(std::clamp(AppModel::Get().Shared().workspaceMaxTabs, 1, kWorkspaceTabsLimit));
    truncated = out.size() > limit;
    if (truncated) out.resize(limit);
    return out;
}

- (IBAction)workspaceButton:(id)sender {
    const auto& items = AppModel::Get().Workspaces().items;
    if (items.empty()) {
        [self saveNewWorkspace:nil];
        return;
    }
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    [self item:menu title:@"Save Tabs as a New Workspace…" action:@selector(saveNewWorkspace:) rep:nil];
    [menu addItem:[NSMenuItem separatorItem]];
    for (const Workspace& w : items) {
        NSMenuItem* mi = [self item:menu title:[NSString stringWithFormat:@"Update “%@”", NS(w.name)] action:@selector(updateWorkspaceItem:) rep:@(w.id)];
        mi.state = _currentWorkspace && *_currentWorkspace == w.id ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [menu addItem:[NSMenuItem separatorItem]];
    [self item:menu title:@"Manage Workspaces…" action:@selector(manageWorkspaces:) rep:nil];
    NSView* anchor = [sender isKindOfClass:[NSView class]] ? sender : self.window.contentView;
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, NSHeight(anchor.bounds) + 4) inView:anchor];
}

- (IBAction)saveWorkspace:(id)sender { [self workspaceButton:sender]; }

- (IBAction)saveNewWorkspace:(id)sender {
    bool truncated = false;
    std::vector<SessionTab> tabs = [self tabsForWorkspace:truncated];
    if (tabs.empty()) return;
    NSString* suggestion = TabTitle(tabs.front().path);
    NSString* name = EPPrompt(self.window, @"Save Workspace", @"Name of the workspace:", suggestion, @"Save");
    if (!name) return;
    const Utf8 n = U8(name);
    std::optional<uint64_t> existing;
    for (const Workspace& w : AppModel::Get().Workspaces().items)
        if (w.name == n) existing = w.id;
    if (existing && !EPConfirm(self.window, [NSString stringWithFormat:@"Replace the workspace “%@”?", name],
                               @"A workspace with this name already exists.", @"Replace"))
        return;
    uint64_t id = 0;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& store) {
        if (existing)
            if (Workspace* w = store.Find(*existing)) {
                w->tabs = tabs;
                id = w->id;
                return;
            }
        id = store.Add(n, tabs);
    });
    _currentWorkspace = id;
    if (truncated)
        EPShowError(self.window, @"Some tabs weren't saved",
                    [NSString stringWithFormat:@"A workspace keeps at most %d tabs (Settings › Workspaces).",
                                               AppModel::Get().Shared().workspaceMaxTabs]);
}

- (void)updateWorkspaceItem:(NSMenuItem*)item { [self updateWorkspace:[item.representedObject unsignedLongLongValue]]; }

- (void)updateWorkspace:(uint64_t)wsId {
    bool truncated = false;
    std::vector<SessionTab> tabs = [self tabsForWorkspace:truncated];
    if (tabs.empty()) return;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& store) {
        if (Workspace* w = store.Find(wsId)) w->tabs = tabs;
    });
    _currentWorkspace = wsId;
}

- (void)manageWorkspaces:(id)sender { [NSApp sendAction:@selector(showWorkspaceSettings:) to:nil from:self]; }

- (void)openWorkspace:(uint64_t)wsId newWindow:(BOOL)newWindow {
    const Workspace* w = AppModel::Get().Workspaces().Find(wsId);
    if (!w) return;
    if (newWindow) {
        Session layout = [self currentSession];
        layout.tabs.clear();
        layout.placement.reset();
        NSRect f = NSOffsetRect(self.window.frame, 40, -40);
        EPWindowController* c = [[EPWindowController alloc] initWithSession:&layout
                                                                       tabs:std::vector<SessionTab>{}
                                                                  workspace:wsId
                                                                      frame:f];
        [c showWindow:nil];
        return;
    }
    const std::vector<SessionTab> tabs = w->tabs;
    if (!_dualPane && std::any_of(tabs.begin(), tabs.end(), [](const SessionTab& t) { return t.side == PaneSide::Right; })) {
        _dualPane = YES;
        [self applyLayoutVisibility];
    }
    std::optional<TabId> activate[2];
    for (const SessionTab& t : tabs) {
        const PaneSide side = t.side == PaneSide::Right && _dualPane ? PaneSide::Right : PaneSide::Left;
        const TabId id = [self openTab:t.path side:side activate:NO];
        if (t.active || !activate[static_cast<int>(side)]) activate[static_cast<int>(side)] = id;
    }
    for (int s = 0; s < 2; ++s)
        if (activate[s]) _tabs->ActivateTab(*activate[s]);
    _tabs->SetActivePane(PaneSide::Left);
    _currentWorkspace = wsId;
}

- (void)showWorkspaceMenu:(uint64_t)wsId at:(NSPoint)point inView:(NSView*)view {
    const Workspace* w = AppModel::Get().Workspaces().Find(wsId);
    if (!w) return;
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    NSNumber* rep = @(wsId);
    [self item:menu title:@"Open" action:@selector(wsOpen:) rep:rep];
    [self item:menu title:@"Open in New Window" action:@selector(wsOpenNewWindow:) rep:rep];
    [menu addItem:[NSMenuItem separatorItem]];
    [self item:menu title:@"Update with Open Tabs" action:@selector(updateWorkspaceItem:) rep:rep];
    [self item:menu title:@"Rename…" action:@selector(wsRename:) rep:rep];
    [self item:menu title:@"Hide from Sidebar" action:@selector(wsHide:) rep:rep];
    [self item:menu title:@"Delete…" action:@selector(wsDelete:) rep:rep];
    [menu addItem:[NSMenuItem separatorItem]];
    [self item:menu title:@"Manage Workspaces…" action:@selector(manageWorkspaces:) rep:nil];
    [menu popUpMenuPositioningItem:nil atLocation:point inView:view];
}

- (void)wsOpen:(NSMenuItem*)item { [self openWorkspace:[item.representedObject unsignedLongLongValue] newWindow:NO]; }
- (void)wsOpenNewWindow:(NSMenuItem*)item { [self openWorkspace:[item.representedObject unsignedLongLongValue] newWindow:YES]; }
- (void)wsRename:(NSMenuItem*)item {
    const uint64_t id = [item.representedObject unsignedLongLongValue];
    const Workspace* w = AppModel::Get().Workspaces().Find(id);
    if (!w) return;
    NSString* name = EPPrompt(self.window, @"Rename Workspace", @"New name:", NS(w->name), @"Rename");
    if (!name) return;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        if (Workspace* x = s.Find(id)) x->name = U8(name);
    });
}
- (void)wsHide:(NSMenuItem*)item {
    const uint64_t id = [item.representedObject unsignedLongLongValue];
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        if (Workspace* x = s.Find(id)) x->enabled = false;
    });
}
- (void)wsDelete:(NSMenuItem*)item {
    const uint64_t id = [item.representedObject unsignedLongLongValue];
    const Workspace* w = AppModel::Get().Workspaces().Find(id);
    if (!w || !EPConfirm(self.window, [NSString stringWithFormat:@"Delete the workspace “%@”?", NS(w->name)],
                         @"The folders themselves aren't touched.", @"Delete", true))
        return;
    AppModel::Get().EditWorkspaces([&](WorkspaceStore& s) {
        s.items.erase(std::remove_if(s.items.begin(), s.items.end(), [&](const Workspace& x) { return x.id == id; }), s.items.end());
    });
    if (_currentWorkspace == id) _currentWorkspace.reset();
}

// ---------------------------------------------------------------------------
// Cột
// ---------------------------------------------------------------------------

- (void)setColumnWidth:(float)width forColumn:(int)column {
    if (column >= 0 && column < kColumnCount) _colWidth[column] = width;
}

- (void)setColumn:(int)column visible:(BOOL)visible {
    if (column <= kColName || column >= kColumnCount) return;
    auto it = std::find(_columns.begin(), _columns.end(), column);
    if (visible == (it != _columns.end())) return;
    if (visible) _columns.push_back(column);
    else _columns.erase(it);
    [_panes[0] reloadLayout];
    [_panes[1] reloadLayout];
}

- (void)setColumnOrder:(const std::vector<int>&)order {
    std::vector<int> cols{kColName};
    for (int c : order)
        if (c > kColName && c < kColumnCount && std::find(cols.begin(), cols.end(), c) == cols.end()) cols.push_back(c);
    _columns = std::move(cols);
}

// ---------------------------------------------------------------------------
// Phiên, đóng cửa sổ
// ---------------------------------------------------------------------------

- (Session)currentSession {
    Session s;
    s.activePane = [self activeSide];
    s.showHidden = _showHidden;
    s.dualPane = _dualPane;
    s.showSidebar = _showSidebar;
    s.viewMode = static_cast<int>(_viewMode);
    s.showExtensions = _showExtensions;
    s.showPreview = _showPreview;
    for (int c = 0; c < 4; ++c) s.columnWidths[c] = _colWidth[c];
    s.columnOrder = _columns;
    s.previewWidth = _previewWidth;
    s.sidebarCollapsed = _sidebarCollapsed;
    const NSRect f = self.window.frame;
    WindowPlacement p;
    p.flags = 1;
    p.showCmd = self.window.zoomed ? 3 : 1;
    p.left = static_cast<int32_t>(f.origin.x);
    p.top = static_cast<int32_t>(f.origin.y);
    p.right = static_cast<int32_t>(f.origin.x + f.size.width);
    p.bottom = static_cast<int32_t>(f.origin.y + f.size.height);
    s.placement = p;
    if (_tabs) {
        for (int side = 0; side < 2; ++side) {
            const PaneState& pane = _tabs->State().Pane(static_cast<PaneSide>(side));
            for (size_t i = 0; i < pane.tabs.size(); ++i)
                if (!pane.tabs[i].currentPath.Empty())
                    s.tabs.push_back(SessionTab{static_cast<PaneSide>(side), pane.tabs[i].currentPath, i == pane.activeTab});
        }
    }
    return s;
}

- (void)saveSession {
    if (_app) AppModel::Get().SaveSession([self currentSession]);
}

- (BOOL)windowShouldClose:(NSWindow*)sender {
    if (_closing || _backgroundMode) return YES;
    if (![self hasActiveOperations]) return YES;
    // Không bao giờ đóng âm thầm khi đang copy: mặc định chạy tiếp ở nền.
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"File operations are still running";
    alert.informativeText = @"The window can close now and the operations keep running; the window goes away by itself "
                            @"when they finish.";
    [alert addButtonWithTitle:@"Keep Running in Background"];
    [alert addButtonWithTitle:@"Stop Operations"].hasDestructiveAction = YES;
    [alert addButtonWithTitle:@"Cancel"];
    const NSModalResponse r = [alert runModal];
    if (r == NSAlertThirdButtonReturn) return NO;
    if (r == NSAlertSecondButtonReturn && _app && _app->Jobs()) _app->Jobs()->CancelAll();
    [self saveSession];
    _backgroundMode = YES;
    [self.window orderOut:nil];
    [self startJobTimer];
    return NO;
}

- (void)finishBackgroundClose {
    _closing = YES;
    [self.window close];
}

- (void)windowWillClose:(NSNotification*)note {
    if (!_backgroundMode) [self saveSession];
    [_jobTimer invalidate];
    _jobTimer = nil;
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    if ([QLPreviewPanel sharedPreviewPanelExists] && [QLPreviewPanel sharedPreviewPanel].dataSource == (id)self)
        [[QLPreviewPanel sharedPreviewPanel] orderOut:nil];
    _preview.previewItem = nil;
    [_panes[0] shutdownSearch];
    [_panes[1] shutdownSearch];
    _host->Detach();
    if (_app) _app->StopJobs();   // chờ thao tác ghi dừng hẳn, file ghi dở được dọn
    _tabs = nullptr;
    _app.reset();
    [g_windows removeObject:self];
    [(EPAppDelegate*)NSApp.delegate updateDockBadge];
}

- (void)windowDidBecomeKey:(NSNotification*)note { [self render]; }

@end
