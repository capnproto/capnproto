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

#include "exception.h"
#include "debug.h"
#include "main.h"
#include "thread.h"
#include <kj/compat/gtest.h>
#include <atomic>
#include <stdexcept>
#include <stdint.h>
#include <signal.h>

#if KJ_HAS_LIBDL
#include "io.h"
#include "vector.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace kj {
namespace _ {  // private
namespace {

#if !_WIN32
void traceFromSignal(int) {
  void* traceSpace[32]{};
  getStackTrace(traceSpace, 0);
}

KJ_TEST("crash handler stack trace is signal-safe") {
  // The test runner installs the crash handler, which must initialize getStackTrace() up front.
  struct sigaction action = {};
  action.sa_handler = &traceFromSignal;
  KJ_SYSCALL(sigaction(SIGUSR1, &action, nullptr));

  // TSan reports any allocation made by getStackTrace() while handling this signal.
  KJ_SYSCALL(raise(SIGUSR1));
}

std::atomic<uint> signalTraceCount = 0;

void countTraceFromSignal(int) {
  void* traceSpace[32]{};
  getStackTrace(traceSpace, 0);
  signalTraceCount.fetch_add(1, std::memory_order_release);
}

KJ_TEST("stack trace from a signal that interrupted a stack trace") {
  // A crash handler traces whatever its thread was doing, which is often taking a stack trace for
  // an exception. Under ASan, backtrace()'s interceptor would then spin forever on a lock that the
  // interrupted thread holds. (TSan delivers SIGUSR2 only once the thread leaves its runtime, so
  // there this passes either way.)
  struct sigaction action = {};
  action.sa_handler = &countTraceFromSignal;
  KJ_SYSCALL(sigaction(SIGUSR2, &action, nullptr));
  signalTraceCount = 0;

  std::atomic<bool> done = false;
  Thread tracer([&]() {
    while (!done.load(std::memory_order_relaxed)) {
      void* traceSpace[32]{};
      getStackTrace(traceSpace, 0);
    }
  });
  KJ_DEFER(done = true);

  // If the handler deadlocks, this hangs until the test times out. Failing sooner doesn't help:
  // reporting the failure would need the same lock.
  for (uint i: kj::zeroTo(10000)) {
    tracer.sendSignal(SIGUSR2);
    while (signalTraceCount.load(std::memory_order_acquire) == i) {}
  }
}
#endif

TEST(Exception, TrimSourceFilename) {
#if _WIN32
  EXPECT_TRUE(trimSourceFilename(__FILE__) == "kj/exception-test.c++" ||
              trimSourceFilename(__FILE__) == "kj\\exception-test.c++");
#else
  EXPECT_EQ(trimSourceFilename(__FILE__), "kj/exception-test.c++");
#endif

  // Everything up to the last root at the start of a directory name is removed.
  KJ_EXPECT(trimSourceFilename("src/kj/foo.c++") == "kj/foo.c++");
  KJ_EXPECT(trimSourceFilename("/home/me/src/capnp/src/kj/foo.c++") == "kj/foo.c++");
  KJ_EXPECT(trimSourceFilename("bazel-out/k8-opt/bin/src/kj/foo.h") == "kj/foo.h");
  KJ_EXPECT(trimSourceFilename("ekam-provider/canonical/kj/foo.c++") == "kj/foo.c++");
  KJ_EXPECT(trimSourceFilename("x/ekam-provider/c++header/kj/foo.h") == "kj/foo.h");
  KJ_EXPECT(trimSourceFilename("tmp/src/foo.c++") == "foo.c++");
  KJ_EXPECT(trimSourceFilename("src/tmp") == "tmp");
  KJ_EXPECT(trimSourceFilename("src/") == "");
  KJ_EXPECT(trimSourceFilename("src//kj/foo.c++") == "/kj/foo.c++");

  // Roots that aren't at the start of a directory name, or are incomplete, are kept.
  KJ_EXPECT(trimSourceFilename("foo/mysrc/bar.c++") == "foo/mysrc/bar.c++");
  KJ_EXPECT(trimSourceFilename("foo/src") == "foo/src");
  KJ_EXPECT(trimSourceFilename("foo/") == "foo/");
  KJ_EXPECT(trimSourceFilename("foo.c++") == "foo.c++");
  KJ_EXPECT(trimSourceFilename("") == "");
}

TEST(Exception, RunCatchingExceptions) {
  Maybe<Exception> e = kj::runCatchingExceptions([&]() {
    KJ_FAIL_ASSERT("foo");
  });

  KJ_IF_SOME(ex, e) {
    EXPECT_EQ("foo", ex.getDescription());
  } else {
    ADD_FAILURE() << "Expected exception";
  }
}

TEST(Exception, RunCatchingExceptionsStdException) {
  Maybe<Exception> e = kj::runCatchingExceptions([&]() {
    throw std::logic_error("foo");
  });

  KJ_IF_SOME(ex, e) {
    EXPECT_EQ("std::exception: foo", ex.getDescription());
  } else {
    ADD_FAILURE() << "Expected exception";
  }
}

TEST(Exception, RunCatchingExceptionsOtherException) {
  Maybe<Exception> e = kj::runCatchingExceptions([&]() {
    throw 123;
  });

  KJ_IF_SOME(ex, e) {
#if __GNUC__ && !KJ_NO_RTTI
    EXPECT_EQ("unknown non-KJ exception of type: int", ex.getDescription());
#else
    EXPECT_EQ("unknown non-KJ exception", ex.getDescription());
#endif
  } else {
    ADD_FAILURE() << "Expected exception";
  }
}

class ThrowingDestructor: public UnwindDetector {
public:
  ~ThrowingDestructor() noexcept(false) {
    catchExceptionsIfUnwinding([]() {
      KJ_FAIL_ASSERT("this is a test, not a real bug");
    });
  }
};

TEST(Exception, UnwindDetector) {
  // If no other exception is happening, ThrowingDestructor's destructor throws one.
  Maybe<Exception> e = kj::runCatchingExceptions([&]() {
    ThrowingDestructor t;
  });

  KJ_IF_SOME(ex, e) {
    EXPECT_EQ("this is a test, not a real bug", ex.getDescription());
  } else {
    ADD_FAILURE() << "Expected exception";
  }

  // If another exception is happening, ThrowingDestructor's destructor's exception is squelched.
  e = kj::runCatchingExceptions([&]() {
    ThrowingDestructor t;
    KJ_FAIL_ASSERT("baz");
  });

  KJ_IF_SOME(ex, e) {
    EXPECT_EQ("baz", ex.getDescription());
  } else {
    ADD_FAILURE() << "Expected exception";
  }
}

void throwTestExceptionIf(bool shouldThrow) {
  if (shouldThrow) KJ_FAIL_ASSERT("this is a test, not a real bug");
}

struct DestructorUsingLogExceptionsIfUnwinding {
  bool& reachedEnd;
  bool shouldThrow;

