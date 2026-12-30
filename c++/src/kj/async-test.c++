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

#include "async.h"
#include "debug.h"
#include "kj/array.h"
#include "kj/test.h"
#include "mutex.h"
#include "thread.h"
#include <kj/compat/gtest.h>
#include <signal.h>

#if KJ_HAS_COMPILER_FEATURE(address_sanitizer) && __linux__
#include <sanitizer/asan_interface.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if !_WIN32
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#endif

#if KJ_USE_FIBERS && __linux__
#include <errno.h>
#include <ucontext.h>
#endif

namespace kj {
namespace {

#if !_MSC_VER
// TODO(msvc): GetFunctorStartAddress is not supported on MSVC currently, so skip the test.
TEST(Async, GetFunctorStartAddress) {
  EXPECT_TRUE(nullptr != _::GetFunctorStartAddress<>::apply([](){return 0;}));
}
#endif

#if KJ_USE_FIBERS
bool isLibcContextHandlingKnownBroken() {
  // manylinux2014-x86's libc implements getcontext() to fail with ENOSYS. This is flagrantly
  // against spec: getcontext() is not a syscall and is documented as never failing. Our configure
  // script cannot detect this problem because it would require actually executing code to see
  // what happens, which wouldn't work when cross-compiling. It would have been so much better if
  // they had removed the symbol from libc entirely. But as a work-around, we will skip the tests
  // when libc is broken.
#if __linux__
  static bool result = ([]() {
    ucontext_t context;
    if (getcontext(&context) < 0 && errno == ENOSYS) {
      KJ_LOG(WARNING,
          "This platform's libc is broken. Its getcontext() errors with ENOSYS. Fibers will not "
          "work, so we'll skip the tests, but libkj was still built with fiber support, which "
          "is broken. Please tell your libc maitnainer to remove the getcontext() function "
          "entirely rather than provide an intentionally-broken version -- that way, the "
          "configure script will detect that it should build libkj without fiber support.");
      return true;
    } else {
      return false;
    }
  })();
  return result;
#else
  return false;
#endif
}
#endif

TEST(Async, EvalVoid) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool done = false;

  Promise<void> promise = evalLater([&]() { done = true; });
  EXPECT_FALSE(done);
  promise.wait(waitScope);
  EXPECT_TRUE(done);
}

TEST(Async, EvalInt) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool done = false;

  Promise<int> promise = evalLater([&]() { done = true; return 123; });
  EXPECT_FALSE(done);
  EXPECT_EQ(123, promise.wait(waitScope));
  EXPECT_TRUE(done);
}

TEST(Async, There) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> a = 123;
  bool done = false;

  Promise<int> promise = a.then([&](int ai) { done = true; return ai + 321; });
  EXPECT_FALSE(done);
  EXPECT_EQ(444, promise.wait(waitScope));
  EXPECT_TRUE(done);
}

TEST(Async, ThereVoid) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> a = 123;
  int value = 0;

  Promise<void> promise = a.then([&](int ai) { value = ai; });
  EXPECT_EQ(0, value);
  promise.wait(waitScope);
  EXPECT_EQ(123, value);
}

TEST(Async, Exception) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater(
      [&]() -> int { KJ_FAIL_ASSERT("foo"); });
  KJ_EXPECT_THROW_MESSAGE("foo", promise.wait(waitScope));
}

TEST(Async, HandleException) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater(
      [&]() -> int { KJ_FAIL_ASSERT("foo"); });
  int line = __LINE__ - 1;

  promise = promise.then(
      [](int i) { return i + 1; },
      [&](Exception&& e) { EXPECT_EQ(line, e.getLine()); return 345; });

  EXPECT_EQ(345, promise.wait(waitScope));
}

TEST(Async, PropagateException) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater(
      [&]() -> int { KJ_FAIL_ASSERT("foo"); });
  int line = __LINE__ - 1;

  promise = promise.then([](int i) { return i + 1; });

  promise = promise.then(
      [](int i) { return i + 2; },
      [&](Exception&& e) { EXPECT_EQ(line, e.getLine()); return 345; });

  EXPECT_EQ(345, promise.wait(waitScope));
}

TEST(Async, PropagateExceptionTypeChange) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater(
      [&]() -> int { KJ_FAIL_ASSERT("foo"); });
  int line = __LINE__ - 1;

  Promise<StringPtr> promise2 = promise.then([](int i) -> StringPtr { return "foo"; });

  promise2 = promise2.then(
      [](StringPtr s) -> StringPtr { return "bar"; },
      [&](Exception&& e) -> StringPtr { EXPECT_EQ(line, e.getLine()); return "baz"; });

  EXPECT_EQ("baz", promise2.wait(waitScope));
}

TEST(Async, Then) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool done = false;

  Promise<int> promise = Promise<int>(123).then([&](int i) {
    done = true;
    return i + 321;
  });

  EXPECT_FALSE(done);

  EXPECT_EQ(444, promise.wait(waitScope));

  EXPECT_TRUE(done);
}

KJ_TEST("thenSelfCancelable() runs its continuation without anyone waiting on the result") {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool called = false;
  auto promise = Promise<int>(41).thenSelfCancelable([&](int value) {
    called = true;
    // A move-only result has to reach a consumer that shows up after the continuation ran.
    return kj::heap<int>(value + 1);
  });

  KJ_EXPECT(!called);
  loop.run(1);
  KJ_EXPECT(called);
  KJ_EXPECT(*promise.wait(waitScope) == 42);
}

KJ_TEST("thenSelfCancelable() flattens a promise returned by its continuation") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto promise = kj::yield().thenSelfCancelable([]() -> Promise<int> { return 123; });
  KJ_EXPECT(promise.wait(waitScope) == 123);
}

KJ_TEST("thenSelfCancelable() propagates exceptions to the returned promise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // A rejected input skips the continuation when there is no error handler.
  KJ_EXPECT_THROW_MESSAGE("input", Promise<int>(KJ_EXCEPTION(FAILED, "input"))
      .thenSelfCancelable([](int) -> int { KJ_FAIL_ASSERT("unexpected success"); })
      .wait(waitScope));

  // The error handler observes the input, not the continuation.
  KJ_EXPECT_THROW_MESSAGE("continuation", kj::yield().thenSelfCancelable([]() {
    KJ_FAIL_REQUIRE("continuation");
  }, [](Exception&&) {
    KJ_FAIL_EXPECT("unexpected rejection");
  }).wait(waitScope));

  KJ_EXPECT_THROW_MESSAGE("capture", kj::yield().thenSelfCancelable(
      [guard = kj::defer([]() { KJ_FAIL_REQUIRE("capture"); })]() {}).wait(waitScope));
}

KJ_TEST("thenSelfCancelable() error handler can recover with a plain value") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto promise = Promise<int>(KJ_EXCEPTION(FAILED, "input")).thenSelfCancelable(
      [](int) -> Promise<int> { KJ_FAIL_ASSERT("unexpected success"); },
      [value = kj::heap<int>(123)](Exception&&) { return *value; });
  KJ_EXPECT(promise.wait(waitScope) == 123);
}

KJ_TEST("thenSelfCancelable() continuation can destroy its own promise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  for (bool reject: {false, true}) {
    Promise<void> promise = nullptr;
    bool called = false;
    bool capturesReleased = false;

    auto destroySelf = [&]() {
      promise = nullptr;
      KJ_EXPECT(!capturesReleased);
      called = true;
      // With the rest of the chain gone, only the log is left to receive this.
      KJ_FAIL_REQUIRE("thrown after cancellation");
    };
    KJ_EXPECT_LOG(ERROR, "thrown after cancellation");

    auto input = reject ? Promise<void>(KJ_EXCEPTION(FAILED, "input")) : kj::yield();
    promise = input.thenSelfCancelable(
        [&, guard = kj::defer([&]() { capturesReleased = true; })]() {
      KJ_EXPECT(!reject);
      destroySelf();
    }, [&](Exception&&) {
      KJ_EXPECT(reject);
      destroySelf();
    }).then([]() {
      KJ_FAIL_EXPECT("canceled continuation ran");
    }).eagerlyEvaluate([](Exception&& e) {
      KJ_FAIL_EXPECT("canceled error handler ran", e);
    });

    loop.run();
    KJ_EXPECT(called);
    KJ_EXPECT(capturesReleased);
  }
}

KJ_TEST("thenSelfCancelable() continuation can replace its own promise and return another") {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool replacementRan = false;
  bool returnedPromiseCanceled = false;
  Promise<void> promise = nullptr;
  promise = kj::yield().thenSelfCancelable([&]() -> Promise<void> {
    promise = kj::yield().thenSelfCancelable([&]() { replacementRan = true; });
    return kj::yield().then([]() {
      KJ_FAIL_EXPECT("returned promise ran after cancellation");
    }).attach(kj::defer([&]() { returnedPromiseCanceled = true; }));
  }).then([]() {
    KJ_FAIL_EXPECT("canceled continuation ran");
  }).eagerlyEvaluate(nullptr);

  loop.run();
  KJ_EXPECT(replacementRan);
  KJ_EXPECT(returnedPromiseCanceled);
}

KJ_TEST("thenSelfCancelable() captures can replace the promise as they are destroyed") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = nullptr;
  bool replacementRan = false;
  promise = kj::yield().thenSelfCancelable([guard = kj::defer([&]() {
    promise = kj::yield().thenSelfCancelable([&]() { replacementRan = true; });
  })]() {}).then([]() {
    KJ_FAIL_EXPECT("canceled continuation ran");
  }).eagerlyEvaluate(nullptr);

  loop.run();
  KJ_EXPECT(replacementRan);
}

KJ_TEST("thenSelfCancelable() logs an exception from canceled captures being destroyed") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = nullptr;
  KJ_EXPECT_LOG(ERROR, "capture destroyed after cancellation");
  promise = kj::yield().thenSelfCancelable([&, guard = kj::defer([]() {
    KJ_FAIL_REQUIRE("capture destroyed after cancellation");
  })]() {
    promise = nullptr;
  });

  loop.run();
}

KJ_TEST("thenSelfCancelable() logs an exception that arrives after cancellation during delivery") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // In each case the promise is destroyed after the event has begun delivering its input but
  // before either continuation could run, leaving nothing to receive the exception.
  auto neverCalled = []() { KJ_FAIL_EXPECT("canceled continuation ran"); };
  auto neverHandled = [](Exception&&) { KJ_FAIL_EXPECT("canceled error handler ran"); };
  Promise<void> promise = nullptr;

  {
    // A lazy continuation ahead of thenSelfCancelable() destroys the promise, then throws.
    KJ_EXPECT_LOG(ERROR, "thrown by earlier continuation");
    promise = kj::yield().then([&]() {
      promise = nullptr;
      KJ_FAIL_REQUIRE("thrown by earlier continuation");
    }).thenSelfCancelable(neverCalled, neverHandled);
    loop.run();
  }

  {
    // The input's attachment destroys the promise, then throws from its destructor.
    KJ_EXPECT_LOG(ERROR, "thrown by input attachment");
    promise = kj::yield().attach(kj::defer([&]() {
      promise = nullptr;
      KJ_FAIL_REQUIRE("thrown by input attachment");
    })).thenSelfCancelable(neverCalled, neverHandled);
    loop.run();
  }

  {
    // The input was rejected, and its attachment destroys the promise before the error handler
    // gets the exception.
    KJ_EXPECT_LOG(ERROR, "input rejected");
    promise = Promise<void>(KJ_EXCEPTION(FAILED, "input rejected")).attach(kj::defer([&]() {
      promise = nullptr;
    })).thenSelfCancelable(neverCalled, neverHandled);
    loop.run();
  }
}

KJ_TEST("thenSelfCancelable() cancellation destroys downstream attachments immediately") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = nullptr;
  bool attached = true;
  bool called = false;
  promise = kj::yield().thenSelfCancelable([&]() {
    promise = nullptr;
    KJ_EXPECT(!attached);
    called = true;
  }).attach(kj::defer([&]() { attached = false; }));

  waitScope.poll();
  KJ_EXPECT(called);
}

KJ_TEST("thenSelfCancelable() continuation does not run once its promise is destroyed") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // The promise is destroyed either before the input is ready, or by the input's own attachment
  // after the event has already started delivering the input.
  for (bool beforeReady: {false, true}) {
    auto paf = newPromiseAndFulfiller<void>();
    bool inputDestroyed = false;
    Promise<void> promise = nullptr;
    promise = paf.promise.attach(kj::defer([&]() {
      inputDestroyed = true;
      promise = nullptr;
    })).thenSelfCancelable([]() {
      KJ_FAIL_EXPECT("canceled continuation ran");
    });

    if (beforeReady) {
      promise = nullptr;
      KJ_EXPECT(!paf.fulfiller->isWaiting());
    } else {
      paf.fulfiller->fulfill();
    }

    loop.run();
    KJ_EXPECT(inputDestroyed);
  }
}

KJ_TEST("thenSelfCancelable() cancellation disarms the event before destroying the input") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // The input is ready, so the event is already queued when the promise is destroyed. An
  // attachment that runs the event loop from its destructor must not find it there.
  bool capturesReleased = false;
  auto promise = kj::yield().attach(kj::defer([&]() {
    loop.run();
    KJ_EXPECT(!capturesReleased);
  })).thenSelfCancelable([guard = kj::defer([&]() { capturesReleased = true; })]() {
    KJ_FAIL_EXPECT("canceled continuation ran");
  });

  promise = nullptr;
  KJ_EXPECT(capturesReleased);
}

KJ_TEST("thenSelfCancelable() continuation canceling one fork branch leaves the others") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> canceledBranch = nullptr;
  auto fork = kj::yield().thenSelfCancelable([&]() {
    canceledBranch = nullptr;
    return 123;
  }).fork();
  canceledBranch = fork.addBranch().then([](int) {
    KJ_FAIL_EXPECT("canceled branch ran");
  }).eagerlyEvaluate(nullptr);

  KJ_EXPECT(fork.addBranch().wait(waitScope) == 123);
}

