#import "PaneController.h"

#import <Carbon/Carbon.h>   // kVK_* (mã phím)

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>

#include "AppModel.h"
#include "FileNames.h"
#include "FileSearch.h"   // FoldCaseUtf8
#include "Format.h"
#include "Selection.h"
#include "UiTypes.h"
#include "macos/MacUtil.h"

#import "BreadcrumbView.h"
#import "Dialogs.h"
#import "FileViews.h"
#import "IconCache.h"
#import "PaneSearchView.h"
#import "TabBarView.h"
#import "WindowController.h"

namespace {

NSString* const kGridItemId = @"EPGridItem";
NSString* const kNameCellId = @"EPName";
NSString* const kTextCellId = @"EPText";

NSString* ColumnId(int c) { return [NSString stringWithFormat:@"%d", c]; }
int ColumnOf(NSTableColumn* col) { return col.identifier.intValue; }

NSString* ColumnTitle(int c) {
    switch (c) {
    case kColName: return @"Name";
    case kColType: return @"Kind";
    case kColSize: return @"Size";
    case kColModified: return @"Date Modified";
    case kColTags: return @"Tags";
    default: return @"";
    }
}

float DefaultWidth(int c) {
    switch (c) {
    case kColName: return 320;
    case kColType: return 150;
    case kColSize: return 90;
    case kColModified: return 170;
    case kColTags: return 110;
    default: return 100;
    }
}

NSString* SortKeyFor(int c) {
    switch (c) {
    case kColName: return @"name";
    case kColType: return @"kind";
    case kColSize: return @"size";
    case kColModified: return @"date";
    default: return nil;
    }
}

NSButton* NavButton(NSString* symbol, NSString* tip, id target, SEL action) {
    NSImage* image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:tip];
    NSButton* b = [NSButton buttonWithImage:image target:target action:action];
    b.bezelStyle = NSBezelStyleTexturedRounded;
    b.bordered = NO;
    b.toolTip = tip;
    b.translatesAutoresizingMaskIntoConstraints = NO;
    [b.widthAnchor constraintEqualToConstant:26].active = YES;
    return b;
}

} // namespace


@interface EPPaneController () <NSTableViewDataSource, NSTableViewDelegate, NSCollectionViewDataSource,
                                NSCollectionViewDelegate, NSCollectionViewDelegateFlowLayout, EPFileListHost,
                                EPTabBarDelegate, NSTextFieldDelegate, NSMenuDelegate>
@end

@implementation EPPaneController {
    __weak EPWindowController* _owner;
    PaneSide _side;

    EPTabBarView* _tabBar;
    NSButton* _back;
    NSButton* _forward;
    NSButton* _up;
    NSButton* _reload;
    EPBreadcrumbView* _pathControl;
    NSTextField* _pathField;
    BOOL _beginningEditPath;   // đang chuyển focus vào _pathField: bỏ qua controlTextDidEndEditing giả
    NSView* _banner;
    NSTextField* _bannerText;
    NSButton* _bannerParent;
    NSButton* _bannerClose;
    NSView* _listHost;
    NSScrollView* _tableScroll;
    EPFileTableView* _table;
    NSScrollView* _gridScroll;
    EPFileCollectionView* _grid;
    NSTextField* _status;
    NSProgressIndicator* _spinner;
    EPPaneSearch* _search;   // ô tìm kiếm cạnh nút Làm mới + danh sách kết quả (PaneSearchView.h)

    // Bản sao view đang hiển thị: AppKit đọc từ đây, không đọc thẳng Core (số hàng phải khớp reloadData).
    DirectoryView _view;
    std::vector<uint32_t> _rowOfEntry;   // entry → hàng; UINT32_MAX nếu bị lọc
    TabId _shownTab;
    Path _shownPath;
    std::vector<uint32_t> _shownSelection;
    ViewMode _shownMode;
    BOOL _applyingSelection;
    BOOL _applyingSort;
    std::map<TabId, uint64_t> _dismissedError;   // tab → pendingGeneration của lỗi đã bấm ×

    // Gõ để nhảy.
    std::string _typeAhead;
    std::chrono::steady_clock::time_point _typeAheadAt;

    // Sửa tên tại chỗ (Chi tiết).
    NSTextField* _renameField;
    Path _renamePath;
    NSString* _renameOriginal;
}

- (instancetype)initWithOwner:(EPWindowController*)owner side:(PaneSide)side {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        _owner = owner;
        _side = side;
        _shownMode = static_cast<ViewMode>(-1);
    }
    return self;
}

- (PaneSide)side { return _side; }

// ---------------------------------------------------------------------------
// Dựng view
// ---------------------------------------------------------------------------

