#pragma once
// A tiny test harness so the project builds with no third-party dependencies.

#include <chrono>
#include <cstdio>
#include <exception>
#include <functional>
#include <string>
#include <vector>

namespace check {

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Register {
    Register(const char* name, std::function<void()> fn) { registry().push_back({name, std::move(fn)}); }
};

struct Failure : std::exception {
    std::string msg;
    explicit Failure(std::string m) : msg(std::move(m)) {}
    const char* what() const noexcept override { return msg.c_str(); }
};

inline int run_all() {
    int failed = 0;
    for (const auto& t : registry()) {
        const auto start = std::chrono::steady_clock::now();
        try {
            t.fn();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start).count();
            std::printf("  pass  %s (%lld ms)\n", t.name, static_cast<long long>(ms));
        } catch (const std::exception& e) {
            ++failed;
            std::printf("  FAIL  %s\n        %s\n", t.name, e.what());
        }
    }
    std::printf("\n%zu tests, %d failed\n", registry().size(), failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace check

#define CHECK_CAT2(a, b) a##b
#define CHECK_CAT(a, b) CHECK_CAT2(a, b)

#define TEST(name)                                                                    \
    static void name();                                                               \
    static const ::check::Register CHECK_CAT(reg_, name)(#name, &name);               \
    static void name()

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond))                                                                  \
            throw ::check::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) \
                                   + "  CHECK(" #cond ") failed");                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                \
    do {                                                                              \
        const auto& va_ = (a);                                                        \
        const auto& vb_ = (b);                                                        \
        if (!(va_ == vb_))                                                            \
            throw ::check::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) \
                                   + "  CHECK_EQ(" #a ", " #b ") failed: " + std::to_string(va_) \
                                   + " != " + std::to_string(vb_));                   \
    } while (0)

#define CHECK_THROWS_AS(expr, type)                                                   \
    do {                                                                              \
        bool caught_ = false;                                                         \
        try {                                                                         \
            (void)(expr);                                                             \
        } catch (const type&) {                                                       \
            caught_ = true;                                                           \
        }                                                                             \
        if (!caught_)                                                                 \
            throw ::check::Failure(std::string(__FILE__) + ":" + std::to_string(__LINE__) \
                                   + "  expected " #type " from " #expr);             \
    } while (0)