  DestructorUsingLogExceptionsIfUnwinding(bool& reachedEnd, bool shouldThrow = true)
      : reachedEnd(reachedEnd), shouldThrow(shouldThrow) {}

  ~DestructorUsingLogExceptionsIfUnwinding() noexcept(false) {
    KJ_DTOR_CALL(throwTestExceptionIf(shouldThrow));
    reachedEnd = true;
  }
};

KJ_TEST("logExceptionsIfUnwinding() runs the function normally if it doesn't throw") {
  bool reachedEnd = false;
  {
    DestructorUsingLogExceptionsIfUnwinding d(reachedEnd, false);
  }
  KJ_EXPECT(reachedEnd);

  // Also while unwinding.
  reachedEnd = false;
  KJ_EXPECT_THROW_MESSAGE("primary exception", {
    DestructorUsingLogExceptionsIfUnwinding d(reachedEnd, false);
    KJ_FAIL_ASSERT("primary exception");
  });
  KJ_EXPECT(reachedEnd);
}

KJ_TEST("logExceptionsIfUnwinding() propagates exceptions if not unwinding") {
  bool reachedEnd = false;
  KJ_EXPECT_THROW_MESSAGE("this is a test, not a real bug", {
    DestructorUsingLogExceptionsIfUnwinding d(reachedEnd);
  });
  KJ_EXPECT(!reachedEnd);
}

KJ_TEST("logExceptionsIfUnwinding() logs exceptions if unwinding") {
  bool reachedEnd = false;
  {
    KJ_EXPECT_LOG(ERROR, "this is a test, not a real bug");
    KJ_EXPECT_THROW_MESSAGE("primary exception", {
      DestructorUsingLogExceptionsIfUnwinding d(reachedEnd);
      KJ_FAIL_ASSERT("primary exception");
    });
  }
  // The rest of the destructor ran after the exception was logged.
  KJ_EXPECT(reachedEnd);
}

KJ_TEST("logExceptionsIfUnwinding() stops running the function at the first exception") {
  bool reachedSecond = false;
  bool reachedAfter = false;
  {
    KJ_EXPECT_LOG(ERROR, "first");
    KJ_EXPECT_THROW_MESSAGE("primary exception", {
      KJ_DEFER({
        kj::logExceptionsIfUnwinding([&]() {
          KJ_FAIL_ASSERT("first");
          reachedSecond = true;
        });
        reachedAfter = true;
      });
      KJ_FAIL_ASSERT("primary exception");
    });
  }
  KJ_EXPECT(!reachedSecond);
  KJ_EXPECT(reachedAfter);
}

KJ_TEST("throwExceptionUnlessUnwinding() throws if not unwinding") {
  bool reachedEnd = false;
  KJ_EXPECT_THROW_MESSAGE("secondary", {
    KJ_DEFER({
      kj::throwExceptionUnlessUnwinding(KJ_EXCEPTION(FAILED, "secondary"));
      reachedEnd = true;
    });
  });
  KJ_EXPECT(!reachedEnd);
}

KJ_TEST("throwExceptionUnlessUnwinding() logs and returns if unwinding") {
  bool reachedEnd = false;
  {
    KJ_EXPECT_LOG(ERROR, "secondary");
    KJ_EXPECT_THROW_MESSAGE("primary exception", {
      KJ_DEFER({
        kj::throwExceptionUnlessUnwinding(KJ_EXCEPTION(FAILED, "secondary"));
        reachedEnd = true;
      });
      KJ_FAIL_ASSERT("primary exception");
    });
  }
  KJ_EXPECT(reachedEnd);
}

#if defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION) || \
    KJ_HAS_COMPILER_FEATURE(address_sanitizer) || \
    defined(__SANITIZE_ADDRESS__)
// The implementation skips this check in these cases.
#else
#if !__MINGW32__  // Inexplicably crashes when exception is thrown from constructor.
TEST(Exception, ExceptionCallbackMustBeOnStack) {
  KJ_EXPECT_THROW_MESSAGE("must be allocated on the stack", new ExceptionCallback);
}
#endif
#endif  // !__MINGW32__

KJ_TEST("throwFatalException() is the same as throwException()") {
  // TODO(cleanup): Remove along with the deprecated throwFatalException().
  class Callback: public ExceptionCallback {
  public:
    uint count = 0;
    void onException(Exception&& e) override {
      ++count;
      next.onException(kj::mv(e));
    }
  };

  Callback callback;
  KJ_EXPECT_THROW_MESSAGE("foo", throwFatalException(KJ_EXCEPTION(FAILED, "foo")));
  KJ_EXPECT(callback.count == 1);
}

TEST(Exception, ScopeSuccessFail) {
  bool success = false;
  bool failure = false;

  {
    KJ_ON_SCOPE_SUCCESS(success = true);
    KJ_ON_SCOPE_FAILURE(failure = true);

    EXPECT_FALSE(success);
    EXPECT_FALSE(failure);
  }

  EXPECT_TRUE(success);
  EXPECT_FALSE(failure);

  success = false;
  failure = false;

  try {
    KJ_ON_SCOPE_SUCCESS(success = true);
    KJ_ON_SCOPE_FAILURE(failure = true);

    EXPECT_FALSE(success);
    EXPECT_FALSE(failure);

    throw 1;
  } catch (int) {}

  EXPECT_FALSE(success);
  EXPECT_TRUE(failure);
}

#if __GNUG__ || defined(__clang__)
kj::String testStackTrace() __attribute__((noinline));
#elif _MSC_VER
__declspec(noinline) kj::String testStackTrace();
#endif

kj::String testStackTrace() {
  // getStackTrace() normally skips its immediate caller, so we wrap it in another layer.
  return getStackTrace();
}

KJ_NOINLINE void checkStackTraceCallerFrames(uint depth) {
  if (depth > 0) {
    // The checks after recursion keep these frames live, exercising heap-backed stack capture.
    checkStackTraceCallerFrames(depth - 1);
  }

  auto expectedCallerFrame = KJ_CALLING_ADDRESS();
  for (size_t ignoreCount: kj::zeroTo(2)) {
    void* space[32]{};
    auto trace = getStackTrace(space, ignoreCount);
    auto allocatedTrace = getStackTrace(ignoreCount);

    if (isStackTraceSupported()) {
      auto callerIndex = 1 - ignoreCount;
      KJ_ASSERT(trace.size() > callerIndex, depth, ignoreCount);
      KJ_EXPECT(trace[callerIndex] == expectedCallerFrame, depth, ignoreCount);
      KJ_ASSERT(allocatedTrace.size() > callerIndex, depth, ignoreCount);
      KJ_EXPECT(allocatedTrace[callerIndex] == expectedCallerFrame, depth, ignoreCount);
    } else {
      KJ_EXPECT(trace.size() == 0);
      KJ_EXPECT(allocatedTrace.size() == 0);
    }
  }
}

KJ_TEST("getStackTrace() ignores requested caller frames") {
  checkStackTraceCallerFrames(0);
}

KJ_TEST("getStackTrace() ignores requested caller frames in deep traces") {
  checkStackTraceCallerFrames(64);
}

KJ_TEST("getStackTrace() handles exhausted buffers and caller frames") {
  void* space[32]{};
  KJ_EXPECT(getStackTrace(nullptr, 0).size() == 0);
  KJ_EXPECT(getStackTrace(kj::arrayPtr(space).first(1), 0).size() == 0);
  KJ_EXPECT(getStackTrace(space, kj::maxValue).size() == 0);
  KJ_EXPECT(getStackTrace(kj::maxValue).size() == 0);
}

KJ_TEST("getStackTrace() does not capture into an empty buffer") {
  class CountingCallback: public ExceptionCallback {
  public:
    StackTraceMode stackTraceMode() override {
      ++calls;
      return StackTraceMode::FULL;
    }

    uint calls = 0;
  } callback;

  void* space[32]{};
  getStackTrace(space, 0);
  KJ_EXPECT(callback.calls == 1);

  // Both null and non-null empty slices must return before consulting the callback or passing
  // a zero-capacity buffer to the platform unwinder (which can trip UBSan downstream).
  KJ_EXPECT(getStackTrace(nullptr, 0).size() == 0);
  KJ_EXPECT(getStackTrace(kj::arrayPtr(space).first(0), 0).size() == 0);
  KJ_EXPECT(callback.calls == 1);
}

KJ_TEST("getStackTrace() returns correct line number, not line + 1") {
  // Backtraces normally produce the return address of each stack frame, but that's usually the
  // address immediately after the one that made the call. As a result, it used to be that stack
  // traces often pointed to the line after the one that made a call, which was confusing. This
  // checks that this bug is fixed.
  //
  // This is not a very robust test, because:
  // 1) Since symbolic stack traces are not available in many situations (e.g. release builds
  //    lacking debug symbols, systems where addr2line isn't present, etc.), we only check that
  //    the stack trace does *not* contain the *wrong* value, rather than checking that it does
  //    contain the right one.
  // 2) This test only detects the problem if the call instruction to testStackTrace() is the
  //    *last* instruction attributed to its line of code. Whether or not this is true seems to be
  //    dependent on obscure compiler behavior. For example, below, it could only be the case if
  //    RVO is applied -- but in my testing, RVO does seem to be applied here. I tried several
  //    variations involving passing via an output parameter or a global variable rather than
  //    returning, but found some variations detected the problem and others didn't, essentially
  //    at random.

  auto trace = testStackTrace();
  auto wrong = kj::str("exception-test.c++:", __LINE__);

  KJ_ASSERT(!trace.contains(wrong), trace, wrong);
}

KJ_TEST("InFlightExceptionIterator works") {
  bool caught = false;
  try {
    KJ_DEFER({
      try {
        KJ_FAIL_ASSERT("bar");
      } catch (const kj::Exception& e) {
        InFlightExceptionIterator iter;
        KJ_IF_SOME(e2, iter.next()) {
          KJ_EXPECT(&e2 == &e, e2.getDescription());
        } else {
          KJ_FAIL_EXPECT("missing first exception");
        }

        KJ_IF_SOME(e2, iter.next()) {
          KJ_EXPECT(e2.getDescription() == "foo", e2.getDescription());
        } else {
          KJ_FAIL_EXPECT("missing second exception");
        }

        KJ_EXPECT(iter.next() == kj::none, "more than two exceptions");

        caught = true;
      }
    });
    KJ_FAIL_ASSERT("foo");
  } catch (const kj::Exception& e) {
    // expected
  }

  KJ_EXPECT(caught);
}

KJ_TEST("computeRelativeTrace") {
  auto testCase = [](uint expectedPrefix,
                     ArrayPtr<const uintptr_t> trace, ArrayPtr<const uintptr_t> relativeTo) {
    auto tracePtr = KJ_MAP(x, trace) { return (void*)x; };
    auto relativeToPtr = KJ_MAP(x, relativeTo) { return (void*)x; };

    auto result = computeRelativeTrace(tracePtr, relativeToPtr);
    KJ_EXPECT(result.begin() == tracePtr.begin());

    KJ_EXPECT(result.size() == expectedPrefix, trace, relativeTo, result);
  };

  testCase(8,
      {1, 2, 3, 4, 5, 6, 7, 8},
      {8, 7, 6, 5, 4, 3, 2, 1});

  testCase(5,
      {1, 2, 3, 4, 5, 6, 7, 8},
      {8, 7, 6, 5, 5, 6, 7, 8});

  testCase(5,
      {1, 2, 3, 4, 5, 6, 7, 8, 9, 10},
      {8, 7, 6, 5, 5, 6, 7, 8});

  testCase(5,
      {1, 2, 3, 4, 5, 6, 7, 8, 6, 7, 8},
      {8, 7, 6, 5, 5, 6, 7, 8});

  testCase(9,
      {1, 2, 3, 4, 5, 6, 7, 8, 5, 5, 6, 7, 8},
      {8, 7, 6, 5, 5, 6, 7, 8});

  testCase(5,
      {1, 2, 3, 4, 5, 5, 6, 7, 8, 5, 6, 7, 8},
      {8, 7, 6, 5, 5, 6, 7, 8});

  testCase(5,
      {1, 2, 3, 4, 5, 6, 7, 8},
      {8, 7, 6, 5, 5, 6, 7, 8, 7, 8});

  testCase(5,
      {1, 2, 3, 4, 5, 6, 7, 8},
      {8, 7, 6, 5, 6, 7, 8, 7, 8});
}

KJ_TEST("exception text lists only detail IDs before remote and local traces") {
  kj::Exception e(kj::Exception::Type::FAILED, "foo.c++", 123, kj::str("oops"));
  e.setRemoteTrace(kj::str("somewhere"));
  e.setDetail(0x9105d6f8d669cc61ull, kj::heapArray("private payload"_kjb));
  e.setDetail(0xabcdef, kj::heapArray<kj::byte>(0));

  KJ_EXPECT(kj::str(e) == "foo.c++:123: failed: oops\n"
                          "details: 0x9105d6f8d669cc61 0x0000000000abcdef\nremote: somewhere");
  e.addTrace(reinterpret_cast<void*>(uintptr_t(1)));
  KJ_EXPECT(kj::str(e).startsWith("foo.c++:123: failed: oops\n"
                                  "details: 0x9105d6f8d669cc61 0x0000000000abcdef\n"
                                  "remote: somewhere\nstack: "));
}

KJ_TEST("exception text without details has no extra line") {
  kj::Exception e(kj::Exception::Type::FAILED, "foo.c++", 123, kj::str("oops"));
  KJ_EXPECT(kj::str(e) == "foo.c++:123: failed: oops");
  e.setRemoteTrace(kj::str("somewhere"));
  KJ_EXPECT(kj::str(e) == "foo.c++:123: failed: oops\nremote: somewhere");
}

KJ_TEST("exception details") {
  kj::Exception e = KJ_EXCEPTION(FAILED, "foo");

  e.setDetail(123, kj::heapArray("foo"_kjb));
  e.setDetail(456, kj::heapArray("bar"_kjb));

  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e.getDetail(123)).asChars()) == "foo");
  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e.getDetail(456)).asChars()) == "bar");
  KJ_EXPECT(e.getDetail(789) == kj::none);

  kj::Exception e2 = e.clone();
  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e2.getDetail(123)).asChars()) == "foo");
  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e2.getDetail(456)).asChars()) == "bar");
  KJ_EXPECT(e2.getDetail(789) == kj::none);

  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e2.releaseDetail(123)).asChars()) == "foo");
  KJ_EXPECT(e2.getDetail(123) == kj::none);
  KJ_EXPECT(kj::str(KJ_ASSERT_NONNULL(e2.getDetail(456)).asChars()) == "bar");
}