- (void)loadView {
    NSView* root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 600, 500)];

    _tabBar = [[EPTabBarView alloc] initWithFrame:NSZeroRect];
    _tabBar.delegate = self;
    _tabBar.translatesAutoresizingMaskIntoConstraints = NO;

    _back = NavButton(@"chevron.left", @"Back (⌘[) — right-click for history", self, @selector(goBack:));
    _forward = NavButton(@"chevron.right", @"Forward (⌘]) — right-click for history", self, @selector(goForward:));
    _up = NavButton(@"arrow.up", @"Enclosing folder (⌘↑)", self, @selector(goUp:));
    _reload = NavButton(@"arrow.clockwise", @"Refresh (⌘R)", self, @selector(reload:));
    _back.menu = [[NSMenu alloc] initWithTitle:@"back"];
    _back.menu.delegate = self;
    _forward.menu = [[NSMenu alloc] initWithTitle:@"forward"];
    _forward.menu.delegate = self;

    _pathControl = [[EPBreadcrumbView alloc] initWithFrame:NSZeroRect];
    _pathControl.translatesAutoresizingMaskIntoConstraints = NO;
    __weak EPPaneController* weakSelf = self;
    _pathControl.onNavigate = ^(EPCrumb* c) { [weakSelf crumbNavigate:c]; };
    _pathControl.onEdit = ^{ [weakSelf crumbEdit]; };
    _pathControl.childrenMenu = ^NSMenu*(EPCrumb* c) { return [weakSelf crumbChildrenMenu:c]; };
    _pathControl.contextMenu = ^NSMenu*(EPCrumb* c, NSEvent* e) { return [weakSelf pathMenuFor:c event:e]; };
    [_pathControl setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_pathControl setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                           forOrientation:NSLayoutConstraintOrientationHorizontal];

    _pathField = [NSTextField textFieldWithString:@""];
    _pathField.translatesAutoresizingMaskIntoConstraints = NO;
    _pathField.delegate = self;
    _pathField.hidden = YES;
    _pathField.placeholderString = @"Type a path: /Volumes/…, ~/Documents, $HOME/…";

    _search = [[EPPaneSearch alloc] initWithOwner:_owner side:_side];
    _search.onChanged = ^{ [weakSelf updateStatus]; };
    _search.onFocusList = ^{ [weakSelf focusList]; };

    NSStackView* nav =
        [NSStackView stackViewWithViews:@[ _back, _forward, _up, _pathControl, _pathField, _reload, _search.field ]];
    nav.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    nav.spacing = 4;
    nav.distribution = NSStackViewDistributionFill;
    nav.edgeInsets = NSEdgeInsetsMake(4, 8, 4, 8);
    for (NSView* v in @[ _back, _forward, _up, _reload ])
        [v setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    nav.translatesAutoresizingMaskIntoConstraints = NO;
    [_pathControl.heightAnchor constraintEqualToConstant:26].active = YES;

    // Banner: thư mục không còn truy cập được / không mở được.
    _banner = [[NSView alloc] init];
    _banner.wantsLayer = YES;
    _banner.layer.backgroundColor = [NSColor.systemYellowColor colorWithAlphaComponent:0.18].CGColor;
    _banner.translatesAutoresizingMaskIntoConstraints = NO;
    _bannerText = [NSTextField wrappingLabelWithString:@""];
    _bannerText.translatesAutoresizingMaskIntoConstraints = NO;
    _bannerParent = [NSButton buttonWithTitle:@"Go to Enclosing Folder" target:self action:@selector(bannerParent:)];
    _bannerClose = [NSButton buttonWithTitle:@"Close Tab" target:self action:@selector(bannerClose:)];
    NSStackView* bannerRow = [NSStackView stackViewWithViews:@[ _bannerText, _bannerParent, _bannerClose ]];
    bannerRow.translatesAutoresizingMaskIntoConstraints = NO;
    bannerRow.edgeInsets = NSEdgeInsetsMake(4, 8, 4, 8);
    [_banner addSubview:bannerRow];
    [NSLayoutConstraint activateConstraints:@[
        [bannerRow.leadingAnchor constraintEqualToAnchor:_banner.leadingAnchor],
        [bannerRow.trailingAnchor constraintEqualToAnchor:_banner.trailingAnchor],
        [bannerRow.topAnchor constraintEqualToAnchor:_banner.topAnchor],
        [bannerRow.bottomAnchor constraintEqualToAnchor:_banner.bottomAnchor],
    ]];
    _banner.hidden = YES;

    _listHost = [[NSView alloc] init];
    _listHost.translatesAutoresizingMaskIntoConstraints = NO;
    [self buildTable];
    [self buildGrid];
    NSView* results = _search.resultsView;   // phủ lên bảng / lưới khi tab có truy vấn
    [_listHost addSubview:results];
    [NSLayoutConstraint activateConstraints:@[
        [results.leadingAnchor constraintEqualToAnchor:_listHost.leadingAnchor],
        [results.trailingAnchor constraintEqualToAnchor:_listHost.trailingAnchor],
        [results.topAnchor constraintEqualToAnchor:_listHost.topAnchor],
        [results.bottomAnchor constraintEqualToAnchor:_listHost.bottomAnchor],
    ]];

    _status = [NSTextField labelWithString:@""];
    _status.font = [NSFont systemFontOfSize:11];
    _status.textColor = NSColor.secondaryLabelColor;
    _status.lineBreakMode = NSLineBreakByTruncatingTail;
    _spinner = [[NSProgressIndicator alloc] init];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    NSStackView* statusRow = [NSStackView stackViewWithViews:@[ _spinner, _status ]];
    statusRow.edgeInsets = NSEdgeInsetsMake(2, 8, 3, 8);
    statusRow.translatesAutoresizingMaskIntoConstraints = NO;

    NSStackView* column = [NSStackView stackViewWithViews:@[ _tabBar, nav, _banner, _listHost, statusRow ]];
    column.orientation = NSUserInterfaceLayoutOrientationVertical;
    column.spacing = 0;
    column.alignment = NSLayoutAttributeLeading;
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [column.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [column.topAnchor constraintEqualToAnchor:root.topAnchor],
        [column.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [_tabBar.widthAnchor constraintEqualToAnchor:column.widthAnchor],
        [_tabBar.heightAnchor constraintEqualToConstant:34],
        [nav.widthAnchor constraintEqualToAnchor:column.widthAnchor],
        [_banner.widthAnchor constraintEqualToAnchor:column.widthAnchor],
        [_listHost.widthAnchor constraintEqualToAnchor:column.widthAnchor],
        [statusRow.widthAnchor constraintEqualToAnchor:column.widthAnchor],
    ]];
    [_listHost setContentHuggingPriority:1 forOrientation:NSLayoutConstraintOrientationVertical];
    self.view = root;

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(iconsChanged:)
                                                 name:kEPIconsChangedNotification
                                               object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(iconsChanged:)
                                                 name:kEPTagsChangedNotification
                                               object:nil];
    [self reloadLayout];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)pinScroll:(NSScrollView*)scroll {
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [_listHost addSubview:scroll];
    [NSLayoutConstraint activateConstraints:@[
        [scroll.leadingAnchor constraintEqualToAnchor:_listHost.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:_listHost.trailingAnchor],
        [scroll.topAnchor constraintEqualToAnchor:_listHost.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:_listHost.bottomAnchor],
    ]];
}

- (void)buildTable {
    _table = [[EPFileTableView alloc] init];
    _table.host = self;
    _table.dataSource = self;
    _table.delegate = self;
    _table.allowsMultipleSelection = YES;
    _table.allowsEmptySelection = YES;
    _table.allowsColumnReordering = YES;
    _table.allowsColumnResizing = YES;
    _table.allowsTypeSelect = NO;   // gõ để nhảy do Core (TypeAheadRow), giống mọi kiểu xem
    _table.usesAlternatingRowBackgroundColors = YES;
    _table.style = NSTableViewStyleFullWidth;
    _table.rowHeight = 22;
    _table.intercellSpacing = NSMakeSize(6, 2);
    _table.columnAutoresizingStyle = NSTableViewNoColumnAutoresizing;
    [_table setDraggingSourceOperationMask:NSDragOperationEvery forLocal:NO];
    [_table setDraggingSourceOperationMask:NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink forLocal:YES];
    [_table registerForDraggedTypes:[EPWindowController fileDropTypes]];
    _table.headerView.menu = [[NSMenu alloc] initWithTitle:@"columns"];
    _table.headerView.menu.delegate = self;

    _tableScroll = [[NSScrollView alloc] init];
    _tableScroll.documentView = _table;
    _tableScroll.hasVerticalScroller = YES;
    _tableScroll.hasHorizontalScroller = YES;
    _tableScroll.autohidesScrollers = YES;
    [self pinScroll:_tableScroll];

    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(columnResized:)
                                                 name:NSTableViewColumnDidResizeNotification
                                               object:_table];
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(columnMoved:)
                                                 name:NSTableViewColumnDidMoveNotification
                                               object:_table];
}

- (void)buildGrid {
    _grid = [[EPFileCollectionView alloc] init];
    _grid.host = self;
    _grid.dataSource = self;
    _grid.delegate = self;
    _grid.selectable = YES;
    _grid.allowsMultipleSelection = YES;
    _grid.allowsEmptySelection = YES;
    _grid.backgroundColors = @[ NSColor.controlBackgroundColor ];
    [_grid registerClass:[EPGridItem class] forItemWithIdentifier:kGridItemId];
    [_grid setDraggingSourceOperationMask:NSDragOperationEvery forLocal:NO];
    [_grid setDraggingSourceOperationMask:NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink forLocal:YES];
    [_grid registerForDraggedTypes:[EPWindowController fileDropTypes]];

    _gridScroll = [[NSScrollView alloc] init];
    _gridScroll.documentView = _grid;
    _gridScroll.hasVerticalScroller = YES;
    _gridScroll.autohidesScrollers = YES;
    [self pinScroll:_gridScroll];
}

// Kiểu xem / cột / ẩn đuôi đổi.
- (void)reloadLayout {
    EPWindowController* owner = _owner;
    if (!owner) return;
    const ViewMode mode = owner.viewMode;
    const BOOL details = mode == ViewMode::Details;
    _tableScroll.hidden = !details;
    _gridScroll.hidden = details;

    if (details) {
        // Dựng lại cột theo thứ tự / độ rộng của cửa sổ.
        _applyingSort = YES;
        while (_table.tableColumns.count) [_table removeTableColumn:_table.tableColumns.lastObject];
        for (int c : owner.columns) {
            NSTableColumn* col = [[NSTableColumn alloc] initWithIdentifier:ColumnId(c)];
            col.title = ColumnTitle(c);
            const float w = [owner columnWidth:c];
            col.width = w > 0 ? w : DefaultWidth(c);
            col.minWidth = c == kColName ? 120 : 50;
            if (NSString* key = SortKeyFor(c)) col.sortDescriptorPrototype = [NSSortDescriptor sortDescriptorWithKey:key ascending:YES];
            if (c == kColSize) col.headerCell.alignment = NSTextAlignmentRight;
            [_table addTableColumn:col];
        }
        _applyingSort = NO;
    } else {
        NSCollectionViewFlowLayout* layout = [[NSCollectionViewFlowLayout alloc] init];
        switch (mode) {
        case ViewMode::LargeIcons:
            layout.itemSize = NSMakeSize(104, 118);
            layout.minimumInteritemSpacing = 6;
            layout.minimumLineSpacing = 6;
            layout.sectionInset = NSEdgeInsetsMake(8, 8, 8, 8);
            layout.scrollDirection = NSCollectionViewScrollDirectionVertical;
            break;
        case ViewMode::SmallIcons:
            layout.itemSize = NSMakeSize(200, 24);
            layout.minimumInteritemSpacing = 4;
            layout.minimumLineSpacing = 2;
            layout.sectionInset = NSEdgeInsetsMake(6, 6, 6, 6);
            layout.scrollDirection = NSCollectionViewScrollDirectionVertical;
            break;
        default:   // List: xếp theo cột, cuộn ngang (như Windows)
            layout.itemSize = NSMakeSize(240, 22);
            layout.minimumInteritemSpacing = 0;
            layout.minimumLineSpacing = 8;
            layout.sectionInset = NSEdgeInsetsMake(4, 6, 4, 6);
            layout.scrollDirection = NSCollectionViewScrollDirectionHorizontal;
            break;
        }
        _grid.collectionViewLayout = layout;
        _gridScroll.hasHorizontalScroller = mode == ViewMode::List;
        _gridScroll.hasVerticalScroller = mode != ViewMode::List;
    }
    _shownMode = mode;
    _shownTab = 0;   // buộc nạp lại
    [self refresh];
}

