// Copyright (c) 2019 Cloudflare, Inc. and contributors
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

#if _WIN32
#include "win32-api-version.h"
#endif

#include "async.h"
#include "debug.h"
#include "thread.h"
#include "mutex.h"
#include <kj/test.h>

#include <atomic>
#include <thread>

#if _WIN32
#include <windows.h>
#include "windows-sanity.h"
inline void delay() { Sleep(10); }
#else
#include <unistd.h>
inline void delay() { usleep(10000); }
#endif

// This file is #included from async-unix-xthread-test.c++ and async-win32-xthread-test.c++ after
// defining KJ_XTHREAD_TEST_SETUP_LOOP to set up a loop with the corresponding EventPort.
#ifndef KJ_XTHREAD_TEST_SETUP_LOOP
#define KJ_XTHREAD_TEST_SETUP_LOOP \
  EventLoop loop; \
  WaitScope waitScope(loop)
#endif

namespace kj {
namespace {

KJ_TEST("Executor::isCurrent() and tryGetCurrentThreadExecutor()") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  const Executor& executor = getCurrentThreadExecutor();

  KJ_EXPECT(executor.isCurrent());
  KJ_IF_SOME(current, tryGetCurrentThreadExecutor()) {
    KJ_EXPECT(&current == &executor);
  } else {
    KJ_FAIL_EXPECT("expected a current executor");
  }

  Thread([&]() noexcept {
    // This thread has no event loop at all.
    KJ_EXPECT(!executor.isCurrent());
    KJ_EXPECT(tryGetCurrentThreadExecutor() == kj::none);

    Own<const Executor> otherExecutor;
    {
      // A thread running a *different* event loop still isn't `executor`'s.
      EventLoop otherLoop;
      WaitScope otherWaitScope(otherLoop);
      KJ_EXPECT(!executor.isCurrent());
      KJ_EXPECT(getCurrentThreadExecutor().isCurrent());
      otherExecutor = getCurrentThreadExecutor().addRef();
    }

    // An executor whose loop has been destroyed is no longer anyone's current executor.
    KJ_EXPECT(!otherExecutor->isCurrent());
  });
}

class TestWakeable final: public _::CrossThreadWakeable {
public:
  TestWakeable() = default;
  explicit TestWakeable(Function<void()> run): run(kj::mv(run)) {}

  Function<void()> run;
  uint cancellations = 0;

  void runOnEventLoop() override { run(); }
  void cancelOnLoopExit() noexcept override { ++cancellations; }
};

class WakeableTestEvent final: public _::Event {
public:
  WakeableTestEvent(): Event({}) {}
  uint fires = 0;
  void fire() override { ++fires; }
  void traceEvent(_::TraceBuilder& builder) override {}
};

KJ_TEST("cross-thread wakeable arms an event from loopless and event loop threads") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  const auto& executor = getCurrentThreadExecutor();
  WakeableTestEvent event;

  TestWakeable wakeable([&]() {
    KJ_EXPECT(executor.isCurrent());
    event.armBreadthFirst();
  });

  Thread([&]() {
    KJ_EXPECT(tryGetCurrentThreadExecutor() == kj::none);
    KJ_EXPECT(wakeable.tryEnqueue(executor));
  });
  KJ_EXPECT(event.fires == 0);
  waitScope.poll();
  KJ_EXPECT(event.fires == 1);

  Thread([&]() {
    EventLoop otherLoop;
    WaitScope otherWaitScope(otherLoop);
    KJ_EXPECT(!executor.isCurrent());
    KJ_EXPECT(wakeable.tryEnqueue(executor));
  });
  waitScope.poll();
  KJ_EXPECT(event.fires == 2);
}

KJ_TEST("cross-thread wakeable can be re-enqueued during dispatch") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  const auto& executor = getCurrentThreadExecutor();
  uint calls = 0;
  TestWakeable wakeable;
  wakeable.run = [&]() {
    if (++calls == 1) {
      KJ_EXPECT(wakeable.tryEnqueue(executor));
    } else if (calls == 2) {
      Thread([&]() { KJ_EXPECT(wakeable.tryEnqueue(executor)); });
    }
  };

  KJ_ASSERT(wakeable.tryEnqueue(executor));
  for (uint expected = 1; expected <= 3; ++expected) {
    waitScope.poll();
    KJ_EXPECT(calls == expected);
  }
}

