// Copyright (c) 2020 Cloudflare, Inc. and contributors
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

#include <kj/async.h>
#include <kj/array.h>
#include <kj/compat/http.h>
#include <kj/debug.h>
#include <kj/exception.h>
#include <kj/test.h>

namespace kj {
namespace {

#if _WIN32
static_assert(sizeof(void*) != 8 || sizeof(_::CoroutineBase) == 112,
    "CoroutineBase must retain its 64-bit Windows ABI layout");
static_assert(sizeof(void*) != 8 || sizeof(_::UnwindAwareCoroutineBase) == 120,
    "UnwindAwareCoroutineBase must retain its 64-bit Windows ABI layout");
#else
static_assert(sizeof(void*) != 8 || sizeof(_::CoroutineBase) == 104,
    "CoroutineBase must retain its 64-bit ABI layout");
static_assert(sizeof(void*) != 8 || sizeof(_::UnwindAwareCoroutineBase) == 112,
    "UnwindAwareCoroutineBase must retain its 64-bit ABI layout");
#endif
static_assert(sizeof(void*) != 8 || alignof(_::CoroutineBase) == 8,
    "CoroutineBase must retain its 64-bit ABI alignment");

template <typename T>
concept HasScopeOutcome = requires(const T& c) { c.scopeOutcome(); };

template <typename T>
concept HasIsUnwinding = requires(const T& c) { c.isUnwinding(); };

static_assert(!HasScopeOutcome<CoInvocation>,
    "scopeOutcome() must be unavailable without kj::CoUnwindAware");
static_assert(!HasIsUnwinding<CoInvocation>,
    "isUnwinding() must be unavailable without kj::CoUnwindAware");
static_assert(HasScopeOutcome<CoUnwindAwareInvocation>);
static_assert(HasIsUnwinding<CoUnwindAwareInvocation>);

template <typename T>
Promise<kj::Decay<T>> identity(T&& value) {
  co_return kj::fwd<T>(value);
}
// Work around a bonkers MSVC ICE with a separate overload.
Promise<const char*> identity(const char* value) {
  co_return value;
}

KJ_TEST("Identity coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  KJ_EXPECT(identity(123).wait(waitScope) == 123);
  KJ_EXPECT(*identity(kj::heap(456)).wait(waitScope) == 456);

  {
    auto p = identity("we can cancel the coroutine");
  }
}

template <typename T>
Promise<T> simpleCoroutine(kj::Promise<T> result, kj::Promise<bool> dontThrow = true) {
  // TODO(cleanup): Storing the coroutine result in a variable to work around
  // https://developercommunity.visualstudio.com/t/certain-coroutines-cause-error-C7587:-/10311276,
  // which caused a compile error here. This was supposed to be resolved with version 17.9, but
  // appears to still be happening as of 17.9.6. Clean up once this has been fixed.
  auto resolved = co_await dontThrow;
  KJ_ASSERT(resolved);
  co_return co_await result;
}

KJ_TEST("Simple coroutine test") {
  EventLoop loop;
  WaitScope waitScope(loop);

  simpleCoroutine(kj::Promise<void>(kj::READY_NOW)).wait(waitScope);

  KJ_EXPECT(simpleCoroutine(kj::Promise<int>(123)).wait(waitScope) == 123);
}

struct Counter {
  size_t& wind;
  size_t& unwind;
  Counter(size_t& wind, size_t& unwind): wind(wind), unwind(unwind) { ++wind; }
  ~Counter() { ++unwind; }
  KJ_DISALLOW_COPY_AND_MOVE(Counter);
};

kj::Promise<void> countAroundAwait(size_t& wind, size_t& unwind, kj::Promise<void> promise) {
  Counter counter1(wind, unwind);
  co_await promise;
  Counter counter2(wind, unwind);
  co_return;
};

KJ_TEST("co_awaiting initial immediate promises suspends even if event loop is empty and running") {
  // The coroutine PromiseNode implementation contains an optimization which allows us to avoid
  // suspending the coroutine and instead immediately call PromiseNode::get() and proceed with
  // execution, but only if the coroutine has suspended at least once. This test verifies that the
  // optimization is disabled for this initial suspension.

  EventLoop loop;
  WaitScope waitScope(loop);

  // The immediate-execution optimization is only enabled when the event loop is running, so use an
  // eagerly-evaluated evalLater() to perform the test from within the event loop. (If we didn't
  // eagerly-evaluate the promise, the result would be extracted after the loop finished, which
  // would disable the optimization anyway.)
  kj::evalLater([&]() {
    size_t wind = 0, unwind = 0;

    auto promise = kj::Promise<void>(kj::READY_NOW);
    auto coroPromise = countAroundAwait(wind, unwind, kj::READY_NOW);

    // `coro` has not completed.
    KJ_EXPECT(wind == 1);
    KJ_EXPECT(unwind == 0);
  }).eagerlyEvaluate(nullptr).wait(waitScope);

  kj::evalLater([&]() {
    // If there are no background tasks in the queue, coroutines execute through an evalLater()
    // without suspending.

    size_t wind = 0, unwind = 0;
    bool evalLaterRan = false;

    auto promise = kj::evalLater([&]() { evalLaterRan = true; });
    auto coroPromise = countAroundAwait(wind, unwind, kj::mv(promise));

    KJ_EXPECT(evalLaterRan == false);
    KJ_EXPECT(wind == 1);
    KJ_EXPECT(unwind == 0);
  }).eagerlyEvaluate(nullptr).wait(waitScope);
}

KJ_TEST("co_awaiting an immediate promise suspends if the event loop is not running") {
  // We only want to enable the immediate-execution optimization if the event loop is running, or
  // else a whole bunch of RPC tests break, because some .then()s get evaluated on promise
  // construction, before any .wait() call.

  EventLoop loop;
  WaitScope waitScope(loop);

  size_t wind = 0, unwind = 0;

  auto promise = kj::Promise<void>(kj::READY_NOW);
  auto coroPromise = countAroundAwait(wind, unwind, kj::READY_NOW);

  // In the previous test, this exact same code executed immediately because the event loop was
  // running.
  KJ_EXPECT(wind == 1);
  KJ_EXPECT(unwind == 0);
}

KJ_TEST("co_awaiting immediate promises suspends if the event loop is not empty") {
  // We want to make sure that we can still return to the event loop when we need to.

  EventLoop loop;
  WaitScope waitScope(loop);

  // The immediate-execution optimization is only enabled when the event loop is running, so use an
  // eagerly-evaluated evalLater() to perform the test from within the event loop. (If we didn't
  // eagerly-evaluate the promise, the result would be extracted after the loop finished.)
  kj::evalLater([&]() {
    size_t wind = 0, unwind = 0;

    // We need to enqueue an Event on the event loop to inhibit the immediate-execution
    // optimization. Creating and then immediately fulfilling an EagerPromiseNode is a convenient
    // way to do so.
    auto paf = newPromiseAndFulfiller<void>();
    paf.promise = paf.promise.eagerlyEvaluate(nullptr);
    paf.fulfiller->fulfill();

    auto promise = kj::Promise<void>(kj::READY_NOW);
    auto coroPromise = countAroundAwait(wind, unwind, kj::READY_NOW);

    // We didn't immediately extract the READY_NOW.
    KJ_EXPECT(wind == 1);
    KJ_EXPECT(unwind == 0);
  }).eagerlyEvaluate(nullptr).wait(waitScope);

  kj::evalLater([&]() {
    size_t wind = 0, unwind = 0;
    bool evalLaterRan = false;

    // We need to enqueue an Event on the event loop to inhibit the immediate-execution
    // optimization. Creating and then immediately fulfilling an EagerPromiseNode is a convenient
    // way to do so.
    auto paf = newPromiseAndFulfiller<void>();
    paf.promise = paf.promise.eagerlyEvaluate(nullptr);
    paf.fulfiller->fulfill();

    auto promise = kj::evalLater([&]() { evalLaterRan = true; });
    auto coroPromise = countAroundAwait(wind, unwind, kj::mv(promise));

    // We didn't continue through the evalLater() promise, because the background promise's
    // continuation was next in the event loop's queue.
    KJ_EXPECT(evalLaterRan == false);
    // No Counter destructor has run.
    KJ_EXPECT(wind == 1);
    KJ_EXPECT(unwind == 0);
  }).eagerlyEvaluate(nullptr).wait(waitScope);
}

KJ_TEST("Exceptions propagate through layered coroutines") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto throwy = simpleCoroutine(kj::Promise<int>(kj::NEVER_DONE), false);

