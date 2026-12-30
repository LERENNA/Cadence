// Minimal test harness: TEST(name) { CHECK(...); CHECK_NEAR(a, b, tol); }
#pragma once
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace check {

struct Case { const char* name; std::function<void()> fn; };
inline std::vector<Case>& registry() { static std::vector<Case> r; return r; }
inline int& failures() { static int f = 0; return f; }
inline bool& verbose() { static bool v = false; return v; }

struct Registrar {
    Registrar(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

inline void fail(const char* file, int line, const std::string& msg) {
    std::printf("    FAIL %s:%d: %s\n", file, line, msg.c_str());
    failures()++;
}

inline int run_all(int argc, char** argv) {
    const char* filter = nullptr;
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "-v") verbose() = true;
        else filter = argv[i];
    }
    int ran = 0, failed_cases = 0;
    for (auto& c : registry()) {
        if (filter && std::string(c.name).find(filter) == std::string::npos) continue;
        int before = failures();
        std::printf("[ RUN  ] %s\n", c.name);
        c.fn();
        bool ok = failures() == before;
        std::printf("[ %s ] %s\n", ok ? " OK " : "FAIL", c.name);
        ran++;
        failed_cases += !ok;
    }
    std::printf("\n%d tests, %d failed\n", ran, failed_cases);
    return failed_cases ? 1 : 0;
}

}  // namespace check

#define CHECK_CAT2(a, b) a##b
#define CHECK_CAT(a, b) CHECK_CAT2(a, b)
#define TEST(name)                                                                  \
    static void name();                                                             \
    static check::Registrar CHECK_CAT(reg_, name)(#name, name);                     \
    static void name()
#define CHECK(c)                                                                    \
    do { if (!(c)) check::fail(__FILE__, __LINE__, #c); } while (0)
#define CHECK_NEAR(a, b, tol)                                                       \
    do {                                                                            \
        double _a = (a), _b = (b), _t = (tol);                                      \
        if (!(std::fabs(_a - _b) <= _t)) {                                          \
            char _m[256];                                                           \
            std::snprintf(_m, sizeof _m, "%s = %.6g, expected %.6g +- %.3g", #a, _a, _b, _t); \
            check::fail(__FILE__, __LINE__, _m);                                    \
        }                                                                           \
    } while (0)
#define CHECK_LE(a, b)                                                              \
    do {                                                                            \
        double _a = (a), _b = (b);                                                  \
        if (!(_a <= _b)) {                                                          \
            char _m[256];                                                           \
            std::snprintf(_m, sizeof _m, "%s = %.6g, expected <= %.6g", #a, _a, _b); \
            check::fail(__FILE__, __LINE__, _m);                                    \
        }                                                                           \
    } while (0)
