#import "JobsView.h"

#include "Format.h"

@interface EPJobRow : NSView
@property(nonatomic) JobId jobId;
@property(nonatomic, strong) NSTextField* title;
@property(nonatomic, strong) NSTextField* detail;
@property(nonatomic, strong) NSProgressIndicator* bar;
@property(nonatomic, strong) NSButton* pause;
@property(nonatomic, strong) NSButton* cancel;
@end

@implementation EPJobRow
@end

@implementation EPJobsView {
    NSStackView* _stack;
    NSMutableDictionary<NSNumber*, EPJobRow*>* _rows;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _rows = [NSMutableDictionary dictionary];
        _stack = [[NSStackView alloc] init];
        _stack.orientation = NSUserInterfaceLayoutOrientationVertical;
        _stack.alignment = NSLayoutAttributeLeading;
        _stack.spacing = 4;
        _stack.edgeInsets = NSEdgeInsetsMake(6, 10, 6, 10);
        _stack.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:_stack];
        [NSLayoutConstraint activateConstraints:@[
            [_stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
            [_stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
            [_stack.topAnchor constraintEqualToAnchor:self.topAnchor],
            [_stack.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
        ]];
        self.wantsLayer = YES;
    }
    return self;
}

- (void)drawRect:(NSRect)dirty {
    [NSColor.windowBackgroundColor setFill];
    NSRectFill(self.bounds);
    [NSColor.separatorColor setFill];
    NSRectFill(NSMakeRect(0, NSMaxY(self.bounds) - 1, self.bounds.size.width, 1));
}

- (EPJobRow*)makeRow:(JobId)jobId {
    EPJobRow* row = [[EPJobRow alloc] init];
    row.jobId = jobId;
    row.translatesAutoresizingMaskIntoConstraints = NO;
    row.title = [NSTextField labelWithString:@""];
    row.title.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    row.title.lineBreakMode = NSLineBreakByTruncatingMiddle;
    row.detail = [NSTextField labelWithString:@""];
    row.detail.font = [NSFont systemFontOfSize:11];
    row.detail.textColor = NSColor.secondaryLabelColor;
    row.detail.lineBreakMode = NSLineBreakByTruncatingMiddle;
    row.bar = [[NSProgressIndicator alloc] init];
    row.bar.style = NSProgressIndicatorStyleBar;
    row.bar.minValue = 0;
    row.bar.maxValue = 1;
    row.bar.translatesAutoresizingMaskIntoConstraints = NO;
    row.pause = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"pause.fill" accessibilityDescription:@"Pause"]
                                   target:self
                                   action:@selector(pauseClicked:)];
    row.pause.bordered = NO;
    row.cancel = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"xmark.circle.fill" accessibilityDescription:@"Cancel"]
                                    target:self
                                    action:@selector(cancelClicked:)];
    row.cancel.bordered = NO;
    row.pause.tag = row.cancel.tag = static_cast<NSInteger>(jobId);

    NSStackView* text = [NSStackView stackViewWithViews:@[ row.title, row.detail ]];
    text.orientation = NSUserInterfaceLayoutOrientationVertical;
    text.alignment = NSLayoutAttributeLeading;
    text.spacing = 1;
    [text setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView* line = [NSStackView stackViewWithViews:@[ text, row.bar, row.pause, row.cancel ]];
    line.translatesAutoresizingMaskIntoConstraints = NO;
    line.spacing = 8;
    [row addSubview:line];
    [NSLayoutConstraint activateConstraints:@[
        [line.leadingAnchor constraintEqualToAnchor:row.leadingAnchor],
        [line.trailingAnchor constraintEqualToAnchor:row.trailingAnchor],
        [line.topAnchor constraintEqualToAnchor:row.topAnchor],
        [line.bottomAnchor constraintEqualToAnchor:row.bottomAnchor],
        [row.bar.widthAnchor constraintEqualToConstant:180],
    ]];
    return row;
}

- (void)update:(const std::vector<JobProgress>&)jobs titles:(const std::map<JobId, NSString*>&)titles {
    NSMutableSet<NSNumber*>* seen = [NSMutableSet set];
    for (const JobProgress& j : jobs) {
        NSNumber* key = @(j.id);
        [seen addObject:key];
        EPJobRow* row = _rows[key];
        if (!row) {
            row = [self makeRow:j.id];
            _rows[key] = row;
            [_stack addArrangedSubview:row];
            [row.widthAnchor constraintEqualToAnchor:_stack.widthAnchor constant:-20].active = YES;
        }
        auto it = titles.find(j.id);
        row.title.stringValue = it != titles.end() && it->second ? it->second : JobSummary(j);
        row.detail.stringValue = JobSummary(j);
        const bool finished = IsFinished(j.state);
        const bool scanning = j.state == JobState::Scanning || j.state == JobState::Queued;
        row.bar.hidden = finished;
        row.bar.indeterminate = scanning || (j.bytesTotal == 0 && j.filesTotal == 0);
        if (row.bar.indeterminate) [row.bar startAnimation:nil];
        else {
            [row.bar stopAnimation:nil];
            row.bar.doubleValue = j.bytesTotal > 0 ? static_cast<double>(j.bytesDone) / static_cast<double>(j.bytesTotal)
                                                   : (j.filesTotal ? static_cast<double>(j.filesDone) / j.filesTotal : 0);
        }
        row.pause.hidden = finished;
        row.cancel.hidden = finished;
        const bool paused = j.state == JobState::Paused;
        row.pause.image = [NSImage imageWithSystemSymbolName:paused ? @"play.fill" : @"pause.fill"
                                    accessibilityDescription:paused ? @"Resume" : @"Pause"];
        row.pause.toolTip = paused ? @"Resume" : @"Pause";
        row.pause.state = paused ? NSControlStateValueOn : NSControlStateValueOff;
        row.detail.textColor = j.state == JobState::Failed ? NSColor.systemRedColor : NSColor.secondaryLabelColor;
    }
    for (NSNumber* key in _rows.allKeys) {
        if ([seen containsObject:key]) continue;
        [_rows[key] removeFromSuperview];
        [_rows removeObjectForKey:key];
    }
    [self setNeedsDisplay:YES];
}

- (void)pauseClicked:(NSButton*)sender {
    if (_onPause) _onPause(static_cast<JobId>(sender.tag), sender.state != NSControlStateValueOn);
}

- (void)cancelClicked:(NSButton*)sender {
    if (_onCancel) _onCancel(static_cast<JobId>(sender.tag));
}

@end
