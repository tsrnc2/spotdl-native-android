// Minimal in-house test harness: TEST(name) { CHECK(...); }
#pragma once

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace check {

struct Case {
    const char* name;
    void (*body)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}

inline int& failures() {
    static int count = 0;
    return count;
}

struct Register {
    Register(const char* name, void (*body)()) { cases().push_back({name, body}); }
};

template <typename A, typename B>
void expect_eq(const A& a, const B& b, const char* a_text, const char* b_text, const char* file, int line) {
    if (a == b) return;
    ++failures();
    std::ostringstream message;
    message << file << ':' << line << ": CHECK_EQ(" << a_text << ", " << b_text << ") failed: [" << a << "] vs [" << b
            << "]";
    std::cerr << message.str() << '\n';
}

inline void expect(bool ok, const char* text, const char* file, int line) {
    if (ok) return;
    ++failures();
    std::cerr << file << ':' << line << ": CHECK(" << text << ") failed\n";
}

inline int run_all() {
    int failed_cases = 0;
    for (const Case& c : cases()) {
        const int before = failures();
        c.body();
        const bool ok = failures() == before;
        std::cout << (ok ? "ok   " : "FAIL ") << c.name << '\n';
        if (!ok) ++failed_cases;
    }
    std::cout << cases().size() - failed_cases << " of " << cases().size() << " tests passed\n";
    return failed_cases == 0 ? 0 : 1;
}

}  // namespace check

#define TEST(name)                                              \
    static void test_##name();                                  \
    static check::Register register_##name(#name, test_##name); \
    static void test_##name()
#define CHECK(condition) check::expect(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(a, b) check::expect_eq((a), (b), #a, #b, __FILE__, __LINE__)
