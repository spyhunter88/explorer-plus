#include "FileNames.h"

#include <array>

namespace {

// Số byte của khoảng trắng UTF-8 ở đầu `s` (0 nếu không phải): ' ', '\t', U+00A0, U+3000.
size_t SpaceAt(std::string_view s) {
    if (s.empty()) return 0;
    if (s[0] == ' ' || s[0] == '\t') return 1;
    if (s.size() >= 2 && static_cast<unsigned char>(s[0]) == 0xC2 && static_cast<unsigned char>(s[1]) == 0xA0) return 2;
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xE3 && static_cast<unsigned char>(s[1]) == 0x80 &&
        static_cast<unsigned char>(s[2]) == 0x80)
        return 3;
    return 0;
}

// Số byte của khoảng trắng UTF-8 ở CUỐI `s` (0 nếu không phải).
size_t SpaceAtEnd(std::string_view s) {
    if (s.empty()) return 0;
    if (s.back() == ' ' || s.back() == '\t') return 1;
    if (s.size() >= 2 && SpaceAt(s.substr(s.size() - 2)) == 2) return 2;
    if (s.size() >= 3 && SpaceAt(s.substr(s.size() - 3)) == 3) return 3;
    return 0;
}

char AsciiUpper(char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c; }

bool IsReservedDevice(std::string_view name) {
    std::string_view stem = name.substr(0, name.find('.'));
    if (stem.size() < 3 || stem.size() > 4) return false;
    std::array<char, 4> up{};
    for (size_t i = 0; i < stem.size(); ++i) up[i] = AsciiUpper(stem[i]);
    const std::string_view u(up.data(), stem.size());
    if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL") return true;
    return u.size() == 4 && (u.substr(0, 3) == "COM" || u.substr(0, 3) == "LPT") && u[3] >= '1' && u[3] <= '9';
}

} // namespace

CleanedName CleanFileName(std::string_view s, const NameRules& rules) {
    for (size_t n; (n = SpaceAt(s)) != 0;) s.remove_prefix(n);
    for (;;) {
        if (const size_t n = SpaceAtEnd(s)) {
            s.remove_suffix(n);
        } else if (rules.trimTrailingDot && !s.empty() && s.back() == '.') {
            s.remove_suffix(1);
        } else {
            break;
        }
    }
    CleanedName out;
    out.name = Utf8(s);
    if (s.empty()) {
        out.problem = NameProblem::Empty;
        return out;
    }
    for (char c : s) {
        if (static_cast<unsigned char>(c) < 0x20 || rules.invalidChars.find(c) != std::string_view::npos) {
            out.problem = NameProblem::InvalidChar;
            return out;
        }
    }
    if (rules.reservedDeviceNames && IsReservedDevice(s)) out.problem = NameProblem::Reserved;
    return out;
}

std::string_view StemForRename(std::string_view name, bool isDirectory) {
    if (isDirectory) return name;
    const size_t dot = name.rfind('.');
    return (dot == std::string_view::npos || dot == 0) ? name : name.substr(0, dot);
}
