#import "TabBarView.h"

#include <algorithm>
#include <cmath>
#include <vector>

NSPasteboardType const EPTabPasteboardType = @"com.explorerplus.tab";

@implementation EPTabItem
@end

namespace {

constexpr CGFloat kMinTab = 96, kMaxTab = 220, kPlusW = 30, kListW = 40, kPad = 6, kCloseSize = 14;

struct TabRect {
    NSUInteger index;   // vị trí trong items
    NSRect     rect;
    NSRect     close;
};

} // namespace

@implementation EPTabBarView {
    std::vector<TabRect> _rects;
    NSRect _plus;
    NSRect _list;
    NSInteger _hover;        // index trong items, -1: không có
    BOOL _hoverClose;
    NSInteger _pressed;      // tab vừa nhấn (có thể bắt đầu kéo)
    BOOL _pressedClose;
    NSPoint _pressPoint;
    NSInteger _dropSlot;     // -1: không có
    NSInteger _dropTab;      // tab đang được thả file lên, -1: không có
    NSTrackingArea* _tracking;
    uint64_t _draggingTab;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _hover = _pressed = _dropSlot = _dropTab = -1;
        [self registerForDraggedTypes:@[ EPTabPasteboardType, NSPasteboardTypeFileURL ]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (NSSize)intrinsicContentSize { return NSMakeSize(NSViewNoIntrinsicMetric, 34); }

- (void)setItems:(NSArray<EPTabItem*>*)items {
    _items = [items copy];
    [self layoutTabs];
    [self setNeedsDisplay:YES];
}

- (void)setPaneActive:(BOOL)paneActive {
    if (_paneActive == paneActive) return;
    _paneActive = paneActive;
    [self setNeedsDisplay:YES];
}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self layoutTabs];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:self.bounds
                                             options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                                     NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
                                               owner:self
                                            userInfo:nil];
    [self addTrackingArea:_tracking];
}

// Thiếu chỗ: chỉ vẽ một đoạn liên tiếp các tab, luôn gồm tab đang mở; mọi tab có trong menu "▾ N".
- (void)layoutTabs {
    _rects.clear();
    const NSUInteger n = _items.count;
    const CGFloat h = self.bounds.size.height;
    const CGFloat right = self.bounds.size.width - (n > 1 ? kListW : 0) - kPad;
    const CGFloat avail = std::max<CGFloat>(0, right - kPad - kPlusW - 4);
    CGFloat w = n ? std::clamp(avail / n, kMinTab, kMaxTab) : kMaxTab;
    const NSUInteger fit = std::max<NSUInteger>(1, static_cast<NSUInteger>(avail / w));
    NSUInteger first = 0;
    if (n > fit) {
        NSUInteger active = 0;
        for (NSUInteger i = 0; i < n; ++i)
            if (_items[i].active) active = i;
        first = active >= fit ? active - fit + 1 : 0;
        w = std::max<CGFloat>(kMinTab, avail / fit);
    }
    CGFloat x = kPad;
    for (NSUInteger i = first; i < n && i < first + fit; ++i) {
        TabRect t;
        t.index = i;
        t.rect = NSMakeRect(x, 4, w - 3, h - 8);
        t.close = NSMakeRect(NSMaxX(t.rect) - kCloseSize - 7, (h - kCloseSize) / 2 + 1.5, kCloseSize, kCloseSize);
        _rects.push_back(t);
        x += w;
    }
    _plus = NSMakeRect(x + 2, (h - 24) / 2, 26, 24);
    _list = n > 1 ? NSMakeRect(self.bounds.size.width - kListW - 2, (h - 22) / 2 + 1.5, kListW, 22) : NSZeroRect;
}