// ---------------------------------------------------------------------------
// Đồng bộ với Core
// ---------------------------------------------------------------------------

- (const TabState*)tab {
    EPWindowController* owner = _owner;
    return owner ? [owner activeTab:_side] : nullptr;
}

- (Path)tabPath:(const TabState&)tab {
    return tab.currentPath.Empty() && tab.pendingNav ? tab.pendingNav->path : tab.currentPath;
}

- (void)refresh {
    EPWindowController* owner = _owner;
    if (!owner || !owner.tabs || !self.isViewLoaded) return;
    const TabState* tab = [self tab];
    [_search syncWithTab:tab];
    [self refreshTabBar];
    _tabBar.paneActive = owner.dualPane && owner.activeSide == _side;

    _back.enabled = tab && !tab->backStack.empty();
    _forward.enabled = tab && !tab->forwardStack.empty();
    _up.enabled = tab && !tab->currentPath.Empty() && !macos::IsComputer(tab->currentPath);
    if (tab && !(tab->currentPath == _shownPath) && _pathField.hidden) [self updatePathControl:tab->currentPath];
    [self updateBanner:tab];

    const bool loading = tab && tab->loadState == LoadState::Loading;
    if (loading) [_spinner startAnimation:nil];
    else [_spinner stopAnimation:nil];

    const bool changed = !tab || tab->id != _shownTab || tab->view.snapshot.get() != _view.snapshot.get() ||
                         !(tab->view.sort == _view.sort) || !(tab->view.filter == _view.filter) ||
                         tab->view.order.size() != _view.order.size() || _shownMode != owner.viewMode;
    if (changed) {
        const bool tabSwitched = !tab || tab->id != _shownTab;
        _view = tab ? tab->view : DirectoryView{};
        _shownTab = tab ? tab->id : 0;
        _shownPath = tab ? tab->currentPath : Path();
        _shownMode = owner.viewMode;
        _rowOfEntry.assign(_view.snapshot ? _view.snapshot->entries.size() : 0, UINT32_MAX);
        for (size_t r = 0; r < _view.order.size(); ++r) _rowOfEntry[_view.order[r]] = static_cast<uint32_t>(r);
        if (_view.snapshot) [[EPIconCache shared] forgetTagsUnder:_view.snapshot->path];
        _applyingSelection = YES;
        if (owner.viewMode == ViewMode::Details) {
            [_table reloadData];
            [self applySortIndicator];
        } else {
            [_grid reloadData];
        }
        _applyingSelection = NO;
        _shownSelection.clear();
        [self applySelection:tab scroll:tabSwitched];
        if (tabSwitched) {
            NSScrollView* scroll = owner.viewMode == ViewMode::Details ? _tableScroll : _gridScroll;
            [scroll.contentView scrollToPoint:NSZeroPoint];
            [scroll reflectScrolledClipView:scroll.contentView];
            if (tab && tab->selection.focus && *tab->selection.focus < _rowOfEntry.size() &&
                _rowOfEntry[*tab->selection.focus] != UINT32_MAX)
                [self scrollToRow:_rowOfEntry[*tab->selection.focus]];
        }
    } else if (tab && tab->selection.entries != _shownSelection) {
        [self applySelection:tab scroll:YES];
    }
    [self updateStatus];
}

- (void)refreshTabBar {
    EPWindowController* owner = _owner;
    const PaneState& pane = owner.tabs->State().Pane(_side);
    NSMutableArray<EPTabItem*>* items = [NSMutableArray arrayWithCapacity:pane.tabs.size()];
    for (size_t i = 0; i < pane.tabs.size(); ++i) {
        const TabState& t = pane.tabs[i];
        const Path p = [self tabPath:t];
        EPTabItem* item = [[EPTabItem alloc] init];
        item.tabId = t.id;
        item.title = TabTitle(p);
        item.toolTip = DisplayPath(p);
        item.active = i == pane.activeTab;
        item.loading = t.loadState == LoadState::Loading;
        if (macos::IsTagPath(p)) {
            item.icon = [NSImage imageWithSystemSymbolName:@"tag.fill" accessibilityDescription:nil];
        } else if (macos::IsComputer(p)) {
            item.icon = [NSImage imageNamed:NSImageNameComputer];
        } else if (!p.Empty()) {
            item.icon = [[EPIconCache shared] iconForPath:p directory:YES size:16];
        }
        [items addObject:item];
    }
    _tabBar.items = items;
}

- (void)updatePathControl:(const Path&)path {
    NSMutableArray<EPCrumb*>* crumbs = [NSMutableArray array];
    if (macos::IsVirtual(path) || path.Empty()) {
        EPCrumb* c = [[EPCrumb alloc] init];
        c.title = DisplayPath(path);
        c.path = @"";
        c.icon = macos::IsComputer(path) ? [NSImage imageNamed:NSImageNameComputer]
                                         : [NSImage imageWithSystemSymbolName:@"tag" accessibilityDescription:nil];
        [crumbs addObject:c];
    } else {
        NSArray<NSString*>* comps = NS(path.Str()).pathComponents;   // "/", "Users", "mac", …
        for (NSUInteger i = 0; i < comps.count; ++i) {
            EPCrumb* c = [[EPCrumb alloc] init];
            c.path = [NSString pathWithComponents:[comps subarrayWithRange:NSMakeRange(0, i + 1)]];
            c.title = i == 0 ? [[NSFileManager defaultManager] displayNameAtPath:@"/"] : comps[i];
            c.hasChildren = YES;
            if (i == 0 || i + 1 == comps.count) c.icon = [[EPIconCache shared] iconForPath:Path(U8(c.path)) directory:YES size:16];
            [crumbs addObject:c];
        }
    }
    _pathControl.crumbs = crumbs;
}
- (void)updateBanner:(const TabState*)tab {
    NSString* text = nil;
    BOOL parent = NO, close = NO;
    if (tab && tab->lost) {
        FsError e = tab->lost->error;
        e.nativeMessage.clear();
        text = [NSString stringWithFormat:@"⚠  This folder is no longer accessible: %@%@", ErrorText(e),
                                          tab->lost->parentStatus == ParentStatus::Missing ? @". Its enclosing folder is gone too." : @""];
        parent = tab->lost->parentStatus == ParentStatus::Available;
        close = _owner.tabs->CanCloseTab(tab->id);
    } else if (tab && tab->loadState == LoadState::Error && tab->lastError) {
        auto it = _dismissedError.find(tab->id);
        if (it == _dismissedError.end() || it->second != tab->pendingGeneration)
            text = [NSString stringWithFormat:@"⚠  Couldn't open “%@”: %@", TabTitle(tab->lastError->path), ErrorText(*tab->lastError)];
    }
    _banner.hidden = text == nil;
    if (!text) return;
    _bannerText.stringValue = text;
    _bannerParent.hidden = !(tab && tab->lost);
    _bannerParent.enabled = parent;
    _bannerClose.title = tab && tab->lost ? @"Close Tab" : @"Dismiss";
    _bannerClose.enabled = tab && tab->lost ? close : YES;
}

- (void)applySortIndicator {
    if (!_view.snapshot) return;
    int col = kColName;
    switch (_view.sort.column) {
    case SortColumn::Name: col = kColName; break;
    case SortColumn::Extension: col = kColType; break;
    case SortColumn::Size: col = kColSize; break;
    case SortColumn::Modified: col = kColModified; break;
    }
    NSString* key = SortKeyFor(col);
    _applyingSort = YES;
    _table.sortDescriptors = @[ [NSSortDescriptor sortDescriptorWithKey:key ascending:!_view.sort.descending] ];
    _applyingSort = NO;
}

