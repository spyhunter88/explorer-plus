#import "FileViews.h"

#import "IconCache.h"

#include <algorithm>

// ---------------------------------------------------------------------------
// Bảng / lưới: chuyển phím, menu, nháy đúp, chuột giữa cho host
// ---------------------------------------------------------------------------

@implementation EPFileTableView

- (void)keyDown:(NSEvent*)event {
    if ([self.host fileList:self handleKey:event]) return;
    [super keyDown:event];
}

- (BOOL)becomeFirstResponder {
    const BOOL ok = [super becomeFirstResponder];
    if (ok) [self.host fileListDidBecomeFirstResponder:self];
    return ok;
}

- (NSMenu*)menuForEvent:(NSEvent*)event {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    const NSInteger row = [self rowAtPoint:p];
    // Như Finder: chuột phải lên mục chưa chọn → chọn riêng mục đó.
    if (row >= 0 && ![self isRowSelected:row])
        [self selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(row)] byExtendingSelection:NO];
    if (row < 0) [self deselectAll:nil];
    [self.window makeFirstResponder:self];
    return [self.host fileList:self menuForRow:row];
}

- (void)mouseDown:(NSEvent*)event {
    [super mouseDown:event];
    if (event.clickCount == 2) {
        const NSInteger row = [self rowAtPoint:[self convertPoint:event.locationInWindow fromView:nil]];
        if (row >= 0) [self.host fileList:self doubleClickRow:row];
    }
}

- (void)otherMouseUp:(NSEvent*)event {
    if (event.buttonNumber == 2) {
        [self.host fileList:self middleClickRow:[self rowAtPoint:[self convertPoint:event.locationInWindow fromView:nil]]];
        return;
    }
    [super otherMouseUp:event];
}

@end

@implementation EPFileCollectionView

- (void)keyDown:(NSEvent*)event {
    if ([self.host fileList:self handleKey:event]) return;
    [super keyDown:event];
}

- (BOOL)becomeFirstResponder {
    const BOOL ok = [super becomeFirstResponder];
    if (ok) [self.host fileListDidBecomeFirstResponder:self];
    return ok;
}

- (NSInteger)rowAtEvent:(NSEvent*)event {
    NSIndexPath* path = [self indexPathForItemAtPoint:[self convertPoint:event.locationInWindow fromView:nil]];
    return path ? static_cast<NSInteger>(path.item) : -1;
}

- (NSMenu*)menuForEvent:(NSEvent*)event {
    const NSInteger row = [self rowAtEvent:event];
    NSIndexPath* path = row >= 0 ? [NSIndexPath indexPathForItem:row inSection:0] : nil;
    if (path && ![self.selectionIndexPaths containsObject:path]) {
        [self deselectAll:nil];
        [self selectItemsAtIndexPaths:[NSSet setWithObject:path] scrollPosition:NSCollectionViewScrollPositionNone];
        [self.delegate collectionView:self didSelectItemsAtIndexPaths:[NSSet setWithObject:path]];
    }
    if (row < 0 && self.selectionIndexPaths.count) {
        NSSet* old = self.selectionIndexPaths;
        [self deselectAll:nil];
        [self.delegate collectionView:self didDeselectItemsAtIndexPaths:old];
    }
    [self.window makeFirstResponder:self];
    return [self.host fileList:self menuForRow:row];
}

- (void)mouseDown:(NSEvent*)event {
    const NSInteger row = event.clickCount == 2 ? [self rowAtEvent:event] : -1;
    [super mouseDown:event];
    if (row >= 0) [self.host fileList:self doubleClickRow:row];
}

- (void)otherMouseUp:(NSEvent*)event {
    if (event.buttonNumber == 2) {
        [self.host fileList:self middleClickRow:[self rowAtEvent:event]];
        return;
    }
    [super otherMouseUp:event];
}

@end

// ---------------------------------------------------------------------------
// Chấm tag
// ---------------------------------------------------------------------------

@implementation EPTagDotsView

- (void)setColors:(std::vector<int>)colors {
    if (colors.size() > 3) colors.resize(3);
    if (colors == _colors) return;
    _colors = std::move(colors);
    self.hidden = _colors.empty();
    [self invalidateIntrinsicContentSize];
    [self setNeedsDisplay:YES];
}

- (NSSize)intrinsicContentSize {
    return NSMakeSize(_colors.empty() ? 0 : 10 + 6 * (static_cast<CGFloat>(_colors.size()) - 1), 10);
}

- (void)drawRect:(NSRect)dirty {
    const CGFloat d = 10, step = 6;
    const CGFloat y = (self.bounds.size.height - d) / 2;
    // Chấm sau vẽ chồng lên chấm trước, viền màu nền để tách nhau như Finder.
    for (size_t i = 0; i < _colors.size(); ++i) {
        const NSRect r = NSMakeRect(step * static_cast<CGFloat>(i), y, d, d);
        NSBezierPath* dot = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(r, 0.5, 0.5)];
        [EPTagColor(_colors[i]) setFill];
        [dot fill];
        [NSColor.windowBackgroundColor setStroke];
        dot.lineWidth = 1;
        [dot stroke];
    }
}

@end

// ---------------------------------------------------------------------------
// Ô cột Tên
// ---------------------------------------------------------------------------

