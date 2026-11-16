#pragma once
// Quy tắc tên file người dùng gõ (đổi tên, tạo thư mục) và phần tên được bôi sẵn khi đổi tên.
// Hàm thuần trên UTF-8; thông điệp lỗi do UI dịch từ NameProblem.

#include <string_view>

#include "model/Path.h"

struct NameRules {
    std::string_view invalidChars;        // ký tự cấm (ngoài các ký tự điều khiển < 0x20)
    bool             trimTrailingDot;     // bỏ dấu chấm ở cuối (Windows tự cắt — nhưng qua \\?\ thì không)
    bool             reservedDeviceNames; // CON, PRN, AUX, NUL, COM1–9, LPT1–9 (kể cả khi có đuôi: "con.txt")
};

inline constexpr NameRules kWindowsNameRules{"/\\:*?\"<>|", true, true};
inline constexpr NameRules kPosixNameRules{"/", false, false};

enum class NameProblem { None, Empty, InvalidChar, Reserved };

struct CleanedName {
    Utf8        name;     // đã bỏ khoảng trắng hai đầu (và dấu chấm cuối nếu rules yêu cầu)
    NameProblem problem = NameProblem::None;
};

// Như Explorer: bỏ khoảng trắng (kể cả U+00A0, U+3000) ở hai đầu và dấu chấm ở cuối, rồi kiểm tra.
CleanedName CleanFileName(std::string_view typed, const NameRules& rules);

// Phần được bôi sẵn khi đổi tên: cả tên với thư mục; với file là phần trước dấu chấm cuối cùng
// (".bashrc" — dấu chấm ở đầu — bôi cả tên).
std::string_view StemForRename(std::string_view name, bool isDirectory);