// Vùng chọn của Core → view.
- (void)applySelection:(const TabState*)tab scroll:(BOOL)scroll {
    _shownSelection = tab ? tab->selection.entries : std::vector<uint32_t>{};
    NSMutableIndexSet* rows = [NSMutableIndexSet indexSet];
    for (uint32_t e : _shownSelection)
        if (e < _rowOfEntry.size() && _rowOfEntry[e] != UINT32_MAX) [rows addIndex:_rowOfEntry[e]];
    _applyingSelection = YES;
    if (_shownMode == ViewMode::Details) {
        [_table selectRowIndexes:rows byExtendingSelection:NO];
    } else {
        NSMutableSet<NSIndexPath*>* paths = [NSMutableSet set];
        [rows enumerateIndexesUsingBlock:^(NSUInteger i, BOOL*) {
          [paths addObject:[NSIndexPath indexPathForItem:static_cast<NSInteger>(i) inSection:0]];
        }];
        _grid.selectionIndexPaths = paths;
    }
    _applyingSelection = NO;
    if (scroll && tab && tab->selection.focus && *tab->selection.focus < _rowOfEntry.size() &&
        _rowOfEntry[*tab->selection.focus] != UINT32_MAX)
        [self scrollToRow:_rowOfEntry[*tab->selection.focus]];
}

// View → vùng chọn của Core.
- (void)pushSelection {
    if (_applyingSelection) return;
    const TabState* tab = [self tab];
    if (!tab || tab->id != _shownTab) return;
    NSIndexSet* rows = nil;
    NSInteger focusRow = -1;
    if (_shownMode == ViewMode::Details) {
        rows = _table.selectedRowIndexes;
        focusRow = _table.selectedRow;
    } else {
        NSMutableIndexSet* set = [NSMutableIndexSet indexSet];
        for (NSIndexPath* p in _grid.selectionIndexPaths) [set addIndex:static_cast<NSUInteger>(p.item)];
        rows = set;
        focusRow = set.count ? static_cast<NSInteger>(set.lastIndex) : -1;
    }
    Selection s;
    for (NSUInteger r = rows.firstIndex; r != NSNotFound; r = [rows indexGreaterThanIndex:r])
        if (r < _view.order.size()) s.entries.push_back(_view.order[r]);
    std::sort(s.entries.begin(), s.entries.end());
    if (focusRow >= 0 && static_cast<size_t>(focusRow) < _view.order.size()) s.focus = _view.order[static_cast<size_t>(focusRow)];
    s.anchor = tab->selection.anchor;
    if (!s.anchor || !std::binary_search(s.entries.begin(), s.entries.end(), *s.anchor)) s.anchor = s.focus;
    _shownSelection = s.entries;
    _owner.tabs->SetSelection(tab->id, std::move(s));
    [_owner selectionChanged:_side];
    [self updateStatus];
}

- (void)setCoreSelection:(Selection)s scrollTo:(std::optional<size_t>)row {
    const TabState* tab = [self tab];
    if (!tab) return;
    _owner.tabs->SetSelection(tab->id, std::move(s));
    [self applySelection:[self tab] scroll:NO];
    if (row) [self scrollToRow:*row];
    [_owner selectionChanged:_side];
    [self updateStatus];
}

- (void)updateStatus {
    if (NSString* searching = [_search statusText]) {
        _status.stringValue = searching;
        return;
    }
    const TabState* tab = [self tab];
    if (!tab) {
        _status.stringValue = @"";
        return;
    }
    if (tab->loadState == LoadState::Loading && !_view.snapshot) {
        _status.stringValue = @"Loading…";
        return;
    }
    NSMutableString* s = [NSMutableString stringWithString:CountText(_view.RowCount(), @"item")];
    const auto& sel = tab->selection.entries;
    if (!sel.empty() && _view.snapshot) {
        uint64_t bytes = 0;
        bool anyDir = false;
        for (uint32_t e : sel) {
            if (e >= _view.snapshot->entries.size()) continue;
            const FileEntry& fe = _view.snapshot->entries[e];
            if (fe.IsDirectory()) anyDir = true;
            else bytes += fe.size;
        }
        [s appendFormat:@", %zu selected", sel.size()];
        if (bytes > 0 || !anyDir) [s appendFormat:@" (%@)", FormatSize(bytes)];
    }
    if (macos::IsTagPath(tab->currentPath)) [s appendString:@" · from Spotlight"];
    else if (const DriveInfo* d = AppModel::Get().VolumeContaining(tab->currentPath))
        [s appendFormat:@" · %@ available", FormatSize(d->freeBytes)];
    if (tab->view.snapshot && tab->view.snapshot->partialError) [s appendString:@" · some items couldn't be read"];
    _status.stringValue = s;
}

- (void)iconsChanged:(NSNotification*)note {
    if (!_view.snapshot) return;
    if (_shownMode == ViewMode::Details) {
        const NSRange visible = [_table rowsInRect:_table.visibleRect];
        for (NSUInteger r = visible.location; r < NSMaxRange(visible); ++r)
            for (NSInteger c = 0; c < _table.numberOfColumns; ++c)
                if (NSTableCellView* cell = [_table viewAtColumn:c row:static_cast<NSInteger>(r) makeIfNecessary:NO])
                    [self configureCell:cell column:ColumnOf(_table.tableColumns[static_cast<NSUInteger>(c)]) row:r];
    } else {
        for (NSCollectionViewItem* item in _grid.visibleItems)
            if ([item isKindOfClass:[EPGridItem class]]) [self configureGridItem:(EPGridItem*)item];
    }
    [self refreshTabBar];
}

// ---------------------------------------------------------------------------
// Nội dung một mục
// ---------------------------------------------------------------------------

- (const FileEntry*)entryAtRow:(size_t)row {
    if (!_view.snapshot || row >= _view.order.size()) return nullptr;
    return &_view.snapshot->entries[_view.order[row]];
}

- (Path)pathAtRow:(size_t)row {
    const FileEntry* e = [self entryAtRow:row];
    if (!e) return {};
    return macos::ChildPath(_view.snapshot->path, _view.snapshot->Name(*e));
}

- (NSString*)labelForEntry:(const FileEntry&)e {
    const std::string_view name = _view.snapshot->Name(e);
    if (macos::IsComputer(_view.snapshot->path)) {
        if (const DriveInfo* d = AppModel::Get().DriveFor(Path(Utf8(name)))) return NS(d->displayName);
        return NS(name);
    }
    if (macos::IsVirtual(_view.snapshot->path)) {   // thư mục tag: tên là đường dẫn đầy đủ
        const Path p{Utf8(name)};
        return DisplayName(p.FileName(), e.IsDirectory(), _owner.showExtensions);
    }
    return DisplayName(name, e.IsDirectory(), _owner.showExtensions);
}

- (std::vector<int>)tagColorsForPath:(const Path&)path {
    std::vector<int> colors;
    if (const auto* tags = [[EPIconCache shared] tagsForPath:path])
        for (const auto& t : *tags) colors.push_back(t.color ? t.color : AppModel::Get().ColorForTag(t.name));
    return colors;
}

- (NSImage*)iconForRow:(size_t)row {
    const FileEntry* e = [self entryAtRow:row];
    if (!e) return nil;
    return [[EPIconCache shared] iconForEntry:*e path:[self pathAtRow:row] size:16];
}