  KJ_EXPECT_THROW(FAILED, simpleCoroutine(kj::mv(throwy)).wait(waitScope));
}

// GCC gets compilation errors with promise continuations in lambdas
#if !(__GNUC__ && !__clang__)
KJ_TEST("Exceptions before the first co_await don't escape, but reject the promise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto throwEarly = []() -> Promise<void> {
    KJ_FAIL_ASSERT("test exception");
#ifdef __GNUC__
// Yes, this `co_return` is unreachable. But without it, this function is no longer a coroutine.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunreachable-code"
#endif  // __GNUC__
    co_return;
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif  // __GNUC__
  };

  auto throwy = throwEarly();

  KJ_EXPECT_THROW(FAILED, throwy.wait(waitScope));
}

KJ_TEST("Coroutines can catch exceptions from co_await") {
  EventLoop loop;
  WaitScope waitScope(loop);

  kj::String description;

  auto tryCatch = [&](kj::Promise<void> promise) -> kj::Promise<kj::String> {
    try {
      co_await promise;
    } catch (const kj::Exception& exception) {
      co_return kj::str(exception.getDescription());
    }
    KJ_FAIL_EXPECT("should have thrown");
    KJ_UNREACHABLE;
  };

  {
    // Immediately ready case.
    auto promise = kj::Promise<void>(KJ_EXCEPTION(FAILED, "catch me"));
    KJ_EXPECT(tryCatch(kj::mv(promise)).wait(waitScope) == "catch me");
  }

  {
    // Ready later case.
    auto promise = kj::evalLater([]() -> kj::Promise<void> {
      return KJ_EXCEPTION(FAILED, "catch me");
    });
    KJ_EXPECT(tryCatch(kj::mv(promise)).wait(waitScope) == "catch me");
  }
}

KJ_TEST("Coroutines can be canceled while suspended") {
  EventLoop loop;
  WaitScope waitScope(loop);

  size_t wind = 0, unwind = 0;

  auto coro = [&](kj::Promise<int> promise) -> kj::Promise<void> {
    Counter counter1(wind, unwind);
    co_await kj::yield();
    Counter counter2(wind, unwind);
    co_await promise;
  };

  {
    auto neverDone = kj::Promise<int>(kj::NEVER_DONE);
    neverDone = neverDone.attach(kj::heap<Counter>(wind, unwind));
    auto promise = coro(kj::mv(neverDone));
    KJ_EXPECT(!promise.poll(waitScope));
  }

  // Stack variables on both sides of a co_await, plus coroutine arguments are destroyed.
  KJ_EXPECT(wind == 3);
  KJ_EXPECT(unwind == 3);
}

Promise<void> deferredThrowCoroutine(Promise<void> awaitMe, StringPtr message) {
  KJ_DEFER(throwException(
      Exception(Exception::Type::FAILED, __FILE__, __LINE__, str(message))));
  co_await awaitMe;
  co_return;
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind do not propagate via destructor") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto exception = kj::runCatchingExceptions([&]() {
    (void)deferredThrowCoroutine(kj::NEVER_DONE, "thrown during unwind");
  });

  KJ_EXPECT(exception == kj::none);
};

kj::Promise<void> tryCatchCoAwaitCoroutine(kj::Promise<void> awaitMe, bool* resolved, bool* caught) {
  try {
    co_await awaitMe;
    *resolved = true;
  } catch (...) { 
    *caught = true;
  }
};

struct DeferredThrowPromiseNode: public _::PromiseNode {
  // A promise that never resolves but throws exception in its destructor.

  virtual ~DeferredThrowPromiseNode() noexcept(false) {
    unwindDetector.catchExceptionsIfUnwinding([]() {
      kj::throwException(KJ_EXCEPTION(FAILED, "~DeferredThrowPromiseNode()"));
    });
  }

  void onReady(_::Event* event) noexcept override {}
  void get(_::ExceptionOrValue& output) noexcept override { KJ_UNREACHABLE; };
  void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {};
  void destroy() override { _::freePromise(this); }