KJ_TEST("thenSelfCancelable() continuation can reuse storage its promise was moved out of") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> slot = nullptr;
  slot = kj::yield().thenSelfCancelable([&]() {
    slot = Promise<int>(456);
    return 123;
  });

  auto promise = kj::mv(slot);
  KJ_EXPECT(promise.wait(waitScope) == 123);
  KJ_EXPECT(slot.wait(waitScope) == 456);
}

KJ_TEST("thenSelfCancelable() can be traced while its continuation runs") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto countLines = [](StringPtr trace) {
    uint lines = 0;
    for (char c: trace) lines += c == '\n';
    return lines;
  };

  Promise<void> promise = nullptr;
  bool called = false;
  promise = kj::yield().thenSelfCancelable([&]() {
    // The input is gone by now, leaving this continuation and the one that follows it.
    KJ_EXPECT(countLines(promise.trace()) == 2);
    KJ_EXPECT(countLines(getAsyncTrace()) == 2);

    // The event trace must stop at this continuation once its consumer is destroyed.
    promise = nullptr;
    KJ_EXPECT(countLines(getAsyncTrace()) == 1);
    called = true;
  }).then([]() {}).eagerlyEvaluate(nullptr);

  loop.run();
  KJ_EXPECT(called);
}

static_assert(sizeof(TaskSlot) == sizeof(void*), "a TaskSlot is one pointer");

KJ_TEST("TaskSlot rejects a second start without disturbing the pending operation") {
  EventLoop loop;
  WaitScope waitScope(loop);
  auto paf = newPromiseAndFulfiller<Own<int>>();
  Own<int> result;
  TaskSlot task;
  KJ_EXPECT(!task.isPending());
  auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
  task.start(kj::mv(paf.promise)).then([&](Own<int>&& value) {
    KJ_EXPECT(!task.isPending());
    KJ_EXPECT(result.get() == nullptr);
    result = kj::mv(value);
  }, fail).catchAndLogExceptions();
  KJ_EXPECT(task.isPending());
  KJ_EXPECT_THROW_MESSAGE("already pending", task.start(READY_NOW).then([]() {
    KJ_FAIL_EXPECT("second task should not run");
  }, fail).catchAndLogExceptions());
  paf.fulfiller->fulfill(kj::heap<int>(123));
  KJ_EXPECT(task.isPending());
  KJ_EXPECT(result.get() == nullptr);
  loop.run();
  KJ_EXPECT(!task.isPending());
  KJ_ASSERT(result.get() != nullptr);
  KJ_EXPECT(*result == 123);
}

KJ_TEST("TaskSlot cancellation and destruction synchronously release pending or queued work") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool ready: {false, true}) {
    for (bool destroy: {false, true}) {
      auto paf = newPromiseAndFulfiller<void>();
      bool released = false;
      bool callbackDropped = false;
      auto task = kj::heap<TaskSlot>();
      auto input = paf.promise.attach(kj::defer([&]() {
        // Even cleanup that drives the loop must not dispatch the canceled event.
        loop.run();
        released = true;
      }));
      task->start(kj::mv(input)).then([guard = kj::defer([&]() { callbackDropped = true; })]() {
        KJ_FAIL_EXPECT("canceled task succeeded");
      }, [](Exception&& e) { KJ_FAIL_EXPECT(e); }).catchAndLogExceptions();
      if (ready) paf.fulfiller->fulfill();
      KJ_EXPECT(task->isPending());
      KJ_EXPECT(!released && !callbackDropped);
      if (destroy) {
        task = nullptr;
      } else {
        task->cancel();
        KJ_EXPECT(!task->isPending());
        task->cancel();
      }
      KJ_EXPECT(released && callbackDropped);
      KJ_EXPECT(!paf.fulfiller->isWaiting());
      loop.run();
    }
  }
}

KJ_TEST("TaskSlot delivery can cancel and restart without the old task clearing its replacement") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool reject: {false, true}) {
    auto first = newPromiseAndFulfiller<void>();
    auto next = newPromiseAndFulfiller<void>();
    uint deliveries = 0;
    TaskSlot task;
    auto restart = [&]() {
      KJ_EXPECT(!task.isPending());
      task.cancel();
      ++deliveries;
      auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
      task.start(READY_NOW).then([]() { KJ_FAIL_EXPECT("canceled replacement"); }, fail)
          .catchAndLogExceptions();
      task.cancel();
      task.start(kj::mv(next.promise)).then([&]() { ++deliveries; }, fail).catchAndLogExceptions();
    };
    task.start(kj::mv(first.promise)).then([&]() {
      KJ_EXPECT(!reject);
      restart();
    }, [&](Exception&& e) {
      KJ_EXPECT(reject);
      KJ_EXPECT(e.getDescription().endsWith("first failed"));
      restart();
    }).catchAndLogExceptions();
    if (reject) {
      first.fulfiller->reject(KJ_EXCEPTION(FAILED, "first failed"));
    } else {
      first.fulfiller->fulfill();
    }
    loop.run();
    KJ_EXPECT(deliveries == 1);
    KJ_EXPECT(task.isPending());
    next.fulfiller->fulfill();
    loop.run();
    KJ_EXPECT(deliveries == 2);
    KJ_EXPECT(!task.isPending());
  }
}

KJ_TEST("TaskSlot retains callbacks through slot destruction and logs exceptions from delivery") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool reject: {false, true}) {
    auto task = kj::heap<TaskSlot>();
    bool dropped = false;
    auto deliver = [&, guard = kj::defer([&]() { dropped = true; }), value = kj::heap<int>(42)]() {
      task = nullptr;
      KJ_EXPECT(!dropped);
      KJ_EXPECT(*value == 42);
      KJ_FAIL_ASSERT("delivery threw");
    };
    if (reject) {
      task->start(Promise<void>(KJ_EXCEPTION(FAILED, "rejected"))).then([]() {
        KJ_FAIL_EXPECT("expected rejection");
      }, [deliver = kj::mv(deliver)](Exception&&) { deliver(); }).catchAndLogExceptions();
    } else {
      task->start(READY_NOW).then(kj::mv(deliver), [](Exception&& e) { KJ_FAIL_EXPECT(e); })
          .catchAndLogExceptions();
    }
    KJ_ASSERT(task.get() != nullptr);
    KJ_EXPECT(task->isPending());
    KJ_EXPECT_LOG(ERROR, "delivery threw");
    loop.run();
    KJ_EXPECT(task.get() == nullptr);
    KJ_EXPECT(dropped);
  }
}

KJ_TEST("TaskSlot logs throwing callback cleanup without canceling a replacement") {
  EventLoop loop;
  WaitScope waitScope(loop);
  TaskSlot task;
  auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
  bool delivered = false;
  auto cleanup = kj::defer([&]() {
    KJ_EXPECT(task.isPending());
    KJ_FAIL_ASSERT("callback cleanup failed");
  });
  task.start(READY_NOW).then([&, guard = kj::mv(cleanup)]() {
    task.start(kj::yield()).then([&]() { delivered = true; }).catch_(fail);
  }, fail).catchAndLogExceptions();
  KJ_EXPECT_LOG(ERROR, "callback cleanup failed");
  loop.run();
  KJ_EXPECT(delivered);
  KJ_EXPECT(!task.isPending());
}

KJ_TEST("TaskSlot catch_ ignores success and hands off rejection exactly once") {
  EventLoop loop;
  WaitScope waitScope(loop);
  TaskSlot task;
  uint failures = 0;
  auto unexpected = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
  task.start(READY_NOW).catch_(unexpected);
  KJ_EXPECT(task.isPending());
  loop.run();
  KJ_EXPECT(!task.isPending());

  auto paf = newPromiseAndFulfiller<void>();
  task.start(kj::mv(paf.promise)).catch_([&, value = kj::heap<int>(42)](Exception&& e) {
    KJ_EXPECT(!task.isPending());
    KJ_EXPECT(e.getDescription().endsWith("broken"));
    KJ_EXPECT(*value == 42);
    ++failures;
    task.start(NEVER_DONE).catch_(unexpected);
  });
  KJ_EXPECT_THROW_MESSAGE("already pending", task.start(READY_NOW).catch_(unexpected));
  paf.fulfiller->reject(KJ_EXCEPTION(FAILED, "broken"));
  KJ_EXPECT(failures == 0);
  loop.run();
  KJ_EXPECT(failures == 1);
  KJ_EXPECT(task.isPending());

  task.replace(NEVER_DONE).catch_(unexpected);
  KJ_EXPECT(task.isPending());
  task.replace(Promise<void>(KJ_EXCEPTION(FAILED, "replaced failure")))
      .catch_([&](Exception&& e) {
        KJ_EXPECT(e.getDescription().endsWith("replaced failure"));
        ++failures;
      });
  loop.run();
  KJ_EXPECT(failures == 2);
  KJ_EXPECT(!task.isPending());
}

KJ_TEST("TaskSlot replacement cleanup can cancel, replace or destroy the successor") {
  EventLoop loop;
  WaitScope waitScope(loop);
  enum class Action { CANCEL, REPLACE, DESTROY };
  for (auto action: {Action::CANCEL, Action::REPLACE, Action::DESTROY}) {
    auto task = kj::heap<TaskSlot>();
    auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
    auto skipped = []() { KJ_FAIL_EXPECT("canceled delivery"); };
    bool secondDropped = false;
    uint calls = 0;
    auto first = Promise<void>(READY_NOW).attach(kj::defer([&]() {
      // The old input is already queued. Its cleanup must see the new task, not an empty slot.
      KJ_EXPECT(task->isPending());
      switch (action) {
        case Action::CANCEL: task->cancel(); break;
        case Action::REPLACE:
          task->replace(Promise<int>(42)).then([&](int value) {
            KJ_EXPECT(value == 42);
            ++calls;
          }, fail).catchAndLogExceptions();
          break;
        case Action::DESTROY: task = nullptr; break;
      }
    }));
    task->replace(kj::mv(first)).then(skipped, fail).catchAndLogExceptions();
    auto second = Promise<void>(READY_NOW).attach(kj::defer([&]() { secondDropped = true; }));
    task->replace(kj::mv(second)).then(skipped).catch_(fail);
    KJ_EXPECT(secondDropped);
    KJ_EXPECT(calls == 0);
    loop.run();
    KJ_EXPECT(calls == (action == Action::REPLACE ? 1u : 0u));
    if (task.get() != nullptr) KJ_EXPECT(!task->isPending());
  }
}

KJ_TEST("TaskSlot replacement survives a throwing cancellation and catches delivery failure") {
  EventLoop loop;
  WaitScope waitScope(loop);
  TaskSlot task;
  auto first = Promise<void>(NEVER_DONE).attach(kj::defer([]() {
    KJ_FAIL_ASSERT("cleanup failed");
  }));
  task.start(kj::mv(first)).catch_([](Exception&& e) { KJ_FAIL_EXPECT(e); });
  uint failures = 0;
  KJ_EXPECT_THROW_MESSAGE("cleanup failed",
      task.replace(Promise<int>(42))
          .then([](int value) {
            KJ_EXPECT(value == 42);
            KJ_FAIL_ASSERT("delivery failed");
          })
          .catch_([&](Exception&& e) {
            KJ_EXPECT(e.getDescription().endsWith("delivery failed"));
            ++failures;
          }));
  KJ_EXPECT(task.isPending());
  loop.run();
  KJ_EXPECT(failures == 1);
  KJ_EXPECT(!task.isPending());
}

KJ_TEST("TaskSlot follows moves before readiness and while queued") {
  EventLoop loop;
  WaitScope waitScope(loop);
  auto paf = newPromiseAndFulfiller<void>();
  auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
  TaskSlot destination;
  bool delivered = false;
  bool canceled = false;
  destination.start(Promise<void>(NEVER_DONE).attach(kj::defer([&]() {
    KJ_EXPECT(destination.isPending());
    canceled = true;
  }))).then([]() { KJ_FAIL_EXPECT("replaced task ran"); }, fail).catchAndLogExceptions();
  {
    TaskSlot source;
    source.start(kj::mv(paf.promise)).then([&]() {
      KJ_EXPECT(!destination.isPending());
      delivered = true;
    }, fail).catchAndLogExceptions();
    TaskSlot moved(kj::mv(source));
    KJ_EXPECT(!source.isPending());
    paf.fulfiller->fulfill();
    destination = kj::mv(moved);
    KJ_EXPECT(!moved.isPending());
    KJ_EXPECT(canceled);
    // Self-move-assignment must leave the pending task intact.
    TaskSlot& self = destination;
    destination = kj::mv(self);
    KJ_EXPECT(destination.isPending());
  }
  loop.run();
  KJ_EXPECT(delivered);

  // Move-assigning an empty TaskSlot cancels the pending work with an empty slot during cleanup.
  bool emptyCanceled = false;
  destination.start(Promise<void>(NEVER_DONE).attach(kj::defer([&]() {
    KJ_EXPECT(!destination.isPending());
    emptyCanceled = true;
  }))).then([]() { KJ_FAIL_EXPECT("canceled task ran"); }, fail).catchAndLogExceptions();
  destination = TaskSlot();
  KJ_EXPECT(emptyCanceled);
  KJ_EXPECT(!destination.isPending());
}

KJ_TEST("TaskSlot then().catch_() handles input and delivery failures after handoff") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool reject: {false, true}) {
    auto task = kj::heap<TaskSlot>();
    auto paf = newPromiseAndFulfiller<int>();
    uint failures = 0;
    task->start(kj::mv(paf.promise))
        .then([&](int value) {
          KJ_EXPECT(!reject && value == 42);
          KJ_EXPECT(!task->isPending());
          task = nullptr;
          KJ_FAIL_ASSERT("delivery failed");
        })
        .catch_([&](Exception&& e) {
          ++failures;
          if (reject) {
            KJ_EXPECT(!task->isPending());
            KJ_EXPECT(e.getDescription().endsWith("input failed"));
          } else {
            KJ_EXPECT(task.get() == nullptr);
            KJ_EXPECT(e.getDescription().endsWith("delivery failed"));
          }
        });
    if (reject) {
      paf.fulfiller->reject(KJ_EXCEPTION(FAILED, "input failed"));
    } else {
      paf.fulfiller->fulfill(42);
    }
    loop.run();
    KJ_EXPECT(failures == 1);
  }

  // A throwing destructor in func's captures after func succeeds is also delivered to onError.
  {
    TaskSlot task;
    bool ran = false;
    uint failures = 0;
    auto cleanup = kj::defer([]() { KJ_FAIL_ASSERT("func capture cleanup failed"); });
    task.start(Promise<int>(42))
        .then([&, guard = kj::mv(cleanup)](int value) {
          KJ_EXPECT(value == 42);
          KJ_EXPECT(!task.isPending());
          ran = true;
        })
        .catch_([&](Exception&& e) {
          KJ_EXPECT(ran);
          KJ_EXPECT(!task.isPending());
          KJ_EXPECT(e.getDescription().endsWith("func capture cleanup failed"));
          ++failures;
        });
    loop.run();
    KJ_EXPECT(ran);
    KJ_EXPECT(failures == 1);
    KJ_EXPECT(!task.isPending());
  }
}

