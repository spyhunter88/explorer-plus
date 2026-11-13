#pragma once
// Lỗi hệ thống file, độc lập nền tảng. Xem docs/ARCHITECTURE.md §10 (QĐ-6).

#include <cstdint>

#include "model/Path.h"
#include "util/Expected.h"

enum class FsErrorCode : uint8_t {
    NotFound,
    AccessDenied,
    InUse,
    AlreadyExists,
    DiskFull,
    PathTooLong,
    InvalidName,
    NotSupported,
    NetworkUnavailable,
    Cancelled,
    Unknown,
};

struct FsError {
    FsErrorCode code = FsErrorCode::Unknown;
    Path        path;            // file gây lỗi
    int64_t     nativeCode = 0;  // GetLastError() / errno / NSError.code — chỉ để log
    Utf8        nativeMessage;   // đã chuyển sang UTF-8 bởi platform
};

template <class T>
using Result = Expected<T, FsError>;

inline Unexpected<FsError> MakeFsError(FsErrorCode code, Path path = {}) {
    return Unexpected<FsError>{FsError{code, std::move(path), 0, {}}};
}
