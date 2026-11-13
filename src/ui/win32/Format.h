#pragma once
// Định dạng chuỗi hiển thị (UTF-16 cho DirectWrite / Win32).

#include <cstdint>
#include <string>

#include "JobQueue.h"
#include "model/FsError.h"
#include "model/Path.h"

std::wstring FormatSize(uint64_t bytes);
std::wstring FormatTime(int64_t unix100ns);          // giờ địa phương, "2026-11-13 14:05"
std::wstring DisplayPath(const Path& path);          // "C:\Users\..."
std::wstring TabTitle(const Path& path);             // tên thư mục, hoặc "C:\" với thư mục gốc
std::wstring ErrorText(const FsError& error);        // short English sentence + the system message
std::wstring CountText(size_t n, const wchar_t* noun); // "1 file", "2 files" (noun in singular)
std::wstring JobTypeText(JobType type);
std::wstring JobSummary(const JobProgress& job);
Path         ParseUserPath(const std::wstring& text); // người dùng gõ "C:\a\b" hoặc "C:/a/b"