KJ_TEST("Maybe<Exception> move-assignment is safe when this owns other") {
  // Test that move-assignment works correctly when `other` is inside `this`'s value.
  // An Exception can own another Exception via a detail array with attach().
  //
  // This scenario is extremely contrived and almost certainly won't happen in practice,
  // but we're testing for good measure.

  // Create an inner exception that we'll attach to the outer one
  Own<Exception> innerOwn = heap<Exception>(Exception::Type::FAILED, __FILE__, __LINE__,
      str("inner exception"));
  Exception& inner = *innerOwn;

  // Create an outer exception and attach the inner one to a detail
  Maybe<Exception> outer = KJ_EXCEPTION(FAILED, "outer exception");
  auto detailArray = heapArray<byte>(0).attach(kj::mv(innerOwn));
  KJ_ASSERT_NONNULL(outer).setDetail(123, kj::mv(detailArray));

  // Now `inner` is owned by outer's detail. Verify we can still access it.
  KJ_EXPECT(inner.getDescription() == "inner exception");

  // Move-assign outer from inner. Without a correctly implemented assignment operator, this
  // would be use-after-free because outer would be destroyed (freeing inner) before inner
  // is accessed.
  outer = kj::mv(inner);

  KJ_EXPECT(outer != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(outer).getDescription() == "inner exception");
}

