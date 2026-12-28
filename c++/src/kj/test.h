// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#pragma once

#include <kj/debug.h>
#include <kj/windows-sanity.h>  // work-around macro conflict with `ERROR`

KJ_BEGIN_HEADER

namespace kj {
template<typename T>
class Function;

template<typename T>
class FunctionParam;

class TestRunner;

class TestCase {
public:
  TestCase(const char* file, uint line, const char* description);
  ~TestCase();

  virtual void run() = 0;

protected:
  template <typename Func>
  void doBenchmark(Func&& func) {
    // Perform a benchmark with configurable iterations. func() will be called N times, where N
    // is set by the --benchmark CLI flag. This defaults to 1, so that when --benchmark is not
    // specified, we only test that the benchmark works.
    //
    // In the future, this could adaptively choose iteration count by running a few iterations to
    // find out how fast the benchmark is, then scaling.

    for (size_t i = iterCount(); i-- > 0;) {
      func();
    }
  }

private:
  const char* file;
  uint line;
  const char* description;
  TestCase* next;
  TestCase** prev;
  bool matchedFilter;

  static size_t iterCount();

  friend class TestRunner;
};

#define KJ_TEST(description) \
  /* Make sure the linker fails if tests are not in anonymous namespaces. */ \
  extern int KJ_CONCAT(YouMustWrapTestsInAnonymousNamespace, __COUNTER__) KJ_UNUSED; \
  class KJ_UNIQUE_NAME(TestCase) final: public ::kj::TestCase { \
  public: \
    KJ_UNIQUE_NAME(TestCase)(): ::kj::TestCase(__FILE__, __LINE__, description) {} \
    void run() override; \
  } KJ_UNIQUE_NAME(testCase); \
  void KJ_UNIQUE_NAME(TestCase)::run()

// Check and log the condition inside one function call so that temporaries backing captured
// assertion operands remain alive until after any failure message has been rendered.
#if KJ_MSVC_TRADITIONAL_CPP
#define KJ_INDIRECT_EXPAND(m, vargs) m vargs
#define KJ_FAIL_EXPECT(...) \
  KJ_INDIRECT_EXPAND(KJ_LOG, (ERROR , __VA_ARGS__));
#define KJ_EXPECT(cond, ...) \
  do { \
    [&](auto&& _kjCondition) { \
      if (!_kjCondition && ::kj::_::Debug::shouldLog(::kj::LogSeverity::ERROR)) { \
        ::kj::_::Debug::logFailedCheck(::kj::LogSeverity::ERROR, \
            KJ_PACKED_SITE_(#cond, "" KJ_STRINGIZE_(__VA_ARGS__)), \
            _kjCondition, __VA_ARGS__); \
      } \
    }(::kj::_::MAGIC_ASSERT << cond); \
  } while (false);
#define KJ_FAIL_EXPECT_AT(location, ...) \
  KJ_INDIRECT_EXPAND(KJ_LOG_AT, (ERROR , (location), __VA_ARGS__))
#define KJ_EXPECT_AT(cond, location, ...) \
  do { \
    [&](auto&& _kjCondition) { \
      if (!_kjCondition && ::kj::_::Debug::shouldLog(::kj::LogSeverity::ERROR)) { \
        ::kj::_::Debug::logFailedCheck(::kj::LogSeverity::ERROR, \
            KJ_SITE_AT_((location), #cond, "" KJ_STRINGIZE_(__VA_ARGS__)), \
            _kjCondition, __VA_ARGS__); \
      } \
    }(::kj::_::MAGIC_ASSERT << cond); \
  } while (false)
#else
#define KJ_FAIL_EXPECT(...) \
  KJ_LOG(ERROR __VA_OPT__(,) __VA_ARGS__);
#define KJ_EXPECT(cond, ...) \
  do { \
    [&](auto&& _kjCondition) { \
      if (!_kjCondition && ::kj::_::Debug::shouldLog(::kj::LogSeverity::ERROR)) { \
        ::kj::_::Debug::logFailedCheck(::kj::LogSeverity::ERROR, \
            KJ_PACKED_SITE_(#cond, KJ_STRINGIZE_(__VA_ARGS__)), \
            _kjCondition, ##__VA_ARGS__); \
      } \
    }(::kj::_::MAGIC_ASSERT << cond); \
  } while (false);
#define KJ_FAIL_EXPECT_AT(location, ...) \
  KJ_LOG_AT(ERROR, (location) __VA_OPT__(,) __VA_ARGS__)
#define KJ_EXPECT_AT(cond, location, ...) \
  do { \
    [&](auto&& _kjCondition) { \
      if (!_kjCondition && ::kj::_::Debug::shouldLog(::kj::LogSeverity::ERROR)) { \
        ::kj::_::Debug::logFailedCheck(::kj::LogSeverity::ERROR, \
            KJ_SITE_AT_((location), #cond, KJ_STRINGIZE_(__VA_ARGS__)), \
            _kjCondition, ##__VA_ARGS__); \
      } \
    }(::kj::_::MAGIC_ASSERT << cond); \
  } while (false)
#endif
// KJ_EXPECT_AT and KJ_FAIL_EXPECT_AT are like KJ_EXPECT and KJ_FAIL_EXPECT, but report the
// failure at `location`, a kj::SourceLocation, e.g. that of the caller of a test helper. Like
// KJ_ASSERT, and unlike KJ_EXPECT, they are statements that need a trailing semicolon, so they
// can be used in an unbraced if/else. `location` is evaluated once.
//
// The labels of KJ_EXPECT's and KJ_EXPECT_AT's arguments are their text after macro expansion.

// TODO(msvc): cast results to void like non-MSVC versions do
#if _MSC_VER && !defined(__clang__)
#define KJ_EXPECT_THROW(type, code, ...) \
  do { \
    KJ_IF_SOME(e, ::kj::runCatchingExceptions([&]() { code; })) { \
      KJ_INDIRECT_EXPAND(KJ_EXPECT, (e.getType() == ::kj::Exception::Type::type, \
          "code threw wrong exception type: " #code, e, __VA_ARGS__)); \
    } else { \
      KJ_INDIRECT_EXPAND(KJ_FAIL_EXPECT, ("code did not throw: " #code, __VA_ARGS__)); \
    } \
  } while (false)

#define KJ_EXPECT_THROW_MESSAGE(message, code, ...) \
  do { \
    KJ_IF_SOME(e, ::kj::runCatchingExceptions([&]() { code; })) { \
      KJ_INDIRECT_EXPAND(KJ_EXPECT, (e.getDescription().contains(message), \
          "exception description didn't contain expected substring", e, __VA_ARGS__)); \
    } else { \
      KJ_INDIRECT_EXPAND(KJ_FAIL_EXPECT, ("code did not throw: " #code, __VA_ARGS__)); \
    } \
  } while (false)
#else
#define KJ_EXPECT_THROW(type, code, ...) \
  do { \
    KJ_IF_SOME(e, ::kj::runCatchingExceptions([&]() { (void)({code;}); })) { \
      KJ_EXPECT(e.getType() == ::kj::Exception::Type::type, \
          "code threw wrong exception type: " #code, e, ##__VA_ARGS__); \
    } else { \
      KJ_FAIL_EXPECT("code did not throw: " #code, ##__VA_ARGS__); \
    } \
  } while (false)

#define KJ_EXPECT_THROW_MESSAGE(message, code, ...) \
  do { \
    KJ_IF_SOME(e, ::kj::runCatchingExceptions([&]() { (void)({code;}); })) { \
      KJ_EXPECT(e.getDescription().contains(message), \
          "exception description didn't contain expected substring", e, ##__VA_ARGS__); \
    } else { \
      KJ_FAIL_EXPECT("code did not throw: " #code, ##__VA_ARGS__); \
    } \
  } while (false)
#endif

#define KJ_EXPECT_THROW_RECOVERABLE KJ_EXPECT_THROW
#define KJ_EXPECT_THROW_RECOVERABLE_MESSAGE KJ_EXPECT_THROW_MESSAGE
// Deprecated: identical to KJ_EXPECT_THROW[_MESSAGE], which should be used instead..

#define KJ_EXPECT_EXIT(statusCode, code) \
  do { \
    KJ_EXPECT(::kj::_::expectExit(statusCode, [&]() { code; })); \
  } while (false)
// Forks the code and expects it to exit with a given code.

#define KJ_EXPECT_SIGNAL(signal, code) \
  do { \
    KJ_EXPECT(::kj::_::expectSignal(signal, [&]() { code; })); \
  } while (false)
// Forks the code and expects it to trigger a signal.
// In the child resets all signal handlers as printStackTraceOnCrash sets.

#define KJ_EXPECT_LOG(level, substring) \
  ::kj::_::LogExpectation KJ_UNIQUE_NAME(_kjLogExpectation)(::kj::LogSeverity::level, substring)
// Expects that a log message with the given level and substring text will be printed within
// the current scope. This message will not cause the test to fail, even if it is an error.

// =======================================================================================

namespace _ {  // private

bool expectExit(Maybe<int> statusCode, FunctionParam<void()> code) noexcept;
// Expects that the given code will exit with a given statusCode.
// The test will fork() and run in a subprocess. On Windows, where fork() is not available,
// this always returns true.

bool expectSignal(Maybe<int> signal, FunctionParam<void()> code) noexcept;
// Expects that the given code will trigger a signal.
// The test will fork() and run in a subprocess. On Windows, where fork() is not available,
// this always returns true.
// Resets signal handlers to default prior to running the code in the child process.

class LogExpectation: public ExceptionCallback {
public:
  LogExpectation(LogSeverity severity, StringPtr substring);
  ~LogExpectation();

  void logMessage(LogSeverity severity, const char* file, int line, int contextDepth,
                  String&& text) override;

private:
  LogSeverity severity;
  String substring;
  bool seen;
  UnwindDetector unwindDetector;
};

}  // namespace _ (private)
}  // namespace kj

KJ_END_HEADER