  UnwindDetector unwindDetector;
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind coro destructor can not be caught") {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool caught = false;
  bool resolved = false;
  auto exception = kj::runCatchingExceptions([&]() {
    auto coro1 = deferredThrowCoroutine(kj::NEVER_DONE, "thrown during unwind");
    (void)tryCatchCoAwaitCoroutine(kj::mv(coro1), &resolved, &caught);
  });

  KJ_EXPECT(exception == kj::none);
  KJ_EXPECT(!resolved);
  // you can't catch what you do not propagate
  KJ_EXPECT(!caught);
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind node destructor can not be caught") {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool caught = false;
  bool resolved = false;
  auto exception = kj::runCatchingExceptions([&]() {
    auto promise = _::PromiseNode::to<Promise<void>>(_::allocPromise<DeferredThrowPromiseNode>());
    (void)tryCatchCoAwaitCoroutine(kj::mv(promise), &resolved, &caught);
  });

  KJ_EXPECT(exception == kj::none);
  // exceptions are ignored during cancellation
  KJ_EXPECT(!resolved);
  KJ_EXPECT(!caught);
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind do not propagate via destructor II") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto exception = kj::runCatchingExceptions([&]() {
    auto coro1 = deferredThrowCoroutine(kj::NEVER_DONE, "thrown during unwind");
    (void)deferredThrowCoroutine(kj::mv(coro1), "thrown during unwind 2");
  });

  KJ_EXPECT(exception == kj::none);
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind do not propagate via destructor III") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto exception = kj::runCatchingExceptions([&]() {
    auto coro1 = deferredThrowCoroutine(kj::NEVER_DONE, "thrown during unwind");
    auto coro2 = deferredThrowCoroutine(kj::mv(coro1), "thrown during unwind 2");
    (void)deferredThrowCoroutine(kj::mv(coro2), "thrown during unwind 3");
  });

  KJ_EXPECT(exception == kj::none);
};

KJ_TEST("Exceptions during suspended coroutine frame-unwind do not cause a memory leak") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // We can't easily test for memory leaks without hooking operator new and delete. However, we can
  // arrange for the test to crash on failure, by having the coroutine suspend at a promise that we
  // later fulfill, thus arming the Coroutine's Event. If we fail to destroy the coroutine in this
  // state, EventLoop will throw on destruction because it can still see the Event in its list.

  auto exception = kj::runCatchingExceptions([&]() {
    auto paf = kj::newPromiseAndFulfiller<void>();

    auto coroPromise = deferredThrowCoroutine(kj::mv(paf.promise), "thrown during unwind");

    // Arm the Coroutine's Event.
    paf.fulfiller->fulfill();

    // If destroying `coroPromise` does not run ~Event(), then ~EventLoop() will crash later.
  });

  KJ_EXPECT(exception == kj::none);
};

KJ_TEST("Exceptions during completed coroutine frame-unwind propagate via returned Promise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  {
    // First, prove that exceptions don't escape the destructor of a completed coroutine.
    auto promise = deferredThrowCoroutine(kj::READY_NOW, "thrown during unwind");
    KJ_EXPECT(promise.poll(waitScope));
  }

  {
    // Next, prove that they show up via the returned Promise.
    auto promise = deferredThrowCoroutine(kj::READY_NOW, "thrown during unwind");
    KJ_EXPECT_THROW_MESSAGE("thrown during unwind", promise.wait(waitScope));
  }
}

KJ_TEST("Coroutine destruction exceptions are ignored if there is another exception in flight") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto exception = KJ_ASSERT_NONNULL(kj::runCatchingExceptions([&]() {
    auto promise = deferredThrowCoroutine(kj::NEVER_DONE, "thrown during unwind");
    kj::throwException(KJ_EXCEPTION(FAILED, "thrown before destroying throwy promise"));
  }));

  KJ_EXPECT(exception.getDescription() == "thrown before destroying throwy promise");
}

KJ_TEST("co_await only sees coroutine destruction exceptions if promise was not rejected") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // throwyDtorPromise is an immediate void promise that will throw when it's destroyed, which
  // we expect to be able to catch from a coroutine which co_awaits it.
  auto throwyDtorPromise = kj::Promise<void>(kj::READY_NOW)
      .attach(kj::defer([]() {
    kj::throwException(KJ_EXCEPTION(FAILED, "thrown during unwind"));
  }));

  // rejectedThrowyDtorPromise is a rejected promise. When co_awaited in a coroutine,
  // Awaiter::await_resume() will throw that exception for us to catch, but before we can catch it,
  // the temporary promise will be destroyed. The exception it throws during unwind will be ignored,
  // and the caller of the coroutine will see only the "thrown during execution" exception.
  auto rejectedThrowyDtorPromise = kj::evalNow([&]() -> kj::Promise<void> {
    kj::throwException(KJ_EXCEPTION(FAILED, "thrown during execution"));
  }).attach(kj::defer([]() {
    kj::throwException(KJ_EXCEPTION(FAILED, "thrown during unwind"));
  }));

  auto awaitPromise = [](kj::Promise<void> promise) -> kj::Promise<void> {
    co_await promise;
  };

  KJ_EXPECT_THROW_MESSAGE("thrown during unwind",
      awaitPromise(kj::mv(throwyDtorPromise)).wait(waitScope));

  KJ_EXPECT_THROW_MESSAGE("thrown during execution",
      awaitPromise(kj::mv(rejectedThrowyDtorPromise)).wait(waitScope));
}

