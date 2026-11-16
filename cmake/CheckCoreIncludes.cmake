# Ép quy tắc phụ thuộc (docs/ARCHITECTURE.md §3, QĐ-1):
# src/core không được include header hệ điều hành, platform/ hay ui/.
# Chạy: cmake -DCORE_DIR=<path>/src/core -P CheckCoreIncludes.cmake

if(NOT CORE_DIR)
    message(FATAL_ERROR "CORE_DIR chưa được đặt")
endif()

set(_forbidden
    "#[ \t]*include[ \t]*[<\"](windows|Windows|winrt/|wil/|objbase|shlobj|shellapi|d2d1|dwrite)"
    "#[ \t]*include[ \t]*[<\"](Foundation/|Cocoa/|AppKit/|CoreServices/|CoreFoundation/|QuartzCore/|Metal/)"
    "#[ \t]*include[ \t]*[<\"](unistd|sys/|dispatch/)"
    # I/O chỉ đi qua port (IFileSystem, IEnvironment...): Core không tự đọc/ghi file.
    "#[ \t]*include[ \t]*[<\"](filesystem|fstream|cstdio|stdio\\.h)[>\"]"
    "#[ \t]*include[ \t]*[<\"](platform/|ui/|\\.\\./)"
    "#[ \t]*import[ \t]"
)

file(GLOB_RECURSE _files "${CORE_DIR}/*.h" "${CORE_DIR}/*.hpp" "${CORE_DIR}/*.cpp")

set(_violations "")
foreach(_f IN LISTS _files)
    foreach(_re IN LISTS _forbidden)
        file(STRINGS "${_f}" _hits REGEX "${_re}")
        foreach(_h IN LISTS _hits)
            file(RELATIVE_PATH _rel "${CORE_DIR}" "${_f}")
            string(STRIP "${_h}" _h)
            list(APPEND _violations "core/${_rel}: ${_h}")
        endforeach()
    endforeach()
endforeach()

if(_violations)
    list(JOIN _violations "\n  " _msg)
    message(FATAL_ERROR "src/core vi phạm quy tắc phụ thuộc:\n  ${_msg}")
endif()
