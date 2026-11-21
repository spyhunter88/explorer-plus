#import "SearchWindow.h"

#include <memory>
#include <sstream>
#include <vector>

#include "AppModel.h"
#include "FileSearch.h"
#include "Format.h"
#include "macos/MacSpotlight.h"
#include "macos/MacUtil.h"

#import "IconCache.h"
#import "ShellOps.h"
#import "WindowController.h"

namespace {

// Mẫu tên của Core ("*.pdf; báo cáo") → điều kiện MDQuery trên kMDItemFSName.
std::string SpotlightNameQuery(const std::string& patterns) {
    std::vector<std::string> parts;
    std::stringstream ss(patterns);
    std::string p;
    while (std::getline(ss, p, ';')) {
        while (!p.empty() && p.front() == ' ') p.erase(p.begin());
        while (!p.empty() && p.back() == ' ') p.pop_back();
        if (p.empty()) continue;
        const bool wild = p.find_first_of("*?") != std::string::npos;
        parts.push_back("kMDItemFSName == " + macos::SpotlightQuote(wild ? p : "*" + p + "*") + "cd");
    }
    if (parts.empty()) return {};
    std::string out = "(";
    for (size_t i = 0; i < parts.size(); ++i) out += (i ? " || " : "") + parts[i];
    return out + ")";
}

} // namespace

@interface EPSearchWindow () <NSTableViewDataSource, NSTableViewDelegate>
@end

@implementation EPSearchWindow {
    Path _root;
    NSTextField* _rootField;
    NSTextField* _nameField;
    NSTextField* _textField;
    NSButton* _subfolders;
    NSButton* _hidden;
    NSButton* _caseSensitive;
    NSButton* _spotlight;
    NSButton* _searchButton;
    NSTextField* _status;
    NSProgressIndicator* _spinner;
    NSTableView* _table;
    std::vector<SearchHit> _hits;
    std::shared_ptr<CancellationSource> _cancel;
    uint64_t _run;
}

+ (instancetype)shared {
    static EPSearchWindow* w = [[EPSearchWindow alloc] init];
    return w;
}

+ (void)showWithRoot:(const Path&)root {
    EPSearchWindow* w = [self shared];
    [w setRoot:root];
    [w showWindow:nil];
    [w.window makeFirstResponder:w->_nameField];
}

- (instancetype)init {
    NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 820, 560)
                                                   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                     backing:NSBackingStoreBuffered
                                                       defer:YES];
    if (!(self = [super initWithWindow:window])) return nil;
    window.title = @"Search";
    window.releasedWhenClosed = NO;
    window.minSize = NSMakeSize(560, 360);
    [window center];
    window.frameAutosaveName = @"ExplorerPlus.Search";
    [self build];
    return self;
}

- (NSTextField*)label:(NSString*)s {
    NSTextField* l = [NSTextField labelWithString:s];
    l.alignment = NSTextAlignmentRight;
    return l;
}