KJ_TEST("clone") {
  auto e = new kj::Exception(kj::Exception::Type::FAILED, kj::str("src/bar.cc"),
                             35, kj::str("test_exception"));
  KJ_EXPECT(e->getFile() == "bar.cc"_kj);
  KJ_EXPECT(e->getLine() == 35);
  KJ_EXPECT(e->getDescription() == "test_exception"_kj);

  auto e1 = e->clone();
  delete e;

  KJ_EXPECT(e1.getFile() == "bar.cc"_kj);
  KJ_EXPECT(e1.getLine() == 35);
  KJ_EXPECT(e1.getDescription() == "test_exception"_kj);
}

KJ_TEST("KJ_TRY/KJ_CATCH basic functionality") {
  bool caughtException = false;

  KJ_TRY {
    KJ_FAIL_ASSERT("test exception");
  } KJ_CATCH(e) {
    caughtException = true;
    KJ_EXPECT(e.getDescription() == "test exception");
    KJ_EXPECT(e.getType() == kj::Exception::Type::FAILED);
  }

  KJ_EXPECT(caughtException);
}

KJ_TEST("KJ_TRY/KJ_CATCH with no exception") {
  bool handlerCalled = false;
  bool tryBlockCompleted = false;

  KJ_TRY {
    tryBlockCompleted = true;
  } KJ_CATCH(_) {
    handlerCalled = true;
  }

  KJ_EXPECT(tryBlockCompleted);
  KJ_EXPECT(!handlerCalled);
}