#if !_MSC_VER && !__aarch64__
// TODO(msvc): This test relies on GetFunctorStartAddress, which is not supported on MSVC currently,
//   so skip the test. Note this is an ABI issue, so clang-cl is also not supported.
// TODO(someday): Test is flakey on arm64, depending on how it's compiled. I haven't had a chance to
//   investigate much, but noticed that it failed in a debug build, but passed in a local opt build.
KJ_TEST("Can trace through coroutines") {
  // This verifies that async traces, generated either from promises or from events, can see through
  // coroutines.
  //
  // This test may be a bit brittle because it depends on specific trace counts.

  // Enable stack traces, even in release mode.
  class EnableFullStackTrace: public ExceptionCallback {
  public:
    StackTraceMode stackTraceMode() override { return StackTraceMode::FULL; }
  };
  EnableFullStackTrace exceptionCallback;

  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();

  // Get an async trace when the promise is fulfilled. We eagerlyEvaluate() to make sure the
  // continuation executes while the event loop is running.
  paf.promise = paf.promise.then([]() {
    void* scratch[16]{};
    auto trace = getAsyncTrace(scratch);
    // We expect one entry for waitImpl(), one for the coroutine, and one for this continuation.
    // When building in debug mode with CMake, I observed this count can be 2. The missing frame is
    // probably this continuation. Let's just expect a range.
    auto count = trace.size();
    KJ_EXPECT(0 < count && count <= 3);
  }).eagerlyEvaluate(nullptr);

  auto coroPromise = [&]() -> kj::Promise<void> {
    co_await paf.promise;
  }();

  {
    void* space[32]{};
    _::TraceBuilder builder(space);
    _::PromiseNode::from(coroPromise).tracePromise(builder, false);

    // One for the Coroutine PromiseNode, one for paf.promise.
    KJ_EXPECT(builder.finish().size() >= 2);
  }

  paf.fulfiller->fulfill();

  coroPromise.wait(waitScope);
}
#endif  // !_MSC_VER || defined(__clang__)

KJ_TEST("Can trace a coroutine while it destroys its locals after co_return") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto paf = newPromiseAndFulfiller<void>();
  bool traced = false;

  auto coroPromise = [&]() -> kj::Promise<void> {
    // Runs after co_return has armed the coroutine's OnReadyEvent, while the coroutine is still
    // the currently firing event. Flowing off the end destroys locals before arming, so the
    // explicit co_return is needed.
    KJ_DEFER({
      getAsyncTrace();
      traced = true;
    });
    co_await paf.promise;
    co_return;
  }();

  paf.fulfiller->fulfill();
  coroPromise.wait(waitScope);
  KJ_EXPECT(traced);
}

Promise<void> sendData(Promise<Own<NetworkAddress>> addressPromise) {
  auto address = co_await addressPromise;
  auto client = co_await address->connect();
  co_await client->write("foo"_kjb);
}

Promise<String> receiveDataCoroutine(Own<ConnectionReceiver> listener) {
  auto server = co_await listener->accept();
  char buffer[4]{};
  auto n = co_await server->read(kj::asBytes(buffer), 3);
  KJ_EXPECT(3u == n);
  co_return heapString(buffer, n);
}

KJ_TEST("Simple network test with coroutine") {
  auto io = setupAsyncIo();
  auto& network = io.provider->getNetwork();

  Own<NetworkAddress> serverAddress = network.parseAddress("*", 0).wait(io.waitScope);
  Own<ConnectionReceiver> listener = serverAddress->listen();

  sendData(network.parseAddress("localhost", listener->getPort()))
      .detach([](Exception&& exception) {
    KJ_FAIL_EXPECT(exception);
  });

  String result = receiveDataCoroutine(kj::mv(listener)).wait(io.waitScope);

  KJ_EXPECT("foo" == result);
}

Promise<Own<AsyncIoStream>> httpClientConnect(AsyncIoContext& io) {
  auto addr = co_await io.provider->getNetwork().parseAddress("capnproto.org", 80);
  co_return co_await addr->connect();
}

Promise<void> httpClient(Own<AsyncIoStream> connection) {
  // Borrowed and rewritten from compat/http-test.c++.

  HttpHeaderTable table;
  auto client = newHttpClient(table, *connection);

  HttpHeaders headers(table);
  headers.setPtr(HttpHeaderId::HOST, "capnproto.org");

  auto response = co_await client->request(HttpMethod::GET, "/", headers).response;
  KJ_EXPECT(response.statusCode / 100 == 3);
  auto location = KJ_ASSERT_NONNULL(response.headers->get(HttpHeaderId::LOCATION));
  KJ_EXPECT(location == "https://capnproto.org/");

  auto body = co_await response.body->readAllText();
}

KJ_TEST("HttpClient to capnproto.org with a coroutine") {
  auto io = setupAsyncIo();

  auto promise = httpClientConnect(io).then([](Own<AsyncIoStream> connection) {
    return httpClient(kj::mv(connection));
  }, [](Exception&&) {
    KJ_LOG(WARNING, "skipping test because couldn't connect to capnproto.org");
  });

  promise.wait(io.waitScope);
}

// =======================================================================================
// coCapture() tests

KJ_TEST("Verify coCapture() functors can only be run once") {
  auto io = kj::setupAsyncIo();

  auto functor = coCapture([](kj::Timer& timer) -> kj::Promise<void> {
    co_await timer.afterDelay(1 * kj::MILLISECONDS);
  });

  auto promise = functor(io.lowLevelProvider->getTimer());
  KJ_EXPECT_THROW(FAILED, functor(io.lowLevelProvider->getTimer()));

  promise.wait(io.waitScope);
}

auto makeDelayedIntegerFunctor(size_t i) {
  return [i](kj::Timer& timer) -> kj::Promise<size_t> {
    co_await timer.afterDelay(1 * kj::MILLISECONDS);
    co_return i;
  };
}

KJ_TEST("Verify coCapture() with local scoped functors") {
  auto io = kj::setupAsyncIo();

  constexpr size_t COUNT = 100;
  kj::Vector<kj::Promise<size_t>> promises;
  for (size_t i = 0; i < COUNT; ++i) {
    auto functor = coCapture(makeDelayedIntegerFunctor(i));
    promises.add(functor(io.lowLevelProvider->getTimer()));
  }

  for (size_t i = COUNT; i > 0 ; --i) {
    auto j = i-1;
    auto result = promises[j].wait(io.waitScope);
    KJ_REQUIRE(result == j);
  }
}

auto makeCheckThenDelayedIntegerFunctor(kj::Timer& timer, size_t i) {
  return [&timer, i](size_t val) -> kj::Promise<size_t> {
    KJ_REQUIRE(val == i);
    co_await timer.afterDelay(1 * kj::MILLISECONDS);
    co_return i;
  };
}

