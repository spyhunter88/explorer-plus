#pragma once
// Thanh tiến độ ở đáy cửa sổ: mỗi job một dòng ("Copying 3 items from A to B", thanh tiến độ / quay khi đang
// đếm file, dung lượng · tốc độ · thời gian còn lại, Pause / Resume, Cancel). Job đã xong hiện kết quả thêm
// vài giây rồi được dọn (do EPWindowController).
#import <AppKit/AppKit.h>

#include <functional>
#include <map>
#include <vector>

#include "JobQueue.h"

@interface EPJobsView : NSView
@property(nonatomic) std::function<void(JobId, bool pause)> onPause;
@property(nonatomic) std::function<void(JobId)> onCancel;
- (void)update:(const std::vector<JobProgress>&)jobs titles:(const std::map<JobId, NSString*>&)titles;
@end