KJ_TEST("KJ_TRY/KJ_CATCH with std::exception") {
  bool caughtException = false;

  KJ_TRY {
    throw std::runtime_error("std exception test");
  } KJ_CATCH(e) {
    caughtException = true;
    KJ_EXPECT(e.getDescription().contains("std::exception: std exception test"));
  }

  KJ_EXPECT(caughtException);
}

KJ_TEST("KJ_TRY/KJ_CATCH with multiple statements") {
  bool caughtException = false;
  int value = 0;

  KJ_TRY {
    value = 42;
    KJ_FAIL_ASSERT("delayed exception");
  } KJ_CATCH(e) {
    caughtException = true;
    KJ_EXPECT(e.getDescription() == "delayed exception");
    KJ_EXPECT(value == 42);
  }

  KJ_EXPECT(caughtException);
  KJ_EXPECT(value == 42);
}

KJ_TEST("KJ_TRY/KJ_CATCH handler can access variables") {
  int handlerValue = 0;
  bool caughtException = false;

  KJ_TRY {
    KJ_FAIL_ASSERT("handler test");
  } KJ_CATCH(ex) {
    caughtException = true;
    handlerValue = 123;
    KJ_EXPECT(ex.getDescription() == "handler test");
  }

  KJ_EXPECT(caughtException);
  KJ_EXPECT(handlerValue == 123);
}

KJ_TEST("KJ_TRY/KJ_CATCH nested usage") {
  bool outerCaught = false;
  bool innerCaught = false;

  KJ_TRY {
    KJ_TRY {
      KJ_FAIL_ASSERT("inner exception");
    } KJ_CATCH(innerEx) {
      innerCaught = true;
      KJ_EXPECT(innerEx.getDescription() == "inner exception");
      KJ_FAIL_ASSERT("outer exception");
    }
  } KJ_CATCH(outerEx) {
    outerCaught = true;
    KJ_EXPECT(outerEx.getDescription() == "outer exception");
  }

  KJ_EXPECT(innerCaught);
  KJ_EXPECT(outerCaught);
}