- (void)drawRect:(NSRect)dirty {
    const CGFloat h = self.bounds.size.height;
    [[NSColor.separatorColor colorWithAlphaComponent:0.6] setFill];
    NSRectFill(NSMakeRect(0, h - 1, self.bounds.size.width, 1));

    NSDictionary* titleAttrs = nil;
    NSMutableParagraphStyle* para = [[NSMutableParagraphStyle alloc] init];
    para.lineBreakMode = NSLineBreakByTruncatingTail;

    for (const TabRect& t : _rects) {
        EPTabItem* item = _items[t.index];
        const BOOL hover = _hover == static_cast<NSInteger>(t.index) || _dropTab == static_cast<NSInteger>(t.index);
        NSBezierPath* shape = [NSBezierPath bezierPathWithRoundedRect:t.rect xRadius:7 yRadius:7];
        if (item.active) {
            [[NSColor.labelColor colorWithAlphaComponent:_paneActive ? 0.12 : 0.08] setFill];
            [shape fill];
            if (_paneActive) {
                [NSColor.controlAccentColor setFill];
                [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(NSMinX(t.rect) + 10, NSMaxY(t.rect) - 2, NSWidth(t.rect) - 20, 2)
                                                 xRadius:1 yRadius:1] fill];
            }
        } else if (hover) {
            [[NSColor.labelColor colorWithAlphaComponent:0.07] setFill];
            [shape fill];
        }
        CGFloat textLeft = NSMinX(t.rect) + 9;
        if (item.icon) {
            [item.icon drawInRect:NSMakeRect(textLeft, (h - 16) / 2 + 1.5, 16, 16)
                         fromRect:NSZeroRect
                        operation:NSCompositingOperationSourceOver
                         fraction:item.active ? 1.0 : 0.85
                   respectFlipped:YES
                            hints:nil];
            textLeft += 21;
        }
        const BOOL showClose = item.active || hover;
        const CGFloat textRight = showClose ? NSMinX(t.close) - 3 : NSMaxX(t.rect) - 8;
        titleAttrs = @{
            NSFontAttributeName : [NSFont systemFontOfSize:12 weight:item.active ? NSFontWeightMedium : NSFontWeightRegular],
            NSForegroundColorAttributeName : item.active ? NSColor.labelColor : NSColor.secondaryLabelColor,
            NSParagraphStyleAttributeName : para,
        };
        NSString* title = item.loading ? [item.title stringByAppendingString:@" …"] : item.title;
        [title drawInRect:NSMakeRect(textLeft, (h - 16) / 2 + 1, std::max<CGFloat>(0, textRight - textLeft), 17)
           withAttributes:titleAttrs];
        if (showClose) {
            if (_hover == static_cast<NSInteger>(t.index) && _hoverClose) {
                [[NSColor.labelColor colorWithAlphaComponent:0.12] setFill];
                [[NSBezierPath bezierPathWithRoundedRect:NSInsetRect(t.close, -2, -2) xRadius:4 yRadius:4] fill];
            }
            NSBezierPath* x = [NSBezierPath bezierPath];
            const NSRect c = NSInsetRect(t.close, 3.5, 3.5);
            [x moveToPoint:NSMakePoint(NSMinX(c), NSMinY(c))];
            [x lineToPoint:NSMakePoint(NSMaxX(c), NSMaxY(c))];
            [x moveToPoint:NSMakePoint(NSMaxX(c), NSMinY(c))];
            [x lineToPoint:NSMakePoint(NSMinX(c), NSMaxY(c))];
            x.lineWidth = 1.3;
            [NSColor.secondaryLabelColor setStroke];
            [x stroke];
        }
    }

    // [+]
    {
        const NSPoint c = NSMakePoint(NSMidX(_plus), NSMidY(_plus));
        NSBezierPath* plus = [NSBezierPath bezierPath];
        [plus moveToPoint:NSMakePoint(c.x - 5, c.y)];
        [plus lineToPoint:NSMakePoint(c.x + 5, c.y)];
        [plus moveToPoint:NSMakePoint(c.x, c.y - 5)];
        [plus lineToPoint:NSMakePoint(c.x, c.y + 5)];
        plus.lineWidth = 1.4;
        plus.lineCapStyle = NSLineCapStyleRound;
        [NSColor.secondaryLabelColor setStroke];
        [plus stroke];
    }
    // [▾ N]
    if (!NSIsEmptyRect(_list)) {
        NSString* label = [NSString stringWithFormat:@"▾ %lu", (unsigned long)_items.count];
        [label drawInRect:NSOffsetRect(_list, 6, 2)
           withAttributes:@{
               NSFontAttributeName : [NSFont systemFontOfSize:11],
               NSForegroundColorAttributeName : NSColor.secondaryLabelColor
           }];
    }
    // Vạch nơi sẽ thả tab.
    if (_dropSlot >= 0) {
        CGFloat x = kPad;
        for (const TabRect& t : _rects) {
            if (static_cast<NSInteger>(t.index) == _dropSlot) {
                x = NSMinX(t.rect) - 1;
                break;
            }
            x = NSMaxX(t.rect) + 1;
        }
        [NSColor.controlAccentColor setFill];
        NSRectFill(NSMakeRect(x - 1, 4, 2, h - 8));
    }
}