- (void)build {
    _rootField = [NSTextField labelWithString:@""];
    _rootField.lineBreakMode = NSLineBreakByTruncatingMiddle;
    NSButton* choose = [NSButton buttonWithTitle:@"Choose…" target:self action:@selector(chooseRoot:)];
    _nameField = [NSTextField textFieldWithString:@""];
    _nameField.placeholderString = @"Name contains… (several: “*.pdf; report”)";
    _nameField.target = self;
    _nameField.action = @selector(search:);
    _textField = [NSTextField textFieldWithString:@""];
    _textField.placeholderString = @"Text inside the files (optional)";
    _textField.target = self;
    _textField.action = @selector(search:);
    _subfolders = [NSButton checkboxWithTitle:@"Include subfolders" target:nil action:nil];
    _subfolders.state = NSControlStateValueOn;
    _hidden = [NSButton checkboxWithTitle:@"Hidden files" target:nil action:nil];
    _caseSensitive = [NSButton checkboxWithTitle:@"Match case" target:nil action:nil];
    _spotlight = [NSButton checkboxWithTitle:@"Use Spotlight index (fast; searches PDF and Office text too)" target:nil action:nil];
    _searchButton = [NSButton buttonWithTitle:@"Search" target:self action:@selector(search:)];
    _searchButton.keyEquivalent = @"\r";
    _spinner = [[NSProgressIndicator alloc] init];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    _status = [NSTextField labelWithString:@""];
    _status.textColor = NSColor.secondaryLabelColor;
    _status.lineBreakMode = NSLineBreakByTruncatingMiddle;

    NSStackView* rootRow = [NSStackView stackViewWithViews:@[ _rootField, choose ]];
    NSStackView* options = [NSStackView stackViewWithViews:@[ _subfolders, _hidden, _caseSensitive ]];
    NSStackView* actions = [NSStackView stackViewWithViews:@[ _spotlight, [NSView new], _spinner, _searchButton ]];
    NSGridView* grid = [NSGridView gridViewWithViews:@[
        @[ [self label:@"Look in:"], rootRow ],
        @[ [self label:@"Name:"], _nameField ],
        @[ [self label:@"Containing:"], _textField ],
        @[ [NSGridCell emptyContentView], options ],
        @[ [NSGridCell emptyContentView], actions ],
    ]];
    grid.rowSpacing = 8;
    grid.columnSpacing = 8;
    [grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    grid.translatesAutoresizingMaskIntoConstraints = NO;

    _table = [[NSTableView alloc] init];
    _table.dataSource = self;
    _table.delegate = self;
    _table.allowsMultipleSelection = YES;
    _table.usesAlternatingRowBackgroundColors = YES;
    _table.target = self;
    _table.doubleAction = @selector(openHit:);
    _table.style = NSTableViewStyleFullWidth;
    const std::pair<NSString*, CGFloat> cols[] = {{@"Name", 220}, {@"Folder", 260}, {@"Size", 80}, {@"Modified", 150}, {@"Match", 260}};
    for (const auto& [title, width] : cols) {
        NSTableColumn* c = [[NSTableColumn alloc] initWithIdentifier:title];
        c.title = title;
        c.width = width;
        [_table addTableColumn:c];
    }
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    [menu addItemWithTitle:@"Open" action:@selector(openSelected:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:@"Show in Enclosing Folder" action:@selector(openHit:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:@"Show in Finder" action:@selector(revealSelected:) keyEquivalent:@""].target = self;
    [menu addItemWithTitle:@"Copy Path" action:@selector(copySelected:) keyEquivalent:@""].target = self;
    _table.menu = menu;
    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.documentView = _table;
    scroll.hasVerticalScroller = YES;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    _status.translatesAutoresizingMaskIntoConstraints = NO;

    NSView* root = self.window.contentView;
    [root addSubview:grid];
    [root addSubview:scroll];
    [root addSubview:_status];
    [NSLayoutConstraint activateConstraints:@[
        [grid.topAnchor constraintEqualToAnchor:root.topAnchor constant:14],
        [grid.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:14],
        [grid.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-14],
        [scroll.topAnchor constraintEqualToAnchor:grid.bottomAnchor constant:12],
        [scroll.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [_status.topAnchor constraintEqualToAnchor:scroll.bottomAnchor constant:4],
        [_status.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:10],
        [_status.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-10],
        [_status.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-6],
        [_nameField.widthAnchor constraintGreaterThanOrEqualToConstant:360],
    ]];
}

- (void)setRoot:(const Path&)root {
    _root = root;
    _rootField.stringValue = DisplayPath(root);
    self.window.title = [NSString stringWithFormat:@"Search in “%@”", TabTitle(root)];
}

- (void)chooseRoot:(id)sender {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseDirectories = YES;
    panel.canChooseFiles = NO;
    panel.directoryURL = URLFor(_root);
    [panel beginSheetModalForWindow:self.window
                  completionHandler:^(NSModalResponse r) {
                      if (r == NSModalResponseOK) [self setRoot:PathFromURL(panel.URL)];
                  }];
}

- (void)stop {
    if (_cancel) _cancel->Cancel();
    _cancel.reset();
    [_spinner stopAnimation:nil];
    _searchButton.title = @"Search";
}

- (void)search:(id)sender {
    if (_cancel) {   // đang tìm: nút là "Stop"
        [self stop];
        _status.stringValue = [_status.stringValue stringByAppendingString:@" — stopped"];
        return;
    }
    const std::string name = U8(_nameField.stringValue);
    const std::string text = U8(_textField.stringValue);
    if (name.empty() && text.empty()) return;
    _hits.clear();
    [_table reloadData];
    _cancel = std::make_shared<CancellationSource>();
    const uint64_t run = ++_run;
    [_spinner startAnimation:nil];
    _searchButton.title = @"Stop";
    _status.stringValue = @"Searching…";

    const CancellationToken token = _cancel->Token();
    const Path root = _root;
    const bool subfolders = _subfolders.state == NSControlStateValueOn;
    const bool hidden = _hidden.state == NSControlStateValueOn;
    const bool caseSensitive = _caseSensitive.state == NSControlStateValueOn;
    const bool spotlight = _spotlight.state == NSControlStateValueOn;
    __weak EPSearchWindow* weakSelf = self;

    auto deliver = [weakSelf, run](std::vector<SearchHit> hits, NSString* status, bool done) {
        auto shared = std::make_shared<std::vector<SearchHit>>(std::move(hits));
        dispatch_async(dispatch_get_main_queue(), ^{
            EPSearchWindow* s = weakSelf;
            if (!s || s->_run != run) return;
            if (!shared->empty()) {
                s->_hits.insert(s->_hits.end(), std::make_move_iterator(shared->begin()), std::make_move_iterator(shared->end()));
                [s->_table reloadData];
            }
            if (status) s->_status.stringValue = status;
            if (done) [s stop];
        });
    };

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        if (spotlight) {
            std::string q = SpotlightNameQuery(name);
            if (!text.empty()) {
                const std::string c = "kMDItemTextContent == " + macos::SpotlightQuote("*" + text + "*") + (caseSensitive ? "" : "cd");
                q = q.empty() ? c : q + " && " + c;
            }
            auto found = macos::SpotlightQueryIn(q, {root}, 10000, token);
            std::vector<SearchHit> hits;
            const std::string prefix = root.Str() == "/" ? "/" : root.Str() + "/";
            for (const auto& f : found) {
                const std::string& p = f.path.Str();
                if (p.compare(0, prefix.size(), prefix) != 0) continue;
                const std::string rel = p.substr(prefix.size());
                if (rel.empty()) continue;
                if (!subfolders && rel.find('/') != std::string::npos) continue;
                if (!hidden && (rel[0] == '.' || rel.find("/.") != std::string::npos)) continue;
                auto st = AppModel::Get().fs.Stat(f.path);
                if (!st) continue;
                SearchHit h;
                h.path = f.path;
                h.directory = (st->flags & EntryFlag_Directory) != 0;
                h.size = st->size;
                h.modifiedTime = st->modifiedTime;
                hits.push_back(std::move(h));
            }
            const size_t n = hits.size();
            deliver(std::move(hits),
                    token.IsCancelled() ? nil : [NSString stringWithFormat:@"%@ (Spotlight)", CountText(n, @"result")], true);
            return;
        }
        SearchOptions o;
        o.roots = {root};
        o.namePattern = name;
        o.contentText = text;
        o.caseSensitive = caseSensitive;
        o.maxDepth = subfolders ? -1 : 0;
        o.includeHidden = hidden;
        uint64_t total = 0;
        const SearchEnd end = RunFileSearch(AppModel::Get().fs, o, token, [&](std::vector<SearchHit>&& hits, const SearchProgress& p) {
            total = p.hits;
            NSString* status = [NSString stringWithFormat:@"%@ · %llu folders, %llu files scanned · %@", CountText(p.hits, @"result"),
                                                          (unsigned long long)p.foldersScanned, (unsigned long long)p.filesScanned,
                                                          DisplayPath(p.current)];
            deliver(std::move(hits), status, false);
        });
        NSString* summary = [NSString stringWithFormat:@"%@%@", CountText(total, @"result"),
                                                       end == SearchEnd::LimitReached ? @" — limit reached, narrow the search"
                                                       : end == SearchEnd::Cancelled  ? @" — stopped"
                                                                                      : @""];
        deliver(std::vector<SearchHit>{}, summary, true);
    });
}

// --- Bảng kết quả ---

- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView { return static_cast<NSInteger>(_hits.size()); }

- (NSView*)tableView:(NSTableView*)tableView viewForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    NSTableCellView* cell = [tableView makeViewWithIdentifier:col.identifier owner:self];
    if (!cell) {
        cell = [[NSTableCellView alloc] init];
        cell.identifier = col.identifier;
        NSTextField* t = [NSTextField labelWithString:@""];
        t.translatesAutoresizingMaskIntoConstraints = NO;
        t.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [cell addSubview:t];
        cell.textField = t;
        NSImageView* icon = nil;
        if ([col.identifier isEqualToString:@"Name"]) {
            icon = [[NSImageView alloc] init];
            icon.translatesAutoresizingMaskIntoConstraints = NO;
            [cell addSubview:icon];
            cell.imageView = icon;
            [NSLayoutConstraint activateConstraints:@[
                [icon.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:2],
                [icon.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
                [icon.widthAnchor constraintEqualToConstant:16],
                [icon.heightAnchor constraintEqualToConstant:16],
            ]];
        }
        [NSLayoutConstraint activateConstraints:@[
            [t.leadingAnchor constraintEqualToAnchor:icon ? icon.trailingAnchor : cell.leadingAnchor constant:icon ? 5 : 2],
            [t.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-2],
            [t.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
        ]];
    }
    const SearchHit& h = _hits[static_cast<size_t>(row)];
    NSString* ident = col.identifier;
    if ([ident isEqualToString:@"Name"]) {
        cell.textField.stringValue = NS(h.path.FileName());
        cell.imageView.image = [[EPIconCache shared] iconForPath:h.path directory:h.directory size:16];
    } else if ([ident isEqualToString:@"Folder"]) {
        cell.textField.stringValue = h.path.Parent() ? DisplayPath(*h.path.Parent()) : @"";
    } else if ([ident isEqualToString:@"Size"]) {
        cell.textField.stringValue = h.directory ? @"--" : FormatSize(h.size);
    } else if ([ident isEqualToString:@"Modified"]) {
        cell.textField.stringValue = FormatTime(h.modifiedTime);
    } else {
        cell.textField.stringValue = h.line ? [NSString stringWithFormat:@"%u: %@", h.line, NS(h.snippet)] : @"";
    }
    return cell;
}

- (std::vector<Path>)selectedPaths {
    std::vector<Path> out;
    NSIndexSet* rows = _table.selectedRowIndexes;
    if (_table.clickedRow >= 0 && ![rows containsIndex:static_cast<NSUInteger>(_table.clickedRow)])
        rows = [NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(_table.clickedRow)];
    for (NSUInteger r = rows.firstIndex; r != NSNotFound; r = [rows indexGreaterThanIndex:r])
        if (r < _hits.size()) out.push_back(_hits[r].path);
    return out;
}

- (void)openHit:(id)sender {
    auto paths = [self selectedPaths];
    if (paths.empty()) return;
    EPWindowController* w = [EPWindowController frontmost];
    if (!w) {
        EPRevealInFinder(paths);
        return;
    }
    [w revealPath:paths.front()];
    [w.window makeKeyAndOrderFront:nil];
}

- (void)openSelected:(id)sender {
    auto paths = [self selectedPaths];
    if (EPWindowController* w = [EPWindowController frontmost]) [w openPaths:paths inNewTab:NO];
    else EPOpenFiles(paths, nil);
}

- (void)revealSelected:(id)sender { EPRevealInFinder([self selectedPaths]); }
- (void)copySelected:(id)sender { EPCopyPaths([self selectedPaths]); }

@end