- (void)configureCell:(NSTableCellView*)cell column:(int)column row:(size_t)row {
    const FileEntry* e = [self entryAtRow:row];
    if (!e) return;
    const Path path = [self pathAtRow:row];
    const BOOL cut = [_owner isCut:path];
    cell.alphaValue = cut ? kCutOpacity : 1.0;
    switch (column) {
    case kColName: {
        cell.textField.stringValue = [self labelForEntry:*e];
        cell.textField.textColor = e->IsHidden() ? NSColor.secondaryLabelColor : NSColor.labelColor;
        cell.imageView.image = [[EPIconCache shared] iconForEntry:*e path:path size:16];
        cell.imageView.alphaValue = e->IsHidden() ? 0.55 : 1.0;
        if ([cell isKindOfClass:[EPNameCellView class]]) ((EPNameCellView*)cell).dots.colors = [self tagColorsForPath:path];
        break;
    }
    case kColType:
        if (macos::IsComputer(_view.snapshot->path)) {
            const DriveInfo* d = AppModel::Get().DriveFor(path);
            cell.textField.stringValue = d ? [NSString stringWithFormat:@"Volume — %@ available", FormatSize(d->freeBytes)] : @"Volume";
        } else {
            cell.textField.stringValue = KindText(path.FileName(), e->flags);
        }
        break;
    case kColSize:
        cell.textField.stringValue = (e->IsDirectory() && !macos::IsComputer(_view.snapshot->path)) ? @"--" : FormatSize(e->size);
        cell.textField.alignment = NSTextAlignmentRight;
        break;
    case kColModified: cell.textField.stringValue = FormatTime(e->modifiedTime); break;
    case kColTags: {
        NSMutableArray* names = [NSMutableArray array];
        if (const auto* tags = [[EPIconCache shared] tagsForPath:path])
            for (const auto& t : *tags) [names addObject:NS(t.name)];
        cell.textField.stringValue = [names componentsJoinedByString:@", "];
        break;
    }
    default: break;
    }
}

- (void)configureGridItem:(EPGridItem*)item {
    const size_t row = static_cast<size_t>(item.row);
    const FileEntry* e = [self entryAtRow:row];
    if (!e) return;
    const Path path = [self pathAtRow:row];
    item.mode = _shownMode;
    item.textField.stringValue = [self labelForEntry:*e];
    item.textField.toolTip = NS(path.Str());
    const BOOL large = _shownMode == ViewMode::LargeIcons;
    NSImage* image = nil;
    if (large && !e->IsDirectory() && [EPIconCache wantsThumbnail:path.FileName()])
        image = [[EPIconCache shared] thumbnailForPath:path size:64];
    if (!image) image = [[EPIconCache shared] iconForEntry:*e path:path size:large ? 64 : 16];
    item.imageView.image = image;
    item.view.alphaValue = [_owner isCut:path] ? kCutOpacity : (e->IsHidden() ? 0.6 : 1.0);
    item.dots.colors = [self tagColorsForPath:path];
}

// ---------------------------------------------------------------------------
// NSTableView
// ---------------------------------------------------------------------------

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView {
    return static_cast<NSInteger>(_view.RowCount());
}