// --- Hit-test ---

- (NSInteger)tabAt:(NSPoint)p close:(BOOL*)onClose {
    for (const TabRect& t : _rects) {
        if (!NSPointInRect(p, t.rect)) continue;
        if (onClose) *onClose = NSPointInRect(p, NSInsetRect(t.close, -3, -3));
        return static_cast<NSInteger>(t.index);
    }
    if (onClose) *onClose = NO;
    return -1;
}

- (NSUInteger)slotAt:(NSPoint)p {
    for (const TabRect& t : _rects)
        if (p.x < NSMidX(t.rect)) return t.index;
    return _rects.empty() ? 0 : _rects.back().index + 1;
}

- (void)mouseMoved:(NSEvent*)event {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    BOOL onClose = NO;
    const NSInteger tab = [self tabAt:p close:&onClose];
    if (tab != _hover || onClose != _hoverClose) {
        _hover = tab;
        _hoverClose = onClose;
        self.toolTip = tab >= 0 ? _items[tab].toolTip : nil;
        [self setNeedsDisplay:YES];
    }
}

- (void)mouseExited:(NSEvent*)event {
    _hover = -1;
    _hoverClose = NO;
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent*)event {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    _pressPoint = p;
    _pressed = -1;
    if (NSPointInRect(p, _plus)) {
        [self.delegate tabBarNewTab:self];
        return;
    }
    if (NSPointInRect(p, _list)) {
        NSMenu* menu = [self.delegate tabBarListMenu:self];
        if (menu) [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(NSMinX(_list), NSMaxY(_list)) inView:self];
        return;
    }
    BOOL onClose = NO;
    const NSInteger tab = [self tabAt:p close:&onClose];
    if (tab < 0) {
        if (event.clickCount == 2) [self.delegate tabBarNewTab:self];
        return;
    }
    _pressed = tab;
    _pressedClose = onClose;
    if (!onClose) [self.delegate tabBar:self selectTab:_items[tab].tabId];
}

- (void)mouseDragged:(NSEvent*)event {
    if (_pressed < 0 || _pressedClose || _pressed >= static_cast<NSInteger>(_items.count)) return;
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (std::hypot(p.x - _pressPoint.x, p.y - _pressPoint.y) < 5) return;
    const uint64_t tabId = _items[_pressed].tabId;
    NSString* token = [self.delegate tabBar:self dragTokenForTab:tabId];
    if (!token) return;
    _pressed = -1;
    _draggingTab = tabId;

    NSPasteboardItem* pb = [[NSPasteboardItem alloc] init];
    [pb setString:token forType:EPTabPasteboardType];
    NSDraggingItem* item = [[NSDraggingItem alloc] initWithPasteboardWriter:pb];
    NSRect frame = NSZeroRect;
    for (const TabRect& t : _rects)
        if (_items[t.index].tabId == tabId) frame = t.rect;
    NSBitmapImageRep* rep = [self bitmapImageRepForCachingDisplayInRect:frame];
    [self cacheDisplayInRect:frame toBitmapImageRep:rep];
    NSImage* image = [[NSImage alloc] initWithSize:frame.size];
    [image addRepresentation:rep];
    [item setDraggingFrame:frame contents:image];
    [self beginDraggingSessionWithItems:@[ item ] event:event source:self];
}