KJ_TEST("cross-thread wakeable can be dequeued before dispatch or during its batch") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  const auto& executor = getCurrentThreadExecutor();
  {
    TestWakeable queued([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
    Thread([&]() {
      KJ_ASSERT(queued.tryEnqueue(executor));
      KJ_EXPECT_THROW_MESSAGE("must dequeue on the target event loop", queued.tryDequeue(executor));
    });
    KJ_EXPECT(queued.tryDequeue(executor));
    KJ_EXPECT(!queued.tryDequeue(executor));
    KJ_EXPECT(queued.cancellations == 0);
  }

  auto next = kj::heap<TestWakeable>([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
  TestWakeable first;
  first.run = [&]() {
    KJ_EXPECT(!first.tryDequeue(executor));
    KJ_ASSERT(next->tryDequeue(executor));
    KJ_EXPECT(next->cancellations == 0);
    next = nullptr;
  };
  bool ranLast = false;
  TestWakeable last([&]() { ranLast = true; });
  KJ_ASSERT(first.tryEnqueue(executor));
  KJ_ASSERT(next->tryEnqueue(executor));
  KJ_ASSERT(last.tryEnqueue(executor));
  waitScope.poll();
  KJ_EXPECT(next.get() == nullptr);
  KJ_EXPECT(ranLast);
}

KJ_TEST("cross-thread wakeable can be dequeued after the WaitScope exits") {
  EventLoop loop;
  const auto& executor = loop.getExecutor();
  TestWakeable queued([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
  {
    WaitScope waitScope(loop);
    KJ_ASSERT(queued.tryEnqueue(executor));
  }
  KJ_EXPECT(!executor.isCurrent());
  Thread([&]() { KJ_EXPECT_THROW(FAILED, queued.tryDequeue(executor)); });
  KJ_EXPECT(queued.tryDequeue(executor));

  KJ_ASSERT(queued.tryEnqueue(executor));
  Thread([&]() {
    WaitScope waitScope(loop);
    KJ_EXPECT(queued.tryDequeue(executor));
  });
}

KJ_TEST("cross-thread wakeables share one port wake per batch") {
  class CountingPort final: public EventPort {
  public:
    bool failWake = true;
    mutable uint wakes = 0;
    uint consumed = 0;
    bool wait() override { KJ_FAIL_ASSERT("unexpected wait"); }
    bool poll() override {
      if (consumed == wakes) return false;
      consumed = wakes;
      return true;
    }
    void wake() const override {
      if (failWake) EventPort::wake();
      ++wakes;
    }
  } port;
  EventLoop loop(port);
  WaitScope waitScope(loop);
  const auto& executor = getCurrentThreadExecutor();

  uint calls = 0;
  TestWakeable first([&]() { ++calls; });
  TestWakeable second([&]() { ++calls; });
  KJ_EXPECT_THROW(UNIMPLEMENTED, first.tryEnqueue(executor));
  port.failWake = false;
  for (uint batch = 1; batch <= 2; ++batch) {
    KJ_ASSERT(first.tryEnqueue(executor));
    KJ_ASSERT(second.tryEnqueue(executor));
    KJ_EXPECT(port.wakes == batch);
    waitScope.poll();
    KJ_EXPECT(calls == 2 * batch);
  }

  auto before = newPromiseAndCrossThreadFulfiller<void>();
  before.fulfiller->fulfill();
  KJ_ASSERT(first.tryEnqueue(executor));
  before.promise = nullptr;
  KJ_EXPECT(port.wakes == 3);
  waitScope.poll();
  KJ_EXPECT(calls == 5);

  auto after = newPromiseAndCrossThreadFulfiller<void>();
  KJ_ASSERT(second.tryEnqueue(executor));
  after.fulfiller->fulfill();
  KJ_ASSERT(second.tryDequeue(executor));
  KJ_EXPECT(port.wakes == 4);
  waitScope.poll();
  after.promise.wait(waitScope);
  KJ_EXPECT(calls == 5);
}

class ThrowingWakeablePort final: public EventPort {
public:
  mutable bool pending = false;
  uint failures = 0;
  uint failCount = 1;
  bool wait() override { KJ_FAIL_ASSERT("unexpected wait"); }
  bool poll() override {
    bool result = pending;
    pending = false;
    return result;
  }
  void wake() const override { pending = true; }
  void setRunnable(bool runnable) override {
    if (runnable && failures < failCount) {
      if (++failures == 1) KJ_FAIL_ASSERT("first setRunnable failed");
      KJ_FAIL_ASSERT("second setRunnable failed");
    }
  }
};

KJ_TEST("cross-thread wakeables finish the batch when arming an event throws") {
  ThrowingWakeablePort port;
  EventLoop loop(port);
  WaitScope waitScope(loop);
  const auto& executor = getCurrentThreadExecutor();
  WakeableTestEvent event;
  bool ranLast = false;
  TestWakeable first([&]() { event.armBreadthFirst(); });
  TestWakeable second([]() { KJ_FAIL_ASSERT("secondary failure"); });
  TestWakeable last([&]() { ranLast = true; });
  KJ_ASSERT(first.tryEnqueue(executor));
  KJ_ASSERT(second.tryEnqueue(executor));
  KJ_ASSERT(last.tryEnqueue(executor));
  KJ_EXPECT_LOG(ERROR, "secondary failure");
  KJ_EXPECT_THROW_MESSAGE("setRunnable failed", waitScope.poll());
  KJ_EXPECT(ranLast);
  waitScope.poll();
  KJ_EXPECT(event.fires == 1);
}

KJ_TEST("cross-thread wakeables are not stranded when dispatch throws") {
  ThrowingWakeablePort port;
  port.failCount = 2;
  EventLoop loop(port);
  WaitScope waitScope(loop);
  const auto& executor = getCurrentThreadExecutor();
  WakeableTestEvent event;
  TestWakeable arm([&]() { event.armBreadthFirst(); });
  uint calls = 0;
  TestWakeable first([&]() { ++calls; });
  TestWakeable second([&]() { ++calls; });
  auto promise = executor.executeAsync([]() {});
  KJ_ASSERT(arm.tryEnqueue(executor));
  KJ_ASSERT(first.tryEnqueue(executor));
  KJ_EXPECT_LOG(ERROR, "second setRunnable failed");
  KJ_EXPECT_THROW_MESSAGE("first setRunnable failed", waitScope.poll());
  KJ_EXPECT(port.failures == 2);
  KJ_EXPECT(calls == 1);
  KJ_EXPECT(!port.pending);
  KJ_ASSERT(second.tryEnqueue(executor));
  KJ_EXPECT(port.pending);
  waitScope.poll();
  KJ_EXPECT(event.fires == 1);
  KJ_EXPECT(calls == 2);
  promise.wait(waitScope);
}

KJ_TEST("cross-thread wakeable shares a fresh wake with work left by interrupted dispatch") {
  ThrowingWakeablePort port;
  EventLoop loop(port);
  WaitScope waitScope(loop);
  const auto& executor = getCurrentThreadExecutor();
  auto promise = executor.executeAsync([]() {});
  auto pending = newPromiseAndCrossThreadFulfiller<void>();
  pending.fulfiller->fulfill();
  KJ_EXPECT_THROW_MESSAGE("first setRunnable failed", waitScope.poll());
  KJ_EXPECT(port.pending);

  bool ran = false;
  TestWakeable wakeable([&]() { ran = true; });
  KJ_ASSERT(wakeable.tryEnqueue(executor));
  pending.promise = nullptr;
  waitScope.poll();
  KJ_EXPECT(ran);
  promise.wait(waitScope);
}

KJ_TEST("cross-thread wakeable propagates errors when polling starts during unwind") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  TestWakeable wakeable([]() { KJ_FAIL_ASSERT("callback failure"); });
  KJ_ASSERT(wakeable.tryEnqueue(getCurrentThreadExecutor()));
  KJ_EXPECT_THROW_MESSAGE("outer failure", {
    KJ_DEFER({
      KJ_EXPECT_THROW_MESSAGE("callback failure", waitScope.poll());
    });
    KJ_FAIL_ASSERT("outer failure");
  });
}

KJ_TEST("cross-thread wakeable can destroy itself during dispatch or loop exit") {
  class SelfDeletingWakeable final: public _::CrossThreadWakeable {
  public:
    SelfDeletingWakeable(Own<SelfDeletingWakeable>& owner, const Executor& executor)
        : owner(owner), executor(executor) {}

    void runOnEventLoop() noexcept override {
      KJ_EXPECT(executor.isCurrent());
      owner = nullptr;
    }

    void cancelOnLoopExit() noexcept override {
      KJ_EXPECT(!executor.isCurrent());
      KJ_EXPECT(!tryEnqueue(executor));
      owner = nullptr;
    }

  private:
    Own<SelfDeletingWakeable>& owner;
    const Executor& executor;
  };

  for (bool dispatch: {false, true}) {
    Own<SelfDeletingWakeable> first;
    bool ranSecond = false;
    TestWakeable second([&]() { ranSecond = true; });
    {
      KJ_XTHREAD_TEST_SETUP_LOOP;
      const auto& executor = getCurrentThreadExecutor();
      first = kj::heap<SelfDeletingWakeable>(first, executor);
      KJ_ASSERT(first->tryEnqueue(executor));
      KJ_ASSERT(second.tryEnqueue(executor));
      if (dispatch) waitScope.poll();
      KJ_EXPECT((first.get() == nullptr) == dispatch);
    }
    KJ_EXPECT(first.get() == nullptr);
    KJ_EXPECT(ranSecond == dispatch);
    KJ_EXPECT(second.cancellations == (dispatch ? 0 : 1));
  }
}

KJ_TEST("cross-thread wakeable can dequeue and destroy the next node during loop exit") {
  class RemoveNext final: public _::CrossThreadWakeable {
  public:
    RemoveNext(const Executor& executor, Own<TestWakeable>& next)
        : executor(executor), next(next) {}

    void runOnEventLoop() noexcept override { KJ_FAIL_EXPECT("unexpected dispatch"); }
    void cancelOnLoopExit() noexcept override {
      KJ_EXPECT(!executor.isCurrent());
      KJ_EXPECT(!tryDequeue(executor));
      Thread([&]() { KJ_EXPECT_THROW(FAILED, next->tryDequeue(executor)); });
      KJ_ASSERT(next->tryDequeue(executor));
      KJ_EXPECT(next->cancellations == 0);
      next = nullptr;
    }

  private:
    const Executor& executor;
    Own<TestWakeable>& next;
  };

  Own<const Executor> executor;
  auto next = kj::heap<TestWakeable>([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
  Own<RemoveNext> first;
  TestWakeable last([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
  {
    KJ_XTHREAD_TEST_SETUP_LOOP;
    executor = getCurrentThreadExecutor().addRef();
    first = kj::heap<RemoveNext>(*executor, next);
    KJ_ASSERT(first->tryEnqueue(*executor));
    KJ_ASSERT(next->tryEnqueue(*executor));
    KJ_ASSERT(last.tryEnqueue(*executor));
  }
  KJ_EXPECT(next.get() == nullptr);
  KJ_EXPECT(last.cancellations == 1);
  KJ_EXPECT(!last.tryDequeue(*executor));
  Thread([&]() { KJ_EXPECT(!last.tryDequeue(*executor)); });
}

KJ_TEST("cross-thread wakeable enqueue racing with loop exit is canceled or rejected") {
  TestWakeable racing([]() { KJ_FAIL_EXPECT("unexpected dispatch"); });
  Own<const Executor> executor;
  bool accepted = false;
  {
    MutexGuarded<uint> ready(0);
    auto synchronize = [&]() {
      auto lock = ready.lockExclusive();
      ++*lock;
      lock.wait([](uint count) { return count == 2; });
    };
    Own<Thread> thread;
    {
      KJ_XTHREAD_TEST_SETUP_LOOP;
      executor = getCurrentThreadExecutor().addRef();
      thread = kj::heap<Thread>([&]() {
        synchronize();
        accepted = racing.tryEnqueue(*executor);
      });
      synchronize();
    }
  }
  KJ_EXPECT(racing.cancellations == (accepted ? 1 : 0));
  KJ_EXPECT(!racing.tryEnqueue(*executor));
  KJ_EXPECT(racing.cancellations == (accepted ? 1 : 0));
}

KJ_TEST("cross-thread wakeable coalesces concurrent notifications without losing work") {
  KJ_XTHREAD_TEST_SETUP_LOOP;
  const auto& executor = getCurrentThreadExecutor();
  constexpr uint THREAD_COUNT = 4;
  constexpr uint PER_THREAD = 10000;
  auto done = newPromiseAndFulfiller<void>();
  std::atomic<uint> pending(0);
  uint received = 0;
  TestWakeable wakeable([&]() {
    KJ_EXPECT(executor.isCurrent());
    uint count = pending.exchange(0);
    KJ_EXPECT(count > 0);
    received += count;
    if (received == THREAD_COUNT * PER_THREAD) done.fulfiller->fulfill();
  });

  Vector<Own<Thread>> threads;
  for (uint index = 0; index < THREAD_COUNT; ++index) {
    threads.add(kj::heap<Thread>([&]() noexcept {
      for (uint iteration = 0; iteration < PER_THREAD; ++iteration) {
        if (pending.fetch_add(1) == 0) {
          KJ_ASSERT(wakeable.tryEnqueue(executor));
        }
      }
    }));
  }
  done.promise.wait(waitScope);
  KJ_EXPECT(received == THREAD_COUNT * PER_THREAD);
  KJ_EXPECT(pending.load() == 0);
}

KJ_TEST("synchronous simple cross-thread events") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<uint>> fulfiller;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    isChild = true;

    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<uint>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    KJ_ASSERT(paf.promise.wait(waitScope) == 123);

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_ASSERT(!isChild);

    KJ_EXPECT_THROW_MESSAGE("test exception", exec->executeSync([&]() {
      KJ_ASSERT(isChild);
      KJ_FAIL_ASSERT("test exception");
    }));

    uint i = exec->executeSync([&]() {
      KJ_ASSERT(isChild);
      fulfiller->fulfill(123);
      return 456;
    });
    KJ_EXPECT(i == 456);

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("asynchronous simple cross-thread events") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<uint>> fulfiller;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    isChild = true;

    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<uint>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    KJ_ASSERT(paf.promise.wait(waitScope) == 123);

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_ASSERT(!isChild);

    KJ_EXPECT_THROW_MESSAGE("test exception", exec->executeAsync([&]() {
      KJ_ASSERT(isChild);
      KJ_FAIL_ASSERT("test exception");
    }).wait(waitScope));

    Promise<uint> promise = exec->executeAsync([&]() {
      KJ_ASSERT(isChild);
      fulfiller->fulfill(123);
      return 456u;
    });
    KJ_EXPECT(promise.wait(waitScope) == 456);

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("synchronous promise cross-thread events") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<uint>> fulfiller;  // accessed only from the subthread
  Promise<uint> promise = nullptr;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    isChild = true;

    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<uint>();
    fulfiller = kj::mv(paf.fulfiller);

    auto paf2 = newPromiseAndFulfiller<uint>();
    promise = kj::mv(paf2.promise);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    KJ_ASSERT(paf.promise.wait(waitScope) == 123);

    paf2.fulfiller->fulfill(321);

    // Make sure reply gets sent.
    loop.run();

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_ASSERT(!isChild);

    KJ_EXPECT_THROW_MESSAGE("test exception", exec->executeSync([&]() {
      KJ_ASSERT(isChild);
      return kj::Promise<void>(KJ_EXCEPTION(FAILED, "test exception"));
    }));

    uint i = exec->executeSync([&]() {
      KJ_ASSERT(isChild);
      fulfiller->fulfill(123);
      return kj::mv(promise);
    });
    KJ_EXPECT(i == 321);

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("asynchronous promise cross-thread events") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<uint>> fulfiller;  // accessed only from the subthread
  Promise<uint> promise = nullptr;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    isChild = true;

    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<uint>();
    fulfiller = kj::mv(paf.fulfiller);

    auto paf2 = newPromiseAndFulfiller<uint>();
    promise = kj::mv(paf2.promise);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    KJ_ASSERT(paf.promise.wait(waitScope) == 123);

    paf2.fulfiller->fulfill(321);

    // Make sure reply gets sent.
    loop.run();

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_ASSERT(!isChild);

    KJ_EXPECT_THROW_MESSAGE("test exception", exec->executeAsync([&]() {
      KJ_ASSERT(isChild);
      return kj::Promise<void>(KJ_EXCEPTION(FAILED, "test exception"));
    }).wait(waitScope));

    Promise<uint> promise2 = exec->executeAsync([&]() {
      KJ_ASSERT(isChild);
      fulfiller->fulfill(123);
      return kj::mv(promise);
    });
    KJ_EXPECT(promise2.wait(waitScope) == 321);

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("cancel cross-thread event before it runs") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    *executor.lockExclusive() = getCurrentThreadExecutor();

    // We never run the loop here, so that when the event is canceled, it's still queued.

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    volatile bool called = false;
    {
      Promise<uint> promise = exec->executeAsync([&]() { called = true; return 123u; });
      delay();
      KJ_EXPECT(!promise.poll(waitScope));
    }
    KJ_EXPECT(!called);

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("cancel cross-thread event while it runs") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread

  // We use `noexcept` so that any uncaught exceptions immediately terminate the process without
  // unwinding. Otherwise, the unwind would likely deadlock waiting for some synchronization with
  // the other thread.
  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    paf.promise.wait(waitScope);

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    {
      // Use relaxed accesses so this flag does not synchronize the executor's state
      // write with cancellation's state read, which would hide the race from TSan.
      std::atomic<bool> called = false;
      Promise<uint> promise = exec->executeAsync([&]() -> kj::Promise<uint> {
        called.store(true, std::memory_order_relaxed);
        return kj::NEVER_DONE;
      });
      while (!called.load(std::memory_order_relaxed)) {
        delay();
      }
      KJ_EXPECT(!promise.poll(waitScope));
    }

    exec->executeSync([&]() { fulfiller->fulfill(); });

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("cross-thread cancellation in both directions at once") {
  MutexGuarded<kj::Maybe<const Executor&>> childExecutor;
  MutexGuarded<kj::Maybe<const Executor&>> parentExecutor;

  MutexGuarded<uint> readyCount(0);

  thread_local uint threadNumber = 0;
  thread_local bool receivedFinalCall = false;

  // Code to execute simultaneously in two threads...
  // We mark this noexcept so that any exceptions thrown will immediately invoke the termination
  // handler, skipping any destructors that would deadlock.
  auto simultaneous = [&](MutexGuarded<kj::Maybe<const Executor&>>& selfExecutor,
                          MutexGuarded<kj::Maybe<const Executor&>>& otherExecutor,
                          uint threadCount) noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    *selfExecutor.lockExclusive() = getCurrentThreadExecutor();

    const Executor* exec;
    {
      auto lock = otherExecutor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    // Create a ton of cross-thread promises to cancel.
    Vector<Promise<void>> promises;
    for (uint i = 0; i < 1000; i++) {
      promises.add(exec->executeAsync([&]() -> kj::Promise<void> {
        return kj::Promise<void>(kj::NEVER_DONE)
            .attach(kj::defer([wasThreadNumber = threadNumber]() {
          // Make sure destruction happens in the correct thread.
          KJ_ASSERT(threadNumber == wasThreadNumber);
        }));
      }));
    }

    // Signal other thread that we're done queueing, and wait for it to signal same.
    {
      auto lock = readyCount.lockExclusive();
      ++*lock;
      lock.wait([&](uint i) { return i >= threadCount; });
    }

    // Run event loop to start all executions queued by the other thread.
    waitScope.poll();
    loop.run();

    // Signal other thread that we've run the loop, and wait for it to signal same.
    {
      auto lock = readyCount.lockExclusive();
      ++*lock;
      lock.wait([&](uint i) { return i >= threadCount * 2; });
    }

    // Cancel all the promises.
    promises.clear();

    // All our cancellations completed, but the other thread may still be waiting for some
    // cancellations from us. We need to pump our event loop to make sure we continue handling
    // those cancellation requests. In particular we'll queue a function to the other thread and
    // wait for it to complete. The other thread will queue its own function to this thread just
    // before completing the function we queued to it.
    receivedFinalCall = false;
    exec->executeAsync([&]() { receivedFinalCall = true; }).wait(waitScope);

    // To be safe, make sure we've actually executed the function that the other thread queued to
    // us by repeatedly polling until `receivedFinalCall` becomes true in this thread.
    while (!receivedFinalCall) {
      waitScope.poll();
      loop.run();
    }

    // OK, signal other that we're all done.
    *otherExecutor.lockExclusive() = kj::none;

    // Wait until other thread sets executor to null, as a way to tell us to quit.
    selfExecutor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  };

  {
    Thread thread([&]() {
      threadNumber = 1;
      simultaneous(childExecutor, parentExecutor, 2);
    });

    threadNumber = 0;
    simultaneous(parentExecutor, childExecutor, 2);
  }

  // Let's even have a three-thread version, with cyclic cancellation requests.
  MutexGuarded<kj::Maybe<const Executor&>> child2Executor;
  *readyCount.lockExclusive() = 0;

  {
    Thread thread1([&]() {
      threadNumber = 1;
      simultaneous(childExecutor, child2Executor, 3);
    });

    Thread thread2([&]() {
      threadNumber = 2;
      simultaneous(child2Executor, parentExecutor, 3);
    });

    threadNumber = 0;
    simultaneous(parentExecutor, childExecutor, 3);
  }
}

KJ_TEST("cross-thread cancellation cycle") {
  // Another multi-way cancellation test where we set up an actual cycle between three threads
  // waiting on each other to complete a single event.

  MutexGuarded<kj::Maybe<const Executor&>> child1Executor, child2Executor;

  Own<PromiseFulfiller<void>> fulfiller1, fulfiller2;

  auto threadMain = [](MutexGuarded<kj::Maybe<const Executor&>>& executor,
                       Own<PromiseFulfiller<void>>& fulfiller) noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    paf.promise.wait(waitScope);

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  };

  Thread thread1([&]() noexcept { threadMain(child1Executor, fulfiller1); });
  Thread thread2([&]() noexcept { threadMain(child2Executor, fulfiller2); });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;
    auto& parentExecutor = getCurrentThreadExecutor();

    const Executor* exec1;
    {
      auto lock = child1Executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec1 = &KJ_ASSERT_NONNULL(*lock);
    }
    const Executor* exec2;
    {
      auto lock = child2Executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec2 = &KJ_ASSERT_NONNULL(*lock);
    }

    // Create an event that cycles through both threads and back to this one, and then cancel it.
    bool cycleAllDestroyed = false;
    {
      auto paf = kj::newPromiseAndFulfiller<void>();
      Promise<uint> promise = exec1->executeAsync([&]() -> kj::Promise<uint> {
        return exec2->executeAsync([&]() -> kj::Promise<uint> {
          return parentExecutor.executeAsync([&]() -> kj::Promise<uint> {
            paf.fulfiller->fulfill();
            return kj::Promise<uint>(kj::NEVER_DONE).attach(kj::defer([&]() {
              cycleAllDestroyed = true;
            }));
          });
        });
      });

      // Wait until the cycle has come all the way around.
      paf.promise.wait(waitScope);

      KJ_EXPECT(!promise.poll(waitScope));
    }

    KJ_EXPECT(cycleAllDestroyed);

    exec1->executeSync([&]() { fulfiller1->fulfill(); });
    exec2->executeSync([&]() { fulfiller2->fulfill(); });

    *child1Executor.lockExclusive() = kj::none;
    *child2Executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("call own thread's executor") {
  KJ_XTHREAD_TEST_SETUP_LOOP;

  auto& executor = getCurrentThreadExecutor();

  {
    uint i = executor.executeSync([]() {
      return 123u;
    });
    KJ_EXPECT(i == 123);
  }

  KJ_EXPECT_THROW_MESSAGE(
      "can't call executeSync() on own thread's executor with a promise-returning function",
      executor.executeSync([]() { return kj::yield(); }));

  {
    uint i = executor.executeAsync([]() {
      return 123u;
    }).wait(waitScope);
    KJ_EXPECT(i == 123);
  }
}

KJ_TEST("synchronous cross-thread event disconnected") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  Thread thread([&]() noexcept {
    isChild = true;

    {
      KJ_XTHREAD_TEST_SETUP_LOOP;

      auto paf = newPromiseAndFulfiller<void>();
      fulfiller = kj::mv(paf.fulfiller);

      *executor.lockExclusive() = getCurrentThreadExecutor();

      paf.promise.wait(waitScope);

      // Exit the event loop!
    }

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    Own<const Executor> exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = KJ_ASSERT_NONNULL(*lock).addRef();
    }

    KJ_EXPECT(!isChild);

    KJ_EXPECT(exec->isLive());

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop exited before cross-thread event could complete",
        exec->executeSync([&]() -> Promise<void> {
          fulfiller->fulfill();
          return kj::NEVER_DONE;
        }));

    KJ_EXPECT(!exec->isLive());

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop has exited",
        exec->executeSync([&]() {}));

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("asynchronous cross-thread event disconnected") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  Thread thread([&]() noexcept {
    isChild = true;

    {
      KJ_XTHREAD_TEST_SETUP_LOOP;

      auto paf = newPromiseAndFulfiller<void>();
      fulfiller = kj::mv(paf.fulfiller);

      *executor.lockExclusive() = getCurrentThreadExecutor();

      paf.promise.wait(waitScope);

      // Exit the event loop!
    }

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<const Executor> exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = KJ_ASSERT_NONNULL(*lock).addRef();
    }

    KJ_EXPECT(!isChild);

    KJ_EXPECT(exec->isLive());

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop exited before cross-thread event could complete",
        exec->executeAsync([&]() -> Promise<void> {
          fulfiller->fulfill();
          return kj::NEVER_DONE;
        }).wait(waitScope));

    KJ_EXPECT(!exec->isLive());

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop has exited",
        exec->executeAsync([&]() {}).wait(waitScope));

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("cross-thread event disconnected before it runs") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  thread_local bool isChild = false;  // to assert which thread we're in

  Thread thread([&]() noexcept {
    isChild = true;

    KJ_XTHREAD_TEST_SETUP_LOOP;

    *executor.lockExclusive() = getCurrentThreadExecutor();

    // Don't actually run the event loop. Destroy it when the other thread signals us to.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<const Executor> exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = KJ_ASSERT_NONNULL(*lock).addRef();
    }

    KJ_EXPECT(!isChild);

    KJ_EXPECT(exec->isLive());

    auto promise = exec->executeAsync([&]() {
      KJ_LOG(ERROR, "shouldn't have executed");
    });
    KJ_EXPECT(!promise.poll(waitScope));

    *executor.lockExclusive() = kj::none;

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop exited before cross-thread event could complete",
        promise.wait(waitScope));

    KJ_EXPECT(!exec->isLive());
  })();
}

KJ_TEST("cross-thread event disconnected without holding Executor ref") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread
  thread_local bool isChild = false;  // to assert which thread we're in

  Thread thread([&]() noexcept {
    isChild = true;

    {
      KJ_XTHREAD_TEST_SETUP_LOOP;

      auto paf = newPromiseAndFulfiller<void>();
      fulfiller = kj::mv(paf.fulfiller);

      *executor.lockExclusive() = getCurrentThreadExecutor();

      paf.promise.wait(waitScope);

      // Exit the event loop!
    }

    // Wait until parent thread sets executor to null, as a way to tell us to quit.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_EXPECT(!isChild);

    KJ_EXPECT(exec->isLive());

    KJ_EXPECT_THROW_MESSAGE(
        "Executor's event loop exited before cross-thread event could complete",
        exec->executeSync([&]() -> Promise<void> {
          fulfiller->fulfill();
          return kj::NEVER_DONE;
        }));

    // Can't check `exec->isLive()` because it's been destroyed by now.

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("detached cross-thread event doesn't cause crash") {
  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread

  // Set once the detached event has begun executing on the subthread.
  MutexGuarded<bool> eventStarted(false);

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    paf.promise.wait(waitScope);

    // Without this poll(), we don't attempt to reply to the other thread? But this isn't required
    // in other tests, for some reason? Oh well.
    waitScope.poll();

    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });
  });

  ([&]() noexcept {
    {
      KJ_XTHREAD_TEST_SETUP_LOOP;

      const Executor* exec;
      {
        auto lock = executor.lockExclusive();
        lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
        exec = &KJ_ASSERT_NONNULL(*lock);
      }

      exec->executeAsync([&]() -> kj::Promise<void> {
        // Signal that the event has started running.
        *eventStarted.lockExclusive() = true;

        // Make sure other thread gets time to exit its EventLoop.
        delay();
        delay();
        delay();
        fulfiller->fulfill();
        return kj::READY_NOW;
      }).detach([&](kj::Exception&& e) {
        KJ_LOG(ERROR, e);
      });

      // Wait until the event has started; destroying the loop while it was still queued would
      // cancel it, so fulfill() would never run and the subthread would block forever.
      eventStarted.lockExclusive().wait([](bool started) { return started; });

      // Now we'll destroy our EventLoop. That *should* cause detached promises to be destroyed,
      // thereby cancelling it, before disabling our own executor. However, at one point in the
      // past, our executor was shut down first, followed by destroying detached promises, which
      // led to an abort because the other thread had no way to reply back to this thread.
    }

    *executor.lockExclusive() = kj::none;
  })();
}

KJ_TEST("cross-thread event cancel requested while destination thread being destroyed") {
  // This exercises the code in Executor::Impl::disconnect() which tears down the list of
  // cross-thread events which have already been canceled. At one point this code had a bug which
  // would cause it to throw if any events were present in the cancel list.

  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    // Wait for other thread to start a cross-thread task.
    paf.promise.wait(waitScope);

    // Let the other thread know, out-of-band, that the task is running, so that it can now request
    // cancellation. We do this by setting `executor` to null (but we could also use some separate
    // MutexGuarded conditional variable instead).
    *executor.lockExclusive() = kj::none;

    // Give other thread a chance to request cancellation of the promise.
    delay();

    // now we exit the event loop
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_EXPECT(exec->isLive());

    auto promise = exec->executeAsync([&]() -> Promise<void> {
      fulfiller->fulfill();
      return kj::NEVER_DONE;
    });

    // Wait for the other thread to signal to us that it has indeed started executing our task.
    executor.lockExclusive().wait([](auto& val) { return val == kj::none; });

    // Cancel the promise.
    promise = nullptr;
  })();
}