KJ_TEST("KJ_TRY/KJ_CATCH with different exception types") {
  bool disconnectedCaught = false;
  bool overloadedCaught = false;

  KJ_TRY {
    throw KJ_EXCEPTION(DISCONNECTED, "test disconnection");
  } KJ_CATCH(e1) {
    disconnectedCaught = true;
    KJ_EXPECT(e1.getType() == kj::Exception::Type::DISCONNECTED);
    KJ_EXPECT(e1.getDescription() == "test disconnection");
  }

  KJ_TRY {
    throw KJ_EXCEPTION(OVERLOADED, "test overloaded");
  } KJ_CATCH(e2) {
    overloadedCaught = true;
    KJ_EXPECT(e2.getType() == kj::Exception::Type::OVERLOADED);
    KJ_EXPECT(e2.getDescription() == "test overloaded");
  }

  KJ_EXPECT(disconnectedCaught);
  KJ_EXPECT(overloadedCaught);
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch") {
  bool kjCaught = false;
  bool stdCaught = false;

  try {
    KJ_TRY {
      KJ_FAIL_ASSERT("inner kj exception");
    } KJ_CATCH(e) {
      kjCaught = true;
      KJ_EXPECT(e.getDescription() == "inner kj exception");
    }
  } catch (const kj::Exception& e) {
    stdCaught = true;
    KJ_FAIL_EXPECT("should not reach outer catch");
  }

  KJ_EXPECT(kjCaught);
  KJ_EXPECT(!stdCaught);
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch with uncaught exception") {
  bool kjCaught = false;
  bool stdCaught = false;

  try {
    KJ_TRY {
      // This should not throw
      int x = 42;
      (void)x;
    } KJ_CATCH(_) {
      kjCaught = true;
      KJ_FAIL_EXPECT("handler should not be called");
    }
    // This throws after KJ_TRY/KJ_CATCH completes normally
    KJ_FAIL_ASSERT("outer exception");
  } catch (const kj::Exception& e) {
    stdCaught = true;
    KJ_EXPECT(e.getDescription() == "outer exception");
  }

  KJ_EXPECT(!kjCaught);
  KJ_EXPECT(stdCaught);
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch with std::exception") {
  bool kjCaught = false;
  bool stdCaught = false;

  try {
    KJ_TRY {
      throw std::logic_error("std exception in KJ_TRY/KJ_CATCH");
    } KJ_CATCH(e) {
      kjCaught = true;
      KJ_EXPECT(e.getDescription().contains("std::exception: std exception in KJ_TRY/KJ_CATCH"));
    }
  } catch (const std::exception& e) {
    stdCaught = true;
    KJ_FAIL_EXPECT("should not reach outer catch");
  }

  KJ_EXPECT(kjCaught);
  KJ_EXPECT(!stdCaught);
}

KJ_TEST("KJ_TRY/KJ_CATCH does not catch CanceledException") {
  bool kjCatchCalled = false;
  bool outerCatchCalled = false;

  try {
    KJ_TRY {
      throw kj::CanceledException();
    } KJ_CATCH(_) {
      kjCatchCalled = true;
      KJ_FAIL_EXPECT("KJ_CATCH should not handle CanceledException");
    }
  } catch (const kj::CanceledException&) {
    outerCatchCalled = true;
  }

  KJ_EXPECT(!kjCatchCalled);
  KJ_EXPECT(outerCatchCalled);
}

KJ_TEST("KJ_TRY/KJ_CATCH does not catch CleanShutdownException") {
  bool kjCatchCalled = false;
  bool outerCatchCalled = false;

  try {
    KJ_TRY {
      throw kj::TopLevelProcessContext::CleanShutdownException{42};
    } KJ_CATCH(_) {
      kjCatchCalled = true;
      KJ_FAIL_EXPECT("KJ_CATCH should not handle CleanShutdownException");
    }
  } catch (const kj::TopLevelProcessContext::CleanShutdownException& e) {
    outerCatchCalled = true;
    KJ_EXPECT(e.exitCode == 42);
  }

  KJ_EXPECT(!kjCatchCalled);
  KJ_EXPECT(outerCatchCalled);
}

KJ_TEST("addTrace grows dynamically") {
  kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("test"));

  for (int i = 0; i < 100; i++) {
    e.addTrace(reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
  }

  auto trace = e.getStackTrace();
  KJ_EXPECT(trace.size() == 100);
  for (int i = 0; i < 100; i++) {
    KJ_EXPECT(trace[i] == reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
  }
}

KJ_TEST("extendTrace appends stack frames") {
  kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("test"));

  // Add some initial trace entries.
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x1)));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x2)));
  KJ_EXPECT(e.getStackTrace().size() == 2);

  // extendTrace should append current stack frames when supported by the platform.
  e.extendTrace(0);
  if (kj::isStackTraceSupported()) {
    KJ_EXPECT(e.getStackTrace().size() > 2);
  } else {
    KJ_EXPECT(e.getStackTrace().size() == 2);
  }

  // The first two entries should still be our original ones.
  KJ_EXPECT(e.getStackTrace()[0] == reinterpret_cast<void*>(uintptr_t(0x1)));
  KJ_EXPECT(e.getStackTrace()[1] == reinterpret_cast<void*>(uintptr_t(0x2)));
}


KJ_TEST("extendTrace honors frame limit") {
  kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("test"));

  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x1)));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x2)));
  e.extendTrace(0, 3);

  // Stack traces may not be supported on this platform. If they are, exactly three frames should
  // have been appended.
  KJ_EXPECT(e.getStackTrace().size() == 2 || e.getStackTrace().size() == 5,
      e.getStackTrace().size());
}

