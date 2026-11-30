#pragma once
// Ô tìm kiếm của một panel (macOS) — tương đương MainWindowSearch.cpp của Windows. Xem docs/ARCHITECTURE.md §11.4.
//
//   [‹][›][↑] [ Macintosh HD › Users › me ][⟳] [🔍 báo cáo      ⊗]
//   [All types ▾] [3 levels ▾]                          25 results
//   Name                     Folder            Size     Date Modified
//
// `field` nằm trên hàng điều hướng của PaneController, ngay sau nút Làm mới; `resultsView` phủ lên danh sách
// file khi tab đang có truy vấn. Việc tìm là core/PaneSearch.h (luồng riêng, kết quả theo lô). Truy vấn gắn với
// từng tab; tab đi thư mục khác thì truy vấn bị bỏ.
#import <AppKit/AppKit.h>

#include <vector>

#include "TabManager.h"

@class EPWindowController;

@interface EPPaneSearch : NSObject
- (instancetype)initWithOwner:(EPWindowController*)owner side:(PaneSide)side;
@property(nonatomic, readonly) NSSearchField* field;
@property(nonatomic, readonly) NSView* resultsView;
// Có kết quả mới / bắt đầu / thôi hiện kết quả: PaneController cập nhật thanh trạng thái.
@property(nonatomic, copy) void (^onChanged)(void);
@property(nonatomic, copy) void (^onFocusList)(void);   // Esc trong ô trống: về danh sách file

- (void)syncWithTab:(const TabState*)tab;   // mỗi lần PaneController refresh
- (BOOL)active;                             // tab đang hiện kết quả
- (BOOL)selection:(std::vector<Path>*)out;  // YES nếu active (out: kết quả đang chọn, có thể rỗng)
- (NSString*)statusText;                    // nil nếu không active
- (void)focusResults;
- (void)restart;    // file ẩn đổi: tìm lại
- (void)shutdown;   // cửa sổ đóng: huỷ và join các luồng tìm
@end