KJ_TEST("cross-thread event canceled while destination thread disconnects it") {
  // The destination thread's event loop exits while our event is still executing there. Its
  // disconnect() destroys the event's promise, then queues a reply back to us, then marks the event
  // DONE. If we drop our promise before the event is DONE, ensureDoneOrCanceled() finds the loop
  // gone and waits for DONE; it must then still remove the event from our reply queue, because our
  // loop never got to dispatch the reply.

  MutexGuarded<kj::Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  MutexGuarded<bool> destroyingPromise(false);
  Own<PromiseFulfiller<void>> fulfiller;  // accessed only from the subthread

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = newPromiseAndFulfiller<void>();
    fulfiller = kj::mv(paf.fulfiller);

    *executor.lockExclusive() = getCurrentThreadExecutor();

    // Wait for the other thread's event to start, then exit the event loop with it still running.
    paf.promise.wait(waitScope);
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<const Executor> exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](kj::Maybe<const Executor&> value) { return value != kj::none; });
      exec = KJ_ASSERT_NONNULL(*lock).addRef();
    }

    auto promise = exec->executeAsync([&]() -> Promise<void> {
      fulfiller->fulfill();
      return Promise<void>(kj::NEVER_DONE).attach(kj::defer([&]() {
        // disconnect() runs this before it queues the reply and marks the event DONE. Give the
        // other thread time to start canceling in between.
        *destroyingPromise.lockExclusive() = true;
        delay();
      }));
    });

    // Don't turn our event loop, so the reply stays queued.
    destroyingPromise.lockExclusive().wait([](bool value) { return value; });
    promise = nullptr;
  })();
}