KJ_TEST("truncateCommonTrace removes common suffix") {
  kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("test"));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x1)));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x2)));
  KJ_EXPECT(e.getStackTrace().size() == 2);

  e.extendTrace(1);
  auto extendedSize = e.getStackTrace().size();

  // Stack traces may not be supported on this platform.
  if (!kj::isStackTraceSupported()) {
    KJ_EXPECT(extendedSize == 2);
    return;
  }
  KJ_EXPECT(extendedSize > 2);

  // truncateCommonTrace should remove the frames shared with our current stack.
  e.truncateCommonTrace();
  KJ_EXPECT(e.getStackTrace().size() == 2);

  KJ_EXPECT(e.getStackTrace()[0] == reinterpret_cast<void*>(uintptr_t(0x1)));
  KJ_EXPECT(e.getStackTrace()[1] == reinterpret_cast<void*>(uintptr_t(0x2)));
}

KJ_TEST("truncateCommonTrace is no-op without extendTrace") {
  kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("test"));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x1)));
  e.addTrace(reinterpret_cast<void*>(uintptr_t(0x2)));

  e.truncateCommonTrace();
  KJ_EXPECT(e.getStackTrace().size() == 2);
  KJ_EXPECT(e.getStackTrace()[0] == reinterpret_cast<void*>(uintptr_t(0x1)));
  KJ_EXPECT(e.getStackTrace()[1] == reinterpret_cast<void*>(uintptr_t(0x2)));
}

KJ_TEST("getDestructionReason returns default exception if exception wasn't thrown") {
  auto e =
      kj::getDestructionReason(nullptr, kj::Exception::Type::FAILED, __FILE__,
                               __LINE__, "default description"_kj);
  KJ_EXPECT(e.getType() == kj::Exception::Type::FAILED);
  KJ_EXPECT(e.getDescription() == "default description"_kj);
}

KJ_TEST("getDestructionReason returns thrown exception if it wasn't consumed") {
  try {
    kj::throwException(KJ_EXCEPTION(DISCONNECTED, "test exception"));
  } catch (...) {
    auto e =
        kj::getDestructionReason(nullptr, kj::Exception::Type::FAILED, __FILE__,
                                 __LINE__, "default description"_kj);
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
    KJ_EXPECT(e.getDescription() == "test exception"_kj);
  }
}

KJ_TEST("getDestructionReason returns default exception if exception was "
        "consumed") {
  try {
    kj::throwException(KJ_EXCEPTION(DISCONNECTED, "test exception"));
  } catch (...) {
    auto caughtException = kj::getCaughtExceptionAsKj();
    KJ_EXPECT(caughtException.getType() == kj::Exception::Type::DISCONNECTED);
    KJ_EXPECT(caughtException.getDescription() == "test exception"_kj);

    auto e =
        kj::getDestructionReason(nullptr, kj::Exception::Type::FAILED, __FILE__,
                                 __LINE__, "default description"_kj);
    KJ_EXPECT(e.getType() == kj::Exception::Type::FAILED);
    KJ_EXPECT(e.getDescription() == "default description"_kj);
  }
}

KJ_NOINLINE kj::Exception deepRecursion(size_t depth) {
  if (depth == 0) {
    kj::Exception e(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::str("deep"));
    e.extendTrace(0);
    return e;
  }
  auto e = deepRecursion(depth - 1);
  // If we simply return e here, compiler will apply tail call optimization and trace will be
  // short.
  e.setDescription(kj::str(e.getDescription(), "."));
  return kj::mv(e);
}

KJ_TEST("getStackTrace() grows beyond 128 frames") {
  auto e = deepRecursion(256);
  if (e.getStackTrace().size() > 0 && KJ_STACK_TRACE_MAX_SIZE > 128) {
    KJ_EXPECT(e.getStackTrace().size() > 128, e.getStackTrace().size());
  }
}

KJ_TEST("getStackTrace() honors configured maximum size") {
  auto e = deepRecursion(2048);
  KJ_EXPECT(e.getStackTrace().size() <= KJ_STACK_TRACE_MAX_SIZE, e.getStackTrace().size());
}

// =======================================================================================
// Maybe<Exception> niche optimization tests

KJ_TEST("Maybe<Exception> niche optimization") {
  // Maybe<Exception> should use niche optimization, storing Exception directly without a
  // separate bool flag. This means sizeof(Maybe<Exception>) == sizeof(Exception).
  static_assert(sizeof(Maybe<Exception>) == sizeof(Exception),
      "Maybe<Exception> should be niche-optimized to the same size as Exception");

  // Test basic Maybe<Exception> functionality with niche optimization
  {
    Maybe<Exception> empty;
    KJ_EXPECT(empty == kj::none);
  }

  {
    Maybe<Exception> m = KJ_EXCEPTION(FAILED, "test error");
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m).getDescription() == "test error");
  }

  // Test move semantics
  {
    Maybe<Exception> m1 = KJ_EXCEPTION(DISCONNECTED, "disconnect error");
    Maybe<Exception> m2 = kj::mv(m1);
    KJ_EXPECT(m1 == kj::none);  // Source should be empty after move
    KJ_EXPECT(m2 != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m2).getType() == Exception::Type::DISCONNECTED);
  }

  // Test assignment
  {
    Maybe<Exception> m;
    m = KJ_EXCEPTION(OVERLOADED, "overload error");
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m).getType() == Exception::Type::OVERLOADED);

    m = kj::none;
    KJ_EXPECT(m == kj::none);
  }
}

