/**
 * @file test_framework.h
 * @brief QuickClip 轻量级单元测试断言与运行框架（适配 CTest）
 * @details 零第三方依赖，支持用例注册、精确断言行号输出与非零失败退出码，
 *          供各模块独立测试可执行文件共用。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace quickclip::test {

/**
 * @brief 单元测试断言失败异常
 */
class AssertionError final : public std::runtime_error {
public:
    explicit AssertionError(const std::string& message) : std::runtime_error(message) {}
};

/**
 * @brief 单个测试用例注册项
 */
struct TestCase {
    /** 测试用例名称 */
    std::string name;
    /** 测试执行函数 */
    std::function<void()> fn;
};

/**
 * @brief 获取当前测试可执行文件的全局用例注册表
 *
 * @return std::vector<TestCase>& 注册表引用
 */
inline std::vector<TestCase>& Registry() {
    static std::vector<TestCase> cases;
    return cases;
}

/**
 * @brief 静态自注册辅助结构体
 */
struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> fn) {
        Registry().push_back(TestCase{name, std::move(fn)});
    }
};

/**
 * @brief 执行全部已注册测试用例并汇总结果
 *
 * @return int 全部通过返回 0，存在失败返回 1
 */
inline int RunAllTests() {
    int passed = 0;
    int failed = 0;

    for (const auto& tc : Registry()) {
        try {
            tc.fn();
            std::cout << "[  PASS  ] " << tc.name << "\n";
            ++passed;
        } catch (const std::exception& ex) {
            std::cerr << "[  FAIL  ] " << tc.name << " -> " << ex.what() << "\n";
            ++failed;
        } catch (...) {
            std::cerr << "[  FAIL  ] " << tc.name << " -> Unknown exception\n";
            ++failed;
        }
    }

    std::cout << "Summary: " << passed << " passed, " << failed << " failed.\n";
    return failed == 0 ? 0 : 1;
}

}  // namespace quickclip::test

/**
 * @brief 声明并自动注册一个单元测试用例
 */
#define QC_TEST(TestName)                                                                       \
    static void TestName##_Impl();                                                              \
    static ::quickclip::test::TestRegistrar TestName##_Reg(#TestName, &TestName##_Impl);        \
    static void TestName##_Impl()

/**
 * @brief 断言布尔表达式为真
 */
#define QC_ASSERT_TRUE(Expr)                                                                    \
    do {                                                                                        \
        if (!(Expr)) {                                                                          \
            std::ostringstream oss_;                                                            \
            oss_ << __FILE__ << ":" << __LINE__ << " Assertion failed: " << #Expr;              \
            throw ::quickclip::test::AssertionError(oss_.str());                                \
        }                                                                                       \
    } while (false)

/**
 * @brief 断言布尔表达式为假
 */
#define QC_ASSERT_FALSE(Expr) QC_ASSERT_TRUE(!(Expr))

/**
 * @brief 断言两个值相等
 */
#define QC_ASSERT_EQ(Expected, Actual)                                                          \
    do {                                                                                        \
        const auto& exp_ = (Expected);                                                          \
        const auto& act_ = (Actual);                                                            \
        if (!(exp_ == act_)) {                                                                  \
            std::ostringstream oss_;                                                            \
            oss_ << __FILE__ << ":" << __LINE__ << " Expected " << #Expected                    \
                 << " == " << #Actual;                                                          \
            throw ::quickclip::test::AssertionError(oss_.str());                                \
        }                                                                                       \
    } while (false)

/**
 * @brief 断言两个值不相等
 */
#define QC_ASSERT_NE(Left, Right)                                                               \
    do {                                                                                        \
        const auto& lhs_ = (Left);                                                              \
        const auto& rhs_ = (Right);                                                             \
        if (lhs_ == rhs_) {                                                                     \
            std::ostringstream oss_;                                                            \
            oss_ << __FILE__ << ":" << __LINE__ << " Expected " << #Left                        \
                 << " != " << #Right;                                                           \
            throw ::quickclip::test::AssertionError(oss_.str());                                \
        }                                                                                       \
    } while (false)

/**
 * @brief 断言表达式抛出指定类型的异常
 */
#define QC_ASSERT_THROWS(Expr, ExceptionType)                                                   \
    do {                                                                                        \
        bool caught_ = false;                                                                   \
        try {                                                                                   \
            (void)(Expr);                                                                       \
        } catch (const ExceptionType&) {                                                        \
            caught_ = true;                                                                     \
        }                                                                                       \
        if (!caught_) {                                                                         \
            std::ostringstream oss_;                                                            \
            oss_ << __FILE__ << ":" << __LINE__ << " Expected exception " << #ExceptionType     \
                 << " from: " << #Expr;                                                         \
            throw ::quickclip::test::AssertionError(oss_.str());                                \
        }                                                                                       \
    } while (false)