KJ_TEST("TaskSlot yield can reschedule before throwing and replace pending work") {
  EventLoop loop;
  WaitScope waitScope(loop);
  TaskSlot task;
  uint calls = 0;
  auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };
  task.start(kj::yield())
      .then([&]() {
        KJ_EXPECT(!task.isPending());
        ++calls;
        task.start(kj::yield()).then([&]() { ++calls; }).catch_(fail);
        KJ_FAIL_ASSERT("exchange failed");
      })
      .catch_([&](Exception&& e) {
        KJ_EXPECT(e.getDescription().endsWith("exchange failed"));
        KJ_EXPECT(task.isPending());
        ++calls;
      });
  KJ_EXPECT(calls == 0);
  loop.run(1);
  KJ_EXPECT(calls == 2);
  KJ_EXPECT(task.isPending());
  // Replacing a pending yield drops the queued callback and runs only the replacement.
  task.replace(kj::yield()).then([&]() { calls += 10; }).catch_(fail);
  loop.run();
  KJ_EXPECT(calls == 12);
  KJ_EXPECT(!task.isPending());
}

KJ_TEST("TaskSlot hands off before get runs a lazy continuation") {
  EventLoop loop;
  WaitScope waitScope(loop);
  auto task = kj::heap<TaskSlot>();
  uint deliveries = 0;
  auto input = Promise<void>(READY_NOW).then([&]() {
    KJ_EXPECT(!task->isPending());
    task = nullptr;
    return 123;
  });
  task->start(kj::mv(input)).then([&](int&& result) {
    KJ_EXPECT(task.get() == nullptr);
    KJ_EXPECT(result == 123);
    ++deliveries;
  }, [](Exception&& e) { KJ_FAIL_EXPECT(e); }).catchAndLogExceptions();
  loop.run();
  KJ_EXPECT(deliveries == 1);
}

KJ_TEST("TaskSlot releases the slot before node cleanup on cancellation and completion") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool cancel: {false, true}) {
    auto next = newPromiseAndFulfiller<void>();
    uint failures = 0;
    TaskSlot task;
    auto input = Promise<void>(READY_NOW).attach(kj::defer([&]() {
      KJ_EXPECT(!task.isPending());
      task.start(kj::mv(next.promise)).then([]() { KJ_FAIL_EXPECT("unexpected delivery"); },
          [](Exception&& e) { KJ_FAIL_EXPECT(e); }).catchAndLogExceptions();
      if (!cancel) KJ_FAIL_ASSERT("node cleanup failed");
    }));
    task.start(kj::mv(input)).then([]() { KJ_FAIL_EXPECT("unexpected success"); },
        [&](Exception&& e) {
          KJ_EXPECT(e.getDescription().endsWith("node cleanup failed"));
          KJ_EXPECT(task.isPending());
          ++failures;
        }).catchAndLogExceptions();
    if (cancel) task.cancel();
    loop.run();
    KJ_EXPECT(failures == (cancel ? 0u : 1u));
    KJ_EXPECT(task.isPending());
    KJ_EXPECT(next.fulfiller->isWaiting());
    task.cancel();
    KJ_EXPECT(!next.fulfiller->isWaiting());
  }
}

KJ_TEST("TaskSlot supports async trace during delivery and cancellation") {
  EventLoop loop;
  WaitScope waitScope(loop);
  auto fail = [](Exception&& e) { KJ_FAIL_EXPECT(e); };

  {
    TaskSlot task;
    bool delivered = false;
    task.start(READY_NOW).then([&]() {
      void* space[32]{};
      auto trace = getAsyncTrace(space);
      KJ_EXPECT(trace.size() > 0);
      delivered = true;
    }, fail).catchAndLogExceptions();
    loop.run();
    KJ_EXPECT(delivered);
  }

  // Tracing from cancellation cleanup while an upstream ForkHub is firing must cope with the
  // task's input being gone.
  {
    TaskSlot task;
    bool traced = false;
    auto forked = Promise<void>(READY_NOW).then([&]() {
      task.cancel();
    }).fork();
    auto right = Promise<void>(NEVER_DONE).attach(kj::defer([&]() {
      void* space[32]{};
      auto trace = getAsyncTrace(space);
      KJ_EXPECT(trace.size() > 0);
      traced = true;
    }));
    task.start(forked.addBranch().exclusiveJoin(kj::mv(right))).then([]() {
      KJ_FAIL_EXPECT("canceled task delivered");
    }, fail).catchAndLogExceptions();
    forked.addBranch().wait(waitScope);
    KJ_EXPECT(traced);
    KJ_EXPECT(!task.isPending());
  }
}

KJ_TEST("TaskSlot final handler receives what either callback throws; its own throw is logged") {
  EventLoop loop;
  WaitScope waitScope(loop);
  for (bool reject: {false, true}) {
    TaskSlot task;
    uint failures = 0;
    auto input = reject ? Promise<int>(KJ_EXCEPTION(FAILED, "input failed")) : Promise<int>(42);
    task.start(kj::mv(input))
        .then([&](int value) {
          KJ_EXPECT(!reject && value == 42);
          KJ_FAIL_ASSERT("callback failed");
        }, [&](Exception&& e) {
          KJ_EXPECT(reject);
          KJ_EXPECT(e.getDescription().endsWith("input failed"));
          KJ_FAIL_ASSERT("errorback failed");
        })
        .catch_([&](Exception&& e) {
          KJ_EXPECT(!task.isPending());
          KJ_EXPECT(e.getDescription().endsWith(reject ? "errorback failed" : "callback failed"));
          ++failures;
          KJ_FAIL_ASSERT("final handler failed");
        });
    KJ_EXPECT_LOG(ERROR, "final handler failed");
    loop.run();
    KJ_EXPECT(failures == 1);
  }
}

KJ_TEST("TaskSlot catchAndLogExceptions() logs a rejection that no callback handles") {
  EventLoop loop;
  WaitScope waitScope(loop);
  TaskSlot task;
  task.start(Promise<int>(KJ_EXCEPTION(FAILED, "nobody handled this")))
      .then([](int) { KJ_FAIL_EXPECT("unexpected success"); })
      .catchAndLogExceptions();
  KJ_EXPECT_LOG(ERROR, "nobody handled this");
  loop.run();
  KJ_EXPECT(!task.isPending());
}

TEST(Async, Chain) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater([&]() -> int { return 123; });
  Promise<int> promise2 = evalLater([&]() -> int { return 321; });

  auto promise3 = promise.then([&](int i) {
    return promise2.then([i](int j) {
      return i + j;
    });
  });

  EXPECT_EQ(444, promise3.wait(waitScope));
}

TEST(Async, DeepChain) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = NEVER_DONE;

  // Create a ridiculous chain of promises.
  for (uint i = 0; i < 1000; i++) {
    promise = evalLater([promise=kj::mv(promise)]() mutable {
      return kj::mv(promise);
    });
  }

  loop.run();

  auto trace = promise.trace();
  uint lines = 0;
  for (char c: trace) {
    lines += c == '\n';
  }

  // Chain nodes should have been collapsed such that instead of a chain of 1000 nodes, we have
  // 2-ish nodes.  We'll give a little room for implementation freedom.
  EXPECT_LT(lines, 5);
}

TEST(Async, DeepChain2) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = nullptr;
  promise = evalLater([&]() {
    auto trace = promise.trace();
    uint lines = 0;
    for (char c: trace) {
      lines += c == '\n';
    }

    // Chain nodes should have been collapsed such that instead of a chain of 1000 nodes, we have
    // 2-ish nodes.  We'll give a little room for implementation freedom.
    EXPECT_LT(lines, 5);
  });

  // Create a ridiculous chain of promises.
  for (uint i = 0; i < 1000; i++) {
    promise = evalLater([promise=kj::mv(promise)]() mutable {
      return kj::mv(promise);
    });
  }

  promise.wait(waitScope);
}

Promise<void> makeChain(uint i) {
  if (i > 0) {
    return evalLater([i]() -> Promise<void> {
      return makeChain(i - 1);
    });
  } else {
    return NEVER_DONE;
  }
}

TEST(Async, DeepChain3) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = makeChain(1000);

  loop.run();

  auto trace = promise.trace();
  uint lines = 0;
  for (char c: trace) {
    lines += c == '\n';
  }

  // Chain nodes should have been collapsed such that instead of a chain of 1000 nodes, we have
  // 2-ish nodes.  We'll give a little room for implementation freedom.
  EXPECT_LT(lines, 5);
}

Promise<void> makeChain2(uint i, Promise<void> promise) {
  if (i > 0) {
    return evalLater([i, promise=kj::mv(promise)]() mutable -> Promise<void> {
      return makeChain2(i - 1, kj::mv(promise));
    });
  } else {
    return kj::mv(promise);
  }
}

TEST(Async, DeepChain4) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = nullptr;
  promise = evalLater([&]() {
    auto trace = promise.trace();
    uint lines = 0;
    for (char c: trace) {
      lines += c == '\n';
    }

    // Chain nodes should have been collapsed such that instead of a chain of 1000 nodes, we have
    // 2-ish nodes.  We'll give a little room for implementation freedom.
    EXPECT_LT(lines, 5);
  });

  promise = makeChain2(1000, kj::mv(promise));

  promise.wait(waitScope);
}

TEST(Async, IgnoreResult) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool done = false;

  Promise<void> promise = Promise<int>(123).then([&](int i) {
    done = true;
    return i + 321;
  }).ignoreResult();

  EXPECT_FALSE(done);

  promise.wait(waitScope);

  EXPECT_TRUE(done);
}

TEST(Async, SeparateFulfiller) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto pair = newPromiseAndFulfiller<int>();

  EXPECT_TRUE(pair.fulfiller->isWaiting());
  pair.fulfiller->fulfill(123);
  EXPECT_FALSE(pair.fulfiller->isWaiting());

  EXPECT_EQ(123, pair.promise.wait(waitScope));
}

TEST(Async, SeparateFulfillerVoid) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto pair = newPromiseAndFulfiller<void>();

  EXPECT_TRUE(pair.fulfiller->isWaiting());
  pair.fulfiller->fulfill();
  EXPECT_FALSE(pair.fulfiller->isWaiting());

  pair.promise.wait(waitScope);
}

TEST(Async, SeparateFulfillerCanceled) {
  auto pair = newPromiseAndFulfiller<void>();

  EXPECT_TRUE(pair.fulfiller->isWaiting());
  pair.promise = nullptr;
  EXPECT_FALSE(pair.fulfiller->isWaiting());
}

TEST(Async, SeparateFulfillerChained) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto pair = newPromiseAndFulfiller<Promise<int>>();
  auto inner = newPromiseAndFulfiller<int>();

  EXPECT_TRUE(pair.fulfiller->isWaiting());
  pair.fulfiller->fulfill(kj::mv(inner.promise));
  EXPECT_FALSE(pair.fulfiller->isWaiting());

  inner.fulfiller->fulfill(123);

  EXPECT_EQ(123, pair.promise.wait(waitScope));
}

TEST(Async, SeparateFulfillerDiscarded) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto pair = newPromiseAndFulfiller<void>();
  pair.fulfiller = nullptr;

  KJ_EXPECT_THROW_MESSAGE(
      "PromiseFulfiller was destroyed without fulfilling the promise",
      pair.promise.wait(waitScope));
}

TEST(Async, SeparateFulfillerDiscardedDuringUnwind) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto pair = newPromiseAndFulfiller<int>();
  kj::runCatchingExceptions([&]() {
    auto fulfillerToDrop = kj::mv(pair.fulfiller);
    kj::throwException(KJ_EXCEPTION(FAILED, "test exception"));
  });

  KJ_EXPECT_THROW_MESSAGE(
      "test exception", pair.promise.wait(waitScope));
}

TEST(Async, SeparateFulfillerMemoryLeak) {
  auto paf = kj::newPromiseAndFulfiller<void>();
  paf.fulfiller->fulfill();
}

TEST(Async, Ordering) {
  EventLoop loop;
  WaitScope waitScope(loop);

  class ErrorHandlerImpl: public TaskSet::ErrorHandler {
  public:
    void taskFailed(kj::Exception&& exception) override {
      KJ_FAIL_EXPECT(exception);
    }
  };

  int counter = 0;
  ErrorHandlerImpl errorHandler;
  kj::TaskSet tasks(errorHandler);

  tasks.add(evalLater([&]() {
    EXPECT_EQ(0, counter++);

    {
      // Use a promise and fulfiller so that we can fulfill the promise after waiting on it in
      // order to induce depth-first scheduling.
      auto paf = kj::newPromiseAndFulfiller<void>();
      tasks.add(paf.promise.then([&]() {
        EXPECT_EQ(1, counter++);
      }));
      paf.fulfiller->fulfill();
    }

    // .then() is scheduled breadth-first if the promise has already resolved, but depth-first
    // if the promise resolves later.
    tasks.add(Promise<void>(READY_NOW).then([&]() {
      EXPECT_EQ(4, counter++);
    }).then([&]() {
      EXPECT_EQ(5, counter++);
      tasks.add(kj::evalLast([&]() {
        EXPECT_EQ(7, counter++);
        tasks.add(kj::evalLater([&]() {
          EXPECT_EQ(8, counter++);
        }));
      }));
    }));

    {
      auto paf = kj::newPromiseAndFulfiller<void>();
      tasks.add(paf.promise.then([&]() {
        EXPECT_EQ(2, counter++);
        tasks.add(kj::evalLast([&]() {
          EXPECT_EQ(9, counter++);
          tasks.add(kj::evalLater([&]() {
            EXPECT_EQ(10, counter++);
          }));
        }));
      }));
      paf.fulfiller->fulfill();
    }

    // evalLater() is like READY_NOW.then().
    tasks.add(evalLater([&]() {
      EXPECT_EQ(6, counter++);
    }));
  }));

  tasks.add(evalLater([&]() {
    EXPECT_EQ(3, counter++);

    // Making this a chain should NOT cause it to preempt the first promise.  (This was a problem
    // at one point.)
    return Promise<void>(READY_NOW);
  }));

  tasks.onEmpty().wait(waitScope);

  EXPECT_EQ(11, counter);
}