KJ_TEST("cross-thread fulfiller") {
  MutexGuarded<Maybe<Own<PromiseFulfiller<int>>>> fulfillerMutex;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = kj::newPromiseAndCrossThreadFulfiller<int>();
    *fulfillerMutex.lockExclusive() = kj::mv(paf.fulfiller);

    int result = paf.promise.wait(waitScope);
    KJ_EXPECT(result == 123);
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<PromiseFulfiller<int>> fulfiller;
    {
      auto lock = fulfillerMutex.lockExclusive();
      lock.wait([&](auto& value) { return value != kj::none; });
      fulfiller = kj::mv(KJ_ASSERT_NONNULL(*lock));
    }

    fulfiller->fulfill(123);
  })();
}

KJ_TEST("cross-thread fulfiller rejects") {
  MutexGuarded<Maybe<Own<PromiseFulfiller<void>>>> fulfillerMutex;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
    *fulfillerMutex.lockExclusive() = kj::mv(paf.fulfiller);

    KJ_EXPECT_THROW_MESSAGE("foo exception", paf.promise.wait(waitScope));
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<PromiseFulfiller<void>> fulfiller;
    {
      auto lock = fulfillerMutex.lockExclusive();
      lock.wait([&](auto& value) { return value != kj::none; });
      fulfiller = kj::mv(KJ_ASSERT_NONNULL(*lock));
    }

    fulfiller->reject(KJ_EXCEPTION(FAILED, "foo exception"));
  })();
}