- (NSView*)tableView:(NSTableView*)tableView viewForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    const int c = ColumnOf(col);
    NSTableCellView* cell = nil;
    if (c == kColName) {
        cell = [tableView makeViewWithIdentifier:kNameCellId owner:self];
        if (!cell) {
            cell = [[EPNameCellView alloc] initWithFrame:NSZeroRect];
            cell.identifier = kNameCellId;
        }
    } else {
        cell = [tableView makeViewWithIdentifier:kTextCellId owner:self];
        if (!cell) {
            cell = [[NSTableCellView alloc] initWithFrame:NSZeroRect];
            cell.identifier = kTextCellId;
            NSTextField* text = [NSTextField labelWithString:@""];
            text.translatesAutoresizingMaskIntoConstraints = NO;
            text.lineBreakMode = NSLineBreakByTruncatingTail;
            text.textColor = NSColor.secondaryLabelColor;
            [cell addSubview:text];
            cell.textField = text;
            [NSLayoutConstraint activateConstraints:@[
                [text.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
                [text.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-2],
                [text.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            ]];
        }
        cell.textField.alignment = NSTextAlignmentNatural;
    }
    [self configureCell:cell column:c row:static_cast<size_t>(row)];
    return cell;
}

- (void)tableViewSelectionDidChange:(NSNotification*)note { [self pushSelection]; }

- (void)tableView:(NSTableView*)tableView sortDescriptorsDidChange:(NSArray<NSSortDescriptor*>*)oldDescriptors {
    if (_applyingSort) return;
    NSSortDescriptor* d = tableView.sortDescriptors.firstObject;
    const TabState* tab = [self tab];
    if (!d || !tab) return;
    SortSpec sort = tab->sort;
    if ([d.key isEqualToString:@"name"]) sort.column = SortColumn::Name;
    else if ([d.key isEqualToString:@"kind"]) sort.column = SortColumn::Extension;
    else if ([d.key isEqualToString:@"size"]) sort.column = SortColumn::Size;
    else if ([d.key isEqualToString:@"date"]) sort.column = SortColumn::Modified;
    sort.descending = !d.ascending;
    _owner.tabs->SetSort(tab->id, sort);
    AppModel::Get().StoreFolderSort(tab->currentPath, sort);
}

- (BOOL)tableView:(NSTableView*)tableView shouldReorderColumn:(NSInteger)columnIndex toColumn:(NSInteger)newColumnIndex {
    return columnIndex != 0 && newColumnIndex != 0;   // cột Tên luôn đứng đầu
}

- (void)columnResized:(NSNotification*)note {
    NSTableColumn* col = note.userInfo[@"NSTableColumn"];
    if (col) [_owner setColumnWidth:static_cast<float>(col.width) forColumn:ColumnOf(col)];
}

- (void)columnMoved:(NSNotification*)note {
    std::vector<int> order;
    for (NSTableColumn* col in _table.tableColumns) order.push_back(ColumnOf(col));
    [_owner setColumnOrder:order];
}

- (id<NSPasteboardWriting>)tableView:(NSTableView*)tableView pasteboardWriterForRow:(NSInteger)row {
    return URLFor([self pathAtRow:static_cast<size_t>(row)]);
}

- (Path)dropDirForRow:(NSInteger)row operation:(NSTableViewDropOperation)op {
    if (row >= 0 && op == NSTableViewDropOn) {
        const FileEntry* e = [self entryAtRow:static_cast<size_t>(row)];
        if (e && e->IsDirectory()) return [self pathAtRow:static_cast<size_t>(row)];
    }
    const TabState* tab = [self tab];
    if (!tab || macos::IsVirtual(tab->currentPath)) return {};
    return tab->currentPath;
}

- (NSDragOperation)tableView:(NSTableView*)tableView
                validateDrop:(id<NSDraggingInfo>)info
                 proposedRow:(NSInteger)row
       proposedDropOperation:(NSTableViewDropOperation)op {
    Path dir = [self dropDirForRow:row operation:op];
    const bool onRow = row >= 0 && op == NSTableViewDropOn && [self entryAtRow:static_cast<size_t>(row)] &&
                       [self entryAtRow:static_cast<size_t>(row)]->IsDirectory();
    if (!onRow) [tableView setDropRow:-1 dropOperation:NSTableViewDropOn];   // cả danh sách = thư mục đang mở
    if (dir.Empty()) return NSDragOperationNone;
    return [_owner dropOperationFor:info targetDir:dir];
}

- (BOOL)tableView:(NSTableView*)tableView
       acceptDrop:(id<NSDraggingInfo>)info
              row:(NSInteger)row
    dropOperation:(NSTableViewDropOperation)op {
    const Path dir = [self dropDirForRow:row operation:op];
    return !dir.Empty() && [_owner performDrop:info targetDir:dir];
}

// ---------------------------------------------------------------------------
// NSCollectionView
// ---------------------------------------------------------------------------

- (NSInteger)collectionView:(NSCollectionView*)collectionView numberOfItemsInSection:(NSInteger)section {
    return static_cast<NSInteger>(_view.RowCount());
}

- (NSCollectionViewItem*)collectionView:(NSCollectionView*)collectionView
     itemForRepresentedObjectAtIndexPath:(NSIndexPath*)indexPath {
    EPGridItem* item = [collectionView makeItemWithIdentifier:kGridItemId forIndexPath:indexPath];
    item.row = indexPath.item;
    [self configureGridItem:item];
    return item;
}

- (void)collectionView:(NSCollectionView*)collectionView didSelectItemsAtIndexPaths:(NSSet<NSIndexPath*>*)indexPaths {
    [self pushSelection];
}

- (void)collectionView:(NSCollectionView*)collectionView didDeselectItemsAtIndexPaths:(NSSet<NSIndexPath*>*)indexPaths {
    [self pushSelection];
}

- (BOOL)collectionView:(NSCollectionView*)collectionView
    canDragItemsAtIndexPaths:(NSSet<NSIndexPath*>*)indexPaths
                   withEvent:(NSEvent*)event {
    return YES;
}

- (id<NSPasteboardWriting>)collectionView:(NSCollectionView*)collectionView
       pasteboardWriterForItemAtIndexPath:(NSIndexPath*)indexPath {
    return URLFor([self pathAtRow:static_cast<size_t>(indexPath.item)]);
}

- (NSDragOperation)collectionView:(NSCollectionView*)collectionView
                     validateDrop:(id<NSDraggingInfo>)info
                proposedIndexPath:(NSIndexPath* __autoreleasing*)path
                    dropOperation:(NSCollectionViewDropOperation*)op {
    Path dir;
    if (*path && *op == NSCollectionViewDropOn) {
        const FileEntry* e = [self entryAtRow:static_cast<size_t>((*path).item)];
        if (e && e->IsDirectory()) dir = [self pathAtRow:static_cast<size_t>((*path).item)];
    }
    if (dir.Empty()) {
        const TabState* tab = [self tab];
        if (tab && !macos::IsVirtual(tab->currentPath)) dir = tab->currentPath;
        *op = NSCollectionViewDropBefore;
    }
    if (dir.Empty()) return NSDragOperationNone;
    return [_owner dropOperationFor:info targetDir:dir];
}

- (BOOL)collectionView:(NSCollectionView*)collectionView
            acceptDrop:(id<NSDraggingInfo>)info
             indexPath:(NSIndexPath*)path
         dropOperation:(NSCollectionViewDropOperation)op {
    Path dir;
    if (path && op == NSCollectionViewDropOn) {
        const FileEntry* e = [self entryAtRow:static_cast<size_t>(path.item)];
        if (e && e->IsDirectory()) dir = [self pathAtRow:static_cast<size_t>(path.item)];
    }
    if (dir.Empty()) {
        const TabState* tab = [self tab];
        if (tab && !macos::IsVirtual(tab->currentPath)) dir = tab->currentPath;
    }
    return !dir.Empty() && [_owner performDrop:info targetDir:dir];
}

// ---------------------------------------------------------------------------
// EPFileListHost: phím, menu, nháy đúp
// ---------------------------------------------------------------------------

- (void)fileListDidBecomeFirstResponder:(NSView*)list { [_owner activatePane:_side]; }

- (void)fileList:(NSView*)list doubleClickRow:(NSInteger)row {
    if (row < 0) return;
    [_owner openPaths:std::vector<Path>{[self pathAtRow:static_cast<size_t>(row)]} inNewTab:NO];
}

- (void)fileList:(NSView*)list middleClickRow:(NSInteger)row {
    const FileEntry* e = row >= 0 ? [self entryAtRow:static_cast<size_t>(row)] : nullptr;
    if (e && e->IsDirectory()) [_owner openTab:[self pathAtRow:static_cast<size_t>(row)] side:_side activate:NO];
}

- (NSMenu*)fileList:(NSView*)list menuForRow:(NSInteger)row {
    [_owner activatePane:_side];
    [self pushSelection];
    if (row < 0) return [_owner backgroundMenu:_side];
    std::vector<Path> paths = [_owner selectedPaths:_side];
    if (paths.empty()) paths.push_back([self pathAtRow:static_cast<size_t>(row)]);
    return [_owner menuForItems:paths side:_side];
}

- (std::optional<size_t>)focusRow {
    const TabState* tab = [self tab];
    if (!tab || !tab->selection.focus) return std::nullopt;
    const uint32_t e = *tab->selection.focus;
    if (e >= _rowOfEntry.size() || _rowOfEntry[e] == UINT32_MAX) return std::nullopt;
    return _rowOfEntry[e];
}

- (BOOL)fileList:(NSView*)list handleKey:(NSEvent*)event {
    EPWindowController* owner = _owner;
    const TabState* tab = [self tab];
    if (!owner || !tab) return NO;
    const NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    const BOOL shift = (mods & NSEventModifierFlagShift) != 0;
    const BOOL cmd = (mods & NSEventModifierFlagCommand) != 0;
    const BOOL ctrl = (mods & NSEventModifierFlagControl) != 0;
    const BOOL opt = (mods & NSEventModifierFlagOption) != 0;
    const BOOL plain = !cmd && !ctrl && !opt;

    switch (event.keyCode) {
    case kVK_Return:
    case kVK_ANSI_KeypadEnter:
        if (cmd || ctrl) return NO;
        if (opt) {   // Option+Enter: mở thư mục ở tab mới
            for (const Path& p : [owner selectedPaths:_side]) [owner openTab:p side:_side activate:NO];
            return YES;
        }
        [owner openPaths:[owner selectedPaths:_side] inNewTab:NO];
        return YES;
    case kVK_Delete:   // Backspace: lên thư mục cha (như Windows). ⌘⌫ (Thùng rác) đi qua menu.
        if (!plain || shift) return NO;
        [owner goUp:tab->id];
        return YES;
    case kVK_ForwardDelete:
        if (cmd || ctrl) return NO;
        [owner deletePaths:[owner selectedPaths:_side] permanent:shift || opt];
        return YES;
    case kVK_F2: [self beginRename]; return YES;
    case kVK_F3: [NSApp sendAction:@selector(showSearch:) to:nil from:self]; return YES;
    case kVK_F4: [self beginEditPath]; return YES;
    case kVK_F5:
        if (shift) [NSApp sendAction:@selector(copyToOtherPane:) to:nil from:self];
        else owner.tabs->Refresh(tab->id);
        return YES;
    case kVK_F6: [NSApp sendAction:@selector(moveToOtherPane:) to:nil from:self]; return YES;
    case kVK_F7: [self beginNewFolder]; return YES;
    case kVK_Tab:
        if (ctrl || cmd || !owner.dualPane) return NO;
        [owner activatePane:_side == PaneSide::Left ? PaneSide::Right : PaneSide::Left];
        [[owner paneFor:owner.activeSide] focusList];
        return YES;
    case kVK_LeftArrow:
    case kVK_RightArrow:
        // Chi tiết + hai panel: ← / → chọn panel trái / phải (như Windows). Lưới: AppKit di chuyển con trỏ.
        if (!plain || !owner.dualPane || _shownMode != ViewMode::Details) return NO;
        [owner activatePane:event.keyCode == kVK_LeftArrow ? PaneSide::Left : PaneSide::Right];
        [[owner paneFor:owner.activeSide] focusList];
        return YES;
    case kVK_Home:
    case kVK_End: {
        if (_view.RowCount() == 0) return YES;
        const size_t row = event.keyCode == kVK_Home ? 0 : _view.RowCount() - 1;
        [self setCoreSelection:FocusRow(_view, tab->selection, row, shift) scrollTo:row];
        return YES;
    }
    case kVK_Space:
        if (!plain) return NO;
        [owner toggleQuickLook];
        return YES;
    case kVK_Escape:
        [self setCoreSelection:ClearKeepFocus(tab->selection) scrollTo:std::nullopt];
        [NSApp sendAction:@selector(clearCutMarks:) to:nil from:self];
        return YES;
    default: break;
    }

    // Gõ để nhảy tới tên bắt đầu bằng chuỗi vừa gõ.
    if (cmd || ctrl) return NO;
    NSString* chars = event.characters;
    if (chars.length == 0) return NO;
    const unichar c0 = [chars characterAtIndex:0];
    if (c0 < 0x20 || c0 == 0x7F || (c0 >= 0xF700 && c0 <= 0xF8FF)) return NO;   // phím điều khiển / mũi tên
    const auto now = std::chrono::steady_clock::now();
    const bool restart = _typeAhead.empty() || now - _typeAheadAt > std::chrono::milliseconds(1000);
    if (restart) _typeAhead.clear();
    _typeAheadAt = now;
    std::string typed = U8(chars);
    FoldCaseUtf8(typed);
    _typeAhead += typed;
    if (auto row = TypeAheadRow(_view, tab->selection, _typeAhead, restart))
        [self setCoreSelection:SelectOnly(_view, *row) scrollTo:*row];
    return YES;
}

- (void)focusList {
    if ([_search active]) {
        [_search focusResults];
        return;
    }
    [self.view.window makeFirstResponder:_shownMode == ViewMode::Details ? (NSView*)_table : (NSView*)_grid];
}

- (BOOL)searchSelection:(std::vector<Path>*)out { return [_search selection:out]; }
- (void)restartSearch { [_search restart]; }
- (void)shutdownSearch { [_search shutdown]; }

- (void)scrollToRow:(size_t)row {
    if (row >= _view.RowCount()) return;
    if (_shownMode == ViewMode::Details) [_table scrollRowToVisible:static_cast<NSInteger>(row)];
    else
        [_grid scrollToItemsAtIndexPaths:[NSSet setWithObject:[NSIndexPath indexPathForItem:static_cast<NSInteger>(row) inSection:0]]
                          scrollPosition:NSCollectionViewScrollPositionNearestHorizontalEdge |
                                         NSCollectionViewScrollPositionNearestVerticalEdge];
}

- (NSRect)screenRectForRow:(size_t)row {
    NSRect r = NSZeroRect;
    NSView* view = nil;
    if (_shownMode == ViewMode::Details) {
        const NSInteger nameCol = [_table columnWithIdentifier:ColumnId(kColName)];
        if (nameCol < 0) return NSZeroRect;
        NSTableCellView* cell = [_table viewAtColumn:nameCol row:static_cast<NSInteger>(row) makeIfNecessary:NO];
        if (!cell.imageView) return NSZeroRect;
        view = cell.imageView;
        r = cell.imageView.bounds;
    } else {
        NSCollectionViewItem* item = [_grid itemAtIndexPath:[NSIndexPath indexPathForItem:static_cast<NSInteger>(row) inSection:0]];
        if (!item.imageView) return NSZeroRect;
        view = item.imageView;
        r = item.imageView.bounds;
    }
    if (!view.window) return NSZeroRect;
    return [view.window convertRectToScreen:[view convertRect:r toView:nil]];
}

// ---------------------------------------------------------------------------
// Đổi tên, thư mục mới, ô địa chỉ
// ---------------------------------------------------------------------------

- (void)beginRename {
    const TabState* tab = [self tab];
    auto row = [self focusRow];
    if (!tab || !row || macos::IsComputer(tab->currentPath)) return;
    const FileEntry* e = [self entryAtRow:*row];
    if (!e) return;
    const Path path = [self pathAtRow:*row];
    NSString* name = NS(path.FileName());
    const std::string_view stem = StemForRename(path.FileName(), e->IsDirectory());

    if (_shownMode != ViewMode::Details) {
        NSString* typed = EPPrompt(self.view.window, @"Rename", [NSString stringWithFormat:@"New name for “%@”:", name], name, @"Rename");
        if (typed) [_owner renamePath:path tab:tab->id to:typed];
        return;
    }
    const NSInteger nameCol = [_table columnWithIdentifier:ColumnId(kColName)];
    if (nameCol < 0) return;
    [_table scrollRowToVisible:static_cast<NSInteger>(*row)];
    NSTableCellView* cell = [_table viewAtColumn:nameCol row:static_cast<NSInteger>(*row) makeIfNecessary:YES];
    if (!cell.textField) return;
    _renameField = cell.textField;
    _renamePath = path;
    _renameOriginal = name;
    _renameField.stringValue = name;   // tên thật, kể cả đuôi đang bị ẩn
    _renameField.editable = YES;
    _renameField.delegate = self;
    [self.view.window makeFirstResponder:_renameField];
    if (NSText* editor = _renameField.currentEditor)
        editor.selectedRange = NSMakeRange(0, NS(stem).length);   // bôi phần tên, không gồm đuôi
}

- (void)finishRename:(BOOL)commit {
    NSTextField* field = _renameField;
    if (!field) return;
    _renameField = nil;
    NSString* typed = field.stringValue;
    field.editable = NO;
    field.delegate = nil;
    const TabState* tab = [self tab];
    if (commit && tab && ![typed isEqualToString:_renameOriginal]) [_owner renamePath:_renamePath tab:tab->id to:typed];
    // Hiện lại tên theo cài đặt (có thể ẩn đuôi).
    const NSInteger row = [_table rowForView:field];
    if (row >= 0) [self configureCell:(NSTableCellView*)field.superview column:kColName row:static_cast<size_t>(row)];
    [self focusList];
}

- (void)beginNewFolder {
    const TabState* tab = [self tab];
    if (!tab || tab->currentPath.Empty() || macos::IsVirtual(tab->currentPath)) return;
    std::string name = "New Folder";
    if (_view.snapshot) {
        auto exists = [&](const std::string& n) {
            for (const auto& e : _view.snapshot->entries)
                if (_view.snapshot->Name(e) == n) return true;
            return false;
        };
        for (int i = 2; exists(name); ++i) name = "New Folder " + std::to_string(i);
    }
    NSString* typed = EPPrompt(self.view.window, @"New Folder", @"Name of the new folder:", NS(name), @"Create");
    if (!typed) return;
    const CleanedName clean = CleanFileName(U8(typed), kPosixNameRules);
    if (clean.problem != NameProblem::None) {
        EPShowError(self.view.window, @"Couldn't create the folder",
                    clean.problem == NameProblem::InvalidChar ? @"A name can't contain “/”." : @"Type a name.");
        return;
    }
    NSWindow* window = self.view.window;
    _owner.app->CreateFolder(tab->id, tab->currentPath, clean.name, [window](const Result<void>& r) {
        if (!r) EPShowError(window, @"Couldn't create the folder", ErrorText(r.Error()));
    });
}

- (void)beginEditPath {
    const TabState* tab = [self tab];
    if (!tab) return;
    _pathField.stringValue = macos::IsVirtual(tab->currentPath) ? @"" : DisplayPath(tab->currentPath);
    _pathControl.hidden = YES;
    _pathField.hidden = NO;
    // selectText: tự đặt first responder; gọi makeFirstResponder trước đó làm field editor kết thúc ngay
    // (controlTextDidEndEditing) và ô địa chỉ bị đóng lại tức thì.
    _beginningEditPath = YES;
    [_pathField selectText:nil];
    _beginningEditPath = NO;
}

- (void)endEditPath:(BOOL)commit {
    if (_pathField.hidden) return;
    NSString* text = _pathField.stringValue;
    _pathField.hidden = YES;
    _pathControl.hidden = NO;
    const TabState* tab = [self tab];
    if (commit && tab) {
        const Path p = ParseUserPath(U8(text));
        if (!p.Empty()) [_owner navigate:tab->id to:p];
        else if (text.length) EPShowError(self.view.window, @"Couldn't open the address", text);
    }
    if (tab) [self updatePathControl:tab->currentPath];
    [self focusList];
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*)textView doCommandBySelector:(SEL)command {
    const BOOL enter = command == @selector(insertNewline:);
    const BOOL esc = command == @selector(cancelOperation:);
    if (!enter && !esc) return NO;
    if (control == _pathField) {
        [self endEditPath:enter];
        return YES;
    }
    if (control == _renameField) {
        if (esc) _renameField.stringValue = _renameOriginal;
        [self finishRename:enter];
        return YES;
    }
    return NO;
}

- (void)controlTextDidEndEditing:(NSNotification*)note {
    if (note.object == _renameField) [self finishRename:YES];   // bấm ra ngoài = xác nhận, như Finder
    else if (note.object == _pathField && !_beginningEditPath) [self endEditPath:NO];
}

// ---------------------------------------------------------------------------
// Hàng điều hướng
// ---------------------------------------------------------------------------

- (void)goBack:(id)sender {
    if (const TabState* tab = [self tab]) _owner.tabs->GoBack(tab->id);
}
- (void)goForward:(id)sender {
    if (const TabState* tab = [self tab]) _owner.tabs->GoForward(tab->id);
}
- (void)goUp:(id)sender {
    if (const TabState* tab = [self tab]) [_owner goUp:tab->id];
}
- (void)reload:(id)sender {
    if (const TabState* tab = [self tab]) _owner.tabs->Refresh(tab->id);
    AppModel::Get().ReloadPlaces();
}

- (void)crumbNavigate:(EPCrumb*)crumb {
    [_owner activatePane:_side];
    const TabState* tab = [self tab];
    if (!tab) return;
    const Path p(U8(crumb.path));
    if (!p.Empty()) [_owner navigate:tab->id to:p];
}
- (void)crumbEdit {
    [_owner activatePane:_side];
    [self beginEditPath];
}
// Menu thả xuống của mũi tên ›: thư mục con của đoạn tương ứng.
- (NSMenu*)crumbChildrenMenu:(EPCrumb*)crumb {
    const TabState* tab = [self tab];
    if (!tab || !crumb.path.length) return nil;
    [_owner activatePane:_side];
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    [self fillSubfoldersOf:Path(U8(crumb.path)) into:menu tabId:tab->id];
    return menu;
}
// Điền danh sách thư mục con vào menu: hiện "Loading…" ngay, liệt kê trên luồng nền rồi cập nhật.
- (void)fillSubfoldersOf:(const Path&)dirRef into:(NSMenu*)children tabId:(TabId)tabId {
    const Path dir = dirRef;
    NSMenuItem* loading = [children addItemWithTitle:@"Loading…" action:nil keyEquivalent:@""];
    loading.enabled = NO;
    // Chạy trong mọi run loop mode để menu đang mở vẫn kịp cập nhật.
    __weak EPPaneController* weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        auto snap = AppModel::Get().fs.Enumerate(dir, CancellationToken{});
        auto names = std::make_shared<std::vector<std::string>>();
        if (snap) {
            std::vector<uint32_t> order = BuildOrder(*snap, SortSpec{}, FilterSpec{});
            for (uint32_t i : order) {
                const FileEntry& e = snap->entries[i];
                if (e.IsDirectory() && !e.IsHidden()) names->emplace_back(snap->Name(e));
                if (names->size() >= 60) break;
            }
        }
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
          [children removeAllItems];
          if (names->empty()) [children addItemWithTitle:@"No subfolders" action:nil keyEquivalent:@""].enabled = NO;
          for (const std::string& n : *names) {
              NSMenuItem* mi = [children addItemWithTitle:NS(n) action:@selector(menuNavigate:) keyEquivalent:@""];
              mi.target = weakSelf;
              mi.representedObject = NS(dir.Join(n).Str());
              mi.tag = static_cast<NSInteger>(tabId);
              mi.image = [[EPIconCache shared] iconForPath:dir.Join(n) directory:YES size:16];
          }
        });
        CFRunLoopWakeUp(CFRunLoopGetMain());
    });
}
- (NSMenu*)pathMenuFor:(EPCrumb*)crumb event:(NSEvent*)event {
    const TabState* tab = [self tab];
    if (!tab) return nil;
    const Path dir = crumb.path.length ? Path(U8(crumb.path)) : tab->currentPath;
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    if (!macos::IsVirtual(dir)) {
        NSMenuItem* sub = [menu addItemWithTitle:[NSString stringWithFormat:@"Subfolders of “%@”", TabTitle(dir)]
                                          action:nil
                                   keyEquivalent:@""];
        NSMenu* children = [[NSMenu alloc] initWithTitle:@""];
        sub.submenu = children;
        [self fillSubfoldersOf:dir into:children tabId:tab->id];
        [menu addItem:[NSMenuItem separatorItem]];
    }
    NSMenuItem* copy = [menu addItemWithTitle:@"Copy Address" action:@selector(copyAddress:) keyEquivalent:@""];
    copy.target = self;
    copy.representedObject = NS(dir.Str());
    NSMenuItem* edit = [menu addItemWithTitle:@"Edit Address" action:@selector(editAddress:) keyEquivalent:@""];
    edit.target = self;
    return menu;
}