TEST(Async, YieldDepthFirst) {
  EventLoop loop;
  WaitScope waitScope(loop);

  struct ErrorHandlerImpl final: public kj::TaskSet::ErrorHandler {
    void taskFailed(kj::Exception&& exception) override {
      KJ_FAIL_EXPECT(exception);
    }
  };

  ErrorHandlerImpl errorHandler;
  TaskSet tasks(errorHandler);

  int counter = 0;

  tasks.add(evalLater([&]() {
    EXPECT_EQ(0, counter++);

    // A depth-first event armed earlier in the same turn (and its own depth-first continuation)
    // runs before yieldDepthFirst().
    auto paf = kj::newPromiseAndFulfiller<void>();
    tasks.add(paf.promise.then([&]() {
      EXPECT_EQ(1, counter++);
      auto innerPaf = kj::newPromiseAndFulfiller<void>();
      tasks.add(innerPaf.promise.then([&]() {
        EXPECT_EQ(2, counter++);
      }));
      innerPaf.fulfiller->fulfill();
    }));
    paf.fulfiller->fulfill();

    // yieldDepthFirst() runs behind earlier depth-first events, but ahead of both already-queued
    // events and newly-queued breadth-first events.
    tasks.add(yieldDepthFirst().then([&]() {
      EXPECT_EQ(3, counter++);
    }));

    tasks.add(yield().then([&]() {
      EXPECT_EQ(5, counter++);
    }));
  }));

  tasks.add(evalLater([&]() {
    EXPECT_EQ(4, counter++);
  }));

  tasks.onEmpty().wait(waitScope);

  EXPECT_EQ(6, counter);
}

TEST(Async, Fork) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater([&]() { return 123; });

  auto fork = promise.fork();

#if __GNUC__ && !__clang__ && __GNUC__ >= 7
// GCC 7 decides the open-brace below is "misleadingly indented" as if it were guarded by the `for`
// that appears in the implementation of KJ_REQUIRE(). Shut up shut up shut up.
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
  KJ_ASSERT(!fork.hasBranches());
  {
    auto cancelBranch = fork.addBranch();
    KJ_ASSERT(fork.hasBranches());
  }
  KJ_ASSERT(!fork.hasBranches());

  auto branch1 = fork.addBranch().then([](int i) {
    EXPECT_EQ(123, i);
    return 456;
  });
  KJ_ASSERT(fork.hasBranches());
  auto branch2 = fork.addBranch().then([](int i) {
    EXPECT_EQ(123, i);
    return 789;
  });
  KJ_ASSERT(fork.hasBranches());

  {
    auto releaseFork = kj::mv(fork);
  }

  EXPECT_EQ(456, branch1.wait(waitScope));
  EXPECT_EQ(789, branch2.wait(waitScope));
}

struct RefcountedInt: public Refcounted {
  RefcountedInt(int i): i(i) {}
  int i;
  Own<RefcountedInt> addRef() { return kj::addRef(*this); }
};

TEST(Async, ForkRef) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<Own<RefcountedInt>> promise = evalLater([&]() {
    return refcounted<RefcountedInt>(123);
  });

  auto fork = promise.fork();

  auto branch1 = fork.addBranch().then([](Own<RefcountedInt>&& i) {
    EXPECT_EQ(123, i->i);
    return 456;
  });
  auto branch2 = fork.addBranch().then([](Own<RefcountedInt>&& i) {
    EXPECT_EQ(123, i->i);
    return 789;
  });

  {
    auto releaseFork = kj::mv(fork);
  }

  EXPECT_EQ(456, branch1.wait(waitScope));
  EXPECT_EQ(789, branch2.wait(waitScope));
}

TEST(Async, ForkMaybeRef) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<Maybe<Own<RefcountedInt>>> promise = evalLater([&]() {
    return Maybe<Own<RefcountedInt>>(refcounted<RefcountedInt>(123));
  });

  auto fork = promise.fork();

  auto branch1 = fork.addBranch().then([](Maybe<Own<RefcountedInt>>&& i) {
    EXPECT_EQ(123, KJ_REQUIRE_NONNULL(i)->i);
    return 456;
  });
  auto branch2 = fork.addBranch().then([](Maybe<Own<RefcountedInt>>&& i) {
    EXPECT_EQ(123, KJ_REQUIRE_NONNULL(i)->i);
    return 789;
  });

  {
    auto releaseFork = kj::mv(fork);
  }

  EXPECT_EQ(456, branch1.wait(waitScope));
  EXPECT_EQ(789, branch2.wait(waitScope));
}

// GCC gets compilation errors with promise continuations in lambdas
#if !(__GNUC__ && !__clang__)
KJ_TEST("addBranchForCoAwait") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater([&]() { return 123; });

  auto coro = [&]() -> kj::Promise<int> {
    auto fork = promise.fork();
    // do something with the branch
    co_await fork.addBranch();
    co_return co_await fork;
  };

  KJ_EXPECT(coro().wait(waitScope) == 123);
}
#endif  // !(__GNUC__ && !__clang__)

TEST(Async, Split) {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<Tuple<int, String, Promise<int>>> promise = evalLater([&]() {
    return kj::tuple(123, str("foo"), Promise<int>(321));
  });

  Tuple<Promise<int>, Promise<String>, Promise<int>> split = promise.split();

  EXPECT_EQ(123, get<0>(split).wait(waitScope));
  EXPECT_EQ("foo", get<1>(split).wait(waitScope));
  EXPECT_EQ(321, get<2>(split).wait(waitScope));
}

TEST(Async, ExclusiveJoin) {
  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = newPromiseAndFulfiller<int>();  // never fulfilled

    EXPECT_EQ(123, left.exclusiveJoin(kj::mv(right.promise)).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = newPromiseAndFulfiller<int>();  // never fulfilled
    auto right = evalLater([&]() { return 123; });

    EXPECT_EQ(123, left.promise.exclusiveJoin(kj::mv(right)).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = evalLater([&]() { return 456; });

    EXPECT_EQ(123, left.exclusiveJoin(kj::mv(right)).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = evalLater([&]() { return 456; }).eagerlyEvaluate(nullptr);

    EXPECT_EQ(456, left.exclusiveJoin(kj::mv(right)).wait(waitScope));
  }
}

TEST(Async, ArrayJoin) {
  for (auto specificJoinPromisesOverload: {
    +[](kj::Array<kj::Promise<int>> promises) { return joinPromises(kj::mv(promises)); },
    +[](kj::Array<kj::Promise<int>> promises) { return joinPromisesFailFast(kj::mv(promises)); }
  }) {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto builder = heapArrayBuilder<Promise<int>>(3);
    builder.add(123);
    builder.add(456);
    builder.add(789);

    Promise<Array<int>> promise = specificJoinPromisesOverload(builder.finish());

    auto result = promise.wait(waitScope);

    ASSERT_EQ(3u, result.size());
    EXPECT_EQ(123, result[0]);
    EXPECT_EQ(456, result[1]);
    EXPECT_EQ(789, result[2]);
  }
}

TEST(Async, ArrayJoinVoid) {
  for (auto specificJoinPromisesOverload: {
    +[](kj::Array<kj::Promise<void>> promises) { return joinPromises(kj::mv(promises)); },
    +[](kj::Array<kj::Promise<void>> promises) { return joinPromisesFailFast(kj::mv(promises)); }
  }) {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto builder = heapArrayBuilder<Promise<void>>(3);
    builder.add(READY_NOW);
    builder.add(READY_NOW);
    builder.add(READY_NOW);

    Promise<void> promise = specificJoinPromisesOverload(builder.finish());

    promise.wait(waitScope);
  }
}

TEST(Async, RaceSuccessful) {
  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = newPromiseAndFulfiller<int>(); // never fulfilled

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right.promise)))
                       .wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = newPromiseAndFulfiller<int>(); // never fulfilled
    auto right = evalLater([&]() { return 123; });

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left.promise), kj::mv(right))).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = evalLater([&]() { return 456; });

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right))).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = evalLater([&]() { return 456; }).eagerlyEvaluate(nullptr);

    EXPECT_EQ(456, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right))).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() { return 123; });
    auto right = evalLater([&]() -> Promise<int>{
      kj::throwException(KJ_EXCEPTION(FAILED, "evaluation failed"));
    });

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right))).wait(waitScope));
  }
  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() -> Promise<int>{
      kj::throwException(KJ_EXCEPTION(FAILED, "evaluation failed"));
    });
    auto right = evalLater([&]() { return 123; });

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right))).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([&]() -> Promise<int>{
      kj::throwException(KJ_EXCEPTION(FAILED, "evaluation failed"));
    });
    auto right = evalLater([&]() -> Promise<int>{
      kj::throwException(KJ_EXCEPTION(FAILED, "evaluation failed"));
    });

    KJ_EXPECT_THROW(FAILED, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right))).wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = newPromiseAndFulfiller<int>();
    auto right = newPromiseAndFulfiller<int>();

    auto race = raceSuccessful(kj::arr(kj::mv(left.promise), kj::mv(right.promise)));

    left.fulfiller->reject(KJ_EXCEPTION(FAILED, "left failed"));
    right.fulfiller->reject(KJ_EXCEPTION(FAILED, "right failed"));

    KJ_EXPECT_THROW(FAILED, race.wait(waitScope));
  }

  {
    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = newPromiseAndFulfiller<int>();
    auto right = newPromiseAndFulfiller<int>();

    auto race = raceSuccessful(kj::arr(kj::mv(left.promise), kj::mv(right.promise)));

    left.fulfiller->reject(KJ_EXCEPTION(FAILED, "left failed"));
    right.fulfiller->fulfill(123);

    EXPECT_EQ(123, race.wait(waitScope));
  }

  {
    struct NoCopy {
      int i;

      NoCopy(int i) : i(i) {}
      NoCopy(const NoCopy&) = delete;

      NoCopy(NoCopy&&) = default;
      NoCopy& operator=(NoCopy&&) = default;
    };

    EventLoop loop;
    WaitScope waitScope(loop);

    auto left = evalLater([]() -> kj::Promise<NoCopy> { return NoCopy(123); });
    kj::PromiseFulfillerPair<NoCopy> right = newPromiseAndFulfiller<NoCopy>(); // never fulfilled

    EXPECT_EQ(123, raceSuccessful(kj::arr(kj::mv(left), kj::mv(right.promise)))
                       .wait(waitScope).i);
  }
}

struct Pafs {
  kj::Array<Promise<void>> promises;
  kj::Array<Own<PromiseFulfiller<void>>> fulfillers;
};

Pafs makeCompletionCountingPafs(uint count, uint& tasksCompleted) {
  auto promisesBuilder = heapArrayBuilder<Promise<void>>(count);
  auto fulfillersBuilder = heapArrayBuilder<Own<PromiseFulfiller<void>>>(count);

  for (auto KJ_UNUSED value: zeroTo(count)) {
    auto paf = newPromiseAndFulfiller<void>();
    promisesBuilder.add(paf.promise.then([&tasksCompleted]() {
      ++tasksCompleted;
    }));
    fulfillersBuilder.add(kj::mv(paf.fulfiller));
  }

  return { promisesBuilder.finish(), fulfillersBuilder.finish() };
}

TEST(Async, ArrayJoinException) {
  EventLoop loop;
  WaitScope waitScope(loop);

  uint tasksCompleted = 0;
  auto pafs = makeCompletionCountingPafs(5, tasksCompleted);
  auto& fulfillers = pafs.fulfillers;
  Promise<void> promise = joinPromises(kj::mv(pafs.promises));

  {
    uint i = 0;
    KJ_EXPECT(tasksCompleted == 0);

    // Joined tasks are not completed early.
    fulfillers[i++]->fulfill();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == 0);

    fulfillers[i++]->fulfill();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == 0);

    // Rejected tasks do not fail-fast.
    fulfillers[i++]->reject(KJ_EXCEPTION(FAILED, "Test exception"));
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == 0);

    fulfillers[i++]->fulfill();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == 0);

    // The final fulfillment makes the promise ready.
    fulfillers[i++]->fulfill();
    KJ_EXPECT_THROW_MESSAGE("Test exception", promise.wait(waitScope));
    KJ_EXPECT(tasksCompleted == 4);
  }
}

TEST(Async, ArrayJoinFailFastException) {
  EventLoop loop;
  WaitScope waitScope(loop);

  uint tasksCompleted = 0;
  auto pafs = makeCompletionCountingPafs(5, tasksCompleted);
  auto& fulfillers = pafs.fulfillers;
  Promise<void> promise = joinPromisesFailFast(kj::mv(pafs.promises));

  {
    uint i = 0;
    KJ_EXPECT(tasksCompleted == 0);

    // Joined tasks are completed eagerly, not waiting until the join node is awaited.
    fulfillers[i++]->fulfill();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == i);

    fulfillers[i++]->fulfill();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(tasksCompleted == i);

    fulfillers[i++]->reject(KJ_EXCEPTION(FAILED, "Test exception"));

    // The first rejection makes the promise ready.
    KJ_EXPECT_THROW_MESSAGE("Test exception", promise.wait(waitScope));
    KJ_EXPECT(tasksCompleted == i - 1);
  }
}

