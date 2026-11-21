#pragma once
// View của danh sách file: bảng (Chi tiết) và lưới (Danh sách, Biểu tượng nhỏ / lớn) dùng chung một "host"
// (PaneController) cho phím, menu chuột phải, nháy đúp. Hai lớp chỉ lo phần AppKit không làm sẵn.
#import <AppKit/AppKit.h>

#include <vector>

#include "UiTypes.h"
#include "macos/MacTags.h"

@protocol EPFileListHost <NSObject>
- (BOOL)fileList:(NSView*)list handleKey:(NSEvent*)event;      // YES: đã xử lý
- (NSMenu*)fileList:(NSView*)list menuForRow:(NSInteger)row;   // row < 0: vùng trống
- (void)fileListDidBecomeFirstResponder:(NSView*)list;
- (void)fileList:(NSView*)list doubleClickRow:(NSInteger)row;
- (void)fileList:(NSView*)list middleClickRow:(NSInteger)row;
@end

@interface EPFileTableView : NSTableView
@property(nonatomic, weak) id<EPFileListHost> host;
@end

@interface EPFileCollectionView : NSCollectionView
@property(nonatomic, weak) id<EPFileListHost> host;
@end

// Các chấm màu tag Finder (tối đa 3, chồng lên nhau như Finder).
@interface EPTagDotsView : NSView
@property(nonatomic) std::vector<int> colors;
@end

// Ô cột Tên ở chế độ Chi tiết: icon + tên + chấm tag.
@interface EPNameCellView : NSTableCellView
@property(nonatomic, strong) EPTagDotsView* dots;
@end

// Một mục của lưới.
@interface EPGridItem : NSCollectionViewItem
@property(nonatomic) ViewMode mode;
@property(nonatomic) NSInteger row;
@property(nonatomic, strong) EPTagDotsView* dots;
@end