@implementation EPNameCellView

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        NSImageView* icon = [[NSImageView alloc] init];
        icon.translatesAutoresizingMaskIntoConstraints = NO;
        icon.imageScaling = NSImageScaleProportionallyUpOrDown;
        NSTextField* text = [NSTextField labelWithString:@""];
        text.translatesAutoresizingMaskIntoConstraints = NO;
        text.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [text setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                       forOrientation:NSLayoutConstraintOrientationHorizontal];
        _dots = [[EPTagDotsView alloc] init];
        _dots.translatesAutoresizingMaskIntoConstraints = NO;
        _dots.hidden = YES;
        [self addSubview:icon];
        [self addSubview:text];
        [self addSubview:_dots];
        self.imageView = icon;
        self.textField = text;
        [NSLayoutConstraint activateConstraints:@[
            [icon.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:2],
            [icon.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [icon.widthAnchor constraintEqualToConstant:16],
            [icon.heightAnchor constraintEqualToConstant:16],
            [text.leadingAnchor constraintEqualToAnchor:icon.trailingAnchor constant:5],
            [text.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_dots.leadingAnchor constraintEqualToAnchor:text.trailingAnchor constant:5],
            [_dots.trailingAnchor constraintLessThanOrEqualToAnchor:self.trailingAnchor constant:-2],
            [_dots.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_dots.heightAnchor constraintEqualToConstant:12],
        ]];
    }
    return self;
}

@end

// ---------------------------------------------------------------------------
// Mục của lưới
// ---------------------------------------------------------------------------

@interface EPGridItemView : NSView
@property(nonatomic) BOOL selectedLook;
@end

@implementation EPGridItemView

- (BOOL)isFlipped { return YES; }

- (void)drawRect:(NSRect)dirty {
    if (!_selectedLook) return;
    NSColor* fill = self.window.isKeyWindow ? [NSColor.controlAccentColor colorWithAlphaComponent:0.28]
                                            : [NSColor.unemphasizedSelectedContentBackgroundColor colorWithAlphaComponent:0.9];
    [fill setFill];
    [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 1, 1) xRadius:6 yRadius:6] fill];
}

@end

@implementation EPGridItem {
    NSArray<NSLayoutConstraint*>* _layout;
}

- (void)loadView {
    EPGridItemView* root = [[EPGridItemView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)];
    NSImageView* icon = [[NSImageView alloc] init];
    icon.translatesAutoresizingMaskIntoConstraints = NO;
    icon.imageScaling = NSImageScaleProportionallyUpOrDown;
    NSTextField* text = [NSTextField labelWithString:@""];
    text.translatesAutoresizingMaskIntoConstraints = NO;
    text.font = [NSFont systemFontOfSize:12];
    _dots = [[EPTagDotsView alloc] init];
    _dots.translatesAutoresizingMaskIntoConstraints = NO;
    _dots.hidden = YES;
    [root addSubview:icon];
    [root addSubview:text];
    [root addSubview:_dots];
    self.view = root;
    self.imageView = icon;
    self.textField = text;
    _mode = ViewMode::LargeIcons;
    [self applyLayout];
}

- (void)setMode:(ViewMode)mode {
    if (_mode == mode && _layout) return;
    _mode = mode;
    [self applyLayout];
}

- (void)applyLayout {
    if (!self.isViewLoaded) return;
    if (_layout) [NSLayoutConstraint deactivateConstraints:_layout];
    NSView* root = self.view;
    NSImageView* icon = self.imageView;
    NSTextField* text = self.textField;
    if (_mode == ViewMode::LargeIcons) {
        // Icon to ở trên, tên (tối đa 2 dòng) căn giữa ở dưới.
        text.alignment = NSTextAlignmentCenter;
        text.maximumNumberOfLines = 2;
        text.lineBreakMode = NSLineBreakByTruncatingMiddle;
        text.cell.wraps = YES;
        _layout = @[
            [icon.topAnchor constraintEqualToAnchor:root.topAnchor constant:6],
            [icon.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
            [icon.widthAnchor constraintEqualToConstant:64],
            [icon.heightAnchor constraintEqualToConstant:64],
            [text.topAnchor constraintEqualToAnchor:icon.bottomAnchor constant:4],
            [text.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:4],
            [text.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-4],
            [_dots.topAnchor constraintEqualToAnchor:text.bottomAnchor constant:2],
            [_dots.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
            [_dots.heightAnchor constraintEqualToConstant:10],
        ];
    } else {
        // Biểu tượng nhỏ / Danh sách: icon 16 + tên một dòng.
        text.alignment = NSTextAlignmentNatural;
        text.maximumNumberOfLines = 1;
        text.cell.wraps = NO;
        text.lineBreakMode = NSLineBreakByTruncatingMiddle;
        _layout = @[
            [icon.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:4],
            [icon.centerYAnchor constraintEqualToAnchor:root.centerYAnchor],
            [icon.widthAnchor constraintEqualToConstant:16],
            [icon.heightAnchor constraintEqualToConstant:16],
            [text.leadingAnchor constraintEqualToAnchor:icon.trailingAnchor constant:5],
            [text.centerYAnchor constraintEqualToAnchor:root.centerYAnchor],
            [_dots.leadingAnchor constraintEqualToAnchor:text.trailingAnchor constant:4],
            [_dots.trailingAnchor constraintLessThanOrEqualToAnchor:root.trailingAnchor constant:-4],
            [_dots.centerYAnchor constraintEqualToAnchor:root.centerYAnchor],
            [_dots.heightAnchor constraintEqualToConstant:10],
        ];
        [text setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                       forOrientation:NSLayoutConstraintOrientationHorizontal];
    }
    [NSLayoutConstraint activateConstraints:_layout];
}

- (void)setSelected:(BOOL)selected {
    [super setSelected:selected];
    ((EPGridItemView*)self.view).selectedLook = selected;
    [self.view setNeedsDisplay:YES];
}

@end
