#pragma once
#include <cstdio>
#include <string>
#include <vector>
#include <functional>
#include <cmath>

// Minimal dependency-free test harness — no need to vendor a full
// framework (GoogleTest/Catch2) for this phase's test coverage. Each
// TEST registers itself into a global list; run_all_tests() runs them
// and prints a pass/fail summary, returning a process exit code.
namespace testing {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back({name, fn});
    }
};

struct AssertionFailure {
    std::string message;
};

inline void doAssert(bool cond, const std::string& msg) {
    if (!cond) throw AssertionFailure{msg};
}

inline void assertNear(double a, double b, double eps, const std::string& msg) {
    if (std::fabs(a - b) > eps) {
        throw AssertionFailure{msg + " (got " + std::to_string(a) +
                               ", expected " + std::to_string(b) + ")"};
    }
}

inline int run_all_tests() {
    int passed = 0, failed = 0;
    for (auto& t : registry()) {
        try {
            t.fn();
            std::printf("[PASS] %s\n", t.name.c_str());
            ++passed;
        } catch (const AssertionFailure& e) {
            std::printf("[FAIL] %s: %s\n", t.name.c_str(), e.message.c_str());
            ++failed;
        } catch (const std::exception& e) {
            std::printf("[FAIL] %s: unexpected exception: %s\n",
                       t.name.c_str(), e.what());
            ++failed;
        }
    }
    std::printf("\n%d passed, %d failed, %d total\n",
               passed, failed, passed + failed);
    return failed == 0 ? 0 : 1;
}

} // namespace testing

#define TEST(name) \
    static void test_##name(); \
    static testing::Registrar registrar_##name(#name, test_##name); \
    static void test_##name()

#define ASSERT_TRUE(cond) testing::doAssert((cond), "ASSERT_TRUE failed: " #cond)
#define ASSERT_FALSE(cond) testing::doAssert(!(cond), "ASSERT_FALSE failed: " #cond)
#define ASSERT_EQ(a, b) testing::doAssert((a) == (b), "ASSERT_EQ failed: " #a " == " #b)
#define ASSERT_NEAR(a, b, eps) testing::assertNear((a), (b), (eps), "ASSERT_NEAR failed: " #a " ~= " #b)
#define ASSERT_THROWS(expr) \
    do { \
        bool threw = false; \
        try { expr; } catch (...) { threw = true; } \
        testing::doAssert(threw, "ASSERT_THROWS failed: " #expr " did not throw"); \
    } while (0)
