// Thanh địa chỉ dạng breadcrumb như Explorer: mỗi đoạn là một nút, mũi tên › sau mỗi đoạn mở danh sách thư mục con.
#import <Cocoa/Cocoa.h>

@interface EPCrumb : NSObject
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* path;        // đường dẫn tới đoạn này
@property(nonatomic, strong) NSImage* icon;       // tuỳ chọn
@property(nonatomic) BOOL hasChildren;            // NO: không vẽ mũi tên (thư mục ảo)
@end

@interface EPBreadcrumbView : NSView
@property(nonatomic, copy) NSArray<EPCrumb*>* crumbs;
@property(nonatomic, copy) void (^onNavigate)(EPCrumb* crumb);          // bấm một đoạn (không phải đoạn cuối)
@property(nonatomic, copy) void (^onEdit)(void);                        // bấm đoạn cuối hoặc vùng trống
@property(nonatomic, copy) NSMenu* (^childrenMenu)(EPCrumb* crumb);     // menu thả xuống của mũi tên ›
@property(nonatomic, copy) NSMenu* (^contextMenu)(EPCrumb* crumb, NSEvent* event);   // chuột phải; crumb có thể nil
@end
