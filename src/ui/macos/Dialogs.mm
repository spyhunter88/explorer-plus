#import "Dialogs.h"

#include "AppModel.h"
#include "Format.h"

namespace {

NSAlert* MakeAlert(NSString* title, NSString* text, NSAlertStyle style) {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = title ? title : @"";
    alert.informativeText = text ? text : @"";
    alert.alertStyle = style;
    return alert;
}

// Sheet nếu cửa sổ đang hiện và chưa có sheet khác; ngược lại hộp thoại modal của app.
void Present(NSAlert* alert, NSWindow* window, void (^done)(NSModalResponse)) {
    if (window && window.visible && !window.attachedSheet) {
        [alert beginSheetModalForWindow:window completionHandler:done];
    } else {
        done([alert runModal]);
    }
}

NSString* Describe(const Path& path) {
    auto st = AppModel::Get().fs.Stat(path);
    if (!st) return @"";
    if (st->flags & EntryFlag_Directory) return [NSString stringWithFormat:@"Folder · modified %@", FormatTime(st->modifiedTime)];
    return [NSString stringWithFormat:@"%@ · modified %@", FormatSize(st->size), FormatTime(st->modifiedTime)];
}

} // namespace

bool EPConfirm(NSWindow*, NSString* title, NSString* text, NSString* okText, bool destructive) {
    NSAlert* alert = MakeAlert(title, text, destructive ? NSAlertStyleCritical : NSAlertStyleWarning);
    NSButton* ok = [alert addButtonWithTitle:okText];
    if (destructive) ok.hasDestructiveAction = YES;
    [alert addButtonWithTitle:@"Cancel"];
    return [alert runModal] == NSAlertFirstButtonReturn;
}

void EPShowError(NSWindow* window, NSString* title, NSString* text) {
    NSAlert* alert = MakeAlert(title, text, NSAlertStyleWarning);
    [alert addButtonWithTitle:@"OK"];
    Present(alert, window, ^(NSModalResponse) {
    });
}

NSString* EPPrompt(NSWindow*, NSString* title, NSString* label, NSString* initial, NSString* okText) {
    NSAlert* alert = MakeAlert(title, label, NSAlertStyleInformational);
    [alert addButtonWithTitle:okText];
    [alert addButtonWithTitle:@"Cancel"];
    NSTextField* field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)];
    field.stringValue = initial ? initial : @"";
    alert.accessoryView = field;
    alert.window.initialFirstResponder = field;
    if ([alert runModal] != NSAlertFirstButtonReturn) return nil;
    NSString* text = [field.stringValue stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    return text.length ? text : nil;
}

void EPAskConflict(NSWindow* window, const ConflictRequest& r, JobType type, std::function<void(ConflictDecision)> done) {
    __block std::function<void(ConflictDecision)> reply = std::move(done);

    // Ổ không có Thùng rác: một câu hỏi cho mọi mục cùng lý do (JobQueue gom lại).
    if (type == JobType::Trash && r.error.code == FsErrorCode::NotSupported) {
        NSString* why = r.error.nativeMessage.empty() ? @"This volume has no Trash" : NS(r.error.nativeMessage);
        NSString* what = r.itemCount > 1 ? [NSString stringWithFormat:@"%zu items (“%@” and others)", r.itemCount,
                                                                      TabTitle(r.source)]
                                         : [NSString stringWithFormat:@"“%@”", TabTitle(r.source)];
        NSAlert* alert = MakeAlert(why, [NSString stringWithFormat:@"Permanently delete %@? This cannot be undone.", what],
                                   NSAlertStyleCritical);
        [alert addButtonWithTitle:@"Delete Permanently"].hasDestructiveAction = YES;
        [alert addButtonWithTitle:@"Skip"];
        [alert addButtonWithTitle:@"Stop"];
        Present(alert, window, ^(NSModalResponse resp) {
            ConflictDecision d;
            d.action = resp == NSAlertFirstButtonReturn    ? ConflictAction::Overwrite
                       : resp == NSAlertSecondButtonReturn ? ConflictAction::Skip
                                                           : ConflictAction::CancelJob;
            reply(d);
        });
        return;
    }

    NSAlert* alert = nil;
    const bool nameConflict = r.IsNameConflict();
    if (nameConflict) {
        auto src = AppModel::Get().fs.Stat(r.source);
        auto dst = AppModel::Get().fs.Stat(r.target);
        const bool bothDirs = src && dst && (src->flags & EntryFlag_Directory) && (dst->flags & EntryFlag_Directory);
        NSString* text = [NSString stringWithFormat:@"Item you're %@:\n  %@\nItem already there:\n  %@",
                                                    type == JobType::Move ? @"moving" : @"copying",
                                                    Describe(r.source), Describe(r.target)];
        alert = MakeAlert([NSString stringWithFormat:@"An item named “%@” already exists in “%@”.", TabTitle(r.target),
                                                     r.target.Parent() ? TabTitle(*r.target.Parent()) : @""],
                          text, NSAlertStyleWarning);
        [alert addButtonWithTitle:bothDirs ? @"Merge" : @"Replace"];
        [alert addButtonWithTitle:@"Keep Both"];
        [alert addButtonWithTitle:@"Skip"];
        [alert addButtonWithTitle:@"Stop"];
    } else {
        NSString* text = [NSString stringWithFormat:@"Source: %@", DisplayPath(r.source)];
        if (!r.target.Empty() && !(r.target == r.source))
            text = [text stringByAppendingFormat:@"\nDestination: %@", DisplayPath(r.target)];
        alert = MakeAlert(ErrorText(r.error), text, NSAlertStyleWarning);
        [alert addButtonWithTitle:@"Try Again"];
        [alert addButtonWithTitle:@"Skip"];
        [alert addButtonWithTitle:@"Stop"];
    }
    alert.showsSuppressionButton = YES;
    alert.suppressionButton.title = nameConflict ? @"Apply to all remaining conflicts" : @"Do this for all remaining errors";
    Present(alert, window, ^(NSModalResponse resp) {
        ConflictDecision d;
        d.applyToAll = alert.suppressionButton.state == NSControlStateValueOn;
        const NSInteger i = resp - NSAlertFirstButtonReturn;
        if (nameConflict) {
            d.action = i == 0 ? ConflictAction::Overwrite
                       : i == 1 ? ConflictAction::Rename
                       : i == 2 ? ConflictAction::Skip
                                : ConflictAction::CancelJob;
        } else {
            d.action = i == 0 ? ConflictAction::Retry : i == 1 ? ConflictAction::Skip : ConflictAction::CancelJob;
        }
        reply(d);
    });
}
