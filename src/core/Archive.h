#pragma once
// Nhận dạng file nén và tên thư mục đích khi giải nén. Hàm thuần trên UTF-8; đuôi file nén luôn là ASCII
// nên so sánh không phân biệt hoa thường theo ASCII là đủ.

#include <string_view>

// Đuôi file mà Shell của Windows mở được như một thư mục (nên giải nén được bằng chính Windows):
// .zip / .cab trên mọi bản Windows; .7z, .rar, .tar, .tar.gz… từ Windows 11 23H2.
// Tên bắt đầu bằng dấu chấm (".zip") không tính là có đuôi, như StemForRename.
bool IsArchiveName(std::string_view name);

// Tên thư mục đích mặc định khi giải nén: bỏ đuôi nén — "photos.zip" → "photos", "src.tar.gz" → "src",
// "src.tgz" → "src". Tên không phải file nén: trả về nguyên tên.
std::string_view ArchiveStem(std::string_view name);