- (void)mouseUp:(NSEvent*)event {
    const NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (_pressed >= 0 && _pressedClose) {
        BOOL onClose = NO;
        if ([self tabAt:p close:&onClose] == _pressed && onClose) [self.delegate tabBar:self closeTab:_items[_pressed].tabId];
    }
    _pressed = -1;
}

- (void)otherMouseUp:(NSEvent*)event {
    if (event.buttonNumber != 2) return;
    const NSInteger tab = [self tabAt:[self convertPoint:event.locationInWindow fromView:nil] close:nullptr];
    if (tab >= 0) [self.delegate tabBar:self closeTab:_items[tab].tabId];
}

- (NSMenu*)menuForEvent:(NSEvent*)event {
    const NSInteger tab = [self tabAt:[self convertPoint:event.locationInWindow fromView:nil] close:nullptr];
    if (tab < 0) return nil;
    return [self.delegate tabBar:self menuForTab:_items[tab].tabId];
}

// --- NSDraggingSource ---

- (NSDragOperation)draggingSession:(NSDraggingSession*)session
    sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    return context == NSDraggingContextWithinApplication ? NSDragOperationMove : NSDragOperationNone;
}

- (void)draggingSession:(NSDraggingSession*)session endedAtPoint:(NSPoint)screenPoint operation:(NSDragOperation)operation {
    const uint64_t tabId = _draggingTab;
    _draggingTab = 0;
    if (operation == NSDragOperationNone && tabId) [self.delegate tabBar:self tabDraggedOut:tabId toScreenPoint:screenPoint];
}

// --- NSDraggingDestination ---

- (NSDragOperation)updateDrag:(id<NSDraggingInfo>)info {
    const NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    NSPasteboard* pb = info.draggingPasteboard;
    if ([pb.types containsObject:EPTabPasteboardType]) {
        const NSInteger slot = static_cast<NSInteger>([self slotAt:p]);
        if (slot != _dropSlot) {
            _dropSlot = slot;
            [self setNeedsDisplay:YES];
        }
        return NSDragOperationMove;
    }
    const NSInteger tab = [self tabAt:p close:nullptr];
    if (tab != _dropTab) {
        _dropTab = tab;
        [self setNeedsDisplay:YES];
    }
    if (tab < 0) return NSDragOperationNone;
    return [self.delegate tabBar:self validateFiles:info onTab:_items[tab].tabId];
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info { return [self updateDrag:info]; }
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return [self updateDrag:info]; }

- (void)draggingExited:(id<NSDraggingInfo>)info {
    _dropSlot = _dropTab = -1;
    [self setNeedsDisplay:YES];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    const NSPoint p = [self convertPoint:info.draggingLocation fromView:nil];
    NSPasteboard* pb = info.draggingPasteboard;
    BOOL ok = NO;
    if (NSString* token = [pb stringForType:EPTabPasteboardType]) {
        ok = [self.delegate tabBar:self acceptTabToken:token atSlot:[self slotAt:p]];
    } else {
        const NSInteger tab = [self tabAt:p close:nullptr];
        if (tab >= 0) ok = [self.delegate tabBar:self acceptFiles:info onTab:_items[tab].tabId];
    }
    _dropSlot = _dropTab = -1;
    [self setNeedsDisplay:YES];
    return ok;
}

@end
