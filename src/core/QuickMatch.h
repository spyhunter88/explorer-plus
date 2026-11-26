#pragma once
// So khớp tên cho Tìm nhanh (Ctrl+F): chuỗi gõ vào tách thành các từ theo khoảng trắng; tên khớp khi chứa
// MỌI từ. Điểm càng cao càng nên hiện trước: trùng cả tên > đầu tên > đầu một từ trong tên > chứa ở giữa.
//
// Hai đầu vào là "khoá tìm kiếm" ĐÃ CHUẨN HOÁ bởi phía gọi (chữ thường, bỏ dấu nếu muốn — Windows dùng
// NormalizeString, xem ui/win32/QuickSearch.cpp). Hàm thuần, chỉ so byte.
#include <optional>
#include <string_view>
// nullopt: không khớp. Truy vấn rỗng (chỉ khoảng trắng) khớp mọi tên với điểm 0.
std::optional<int> QuickMatchScore(std::string_view nameKey, std::string_view queryKey);
// Từ dài nhất trong truy vấn (dùng làm mẫu "chứa chuỗi" cho lần duyệt thư mục). Rỗng nếu truy vấn rỗng.
std::string_view LongestQueryToken(std::string_view queryKey);
