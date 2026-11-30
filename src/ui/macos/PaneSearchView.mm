#import "PaneSearchView.h"

#import <Carbon/Carbon.h>   // kVK_* (mã phím)

#include <algorithm>
#include <map>
#include <memory>

#include "AppModel.h"
#include "Format.h"
#include "MacAppHost.h"
#include "PaneSearch.h"
#include "macos/MacUtil.h"

#import "FileViews.h"
#import "IconCache.h"
#import "WindowController.h"

namespace {

NSString* const kNameCol = @"name";
NSString* const kFolderCol = @"folder";
NSString* const kSizeCol = @"size";
NSString* const kDateCol = @"date";

constexpr NSInteger kTagAll = 1, kTagFolders = 2, kTagExtFirst = 100;
constexpr size_t kTypeMenuMax = 40;
constexpr int kDepthChoices[] = {0, 1, 2, 3, 5, 10, -1};


NSString* DepthLabel(int depth) {
    if (depth < 0) return @"All subfolders";
    if (depth == 0) return @"This folder only";
    NSString* s = depth == 1 ? @"1 level of subfolders" : [NSString stringWithFormat:@"%d levels of subfolders", depth];
    return depth == PaneSearch::kDefaultDepth ? [s stringByAppendingString:@" (default)"] : s;
}

NSString* ExtensionLabel(const Utf8& ext) {
    return ext.empty() ? @"No extension" : [@"." stringByAppendingString:NS(ext)];
}

NSString* TypeTitle(const SearchTypeFilter& f) {
    switch (f.kind) {
    case SearchTypeFilter::Kind::All: return @"All types";
    case SearchTypeFilter::Kind::Folders: return @"Folders";
    case SearchTypeFilter::Kind::Extension: return ExtensionLabel(f.extension);
    }
    return @"";
}

// Thư mục chứa kết quả, tính từ thư mục đang tìm ("a/b"); ngay trong đó: "". Nhiều gốc (Computer): đầy đủ.
NSString* RelativeFolder(const Path& hit, const PaneSearch::Params& params) {
    const auto parent = hit.Parent();
    if (!parent) return @"";
    if (params.roots.size() != 1) return DisplayPath(*parent);
    IFileSystem& fs = AppModel::Get().fs;
    const Path& root = params.roots[0];
    if (fs.PathKey(*parent) == fs.PathKey(root)) return @"";
    Utf8 prefix = root.Str();
    if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');
    const Utf8& p = parent->Str();
    if (p.size() > prefix.size() && p.compare(0, prefix.size(), prefix) == 0) return NS(std::string_view(p).substr(prefix.size()));
    return DisplayPath(*parent);
}

// Truy vấn của một tab.
struct TabSearch {
    std::unique_ptr<PaneSearch> search;
    NSString* text = @"";
};

const TabState* FindTab(const AppState& state, TabId id) {
    for (const PaneState& pane : state.panes)
        for (const TabState& t : pane.tabs)
            if (t.id == id) return &t;
    return nullptr;
}

} // namespace

@interface EPPaneSearch () <NSSearchFieldDelegate, NSTableViewDataSource, NSTableViewDelegate, EPFileListHost,
                            NSMenuDelegate>
@end

@implementation EPPaneSearch {
    __weak EPWindowController* _owner;
    PaneSide _side;
    std::unique_ptr<MacAppHost> _host;
    std::map<TabId, TabSearch> _states;
    std::vector<std::unique_ptr<PaneSearch>> _retired;   // của tab đã đóng, chờ luồng đã huỷ kết thúc
    TabId _tabId;
    BOOL _shownActive;
    BOOL _reloading;
    std::vector<ExtensionCount> _menuExts;   // đuôi file đang có trong menu lọc (theo tag)

    NSSearchField* _field;
    NSView* _results;
    NSPopUpButton* _typePopup;
    NSPopUpButton* _depthPopup;
    NSTextField* _count;
    NSScrollView* _scroll;
    EPFileTableView* _table;
}

- (instancetype)initWithOwner:(EPWindowController*)owner side:(PaneSide)side {
    if ((self = [super init])) {
        _owner = owner;
        _side = side;
        _tabId = 0;
        _host = std::make_unique<MacAppHost>([] {});
        [self buildViews];
        [[NSNotificationCenter defaultCenter] addObserver:self
                                                 selector:@selector(iconsChanged:)
                                                     name:kEPIconsChangedNotification
                                                   object:nil];
    }
    return self;
}

