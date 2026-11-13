#include "Format.h"

#include <windows.h>

#include <cwchar>

#include "win32/Win32Util.h"

std::wstring FormatSize(uint64_t bytes) {
    static const wchar_t* kUnits[] = {L"B", L"KB", L"MB", L"GB", L"TB", L"PB"};
    if (bytes < 1024) return std::to_wstring(bytes) + L" B";
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 5) {
        value /= 1024.0;
        ++unit;
    }
    wchar_t buf[32];
    swprintf(buf, 32, value < 10 ? L"%.1f %s" : L"%.0f %s", value, kUnits[unit]);
    return buf;
}

std::wstring FormatTime(int64_t unix100ns) {
    if (unix100ns <= 0) return {};
    const uint64_t ft64 = static_cast<uint64_t>(unix100ns) + 116444736000000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = static_cast<DWORD>(ft64 & 0xFFFFFFFF);
    ft.dwHighDateTime = static_cast<DWORD>(ft64 >> 32);
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    wchar_t buf[32];
    swprintf(buf, 32, L"%04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour,
             local.wMinute);
    return buf;
}

std::wstring DisplayPath(const Path& path) {
    return win32::ToShellPath(path);
}

std::wstring TabTitle(const Path& path) {
    if (path.Empty()) return L"…";
    const std::string_view name = path.FileName();
    if (name.empty()) return DisplayPath(path);
    return win32::Widen(name);
}

std::wstring ErrorText(const FsError& e) {
    std::wstring what;
    switch (e.code) {
    case FsErrorCode::NotFound: what = L"Không tìm thấy"; break;
    case FsErrorCode::AccessDenied: what = L"Không có quyền truy cập"; break;
    case FsErrorCode::InUse: what = L"File đang được chương trình khác sử dụng"; break;
    case FsErrorCode::AlreadyExists: what = L"Đã tồn tại"; break;
    case FsErrorCode::DiskFull: what = L"Ổ đĩa đã đầy"; break;
    case FsErrorCode::PathTooLong: what = L"Đường dẫn quá dài"; break;
    case FsErrorCode::InvalidName: what = L"Tên hoặc đường dẫn không hợp lệ"; break;
    case FsErrorCode::NotSupported: what = L"Thao tác không được hỗ trợ"; break;
    case FsErrorCode::NetworkUnavailable: what = L"Không kết nối được mạng"; break;
    case FsErrorCode::Cancelled: what = L"Đã huỷ"; break;
    case FsErrorCode::Unknown: what = L"Lỗi không xác định"; break;
    }
    if (!e.nativeMessage.empty()) what += L" (" + win32::Widen(e.nativeMessage) + L")";
    return what;
}

std::wstring JobTypeText(JobType type) {
    switch (type) {
    case JobType::Copy: return L"Copy";
    case JobType::Move: return L"Di chuyển";
    case JobType::Trash: return L"Vào Thùng rác";
    case JobType::Delete: return L"Xoá vĩnh viễn";
    }
    return {};
}

std::wstring JobSummary(const JobProgress& j) {
    std::wstring s = JobTypeText(j.type);
    switch (j.state) {
    case JobState::Queued: return s + L" · đang chờ";
    case JobState::Scanning: return s + L" · đang đếm file… " + std::to_wstring(j.filesTotal);
    case JobState::Paused: s += L" · tạm dừng"; break;
    case JobState::WaitingForUser: s += L" · chờ bạn quyết định"; break;
    case JobState::Completed:
        s += L" · xong " + std::to_wstring(j.filesDone) + L" mục";
        if (j.filesSkipped) s += L", bỏ qua " + std::to_wstring(j.filesSkipped);
        return s;
    case JobState::Failed:
        s += L" · " + std::to_wstring(j.filesFailed) + L" mục lỗi";
        if (j.lastError) s += L": " + ErrorText(*j.lastError);
        return s;
    case JobState::Cancelled: return s + L" · đã huỷ";
    case JobState::Running: break;
    }
    s += L" · " + std::to_wstring(j.filesDone) + L"/" + std::to_wstring(j.filesTotal) + L" mục";
    if (j.bytesTotal > 0) s += L" · " + FormatSize(j.bytesDone) + L" / " + FormatSize(j.bytesTotal);
    if (j.bytesPerSecond > 0) s += L" · " + FormatSize(static_cast<uint64_t>(j.bytesPerSecond)) + L"/s";
    if (!j.currentFile.empty()) s += L" · " + TabTitle(Path(j.currentFile));
    return s;
}

Path ParseUserPath(const std::wstring& text) {
    std::wstring t = text;
    while (!t.empty() && (t.back() == L' ' || t.back() == L'"')) t.pop_back();
    size_t start = 0;
    while (start < t.size() && (t[start] == L' ' || t[start] == L'"')) ++start;
    t = t.substr(start);
    if (t.empty()) return {};
    // Mở rộng biến môi trường: %USERPROFILE%\Desktop
    wchar_t expanded[32768];
    if (t.find(L'%') != std::wstring::npos && ExpandEnvironmentStringsW(t.c_str(), expanded, 32768)) t = expanded;
    return win32::FromNativePath(t);
}
