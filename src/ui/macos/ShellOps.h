#pragma once
// Thao tác "Shell" của macOS (tương đương ShellIntegration / ShellFileOperation / DeviceEject của Windows).
// Mọi hàm gọi từ main thread; phần chặn chạy nền, `done` (nếu có) chạy lại trên main thread.
#import <AppKit/AppKit.h>

#include <functional>
#include <vector>

#include "model/Path.h"

void EPOpenFile(const Path& file);                                   // ứng dụng mặc định
void EPOpenFiles(const std::vector<Path>& files, NSURL* app);         // app = nil: mặc định
NSMenu* EPOpenWithMenu(const std::vector<Path>& files);               // "Open With ▸": các app mở được file
void EPRevealInFinder(const std::vector<Path>& paths);
void EPOpenInTerminal(const Path& dir);
void EPCopyPaths(const std::vector<Path>& paths);                      // Copy as Pathname (mỗi dòng một đường dẫn)

// Nén thành ZIP cạnh mục đầu tiên: một mục → "<tên>.zip" (ditto, giữ metadata macOS); nhiều mục →
// "Archive.zip" (zip -r -y). Trùng tên → "… 2.zip". done(đường dẫn file zip, lỗi).
void EPCompress(const std::vector<Path>& items, std::function<void(Path, NSString* error)> done);
// Giải nén (ditto cho .zip, bsdtar cho phần còn lại: .tar.*, .7z, .rar, .xar, .cpio...).
// subfolder: vào thư mục mới theo tên file nén (ArchiveStem); ngược lại ngay thư mục chứa nó.
void EPExtract(const Path& archive, bool subfolder, std::function<void(Path, NSString* error)> done);

// Ổ tháo được: unmount + eject (NSWorkspace). done(lỗi hoặc nil).
void EPEject(const Path& volumeRoot, std::function<void(NSString* error)> done);
void EPOpenDiskUtility();                                              // "Erase…" (tương đương Format)

// Thông tin một mục (tương đương Properties): hộp thoại với loại, kích thước, ngày, tag, đường dẫn.
void EPShowInfo(NSWindow* window, const Path& path);