TEST(Async, Canceler) {
  EventLoop loop;
  WaitScope waitScope(loop);
  Canceler canceler;

  auto never = canceler.wrap(kj::Promise<void>(kj::NEVER_DONE));
  auto now = canceler.wrap(kj::Promise<void>(kj::READY_NOW));
  auto neverI = canceler.wrap(kj::Promise<void>(kj::NEVER_DONE).then([]() { return 123u; }));
  auto nowI = canceler.wrap(kj::Promise<uint>(123u));

  KJ_EXPECT(!never.poll(waitScope));
  KJ_EXPECT(now.poll(waitScope));
  KJ_EXPECT(!neverI.poll(waitScope));
  KJ_EXPECT(nowI.poll(waitScope));

  canceler.cancel("foobar");

  KJ_EXPECT_THROW_MESSAGE("foobar", never.wait(waitScope));
  now.wait(waitScope);
  KJ_EXPECT_THROW_MESSAGE("foobar", neverI.wait(waitScope));
  KJ_EXPECT(nowI.wait(waitScope) == 123u);
}

TEST(Async, CancelerDoubleWrap) {
  EventLoop loop;
  WaitScope waitScope(loop);

  // This used to crash.
  Canceler canceler;
  auto promise = canceler.wrap(canceler.wrap(kj::Promise<void>(kj::NEVER_DONE)));
  canceler.cancel("whoops");
}

class ErrorHandlerImpl: public TaskSet::ErrorHandler {
public:
  uint exceptionCount = 0;
  void taskFailed(kj::Exception&& exception) override {
    EXPECT_TRUE(exception.getDescription().endsWith("example TaskSet failure"));
    ++exceptionCount;
  }
};

TEST(Async, TaskSet) {
  EventLoop loop;
  WaitScope waitScope(loop);
  ErrorHandlerImpl errorHandler;
  TaskSet tasks(errorHandler);

  int counter = 0;

  tasks.add(evalLater([&]() {
    EXPECT_EQ(0, counter++);
  }));
  tasks.add(evalLater([&]() {
    EXPECT_EQ(1, counter++);
    KJ_FAIL_ASSERT("example TaskSet failure");
  }));
  tasks.add(evalLater([&]() {
    EXPECT_EQ(2, counter++);
  }));

  auto ignore KJ_UNUSED = evalLater([&]() {
    KJ_FAIL_EXPECT("Promise without waiter shouldn't execute.");
  });

  evalLater([&]() {
    EXPECT_EQ(3, counter++);
  }).wait(waitScope);

  EXPECT_EQ(4, counter);
  EXPECT_EQ(1u, errorHandler.exceptionCount);
}

#if KJ_USE_FIBERS || !_WIN32
// These tests require either fibers or pthreads in order to limit the stack size. Currently we
// don't have a version that works on Windows without fibers, so skip the tests there.

inline size_t getSmallStackSize() {
#if !_WIN32
  // pthread_attr_setstacksize() requires a stack size of at least PTHREAD_STACK_MIN, which can
  // vary by platform.  We'll clamp that to a reasonable range for stack overflow tests, and skip
  // the pthread-based tests if we can't get it.
  return kj::max(16 * 1024, kj::min(256 * 1024, PTHREAD_STACK_MIN));
#else
  return 16 * 1024;
#endif
}

// Runs the given function in a context with a limited stack size.
template<typename Func>
void runWithStackLimit(size_t stackSize, Func&& func) {
  // We have a couple possible ways to test limited stacks.  We exercise all available methods, to
  // reduce the likelihood of breakage in less frequently tested configurations.
  //
  // Prefer testing stack limits with fibers first, because it manifests stack overflow failures
  // with a segmentation fault and stack, while pthreads just aborts without output.

#if KJ_USE_FIBERS
  if (!isLibcContextHandlingKnownBroken()) {
    EventLoop loop;
    WaitScope waitScope(loop);

    startFiber(stackSize,
        [&](WaitScope&) mutable {
      func();
    }).wait(waitScope);
  }
#endif

#if !_WIN32
  pthread_attr_t attr;
  KJ_REQUIRE(0 == pthread_attr_init(&attr));
  KJ_DEFER(KJ_REQUIRE(0 == pthread_attr_destroy(&attr)));

  auto setStackSizeRetval = pthread_attr_setstacksize(&attr, stackSize);
  if (setStackSizeRetval == EINVAL) {
    KJ_LOG(WARNING,
        "This platform's pthread implementation does not support setting a small stack size. "
        "Skipping pthread-based stack overflow test.", stackSize, PTHREAD_STACK_MIN, setStackSizeRetval);
  } else {
    KJ_REQUIRE(0 == setStackSizeRetval);
    pthread_t thread;
    auto start = [](void* startArg) -> void* {
      EventLoop loop;
      WaitScope waitScope(loop);
      auto startFunc = reinterpret_cast<decltype(&func)>(startArg);
      (*startFunc)();
      return nullptr;
    };
    KJ_REQUIRE(0 == pthread_create(&thread, &attr, start, reinterpret_cast<void*>(&func)));
    KJ_REQUIRE(0 == pthread_join(thread, nullptr));
  }
#endif
}

TEST(Async, LargeTaskSetDestruction) {
  size_t stackSize = getSmallStackSize();

  runWithStackLimit(stackSize, [stackSize]() {
    ErrorHandlerImpl errorHandler;
    TaskSet tasks(errorHandler);

    for (int i = 0; i < stackSize / sizeof(void*); i++) {
      tasks.add(kj::NEVER_DONE);
    }
  });
}

TEST(Async, LargeTaskSetDestructionExceptions) {
  size_t stackSize = getSmallStackSize();

  runWithStackLimit(stackSize, [stackSize]() {
    class ThrowingDestructor: public UnwindDetector {
    public:
      ~ThrowingDestructor() noexcept(false) {
        catchExceptionsIfUnwinding([]() {
          KJ_FAIL_ASSERT("ThrowingDestructor_exception");
        });
      }
    };
    ErrorHandlerImpl errorHandler;
    Maybe<TaskSet> tasks;
    TaskSet& tasksRef = tasks.emplace(errorHandler);

    for (int i = 0; i < stackSize / sizeof(void*); i++) {
      tasksRef.add(kj::Promise<void>(kj::NEVER_DONE).attach(kj::heap<ThrowingDestructor>()));
    }

    KJ_EXPECT_THROW_MESSAGE("ThrowingDestructor_exception", { tasks = kj::none; });
  });
}

TEST(Async, LargeTaskSetClear) {
  size_t stackSize = getSmallStackSize();

  runWithStackLimit(stackSize, [stackSize]() {
    ErrorHandlerImpl errorHandler;
    TaskSet tasks(errorHandler);

    for (int i = 0; i < stackSize / sizeof(void*); i++) {
      tasks.add(kj::NEVER_DONE);
    }

    tasks.clear();
  });
}

TEST(Async, LargeTaskSetClearException) {
  size_t stackSize = getSmallStackSize();

  runWithStackLimit(stackSize, [stackSize]() {
    class ThrowingDestructor: public UnwindDetector {
    public:
      ~ThrowingDestructor() noexcept(false) {
        catchExceptionsIfUnwinding([]() {
          KJ_FAIL_ASSERT("ThrowingDestructor_exception");
        });
      }
    };
    ErrorHandlerImpl errorHandler;
    TaskSet tasks(errorHandler);

    for (int i = 0; i < stackSize / sizeof(void*); i++) {
      tasks.add(kj::Promise<void>(kj::NEVER_DONE).attach(kj::heap<ThrowingDestructor>()));
    }

    KJ_EXPECT_THROW_MESSAGE("ThrowingDestructor_exception", { tasks.clear(); });
  });
}

#endif  // KJ_USE_FIBERS || !_WIN32

TEST(Async, TaskSet) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool destroyed = false;

  {
    ErrorHandlerImpl errorHandler;
    TaskSet tasks(errorHandler);

    tasks.add(kj::Promise<void>(kj::NEVER_DONE)
        .attach(kj::defer([&]() {
      // During cancellation, append another task!
      // It had better be canceled too!
      tasks.add(kj::Promise<void>(kj::READY_NOW)
          .then([]() { KJ_FAIL_EXPECT("shouldn't get here"); },
                [](auto) { KJ_FAIL_EXPECT("shouldn't get here"); })
          .attach(kj::defer([&]() {
        destroyed = true;
      })));
    })));
  }

  KJ_EXPECT(destroyed);

  // Give a chance for the "shouldn't get here" asserts to execute, if the event is still running,
  // which it shouldn't be.
  waitScope.poll();
}

TEST(Async, TaskSetOnEmpty) {
  EventLoop loop;
  WaitScope waitScope(loop);
  ErrorHandlerImpl errorHandler;
  TaskSet tasks(errorHandler);

  KJ_EXPECT(tasks.isEmpty());

  auto paf = newPromiseAndFulfiller<void>();
  tasks.add(kj::mv(paf.promise));
  tasks.add(yield());

  KJ_EXPECT(!tasks.isEmpty());

  auto promise = tasks.onEmpty();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(!tasks.isEmpty());

  paf.fulfiller->fulfill();
  KJ_ASSERT(promise.poll(waitScope));
  KJ_EXPECT(tasks.isEmpty());
  promise.wait(waitScope);
}

KJ_TEST("TaskSet::clear()") {
  EventLoop loop;
  WaitScope waitScope(loop);

  class ClearOnError: public TaskSet::ErrorHandler {
  public:
    TaskSet* tasks;
    void taskFailed(kj::Exception&& exception) override {
      KJ_EXPECT(exception.getDescription().endsWith("example TaskSet failure"));
      tasks->clear();
    }
  };

  ClearOnError errorHandler;
  TaskSet tasks(errorHandler);
  errorHandler.tasks = &tasks;

  auto doTest = [&](auto&& causeClear) {
    KJ_EXPECT(tasks.isEmpty());

    uint count = 0;
    tasks.add(kj::Promise<void>(kj::READY_NOW).attach(kj::defer([&]() { ++count; })));
    tasks.add(kj::Promise<void>(kj::NEVER_DONE).attach(kj::defer([&]() { ++count; })));
    tasks.add(kj::Promise<void>(kj::NEVER_DONE).attach(kj::defer([&]() { ++count; })));

    auto onEmpty = tasks.onEmpty();
    KJ_EXPECT(!onEmpty.poll(waitScope));
    KJ_EXPECT(count == 1);
    KJ_EXPECT(!tasks.isEmpty());

    causeClear();
    KJ_EXPECT(tasks.isEmpty());
    onEmpty.wait(waitScope);
    KJ_EXPECT(count == 3);
  };

  // Try it where we just call clear() directly.
  doTest([&]() { tasks.clear(); });

  // Try causing clear() inside taskFailed(), ensuring that this is permitted.
  doTest([&]() {
    tasks.add(KJ_EXCEPTION(FAILED, "example TaskSet failure"));
    waitScope.poll();
  });
}

KJ_TEST("TaskSet::trace() on forked promise") {
  EventLoop loop;
  WaitScope waitScope(loop);
  ErrorHandlerImpl errorHandler;
  TaskSet tasks(errorHandler);

  int counter = 0;

  auto forked = evalLater([&]() {
    EXPECT_EQ(0, counter++);
  }).fork();

  auto branch1 = forked.addBranch().then([&](){
    EXPECT_EQ(1, counter++);
  });
  auto branch2 = forked.addBranch().then([](){
    KJ_FAIL_ASSERT("this branch shouldn't run");
  });

  tasks.add(kj::mv(branch1));
  tasks.add(kj::mv(branch2));

  // Ensure only 1 branch has run
  loop.run(2);

  EXPECT_EQ(counter, 2);

  // trace() shouldn't throw
  auto trace = tasks.trace();
  uint lines = 0;
  for (char c: trace) {
    lines += c == '\n';
  }

  EXPECT_LT(lines, 10);
}

class DestructorDetector {
public:
  DestructorDetector(bool& setTrue): setTrue(setTrue) {}
  ~DestructorDetector() { setTrue = true; }

private:
  bool& setTrue;
};

TEST(Async, Attach) {
  bool destroyed = false;

  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> promise = evalLater([&]() {
    EXPECT_FALSE(destroyed);
    return 123;
  }).attach(kj::heap<DestructorDetector>(destroyed));

  promise = promise.then([&](int i) {
    EXPECT_TRUE(destroyed);
    return i + 321;
  });

  EXPECT_FALSE(destroyed);
  EXPECT_EQ(444, promise.wait(waitScope));
  EXPECT_TRUE(destroyed);
}

TEST(Async, EagerlyEvaluate) {
  bool called = false;

  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<void> promise = Promise<void>(READY_NOW).then([&]() {
    called = true;
  });
  yield().wait(waitScope);

  EXPECT_FALSE(called);

  promise = promise.eagerlyEvaluate(nullptr);

  yield().wait(waitScope);

  EXPECT_TRUE(called);
}

TEST(Async, Detach) {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool ran1 = false;
  bool ran2 = false;
  bool ran3 = false;

  {
    // let returned promise be destroyed (canceled)
    auto ignore KJ_UNUSED = evalLater([&]() { ran1 = true; });
  }
  evalLater([&]() { ran2 = true; }).detach([](kj::Exception&&) { ADD_FAILURE(); });
  evalLater([]() { KJ_FAIL_ASSERT("foo"); }).detach([&](kj::Exception&& e) { ran3 = true; });

  EXPECT_FALSE(ran1);
  EXPECT_FALSE(ran2);
  EXPECT_FALSE(ran3);

  yield().wait(waitScope);

  EXPECT_FALSE(ran1);
  EXPECT_TRUE(ran2);
  EXPECT_TRUE(ran3);
}

class DummyEventPort: public EventPort {
public:
  bool runnable = false;
  int callCount = 0;

  bool wait() override { KJ_FAIL_ASSERT("Nothing to wait for."); }
  bool poll() override { return false; }
  void setRunnable(bool runnable) override {
    this->runnable = runnable;
    ++callCount;
  }
};

