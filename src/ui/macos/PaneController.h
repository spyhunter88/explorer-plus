#pragma once
// Một panel: thanh tab, hàng điều hướng ([‹][›][↑] ô địa chỉ [⟳] [ô tìm kiếm]), banner lỗi, danh sách file (bảng ở chế độ
// Chi tiết, lưới ở ba chế độ còn lại), thanh trạng thái. Hiển thị tab đang mở của PaneSide `side`.
// Trạng thái nằm ở Core (TabManager); refresh đọc TabState và chỉ nạp lại danh sách khi view đổi.
#import <AppKit/AppKit.h>

#include "TabManager.h"

@class EPWindowController;

@interface EPPaneController : NSViewController
- (instancetype)initWithOwner:(EPWindowController*)owner side:(PaneSide)side;
@property(nonatomic, readonly) PaneSide side;

- (void)refresh;              // sau mỗi thay đổi của Core (MacAppHost::RequestRender)
- (void)reloadLayout;         // kiểu xem / cột / ẩn đuôi đổi
- (void)focusList;            // đưa bàn phím vào danh sách
- (void)scrollToRow:(size_t)row;
- (void)beginRename;          // F2: sửa tên tại chỗ (Chi tiết) hoặc hộp thoại (lưới)
- (void)beginNewFolder;
- (void)beginEditPath;        // Cmd+L / F4: ô địa chỉ thành ô nhập
- (NSRect)screenRectForRow:(size_t)row;   // cho Quick Look (hiệu ứng phóng ra từ icon)
- (NSImage*)iconForRow:(size_t)row;
// Ô tìm kiếm của panel (PaneSearchView.h).
- (BOOL)searchSelection:(std::vector<Path>*)out;   // YES: panel đang hiện kết quả; out = kết quả đang chọn
- (void)restartSearch;    // file ẩn đổi
- (void)shutdownSearch;   // cửa sổ đóng: huỷ và join luồng tìm
@end