- (void)menuNavigate:(NSMenuItem*)item {
    [_owner navigate:static_cast<TabId>(item.tag) to:Path(U8(item.representedObject))];
}

- (void)copyAddress:(NSMenuItem*)item {
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:item.representedObject forType:NSPasteboardTypeString];
}

- (void)editAddress:(id)sender { [self beginEditPath]; }

- (void)bannerParent:(id)sender {
    if (const TabState* tab = [self tab]) _owner.tabs->ResolveLostDirectory(tab->id, LostDirectoryAction::GoToParent);
}

- (void)bannerClose:(id)sender {
    const TabState* tab = [self tab];
    if (!tab) return;
    if (tab->lost) {
        _owner.tabs->ResolveLostDirectory(tab->id, LostDirectoryAction::CloseTab);
    } else {
        _dismissedError[tab->id] = tab->pendingGeneration;
        [self refresh];
    }
}

// Menu lịch sử của Back / Forward (chuột phải) và menu cột (chuột phải tiêu đề cột).
- (void)menuNeedsUpdate:(NSMenu*)menu {
    [menu removeAllItems];
    const TabState* tab = [self tab];
    if (menu == _table.headerView.menu) {
        for (int c = kColType; c < kColumnCount; ++c) {
            NSMenuItem* item = [menu addItemWithTitle:ColumnTitle(c) action:@selector(toggleColumn:) keyEquivalent:@""];
            item.target = self;
            item.tag = c;
            const auto& cols = _owner.columns;
            item.state = std::find(cols.begin(), cols.end(), c) != cols.end() ? NSControlStateValueOn : NSControlStateValueOff;
        }
        return;
    }
    if (!tab) return;
    const bool back = menu == _back.menu;
    const auto& stack = back ? tab->backStack : tab->forwardStack;
    for (size_t step = 1; step <= stack.size() && step <= 20; ++step) {
        const Path& p = stack[stack.size() - step];
        NSMenuItem* item = [menu addItemWithTitle:TabTitle(p) action:@selector(historyJump:) keyEquivalent:@""];
        item.target = self;
        item.tag = back ? static_cast<NSInteger>(step) : -static_cast<NSInteger>(step);
        item.toolTip = DisplayPath(p);
    }
}

