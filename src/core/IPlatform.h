#pragma once
// Điểm include gộp cho mọi port giữa Core và platform/ui.
// Interface cũ IUIBackend/IOSBackend đã được thay thế — xem docs/ARCHITECTURE.md §7 (bảng "cũ → mới").

#include "ports/IAppHost.h"
#include "ports/IDirectoryWatcher.h"
#include "ports/IEnvironment.h"
#include "ports/IFileSystem.h"
#include "ports/IIconProvider.h"
#include "ports/ILaneLock.h"

// Các port được inject vào Core khi khởi động (§12). Không sở hữu — platform/ui
// giữ đối tượng và phải sống lâu hơn Core.
struct PlatformPorts {
    IFileSystem*       fileSystem = nullptr;
    IDirectoryWatcher* watcher    = nullptr;
    IIconProvider*     icons      = nullptr;
    IEnvironment*      env        = nullptr;
    IAppHost*          host       = nullptr;
};