KJ_TEST("cross-thread fulfiller destroyed") {
  MutexGuarded<Maybe<Own<PromiseFulfiller<void>>>> fulfillerMutex;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
    *fulfillerMutex.lockExclusive() = kj::mv(paf.fulfiller);

    KJ_EXPECT_THROW_MESSAGE(
        "cross-thread PromiseFulfiller was destroyed without fulfilling the promise",
        paf.promise.wait(waitScope));
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<PromiseFulfiller<void>> fulfiller;
    {
      auto lock = fulfillerMutex.lockExclusive();
      lock.wait([&](auto& value) { return value != kj::none; });
      fulfiller = kj::mv(KJ_ASSERT_NONNULL(*lock));
    }

    fulfiller = nullptr;
  })();
}

KJ_TEST("cross-thread fulfiller canceled") {
  MutexGuarded<Maybe<Own<PromiseFulfiller<void>>>> fulfillerMutex;
  MutexGuarded<bool> done;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
    {
      auto lock = fulfillerMutex.lockExclusive();
      *lock = kj::mv(paf.fulfiller);
      lock.wait([](auto& value) { return value == kj::none; });
    }

    // cancel
    paf.promise = nullptr;

    {
      auto lock = done.lockExclusive();
      lock.wait([](bool value) { return value; });
    }
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    Own<PromiseFulfiller<void>> fulfiller;
    {
      auto lock = fulfillerMutex.lockExclusive();
      lock.wait([&](auto& value) { return value != kj::none; });
      fulfiller = kj::mv(KJ_ASSERT_NONNULL(*lock));
      KJ_ASSERT(fulfiller->isWaiting());
      *lock = kj::none;
    }

    // Should eventually show not waiting.
    while (fulfiller->isWaiting()) {
      delay();
    }

    *done.lockExclusive() = true;
  })();
}

