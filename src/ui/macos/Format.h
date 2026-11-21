#pragma once
// Chuỗi hiển thị cho ui/macos (NSString) và đổi qua lại với kiểu của Core.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "JobQueue.h"
#include "model/FsError.h"
#include "model/Path.h"

// Người dùng gõ "~/Documents", "$HOME/a", "/Volumes/USB", "file:///…", "Computer". Rỗng nếu không hiểu.
Path ParseUserPath(std::string_view text);

#ifdef __OBJC__
#import <Foundation/Foundation.h>

NSString* NS(std::string_view utf8);                 // UTF-8 → NSString (không bao giờ nil)
Utf8      U8(NSString* s);                           // NSString → UTF-8
NSURL*    URLFor(const Path& path);                  // nil với thư mục ảo
Path      PathFromURL(NSURL* url);
std::vector<Path>        PathsFromURLs(NSArray<NSURL*>* urls);
NSArray<NSURL*>*         URLsFor(const std::vector<Path>& paths);

NSString* FormatSize(uint64_t bytes);                // "12,3 MB" theo NSByteCountFormatter (kiểu Finder)
NSString* FormatTime(int64_t unix100ns);             // ngày giờ ngắn theo ngôn ngữ hệ thống
NSDate*   DateFrom100ns(int64_t unix100ns);
NSString* DisplayPath(const Path& path);             // đường dẫn POSIX; "Computer"; "Tag: Red"
NSString* TabTitle(const Path& path);                // tên thư mục / tên volume / "Computer" / tên tag
NSString* ErrorText(const FsError& error);           // câu ngắn tiếng Anh + thông điệp của hệ thống
NSString* CountText(size_t n, NSString* noun);       // "1 item", "2 items"
NSString* JobTitleText(JobType type, const std::vector<Path>& sources, const Path& target);
NSString* JobSummary(const JobProgress& job);
// Tên hiển thị của một mục: bỏ đuôi file nếu đang ẩn đuôi (thư mục và tên bắt đầu bằng '.' giữ nguyên).
NSString* DisplayName(std::string_view name, bool isDirectory, bool showExtensions);
// Cột "Kind": mô tả loại file theo UTType ("PDF document", "Folder"...), cache theo đuôi.
NSString* KindText(std::string_view name, uint16_t entryFlags);
#endif
