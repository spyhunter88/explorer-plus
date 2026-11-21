#import "BreadcrumbView.h"
#include <algorithm>
#include <cmath>
#include <vector>

@implementation EPCrumb
@end

namespace {
constexpr CGFloat kPad = 8, kChevW = 16, kOverflowW = 26, kSegPad = 6, kIconW = 20, kMinSeg = 24;
enum class Part { None, Segment, Chevron, Overflow };
struct Hit {
    Part part = Part::None;
    NSInteger index = -1;
    bool operator==(const Hit& o) const { return part == o.part && index == o.index; }
};
struct Slot {
    NSInteger index;
    NSRect seg;
    NSRect chev;
};
} // namespace

@implementation EPBreadcrumbView {
    std::vector<Slot> _slots;
    NSRect _overflow;
    NSInteger _firstVisible;
    Hit _hover;
    Hit _pressed;
    NSInteger _openChevron;
    NSTrackingArea* _tracking;
}
- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _openChevron = -1;
        _overflow = NSZeroRect;
    }
    return self;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
- (NSSize)intrinsicContentSize { return NSMakeSize(NSViewNoIntrinsicMetric, 26); }
- (void)setCrumbs:(NSArray<EPCrumb*>*)crumbs {
    _crumbs = [crumbs copy];
    _hover = Hit{};
    [self layoutCrumbs];
    [self setNeedsDisplay:YES];
}
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self layoutCrumbs];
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
- (NSDictionary*)titleAttributes {
    NSMutableParagraphStyle* para = [[NSMutableParagraphStyle alloc] init];
    para.lineBreakMode = NSLineBreakByTruncatingTail;
    return @{
        NSFontAttributeName : [NSFont systemFontOfSize:12.5],
        NSForegroundColorAttributeName : NSColor.labelColor,
        NSParagraphStyleAttributeName : para,
    };
}
// Thiếu chỗ: các đoạn đầu gộp vào nút "…" (menu liệt kê các thư mục cha bị ẩn).
- (void)layoutCrumbs {
    _slots.clear();
    _overflow = NSZeroRect;
    _firstVisible = 0;
    const NSInteger n = static_cast<NSInteger>(_crumbs.count);
    if (n == 0) return;
    const CGFloat h = self.bounds.size.height;
    const CGFloat avail = self.bounds.size.width - 2 * kPad;
    NSDictionary* attrs = [self titleAttributes];
    std::vector<CGFloat> segW(n), chevW(n);
    CGFloat total = 0;
    for (NSInteger i = 0; i < n; ++i) {
        EPCrumb* c = _crumbs[i];
        segW[i] = std::ceil([c.title sizeWithAttributes:attrs].width) + 2 * kSegPad + (c.icon ? kIconW : 0);
        chevW[i] = c.hasChildren ? kChevW : 0;
        total += segW[i] + chevW[i];
    }
    NSInteger first = 0;
    while (first < n - 1 && total + (first > 0 ? kOverflowW : 0) > avail) {
        total -= segW[first] + chevW[first];
        ++first;
    }
    _firstVisible = first;
    CGFloat x = kPad;
    if (first > 0) {
        _overflow = NSMakeRect(x, 3, kOverflowW, h - 6);
        x += kOverflowW;
    }
    for (NSInteger i = first; i < n; ++i) {
        CGFloat w = segW[i];
        const CGFloat room = self.bounds.size.width - kPad - x - chevW[i];
        if (w > room) w = std::max<CGFloat>(kMinSeg, room);
        Slot s;
        s.index = i;
        s.seg = NSMakeRect(x, 3, w, h - 6);
        s.chev = NSMakeRect(x + w, 3, chevW[i], h - 6);
        _slots.push_back(s);
        x += w + chevW[i];
    }
}
- (void)drawRect:(NSRect)dirty {
    NSRect box = NSInsetRect(self.bounds, 0.5, 0.5);
    NSBezierPath* bg = [NSBezierPath bezierPathWithRoundedRect:box xRadius:6 yRadius:6];
    [[NSColor.labelColor colorWithAlphaComponent:0.06] setFill];
    [bg fill];
    [[NSColor.separatorColor colorWithAlphaComponent:0.5] setStroke];
    bg.lineWidth = 1;
    [bg stroke];
    NSDictionary* attrs = [self titleAttributes];
    const CGFloat h = self.bounds.size.height;
    auto highlight = [](NSRect r) {
        [[NSColor.labelColor colorWithAlphaComponent:0.10] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:r xRadius:4 yRadius:4] fill];
    };
    if (!NSIsEmptyRect(_overflow)) {
        if (_hover.part == Part::Overflow) highlight(_overflow);
        NSDictionary* dots = @{NSFontAttributeName : [NSFont systemFontOfSize:12.5],
                               NSForegroundColorAttributeName : NSColor.secondaryLabelColor};
        const NSSize sz = [@"…" sizeWithAttributes:dots];
        [@"…" drawAtPoint:NSMakePoint(NSMidX(_overflow) - sz.width / 2, (h - sz.height) / 2) withAttributes:dots];
    }
    for (const Slot& s : _slots) {
        EPCrumb* c = _crumbs[s.index];
        if (_hover.part == Part::Segment && _hover.index == s.index) highlight(s.seg);
        CGFloat textX = NSMinX(s.seg) + kSegPad;
        if (c.icon) {
            [c.icon drawInRect:NSMakeRect(textX, (h - 16) / 2, 16, 16)
                      fromRect:NSZeroRect
                     operation:NSCompositingOperationSourceOver
                      fraction:1
                respectFlipped:YES
                         hints:nil];
            textX += kIconW;
        }
        const CGFloat textH = [c.title sizeWithAttributes:attrs].height;
        [c.title drawInRect:NSMakeRect(textX, (h - textH) / 2, std::max<CGFloat>(0, NSMaxX(s.seg) - kSegPad - textX), textH)
             withAttributes:attrs];
        if (c.hasChildren) {
            const BOOL open = _openChevron == s.index;
            if (open || (_hover.part == Part::Chevron && _hover.index == s.index)) highlight(s.chev);
            const CGFloat cx = NSMidX(s.chev), cy = NSMidY(s.chev);
            NSBezierPath* arrow = [NSBezierPath bezierPath];
            if (open) {   // ˅ khi menu đang mở
                [arrow moveToPoint:NSMakePoint(cx - 3.5, cy - 1.5)];
                [arrow lineToPoint:NSMakePoint(cx, cy + 2)];
                [arrow lineToPoint:NSMakePoint(cx + 3.5, cy - 1.5)];
            } else {
                [arrow moveToPoint:NSMakePoint(cx - 1.5, cy - 3.5)];
                [arrow lineToPoint:NSMakePoint(cx + 1.5, cy)];
                [arrow lineToPoint:NSMakePoint(cx - 1.5, cy + 3.5)];
            }
            arrow.lineWidth = 1.3;
            arrow.lineCapStyle = NSLineCapStyleRound;
            arrow.lineJoinStyle = NSLineJoinStyleRound;
            [NSColor.secondaryLabelColor setStroke];
            [arrow stroke];
        }
    }
}
// --- Hit-test ---
- (Hit)hitAt:(NSPoint)p {
    Hit hit;
    if (!NSIsEmptyRect(_overflow) && NSPointInRect(p, _overflow)) {
        hit.part = Part::Overflow;
        return hit;
    }
    for (const Slot& s : _slots) {
        if (NSPointInRect(p, s.seg)) return Hit{Part::Segment, s.index};
        if (!NSIsEmptyRect(s.chev) && NSPointInRect(p, s.chev)) return Hit{Part::Chevron, s.index};
    }
    return hit;
}
- (void)mouseMoved:(NSEvent*)event {
    const Hit h = [self hitAt:[self convertPoint:event.locationInWindow fromView:nil]];
    if (!(h == _hover)) {
        _hover = h;
        [self setNeedsDisplay:YES];
    }
}
- (void)mouseExited:(NSEvent*)event {
    _hover = Hit{};
    [self setNeedsDisplay:YES];
}
- (void)popUp:(NSMenu*)menu below:(NSRect)r {
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(NSMinX(r), NSMaxY(r) + 2) inView:self];
}
- (void)mouseDown:(NSEvent*)event {
    const Hit h = [self hitAt:[self convertPoint:event.locationInWindow fromView:nil]];
    _pressed = h;
    if (h.part == Part::Chevron) {
        NSMenu* menu = self.childrenMenu ? self.childrenMenu(_crumbs[h.index]) : nil;
        if (!menu) return;
        _openChevron = h.index;
        [self display];
        for (const Slot& s : _slots)
            if (s.index == h.index) [self popUp:menu below:s.chev];
        _openChevron = -1;
        _pressed = Hit{};
        _hover = Hit{};
        [self setNeedsDisplay:YES];
    } else if (h.part == Part::Overflow) {
        NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
        for (NSInteger i = _firstVisible - 1; i >= 0; --i) {   // gần nhất trước
            NSMenuItem* mi = [menu addItemWithTitle:_crumbs[i].title action:@selector(overflowPick:) keyEquivalent:@""];
            mi.target = self;
            mi.tag = i;
            mi.image = _crumbs[i].icon;
        }
        [self popUp:menu below:_overflow];
        _pressed = Hit{};
        _hover = Hit{};
        [self setNeedsDisplay:YES];
    }
}
- (void)overflowPick:(NSMenuItem*)item {
    if (self.onNavigate && item.tag >= 0 && item.tag < static_cast<NSInteger>(_crumbs.count)) self.onNavigate(_crumbs[item.tag]);
}
- (void)mouseUp:(NSEvent*)event {
    const Hit h = [self hitAt:[self convertPoint:event.locationInWindow fromView:nil]];
    const Hit pressed = _pressed;
    _pressed = Hit{};
    if (!(h == pressed)) return;
    if (h.part == Part::Segment) {
        if (h.index == static_cast<NSInteger>(_crumbs.count) - 1) {
            if (self.onEdit) self.onEdit();
        } else if (self.onNavigate) {
            self.onNavigate(_crumbs[h.index]);
        }
    } else if (h.part == Part::None) {
        if (self.onEdit) self.onEdit();
    }
}
- (NSMenu*)menuForEvent:(NSEvent*)event {
    const Hit h = [self hitAt:[self convertPoint:event.locationInWindow fromView:nil]];
    EPCrumb* crumb = (h.part == Part::Segment || h.part == Part::Chevron) ? _crumbs[h.index] : nil;
    return self.contextMenu ? self.contextMenu(crumb, event) : nil;
}
@end