KJ_TEST("Verify coCapture() with continuation functors") {
  // This test usually works locally without `coCapture()()`. It does however, fail in
  // ASAN.
  auto io = kj::setupAsyncIo();

  constexpr size_t COUNT = 100;
  kj::Vector<kj::Promise<size_t>> promises;
  for (size_t i = 0; i < COUNT; ++i) {
    auto promise = io.lowLevelProvider->getTimer().afterDelay(1 * kj::MILLISECONDS).then([i]() {
      return i;
    });
    promise = promise.then(coCapture(
        makeCheckThenDelayedIntegerFunctor(io.lowLevelProvider->getTimer(), i)));
    promises.add(kj::mv(promise));
  }

  for (size_t i = COUNT; i > 0 ; --i) {
    auto j = i-1;
    auto result = promises[j].wait(io.waitScope);
    KJ_REQUIRE(result == j);
  }
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines basic functionality") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<bool> {
    bool caught = false;

    KJ_TRY {
      KJ_FAIL_ASSERT("coroutine exception");
    } KJ_CATCH(e) {
      caught = true;
      KJ_EXPECT(e.getDescription() == "coroutine exception");
    }

    co_return caught;
  };

  KJ_EXPECT(testCoro().wait(waitScope) == true);
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines with co_await") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    kj::String result;

    KJ_TRY {
      co_await kj::yield();
      KJ_FAIL_ASSERT("after co_await");
    } KJ_CATCH(e) {
      result = kj::str("caught: ", e.getDescription());
    }

    co_return kj::mv(result);
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "caught: after co_await");
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines handler can co_await") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    kj::String result;

    KJ_TRY {
      KJ_FAIL_ASSERT("test exception");
    } KJ_CATCH(e) {
      co_await kj::yield();
      result = kj::str("handled: ", e.getDescription());
    }

    co_return kj::mv(result);
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "handled: test exception");
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines with promise exceptions") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<bool> {
    bool caught = false;

    KJ_TRY {
      auto promise = kj::Promise<void>(KJ_EXCEPTION(FAILED, "promise exception"));
      co_await promise;
    } KJ_CATCH(e) {
      caught = true;
      KJ_EXPECT(e.getDescription() == "promise exception");
    }

    co_return caught;
  };

  KJ_EXPECT(testCoro().wait(waitScope) == true);
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines nested with normal try-catch") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    kj::String result;

    KJ_TRY {
      try {
        KJ_FAIL_ASSERT("inner exception");
      } catch (const kj::Exception& e2) {
        KJ_FAIL_ASSERT("outer exception");
      }
    } KJ_CATCH(e1) {
      result = kj::str("caught outer: ", e1.getDescription());
    }

    co_return kj::mv(result);
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "caught outer: outer exception");
}

KJ_TEST("KJ_TRY/KJ_CATCH in coroutines with cancellation") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<void> {
    KJ_TRY {
      co_await kj::Promise<void>(kj::NEVER_DONE);
    } KJ_CATCH(_) {
      KJ_FAIL_EXPECT("Handler should not be called on cancellation");
    }
  };

  {
    auto promise = testCoro();
    // Promise is destroyed here, causing cancellation
  }

  // Test passes if no exception is thrown
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch in coroutines") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    bool kjCaught = false;
    bool stdCaught = false;

    try {
      KJ_TRY {
        co_await kj::yield();
        KJ_FAIL_ASSERT("inner kj exception");
      } KJ_CATCH(e) {
        kjCaught = true;
        co_await kj::yield();
        KJ_EXPECT(e.getDescription() == "inner kj exception");
      }
    } catch (const kj::Exception& e) {
      stdCaught = true;
      KJ_FAIL_EXPECT("should not reach outer catch");
    }

    co_return kj::str("kj:", kjCaught ? "caught" : "not-caught",
                      " std:", stdCaught ? "caught" : "not-caught");
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "kj:caught std:not-caught");
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch with uncaught exception in coroutines") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    bool kjCaught = false;
    bool stdCaught = false;

    try {
      KJ_TRY {
        co_await kj::yield();
        // This should not throw
        int x = 42;
        (void)x;
      } KJ_CATCH(_) {
        kjCaught = true;
        KJ_FAIL_EXPECT("handler should not be called");
      }
      // This throws after KJ_TRY/KJ_CATCH completes normally
      co_await kj::yield();
      KJ_FAIL_ASSERT("outer exception");
    } catch (const kj::Exception& e) {
      stdCaught = true;
      KJ_EXPECT(e.getDescription() == "outer exception");
    }

    co_return kj::str("kj:", kjCaught ? "caught" : "not-caught",
                      " std:", stdCaught ? "caught" : "not-caught");
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "kj:not-caught std:caught");
}

KJ_TEST("KJ_TRY/KJ_CATCH inside try/catch with promise rejection in coroutines") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto testCoro = []() -> Promise<kj::String> {
    bool kjCaught = false;
    bool stdCaught = false;

    try {
      KJ_TRY {
        auto promise = kj::Promise<void>(KJ_EXCEPTION(FAILED, "rejected promise"));
        co_await promise;
      } KJ_CATCH(e) {
        kjCaught = true;
        co_await kj::yield();
        KJ_EXPECT(e.getDescription() == "rejected promise");
      }
    } catch (const kj::Exception& e) {
      stdCaught = true;
      KJ_FAIL_EXPECT("should not reach outer catch");
    }

    co_return kj::str("kj:", kjCaught ? "caught" : "not-caught",
                      " std:", stdCaught ? "caught" : "not-caught");
  };

  auto result = testCoro().wait(waitScope);
  KJ_EXPECT(result == "kj:caught std:not-caught");
}

// =======================================================================================
// KJ_CO_MAGIC CURRENT_INVOCATION

KJ_TEST("KJ_CO_MAGIC CURRENT_INVOCATION returns CoInvocation without suspending") {
  EventLoop loop;
  WaitScope waitScope(loop);

  bool reachedEnd = false;
  auto coro = [&]() -> Promise<void> {
    auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
    static_assert(isSameType<decltype(invocation), CoInvocation>());
    reachedEnd = true;
    co_return;
  };

  auto promise = coro();

  // Coroutines start eagerly, so had obtaining the reference suspended, the body would not have run
  // to the end yet.
  KJ_EXPECT(reachedEnd);

  promise.wait(waitScope);
}

