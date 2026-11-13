#pragma once
// Bộ test tối giản, không phụ thuộc thư viện ngoài.
// Có thể chuyển sang Catch2/GoogleTest qua vcpkg sau (docs/ARCHITECTURE.md §14).

#include <cstdio>
#include <vector>

namespace testing_detail {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& Registry() {
    static std::vector<TestCase> r;
    return r;
}

inline int& Failures() {
    static int f = 0;
    return f;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { Registry().push_back({name, fn}); }
};

} // namespace testing_detail

#define TEST(name)                                                                  \
    static void name();                                                             \
    static ::testing_detail::Registrar registrar_##name(#name, name);               \
    static void name()

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,   \
                         #expr);                                                    \
            ++::testing_detail::Failures();                                         \
        }                                                                           \
    } while (0)

// Dừng test hiện tại nếu sai (tránh truy cập dữ liệu không hợp lệ ở các bước sau).
#define REQUIRE(expr)                                                               \
    do {                                                                            \
        if (!(expr)) {                                                              \
            std::fprintf(stderr, "%s:%d: REQUIRE failed: %s\n", __FILE__, __LINE__, \
                         #expr);                                                    \
            ++::testing_detail::Failures();                                         \
            return;                                                                 \
        }                                                                           \
    } while (0)