- (void)dealloc {
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self shutdown];
}

- (NSSearchField*)field { return _field; }
- (NSView*)resultsView { return _results; }

// ---------------------------------------------------------------------------
// Dựng view
// ---------------------------------------------------------------------------

- (void)buildViews {
    _field = [[NSSearchField alloc] initWithFrame:NSZeroRect];
    _field.translatesAutoresizingMaskIntoConstraints = NO;
    _field.placeholderString = @"Search";
    _field.sendsSearchStringImmediately = YES;   // core/PaneSearch tự chờ gõ xong (150 ms)
    _field.sendsWholeSearchString = NO;
    _field.target = self;
    _field.action = @selector(searchChanged:);
    _field.delegate = self;
    _field.controlSize = NSControlSizeRegular;
    NSLayoutConstraint* preferred = [_field.widthAnchor constraintEqualToConstant:240];
    preferred.priority = NSLayoutPriorityDefaultLow;
    [NSLayoutConstraint activateConstraints:@[
        preferred,
        [_field.widthAnchor constraintGreaterThanOrEqualToConstant:120],
        [_field.widthAnchor constraintLessThanOrEqualToConstant:280],
    ]];

    _typePopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    _typePopup.controlSize = NSControlSizeSmall;
    _typePopup.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    _typePopup.target = self;
    _typePopup.action = @selector(typeChosen:);
    _typePopup.menu.delegate = self;
    _typePopup.toolTip = @"Show only folders or one file type";
    [_typePopup addItemWithTitle:@"All types"];
    _typePopup.lastItem.tag = kTagAll;

    _depthPopup = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    _depthPopup.controlSize = NSControlSizeSmall;
    _depthPopup.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    _depthPopup.target = self;
    _depthPopup.action = @selector(depthChosen:);
    _depthPopup.toolTip = @"How many levels of subfolders to search (aliases and symbolic links are never followed)";
    [self rebuildDepthMenu];

    _count = [NSTextField labelWithString:@""];
    _count.font = [NSFont systemFontOfSize:11];
    _count.textColor = NSColor.secondaryLabelColor;
    _count.alignment = NSTextAlignmentRight;
    _count.lineBreakMode = NSLineBreakByTruncatingTail;
    [_count setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];

    NSStackView* bar = [NSStackView stackViewWithViews:@[ _typePopup, _depthPopup, _count ]];
    bar.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    bar.spacing = 6;
    bar.edgeInsets = NSEdgeInsetsMake(4, 8, 4, 10);
    bar.translatesAutoresizingMaskIntoConstraints = NO;
    [bar setHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

    _table = [[EPFileTableView alloc] initWithFrame:NSZeroRect];
    _table.host = self;
    _table.dataSource = self;
    _table.delegate = self;
    _table.allowsMultipleSelection = NO;
    _table.usesAlternatingRowBackgroundColors = NO;
    _table.style = NSTableViewStyleFullWidth;
    _table.rowHeight = 22;
    _table.columnAutoresizingStyle = NSTableViewUniformColumnAutoresizingStyle;
    [_table setDraggingSourceOperationMask:NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink forLocal:NO];
    [_table setDraggingSourceOperationMask:NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink forLocal:YES];
    struct Col {
        NSString* ident;
        NSString* title;
        CGFloat width;
    };
    for (const Col& c : {Col{kNameCol, @"Name", 280}, Col{kFolderCol, @"Folder", 200}, Col{kSizeCol, @"Size", 80},
                         Col{kDateCol, @"Date Modified", 160}}) {
        NSTableColumn* col = [[NSTableColumn alloc] initWithIdentifier:c.ident];
        col.title = c.title;
        col.width = c.width;
        col.minWidth = 50;
        if (c.ident == kSizeCol) col.headerCell.alignment = NSTextAlignmentRight;
        [_table addTableColumn:col];
    }

    _scroll = [[NSScrollView alloc] init];
    _scroll.documentView = _table;
    _scroll.hasVerticalScroller = YES;
    _scroll.autohidesScrollers = YES;
    _scroll.drawsBackground = YES;
    _scroll.translatesAutoresizingMaskIntoConstraints = NO;

    _results = [[NSView alloc] init];
    _results.wantsLayer = YES;
    _results.layer.backgroundColor = NSColor.controlBackgroundColor.CGColor;
    _results.translatesAutoresizingMaskIntoConstraints = NO;
    _results.hidden = YES;
    [_results addSubview:bar];
    [_results addSubview:_scroll];
    [NSLayoutConstraint activateConstraints:@[
        [bar.leadingAnchor constraintEqualToAnchor:_results.leadingAnchor],
        [bar.trailingAnchor constraintEqualToAnchor:_results.trailingAnchor],
        [bar.topAnchor constraintEqualToAnchor:_results.topAnchor],
        [_scroll.leadingAnchor constraintEqualToAnchor:_results.leadingAnchor],
        [_scroll.trailingAnchor constraintEqualToAnchor:_results.trailingAnchor],
        [_scroll.topAnchor constraintEqualToAnchor:bar.bottomAnchor],
        [_scroll.bottomAnchor constraintEqualToAnchor:_results.bottomAnchor],
    ]];
}

- (void)rebuildDepthMenu {
    const int depth = AppModel::Get().Shared().searchDepth;
    [_depthPopup removeAllItems];
    bool listed = false;
    for (int d : kDepthChoices) {
        [_depthPopup addItemWithTitle:DepthLabel(d)];
        _depthPopup.lastItem.tag = d;
        listed = listed || d == depth;
    }
    if (!listed) {   // giá trị khác do sửa tay settings.txt
        [_depthPopup addItemWithTitle:DepthLabel(depth)];
        _depthPopup.lastItem.tag = depth;
    }
    [_depthPopup selectItemWithTag:depth];
}

// ---------------------------------------------------------------------------
// Trạng thái
// ---------------------------------------------------------------------------

- (TabSearch*)current {
    auto it = _states.find(_tabId);
    return it != _states.end() && it->second.search && it->second.search->Active() ? &it->second : nullptr;
}

- (BOOL)active { return [self current] != nullptr; }

- (BOOL)selection:(std::vector<Path>*)out {
    TabSearch* st = [self current];
    if (!st) return NO;
    out->clear();
    const NSInteger row = _table.selectedRow;
    const auto& order = st->search->Order();
    if (row >= 0 && static_cast<size_t>(row) < order.size()) out->push_back(st->search->Hits()[order[row]].path);
    return YES;
}

- (const SearchHit*)hitAtRow:(NSInteger)row {
    TabSearch* st = [self current];
    if (!st || row < 0 || static_cast<size_t>(row) >= st->search->Order().size()) return nullptr;
    return &st->search->Hits()[st->search->Order()[row]];
}

- (void)syncWithTab:(const TabState*)tab {
    EPWindowController* owner = _owner;
    if (!owner || !owner.tabs) return;
    IFileSystem& fs = AppModel::Get().fs;
    // Tab đã đóng → bỏ (luồng đã huỷ được join sau); tab đã đi thư mục khác → bỏ truy vấn.
    for (auto it = _states.begin(); it != _states.end();) {
        const TabState* t = FindTab(owner.tabs->State(), it->first);
        PaneSearch* s = it->second.search.get();
        if (!t) {
            if (s) {
                s->Clear();
                _retired.push_back(std::move(it->second.search));
            }
            it = _states.erase(it);
            continue;
        }
        if (s && s->Active() && !t->currentPath.Empty() && fs.PathKey(t->currentPath) != fs.PathKey(s->CurrentParams().root)) {
            s->Clear();
            it->second.text = @"";
            if (it->first == _tabId) _field.stringValue = @"";
        }
        ++it;
    }
    std::erase_if(_retired, [](const std::unique_ptr<PaneSearch>& s) { return !s->Busy(); });

    const TabId id = tab ? tab->id : 0;
    if (id != _tabId) {   // đổi tab: ô hiện chữ của tab mới
        _tabId = id;
        auto it = _states.find(id);
        _field.stringValue = it != _states.end() ? it->second.text : @"";
        [self reloadResults:YES];
    }
    const bool searchable = tab && !tab->currentPath.Empty() && !macos::IsTagPath(tab->currentPath);
    _field.enabled = searchable;
    _field.placeholderString = searchable ? [@"Search " stringByAppendingString:TabTitle(tab->currentPath)] : @"Search";
    [self updateVisibility];
}

- (void)updateVisibility {
    const BOOL active = [self active];
    if (active == _shownActive) return;
    _shownActive = active;
    _results.hidden = !active;
    if (self.onChanged) self.onChanged();
}

- (NSString*)statusText {
    TabSearch* st = [self current];
    if (!st) return nil;
    const PaneSearch& s = *st->search;
    NSMutableString* text = [NSMutableString stringWithString:CountText(s.Hits().size(), @"result")];
    if (!s.Hits().empty())
        [text appendFormat:@" (%@, %@)", CountText(s.FolderCount(), @"folder"), CountText(s.FileCount(), @"file")];
    if (!(s.TypeFilter() == SearchTypeFilter::All())) [text appendFormat:@" · %zu shown", s.Order().size()];
    if (s.Running())
        [text appendFormat:@" · Searching… %@ scanned", CountText(static_cast<size_t>(s.Progress().foldersScanned), @"folder")];
    else if (s.End() == SearchEnd::LimitReached)
        [text appendFormat:@" · Stopped at %zu results", s.CurrentParams().maxResults];
    return text;
}

// ---------------------------------------------------------------------------
// Tìm
// ---------------------------------------------------------------------------

- (void)searchChanged:(NSSearchField*)sender {
    if (_tabId == 0) return;
    _states[_tabId].text = [sender.stringValue copy];
    [self startTab:_tabId];
}

- (void)startTab:(TabId)tabId {
    EPWindowController* owner = _owner;
    if (!owner || !owner.tabs) return;
    const TabState* tab = FindTab(owner.tabs->State(), tabId);
    auto it = _states.find(tabId);
    if (!tab || it == _states.end()) return;
    TabSearch& st = it->second;
    if (!st.search) {
        st.search = std::make_unique<PaneSearch>(
            *_host, [] { return std::shared_ptr<IFileSystem>(&AppModel::Get().fs, [](IFileSystem*) {}); },
            [](std::string_view name) { return macos::SearchKey(name); });
        __weak EPPaneSearch* weakSelf = self;
        st.search->SetOnChanged([weakSelf, tabId] { [weakSelf resultsArrivedFor:tabId]; });
    }
    const bool wasActive = st.search->Active();
    PaneSearch::Params p;
    p.root = tab->currentPath;
    if (macos::IsComputer(tab->currentPath)) {
        for (const DriveInfo& d : AppModel::Get().Drives())
            if (d.ready && d.kind != VolumeKind::Network) p.roots.push_back(d.root);
    }
    p.query = U8(st.text);
    p.maxDepth = AppModel::Get().Shared().searchDepth;
    p.includeHidden = owner.showHidden;
    p.descendPackages = false;   // .app, .photoslibrary...: như Finder, là một mục
    if (p.root.Empty() || macos::IsTagPath(p.root) || (macos::IsComputer(p.root) && p.roots.empty())) {
        st.search->Clear();
    } else {
        st.search->Start(std::move(p));
        // Bắt đầu hiện kết quả: bỏ vùng chọn của danh sách bên dưới (lệnh trên "mục đang chọn" áp dụng cho kết quả).
        if (!wasActive && st.search->Active()) owner.tabs->SetSelection(tabId, Selection{});
    }
    if (tabId == _tabId) [self reloadResults:YES];
    [self updateVisibility];
    if (self.onChanged) self.onChanged();
}

- (void)restart {
    for (auto& [id, st] : _states)
        if (st.search && st.search->Active()) [self startTab:id];
}

- (void)shutdown {
    for (auto& [id, st] : _states)
        if (st.search) st.search->Shutdown();
    _states.clear();
    for (auto& s : _retired) s->Shutdown();
    _retired.clear();
    if (_host) _host->Detach();
}

- (void)resultsArrivedFor:(TabId)tabId {
    if (tabId != _tabId) return;
    [self reloadResults:NO];
    [self updateVisibility];
    if (self.onChanged) self.onChanged();
}

// resetSelection: truy vấn / bộ lọc / tab đổi. Ngược lại kết quả chỉ được nối thêm vào cuối: giữ hàng đang chọn.
- (void)reloadResults:(BOOL)resetSelection {
    TabSearch* st = [self current];
    const NSInteger keep = resetSelection ? -1 : _table.selectedRow;
    _reloading = YES;
    [_table reloadData];
    if (keep >= 0 && keep < _table.numberOfRows)
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(keep)] byExtendingSelection:NO];
    else
        [_table deselectAll:nil];
    _reloading = NO;
    if (resetSelection) [_table scrollRowToVisible:0];
    if (!st) {
        _count.stringValue = @"";
        return;
    }
    const PaneSearch& s = *st->search;
    _count.stringValue = s.Running() ? @"Searching…" : CountText(s.Order().size(), @"result");
    [_typePopup removeAllItems];   // menuNeedsUpdate dựng lại khi mở; nút chỉ cần chữ của bộ lọc hiện tại
    [_typePopup addItemWithTitle:TypeTitle(s.TypeFilter())];
    _typePopup.lastItem.tag = 0;
}