KJ_TEST("cross-thread fulfiller takes ownership after cancellation") {
  KJ_XTHREAD_TEST_SETUP_LOOP;

  auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
  auto* fulfiller = paf.fulfiller.get();

  // The relaxed isWaiting() load deliberately does not establish a happens-before edge. The
  // CANCELED transition itself must publish the waiting thread's prior access to the promise node
  // before the fulfilling thread takes ownership and deletes it.
  kj::Thread thread([&]() noexcept {
    while (fulfiller->isWaiting()) {
      std::this_thread::yield();
    }
    fulfiller->fulfill();
  });

  paf.promise = nullptr;
}

KJ_TEST("cross-thread fulfiller isWaiting concurrent with cancellation") {
  // `isWaiting()` is documented as a cross-thread operation. Race it against the ownership
  // transfer which follows cancellation: the fulfiller observes CANCELED and deletes its target.
  // The observer threads make it likely that one has loaded `target` immediately before that
  // deletion. ASan then detects its subsequent access to `target->state`.
  KJ_XTHREAD_TEST_SETUP_LOOP;

  auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
  auto* fulfiller = paf.fulfiller.get();

#if KJ_HAS_COMPILER_FEATURE(thread_sanitizer) || defined(__SANITIZE_THREAD__)
  // TSAN serializes atomic operations, so a large number of polling threads is extremely slow.
  constexpr uint OBSERVER_COUNT = 4;
#else
  constexpr uint OBSERVER_COUNT = 64;
#endif
  std::atomic<uint> entered(0);
  std::atomic<bool> start(false);
  std::atomic<bool> cancel(false);
  std::atomic<bool> stop(false);

  Vector<Own<Thread>> observers;
  for (uint i = 0; i < OBSERVER_COUNT; ++i) {
    observers.add(kj::heap<Thread>([&]() noexcept {
      while (!start.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }

      // Ensure that every observer is actively polling before cancellation starts.
      fulfiller->isWaiting();
      entered.fetch_add(1, std::memory_order_release);
      while (!stop.load(std::memory_order_acquire)) {
        fulfiller->isWaiting();
      }
    }));
  }

  {
    Thread fulfillThread([&]() noexcept {
      while (!cancel.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
      fulfiller->fulfill();
    });

    start.store(true, std::memory_order_release);
    while (entered.load(std::memory_order_acquire) != OBSERVER_COUNT) {
      std::this_thread::yield();
    }

    paf.promise = nullptr;
    cancel.store(true, std::memory_order_release);

    // `fulfill()` must atomically claim the target, see the canceled state, and delete it before
    // it returns. Leaving this scope joins the thread, establishing that deletion is complete.
  }
  stop.store(true, std::memory_order_release);
}

KJ_TEST("cross-thread fulfiller isWaiting after cross-thread dispatch") {
  KJ_XTHREAD_TEST_SETUP_LOOP;

  auto paf = kj::newPromiseAndCrossThreadFulfiller<void>();
  auto* fulfiller = paf.fulfiller.get();

  // Coordinate using relaxed atomics so that observing `dispatched` does not itself establish a
  // happens-before edge. isWaiting() is a cross-thread operation, so it must be safe even after
  // the event loop has changed the promise's state to DISPATCHED.
  std::atomic<bool> dispatched(false);
  std::atomic<bool> checked(false);
  Thread observer([&]() noexcept {
    while (!dispatched.load(std::memory_order_relaxed)) {
      std::this_thread::yield();
    }
    KJ_EXPECT(!fulfiller->isWaiting());
    checked.store(true, std::memory_order_relaxed);
  });

  Thread fulfillThread([&]() noexcept {
    fulfiller->fulfill();
  });
  paf.promise.wait(waitScope);

  dispatched.store(true, std::memory_order_relaxed);
  while (!checked.load(std::memory_order_relaxed)) {
    std::this_thread::yield();
  }
}

KJ_TEST("cross-thread fulfiller multiple fulfills") {
  MutexGuarded<Maybe<Own<PromiseFulfiller<int>>>> fulfillerMutex;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    auto paf = kj::newPromiseAndCrossThreadFulfiller<int>();
    *fulfillerMutex.lockExclusive() = kj::mv(paf.fulfiller);

    int result = paf.promise.wait(waitScope);
    KJ_EXPECT(result == 123);
  });

  auto func = [&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    PromiseFulfiller<int>* fulfiller;
    {
      auto lock = fulfillerMutex.lockExclusive();
      lock.wait([&](auto& value) { return value != kj::none; });
      fulfiller = KJ_ASSERT_NONNULL(*lock).get();
    }

    fulfiller->fulfill(123);
  };

  kj::Thread thread1(func);
  kj::Thread thread2(func);
  kj::Thread thread3(func);
  kj::Thread thread4(func);
}