KJ_TEST("KJ_CO_MAGIC CURRENT_INVOCATION returns CoUnwindAwareInvocation when opted in") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
    static_assert(isSameType<decltype(invocation), CoUnwindAwareInvocation>());
    KJ_EXPECT(!invocation.isCanceling());
    KJ_EXPECT(!invocation.isUnwinding());
    KJ_EXPECT(invocation.scopeOutcome() == CoScopeOutcome::SUCCESS);
  };

  coro().wait(waitScope);
}

// =======================================================================================
// CoInvocation::isCanceling()

template <typename T, typename Coroutine>
class StateRecorder {
  // Reports what `query` said about the enclosing coroutine at the moment this object was
  // destroyed. Meant to live in a coroutine frame, so that its destructor runs on every path out of
  // the coroutine.
  //
  // The coroutine to watch is supplied after construction rather than to the constructor, so that
  // this can be used as a coroutine parameter: the body cannot obtain the reference until it starts
  // running, which is after its parameters have been copied into the frame. It also means the
  // copy left behind at the call site reports nothing when it is destroyed.

public:
  using Query = T(const Coroutine&);

  StateRecorder(Maybe<T>& result, Query& query)
      : result(result), query(query) {}
  ~StateRecorder() {
    KJ_IF_SOME(c, coroutine) {
      result = query(c);
    }
  }

  void watch(Coroutine c) {
    coroutine = kj::mv(c);
  }

private:
  Maybe<Coroutine> coroutine;
  Maybe<T>& result;
  Query& query;
};

bool canceling(const CoInvocation& invocation) { return invocation.isCanceling(); }

KJ_TEST("isCanceling() is false when a coroutine runs to completion") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> canceled;
  auto coro = [&]() -> Promise<void> {
    StateRecorder recorder(canceled, canceling);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
  };

  coro().wait(waitScope);
  KJ_EXPECT(KJ_ASSERT_NONNULL(canceled) == false);
}

KJ_TEST("isCanceling() is false while an exception propagates out of a coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> canceled;
  auto coro = [&]() -> Promise<void> {
    StateRecorder recorder(canceled, canceling);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
    KJ_FAIL_ASSERT("coroutine failed");
  };

  auto exception = kj::runCatchingExceptions([&]() { coro().wait(waitScope); });
  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(canceled) == false);
}

KJ_TEST("isCanceling() is true while destroying a suspended coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> canceled;
  auto coro = [&]() -> Promise<void> {
    StateRecorder recorder(canceled, canceling);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::Promise<void>(kj::NEVER_DONE);
  };

  {
    auto promise = coro();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(canceled == kj::none);
  }

  KJ_EXPECT(KJ_ASSERT_NONNULL(canceled) == true);
}

Promise<void> watchFromParameter(
    StateRecorder<bool, CoInvocation> recorder, Promise<void> awaitMe) {
  recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
  co_await awaitMe;
}

KJ_TEST("isCanceling() is false while destroying a completed coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // A coroutine's parameters outlive its body: they are destroyed with the frame, which for a
  // coroutine that completed happens when its promise is dropped. So this asks isCanceling()
  // during destruction of a coroutine that was never canceled -- the case that distinguishes being
  // destroyed from being canceled.
  Maybe<bool> canceled;
  {
    auto promise = watchFromParameter(StateRecorder(canceled, canceling), kj::READY_NOW);
    KJ_EXPECT(promise.poll(waitScope));
    KJ_EXPECT(canceled == kj::none);
  }

  KJ_EXPECT(KJ_ASSERT_NONNULL(canceled) == false);
}

// =======================================================================================
// CoUnwindAwareInvocation::isUnwinding()

bool unwinding(const CoUnwindAwareInvocation& invocation) {
  return invocation.isUnwinding();
}

struct ResumeWhileUnwinding {
  // Fulfills `fulfiller` and runs `promise` to completion from a destructor, so that whatever
  // coroutine `promise` is waiting on gets resumed onto a stack which is already unwinding, and
  // stays on it until it finishes.

  PromiseFulfiller<void>& fulfiller;
  Promise<void>& promise;
  WaitScope& waitScope;

  ~ResumeWhileUnwinding() noexcept(false) {
    fulfiller.fulfill();
    promise.wait(waitScope);
  }
};

KJ_TEST("isUnwinding() is false when a coroutine runs to completion") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> result;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(result, unwinding);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
  };

  coro().wait(waitScope);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == false);
}

KJ_TEST("isUnwinding() is true while an exception propagates out of a coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> result;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(result, unwinding);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
    KJ_FAIL_ASSERT("coroutine failed");
  };

  auto exception = kj::runCatchingExceptions([&]() { coro().wait(waitScope); });
  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == true);
}

KJ_TEST("isUnwinding() is true when the operation a coroutine is parked on throws") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // The exception is raised elsewhere, while this coroutine is suspended, and only reaches it when
  // co_await rethrows on resumption. It is still this coroutine's failure: the coroutine has
  // nowhere to go but out.
  Maybe<bool> result;
  auto paf = newPromiseAndFulfiller<void>();
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(result, unwinding);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::mv(paf.promise);
  };

  auto promise = coro();
  KJ_EXPECT(!promise.poll(waitScope));
  KJ_EXPECT(result == kj::none);

  paf.fulfiller->reject(KJ_EXCEPTION(FAILED, "awaited operation failed"));

  KJ_EXPECT_THROW_MESSAGE("awaited operation failed", promise.wait(waitScope));
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == true);
}

KJ_TEST("isUnwinding() is false when a coroutine is resumed onto an unwinding stack") {
  EventLoop loop;
  WaitScope waitScope(loop);

  // The case that a thread-wide unwind check cannot get right. The coroutine is entered with the
  // uncaught exception count already elevated, and runs to completion without ever raising it
  // further, so nothing about this coroutine is failing.
  Maybe<bool> result;
  auto paf = newPromiseAndFulfiller<void>();
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(result, unwinding);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::mv(paf.promise);
  };

  auto promise = coro();
  KJ_EXPECT(!promise.poll(waitScope));

  auto exception = kj::runCatchingExceptions([&]() {
    ResumeWhileUnwinding resumer{*paf.fulfiller, promise, waitScope};
    KJ_FAIL_ASSERT("unrelated failure");
  });

  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == false);
}

