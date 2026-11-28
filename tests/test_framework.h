// 极简测试辅助：失败只计数不中断，最后用退出码报告。
#pragma once

#include <cstdio>
#include <string>

#include "util.h"

namespace testing {

inline int& Failures() {
    static int failures = 0;
    return failures;
}

inline void Report(bool ok, const char* expr, const char* file, int line) {
    if (!ok) {
        ++Failures();
        std::printf("FAIL %s:%d  %s\n", file, line, expr);
    }
}

inline void ReportEqual(const std::wstring& actual, const std::wstring& expected, const char* expr,
                        const char* file, int line) {
    if (actual != expected) {
        ++Failures();
        std::printf("FAIL %s:%d  %s\n  实际: %s\n  期望: %s\n", file, line, expr,
                    boy::WideToUtf8(actual).c_str(), boy::WideToUtf8(expected).c_str());
    }
}

inline void ReportEqual(const std::string& actual, const std::string& expected, const char* expr,
                        const char* file, int line) {
    if (actual != expected) {
        ++Failures();
        std::printf("FAIL %s:%d  %s\n  实际: %s\n  期望: %s\n", file, line, expr, actual.c_str(), expected.c_str());
    }
}

inline int Finish(const char* name) {
    if (Failures() == 0) {
        std::printf("%s: 全部通过\n", name);
        return 0;
    }
    std::printf("%s: %d 项失败\n", name, Failures());
    return 1;
}

}  // namespace testing

#define CHECK(cond) ::testing::Report((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ_W(actual, expected) ::testing::ReportEqual((actual), (expected), #actual, __FILE__, __LINE__)
#define CHECK_EQ_S(actual, expected) ::testing::ReportEqual((actual), (expected), #actual, __FILE__, __LINE__)
#define CHECK_THROWS(expr)                                   \
    do {                                                     \
        bool threw__ = false;                                \
        try {                                                \
            expr;                                            \
        } catch (const boy::PluginError&) {                  \
            threw__ = true;                                  \
        }                                                    \
        ::testing::Report(threw__, "throws: " #expr, __FILE__, __LINE__); \
    } while (0)