TEST(Async, SetRunnable) {
  DummyEventPort port;
  EventLoop loop(port);
  WaitScope waitScope(loop);

  EXPECT_FALSE(port.runnable);
  EXPECT_EQ(0, port.callCount);

  {
    auto promise = yield().eagerlyEvaluate(nullptr);

    EXPECT_TRUE(port.runnable);
    loop.run(1);
    EXPECT_FALSE(port.runnable);
    EXPECT_EQ(2, port.callCount);

    promise.wait(waitScope);
    EXPECT_FALSE(port.runnable);
    EXPECT_EQ(4, port.callCount);
  }

  {
    auto paf = newPromiseAndFulfiller<void>();
    auto promise = paf.promise.then([]() {}).eagerlyEvaluate(nullptr);
    EXPECT_FALSE(port.runnable);

    auto promise2 = yield().eagerlyEvaluate(nullptr);
    paf.fulfiller->fulfill();

    EXPECT_TRUE(port.runnable);
    loop.run(1);
    EXPECT_TRUE(port.runnable);
    loop.run(10);
    EXPECT_FALSE(port.runnable);

    promise.wait(waitScope);
    EXPECT_FALSE(port.runnable);

    EXPECT_EQ(8, port.callCount);
  }
}

KJ_TEST("setRunnable(false) is reported before EventPort::wait(), and an arm during wait() "
        "reports setRunnable(true)") {
  // A port that, while "sleeping", does some work that arms a KJ event -- the shape of an
  // integration that drives a foreign event loop inside wait(). The loop must tell it the queue
  // was empty going in (so it may sleep) and must report the arm (so it can stop sleeping),
  // rather than leaving `lastRunnableState` stale-true from the events that ran earlier in the
  // same wait loop.
  class WorkingEventPort: public EventPort {
  public:
    bool runnable = false;
    int callCount = 0;
    int waitCount = 0;
    bool runnableAtWait = true;
    int callCountAfterArm = 0;
    kj::Maybe<kj::Own<PromiseFulfiller<void>>> fulfiller;

    bool wait() override {
      ++waitCount;
      runnableAtWait = runnable;
      KJ_IF_SOME(f, fulfiller) {
        // Work done while sleeping that arms a KJ event.
        f->fulfill();
        fulfiller = kj::none;
        callCountAfterArm = callCount;
        KJ_EXPECT(runnable);
      }
      return false;
    }
    bool poll() override { return false; }
    void setRunnable(bool runnable) override {
      this->runnable = runnable;
      ++callCount;
    }
  };

  WorkingEventPort port;
  EventLoop loop(port);
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();
  port.fulfiller = kj::mv(paf.fulfiller);

  // An event runs first (making the loop runnable), then the wait drains the queue and has to
  // sleep on the pending fulfiller.
  kj::evalLater([]() {}).then([&]() { return kj::mv(paf.promise); }).wait(waitScope);

  KJ_EXPECT(port.waitCount == 1);
  KJ_EXPECT(!port.runnableAtWait);
  // The arm inside wait() produced a fresh setRunnable(true) edge.
  KJ_EXPECT(port.callCountAfterArm > 0);
  KJ_EXPECT(!port.runnable);
}

TEST(Async, Poll) {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();
  KJ_ASSERT(!paf.promise.poll(waitScope));
  paf.fulfiller->fulfill();
  KJ_ASSERT(paf.promise.poll(waitScope));
  paf.promise.wait(waitScope);
}

KJ_TEST("Maximum turn count during wait scope poll is enforced") {
  EventLoop loop;
  WaitScope waitScope(loop);
  ErrorHandlerImpl errorHandler;
  TaskSet tasks(errorHandler);

  auto evaluated1 = false;
  tasks.add(evalLater([&]() {
    evaluated1 = true;
  }));

  auto evaluated2 = false;
  tasks.add(evalLater([&]() {
    evaluated2 = true;
  }));

  auto evaluated3 = false;
  tasks.add(evalLater([&]() {
    evaluated3 = true;
  }));

  uint count;

  // Check that only events up to a maximum are resolved:
  count = waitScope.poll(2);
  KJ_ASSERT(count == 2);
  KJ_EXPECT(evaluated1);
  KJ_EXPECT(evaluated2);
  KJ_EXPECT(!evaluated3);

  // Get the last remaining event in the queue:
  count = waitScope.poll(1);
  KJ_ASSERT(count == 1);
  KJ_EXPECT(evaluated3);

  // No more events:
  count = waitScope.poll(1);
  KJ_ASSERT(count == 0);
}

KJ_TEST("EventLoop::Id") {
  KJ_ASSERT(EventLoop::Id::tryCurrent() == kj::none);

  EventLoop loop;
  WaitScope waitScope(loop);

  auto id1 = EventLoop::Id::current();
  id1.assertCurrentEventLoop();
  KJ_ASSERT(KJ_ASSERT_NONNULL(EventLoop::Id::tryCurrent()) == id1);

  auto id2 = EventLoop::Id::current();
  KJ_ASSERT(id2 == id1);

  KJ_ASSERT(loop.id() == id1);

  Thread thread([&]() {
    EventLoop loop2;
    WaitScope waitScope2(loop2);

    auto id3 = EventLoop::Id::current();
    id3.assertCurrentEventLoop();
    KJ_ASSERT(KJ_ASSERT_NONNULL(EventLoop::Id::tryCurrent()) == id3);
    KJ_ASSERT(id1 != id3);
    KJ_ASSERT(id2 != id3);
    KJ_ASSERT(loop2.id() == id3);
    KJ_ASSERT(loop.id() != id3);

    KJ_EXPECT_THROW_MESSAGE("loop->loopId == id", id1.assertCurrentEventLoop());
  });

  Thread threadWithoutLoop([&]() {
    KJ_ASSERT(EventLoop::Id::tryCurrent() == kj::none);
    KJ_EXPECT_THROW_MESSAGE("No event loop", EventLoop::Id::current());
  });
}

KJ_TEST("exclusiveJoin both events complete simultaneously") {
  // Previously, if both branches of an exclusiveJoin() completed simultaneously, then the parent
  // event could be armed twice. This is an error, but the exact results of this error depend on
  // the parent PromiseNode type. One case where it matters is ArrayJoinPromiseNode, which counts
  // events and decides it is done when it has received exactly the number of events expected.

  EventLoop loop;
  WaitScope waitScope(loop);

  auto builder = kj::heapArrayBuilder<kj::Promise<uint>>(2);
  builder.add(kj::Promise<uint>(123).exclusiveJoin(kj::Promise<uint>(456)));
  builder.add(kj::NEVER_DONE);
  auto joined = kj::joinPromises(builder.finish());

  KJ_EXPECT(!joined.poll(waitScope));
}

#if KJ_USE_FIBERS
KJ_TEST("start a fiber") {
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<int>();

  Promise<StringPtr> fiber = startFiber(65536,
      [promise = kj::mv(paf.promise)](WaitScope& fiberScope) mutable {
    int i = promise.wait(fiberScope);
    KJ_EXPECT(i == 123);
    return "foo"_kj;
  });

  KJ_EXPECT(!fiber.poll(waitScope));

  paf.fulfiller->fulfill(123);

  KJ_ASSERT(fiber.poll(waitScope));
  KJ_EXPECT(fiber.wait(waitScope) == "foo");
}

// Win32 fibers can only be switched to from a thread converted to a fiber, which a thread that never
// started a fiber is not. TSAN can't follow a longjmp into a context saved on another thread.
#if !(_WIN32 || __CYGWIN__) && \
    !(KJ_HAS_COMPILER_FEATURE(thread_sanitizer) || defined(__SANITIZE_THREAD__))
KJ_TEST("a fiber can finish on a different thread than it started on") {
  // A thread may enter an event loop that another thread entered before, so a fiber that suspends
  // on one thread can resume and finish on another. Finishing must then find the event loop of
  // the thread it finishes on: reusing the thread-local's address computed on the thread the fiber
  // started on would find that thread's event loop, here none.
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  auto paf = newPromiseAndFulfiller<int>();
  Maybe<Promise<int>> fiber;

  {
    WaitScope waitScope(loop);
    auto& started = fiber.emplace(startFiber(65536,
        [promise = kj::mv(paf.promise)](WaitScope& fiberScope) mutable {
      return promise.wait(fiberScope);
    }));
    KJ_EXPECT(!started.poll(waitScope));
  }

  Thread([&]() {
    WaitScope waitScope(loop);
    paf.fulfiller->fulfill(123);
    KJ_EXPECT(KJ_ASSERT_NONNULL(fiber).wait(waitScope) == 123);
  });
}
#endif

