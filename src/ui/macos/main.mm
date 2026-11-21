// Điểm vào ứng dụng macOS. Không dùng nib: menu và cửa sổ dựng bằng code (AppDelegate, WindowController).
// Xem docs/ARCHITECTURE.md §12 (thứ tự khởi động) và GUIDE/compatibility/MACOS.md.
#import <AppKit/AppKit.h>

#import "AppDelegate.h"

int main(int argc, const char* argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        static EPAppDelegate* delegate = [[EPAppDelegate alloc] init];   // NSApp.delegate là tham chiếu yếu
        app.delegate = delegate;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app run];
    }
    return 0;
}
