#pragma once

// Self-registering tests over Unity: define a test with TEST(name) { ... } and it runs; there is no
// suite list or RUN_TEST list to maintain. Each test file defines TEST_SUITE_NAME before including
// this header. testreg::runAll() (called once from main) runs the suites in name order, each test
// in definition order.

#include <unity.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace testreg
{
struct Entry
{
    const char* suite;
    const char* name;
    void (*fn)();
    int line;
    const char* file;
};

inline std::vector<Entry>& entries()
{
    static std::vector<Entry> list;
    return list;
}

struct Registrar
{
    Registrar(const char* suite, const char* name, void (*fn)(), int line, const char* file)
    {
        entries().push_back({suite, name, fn, line, file});
    }
};

inline void runAll()
{
    std::vector<Entry> sorted = entries();
    std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b)
                     { return std::strcmp(a.suite, b.suite) < 0; });
    for (const Entry& e : sorted)
    {
        Unity.TestFile = e.file;
        UnityDefaultTestRun(e.fn, e.name, e.line);
    }
}
}  // namespace testreg

#define TEST(name)                                                                       \
    static void name();                                                                  \
    static ::testreg::Registrar name##_registrar(TEST_SUITE_NAME, #name, name, __LINE__, \
                                                 __FILE__);                              \
    static void name()