#if KJ_HAS_COMPILER_FEATURE(address_sanitizer) && __linux__
KJ_TEST("fiber switch preserves ASAN poison outside the stack") {
  if (isLibcContextHandlingKnownBroken()) return;

  constexpr size_t stackSize = 8 << 20;
  const size_t pageSize = sysconf(_SC_PAGESIZE);
  EventLoop loop;
  WaitScope waitScope(loop);
  auto paf = newPromiseAndFulfiller<void>();

  // Leave a stack-sized hole immediately below a mapped sentinel page. mmap() normally reuses the
  // hole for the fiber stack, putting the sentinel inside the incorrectly-shifted ASAN stack range
  // that this test guards against.
  const size_t stackMappingSize = stackSize + pageSize;
  void* reservation = mmap(nullptr, stackMappingSize + pageSize,
      PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  // mmap placement is only a hint, so skip the test if we cannot arrange the
  // required layout.  We verified during development that this early return
  // was not taken, but we don't want a flaky test.
  if (reservation == MAP_FAILED) return;
  if (munmap(reservation, stackMappingSize) < 0) {
    munmap(reservation, stackMappingSize + pageSize);
    return;
  }
  void* sentinel = reinterpret_cast<byte*>(reservation) + stackMappingSize;
  KJ_DEFER({
    ASAN_UNPOISON_MEMORY_REGION(sentinel, pageSize);
    KJ_SYSCALL(munmap(sentinel, pageSize));
  });

  bool stackReusedHole = false;

  auto fiber = startFiber(stackSize,
      [&, promise = kj::mv(paf.promise)](WaitScope& fiberScope) mutable {
    void* frame = __builtin_frame_address(0);
    stackReusedHole = frame >= reinterpret_cast<byte*>(reservation) + pageSize &&
        frame < sentinel;
    if (!stackReusedHole) return;
    promise.wait(fiberScope);
  });

  ASAN_POISON_MEMORY_REGION(sentinel, pageSize);
  if (fiber.poll(waitScope)) {
    fiber.wait(waitScope);
    return;
  }
  KJ_ASSERT(stackReusedHole);
  KJ_EXPECT(__asan_address_is_poisoned(sentinel));

  paf.fulfiller->fulfill();
  fiber.wait(waitScope);
}
#endif

KJ_TEST("fiber promise chaining") {
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<int>();
  bool ran = false;

  Promise<int> fiber = startFiber(65536,
      [promise = kj::mv(paf.promise), &ran](WaitScope& fiberScope) mutable {
    ran = true;
    return kj::mv(promise);
  });

  KJ_EXPECT(!ran);
  KJ_EXPECT(!fiber.poll(waitScope));
  KJ_EXPECT(ran);

  paf.fulfiller->fulfill(123);

  KJ_ASSERT(fiber.poll(waitScope));
  KJ_EXPECT(fiber.wait(waitScope) == 123);
}

KJ_TEST("throw from a fiber") {
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();

  Promise<void> fiber = startFiber(65536,
      [promise = kj::mv(paf.promise)](WaitScope& fiberScope) mutable {
    promise.wait(fiberScope);
    KJ_FAIL_EXPECT("wait() should have thrown");
  });

  KJ_EXPECT(!fiber.poll(waitScope));

  paf.fulfiller->reject(KJ_EXCEPTION(FAILED, "test exception"));

  KJ_ASSERT(fiber.poll(waitScope));
  KJ_EXPECT_THROW_MESSAGE("test exception", fiber.wait(waitScope));
}

#if !__MINGW32__ || __MINGW64__
// This test fails on MinGW 32-bit builds due to a compiler bug with exceptions + fibers:
//     https://sourceforge.net/p/mingw-w64/bugs/835/
KJ_TEST("cancel a fiber") {
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();

  bool exited = false;
  bool canceled = false;

  {
    Promise<StringPtr> fiber = startFiber(65536,
        [promise = kj::mv(paf.promise), &exited, &canceled](WaitScope& fiberScope) mutable {
      KJ_DEFER(exited = true);
      try {
        promise.wait(fiberScope);
      } catch (kj::CanceledException) {
        canceled = true;
        throw;
      }
      return "foo"_kj;
    });

    KJ_EXPECT(!fiber.poll(waitScope));
    KJ_EXPECT(!exited);
    KJ_EXPECT(!canceled);
  }

  KJ_EXPECT(exited);
  KJ_EXPECT(canceled);
}
#endif

KJ_TEST("fiber pool") {
  if (isLibcContextHandlingKnownBroken()) return;

  EventLoop loop;
  WaitScope waitScope(loop);
  FiberPool pool(65536);

  int* i1_local = nullptr;
  int* i2_local = nullptr;

  auto run = [&]() mutable {
    auto paf1 = newPromiseAndFulfiller<int>();
    auto paf2 = newPromiseAndFulfiller<int>();

    {
      Promise<int> fiber1 = pool.startFiber([&, promise = kj::mv(paf1.promise)](WaitScope& scope) mutable {
        int i = promise.wait(scope);
        KJ_EXPECT(i == 123);
        if (i1_local == nullptr) {
          i1_local = &i;
        } else {
#if !KJ_HAS_COMPILER_FEATURE(address_sanitizer)
          // Verify that the stack variable is in the exact same spot as before.
          // May not work under ASAN as the instrumentation to detect stack-use-after-return can
          // change the address.
          KJ_ASSERT(i1_local == &i);
#endif
        }
        return i;
      });
      {
        Promise<int> fiber2 = pool.startFiber([&, promise = kj::mv(paf2.promise)](WaitScope& scope) mutable {
          int i = promise.wait(scope);
          KJ_EXPECT(i == 456);
          if (i2_local == nullptr) {
            i2_local = &i;
          } else {
#if !KJ_HAS_COMPILER_FEATURE(address_sanitizer)
            KJ_ASSERT(i2_local == &i);
#endif
          }
          return i;
        });

        KJ_EXPECT(!fiber1.poll(waitScope));
        KJ_EXPECT(!fiber2.poll(waitScope));

        KJ_EXPECT(pool.getFreelistSize() == 0);

        paf2.fulfiller->fulfill(456);

        KJ_EXPECT(!fiber1.poll(waitScope));
        KJ_ASSERT(fiber2.poll(waitScope));
        KJ_EXPECT(fiber2.wait(waitScope) == 456);

        KJ_EXPECT(pool.getFreelistSize() == 1);
      }

      paf1.fulfiller->fulfill(123);

      KJ_ASSERT(fiber1.poll(waitScope));
      KJ_EXPECT(fiber1.wait(waitScope) == 123);

      KJ_EXPECT(pool.getFreelistSize() == 2);
    }
  };
  run();
  KJ_ASSERT(i1_local != nullptr);
  KJ_ASSERT(i2_local != nullptr);
  // run the same thing and reuse the fibers
  run();
}

bool onOurStack(char* p) {
  // If p points less than 64k away from a random stack variable, then it must be on the same
  // stack, since we never allocate stacks smaller than 64k.
#if KJ_HAS_COMPILER_FEATURE(address_sanitizer)
  // The stack-use-after-return detection mechanism breaks our ability to check this, so don't.
  return true;
#else
  char c;
  ptrdiff_t diff = p - &c;
  return diff < 65536 && diff > -65536;
#endif
}

bool notOnOurStack(char* p) {
  // Opposite of onOurStack(), except returns true if the check can't be performed.
#if KJ_HAS_COMPILER_FEATURE(address_sanitizer)
  // The stack-use-after-return detection mechanism breaks our ability to check this, so don't.
  return true;
#else
  return !onOurStack(p);
#endif
}

KJ_TEST("fiber pool runSynchronously()") {
  if (isLibcContextHandlingKnownBroken()) return;

  FiberPool pool(65536);

  {
    char c;
    KJ_EXPECT(onOurStack(&c));  // sanity check...
  }

  char* ptr1 = nullptr;
  char* ptr2 = nullptr;

  pool.runSynchronously([&]() {
    char c;
    ptr1 = &c;
  });
  KJ_ASSERT(ptr1 != nullptr);

  pool.runSynchronously([&]() {
    char c;
    ptr2 = &c;
  });
  KJ_ASSERT(ptr2 != nullptr);

#if !KJ_HAS_COMPILER_FEATURE(address_sanitizer)
  // Should have used the same stack both times, so local var would be in the same place.
  // Under ASAN, the stack-use-after-return detection correctly fires on this, so we skip the check.
  KJ_EXPECT(ptr1 == ptr2);
#endif

  // Should have been on a different stack from the main stack.
  KJ_EXPECT(notOnOurStack(ptr1));

  KJ_EXPECT_THROW_MESSAGE("test exception",
      pool.runSynchronously([&]() { KJ_FAIL_ASSERT("test exception"); }));
}

KJ_TEST("fiber pool limit") {
  if (isLibcContextHandlingKnownBroken()) return;

  FiberPool pool(65536);

  pool.setMaxFreelist(1);

  kj::MutexGuarded<uint> state;

  char* ptr1;
  char* ptr2;

  // Run some code that uses two stacks in separate threads at the same time.
  {
    kj::Thread thread([&]() noexcept {
      auto lock = state.lockExclusive();
      lock.wait([](uint val) { return val == 1; });

      pool.runSynchronously([&]() {
        char c;
        ptr2 = &c;

        *lock = 2;
        lock.wait([](uint val) { return val == 3; });
      });
    });

    ([&]() noexcept {
      auto lock = state.lockExclusive();

      pool.runSynchronously([&]() {
        char c;
        ptr1 = &c;

        *lock = 1;
        lock.wait([](uint val) { return val == 2; });
      });

      *lock = 3;
    })();
  }

  KJ_EXPECT(pool.getFreelistSize() == 1);

  // We expect that if we reuse a stack from the pool, it will be the last one that exited, which
  // is the one from the thread.
  pool.runSynchronously([&]() {
    KJ_EXPECT(onOurStack(ptr2));
    KJ_EXPECT(notOnOurStack(ptr1));

    KJ_EXPECT(pool.getFreelistSize() == 0);
  });

  KJ_EXPECT(pool.getFreelistSize() == 1);

  // Note that it would NOT work to try to allocate two stacks at the same time again and verify
  // that the second stack doesn't match the previously-deleted stack, because there's a high
  // likelihood that the new stack would be allocated in the same location.
}

struct DebugObserver: public kj::EventLoopObserver {
  void onWaitStart() override {
    events.add(kj::str("waitStart"));
  }

  void onWaitEnd() override {
    events.add(kj::str("waitEnd"));
  }

  Vector<String> events;
};

#if __GNUC__ >= 12 && !__clang__
// The test below intentionally takes a pointer to a stack variable and stores it past the end
// of the function. This seems to trigger a warning in newer GCCs.
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif

KJ_TEST("run event loop on freelisted stacks") {
  if (isLibcContextHandlingKnownBroken()) return;

  FiberPool pool(65536);

  class MockEventPort: public EventPort {
  public:
    bool wait() override {
      char c;
      waitStack = &c;
      KJ_IF_SOME(f, fulfiller) {
        f->fulfill();
        fulfiller = kj::none;
      }
      return false;
    }
    bool poll() override {
      char c;
      pollStack = &c;
      KJ_IF_SOME(f, fulfiller) {
        f->fulfill();
        fulfiller = kj::none;
      }
      return false;
    }

    char* waitStack = nullptr;
    char* pollStack = nullptr;

    kj::Maybe<kj::Own<PromiseFulfiller<void>>> fulfiller;
  };

  MockEventPort port;
  DebugObserver observer;
  EventLoop loop(port, observer);
  WaitScope waitScope(loop);
  waitScope.runEventCallbacksOnStackPool(pool);

  {
    auto paf = newPromiseAndFulfiller<void>();
    port.fulfiller = kj::mv(paf.fulfiller);

    char* ptr1 = nullptr;
    char* ptr2 = nullptr;
    kj::evalLater([&]() {
      char c;
      ptr1 = &c;
      return kj::mv(paf.promise);
    }).then([&]() {
      char c;
      ptr2 = &c;
    }).wait(waitScope);

    KJ_EXPECT(ptr1 != nullptr);
    KJ_EXPECT(ptr2 != nullptr);
    KJ_EXPECT(port.waitStack != nullptr);
    KJ_EXPECT(port.pollStack == nullptr);

    // The event callbacks should have run on a different stack, but the wait should have been on
    // the main stack.
    KJ_EXPECT(notOnOurStack(ptr1));
    KJ_EXPECT(notOnOurStack(ptr2));
    KJ_EXPECT(onOurStack(port.waitStack));

    pool.runSynchronously([&]() {
      // This should run on the same stack where the event callbacks ran.
      KJ_EXPECT(onOurStack(ptr1));
      KJ_EXPECT(onOurStack(ptr2));
      KJ_EXPECT(notOnOurStack(port.waitStack));
    });
  }

  KJ_EXPECT(2 == observer.events.size());
  KJ_EXPECT("waitStart"_kj == observer.events[0]);
  KJ_EXPECT("waitEnd"_kj == observer.events[1]);
  observer.events.clear();

  port.waitStack = nullptr;
  port.pollStack = nullptr;

  // Now try poll() instead of wait(). Note that since poll() doesn't block, we let it run on the
  // event stack.
  {
    auto paf = newPromiseAndFulfiller<void>();
    port.fulfiller = kj::mv(paf.fulfiller);

    char* ptr1 = nullptr;
    char* ptr2 = nullptr;
    auto promise = kj::evalLater([&]() {
      char c;
      ptr1 = &c;
      return kj::mv(paf.promise);
    }).then([&]() {
      char c;
      ptr2 = &c;
    });

    KJ_EXPECT(promise.poll(waitScope));

    KJ_EXPECT(ptr1 != nullptr);
    KJ_EXPECT(ptr2 == nullptr);  // didn't run because of lazy continuation evaluation
    KJ_EXPECT(port.waitStack == nullptr);
    KJ_EXPECT(port.pollStack != nullptr);

    // The event callback should have run on a different stack, and poll() should have run on
    // a separate stack too.
    KJ_EXPECT(notOnOurStack(ptr1));
    KJ_EXPECT(notOnOurStack(port.pollStack));

    pool.runSynchronously([&]() {
      // This should run on the same stack where the event callbacks ran.
      KJ_EXPECT(onOurStack(ptr1));
      KJ_EXPECT(onOurStack(port.pollStack));
    });
  }

  KJ_EXPECT(0 == observer.events.size());
}
#endif // KJ_USE_FIBERS

KJ_TEST("retryOnDisconnect") {
  EventLoop loop;
  WaitScope waitScope(loop);

  {
    uint i = 0;
    auto promise = retryOnDisconnect([&]() -> Promise<int> {
      i++;
      return 123;
    });
    KJ_EXPECT(i == 0);
    KJ_EXPECT(promise.wait(waitScope) == 123);
    KJ_EXPECT(i == 1);
  }

  {
    uint i = 0;
    auto promise = retryOnDisconnect([&]() -> Promise<int> {
      if (i++ == 0) {
        return KJ_EXCEPTION(DISCONNECTED, "test disconnect");
      } else {
        return 123;
      }
    });
    KJ_EXPECT(i == 0);
    KJ_EXPECT(promise.wait(waitScope) == 123);
    KJ_EXPECT(i == 2);
  }


  {
    uint i = 0;
    auto promise = retryOnDisconnect([&]() -> Promise<int> {
      if (i++ <= 1) {
        return KJ_EXCEPTION(DISCONNECTED, "test disconnect", i);
      } else {
        return 123;
      }
    });
    KJ_EXPECT(i == 0);
    KJ_EXPECT_THROW_MESSAGE("test disconnect; i = 2",
        promise.ignoreResult().wait(waitScope));
    KJ_EXPECT(i == 2);
  }

  {
    // Test passing a reference to a function.
    struct Func {
      uint i = 0;
      Promise<int> operator()() {
        if (i++ == 0) {
          return KJ_EXCEPTION(DISCONNECTED, "test disconnect");
        } else {
          return 123;
        }
      }
    };
    Func func;

    auto promise = retryOnDisconnect(func);
    KJ_EXPECT(func.i == 0);
    KJ_EXPECT(promise.wait(waitScope) == 123);
    KJ_EXPECT(func.i == 2);
  }
}

#if (__GLIBC__ == 2 && __GLIBC_MINOR__ <= 17)  || (__MINGW32__ && !__MINGW64__)
// manylinux2014-x86 doesn't seem to respect `alignas(16)`. I am guessing this is a glibc issue
// but I don't really know. It uses glibc 2.17, so testing for that and skipping the test makes
// CI work.
//
// MinGW 32-bit also mysteriously fails this test but I am not going to spend time figuring out
// why.
#else
KJ_TEST("capture weird alignment in continuation") {
  struct alignas(16) WeirdAlign {
    ~WeirdAlign() {
      KJ_EXPECT(reinterpret_cast<uintptr_t>(this) % 16 == 0);
    }
    int i;
  };

  EventLoop loop;
  WaitScope waitScope(loop);

  kj::Promise<void> p = kj::READY_NOW;

  WeirdAlign value = { 123 };
  WeirdAlign value2 = { 456 };
  auto p2 = p.then([value, value2]() -> WeirdAlign {
    return { value.i + value2.i };
  });

  KJ_EXPECT(p2.wait(waitScope).i == 579);
}
#endif

KJ_TEST("constPromise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Promise<int> p = constPromise<int, 123>();
  int i = p.wait(waitScope);
  KJ_EXPECT(i == 123);
}

KJ_TEST("EventLoopLocal") {
  static const EventLoopLocal<int> evLocalInt;
  static const EventLoopLocal<Own<Refcounted>> evLocalOwn;

  auto rc1 = kj::refcounted<Refcounted>();
  auto rc2 = kj::refcounted<Refcounted>();;

  {
    EventLoop loop1, loop2;

    {
      WaitScope waitScope(loop1);
      *evLocalInt = 123;
      *evLocalOwn = kj::addRef(*rc1);
    }

    {
      WaitScope waitScope(loop2);
      *evLocalInt = 456;
      *evLocalOwn = kj::addRef(*rc2);
    }

    {
      WaitScope waitScope(loop1);
      KJ_EXPECT(*evLocalInt == 123);
      KJ_EXPECT(evLocalOwn->get() == rc1.get());
    }

    {
      WaitScope waitScope(loop2);
      KJ_EXPECT(*evLocalInt == 456);
      KJ_EXPECT(evLocalOwn->get() == rc2.get());
    }

    KJ_EXPECT(rc1->isShared());
    KJ_EXPECT(rc2->isShared());
  }

  // Destroying the event loop destoys all locals, so these are no longer shared.
  KJ_EXPECT(!rc1->isShared());
  KJ_EXPECT(!rc2->isShared());
}

KJ_TEST("EventLoopObserver") {
  DebugObserver observer;
  EventLoop loop(observer);
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();
  KJ_ASSERT(!paf.promise.poll(waitScope));
  paf.fulfiller->fulfill();
  KJ_ASSERT(paf.promise.poll(waitScope));
  paf.promise.wait(waitScope);

  // no actual call to wait() will happen
  KJ_EXPECT(0 == observer.events.size());
}

class RecordingEvent: public _::Event {
  // Record event name in shared log on fire()

public:
  RecordingEvent(Vector<StringPtr>& log, StringPtr name)
      : Event({}), log(log), name(name) {}

protected:
  void fire() override { log.add(name); }
  void traceEvent(_::TraceBuilder& builder) override {}

private:
  Vector<StringPtr>& log;
  StringPtr name;
};

class SelfDeletingEvent final: public _::Event {
public:
  SelfDeletingEvent(Own<SelfDeletingEvent>& owner, bool permitDestruction)
      : Event({}), owner(owner), permitDestruction(permitDestruction) {}

protected:
  void fire() override {
    if (permitDestruction) {
      permitSelfDestruction();
    }
    owner = nullptr;
  }

  void traceEvent(_::TraceBuilder& builder) override {}

private:
  Own<SelfDeletingEvent>& owner;
  bool permitDestruction;
};

KJ_TEST("Event may delete itself after permitting self-destruction") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Own<SelfDeletingEvent> event;
  event = heap<SelfDeletingEvent>(event, true);

  event->armDepthFirst();
  waitScope.poll();

  KJ_EXPECT(event.get() == nullptr);
}

