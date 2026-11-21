#pragma once
// Cửa sổ Tìm kiếm (⌘F / F3): theo tên (nhiều mẫu cách nhau bởi ';', có * ?) và theo nội dung.
// Hai cách tìm: duyệt thư mục bằng Core (RunFileSearch, như bản Windows) hoặc chỉ mục Spotlight (chỉ macOS:
// nhanh, tìm được cả nội dung PDF / Office, nhưng bỏ qua thư mục Spotlight không lập chỉ mục).
// Nháy đúp kết quả: mở thư mục chứa trong cửa sổ chính và chọn sẵn mục đó.
#import <AppKit/AppKit.h>

#include "model/Path.h"

@interface EPSearchWindow : NSWindowController
+ (void)showWithRoot:(const Path&)root;
@end