// ---------------------------------------------------------------------------
// Bộ lọc
// ---------------------------------------------------------------------------

- (void)menuNeedsUpdate:(NSMenu*)menu {
    if (menu != _typePopup.menu) return;
    TabSearch* st = [self current];
    [menu removeAllItems];
    if (!st) return;
    const PaneSearch& s = *st->search;
    const SearchTypeFilter& f = s.TypeFilter();
    auto add = [&](NSString* title, size_t count, NSInteger tag, bool on) {
        NSMenuItem* item = [menu addItemWithTitle:[NSString stringWithFormat:@"%@  (%zu)", title, count]
                                           action:@selector(typeChosen:)
                                    keyEquivalent:@""];
        item.target = self;
        item.tag = tag;
        item.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        return item;
    };
    add(@"All types", s.Hits().size(), kTagAll, f.kind == SearchTypeFilter::Kind::All);
    add(@"Folders", s.FolderCount(), kTagFolders, f.kind == SearchTypeFilter::Kind::Folders);
    _menuExts = s.Extensions();
    if (_menuExts.size() > kTypeMenuMax) _menuExts.resize(kTypeMenuMax);
    if (!_menuExts.empty()) [menu addItem:[NSMenuItem separatorItem]];
    for (size_t i = 0; i < _menuExts.size(); ++i)
        add(ExtensionLabel(_menuExts[i].extension), _menuExts[i].count, kTagExtFirst + static_cast<NSInteger>(i),
            f.kind == SearchTypeFilter::Kind::Extension && f.extension == _menuExts[i].extension);
}