KJ_TEST("Event may not delete itself without permitting self-destruction") {
  KJ_EXPECT_SIGNAL(SIGABRT, {
    EventLoop loop;
    WaitScope waitScope(loop);
    Own<SelfDeletingEvent> event;
    event = heap<SelfDeletingEvent>(event, false);

    event->armDepthFirst();
    waitScope.poll();
  });
}

KJ_TEST("Event arm methods - single event each type") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  {
    RecordingEvent e(log, "depth");
    e.armDepthFirst();
    waitScope.poll();
    KJ_EXPECT(log.size() == 1);
    KJ_EXPECT(log[0] == "depth");
  }

  log.clear();
  {
    RecordingEvent e(log, "breadth");
    e.armBreadthFirst();
    waitScope.poll();
    KJ_EXPECT(log.size() == 1);
    KJ_EXPECT(log[0] == "breadth");
  }

  log.clear();
  {
    RecordingEvent e(log, "last");
    e.armLast();
    waitScope.poll();
    KJ_EXPECT(log.size() == 1);
    KJ_EXPECT(log[0] == "last");
  }
}

KJ_TEST("Event arm methods - depth-first ordering") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - breadth-first ordering") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armBreadthFirst();
  b.armBreadthFirst();
  c.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - armLast ordering") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armLast();
  b.armLast();
  c.armLast();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "C");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "A");
}

KJ_TEST("Event arm methods - depth before breadth") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A-breadth");
  RecordingEvent b(log, "B-depth");
  RecordingEvent c(log, "C-breadth");
  RecordingEvent d(log, "D-depth");

  a.armBreadthFirst();
  b.armDepthFirst();
  c.armBreadthFirst();
  d.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "B-depth");
  KJ_EXPECT(log[1] == "D-depth");
  KJ_EXPECT(log[2] == "A-breadth");
  KJ_EXPECT(log[3] == "C-breadth");
}

KJ_TEST("Event arm methods - armLast goes after breadth") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A-breadth");
  RecordingEvent b(log, "B-last");
  RecordingEvent c(log, "C-breadth");

  a.armBreadthFirst();
  b.armLast();
  c.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A-breadth");
  KJ_EXPECT(log[1] == "C-breadth");
  KJ_EXPECT(log[2] == "B-last");
}

KJ_TEST("Event arm methods - multiple armLast preserve order relative to each other") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A-breadth");
  RecordingEvent b(log, "B-last");
  RecordingEvent c(log, "C-last");
  RecordingEvent d(log, "D-breadth");

  a.armBreadthFirst();
  b.armLast();
  c.armLast();
  d.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "A-breadth");
  KJ_EXPECT(log[1] == "D-breadth");
  KJ_EXPECT(log[2] == "C-last");
  KJ_EXPECT(log[3] == "B-last");
}

KJ_TEST("Event arm methods - depth, breadth, and last mixed") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A-breadth");
  RecordingEvent b(log, "B-depth");
  RecordingEvent c(log, "C-last");
  RecordingEvent d(log, "D-depth");
  RecordingEvent e(log, "E-breadth");
  RecordingEvent f(log, "F-last");

  a.armBreadthFirst();
  b.armDepthFirst();
  c.armLast();
  d.armDepthFirst();
  e.armBreadthFirst();
  f.armLast();

  waitScope.poll();

  KJ_ASSERT(log.size() == 6);
  KJ_EXPECT(log[0] == "B-depth");
  KJ_EXPECT(log[1] == "D-depth");
  KJ_EXPECT(log[2] == "A-breadth");
  KJ_EXPECT(log[3] == "E-breadth");
  KJ_EXPECT(log[4] == "F-last");
  KJ_EXPECT(log[5] == "C-last");
}

class ChainEvent: public _::Event {
public:
  enum class ArmMethod { DEPTH, BREADTH, LAST };

  ChainEvent(Vector<StringPtr>& log, StringPtr name,
             std::initializer_list<ChainEvent*> toArm = {},
             ArmMethod armMethod = ArmMethod::DEPTH)
      : Event({}), log(log), name(name),
        toArm(kj::heapArray<ChainEvent*>(toArm.begin(), toArm.size())),
        armMethod(armMethod) {}

protected:
  void fire() override {
    log.add(name);
    for (auto* e : toArm) {
      switch (armMethod) {
        case ArmMethod::DEPTH: e->armDepthFirst(); break;
        case ArmMethod::BREADTH: e->armBreadthFirst(); break;
        case ArmMethod::LAST: e->armLast(); break;
      }
    }
  }

  void traceEvent(_::TraceBuilder& builder) override {}

private:
  Vector<StringPtr>& log;
  StringPtr name;
  kj::Array<ChainEvent*> toArm;
  ArmMethod armMethod;
};

KJ_TEST("Event arm methods - depth-first chaining arms at front") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent a(log, "A", {&c}, ChainEvent::ArmMethod::DEPTH);
  ChainEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "C");
  KJ_EXPECT(log[2] == "B");
}

KJ_TEST("Event arm methods - breadth-first chaining arms at back") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent a(log, "A", {&c}, ChainEvent::ArmMethod::BREADTH);
  ChainEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - depth-first queue readded after turn") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent d(log, "D");
  ChainEvent c(log, "C", {&d}, ChainEvent::ArmMethod::DEPTH);
  ChainEvent b(log, "B", {&c}, ChainEvent::ArmMethod::DEPTH);
  ChainEvent a(log, "A", {&b}, ChainEvent::ArmMethod::DEPTH);

  a.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
  KJ_EXPECT(log[3] == "D");
}

KJ_TEST("Event arm methods - chaining multiple events depth-first") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent d(log, "D");
  ChainEvent a(log, "A", {&c, &d}, ChainEvent::ArmMethod::DEPTH);
  ChainEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "C");
  KJ_EXPECT(log[2] == "D");
  KJ_EXPECT(log[3] == "B");
}

KJ_TEST("Event arm methods - chaining multiple events breadth-first") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent d(log, "D");
  ChainEvent a(log, "A", {&c, &d}, ChainEvent::ArmMethod::BREADTH);
  ChainEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
  KJ_EXPECT(log[3] == "D");
}

KJ_TEST("Event arm methods - armLast chaining preserves last position") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent a(log, "A", {&c}, ChainEvent::ArmMethod::LAST);
  ChainEvent b(log, "B");

  a.armDepthFirst();
  b.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - disarm removes event from queue") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armDepthFirst();

  b.disarm();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "C");
}

KJ_TEST("Event arm methods - disarm first event") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armDepthFirst();

  a.disarm();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "B");
  KJ_EXPECT(log[1] == "C");
}

KJ_TEST("Event arm methods - disarm last event") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armDepthFirst();

  c.disarm();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
}

KJ_TEST("Event arm methods - disarm and rearm") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();

  a.disarm();
  a.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "B");
  KJ_EXPECT(log[1] == "A");
}

KJ_TEST("Event arm methods - arming already armed event is no-op") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");

  a.armDepthFirst();
  b.armDepthFirst();
  a.armBreadthFirst();
  a.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "B");
}

KJ_TEST("Event arm methods - complex interleaving") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");
  RecordingEvent d(log, "D");
  RecordingEvent e(log, "E");
  RecordingEvent f(log, "F");

  a.armBreadthFirst();
  b.armDepthFirst();
  c.armLast();
  d.armBreadthFirst();
  e.armDepthFirst();
  f.armLast();

  waitScope.poll();

  KJ_ASSERT(log.size() == 6);
  KJ_EXPECT(log[0] == "B");
  KJ_EXPECT(log[1] == "E");
  KJ_EXPECT(log[2] == "A");
  KJ_EXPECT(log[3] == "D");
  KJ_EXPECT(log[4] == "F");
  KJ_EXPECT(log[5] == "C");
}

KJ_TEST("Event arm methods - nested depth-first from breadth-first") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  ChainEvent c(log, "C");
  ChainEvent a(log, "A", {&c}, ChainEvent::ArmMethod::DEPTH);
  ChainEvent b(log, "B");
  ChainEvent d(log, "D");

  a.armBreadthFirst();
  b.armBreadthFirst();
  d.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "C");
  KJ_EXPECT(log[2] == "B");
  KJ_EXPECT(log[3] == "D");
}

KJ_TEST("Event arm methods - depth-first queue updates with disarm") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armBreadthFirst();

  b.disarm();

  RecordingEvent d(log, "D");
  d.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "D");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - insertion point updates with disarm at breadthFirstInsertPoint") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armBreadthFirst();
  b.armBreadthFirst();
  c.armLast();

  b.disarm();

  RecordingEvent d(log, "D");
  d.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "D");
  KJ_EXPECT(log[2] == "C");
}

KJ_TEST("Event arm methods - insertion point updates with disarm at tail") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");

  a.armBreadthFirst();
  b.armBreadthFirst();

  b.disarm();

  RecordingEvent c(log, "C");
  c.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 2);
  KJ_EXPECT(log[0] == "A");
  KJ_EXPECT(log[1] == "C");
}

KJ_TEST("Event arm methods - turn readds depth-first queue") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");
  RecordingEvent c(log, "C");

  a.armDepthFirst();
  b.armDepthFirst();
  c.armBreadthFirst();

  waitScope.poll(1);

  KJ_ASSERT(log.size() == 1);
  KJ_EXPECT(log[0] == "A");

  RecordingEvent d(log, "D");
  d.armDepthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 4);
  KJ_EXPECT(log[1] == "D");
  KJ_EXPECT(log[2] == "B");
  KJ_EXPECT(log[3] == "C");
}

KJ_TEST("Event arm methods - breadthFirstInsertPoint tracks correctly when head removed") {
  EventLoop loop;
  WaitScope waitScope(loop);
  Vector<StringPtr> log;

  RecordingEvent a(log, "A");
  RecordingEvent b(log, "B");

  a.armBreadthFirst();
  b.armBreadthFirst();

  waitScope.poll(1);

  KJ_ASSERT(log.size() == 1);
  KJ_EXPECT(log[0] == "A");

  RecordingEvent c(log, "C");
  c.armBreadthFirst();

  waitScope.poll();

  KJ_ASSERT(log.size() == 3);
  KJ_EXPECT(log[1] == "B");
  KJ_EXPECT(log[2] == "C");
}

class BusyPollEventPort final: public EventPort {
  // Records poll() and wait() calls in a shared log. wait() fulfills `fulfiller`, if set.

public:
  explicit BusyPollEventPort(Vector<StringPtr>& log): log(log) {}

  bool wait() override {
    log.add("wait");
    KJ_IF_SOME(f, fulfiller) {
      f->fulfill();
      fulfiller = kj::none;
    }
    return false;
  }
  bool poll() override {
    log.add("poll");
    return false;
  }

  kj::Maybe<Own<PromiseFulfiller<void>>> fulfiller;

private:
  Vector<StringPtr>& log;
};

KJ_TEST("busy poll interval 0 polls between turns but not once the queue is empty") {
  Vector<StringPtr> log;
  BusyPollEventPort port(log);
  EventLoop loop(port);
  WaitScope waitScope(loop);
  waitScope.setBusyPollInterval(0);

  RecordingEvent a(log, "a");
  RecordingEvent b(log, "b");
  RecordingEvent c(log, "c");
  a.armBreadthFirst();
  b.armBreadthFirst();
  c.armBreadthFirst();

  auto paf = newPromiseAndFulfiller<void>();
  port.fulfiller = kj::mv(paf.fulfiller);
  paf.promise.wait(waitScope);

  // No poll() after "c", which empties the queue, nor after the turn that completes the promise.
  KJ_EXPECT(strArray(log, ",") == "a,poll,b,poll,c,wait", log);
}

KJ_TEST("busy poll interval N polls after N+1 turns unless the queue is empty") {
  Vector<StringPtr> log;
  BusyPollEventPort port(log);
  EventLoop loop(port);
  WaitScope waitScope(loop);
  waitScope.setBusyPollInterval(2);

  RecordingEvent a(log, "a");
  RecordingEvent b(log, "b");
  RecordingEvent c(log, "c");
  RecordingEvent d(log, "d");
  RecordingEvent e(log, "e");
  RecordingEvent f(log, "f");
  a.armBreadthFirst();
  b.armBreadthFirst();
  c.armBreadthFirst();
  d.armBreadthFirst();
  e.armBreadthFirst();
  f.armBreadthFirst();

  auto paf = newPromiseAndFulfiller<void>();
  port.fulfiller = kj::mv(paf.fulfiller);
  paf.promise.wait(waitScope);

  // "c" is the third turn with work still queued, so poll() runs. "f" is the third turn after
  // that, but it empties the queue, so the loop goes straight to wait().
  KJ_EXPECT(strArray(log, ",") == "a,b,c,poll,d,e,f,wait", log);
}

KJ_TEST("busy poll is skipped on the turn that completes the awaited promise") {
  Vector<StringPtr> log;
  BusyPollEventPort port(log);
  EventLoop loop(port);
  WaitScope waitScope(loop);
  waitScope.setBusyPollInterval(0);

  auto paf = newPromiseAndFulfiller<void>();
  RecordingEvent after(log, "after");
  auto trigger = evalLater([&]() {
    paf.fulfiller->fulfill();
    after.armBreadthFirst();
  }).eagerlyEvaluate(nullptr);

  // `trigger` fulfills `paf` (arming `doneEvent` depth-first) and arms `after` breadth-first.
  // One busy poll runs after `trigger`; then `doneEvent` fires while `after` is still queued,
  // and wait() must return without a second poll().
  paf.promise.wait(waitScope);
  KJ_EXPECT(strArray(log, ",") == "poll", log);

  // Drain `after` cleanly before waitScope goes away.
  waitScope.poll();
  KJ_EXPECT(strArray(log, ",") == "poll,after,poll", log);
}

}  // namespace
}  // namespace kj