KJ_TEST("cross-thread fulfiller wakes loop after an earlier queued fulfill is canceled") {
  KJ_XTHREAD_TEST_SETUP_LOOP;

  auto paf1 = kj::newPromiseAndCrossThreadFulfiller<int>();
  auto paf2 = kj::newPromiseAndCrossThreadFulfiller<int>();

  // The loop doesn't run until the thread is joined, so both fulfills queue before dispatch and
  // only the first one wakes the loop.
  kj::Thread([&]() noexcept {
    paf1.fulfiller->fulfill(1);
    paf2.fulfiller->fulfill(2);
  });

  // Dropping the first promise removes the entry whose fulfill woke the loop. The wake must still
  // be pending, or this wait hangs.
  paf1.promise = nullptr;
  KJ_EXPECT(paf2.promise.wait(waitScope) == 2);
}

KJ_TEST("cross-thread fulfiller created using Executor") {
  MutexGuarded<Maybe<const Executor&>> executor;  // to get the Executor from the other thread
  MutexGuarded<Maybe<Promise<int>>>  promise;     // to pass the Promise to the other thread

  constexpr auto MAGIC_VALUE = 123;

  Thread thread([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    // Give our Executor to the main thread.
    *executor.lockExclusive() = getCurrentThreadExecutor();

    // Get our Promise from the main thread.
    Promise<int>* promisePtr;
    {
      auto lock = promise.lockExclusive();
      lock.wait([&](const Maybe<Promise<int>>& value) { return value != kj::none; });
      promisePtr = &KJ_ASSERT_NONNULL(*lock);
    }

    // Wait for the main thread to send us the MAGIC_VALUE.
    KJ_EXPECT(promisePtr->wait(waitScope) == MAGIC_VALUE);
  });

  ([&]() noexcept {
    KJ_XTHREAD_TEST_SETUP_LOOP;

    // Get the other thread's Executor.
    const Executor* exec;
    {
      auto lock = executor.lockExclusive();
      lock.wait([&](Maybe<const Executor&> value) { return value != kj::none; });
      exec = &KJ_ASSERT_NONNULL(*lock);
    }

    KJ_EXPECT(exec->isLive());

    // Use the Executor to create a Promise, and give it to the other thread.
    auto paf = exec->newPromiseAndCrossThreadFulfiller<int>();
    *promise.lockExclusive() = kj::mv(paf.promise);

    paf.fulfiller->fulfill(kj::cp(MAGIC_VALUE));
  })();
}

