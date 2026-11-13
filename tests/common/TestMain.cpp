#include <cstdio>
#include <cstring>

#include "TestHarness.h"

// Dùng: dnfm_core_tests [chuỗi lọc tên test]
int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int ran = 0;
    for (const auto& t : testing_detail::Registry()) {
        if (filter && !std::strstr(t.name, filter)) continue;
        const int before = testing_detail::Failures();
        t.fn();
        ++ran;
        std::printf("[%s] %s\n", testing_detail::Failures() == before ? " OK " : "FAIL", t.name);
    }
    const int failures = testing_detail::Failures();
    std::printf("\n%d test(s) ran, %d check(s) failed.\n", ran, failures);
    return failures == 0 && ran > 0 ? 0 : 1;
}