- (void)historyJump:(NSMenuItem*)item {
    const TabState* tab = [self tab];
    if (!tab) return;
    if (item.tag > 0) _owner.tabs->GoBack(tab->id, static_cast<size_t>(item.tag));
    else _owner.tabs->GoForward(tab->id, static_cast<size_t>(-item.tag));
}

- (void)toggleColumn:(NSMenuItem*)item {
    [_owner setColumn:static_cast<int>(item.tag) visible:item.state != NSControlStateValueOn];
}

// ---------------------------------------------------------------------------
// EPTabBarDelegate
// ---------------------------------------------------------------------------

- (void)tabBar:(EPTabBarView*)bar selectTab:(uint64_t)tabId {
    _owner.tabs->ActivateTab(tabId);
    [_owner activatePane:_side];
    [self focusList];
}

- (void)tabBar:(EPTabBarView*)bar closeTab:(uint64_t)tabId { [_owner closeTab:tabId]; }

- (void)tabBarNewTab:(EPTabBarView*)bar {
    const TabState* tab = [self tab];
    [_owner newTab:_side path:tab ? tab->currentPath : AppModel::Get().env.HomeDirectory() activate:YES];
}

- (NSMenu*)tabBar:(EPTabBarView*)bar menuForTab:(uint64_t)tabId { return [_owner menuForTab:tabId]; }
- (NSMenu*)tabBarListMenu:(EPTabBarView*)bar { return [_owner tabListMenu:_side]; }
- (NSString*)tabBar:(EPTabBarView*)bar dragTokenForTab:(uint64_t)tabId { return [_owner dragTokenForTab:tabId]; }

- (BOOL)tabBar:(EPTabBarView*)bar acceptTabToken:(NSString*)token atSlot:(NSUInteger)slot {
    return [_owner acceptTabToken:token side:_side slot:slot];
}

- (void)tabBar:(EPTabBarView*)bar tabDraggedOut:(uint64_t)tabId toScreenPoint:(NSPoint)point {
    [_owner detachTab:tabId toScreenPoint:point];
}

- (NSDragOperation)tabBar:(EPTabBarView*)bar validateFiles:(id<NSDraggingInfo>)info onTab:(uint64_t)tabId {
    const TabState* t = _owner.tabs->FindTab(tabId);
    if (!t || macos::IsVirtual(t->currentPath)) return NSDragOperationNone;
    return [_owner dropOperationFor:info targetDir:t->currentPath];
}

- (BOOL)tabBar:(EPTabBarView*)bar acceptFiles:(id<NSDraggingInfo>)info onTab:(uint64_t)tabId {
    const TabState* t = _owner.tabs->FindTab(tabId);
    return t && !macos::IsVirtual(t->currentPath) && [_owner performDrop:info targetDir:t->currentPath];
}

@end