- (void)typeChosen:(id)sender {
    TabSearch* st = [self current];
    const NSInteger tag = [sender isKindOfClass:[NSPopUpButton class]] ? [(NSPopUpButton*)sender selectedTag]
                                                                        : [(NSMenuItem*)sender tag];
    if (!st || tag == 0) return;
    if (tag == kTagAll) st->search->SetTypeFilter(SearchTypeFilter::All());
    else if (tag == kTagFolders) st->search->SetTypeFilter(SearchTypeFilter::Folders());
    else if (tag >= kTagExtFirst && static_cast<size_t>(tag - kTagExtFirst) < _menuExts.size())
        st->search->SetTypeFilter(SearchTypeFilter::Extension(_menuExts[static_cast<size_t>(tag - kTagExtFirst)].extension));
    else return;
    [self reloadResults:YES];
    if (self.onChanged) self.onChanged();
}

- (void)depthChosen:(NSPopUpButton*)sender {
    const int depth = static_cast<int>(sender.selectedTag);
    if (depth != AppModel::Get().Shared().searchDepth)
        AppModel::Get().EditShared([depth](SharedSettings& s) { s.searchDepth = depth; });   // nhớ cho lần sau
    [self rebuildDepthMenu];
    [self restart];
}

// ---------------------------------------------------------------------------
// Ô tìm kiếm: phím điều hướng đi tới danh sách kết quả
// ---------------------------------------------------------------------------