KJ_TEST("isUnwinding() is false when a coroutine runs entirely during an unwind") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<bool> result;

  struct RunWhileUnwinding {
    // Runs a coroutine start to finish from a destructor. The coroutine never suspends, so its one
    // and only entry happens with the uncaught exception count already elevated.

    Maybe<bool>& result;

    ~RunWhileUnwinding() noexcept(false) {
      auto promise = [this](CoUnwindAware = {}) -> Promise<void> {
        StateRecorder recorder(result, unwinding);
        recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
        co_return;
      }();
    }
  };

  auto exception = kj::runCatchingExceptions([&]() {
    RunWhileUnwinding runner{result};
    KJ_FAIL_ASSERT("unrelated failure");
  });

  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == false);
}

// =======================================================================================
// CoUnwindAwareInvocation::scopeOutcome()

CoScopeOutcome scopeOutcome(const CoUnwindAwareInvocation& invocation) {
  return invocation.scopeOutcome();
}

StringPtr describe(CoScopeOutcome outcome) {
  switch (outcome) {
    case CoScopeOutcome::SUCCESS: return "SUCCESS"_kj;
    case CoScopeOutcome::FAILURE: return "FAILURE"_kj;
    case CoScopeOutcome::CANCELED: return "CANCELED"_kj;
  }
  KJ_UNREACHABLE;
}

KJ_TEST("scopeOutcome() is SUCCESS when a coroutine runs to completion") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<CoScopeOutcome> outcome;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(outcome, scopeOutcome);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
  };

  coro().wait(waitScope);
  KJ_EXPECT(describe(KJ_ASSERT_NONNULL(outcome)) == "SUCCESS");
}

KJ_TEST("scopeOutcome() is FAILURE while an exception propagates out of a coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<CoScopeOutcome> outcome;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(outcome, scopeOutcome);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::yield();
    KJ_FAIL_ASSERT("coroutine failed");
  };

  auto exception = kj::runCatchingExceptions([&]() { coro().wait(waitScope); });
  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(describe(KJ_ASSERT_NONNULL(outcome)) == "FAILURE");
}

KJ_TEST("scopeOutcome() is CANCELED while destroying a suspended coroutine") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<CoScopeOutcome> outcome;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(outcome, scopeOutcome);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::Promise<void>(kj::NEVER_DONE);
  };

  {
    auto promise = coro();
    KJ_EXPECT(!promise.poll(waitScope));
    KJ_EXPECT(outcome == kj::none);
  }

  KJ_EXPECT(describe(KJ_ASSERT_NONNULL(outcome)) == "CANCELED");
}

KJ_TEST("scopeOutcome() is CANCELED when a coroutine is canceled during an unrelated unwind") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<CoScopeOutcome> outcome;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(outcome, scopeOutcome);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::Promise<void>(kj::NEVER_DONE);
  };

  auto exception = kj::runCatchingExceptions([&]() {
    auto promise = coro();
    KJ_EXPECT(!promise.poll(waitScope));

    // Throwing here destroys `promise` mid-unwind, so the coroutine is canceled while the thread's
    // uncaught exception count is elevated. Cancellation is the more specific answer of the two.
    KJ_FAIL_ASSERT("unrelated failure");
  });

  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(describe(KJ_ASSERT_NONNULL(outcome)) == "CANCELED");
}

KJ_TEST("scopeOutcome() is SUCCESS when a coroutine is resumed during an unrelated unwind") {
  EventLoop loop;
  WaitScope waitScope(loop);

  Maybe<CoScopeOutcome> outcome;
  auto paf = newPromiseAndFulfiller<void>();
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    StateRecorder recorder(outcome, scopeOutcome);
    recorder.watch(KJ_CO_MAGIC CURRENT_INVOCATION);
    co_await kj::mv(paf.promise);
  };

  auto promise = coro();
  KJ_EXPECT(!promise.poll(waitScope));

  auto exception = kj::runCatchingExceptions([&]() {
    ResumeWhileUnwinding resumer{*paf.fulfiller, promise, waitScope};
    KJ_FAIL_ASSERT("unrelated failure");
  });

  KJ_EXPECT(exception != kj::none);
  KJ_EXPECT(describe(KJ_ASSERT_NONNULL(outcome)) == "SUCCESS");
}

// =======================================================================================
// Using CURRENT_INVOCATION with KJ_DEFER

KJ_TEST("KJ_DEFER can inspect the coroutine scope outcome") {
  EventLoop loop;
  WaitScope waitScope(loop);

  StringPtr log;
  auto coro = [&](Promise<void> tail, CoUnwindAware = {}) -> Promise<void> {
    auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
    KJ_DEFER(log = describe(invocation.scopeOutcome()));
    co_await tail;
  };

  coro(kj::READY_NOW).wait(waitScope);
  KJ_EXPECT(log == "SUCCESS", log);

  KJ_EXPECT_THROW_MESSAGE("boom",
      coro(kj::Promise<void>(KJ_EXCEPTION(FAILED, "boom"))).wait(waitScope));
  KJ_EXPECT(log == "FAILURE", log);

  { auto promise = coro(kj::NEVER_DONE); KJ_EXPECT(!promise.poll(waitScope)); }
  KJ_EXPECT(log == "CANCELED", log);
}

KJ_TEST("KJ_DEFER sees success when control leaves a coroutine scope via break") {
  EventLoop loop;
  WaitScope waitScope(loop);

  StringPtr log;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    for (;;) {
      auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
      KJ_DEFER(log = describe(invocation.scopeOutcome()));
      co_await kj::yield();
      break;
    }
  };

  coro().wait(waitScope);
  KJ_EXPECT(log == "SUCCESS", log);
}

KJ_TEST("KJ_DEFER sees failure before an outer coroutine scope catches the exception") {
  EventLoop loop;
  WaitScope waitScope(loop);

  StringPtr log;
  auto coro = [&](CoUnwindAware = {}) -> Promise<void> {
    co_await kj::yield();
    try {
      auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
      KJ_DEFER(log = describe(invocation.scopeOutcome()));
      KJ_FAIL_ASSERT("inner failure");
    } catch (kj::Exception&) {}
  };

  coro().wait(waitScope);
  KJ_EXPECT(log == "FAILURE", log);
}
#endif  // !(__GNUC__ && !__clang__)

// =======================================================================================
// CoSelfCancelable

struct SelfCancelableTestState {
  Maybe<Promise<void>> task;
  Vector<StringPtr> log;