// Helper to create an Executor whose event loop has already exited.
Own<const Executor> makeDeadExecutor() {
  MutexGuarded<Maybe<const Executor&>> executor;  // to get the Executor from the other thread

  // The other thread's executor, owned by the main thread.
  Maybe<Own<const Executor>> ownExecutor;

  {
    Thread thread([&]() noexcept {
      KJ_XTHREAD_TEST_SETUP_LOOP;

      auto lock = executor.lockExclusive();

      // Give our Executor to the main thread.
      *lock = getCurrentThreadExecutor();

      // Wait for the main thread to tell us it addRef-ed the Executor, then exit.
      lock.wait([&](const Maybe<const Executor&>& value) { return value == kj::none; });
    });

    ([&]() noexcept {
      auto lock = executor.lockExclusive();

      // Get the other thread's Executor.
      lock.wait([&](Maybe<const Executor&> value) { return value != kj::none; });
      ownExecutor = (KJ_ASSERT_NONNULL(*lock)).addRef();

      KJ_EXPECT(KJ_ASSERT_NONNULL(ownExecutor)->isLive());

      // Tell the other thread it can exit now.
      *lock = kj::none;
    })();
  }

  return KJ_ASSERT_NONNULL(kj::mv(ownExecutor));
}

KJ_TEST("cross-thread fulfiller created using Executor, used after Executor dies") {
  ([&]() noexcept {
    auto exec = makeDeadExecutor();
    KJ_ASSERT(!exec->isLive());

    auto paf = exec->newPromiseAndCrossThreadFulfiller<void>();

    // Destroy fulfiller before promise. This implicitly rejects the promise, which is a no-op
    // because the event loop has already exited.
    paf.fulfiller = nullptr;
    paf.promise = nullptr;
  })();

  ([&]() noexcept {
    auto exec = makeDeadExecutor();
    KJ_ASSERT(!exec->isLive());

    auto paf = exec->newPromiseAndCrossThreadFulfiller<void>();

    // Destroy promise before fulfiller. This cancels the promise, making the fulfiller destruction
    // a no-op (besides freeing memory).
    paf.promise = nullptr;
    paf.fulfiller = nullptr;
  })();
}

#if CAPNP_EXPENSIVE_TESTS
KJ_TEST("executeSync() called during executor shutdown doesn't hang") {
  // Exact timing is tricky. With 1000 loops the problem usually reproduces, but the test takes
  // 10 seconds in debug mode, so we only run when CAPNP_EXPENSIVE_TESTS is set (release tests).
  for (size_t i = 0; i < 1000; ++i) {
    MutexGuarded<bool> setup(false);
    Own<const Executor> exec;

    Thread thread([&]() noexcept {
      KJ_XTHREAD_TEST_SETUP_LOOP;
      exec = getCurrentThreadExecutor().addRef();
      delay();
      *setup.lockExclusive() = true;
    });

    ([&]() noexcept {
      auto lock = setup.lockExclusive();
      lock.wait([&](bool value) { return value; });

      bool ret = false;
      if (exec->isLive()) {
        try {
          ret = exec->executeSync([]() {
            return true;
          });
          KJ_EXPECT(ret == true);
        } catch (const kj::Exception&) {
          KJ_EXPECT(ret == false);
        }
      } else {
        KJ_EXPECT(ret == false);
      }
    })();
  }
}
#endif  // CAPNP_EXPENSIVE_TESTS

}  // namespace
}  // namespace kj