- (BOOL)control:(NSControl*)control textView:(NSTextView*)textView doCommandBySelector:(SEL)command {
    if (control != _field) return NO;
    if (command == @selector(moveDown:) || command == @selector(moveUp:)) {
        if (![self active] || _table.numberOfRows == 0) return YES;
        const NSInteger row = std::clamp<NSInteger>(_table.selectedRow + (command == @selector(moveDown:) ? 1 : -1), 0,
                                                    _table.numberOfRows - 1);
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(row)] byExtendingSelection:NO];
        [_table scrollRowToVisible:row];
        return YES;
    }
    if (command == @selector(insertNewline:)) {
        if (![self active]) return YES;
        if (_table.selectedRow < 0 && _table.numberOfRows > 0)
            [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:0] byExtendingSelection:NO];
        [self openRow:_table.selectedRow reveal:NO];
        return YES;
    }
    if (command == @selector(insertTab:)) {
        if (![self active]) return NO;
        [self focusResults];
        return YES;
    }
    if (command == @selector(cancelOperation:) && _field.stringValue.length == 0) {
        if (self.onFocusList) self.onFocusList();
        return YES;
    }
    return NO;   // Esc khi có chữ: NSSearchField tự xoá và gửi action với chuỗi rỗng
}

- (void)focusResults {
    if (![self active]) return;
    [_table.window makeFirstResponder:_table];
    if (_table.selectedRow < 0 && _table.numberOfRows > 0)
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:0] byExtendingSelection:NO];
}