  String joined() { return strArray(log, ","); }
};

KJ_TEST("CoSelfCancelable defers a coroutine's self-cancellation to its next co_await") {
  EventLoop loop;
  WaitScope waitScope(loop);

  for (bool nextIsReady: {false, true}) {
    SelfCancelableTestState state;
    auto start = newPromiseAndFulfiller<void>();
    auto next = newPromiseAndFulfiller<void>();
    if (nextIsReady) next.fulfiller->fulfill();

    state.task = [](SelfCancelableTestState& state, Promise<void> start, Promise<void> next,
                    CoSelfCancelable = {}) -> Promise<void> {
      KJ_DEFER(state.log.add("unwound"));
      co_await start;
      state.task = kj::none;
      state.log.add("still running");
      co_await next;
      state.log.add("resumed");
    }(state, kj::mv(start.promise), kj::mv(next.promise));

    start.fulfiller->fulfill();
    KJ_EXPECT(state.log.empty());
    loop.run();
    KJ_EXPECT(state.joined() == "still running,unwound", state.joined());
    KJ_EXPECT(!next.fulfiller->isWaiting());
  }
}

KJ_TEST("CoSelfCancelable discards the result of a coroutine that canceled itself") {
  EventLoop loop;
  WaitScope waitScope(loop);

  for (bool fail: {false, true}) {
    SelfCancelableTestState state;
    state.task = [](SelfCancelableTestState& state, bool fail,
                    CoSelfCancelable = {}) -> Promise<int> {
      KJ_DEFER(state.log.add("unwound"));
      co_await yield();
      state.task = kj::none;
      state.log.add("still running");
      if (fail) KJ_FAIL_ASSERT("thrown after cancellation");
      co_return 123;
    }(state, fail).then([](int) {
      KJ_FAIL_EXPECT("continuation of a canceled coroutine ran");
    });

    if (fail) {
      KJ_EXPECT_LOG(ERROR, "thrown after cancellation");
      loop.run();
    } else {
      loop.run();
    }
    KJ_EXPECT(state.joined() == "still running,unwound", state.joined());
  }
}

KJ_TEST("CoSelfCancelable coroutine behaves normally when nothing destroys its promise") {
  EventLoop loop;
  WaitScope waitScope(loop);

  auto coro = [](CoSelfCancelable = {}) -> Promise<int> {
    co_await yield();
    int value = co_await Promise<int>(100);
    co_await yield();
    co_return value + 23;
  };
  KJ_EXPECT(coro().wait(waitScope) == 123);

  // Cancellation while suspended is as immediate as for any coroutine.
  SelfCancelableTestState state;
  state.task = [](SelfCancelableTestState& state, CoSelfCancelable = {}) -> Promise<void> {
    KJ_DEFER(state.log.add("unwound"));
    co_await Promise<void>(NEVER_DONE);
  }(state);
  loop.run();
  KJ_EXPECT(state.log.empty());
  state.task = kj::none;
  KJ_EXPECT(state.joined() == "unwound", state.joined());
}

KJ_TEST("CoSelfCancelable coroutine can cancel an ordinary coroutine that is awaiting it") {
  EventLoop loop;
  WaitScope waitScope(loop);

  SelfCancelableTestState state;
  auto inner = [](SelfCancelableTestState& state, CoSelfCancelable = {}) -> Promise<void> {
    KJ_DEFER(state.log.add("inner unwound"));
    co_await yield();
    state.task = kj::none;
    state.log.add("inner still running");
  };
  state.task = [](SelfCancelableTestState& state, Promise<void> inner) -> Promise<void> {
    KJ_DEFER(state.log.add("outer unwound"));
    co_await inner;
    state.log.add("outer resumed");
  }(state, inner(state));

  loop.run();
  KJ_EXPECT(state.joined() == "outer unwound,inner still running,inner unwound", state.joined());
}

KJ_TEST("CoSelfCancelable coroutine in a TaskSlot can replace itself or destroy the slot") {
  EventLoop loop;
  WaitScope waitScope(loop);

  struct Owner {
    TaskSlot task;
    Vector<StringPtr> log;
  };

  for (bool destroy: {false, true}) {
    auto owner = kj::heap<Owner>();
    Vector<StringPtr> log;

    auto run = [](Own<Owner>& owner, Vector<StringPtr>& log, bool destroy,
                  CoSelfCancelable = {}) -> Promise<void> {
      KJ_DEFER(log.add("unwound"));
      co_await yield();
      if (destroy) {
        owner = nullptr;
      } else {
        owner->task.replace(yield()).then([&log]() { log.add("successor ran"); })
            .catchAndLogExceptions();
      }
      log.add("still running");
      co_await yield();
      log.add("resumed");
    };
    owner->task.start(run(owner, log, destroy))
        .then([]() { KJ_FAIL_EXPECT("canceled task delivered"); })
        .catchAndLogExceptions();

    loop.run();
    auto expected = destroy ? "still running,unwound"_kj
                            : "still running,unwound,successor ran"_kj;
    KJ_EXPECT(strArray(log, ",") == expected, strArray(log, ","));
  }
}

#if !(__GNUC__ && !__clang__)
KJ_TEST("CoSelfCancelable combines with CoUnwindAware") {
  EventLoop loop;
  WaitScope waitScope(loop);

  for (bool fail: {false, true}) {
    SelfCancelableTestState state;
    state.task = [](SelfCancelableTestState& state, bool fail, CoSelfCancelable = {},
                    CoUnwindAware = {}) -> Promise<void> {
      auto invocation = KJ_CO_MAGIC CURRENT_INVOCATION;
      KJ_DEFER(state.log.add(describe(invocation.scopeOutcome())));
      co_await yield();
      state.task = kj::none;
      state.log.add("still running");
      if (fail) KJ_FAIL_ASSERT("thrown after cancellation");
      co_await yield();
      state.log.add("resumed");
    }(state, fail);

    if (fail) {
      KJ_EXPECT_LOG(ERROR, "thrown after cancellation");
      loop.run();
      KJ_EXPECT(state.joined() == "still running,FAILURE", state.joined());
    } else {
      loop.run();
      KJ_EXPECT(state.joined() == "still running,CANCELED", state.joined());
    }
  }
}
#endif  // !(__GNUC__ && !__clang__)

}  // namespace
}  // namespace kj