KJ_TEST("KJ_STRINGIFY(Exception::Type) handles out-of-range values") {
  // Valid types stringify correctly.
  KJ_EXPECT(kj::str(kj::Exception::Type::FAILED) == "failed");
  KJ_EXPECT(kj::str(kj::Exception::Type::OVERLOADED) == "overloaded");
  KJ_EXPECT(kj::str(kj::Exception::Type::DISCONNECTED) == "disconnected");
  KJ_EXPECT(kj::str(kj::Exception::Type::UNIMPLEMENTED) == "unimplemented");

  // Out-of-range type must not crash; should return "failed".
  auto bogus = static_cast<kj::Exception::Type>(99);
  KJ_EXPECT(kj::str(bogus) == "failed");

  // Maximum uint16 value (worst-case wire input from capnp enum).
  auto maxBogus = static_cast<kj::Exception::Type>(0xFFFF);
  KJ_EXPECT(kj::str(maxBogus) == "failed");
}

KJ_TEST("Exception with out-of-range type stringifies safely") {
  // Constructing a kj::Exception with an invalid type (e.g. from an unchecked wire cast)
  // must not crash when the exception is stringified.
  kj::Exception e(static_cast<kj::Exception::Type>(0xFFFF),
                  "test.c++", 42, kj::heapString("bogus type test"));
  auto s = kj::str(e);
  KJ_ASSERT(strstr(s.cStr(), "failed") != nullptr, s);
  KJ_ASSERT(strstr(s.cStr(), "bogus type test") != nullptr, s);
}

#if KJ_HAS_LIBDL
// A stand-in for llvm-symbolizer, so these tests don't depend on it being installed. If it
// inherited its pipes under any descriptor numbers other than stdin and stdout, it says so right
// away without reading its input. (It doesn't exit with an error, which would make KJ log one,
// and logging would symbolize again.) Otherwise, like llvm-symbolizer, it reads all of its input
// before writing anything, so a subprocess that inherited another one's pipe would make that one
// wait forever. (The glob is `[0-9]*` because MSVC reads a slash followed by a star as the start
// of a comment even inside a raw string, and even where `#if` leaves this code out.)
constexpr StringPtr FAKE_SYMBOLIZER = R"(#!/bin/sh
for f in /dev/fd/[0-9]*; do
  case $f in /dev/fd/0|/dev/fd/1|/dev/fd/2) continue;; esac
  if [ "$f" -ef /dev/fd/0 ] || [ "$f" -ef /dev/fd/1 ]; then echo inherited; exit 0; fi
done
cat >/dev/null
echo symbolized
)"_kj;

class FakeSymbolizer {
  // Points $LLVM_SYMBOLIZER at FAKE_SYMBOLIZER for the lifetime of the object.

public:
  FakeSymbolizer() {
    const char* tmpDir = getenv("TEST_TMPDIR");
    path = str(tmpDir != nullptr ? tmpDir : "/tmp", "/kj-fake-symbolizer.XXXXXX");
    {
      auto fd = KJ_SYSCALL_FD(mkstemp(path.begin()));
      FdOutputStream(kj::mv(fd)).write(FAKE_SYMBOLIZER.asBytes());
    }
    KJ_SYSCALL(chmod(path.cStr(), 0700));

    const char* old = getenv("LLVM_SYMBOLIZER");
    if (old != nullptr) oldValue = heapString(old);
    KJ_SYSCALL(setenv("LLVM_SYMBOLIZER", path.cStr(), true));
  }

  ~FakeSymbolizer() noexcept(false) {
    KJ_IF_SOME(old, oldValue) {
      KJ_SYSCALL(setenv("LLVM_SYMBOLIZER", old.cStr(), true));
    } else {
      KJ_SYSCALL(unsetenv("LLVM_SYMBOLIZER"));
    }
    KJ_SYSCALL(unlink(path.cStr()));
  }

private:
  String path;
  Maybe<String> oldValue;
};

class FullStackTraceCallback final: public ExceptionCallback {
public:
  StackTraceMode stackTraceMode() override { return StackTraceMode::FULL; }
};

String symbolizeOwnStackTrace() {
  void* space[8]{};
  return stringifyStackTrace(getStackTrace(space, 0));
}

KJ_TEST("stack trace symbolizer inherits its pipes only as stdin and stdout") {
  FakeSymbolizer symbolizer;
  FullStackTraceCallback callback;
  auto result = symbolizeOwnStackTrace();
  KJ_EXPECT(result.contains("symbolized"), result);
}

KJ_TEST("stack traces can be symbolized on several threads at once") {
  // A symbolizer subprocess that inherits the pipes of another thread's subprocess holds that
  // subprocess's stdin open, so it never sees EOF. If two subprocesses do this to each other,
  // both threads hang.
  constexpr uint THREADS = 4;
  constexpr uint ROUNDS = 8;
  FakeSymbolizer symbolizer;
  std::atomic<uint> symbolized = 0;
  {
    Vector<Own<Thread>> threads;
    for (auto i KJ_UNUSED: zeroTo(THREADS)) {
      threads.add(heap<Thread>([&symbolized]() {
        FullStackTraceCallback callback;
        for (auto j KJ_UNUSED: zeroTo(ROUNDS)) {
          if (symbolizeOwnStackTrace().contains("symbolized")) ++symbolized;
        }
      }));
    }
  }
  KJ_EXPECT(symbolized == THREADS * ROUNDS, symbolized.load());
}
#endif  // KJ_HAS_LIBDL

}  // namespace
}  // namespace _ (private)
}  // namespace kj