// ---------------------------------------------------------------------------
// Lệnh trên kết quả
// ---------------------------------------------------------------------------

- (void)openRow:(NSInteger)row reveal:(BOOL)reveal {
    EPWindowController* owner = _owner;
    const SearchHit* h = [self hitAtRow:row];
    if (!owner || !h) return;
    const SearchHit hit = *h;   // mở / đi tới có thể xoá kết quả (tab đi nơi khác)
    [owner activatePane:_side];
    if (reveal) [owner revealPath:hit.path];
    else [owner openPaths:std::vector<Path>{hit.path} inNewTab:NO];
}

- (void)clearCurrent {
    auto it = _states.find(_tabId);
    if (it == _states.end()) return;
    if (it->second.search) it->second.search->Clear();
    it->second.text = @"";
    _field.stringValue = @"";
    [self reloadResults:YES];
    [self updateVisibility];
    if (self.onChanged) self.onChanged();
    if (self.onFocusList) self.onFocusList();
}

- (void)revealSelected:(id)sender { [self openRow:_table.selectedRow reveal:YES]; }

// --- EPFileListHost ---

- (BOOL)fileList:(NSView*)list handleKey:(NSEvent*)event {
    const BOOL cmd = (event.modifierFlags & NSEventModifierFlagCommand) != 0;
    switch (event.keyCode) {
    case kVK_Return:
    case kVK_ANSI_KeypadEnter:
        [self openRow:_table.selectedRow reveal:cmd];   // ⌘↩: mở thư mục chứa
        return YES;
    case kVK_Escape:
        [self clearCurrent];
        return YES;
    default:
        break;
    }
    if (cmd && event.keyCode == kVK_DownArrow) {   // ⌘↓ như Finder: mở
        [self openRow:_table.selectedRow reveal:NO];
        return YES;
    }
    // Gõ chữ trong danh sách kết quả: tiếp tục gõ vào ô tìm kiếm.
    NSString* chars = event.characters;
    if (!cmd && chars.length > 0 && [chars characterAtIndex:0] >= 0x20 && [chars characterAtIndex:0] != 0x7F &&
        [chars characterAtIndex:0] < 0xF700) {
        [_field.window makeFirstResponder:_field];
        _field.stringValue = [_field.stringValue stringByAppendingString:chars];
        [_field.currentEditor moveToEndOfDocument:nil];
        [self searchChanged:_field];
        return YES;
    }
    return NO;
}

- (NSMenu*)fileList:(NSView*)list menuForRow:(NSInteger)row {
    EPWindowController* owner = _owner;
    const SearchHit* h = [self hitAtRow:row];
    if (!owner || !h) return nil;
    NSMenu* menu = [owner menuForItems:std::vector<Path>{h->path} side:_side];
    if (!menu) return nil;
    if (h->path.Parent()) {
        NSMenuItem* reveal = [[NSMenuItem alloc] initWithTitle:@"Show in Enclosing Folder"
                                                        action:@selector(revealSelected:)
                                                 keyEquivalent:@""];
        reveal.target = self;
        [menu insertItem:reveal atIndex:1];
    }
    return menu;
}

- (void)fileListDidBecomeFirstResponder:(NSView*)list {
    EPWindowController* owner = _owner;
    [owner activatePane:_side];
}

- (void)fileList:(NSView*)list doubleClickRow:(NSInteger)row { [self openRow:row reveal:NO]; }

