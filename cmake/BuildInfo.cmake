# Sinh BuildInfo.h (phiên bản, ngày build, commit hash) cho thẻ About của màn Cài đặt.
# Chạy bằng `cmake -P` ở mỗi lần build (target dnfm_build_info) nên hash luôn là commit đang checkout.
# configure_file chỉ ghi khi nội dung đổi, nên không build lại app vô ích.
# Tham số: SRC_DIR (gốc repo), IN_FILE, OUT_FILE, APP_VERSION.

foreach(_arg SRC_DIR IN_FILE OUT_FILE APP_VERSION)
    if(NOT DEFINED ${_arg})
        message(FATAL_ERROR "BuildInfo.cmake: thiếu -D${_arg}=…")
    endif()
endforeach()

# Không có git, hoặc build từ bản zip mã nguồn (không phải repo): để "unknown", không coi là lỗi.
set(EP_COMMIT "unknown")
set(EP_COMMIT_DATE "")
find_package(Git QUIET)
if(GIT_EXECUTABLE)
    execute_process(COMMAND ${GIT_EXECUTABLE} -C ${SRC_DIR} rev-parse --short=10 HEAD
                    OUTPUT_VARIABLE _hash OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE _rc ERROR_QUIET)
    if(_rc EQUAL 0 AND _hash)
        set(EP_COMMIT "${_hash}")
        # Mã nguồn đã sửa so với commit (bỏ qua file chưa add): đánh dấu để người báo lỗi thấy rõ.
        execute_process(COMMAND ${GIT_EXECUTABLE} -C ${SRC_DIR} status --porcelain --untracked-files=no
                        OUTPUT_VARIABLE _dirty OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(_dirty)
            set(EP_COMMIT "${_hash}-dirty")
        endif()
        execute_process(COMMAND ${GIT_EXECUTABLE} -C ${SRC_DIR} log -1 --format=%cd --date=short
                        OUTPUT_VARIABLE EP_COMMIT_DATE OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
endif()

string(TIMESTAMP EP_BUILD_DATE "%Y-%m-%d")

configure_file(${IN_FILE} ${OUT_FILE} @ONLY)