- (void)fileList:(NSView*)list middleClickRow:(NSInteger)row {
    EPWindowController* owner = _owner;
    const SearchHit* h = [self hitAtRow:row];
    if (!owner || !h) return;
    const Path path = h->path;
    if (IsFolderHit(*h)) [owner openTab:path side:_side activate:NO];
    else if (const auto parent = path.Parent()) [owner openTab:*parent side:_side activate:NO];
}

// --- Bảng ---

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView {
    TabSearch* st = [self current];
    return st ? static_cast<NSInteger>(st->search->Order().size()) : 0;
}

- (NSView*)tableView:(NSTableView*)tableView viewForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    const SearchHit* h = [self hitAtRow:row];
    if (!h) return nil;
    NSString* ident = col.identifier;
    const bool isName = [ident isEqualToString:kNameCol];
    NSTableCellView* cell = [tableView makeViewWithIdentifier:ident owner:self];
    if (!cell) {
        cell = [[NSTableCellView alloc] initWithFrame:NSZeroRect];
        cell.identifier = ident;
        NSTextField* text = [NSTextField labelWithString:@""];
        text.lineBreakMode = NSLineBreakByTruncatingTail;
        text.translatesAutoresizingMaskIntoConstraints = NO;
        [text setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                       forOrientation:NSLayoutConstraintOrientationHorizontal];
        [cell addSubview:text];
        cell.textField = text;
        NSMutableArray<NSLayoutConstraint*>* cs = [NSMutableArray array];
        if (isName) {
            NSImageView* icon = [[NSImageView alloc] initWithFrame:NSZeroRect];
            icon.translatesAutoresizingMaskIntoConstraints = NO;
            [cell addSubview:icon];
            cell.imageView = icon;
            [cs addObjectsFromArray:@[
                [icon.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
                [icon.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
                [icon.widthAnchor constraintEqualToConstant:16],
                [icon.heightAnchor constraintEqualToConstant:16],
                [text.leadingAnchor constraintEqualToAnchor:icon.trailingAnchor constant:6],
            ]];
        } else {
            [cs addObject:[text.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2]];
            text.textColor = NSColor.secondaryLabelColor;
            if ([ident isEqualToString:kSizeCol]) text.alignment = NSTextAlignmentRight;
        }
        [cs addObjectsFromArray:@[
            [text.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-2],
            [text.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
        ]];
        [NSLayoutConstraint activateConstraints:cs];
    }
    const bool folder = IsFolderHit(*h);
    EPWindowController* owner = _owner;
    if (isName) {
        cell.textField.stringValue = DisplayName(h->path.FileName(), folder, owner ? owner.showExtensions : YES);
        cell.textField.textColor = (h->flags & EntryFlag_Hidden) ? NSColor.secondaryLabelColor : NSColor.labelColor;
        cell.imageView.image = [[EPIconCache shared] iconForPath:h->path directory:h->directory size:16];
    } else if ([ident isEqualToString:kFolderCol]) {
        TabSearch* st = [self current];
        cell.textField.stringValue = st ? RelativeFolder(h->path, st->search->CurrentParams()) : @"";
    } else if ([ident isEqualToString:kSizeCol]) {
        cell.textField.stringValue = h->directory ? @"--" : FormatSize(h->size);
    } else {
        cell.textField.stringValue = FormatTime(h->modifiedTime);
    }
    return cell;
}

- (void)tableViewSelectionDidChange:(NSNotification*)note {
    if (_reloading) return;
    EPWindowController* owner = _owner;
    [owner selectionChanged:_side];   // xem trước, Quick Look, toolbar
    if (self.onChanged) self.onChanged();
}

- (id<NSPasteboardWriting>)tableView:(NSTableView*)tableView pasteboardWriterForRow:(NSInteger)row {
    const SearchHit* h = [self hitAtRow:row];
    return h ? URLFor(h->path) : nil;
}

- (void)iconsChanged:(NSNotification*)note {
    if (![self active]) return;
    const NSRange visible = [_table rowsInRect:_table.visibleRect];
    if (visible.length == 0) return;
    [_table reloadDataForRowIndexes:[NSIndexSet indexSetWithIndexesInRange:visible]
                      columnIndexes:[NSIndexSet indexSetWithIndex:0]];
}

@end
