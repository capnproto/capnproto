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

#undef _FORTIFY_SOURCE
// If _FORTIFY_SOURCE is defined, longjmp will complain when it detects the stack
// pointer moving in the "wrong direction", thinking you're jumping to a non-existent
// stack frame. But we use longjmp to jump between different stacks to implement fibers,
// so this check isn't appropriate for us.

#if _WIN32 || __CYGWIN__
#include <kj/win32-api-version.h>
#elif __APPLE__
// getcontext() and friends are marked deprecated on MacOS but seemingly no replacement is
// provided. It appears as if they deprecated it solely because the standards bodies deprecated it,
// which they seemingly did mainly because the proper semantics are too difficult for them to
// define. I doubt MacOS would actually remove these functions as they are widely used. But if they
// do, then I guess we'll need to fall back to using setjmp()/longjmp(), and some sort of hack
// involving sigaltstack() (and generating a fake signal I guess) in order to initialize the fiber
// in the first place. Or we could use assembly, I suppose. Either way, ick.
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#define _XOPEN_SOURCE  // Must be defined to see getcontext() on MacOS.
#endif

#include "async.h"
#include "atomic.h"
#include "debug.h"
#include "vector.h"
#include "mutex.h"
#include "one-of.h"
#include "function.h"
#include "list.h"
#include "map.h"
#include <atomic>
#include <deque>

#if __linux__
#include <sys/prctl.h>
#endif

#if _WIN32 || __CYGWIN__
#include <windows.h>  // for Sleep(0) and fibers
#include <kj/windows-sanity.h>
#else

#if KJ_USE_FIBERS
#include <ucontext.h>
#include <setjmp.h>    // for fibers
#endif

#include <sys/mman.h>  // mmap(), for allocating new stacks
#include <unistd.h>    // sysconf()
#include <errno.h>
#endif

#if !_WIN32
#include <sched.h>    // just for sched_yield()
#endif

#if !KJ_NO_RTTI
#include <typeinfo>
#if __GNUC__
#include <cxxabi.h>
#endif
#endif

#include <stdlib.h>

#if KJ_HAS_COMPILER_FEATURE(address_sanitizer)
// Clang's address sanitizer requires special hints when switching fibers, especially in order for
// stack-use-after-return handling to work right.
//
// TODO(someday): Does GCC's sanitizer, flagged by __SANITIZE_ADDRESS__, have these hints too? I
//   don't know and am not in a position to test, so I'm assuming not for now.
#include <sanitizer/common_interface_defs.h>
#else
// Nop the hints so that we don't have to put #ifdefs around every use.
#define __sanitizer_start_switch_fiber(...)
#define __sanitizer_finish_switch_fiber(...)
#endif

namespace kj {

namespace {

thread_local DisallowAsyncDestructorsScope* disallowAsyncDestructorsScope = nullptr;

}  // namespace

AsyncObject::~AsyncObject() {
  if (disallowAsyncDestructorsScope != nullptr) {
    // If we try to do the KJ_FAIL_REQUIRE here (declaring `~AsyncObject()` itself to be noexcept),
    // it seems to have a non-negligible performance impact in the HTTP benchmark. My guess is that
    // it's because it breaks inlining of `~AsyncObject()` into various subclass destructors that
    // are defined inside this file, which are some of the biggest ones. By forcing the actual
    // failure code out into a separate function we get a little performance boost.
    failed();
  }
}

void AsyncObject::failed() noexcept {
  // Since the method is noexcept, this will abort the process.
  KJ_FAIL_REQUIRE(
      kj::str("KJ async object being destroyed when not allowed: ",
              disallowAsyncDestructorsScope->reason));
}

DisallowAsyncDestructorsScope::DisallowAsyncDestructorsScope(kj::StringPtr reason)
    : reason(reason), previousValue(disallowAsyncDestructorsScope) {
  requireOnStack(this, "DisallowAsyncDestructorsScope must be allocated on the stack.");
  disallowAsyncDestructorsScope = this;
}

DisallowAsyncDestructorsScope::~DisallowAsyncDestructorsScope() {
  disallowAsyncDestructorsScope = previousValue;
}

AllowAsyncDestructorsScope::AllowAsyncDestructorsScope()
    : previousValue(disallowAsyncDestructorsScope) {
  requireOnStack(this, "AllowAsyncDestructorsScope must be allocated on the stack.");
  disallowAsyncDestructorsScope = nullptr;
}
AllowAsyncDestructorsScope::~AllowAsyncDestructorsScope() {
  disallowAsyncDestructorsScope = previousValue;
}

// =======================================================================================

namespace {

thread_local EventLoop* threadLocalEventLoop = nullptr;
thread_local _::Event* threadLocalCurrentlyFiring = nullptr;

#define _kJ_ALREADY_READY reinterpret_cast< ::kj::_::Event*>(1)

EventLoop& currentEventLoop() {
  EventLoop* loop = threadLocalEventLoop;
  KJ_REQUIRE(loop != nullptr, "No event loop is running on this thread.");
  return *loop;
}

class RootEvent: public _::Event {
public:
  RootEvent(_::PromiseNode* node, void* traceAddr, SourceLocation location)
      : Event(location), node(node), traceAddr(traceAddr) {}

  bool fired = false;

  void fire() override { fired = true; }

  void traceEvent(_::TraceBuilder& builder) override {
    node->tracePromise(builder, true);
    builder.add(traceAddr);
  }

private:
  _::PromiseNode* node;
  void* traceAddr;
};

}  // namespace

// =======================================================================================

void END_CANCELER_STACK_START_CANCELEE_STACK() {}
// Dummy symbol used when reporting how a Canceler was canceled. We end up combining two stack
// traces into one and we use this as a separator.

Canceler::~Canceler() noexcept(false) {
  if (isEmpty()) return;
  cancel(getDestructionReason(
      reinterpret_cast<void*>(&END_CANCELER_STACK_START_CANCELEE_STACK),
      Exception::Type::DISCONNECTED, __FILE__, __LINE__, "operation canceled"_kj));
}

void Canceler::cancel(StringPtr cancelReason) {
  if (isEmpty()) return;
  // We can't use getDestructionReason() here because if an exception is in-flight, it would use
  // that exception, totally discarding the reason given by the caller. This would probably be
  // unexpected. The caller can always use getDestructionReason() themselves if desired.
  cancel(Exception(Exception::Type::DISCONNECTED, __FILE__, __LINE__, kj::str(cancelReason)));
}

void Canceler::cancel(const Exception& exception) {
  for (;;) {
    KJ_IF_SOME(a, list) {
      a.unlink();
      a.cancel(exception.clone());
    } else {
      break;
    }
  }
}

void Canceler::release() {
  for (;;) {
    KJ_IF_SOME(a, list) {
      a.unlink();
    } else {
      break;
    }
  }
}

Canceler::AdapterBase::AdapterBase(Canceler& canceler)
    : prev(canceler.list),
      next(canceler.list) {
  canceler.list = *this;
  KJ_IF_SOME(n, next) {
    n.prev = next;
  }
}

Canceler::AdapterBase::~AdapterBase() noexcept(false) {
  unlink();
}

void Canceler::AdapterBase::unlink() {
  KJ_IF_SOME(p, prev) {
    p = next;
  }
  KJ_IF_SOME(n, next) {
    n.prev = prev;
  }
  next = kj::none;
  prev = kj::none;
}

Canceler::AdapterImpl<void>::AdapterImpl(kj::PromiseFulfiller<void>& fulfiller,
            Canceler& canceler, kj::Promise<void> inner)
    : AdapterBase(canceler),
      fulfiller(fulfiller),
      inner(inner.then(
          [&fulfiller]() { fulfiller.fulfill(); },
          [&fulfiller](kj::Exception&& e) { fulfiller.reject(kj::mv(e)); })
          .eagerlyEvaluate(nullptr)) {}

void Canceler::AdapterImpl<void>::cancel(kj::Exception&& e) {
  fulfiller.reject(kj::mv(e));
  inner = nullptr;
}

// =======================================================================================

TaskSet::TaskSet(TaskSet::ErrorHandler& errorHandler, SourceLocation location)
  : errorHandler(errorHandler), location(location) {}

class TaskSet::Task final: public _::PromiseArenaMember, public _::Event {
public:
  Task(_::OwnPromiseNode&& nodeParam, TaskSet& taskSet)
      : Event(taskSet.location), taskSet(taskSet), node(kj::mv(nodeParam)) {
    node->setSelfPointer(&node);
    node->onReady(this);
  }

  void destroy() override { freePromise(this); }

  OwnTask pop() {
    KJ_IF_SOME(n, next) { n->prev = prev; }
    OwnTask self = kj::mv(KJ_ASSERT_NONNULL(*prev));
    KJ_ASSERT(self.get() == this);
    *prev = kj::mv(next);
    next = kj::none;
    prev = nullptr;
    return self;
  }

  Maybe<OwnTask> next;
  Maybe<OwnTask>* prev = nullptr;

  kj::String trace() {
    void* space[32]{};
    _::TraceBuilder builder(space);
    node->tracePromise(builder, false);
    return kj::str("task: ", builder);
  }

protected:
  void fire() override {
    // Get the result.
    _::ExceptionOr<_::Void> result;
    node->get(result);

    // Delete the node, catching any exceptions.
    KJ_IF_SOME(exception, kj::runCatchingExceptions([this]() {
      node = nullptr;
    })) {
      result.addException(kj::mv(exception));
    }

    // Remove from the task list. Do this before calling taskFailed(), so that taskFailed() can
    // safely call clear().
    auto self = pop();
    // self will be destroyed on scope exit.
    self->permitSelfDestruction();

    // We'll also process onEmpty() now, just in case `taskFailed()` actually destroys the whole
    // `TaskSet`.
    KJ_IF_SOME(f, taskSet.emptyFulfiller) {
      if (taskSet.tasks == kj::none) {
        f->fulfill();
        taskSet.emptyFulfiller = kj::none;
      }
    }

    // Call the error handler if there was an exception.
    KJ_IF_SOME(e, result.exception) {
      // If we throw an exception here, self will be dropped, which means we're cancelling
      // ourselves, which will crash. Even if that were not the case, throwing here will unwind
      // straight out of the event loop. Hence, taskFailed() callbacks really shouldn't throw.
      // But if one does, it's better that we just crash here rather than try to unwind. So, wrap
      // the whole thing in a noexcept IIFE.
      ([&]() noexcept {
        taskSet.errorHandler.taskFailed(kj::mv(e));
      })();
    }
  }

  void traceEvent(_::TraceBuilder& builder) override {
    // Pointing out the ErrorHandler's taskFailed() implementation will usually identify the
    // particular TaskSet that contains this event.
    builder.add(_::getMethodStartAddress(taskSet.errorHandler, &ErrorHandler::taskFailed));
  }

private:
  TaskSet& taskSet;
  _::OwnPromiseNode node;
};

TaskSet::~TaskSet() noexcept(false) {
  destroyTasks();
}

void TaskSet::add(Promise<void>&& promise) {
  auto task = _::PromiseDisposer::appendPromise<Task>(_::PromiseNode::from(kj::mv(promise)), *this);
  KJ_IF_SOME(head, tasks) {
    head->prev = &task->next;
    task->next = kj::mv(tasks);
  }
  task->prev = &tasks;
  tasks = kj::mv(task);
}

kj::String TaskSet::trace() {
  kj::Vector<kj::String> traces;

  Maybe<OwnTask>* ptr = &tasks;
  for (;;) {
    KJ_IF_SOME(task, *ptr) {
      traces.add(task->trace());
      ptr = &task->next;
    } else {
      break;
    }
  }

  return kj::strArray(traces, "\n");
}

Promise<void> TaskSet::onEmpty() {
  KJ_IF_SOME(fulfiller, emptyFulfiller) {
    if (fulfiller->isWaiting()) {
      KJ_FAIL_REQUIRE("onEmpty() can only be called once at a time");
    }
  }

  if (tasks == kj::none) {
    return READY_NOW;
  } else {
    auto paf = newPromiseAndFulfiller<void>();
    emptyFulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }
}

void TaskSet::clear() {
  destroyTasks();

  KJ_IF_SOME(fulfiller, emptyFulfiller) {
    fulfiller->fulfill();
  }
}

void TaskSet::destroyTasks() {
  // You could argue it is dubious, but some applications would like for the destructor of a
  // task to be able to schedule new tasks. So when we cancel our tasks... we might find new
  // tasks added! We'll have to repeatedly cancel. Additionally, we need to make sure that we destroy
  // the items in a loop to prevent any issues with stack overflow.

  KJ_DEFER({
    // If an exception occurs, ensure the remaining tasks still get unlinked.  Here, we assume it
    // is not necessary to catch further exceptions, since we require destructors to guard against
    // exceptions when unwinding.
    while (tasks != kj::none) {
      auto removed = KJ_REQUIRE_NONNULL(tasks)->pop();
    }
  });

  while (tasks != kj::none) {
    auto removed = KJ_REQUIRE_NONNULL(tasks)->pop();
  }
}

// =======================================================================================
// TaskSlot

TaskSlot::TaskSlot(TaskSlot&& other) noexcept: task(other.task) {
  other.task = nullptr;
  if (task != nullptr) task->slot = this;
}

TaskSlot& TaskSlot::operator=(TaskSlot&& other) {
  if (this != &other) {
    auto old = task;
    task = other.task;
    other.task = nullptr;
    if (task != nullptr) task->slot = this;
    if (old != nullptr) {
      old->slot = nullptr;
      old->abandon();
    }
  }
  return *this;
}

TaskSlot::~TaskSlot() noexcept(false) {
  cancel();
}

void TaskSlot::cancel() {
  if (task != nullptr) {
    auto old = task;
    task = nullptr;
    old->slot = nullptr;
    old->abandon();
  }
}

void TaskSlot::install(Own<_::SlotTaskBase, _::PromiseDisposer> newTask) {
  newTask->listen();

  // Take the new task before canceling the old one, so that code which runs during that
  // cancellation sees the slot as it will be.
  auto old = task;
  task = newTask.disown<_::PromiseDisposer>();
  if (old != nullptr) {
    old->slot = nullptr;
    old->abandon();
  }
}

void TaskSlot::requireEmpty() {
  KJ_REQUIRE(!isPending(),
      "a task is already pending in this TaskSlot; use replace() to cancel it");
}

namespace _ {  // private

SlotTaskBase::SlotTaskBase(OwnPromiseNode&& input, TaskSlot& slot, void* continuationTracePtr,
                           SourceLocation location)
    : SelfCancelableTransformBase(kj::mv(input), unused, continuationTracePtr, location),
      slot(&slot) {}

void SlotTaskBase::release() {
  if (slot != nullptr) {
    slot->task = nullptr;
    slot = nullptr;
    abandon();
  }
}

void SlotTaskBase::getResult(ExceptionOrValue& output) {
  KJ_UNREACHABLE;
}

void SlotLogExceptions::operator()(Exception&& exception) const {
  KJ_LOG(ERROR, "uncaught exception in TaskSlot task", exception);
}

}  // namespace _ (private)

// =======================================================================================

namespace {

#if _WIN32 || __CYGWIN__
thread_local void* threadMainFiber = nullptr;

void* getMainWin32Fiber() {
  return threadMainFiber;
}
#endif

inline void ensureThreadCanRunFibers() {
#if _WIN32 || __CYGWIN__
  // Make sure the current thread has been converted to a fiber.
  void* fiber = threadMainFiber;
  if (fiber == nullptr) {
    // Thread not initialized. Convert it to a fiber now.
    // Note: Unfortunately, if the application has already converted the thread to a fiber, I
    //   guess this will fail. But trying to call GetCurrentFiber() when the thread isn't a fiber
    //   doesn't work (it returns null on WINE but not on real windows, ugh). So I guess we're
    //   just incompatible with the application doing anything with fibers, which is sad.
    threadMainFiber = fiber = ConvertThreadToFiber(nullptr);
  }
#endif
}

}  // namespace

namespace _ {

class FiberStack final {
  // A class containing a fiber stack impl. This is separate from fiber
  // promises since it lets us move the stack itself around and reuse it.

public:
  FiberStack(size_t stackSize);
  ~FiberStack() noexcept(false);

  struct SynchronousFunc {
    kj::FunctionParam<void()>& func;
    kj::Maybe<kj::Exception> exception;
  };

  void initialize(FiberBase& fiber);
  void initialize(SynchronousFunc& syncFunc);

  void reset() {
    main = {};
  }

  KJ_NOINLINE void switchToFiber();
  KJ_NOINLINE void switchToMain();

  void trace(TraceBuilder& builder) {
    // TODO(someday): Trace through fiber stack? Can it be done???
    builder.add(getMethodStartAddress(*this, &FiberStack::trace));
  }

private:
  size_t stackSize;
  OneOf<FiberBase*, SynchronousFunc*> main;

  friend class FiberBase;
  friend class FiberPool::Impl;

  struct StartRoutine;

#if KJ_USE_FIBERS
#if _WIN32 || __CYGWIN__
  void* osFiber;
#else
  struct Impl;
  Impl* impl;
#endif
#endif

  [[noreturn]] void run();
  KJ_NOINLINE void runOne();

  bool isReset() { return main == nullptr; }
};

}  // namespace _

#if __linux__
// TODO(someday): Support core-local freelists on OSs other than Linux. The only tricky part is
//   finding what to use instead of sched_getcpu() to get the current CPU ID.
#define USE_CORE_LOCAL_FREELISTS 1
#endif

#if USE_CORE_LOCAL_FREELISTS
static const size_t CACHE_LINE_SIZE = 64;
// Most modern architectures have 64-byte cache lines.
#endif

class FiberPool::Impl final: private Disposer {
public:
  Impl(size_t stackSize): stackSize(stackSize) {}
  ~Impl() noexcept(false) {
#if USE_CORE_LOCAL_FREELISTS
    if (coreLocalFreelists != nullptr) {
      KJ_DEFER(free(coreLocalFreelists));

      for (uint i: kj::zeroTo(nproc)) {
        for (auto stack: coreLocalFreelists[i].stacks) {
          if (stack != nullptr) {
            delete stack;
          }
        }
      }
    }
#endif

    // Make sure we're not leaking anything from the global freelist either.
    auto lock = freelist.lockExclusive();
    auto dangling = kj::mv(*lock);
    for (auto& stack: dangling) {
      delete stack;
    }
  }

  void setMaxFreelist(size_t count) {
    maxFreelist = count;
  }

  size_t getFreelistSize() const {
    return freelist.lockShared()->size();
  }

  void useCoreLocalFreelists() {
#if USE_CORE_LOCAL_FREELISTS
    if (coreLocalFreelists != nullptr) {
      // Ignore repeat call.
      return;
    }

    int nproc_;
    KJ_SYSCALL(nproc_ = sysconf(_SC_NPROCESSORS_CONF));
    nproc = nproc_;

    void* allocPtr;
    size_t totalSize = nproc * sizeof(CoreLocalFreelist);
    int error = posix_memalign(&allocPtr, CACHE_LINE_SIZE, totalSize);
    if (error != 0) {
      KJ_FAIL_SYSCALL("posix_memalign", error);
    }
    coreLocalFreelists = reinterpret_cast<CoreLocalFreelist*>(allocPtr);
    kj::asBytes(coreLocalFreelists, nproc).fill(0);
#endif
  }

  Own<_::FiberStack> takeStack() const {
    // Get a stack from the pool. The disposer on the returned Own pointer will return the stack
    // to the pool, provided that reset() has been called to indicate that the stack is not in
    // a weird state.

#if USE_CORE_LOCAL_FREELISTS
    KJ_IF_SOME(core, lookupCoreLocalFreelist()) {
      for (auto& stackPtr: core.stacks) {
        _::FiberStack* result = kj::atomicExchange(&stackPtr, nullptr, kj::AtomicMemoryOrder::ACQUIRE);
        if (result != nullptr) {
          // Found a stack in this slot!
          return { result, *this };
        }
      }
      // No stacks found, fall back to global freelist.
    }
#endif

    {
      auto lock = freelist.lockExclusive();
      if (!lock->empty()) {
        _::FiberStack* result = lock->back();
        lock->pop_back();
        return { result, *this };
      }
    }

    _::FiberStack* result = new _::FiberStack(stackSize);
    return { result, *this };
  }

private:
  size_t stackSize;
  size_t maxFreelist = kj::maxValue;
  MutexGuarded<std::deque<_::FiberStack*>> freelist;

#if USE_CORE_LOCAL_FREELISTS
  struct CoreLocalFreelist {
    union {
      _::FiberStack* stacks[2];
      // For now, we don't try to freelist more than 2 stacks per core. If you have three or more
      // threads interleaved on a core, chances are you have bigger problems...

      byte padToCacheLine[CACHE_LINE_SIZE];
      // We don't want two core-local freelists to live in the same cache line, otherwise the
      // cores will fight over ownership of that line.
    };
  };

  uint nproc;
  CoreLocalFreelist* coreLocalFreelists = nullptr;

  kj::Maybe<CoreLocalFreelist&> lookupCoreLocalFreelist() const {
    if (coreLocalFreelists == nullptr) {
      return kj::none;
    } else {
      int cpu = sched_getcpu();
      if (cpu >= 0) {
        // TODO(perf): Perhaps two hyperthreads on the same physical core should share a freelist?
        //   But I don't know how to find out if the system uses hyperthreading.
        return coreLocalFreelists[cpu];
      } else {
        static bool logged = false;
        if (!logged) {
          KJ_LOG(ERROR, "invalid cpu number from sched_getcpu()?", cpu, nproc);
          logged = true;
        }
        return kj::none;
      }
    }
  }
#endif

  void disposeImpl(void* pointer) const override {
    _::FiberStack* stack = reinterpret_cast<_::FiberStack*>(pointer);
    KJ_DEFER(delete stack);

    // Verify that the stack was reset before returning, otherwise it might be in a weird state
    // where we don't want to reuse it.
    if (stack->isReset()) {
#if USE_CORE_LOCAL_FREELISTS
      KJ_IF_SOME(core, lookupCoreLocalFreelist()) {
        for (auto& stackPtr: core.stacks) {
          stack = kj::atomicExchange(&stackPtr, stack, kj::AtomicMemoryOrder::RELEASE);
          if (stack == nullptr) {
            // Cool, we inserted the stack into an unused slot. We're done.
            return;
          }
        }
        // All slots were occupied, so we inserted the new stack in the front, pushed the rest back,
        // and now `stack` refers to the stack that fell off the end of the core-local list. That
        // needs to go into the global freelist.
      }
#endif

      auto lock = freelist.lockExclusive();
      lock->push_back(stack);
      if (lock->size() > maxFreelist) {
        stack = lock->front();
        lock->pop_front();
      } else {
        stack = nullptr;
      }
    }
  }
};

FiberPool::FiberPool(size_t stackSize) : impl(kj::heap<FiberPool::Impl>(stackSize)) {}
FiberPool::~FiberPool() noexcept(false) {}

void FiberPool::setMaxFreelist(size_t count) {
  impl->setMaxFreelist(count);
}

size_t FiberPool::getFreelistSize() const {
  return impl->getFreelistSize();
}

void FiberPool::useCoreLocalFreelists() {
  impl->useCoreLocalFreelists();
}

void FiberPool::runSynchronously(kj::FunctionParam<void()> func) const {
  ensureThreadCanRunFibers();

  _::FiberStack::SynchronousFunc syncFunc { func, kj::none };

  {
    auto stack = impl->takeStack();
    stack->initialize(syncFunc);
    stack->switchToFiber();
    stack->reset();  // safe to reuse
  }

  KJ_IF_SOME(e, syncFunc.exception) {
    kj::throwRecoverableException(kj::mv(e));
  }
}

namespace _ {  // private

class LoggingErrorHandler: public TaskSet::ErrorHandler {
public:
  static LoggingErrorHandler instance;

  void taskFailed(kj::Exception&& exception) override {
    KJ_LOG(ERROR, "Uncaught exception in daemonized task.", exception);
  }
};

LoggingErrorHandler LoggingErrorHandler::instance = LoggingErrorHandler();

}  // namespace _ (private)

// =======================================================================================

struct Executor::Impl {
  Impl(EventLoop& loop): state(loop) {}

  struct State {
    // Queues of notifications from other threads that need this thread's attention.

    State(EventLoop& loop): loop(loop) {}

    kj::Maybe<EventLoop&> loop;
    // Becomes null when the loop is destroyed.

    List<_::XThreadEvent, &_::XThreadEvent::targetLink> start;
    List<_::XThreadEvent, &_::XThreadEvent::targetLink> cancel;
    List<_::XThreadEvent, &_::XThreadEvent::replyLink> replies;
    // Lists of events that need actioning by this thread.

    List<_::XThreadEvent, &_::XThreadEvent::targetLink> executing;
    // Events that have already been dispatched and are happily executing. This list is maintained
    // so that they can be canceled if the event loop exits.

    List<_::XThreadPaf, &_::XThreadPaf::link> fulfilled;
    // Set of XThreadPafs that have been fulfilled by another thread.

    bool waitingForCancel = false;
    // True if this thread is currently blocked waiting for some other thread to pump its
    // cancellation queue. If that other thread tries to block on *this* thread, then it could
    // deadlock -- it must take precautions against this.

    bool isDispatchNeeded() const {
      return !start.empty() || !cancel.empty() || !replies.empty() || !fulfilled.empty();
    }

    void dispatchAll(Vector<_::XThreadEvent*>& eventsToCancelOutsideLock) {
      for (auto& event: start) {
        start.remove(event);
        executing.add(event);
        kj::atomicStore(&event.state, _::XThreadEvent::EXECUTING, kj::AtomicMemoryOrder::RELAXED);
        event.armBreadthFirst();
      }

      dispatchCancels(eventsToCancelOutsideLock);

      for (auto& event: replies) {
        replies.remove(event);
        event.onReadyEvent.armBreadthFirst();
      }

      for (auto& event: fulfilled) {
        fulfilled.remove(event);
        kj::atomicStore(&event.control->state, _::XThreadPafControl::DISPATCHED,
            kj::AtomicMemoryOrder::RELEASE);
        event.onReadyEvent.armBreadthFirst();
      }
    }

    void dispatchCancels(Vector<_::XThreadEvent*>& eventsToCancelOutsideLock) {
      for (auto& event: cancel) {
        cancel.remove(event);

        if (event.promiseNode == kj::none) {
          event.setDoneState();
        } else {
          // We can't destroy the promiseNode while the mutex is locked, because we don't know
          // what the destructor might do. But, we *must* destroy it before acknowledging
          // cancellation. So we have to add it to a list to destroy later.
          eventsToCancelOutsideLock.add(&event);
        }
      }
    }
  };

  kj::MutexGuarded<State> state;
  // After adding to `start`, `cancel`, `replies`, or `fulfilled`, the adder must call the loop's
  // wake(), unless `isDispatchNeeded()` was already true before the add. In that case, whoever
  // made it true is responsible for a wake that the loop has not yet consumed. EventPort::wake()
  // latches until the port's wait() or poll() returns true, and the loop then calls
  // dispatchAll(), which drains all four lists at once. Removing entries never consumes a wake.

  void processAsyncCancellations(Vector<_::XThreadEvent*>& eventsToCancelOutsideLock) {
    // After calling dispatchAll() or dispatchCancels() with the lock held, it may be that some
    // cancellations require dropping the lock before destroying the promiseNode. In that case
    // those cancellations will be added to the eventsToCancelOutsideLock Vector passed to the
    // method. That vector must then be passed to processAsyncCancellations() as soon as the lock
    // is released.

    for (auto& event: eventsToCancelOutsideLock) {
      event->promiseNode = kj::none;
      event->disarm();
    }

    // Now we need to mark all the events "done" under lock.
    auto lock = state.lockExclusive();
    for (auto& event: eventsToCancelOutsideLock) {
      event->setDoneState();
    }
  }

  void disconnect() {
    state.lockExclusive()->loop = kj::none;

    // Now that `loop` is set null in `state`, other threads will no longer try to manipulate our
    // lists, so we can access them without a lock. That's convenient because a bunch of the things
    // we want to do with them would require dropping the lock to avoid deadlocks. We'd end up
    // copying all the lists over into separate vectors first, dropping the lock, operating on
    // them, and then locking again.
    auto& s = state.getWithoutLock();

    // We do, however, take and release the lock on the way out, to make sure anyone performing
    // a conditional wait for state changes gets a chance to have their wait condition re-checked.
    KJ_DEFER(state.lockExclusive());

    for (auto& event: s.start) {
      KJ_DTOR_ASSERT(event.state == _::XThreadEvent::QUEUED, event.state);
      s.start.remove(event);
      event.setDisconnected();
      event.sendReply();
      event.setDoneState();
    }

    for (auto& event: s.executing) {
      KJ_DTOR_ASSERT(event.state == _::XThreadEvent::EXECUTING, event.state);
      s.executing.remove(event);
      event.promiseNode = kj::none;
      event.setDisconnected();
      event.sendReply();
      event.setDoneState();
    }

    for (auto& event: s.cancel) {
      KJ_DTOR_ASSERT(event.state == _::XThreadEvent::CANCELING, event.state);
      s.cancel.remove(event);
      event.promiseNode = kj::none;
      event.setDoneState();
    }

    // The replies list "should" be empty, because any locally-initiated tasks should have been
    // canceled before destroying the EventLoop.
    if (!s.replies.empty()) {
      KJ_LOG(ERROR, "EventLoop destroyed with cross-thread event replies outstanding");
      for (auto& event: s.replies) {
        s.replies.remove(event);
      }
    }

    // Similarly for cross-thread fulfillers. The waiting tasks should have been canceled.
    if (!s.fulfilled.empty()) {
      KJ_LOG(ERROR, "EventLoop destroyed with cross-thread fulfiller replies outstanding");
      for (auto& event: s.fulfilled) {
        s.fulfilled.remove(event);
        kj::atomicStore(&event.control->state, _::XThreadPafControl::DISPATCHED,
            kj::AtomicMemoryOrder::RELEASE);
      }
    }
  }};

namespace _ {  // (private)

XThreadEvent::XThreadEvent(
    ExceptionOrValue& result, const Executor& targetExecutor, EventLoop& loop,
    void* funcTracePtr, SourceLocation location)
    : Event(location), result(result), funcTracePtr(funcTracePtr),
      targetExecutor(targetExecutor.addRef()) {}

void XThreadEvent::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // We can't safely trace into another thread, so we'll stop here.
  builder.add(funcTracePtr);
}

void XThreadEvent::ensureDoneOrCanceled() {
  // This unlocked check requires every state update to be atomic, including intermediate states.
  // The executor mutex still orders transitions; only DONE needs release ordering.
  if (kj::atomicLoad(&state, kj::AtomicMemoryOrder::ACQUIRE) != DONE) {
    auto lock = targetExecutor->impl->state.lockExclusive();

    const EventLoop* loop = nullptr;
    KJ_IF_SOME(l, lock->loop) {
      loop = &l;
    } else {
      // Target event loop is already dead, so we know it's already working on transitioning all
      // events to the DONE state. We can just wait. The switch below then has nothing to do, but
      // disconnect() queues a reply to this thread before marking the event DONE, so we must still
      // remove the event from our reply queue afterwards.
      lock.wait([&](auto&) {
        return kj::atomicLoad(&state, kj::AtomicMemoryOrder::ACQUIRE) == DONE;
      });
    }

    switch (state) {
      case UNUSED:
        // Nothing to do.
        break;
      case QUEUED:
        lock->start.remove(*this);
        // No wake needed since we removed work rather than adding it.
        setDoneState();
        break;
      case EXECUTING: {
        bool wakePending = lock->isDispatchNeeded();
        lock->executing.remove(*this);
        lock->cancel.add(*this);
        kj::atomicStore(&state, CANCELING, kj::AtomicMemoryOrder::RELAXED);
        if (!wakePending) loop->wake();

        Maybe<Executor&> maybeSelfExecutor = kj::none;
        if (threadLocalEventLoop != nullptr) {
          KJ_IF_SOME(e, threadLocalEventLoop->executor) {
            maybeSelfExecutor = *e;
          }
        }

        KJ_IF_SOME(selfExecutor, maybeSelfExecutor) {
          // If, while waiting for other threads to process our cancellation request, we have
          // cancellation requests queued back to this thread, we must process them. Otherwise,
          // we could deadlock with two threads waiting on each other to process cancellations.
          //
          // We don't have a terribly good way to detect this, except to check if the remote
          // thread is itself waiting for cancellations and, if so, wake ourselves up to check for
          // cancellations to process. This will busy-loop but at least it should eventually
          // resolve assuming fair scheduling.
          //
          // To make things extra-annoying, in order to update our waitingForCancel flag, we have
          // to lock our own executor state, but we can't take both locks at once, so we have to
          // release the other lock in the meantime.

          // Make sure we unset waitingForCancel on the way out.
          KJ_DEFER({
            lock = {};

            Vector<_::XThreadEvent*> eventsToCancelOutsideLock;
            KJ_DEFER(selfExecutor.impl->processAsyncCancellations(eventsToCancelOutsideLock));

            auto selfLock = selfExecutor.impl->state.lockExclusive();
            selfLock->waitingForCancel = false;
            selfLock->dispatchCancels(eventsToCancelOutsideLock);

            // We don't need to re-take the lock on the other executor here; it's not used again
            // after this scope.
          });

          while (kj::atomicLoad(&state, kj::AtomicMemoryOrder::ACQUIRE) != DONE) {
            bool otherThreadIsWaiting = lock->waitingForCancel;

            // Make sure our waitingForCancel is on and dispatch any pending cancellations on this
            // thread.
            lock = {};
            {
              Vector<_::XThreadEvent*> eventsToCancelOutsideLock;
              KJ_DEFER(selfExecutor.impl->processAsyncCancellations(eventsToCancelOutsideLock));

              auto selfLock = selfExecutor.impl->state.lockExclusive();
              selfLock->waitingForCancel = true;

              // Note that we don't have to proactively delete the PromiseNodes extracted from
              // the canceled events because those nodes belong to this thread and can't possibly
              // continue executing while we're blocked here.
              selfLock->dispatchCancels(eventsToCancelOutsideLock);
            }

            if (otherThreadIsWaiting) {
              // We know the other thread was waiting for cancellations to complete a moment ago.
              // We may have just processed the necessary cancellations in this thread, in which
              // case the other thread needs a chance to receive control and notice this. Or, it
              // may be that the other thread is waiting for some third thread to take action.
              // Either way, we should yield control here to give things a chance to settle.
              // Otherwise we could end up in a tight busy loop.
#if _WIN32
              Sleep(0);
#else
              sched_yield();
#endif
            }

            // OK now we can take the original lock again.
            lock = targetExecutor->impl->state.lockExclusive();

            // OK, now we can wait for the other thread to either process our cancellation or
            // indicate that it is waiting for remote cancellation.
            lock.wait([&](const Executor::Impl::State& executorState) {
              return kj::atomicLoad(&state, kj::AtomicMemoryOrder::ACQUIRE) == DONE ||
                  executorState.waitingForCancel;
            });
          }
        } else {
          // We have no executor of our own so we don't have to worry about cancellation cycles
          // causing deadlock.
          //
          // NOTE: I don't think we can actually get here, because it implies that this is a
          //   synchronous execution, which means there's no way to cancel it.
          lock.wait([&](auto&) {
            return kj::atomicLoad(&state, kj::AtomicMemoryOrder::ACQUIRE) == DONE;
          });
        }
        KJ_DASSERT(!targetLink.isLinked());
        break;
      }
      case CANCELING:
        KJ_FAIL_ASSERT("impossible state: CANCELING should only be set within the above case");
      case DONE:
        // Became done while we waited for lock. Nothing to do.
        break;
    }
  }

  KJ_IF_SOME(e, replyExecutor) {
    // Since we know we reached the DONE state (or never left UNUSED), we know that the remote
    // thread is all done playing with our `replyPrev` pointer. Only the current thread could
    // possibly modify it after this point. So we can skip the lock if it's already null.
    if (replyLink.isLinked()) {
      auto lock = e.impl->state.lockExclusive();
      lock->replies.remove(*this);
    }
  }
}

void XThreadEvent::sendReply() noexcept {
  KJ_IF_SOME(e, replyExecutor) {
    // Queue the reply.
    const EventLoop* loopToWake = nullptr;
    {
      auto lock = e.impl->state.lockExclusive();
      KJ_IF_SOME(l, lock->loop) {
        if (!lock->isDispatchNeeded()) loopToWake = &l;
        lock->replies.add(*this);
      } else {
        // Calling thread exited without cancelling the promise. This is UB. In fact,
        // `replyExecutor` is probably already destroyed and we are in use-after-free territory
        // already. Better abort. (sendReply() is noexcept so that this aborts.)
        //
        // TODO(someday): XThreadPaf had a similar UB case in ~FulfillScope(), but we got rid of it
        //   by holding a strong reference to the Executor. Can we do the same here?
        KJ_FAIL_ASSERT(
            "the thread which called kj::Executor::executeAsync() apparently exited its own "
            "event loop without canceling the cross-thread promise first; this is undefined "
            "behavior so I will crash now");
      }
    }

    // Note that it's safe to assume `loopToWake` still exists even though we dropped the lock
    // because that thread would have had to cancel any promises before destroying its own
    // EventLoop, and when it tries to destroy this promise, it will wait for `state` to become
    // `DONE`, which we don't set until later on. That's nice because wake() probably makes a
    // syscall and we'd rather not hold the lock through syscalls.
    if (loopToWake != nullptr) loopToWake->wake();
  }
}

void XThreadEvent::done() {
  KJ_ASSERT(targetExecutor.get() == &currentEventLoop().getExecutor(),
      "calling done() from wrong thread?");

  sendReply();

  {
    auto lock = targetExecutor->impl->state.lockExclusive();

    switch (state) {
      case EXECUTING:
        lock->executing.remove(*this);
        break;
      case CANCELING:
        // Sending thread requested cancellation, but we're done anyway, so it doesn't matter at this
        // point.
        lock->cancel.remove(*this);
        break;
      default:
        KJ_FAIL_ASSERT("can't call done() from this state", (uint)state);
    }

    setDoneState();
  }
}

inline void XThreadEvent::setDoneState() {
  kj::atomicStore(&state, DONE, kj::AtomicMemoryOrder::RELEASE);
}

void XThreadEvent::setDisconnected() {
  result.addException(KJ_EXCEPTION(DISCONNECTED,
      "Executor's event loop exited before cross-thread event could complete"));
}

void XThreadEvent::fire() {
  KJ_IF_SOME(n, promiseNode) {
    n->get(result);
    promiseNode = kj::none;  // make sure to destroy in the thread that created it
    // Done might delete this.
    permitSelfDestruction();
    done();
  } else {
    KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
      promiseNode = execute();
    })) {
      result.addException(kj::mv(exception));
    };
    KJ_IF_SOME(n, promiseNode) {
      n->onReady(this);
    } else {
      // Done might delete this.
      permitSelfDestruction();
      done();
    }
  }
}

void XThreadEvent::traceEvent(TraceBuilder& builder) {
  KJ_IF_SOME(n, promiseNode) {
    n->tracePromise(builder, true);
  }

  // We can't safely trace into another thread, so we'll stop here.
  builder.add(funcTracePtr);
}

void XThreadEvent::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

XThreadPaf::XThreadPaf(Own<const Executor> executor, Arc<XThreadPafControl> control)
    : executor(kj::mv(executor)), control(kj::mv(control)) {}
XThreadPaf::~XThreadPaf() noexcept(false) {}

void XThreadPaf::destroy() {
  auto oldState = XThreadPafControl::WAITING;

  if (kj::atomicLoad(&control->state, kj::AtomicMemoryOrder::ACQUIRE) == XThreadPafControl::DISPATCHED) {
    // Common case: Promise was fully fulfilled and dispatched, no need for locking.
    delete this;
  } else if (kj::atomicCompareExchange(
                 &control->state, &oldState, XThreadPafControl::CANCELED, false,
                 kj::AtomicMemoryOrder::ACQUIRE_RELEASE,
                 kj::AtomicMemoryOrder::ACQUIRE)) {
    // State transitioned from WAITING to CANCELED, so now it's the fulfiller's job to destroy the
    // object. The successful CAS must have release semantics, not merely acquire semantics: this
    // publishes this thread's preceding accesses to the object (including the virtual destroy()
    // dispatch) before the fulfiller observes CANCELED and deletes the object.
  } else {
    // Whoops, another thread is already in the process of fulfilling this promise. We'll have to
    // wait for it to finish and transition the state to FULFILLED.
    executor->impl->state.when([&](auto&) {
      auto state = kj::atomicLoad(&control->state, kj::AtomicMemoryOrder::ACQUIRE);
      return state == XThreadPafControl::FULFILLED || state == XThreadPafControl::DISPATCHED;
    }, [&](Executor::Impl::State& exState) {
      if (kj::atomicLoad(&control->state, kj::AtomicMemoryOrder::ACQUIRE) ==
          XThreadPafControl::FULFILLED) {
        // The object is on the queue but was not yet dispatched. Remove it.
        exState.fulfilled.remove(*this);
      }
    });

    // It's ours now, delete it.
    delete this;
  }
}

void XThreadPaf::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void XThreadPaf::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // We can't safely trace into another thread, so we'll stop here.
  // Maybe returning the address of get() will give us a function name with meaningful type
  // information.
  builder.add(getMethodStartAddress(implicitCast<PromiseNode&>(*this), &PromiseNode::get));
}

XThreadPaf::FulfillScope::FulfillScope(XThreadPaf** pointer) {
  obj = kj::atomicExchange(pointer, static_cast<XThreadPaf*>(nullptr), kj::AtomicMemoryOrder::ACQUIRE);
  auto oldState = XThreadPafControl::WAITING;
  if (obj == nullptr) {
    // Already fulfilled (possibly by another thread).
  } else if (kj::atomicCompareExchange(
                 &obj->control->state, &oldState, XThreadPafControl::FULFILLING, false,
                 kj::AtomicMemoryOrder::ACQUIRE, kj::AtomicMemoryOrder::ACQUIRE)) {
    // Transitioned to FULFILLING, good.
  } else {
    // The waiting thread must have canceled.
    KJ_ASSERT(oldState == XThreadPafControl::CANCELED);

    // It's our responsibility to clean up, then.
    delete obj;

    // Set `obj` null so that we don't try to fill it in or delete it later.
    obj = nullptr;
  }
}
XThreadPaf::FulfillScope::~FulfillScope() noexcept(false) {
  if (obj != nullptr) {
    auto lock = obj->executor->impl->state.lockExclusive();
    KJ_IF_SOME(l, lock->loop) {
      bool wakePending = lock->isDispatchNeeded();
      lock->fulfilled.add(*obj);
      kj::atomicStore(&obj->control->state, XThreadPafControl::FULFILLED,
          kj::AtomicMemoryOrder::RELEASE);
      // TODO(perf): It's annoying we have to call wake() with the lock held, but we have to
      //   prevent the destination EventLoop from being destroyed first.
      if (!wakePending) l.wake();
    } else {
      // The thread which called kj::newPromiseAndCrossThreadFulfiller<T>() apparently exited its
      // own event loop without canceling the cross-thread promise first. Whoever now owns the
      // promise can only do one thing with it safely: destroy it. The loop's disconnect() reads
      // `fulfilled` without the lock once `loop` is null, so mark the promise dispatched without
      // queuing it, as disconnect() does for the entries it finds.
      kj::atomicStore(&obj->control->state, XThreadPafControl::DISPATCHED,
          kj::AtomicMemoryOrder::RELEASE);
    }
  }
}

kj::Exception XThreadPaf::unfulfilledException() {
  // TODO(cleanup): Share code with regular PromiseAndFulfiller for stack tracing here.
  return kj::Exception(kj::Exception::Type::FAILED, __FILE__, __LINE__, kj::heapString(
      "cross-thread PromiseFulfiller was destroyed without fulfilling the promise."));
}

class ExecutorImpl: public Executor, public AtomicRefcounted {
public:
  using Executor::Executor;

  kj::Own<const Executor> addRef() const override {
    return kj::atomicAddRef(*this);
  }
};

}  // namespace _

Executor::Executor(EventLoop& loop, Badge<EventLoop>): impl(kj::heap<Impl>(loop)) {}
Executor::~Executor() noexcept(false) {}

bool Executor::isLive() const {
  return impl->state.lockShared()->loop != kj::none;
}

bool Executor::isCurrent() const {
  // Answer from the calling thread's side: are we the current loop's executor? This touches only
  // the current thread's own EventLoop (whose `executor` member is only ever accessed from that
  // thread), so no lock is needed -- unlike reading `impl->state.loop`, which the owning thread
  // nulls at loop destruction while other threads may be asking. If the current loop has never
  // created an executor, `this` (which exists) cannot be it. A destroyed loop is not anyone's
  // current loop, so that case is covered too.
  EventLoop* current = threadLocalEventLoop;
  if (current == nullptr) return false;
  KJ_IF_SOME(e, current->executor) {
    return e.get() == this;
  } else {
    return false;
  }
}

void Executor::send(_::XThreadEvent& event, bool sync) const {
  KJ_ASSERT(event.state == _::XThreadEvent::UNUSED);

  if (sync) {
    EventLoop* thisThread = threadLocalEventLoop;
    if (thisThread != nullptr &&
        thisThread->executor.map([this](auto& e) { return e == this; }).orDefault(false)) {
      // Invoking a sync request on our own thread. Just execute it directly; if we try to queue
      // it to the loop, we'll deadlock.
      auto promiseNode = event.execute();

      // If the function returns a promise, we have no way to pump the event loop to wait for it,
      // because the event loop may already be pumping somewhere up the stack.
      KJ_ASSERT(promiseNode == kj::none,
          "can't call executeSync() on own thread's executor with a promise-returning function");

      return;
    }
  } else {
    event.replyExecutor = getCurrentThreadExecutor();

    // Note that async requests will "just work" even if the target executor is our own thread's
    // executor. In theory we could detect this case to avoid some locking and signals but that
    // would be extra code complexity for probably little benefit.
  }

  auto lock = impl->state.lockExclusive();
  const EventLoop* loop;
  KJ_IF_SOME(l, lock->loop) {
    loop = &l;
  } else {
    event.setDisconnected();
    event.setDoneState();
    return;
  }

  kj::atomicStore(&event.state, _::XThreadEvent::QUEUED, kj::AtomicMemoryOrder::RELAXED);
  bool wakePending = lock->isDispatchNeeded();
  lock->start.add(event);

  if (!wakePending) loop->wake();

  // Event loop will be waiting on executor.wait(), which will be woken when we unlock the mutex.

  if (sync) {
    lock.wait([&](auto&) { return event.state == _::XThreadEvent::DONE; });
  }
}

void Executor::wait() {
  Vector<_::XThreadEvent*> eventsToCancelOutsideLock;
  KJ_DEFER(impl->processAsyncCancellations(eventsToCancelOutsideLock));

  auto lock = impl->state.lockExclusive();

  lock.wait([](const Impl::State& state) {
    return state.isDispatchNeeded();
  });

  lock->dispatchAll(eventsToCancelOutsideLock);
}

bool Executor::poll() {
  Vector<_::XThreadEvent*> eventsToCancelOutsideLock;
  KJ_DEFER(impl->processAsyncCancellations(eventsToCancelOutsideLock));

  auto lock = impl->state.lockExclusive();
  if (lock->isDispatchNeeded()) {
    lock->dispatchAll(eventsToCancelOutsideLock);
    return true;
  } else {
    return false;
  }
}

EventLoop& Executor::getLoop() const {
  KJ_IF_SOME(l, impl->state.lockShared()->loop) {
    return l;
  } else {
    kj::throwException(KJ_EXCEPTION(DISCONNECTED, "Executor's event loop has exited"));
  }
}

const Executor& getCurrentThreadExecutor() {
  return currentEventLoop().getExecutor();
}

Maybe<const Executor&> tryGetCurrentThreadExecutor() {
  EventLoop* loop = threadLocalEventLoop;
  if (loop == nullptr) return kj::none;
  return loop->getExecutor();
}

// =======================================================================================
// Fiber implementation.

namespace _ {  // private

#if KJ_USE_FIBERS
#if !(_WIN32 || __CYGWIN__)
struct FiberStack::Impl {
  // This struct serves two purposes:
  // - It contains OS-specific state that we don't want to declare in the header.
  // - It is allocated at the top of the fiber's stack area, so the Impl pointer also serves to
  //   track where the stack was allocated.

  jmp_buf fiberJmpBuf;
  jmp_buf originalJmpBuf;

#if KJ_HAS_COMPILER_FEATURE(address_sanitizer)
  // Stuff that we need to pass to __sanitizer_start_switch_fiber() /
  // __sanitizer_finish_switch_fiber() when using ASAN.

  void* originalFakeStack = nullptr;
  void* fiberFakeStack = nullptr;
  // Pointer to ASAN "fake stack" associated with the fiber and its calling stack. Filled in by
  // __sanitizer_start_switch_fiber() before switching away, consumed by
  // __sanitizer_finish_switch_fiber() upon switching back.

  void const* originalBottom;
  size_t originalSize;
  // Size and location of the original stack before switching fibers. These are filled in by
  // __sanitizer_finish_switch_fiber() after the switch, and must be passed to
  // __sanitizer_start_switch_fiber() when switching back later.
#endif

  static Impl* alloc(size_t stackSize, ucontext_t* context) {
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
    size_t pageSize = getPageSize();
    size_t allocSize = stackSize + pageSize;  // size plus guard page and impl

    // Allocate virtual address space for the stack but make it inaccessible initially.
    // TODO(someday): Does it make sense to use MAP_GROWSDOWN on Linux? It's a kind of bizarre flag
    //   that causes the mapping to automatically allocate extra pages (beyond the range specified)
    //   until it hits something... Note that on FreeBSD, MAP_STACK has the effect that
    //   MAP_GROWSDOWN has on Linux. (MAP_STACK, meanwhile, has no effect on Linux.)
    void* stackMapping = mmap(nullptr, allocSize, PROT_NONE,
        MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (stackMapping == MAP_FAILED) {
      KJ_FAIL_SYSCALL("mmap(new stack)", errno);
    }
    KJ_ON_SCOPE_FAILURE({
      KJ_DTOR_SYSCALL(munmap(stackMapping, allocSize));
    });

#if __linux__
#if defined(PR_SET_VMA) && defined(PR_SET_VMA_ANON_NAME)
    // Try to name the virtual memory area for debugging purposes. This may fail if the kernel was
    // not configured with the CONFIG_ANON_VMA_NAME option.
    prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, stackMapping, allocSize, "kj_fiber_stack");
#endif
#endif

    void* stack = reinterpret_cast<byte*>(stackMapping) + pageSize;
    // Now mark everything except the guard page as read-write. We assume the stack grows down, so
    // the guard page is at the beginning. No modern architecture uses stacks that grow up.
    KJ_SYSCALL(mprotect(stack, stackSize, PROT_READ | PROT_WRITE));

    // Stick `Impl` at the top of the stack.
    Impl* impl = (reinterpret_cast<Impl*>(reinterpret_cast<byte*>(stack) + stackSize) - 1);

    // Note: mmap() allocates zero'd pages so we don't have to memset() anything here.

    KJ_SYSCALL(getcontext(context));
#if __APPLE__ && __aarch64__
    // Per issue #1386, apple on arm64 zeros the entire configured stack.
    // But this is redundant, since we just allocated the stack with mmap() which
    // returns zero'd pages. Re-zeroing is both slow and results in prematurely
    // allocating pages we may not need -- it's normal for stacks to rely heavily
    // on lazy page allocation to avoid wasting memory. Instead, we lie:
    // we allocate the full size, but tell the ucontext the stack is the last
    // page only. This appears to work as no particular bounds checks or
    // anything are set up based on what we say here.
    context->uc_stack.ss_size = min(pageSize, stackSize) - sizeof(Impl);
    context->uc_stack.ss_sp = reinterpret_cast<char*>(stack) + stackSize - min(pageSize, stackSize);
#else
    context->uc_stack.ss_size = stackSize - sizeof(Impl);
    context->uc_stack.ss_sp = reinterpret_cast<char*>(stack);
#endif
    context->uc_stack.ss_flags = 0;
    // We don't use uc_link since our fiber start routine runs forever in a loop to allow for
    // reuse. When we're done with the fiber, we just destroy it, without switching to it's
    // stack. This is safe since the start routine doesn't allocate any memory or RAII objects
    // before looping.
    context->uc_link = nullptr;

    return impl;
  }

  static void free(Impl* impl, size_t stackSize) {
    size_t allocSize = stackSize + getPageSize();
    void* stack = reinterpret_cast<byte*>(impl + 1) - allocSize;
    // Called from ~FiberStack().
    KJ_DTOR_SYSCALL(munmap(stack, allocSize));
  }

  static size_t getPageSize() {
#ifndef _SC_PAGESIZE
#define _SC_PAGESIZE _SC_PAGE_SIZE
#endif
    static size_t result = sysconf(_SC_PAGESIZE);
    return result;
  }
};
#endif
#endif

struct FiberStack::StartRoutine {
#if _WIN32 || __CYGWIN__
  static void WINAPI run(LPVOID ptr) {
    // This is the static C-style function we pass to CreateFiber().
    reinterpret_cast<FiberStack*>(ptr)->run();
  }
#else
  [[noreturn]] static void run(int arg1, int arg2) {
    // This is the static C-style function we pass to makeContext().

    // POSIX says the arguments are ints, not pointers. So we split our pointer in half in order to
    // work correctly on 64-bit machines. Gross.
    uintptr_t ptr = static_cast<uint>(arg1);
    ptr |= static_cast<uintptr_t>(static_cast<uint>(arg2)) << (sizeof(ptr) * 4);

    auto& stack = *reinterpret_cast<FiberStack*>(ptr);

    __sanitizer_finish_switch_fiber(nullptr,
        &stack.impl->originalBottom, &stack.impl->originalSize);

    // We first switch to the fiber inside of the FiberStack constructor. This is just for
    // initialization purposes, and we're expected to switch back immediately.
    stack.switchToMain();

    // OK now have a real job.
    stack.run();
  }
#endif
};

void FiberStack::run() {
  // Loop forever so that the fiber can be reused.
  for (;;) {
    // Run one fiber assignment. Note that the fiber remains on a specific thread for the duration
    // of this call.
    runOne();

    // Wait for the fiber to be used again. Note the fiber might simply be destroyed without this
    // ever returning. That's OK because we don't have any nontrivial destructors on the stack
    // at this point.
    switchToMain();

    // WARNING: We may have switched threads at this point. Clang is known to cache the location
    // of thread_locals with the assumption that a particular stack frame cannot switch threads.
    // Therefore, it's important that we do not access any thread_locals in this function nor
    // anything that could be inlined into this function. Hence why `runOne()` is marked noinline.
    // (Luckily, we do not need to worry about the caller since this function is marked
    // [[noreturn]]).
  }
}

void FiberStack::runOne() {
  KJ_SWITCH_ONEOF(main) {
    KJ_CASE_ONEOF(event, FiberBase*) {
      event->run();
    }
    KJ_CASE_ONEOF(func, SynchronousFunc*) {
      KJ_IF_SOME(exception, kj::runCatchingExceptions(func->func)) {
        func->exception.emplace(kj::mv(exception));
      }
    }
  }
}

FiberStack::FiberStack(size_t stackSizeParam)
    // Force stackSize to a reasonable minimum.
    : stackSize(kj::max(stackSizeParam, 65536))
{

#if KJ_USE_FIBERS
#if _WIN32 || __CYGWIN__
  // We can create fibers before we convert the main thread into a fiber in FiberBase
  KJ_WIN32(osFiber = CreateFiber(stackSize, &StartRoutine::run, this));

#else
  // Note: Nothing below here can throw. If that changes then we need to call Impl::free(impl)
  //   on exceptions...
  ucontext_t context;
  impl = Impl::alloc(stackSize, &context);

  // POSIX says the arguments are ints, not pointers. So we split our pointer in half in order to
  // work correctly on 64-bit machines. Gross.
  uintptr_t ptr = reinterpret_cast<uintptr_t>(this);
  int arg1 = ptr & ((uintptr_t(1) << (sizeof(ptr) * 4)) - 1);
  int arg2 = ptr >> (sizeof(ptr) * 4);

  makecontext(&context, reinterpret_cast<void(*)()>(&StartRoutine::run), 2, arg1, arg2);

  __sanitizer_start_switch_fiber(&impl->originalFakeStack,
      reinterpret_cast<byte*>(impl + 1) - stackSize, stackSize - sizeof(Impl));
  if (_setjmp(impl->originalJmpBuf) == 0) {
    setcontext(&context);
  }
  __sanitizer_finish_switch_fiber(impl->originalFakeStack, nullptr, nullptr);
#endif
#else
  KJ_UNIMPLEMENTED(
      "Fibers are not implemented on this platform because its C library lacks setcontext() "
      "and friends. If you'd like to see fiber support added, file a bug to let us know. "
      "We can likely make it happen using assembly, but didn't want to try unless it was "
      "actually needed.");
#endif
}

FiberStack::~FiberStack() noexcept(false) {
#if KJ_USE_FIBERS
#if _WIN32 || __CYGWIN__
  DeleteFiber(osFiber);
#else
  Impl::free(impl, stackSize);
#endif
#endif
}

void FiberStack::initialize(FiberBase& fiber) {
  KJ_REQUIRE(this->main == nullptr);
  this->main = &fiber;
}

void FiberStack::initialize(SynchronousFunc& func) {
  KJ_REQUIRE(this->main == nullptr);
  this->main = &func;
}

FiberBase::FiberBase(size_t stackSize, _::ExceptionOrValue& result, SourceLocation location)
    : Event(location),  state(WAITING), stack(kj::heap<FiberStack>(stackSize)), result(result) {
  stack->initialize(*this);
  ensureThreadCanRunFibers();
}

FiberBase::FiberBase(const FiberPool& pool, _::ExceptionOrValue& result, SourceLocation location)
    : Event(location), state(WAITING), result(result) {
  stack = pool.impl->takeStack();
  stack->initialize(*this);
  ensureThreadCanRunFibers();
}

FiberBase::~FiberBase() noexcept(false) {}

void FiberBase::cancel() {
  // Called by `~Fiber()` to begin teardown. We can't do this work in `~FiberBase()` because the
  // `Fiber` subclass contains members that may still be in-use until the fiber stops.

  switch (state) {
    case WAITING:
      // We can't just free the stack while the fiber is running. We need to force it to execute
      // until finished, so we cause it to throw an exception.
      state = CANCELED;
      stack->switchToFiber();

      // The fiber should only switch back to the main stack on completion, because any further
      // calls to wait() would throw before trying to switch.
      KJ_ASSERT(state == FINISHED);

      // The fiber shut down properly so the stack is safe to reuse.
      stack->reset();
      break;

    case RUNNING:
    case CANCELED:
      // Bad news.
      []() noexcept {
        KJ_FAIL_ASSERT("fiber tried to cancel itself");
      }();
      break;

    case FINISHED:
      // Normal completion, yay.
      stack->reset();
      break;
  }
}

void FiberBase::fire() {
  KJ_ASSERT(state == WAITING);
  state = RUNNING;
  stack->switchToFiber();
}

void FiberStack::switchToFiber() {
  // Switch from the main stack to the fiber. Returns once the fiber either calls switchToMain()
  // or returns from its main function.
#if KJ_USE_FIBERS
#if _WIN32 || __CYGWIN__
  SwitchToFiber(osFiber);
#else
  __sanitizer_start_switch_fiber(&impl->originalFakeStack,
      reinterpret_cast<byte*>(impl + 1) - stackSize, stackSize - sizeof(Impl));
  if (_setjmp(impl->originalJmpBuf) == 0) {
    _longjmp(impl->fiberJmpBuf, 1);
  }
  __sanitizer_finish_switch_fiber(impl->originalFakeStack, nullptr, nullptr);
#endif
#endif
}
void FiberStack::switchToMain() {
  // Switch from the fiber to the main stack. Returns the next time the main stack calls
  // switchToFiber().
#if KJ_USE_FIBERS
#if _WIN32 || __CYGWIN__
  SwitchToFiber(getMainWin32Fiber());
#else
  // TODO(someady): In theory, the last time we switch away from the fiber, we should pass `nullptr`
  //   for the first argument here, so that ASAN destroys the fake stack. However, as currently
  //   designed, we don't actually know if we're switching away for the last time. It's understood
  //   that when we call switchToMain() in FiberStack::run(), then the main stack is allowed to
  //   destroy the fiber, or reuse it. I don't want to develop a mechanism to switch back to the
  //   fiber on final destruction just to get the hints right, so instead we leak the fake stack.
  //   This doesn't seem to cause any problems -- it's not even detected by ASAN as a memory leak.
  //   But if we wanted to run ASAN builds in production or something, it might be an issue.
  __sanitizer_start_switch_fiber(&impl->fiberFakeStack,
                                 impl->originalBottom, impl->originalSize);
  if (_setjmp(impl->fiberJmpBuf) == 0) {
    _longjmp(impl->originalJmpBuf, 1);
  }
  __sanitizer_finish_switch_fiber(impl->fiberFakeStack,
                                  &impl->originalBottom, &impl->originalSize);
#endif
#endif
}

void FiberBase::run() {
  bool caughtCanceled = false;
  state = RUNNING;
  KJ_DEFER(state = FINISHED);

  WaitScope waitScope(currentEventLoop(), *this);

  try {
    KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
      runImpl(waitScope);
    })) {
      result.addException(kj::mv(exception));
    }
  } catch (CanceledException) {
    if (state != CANCELED) {
      // no idea who would throw this but it's not really our problem
      result.addException(KJ_EXCEPTION(FAILED, "Caught CanceledException, but fiber wasn't canceled"));
    }
    caughtCanceled = true;
  }

  if (state == CANCELED && !caughtCanceled) {
    KJ_LOG(ERROR, "Canceled fiber apparently caught CanceledException and didn't rethrow it. "
      "Generally, applications should not catch CanceledException, but if they do, they must always rethrow.");
  }

  onReadyEvent.arm();
}

void FiberBase::onReady(_::Event* event) noexcept {
  onReadyEvent.init(event);
}

void FiberBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  if (stopAtNextEvent) return;
  currentInner->get()->tracePromise(builder, false);
  stack->trace(builder);
}

void FiberBase::traceEvent(TraceBuilder& builder) {
  currentInner->get()->tracePromise(builder, true);
  stack->trace(builder);
  onReadyEvent.traceEvent(builder);
}

}  // namespace _ (private)

// =======================================================================================

void EventPort::setRunnable(bool runnable) {}

void EventPort::wake() const {
  kj::throwRecoverableException(KJ_EXCEPTION(UNIMPLEMENTED,
      "cross-thread wake() not implemented by this EventPort implementation"));
}

namespace {
std::atomic<size_t> nextEventLoopId(0);
// Global counter used to assign a unique id to each EventLoop.
}  // namespace

EventLoop::EventLoop(kj::Maybe<EventLoopObserver&> observer)
    : loopId(nextEventLoopId.fetch_add(1, std::memory_order_relaxed)),
      observer(observer), daemons(kj::heap<TaskSet>(_::LoggingErrorHandler::instance)) {
  auto link = [](_::Event& prev, _::Event& next) {
    prev.next = &next;
    next.prev = &prev.next;
  };

  // head -> depthFirstInsertPoint -> breadthFirstInsertPoint -> tail
  link(headSentinel, depthFirstInsertPoint);
  link(depthFirstInsertPoint, breadthFirstInsertPoint);
  link(breadthFirstInsertPoint, tailSentinel);

  // wouldSleepHead -> wouldSleepTail
  link(wouldSleepHead, wouldSleepTail);
}

EventLoop::EventLoop(EventPort& port, kj::Maybe<EventLoopObserver&> observer)
    : EventLoop(observer) {
  this->port = port;
}

EventLoop::~EventLoop() noexcept(false) {
  {
    // Mark event loop as current to allow tasks to arm/disarm events in the queue.
    enterScope();
    KJ_DEFER(leaveScope());

    // Destroy all "daemon" tasks, noting that their destructors might register more daemon tasks.
    while (!daemons->isEmpty()) {
      auto oldDaemons = kj::mv(daemons);
      daemons = kj::heap<TaskSet>(_::LoggingErrorHandler::instance);
    }
    daemons = nullptr;
  }

  KJ_IF_SOME(e, executor) {
    // Cancel all outstanding cross-thread events.
    e->impl->disconnect();
  }

  // The application _should_ destroy everything using the EventLoop before destroying the
  // EventLoop itself, so if there are events on the loop, this indicates a memory leak.
  _::Event* firstEvent = head();

  if (firstEvent != &tailSentinel) {
    // Trace the event before unlinking anything.
    auto trace = firstEvent->traceEvent();

    // Unlink all the events and hope that no one ever fires them...
    for (_::Event* event = firstEvent; event != &tailSentinel;) {
      // no need to handle sentinels separately - unlinking them doesn't hurt.
      _::Event* next = event->next;
      event->next = nullptr;
      event->prev = nullptr;
      event = next;
    }

    KJ_DTOR_FAIL_REQUIRE(
        "EventLoop destroyed with events still in the queue.  Memory leak?", trace);
  }

  threadLocalEventLoop = nullptr;
}

void EventLoop::run(uint maxTurnCount) {
  running = true;
  KJ_DEFER(running = false);

  for (uint i = 0; i < maxTurnCount; i++) {
    if (!turn()) {
      break;
    }
  }

  setRunnable(isRunnable());
}

bool EventLoop::turn() {
  _::Event* event = head();

  if (event == &tailSentinel) {
    // No events in the queue.
    return false;
  }

  // Remove event from the list
  event->unlink();

  auto resetDepthFirstInsertPoint = [this]() {
    // move depthFirstInsertPoint to the head of the list
    if (headSentinel.next == &depthFirstInsertPoint) return;
    *depthFirstInsertPoint.prev = depthFirstInsertPoint.next;
    depthFirstInsertPoint.next->prev = depthFirstInsertPoint.prev;
    depthFirstInsertPoint.insertAfter(headSentinel);
  };
  resetDepthFirstInsertPoint();

  {
    threadLocalCurrentlyFiring = event;
    KJ_DEFER(threadLocalCurrentlyFiring = nullptr);
    event->fire();
  }

  resetDepthFirstInsertPoint();
  return true;
}

bool EventLoop::isRunnable() {
  return head() != &tailSentinel;
}

const Executor& EventLoop::getExecutor() {
  KJ_IF_SOME(e, executor) {
    return *e;
  } else {
    return *executor.emplace(kj::atomicRefcounted<_::ExecutorImpl>(*this, Badge<EventLoop>()));
  }
}

void EventLoop::setRunnable(bool runnable) {
  if (runnable != lastRunnableState) {
    KJ_IF_SOME(p, port) {
      p.setRunnable(runnable);
    }
    lastRunnableState = runnable;
  }
}

void EventLoop::enterScope() {
  KJ_REQUIRE(threadLocalEventLoop == nullptr, "This thread already has an EventLoop.");
  threadLocalEventLoop = this;
}

EventLoop::Id EventLoop::id() const { return Id(loopId); }

EventLoop::Id EventLoop::Id::current() { return currentEventLoop().id(); }

Maybe<EventLoop::Id> EventLoop::Id::tryCurrent() {
  EventLoop* loop = threadLocalEventLoop;
  if (loop == nullptr) return kj::none;
  return loop->id();
}

void EventLoop::Id::assertCurrentEventLoop() const {
  EventLoop* loop = threadLocalEventLoop;
  KJ_ASSERT(loop != nullptr && loop->loopId == id);
}

void EventLoop::leaveScope() {
  // Called from ~WaitScope().
  KJ_DTOR_REQUIRE(threadLocalEventLoop == this,
                  "WaitScope destroyed in a different thread than it was created in.");
  threadLocalEventLoop = nullptr;
}

void EventLoop::wait() {
  if (wouldSleepHead.next != &wouldSleepTail) {
    // Oh, someone wants to know when we are going to sleep. Use poll() instead so that we don't
    // actually sleep. poll() will queue the would-sleep waiter if needed.
    poll();
    return;
  }

  KJ_IF_SOME(observer, this->observer) {
    observer.onWaitStart();
  }

  KJ_SILENCE_DANGLING_ELSE_BEGIN
  // For some reason silence inside KJ_IF_SOME doesn't work.
  // Putting this silence inside KJ_DEFER doesn't help either.
  KJ_DEFER({
    KJ_IF_SOME(observer, this->observer) {
      observer.onWaitEnd();
    }
  });
  KJ_SILENCE_DANGLING_ELSE_END

  KJ_IF_SOME(p, port) {
    // We only get here when the queue is empty, but `lastRunnableState` may still be true: the
    // wait loop (waitImpl) only reports the runnable -> empty transition once the whole wait is
    // over. Report it now, so that the port sees the true state while it sleeps and so that an
    // event armed *during* `p.wait()` -- by work the port runs while sleeping, e.g. an
    // integrated foreign event loop -- produces a `setRunnable(true)` edge the port can act on
    // (e.g. stop sleeping). Without this the edge is lost and the arm sits unserviced until
    // something else wakes the port.
    setRunnable(false);
    if (p.wait()) {
      // Another thread called wake(). Check for cross-thread events.
      KJ_IF_SOME(e, executor) {
        e->poll();
      }
    }
  } else KJ_IF_SOME(e, executor) {
    e->wait();
  } else {
    KJ_FAIL_REQUIRE("Nothing to wait for; this thread would hang forever.");
  }
}

void EventLoop::poll() {
  KJ_IF_SOME(p, port) {
    if (p.poll()) {
      // Another thread called wake(). Check for cross-thread events.
      KJ_IF_SOME(e, executor) {
        e->poll();
      }
    }
  } else KJ_IF_SOME(e, executor) {
    e->poll();
  }

  if (!isRunnable() && wouldSleepHead.next != &wouldSleepTail) {
    // We got nothing by polling. So, enqueue the next would-sleep event instead.
    _::Event* event = wouldSleepHead.next;
    event->disarm();
    event->armDepthFirst();
  }
}

void EventLoop::wake() const {
  KJ_IF_SOME(p, port) {
    p.wake();
  }
}

uint WaitScope::poll(uint maxTurnCount) {
  KJ_REQUIRE(&loop == threadLocalEventLoop, "WaitScope not valid for this thread.");
  KJ_REQUIRE(!loop.running, "poll() is not allowed from within event callbacks.");

  loop.running = true;
  KJ_DEFER(loop.running = false);

  uint turnCount = 0;
  runOnStackPool([&]() {
    while (turnCount < maxTurnCount) {
      if (loop.turn()) {
        ++turnCount;
      } else {
        // No events in the queue.  Poll for I/O.
        loop.poll();

        if (!loop.isRunnable()) {
          // Still no events in the queue. We're done.
          return;
        }
      }
    }
  });
  return turnCount;
}

void EventLoop::cancelAllDetached() {
  KJ_REQUIRE(this == threadLocalEventLoop,
      "can't call cancelAllDetached() on an EventLoop that isn't current in the thread");

  while (!daemons->isEmpty()) {
    auto oldDaemons = kj::mv(daemons);
    daemons = kj::heap<TaskSet>(_::LoggingErrorHandler::instance);
    // Destroying `oldDaemons` could theoretically add new ones.
  }
}

void WaitScope::cancelAllDetached() {
  KJ_REQUIRE(fiber == kj::none,
      "can't call cancelAllDetached() on a fiber WaitScope, only top-level");

  loop.cancelAllDetached();
}

struct EventLoop::LocalMap {
  kj::HashMap<const void*, kj::Own<void>> map;
};

void* EventLoop::getLocal(const void* key, kj::Own<void>(*allocate)()) {
  EventLoop* loop = threadLocalEventLoop;
  KJ_REQUIRE(loop != nullptr, "there is no current EventLoop in this thread");

  LocalMap* localMap;
  KJ_IF_SOME(m, loop->localMap) {
    localMap = m;
  } else {
    localMap = loop->localMap.emplace(kj::heap<LocalMap>());
  }

  return localMap->map.findOrCreate(key, [&]() -> decltype(localMap->map)::Entry {
    return {
      .key = key,
      .value = allocate()
    };
  }).get();
}

namespace _ {  // private

static kj::CanceledException fiberCanceledException() {
  // Construct the exception to throw from wait() when the fiber has been canceled (because the
  // promise returned by startFiber() was dropped before completion).
  return kj::CanceledException { };
};

void waitImpl(_::OwnPromiseNode&& node, _::ExceptionOrValue& result, WaitScope& waitScope,
              SourceLocation location) {
  EventLoop& loop = waitScope.loop;
  KJ_REQUIRE(&loop == threadLocalEventLoop, "WaitScope not valid for this thread.");

  KJ_IF_SOME(fiber, waitScope.fiber) {
    if (fiber.state == FiberBase::CANCELED) {
      throw fiberCanceledException();
    }
    KJ_REQUIRE(fiber.state == FiberBase::RUNNING,
        "This WaitScope can only be used within the fiber that created it.");

    node->setSelfPointer(&node);
    node->onReady(&fiber);

    fiber.currentInner = &node;
    KJ_DEFER(fiber.currentInner = nullptr);

    // Switch to the main stack to run the event loop.
    fiber.state = FiberBase::WAITING;
    fiber.stack->switchToMain();

    // The main stack switched back to us, meaning either the event we registered with
    // node->onReady() fired, or we are being canceled by FiberBase's destructor.

    if (fiber.state == FiberBase::CANCELED) {
      throw fiberCanceledException();
    }

    KJ_ASSERT(fiber.state == FiberBase::RUNNING);
  } else {
    KJ_REQUIRE(!loop.running, "wait() is not allowed from within event callbacks.");

    RootEvent doneEvent(node, reinterpret_cast<void*>(&waitImpl), location);
    node->setSelfPointer(&node);
    node->onReady(&doneEvent);

    loop.running = true;
    KJ_DEFER(loop.running = false);

    for (;;) {
      waitScope.runOnStackPool([&]() {
        uint counter = 0;
        while (!doneEvent.fired) {
          if (!loop.turn()) {
            // No events in the queue.  Wait for callback.
            return;
          }
          if (doneEvent.fired || !loop.isRunnable()) {
            // Skip polling if the awaited promise is already done or the queue is now empty:
            // we are about to return or call wait() on the port right away, and wait() picks up
            // anything poll() would have found.
            return;
          }
          if (++counter > waitScope.busyPollInterval) {
            // Note: It's intentional that if busyPollInterval is kj::maxValue, we never poll.
            counter = 0;
            loop.poll();
          }
        }
      });

      if (doneEvent.fired) {
        break;
      } else {
        loop.wait();
      }
    }

    loop.setRunnable(loop.isRunnable());
  }

  waitScope.runOnStackPool([&]() {
    node->get(result);
    KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
      node = nullptr;
    })) {
      result.addException(kj::mv(exception));
    }
  });
}

bool pollImpl(_::PromiseNode& node, WaitScope& waitScope, SourceLocation location) {
  EventLoop& loop = waitScope.loop;
  KJ_REQUIRE(&loop == threadLocalEventLoop, "WaitScope not valid for this thread.");
  KJ_REQUIRE(waitScope.fiber == kj::none, "poll() is not supported in fibers.");
  KJ_REQUIRE(!loop.running, "poll() is not allowed from within event callbacks.");

  RootEvent doneEvent(&node, reinterpret_cast<void*>(&pollImpl), location);
  node.onReady(&doneEvent);

  loop.running = true;
  KJ_DEFER(loop.running = false);

  waitScope.runOnStackPool([&]() {
    while (!doneEvent.fired) {
      if (!loop.turn()) {
        // No events in the queue.  Poll for I/O.
        loop.poll();

        if (!doneEvent.fired && !loop.isRunnable()) {
          // No progress. Give up.
          node.onReady(nullptr);
          loop.setRunnable(false);
          break;
        }
      }
    }
  });

  if (!doneEvent.fired) {
    return false;
  }

  loop.setRunnable(loop.isRunnable());
  return true;
}

OwnPromiseNode readyNow() {
  class ReadyNowPromiseNode: public ImmediatePromiseNodeBase {
    // This is like `ConstPromiseNode<Void, Void{}>`, but the compiler won't let me pass a literal
    // value of type `Void` as a template parameter. (Might require C++20?)

  public:
    void destroy() override {}
    void get(ExceptionOrValue& output) noexcept override {
      output.as<Void>() = Void();
    }
  };

  static ReadyNowPromiseNode NODE;
  return OwnPromiseNode(&NODE);
}

OwnPromiseNode neverDone() {
  class NeverDonePromiseNode final: public _::PromiseNode {
  public:
    void destroy() override {}

    void onReady(_::Event* event) noexcept override {
      // ignore
    }
    void get(_::ExceptionOrValue& output) noexcept override {
      KJ_FAIL_REQUIRE("Not ready.");
    }
    void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {
      builder.add(_::getMethodStartAddress(kj::NEVER_DONE, &_::NeverDone::wait));
    }
  };

  static NeverDonePromiseNode NODE;
  return OwnPromiseNode(&NODE);
}

void NeverDone::wait(WaitScope& waitScope, SourceLocation location) const {
  ExceptionOr<Void> dummy;
  waitImpl(neverDone(), dummy, waitScope, location);
  KJ_UNREACHABLE;
}

void detach(kj::Promise<void>&& promise) {
  EventLoop& loop = currentEventLoop();
  if (loop.daemons.get() == nullptr) {
    // Destructors may call this while the EventLoop is being torn down, so don't throw during
    // unwind.
    KJ_DTOR_FAIL_REQUIRE("EventLoop is shutting down.");
    return;
  }
  loop.daemons->add(kj::mv(promise));
}

Event::Event(SourceLocation location)
    : next(nullptr), prev(nullptr), location(location) {}

// Not inlined, so that it reads the thread-local on the thread it runs on. Its callers can run on
// a fiber whose event loop moved to another thread while the fiber was suspended, as an event loop
// may be entered on one thread at a time (each WaitScope sets the thread's event loop); inlined,
// the compiler could reuse the thread-local's address that the caller computed on the thread it
// started on.
KJ_NOINLINE kj::EventLoop& Event::requireEventLoop() {
  return KJ_REQUIRE_NONNULL(threadLocalEventLoop, "No event loop is running on this thread.");
}

Event::~Event() noexcept {  // intentionally noexcept
  if (KJ_UNLIKELY(threadLocalCurrentlyFiring == this)) {
    // If this fails, we'll abort due to `noexcept`. That's good because otherwise we're likely to
    // be in a use-after-free situation.
    KJ_FAIL_REQUIRE("Promise callback destroyed itself.");
  }
  disarm();
}

void Event::permitSelfDestruction() {
  KJ_REQUIRE(threadLocalCurrentlyFiring == this, "Event needs to be firing.");
  threadLocalCurrentlyFiring = nullptr;
}

void Event::armDepthFirst() {
  if (prev == nullptr) {
    auto& loop = requireEventLoop();
    insertBefore(loop.depthFirstInsertPoint);
    loop.setRunnable(true);
  }
}

void Event::armBreadthFirst() {
  if (prev == nullptr) {
    auto& loop = requireEventLoop();
    insertBefore(loop.breadthFirstInsertPoint);
    loop.setRunnable(true);
  }
}

void Event::armLast() {
  if (prev == nullptr) {
    auto& loop = requireEventLoop();
    insertAfter(loop.breadthFirstInsertPoint);
    loop.setRunnable(true);
  }
}

void Event::armWhenWouldSleep() {
  if (prev == nullptr) {
    auto& loop = requireEventLoop();
    insertAfter(loop.wouldSleepHead);
    loop.setRunnable(true);
  }
}

bool Event::isNext() {
  auto& loop = requireEventLoop();
  return loop.running && loop.head() == this;
}

void Event::disarm() noexcept {
  if (prev != nullptr) unlink();
}

String Event::traceEvent() {
  void* space[32]{};
  TraceBuilder builder(space);
  traceEvent(builder);
  return kj::str(builder);
}

String TraceBuilder::toString() {
  auto result = finish();
  return kj::str(stringifyStackTraceAddresses(result),
                 stringifyStackTrace(result));
}

}  // namespace _ (private)

ArrayPtr<void* const> getAsyncTrace(ArrayPtr<void*> space) {
  if (threadLocalCurrentlyFiring == nullptr) return nullptr;

  _::TraceBuilder builder(space);
  threadLocalCurrentlyFiring->traceEvent(builder);
  return builder.finish();
}

kj::String getAsyncTrace() {
  void* space[32]{};
  auto trace = getAsyncTrace(space);
  return kj::str(stringifyStackTraceAddresses(trace), stringifyStackTrace(trace));
}

// =======================================================================================

namespace _ {  // private

kj::String PromiseBase::trace() {
  void* space[32]{};
  TraceBuilder builder(space);
  node->tracePromise(builder, false);
  return kj::str(builder);
}

void PromiseNode::setSelfPointer(OwnPromiseNode* selfPtr) noexcept {}

void PromiseNode::OnReadyEvent::init(Event* newEvent) {
  if (event == _kJ_ALREADY_READY) {
    // A new continuation was added to a promise that was already ready.  In this case, we schedule
    // breadth-first, to make it difficult for applications to accidentally starve the event loop
    // by repeatedly waiting on immediate promises.
    if (newEvent) newEvent->armBreadthFirst();
  } else {
    event = newEvent;
  }
}

void PromiseNode::OnReadyEvent::arm() {
  KJ_ASSERT(event != _kJ_ALREADY_READY, "arm() should only be called once");

  if (event != nullptr) {
    // A promise resolved and an event is already waiting on it.  In this case, arm in depth-first
    // order so that the event runs immediately after the current one.  This way, chained promises
    // execute together for better cache locality and lower latency.
    event->armDepthFirst();
  }

  event = _kJ_ALREADY_READY;
}

void PromiseNode::OnReadyEvent::armBreadthFirst() {
  KJ_ASSERT(event != _kJ_ALREADY_READY, "armBreadthFirst() should only be called once");

  if (event != nullptr) {
    // A promise resolved and an event is already waiting on it.
    event->armBreadthFirst();
  }

  event = _kJ_ALREADY_READY;
}

bool PromiseNode::OnReadyEvent::armed() const {
  return event == _kJ_ALREADY_READY;
}

// -------------------------------------------------------------------

ImmediatePromiseNodeBase::ImmediatePromiseNodeBase() {}
ImmediatePromiseNodeBase::~ImmediatePromiseNodeBase() noexcept(false) {}

void ImmediatePromiseNodeBase::onReady(Event* event) noexcept {
  if (event) event->armBreadthFirst();
}

void ImmediatePromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // Maybe returning the address of get() will give us a function name with meaningful type
  // information.
  builder.add(getMethodStartAddress(implicitCast<PromiseNode&>(*this), &PromiseNode::get));
}

ImmediateBrokenPromiseNode::ImmediateBrokenPromiseNode(Exception&& exception)
    : exception(kj::mv(exception)) {}

void ImmediateBrokenPromiseNode::destroy() { freePromise(this); }

void ImmediateBrokenPromiseNode::get(ExceptionOrValue& output) noexcept {
  output.exception = kj::mv(exception);
}

// -------------------------------------------------------------------

AttachmentPromiseNodeBase::AttachmentPromiseNodeBase(OwnPromiseNode&& dependencyParam)
    : dependency(kj::mv(dependencyParam)) {
  dependency->setSelfPointer(&dependency);
}

void AttachmentPromiseNodeBase::onReady(Event* event) noexcept {
  dependency->onReady(event);
}

void AttachmentPromiseNodeBase::get(ExceptionOrValue& output) noexcept {
  dependency->get(output);
}

void AttachmentPromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  dependency->tracePromise(builder, stopAtNextEvent);

  // TODO(debug): Maybe use KJ_CALLING_ADDRESS() to get the locations that called fork() and
  //   addBranch()?
}

void AttachmentPromiseNodeBase::dropDependency() {
  dependency = nullptr;
}

// -------------------------------------------------------------------

TransformPromiseNodeBase::TransformPromiseNodeBase(
    OwnPromiseNode&& dependencyParam, void* continuationTracePtr)
    : dependency(kj::mv(dependencyParam)), continuationTracePtr(continuationTracePtr) {
  dependency->setSelfPointer(&dependency);
}

void TransformPromiseNodeBase::onReady(Event* event) noexcept {
  dependency->onReady(event);
}

void TransformPromiseNodeBase::get(ExceptionOrValue& output) noexcept {
  KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
    getImpl(output);
    dropDependency();
  })) {
    output.addException(kj::mv(exception));
  }
}

void TransformPromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // Note that we null out the dependency just before calling our own continuation, which
  // conveniently means that if we're currently executing the continuation when the trace is
  // requested, it won't trace into the obsolete dependency. Nice.
  if (dependency.get() != nullptr) {
    dependency->tracePromise(builder, stopAtNextEvent);
  }

  builder.add(continuationTracePtr);
}

void TransformPromiseNodeBase::dropDependency() {
  dependency = nullptr;
}

void TransformPromiseNodeBase::getDepResult(ExceptionOrValue& output) {
  dependency->get(output);
  KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
    dependency = nullptr;
  })) {
    output.addException(kj::mv(exception));
  }

  KJ_IF_SOME(e, output.exception) {
    e.addTrace(continuationTracePtr);
  }
}

// -------------------------------------------------------------------

SelfCancelableTransformBase::SelfCancelableTransformBase(
    OwnPromiseNode&& inputParam, ExceptionOrValue& resultRef, void* continuationTracePtr,
    SourceLocation location)
    : Event(location), input(kj::mv(inputParam)), resultRef(resultRef),
      continuationTracePtr(continuationTracePtr) {
  input->setSelfPointer(&input);
}

OwnPromiseNode SelfCancelableTransformBase::start(
    Own<SelfCancelableTransformBase, PromiseDisposer> self) {
  self->listen();
  return OwnPromiseNode(&self.disown<PromiseDisposer>()->output);
}

void SelfCancelableTransformBase::listen() {
  input->onReady(this);
}

void SelfCancelableTransformBase::abandon() {
  if (state == FIRING) {
    // The continuation is on the stack, so fire() has to destroy the event. Forget the consumer's
    // event now, since the consumer is about to be destroyed while the continuation can still
    // request a trace.
    state = CANCELED;
    output.onReadyEvent.init(nullptr);
  } else {
    PromiseDisposer::dispose(this);
  }
}

void SelfCancelableTransformBase::getInput(ExceptionOrValue& output) {
  input->get(output);
  KJ_TRY {
    input = nullptr;
  } KJ_CATCH(exception) {
    output.addException(kj::mv(exception));
  }

  KJ_IF_SOME(e, output.exception) {
    e.addTrace(continuationTracePtr);
  }
}

void SelfCancelableTransformBase::cancelInput() {
  if (input.get() != nullptr) {
    // Destroying the input can run application code which runs the event loop. If the input was
    // already ready, this event is in the queue, so remove it first.
    input->onReady(nullptr);
    disarm();
    input = nullptr;
  }
}

void SelfCancelableTransformBase::fire() {
  state = FIRING;
  run();

  if (state == CANCELED) {
    // Nobody is left to receive the result. A value is simply dropped, but an exception gets
    // logged, since no handler will ever see it.
    KJ_IF_SOME(exception, resultRef.exception) {
      KJ_LOG(ERROR, "canceled thenSelfCancelable() discarded an exception", exception);
    }
    permitSelfDestruction();
    KJ_TRY {
      PromiseDisposer::dispose(this);
    } KJ_CATCH(exception) {
      KJ_LOG(ERROR, "exception destroying canceled thenSelfCancelable() continuation", exception);
    }
  } else {
    state = COMPLETE;
    output.onReadyEvent.arm();
  }
}

void SelfCancelableTransformBase::traceEvent(TraceBuilder& builder) {
  if (input.get() != nullptr) {
    input->tracePromise(builder, true);
  }
  builder.add(continuationTracePtr);
  output.onReadyEvent.traceEvent(builder);
}

void SelfCancelableTransformBase::Output::destroy() {
  self.abandon();
}

void SelfCancelableTransformBase::Output::tracePromise(
    TraceBuilder& builder, bool stopAtNextEvent) {
  if (stopAtNextEvent) return;
  if (self.input.get() != nullptr) {
    self.input->tracePromise(builder, stopAtNextEvent);
  }
  builder.add(self.continuationTracePtr);
}

// -------------------------------------------------------------------

ForkBranchBase::ForkBranchBase(OwnForkHubBase&& hubParam): hub(kj::mv(hubParam)) {
  if (hub->tailBranch == nullptr) {
    onReadyEvent.arm();
  } else {
    // Insert into hub's linked list of branches.
    prevPtr = hub->tailBranch;
    *prevPtr = this;
    next = nullptr;
    hub->tailBranch = &next;
  }
}

ForkBranchBase::~ForkBranchBase() noexcept(false) {
  if (prevPtr != nullptr) {
    // Remove from hub's linked list of branches.
    *prevPtr = next;
    (next == nullptr ? hub->tailBranch : next->prevPtr) = prevPtr;
  }
}

void ForkBranchBase::hubReady() noexcept {
  onReadyEvent.arm();
}

void ForkBranchBase::releaseHub(ExceptionOrValue& output) {
  KJ_IF_SOME(exception, kj::runCatchingExceptions([this]() {
    hub = nullptr;
  })) {
    output.addException(kj::mv(exception));
  }
}

void ForkBranchBase::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void ForkBranchBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  if (stopAtNextEvent) return;

  if (hub.get() != nullptr && hub->inner.get() != nullptr) {
    hub->inner->tracePromise(builder, false);
  }

  // TODO(debug): Maybe use KJ_CALLING_ADDRESS() to get the locations that called fork() and
  //   addBranch()?
}

// -------------------------------------------------------------------

ForkHubBase::ForkHubBase(OwnPromiseNode&& innerParam, ExceptionOrValue& resultRef,
                         SourceLocation location)
    : Event(location), inner(kj::mv(innerParam)), resultRef(resultRef) {
  inner->setSelfPointer(&inner);
  inner->onReady(this);
}

void ForkHubBase::fire() {
  // Dependency is ready.  Fetch its result and then delete the node.
  inner->get(resultRef);
  KJ_IF_SOME(exception, kj::runCatchingExceptions([this]() {
    inner = nullptr;
  })) {
    resultRef.addException(kj::mv(exception));
  }

  for (auto branch = headBranch; branch != nullptr; branch = branch->next) {
    branch->hubReady();
    *branch->prevPtr = nullptr;
    branch->prevPtr = nullptr;
  }
  *tailBranch = nullptr;

  // Indicate that the list is no longer active.
  tailBranch = nullptr;
}

void ForkHubBase::traceEvent(TraceBuilder& builder) {
  if (inner.get() != nullptr) {
    inner->tracePromise(builder, true);
  }

  if (headBranch != nullptr) {
    // We'll trace down the first branch, I guess.
    headBranch->onReadyEvent.traceEvent(builder);
  }
}

// -------------------------------------------------------------------

ChainPromiseNode::ChainPromiseNode(OwnPromiseNode innerParam, SourceLocation location)
    : Event(location), state(STEP1), inner(kj::mv(innerParam)) {
  inner->setSelfPointer(&inner);
  inner->onReady(this);
}

ChainPromiseNode::~ChainPromiseNode() noexcept(false) {}

void ChainPromiseNode::destroy() { freePromise(this); }

void ChainPromiseNode::onReady(Event* event) noexcept {
  switch (state) {
    case STEP1:
      onReadyEvent = event;
      return;
    case STEP2:
      inner->onReady(event);
      return;
  }
  KJ_UNREACHABLE;
}

void ChainPromiseNode::setSelfPointer(OwnPromiseNode* selfPtr) noexcept {
  if (state == STEP2) {
    *selfPtr = kj::mv(inner);  // deletes this!
    selfPtr->get()->setSelfPointer(selfPtr);
  } else {
    this->selfPtr = selfPtr;
  }
}

void ChainPromiseNode::get(ExceptionOrValue& output) noexcept {
  KJ_REQUIRE(state == STEP2);
  return inner->get(output);
}

void ChainPromiseNode::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  if (stopAtNextEvent && state == STEP1) {
    // In STEP1, we are an Event -- when the inner node resolves, it will arm *this* object.
    // In STEP2, we are not an Event -- when the inner node resolves, it directly arms our parent
    // event.
    return;
  }

  inner->tracePromise(builder, stopAtNextEvent);
}

void ChainPromiseNode::fire() {
  KJ_REQUIRE(state != STEP2);

  static_assert(sizeof(Promise<int>) == sizeof(PromiseBase),
      "This code assumes Promise<T> does not add any new members to PromiseBase.");

  ExceptionOr<PromiseBase> intermediate;
  inner->get(intermediate);

  KJ_IF_SOME(exception, kj::runCatchingExceptions([this]() {
    inner = nullptr;
  })) {
    intermediate.addException(kj::mv(exception));
  }

  KJ_IF_SOME(exception, intermediate.exception) {
    // There is an exception.  If there is also a value, delete it.
    kj::runCatchingExceptions([&]() { intermediate.value = kj::none; });
    // Now set step2 to a rejected promise.
    inner = allocPromise<ImmediateBrokenPromiseNode>(kj::mv(exception));
  } else KJ_IF_SOME(value, intermediate.value) {
    // There is a value and no exception.  The value is itself a promise.  Adopt it as our
    // step2.
    inner = _::PromiseNode::from(kj::mv(value));
  } else {
    // We can only get here if inner->get() returned neither an exception nor a
    // value, which never actually happens.
    KJ_FAIL_ASSERT("Inner node returned empty value.");
  }
  state = STEP2;

  if (selfPtr != nullptr) {
    // Hey, we can shorten the chain here.
    auto chain = selfPtr->downcast<ChainPromiseNode>();
    // self will be destroyed on scope exit.
    chain->permitSelfDestruction();

    *selfPtr = kj::mv(inner);
    selfPtr->get()->setSelfPointer(selfPtr);
    if (onReadyEvent != nullptr) {
      selfPtr->get()->onReady(onReadyEvent);
    }
  } else {
    inner->setSelfPointer(&inner);
    if (onReadyEvent != nullptr) {
      inner->onReady(onReadyEvent);
    }
  }
}

void ChainPromiseNode::traceEvent(TraceBuilder& builder) {
  switch (state) {
    case STEP1:
      if (inner.get() != nullptr) {
        inner->tracePromise(builder, true);
      }
      if (!builder.full() && onReadyEvent != nullptr) {
        onReadyEvent->traceEvent(builder);
      }
      break;
    case STEP2:
      // This probably never happens -- a trace being generated after the meat of fire() already
      // executed. If it does, though, we probably can't do anything here. We don't know if
      // `onReadyEvent` is still valid because we passed it on to the phase-2 promise, and tracing
      // just `inner` would probably be confusing. Let's just do nothing.
      break;
  }
}

// -------------------------------------------------------------------

ExclusiveJoinPromiseNode::ExclusiveJoinPromiseNode(
    OwnPromiseNode left, OwnPromiseNode right, SourceLocation location)
    : left(*this, kj::mv(left), location), right(*this, kj::mv(right), location) {}

ExclusiveJoinPromiseNode::~ExclusiveJoinPromiseNode() noexcept(false) {}

void ExclusiveJoinPromiseNode::destroy() { freePromise(this); }

void ExclusiveJoinPromiseNode::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void ExclusiveJoinPromiseNode::get(ExceptionOrValue& output) noexcept {
  KJ_REQUIRE(left.get(output) || right.get(output), "get() called before ready.");
}

void ExclusiveJoinPromiseNode::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // TODO(debug): Maybe use KJ_CALLING_ADDRESS() to get the locations that called
  //   exclusiveJoin()?

  if (stopAtNextEvent) return;

  // Trace the left branch I guess.
  if (left.dependency.get() != nullptr) {
    left.dependency->tracePromise(builder, false);
  } else if (right.dependency.get() != nullptr) {
    right.dependency->tracePromise(builder, false);
  }
}

ExclusiveJoinPromiseNode::Branch::Branch(
    ExclusiveJoinPromiseNode& joinNode, OwnPromiseNode dependencyParam, SourceLocation location)
    : Event(location), joinNode(joinNode), dependency(kj::mv(dependencyParam)) {
  dependency->setSelfPointer(&dependency);
  dependency->onReady(this);
}

ExclusiveJoinPromiseNode::Branch::~Branch() noexcept(false) {}

bool ExclusiveJoinPromiseNode::Branch::get(ExceptionOrValue& output) {
  if (dependency) {
    dependency->get(output);
    return true;
  } else {
    return false;
  }
}

void ExclusiveJoinPromiseNode::Branch::fire() {
  if (dependency) {
    // Cancel the branch that didn't return first.  Ignore exceptions caused by cancellation.
    if (this == &joinNode.left) {
      kj::runCatchingExceptions([&]() { joinNode.right.dependency = nullptr; });
    } else {
      kj::runCatchingExceptions([&]() { joinNode.left.dependency = nullptr; });
    }

    joinNode.onReadyEvent.arm();
  } else {
    // The other branch already fired, and this branch was canceled. It's possible for both
    // branches to fire if both were armed simultaneously.
  }
}

void ExclusiveJoinPromiseNode::Branch::traceEvent(TraceBuilder& builder) {
  if (dependency.get() != nullptr) {
    dependency->tracePromise(builder, true);
  }
  joinNode.onReadyEvent.traceEvent(builder);
}

// -------------------------------------------------------------------

ArrayJoinPromiseNodeBase::ArrayJoinPromiseNodeBase(
    Array<OwnPromiseNode> promises, ExceptionOrValue* resultParts, size_t partSize,
    SourceLocation location, ArrayJoinBehavior joinBehavior)
    : joinBehavior(joinBehavior), countLeft(promises.size()) {
  // Make the branches.
  auto builder = heapArrayBuilder<Branch>(promises.size());
  for (uint i: indices(promises)) {
    ExceptionOrValue& output = *reinterpret_cast<ExceptionOrValue*>(
        reinterpret_cast<byte*>(resultParts) + i * partSize);
    builder.add(*this, kj::mv(promises[i]), output, location);
  }
  branches = builder.finish();

  if (branches.size() == 0) {
    onReadyEvent.arm();
  }
}
ArrayJoinPromiseNodeBase::~ArrayJoinPromiseNodeBase() noexcept(false) {}

void ArrayJoinPromiseNodeBase::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void ArrayJoinPromiseNodeBase::get(ExceptionOrValue& output) noexcept {
  for (auto& branch: branches) {
    if (joinBehavior == ArrayJoinBehavior::LAZY) {
      // This implements `joinPromises()`'s lazy evaluation semantics.
      branch.dependency->get(branch.output);
    }

    // If any of the elements threw exceptions, propagate them.
    KJ_IF_SOME(exception, branch.output.exception) {
      output.addException(kj::mv(exception));
    }
  }

  // We either failed fast, or waited for all promises.
  KJ_DASSERT(countLeft == 0 || output.exception != kj::none);

  if (output.exception == kj::none) {
    // No errors.  The template subclass will need to fill in the result.
    getNoError(output);
  }
}

void ArrayJoinPromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // TODO(debug): Maybe use KJ_CALLING_ADDRESS() to get the locations that called
  //   joinPromises()?

  if (stopAtNextEvent) return;

  // Trace the first branch I guess.
  if (branches != nullptr) {
    branches[0].dependency->tracePromise(builder, false);
  }
}

ArrayJoinPromiseNodeBase::Branch::Branch(
    ArrayJoinPromiseNodeBase& joinNode, OwnPromiseNode dependencyParam, ExceptionOrValue& output,
    SourceLocation location)
    : Event(location), joinNode(joinNode), dependency(kj::mv(dependencyParam)), output(output) {
  dependency->setSelfPointer(&dependency);
  dependency->onReady(this);
}

ArrayJoinPromiseNodeBase::Branch::~Branch() noexcept(false) {}

void ArrayJoinPromiseNodeBase::Branch::fire() {
  if (--joinNode.countLeft == 0 && !joinNode.armed) {
    joinNode.onReadyEvent.arm();
    joinNode.armed = true;
  }

  if (joinNode.joinBehavior == ArrayJoinBehavior::EAGER) {
    // This implements `joinPromisesFailFast()`'s eager-evaluation semantics.
    dependency->get(output);
    if (output.exception != kj::none && !joinNode.armed) {
      joinNode.onReadyEvent.arm();
      joinNode.armed = true;
    }
  }
}

void ArrayJoinPromiseNodeBase::Branch::traceEvent(TraceBuilder& builder) {
  dependency->tracePromise(builder, true);
  joinNode.onReadyEvent.traceEvent(builder);
}

ArrayJoinPromiseNode<void>::ArrayJoinPromiseNode(
    Array<OwnPromiseNode> promises, Array<ExceptionOr<_::Void>> resultParts,
    SourceLocation location, ArrayJoinBehavior joinBehavior)
    : ArrayJoinPromiseNodeBase(kj::mv(promises), resultParts.begin(), sizeof(ExceptionOr<_::Void>),
                               location, joinBehavior),
      resultParts(kj::mv(resultParts)) {}

ArrayJoinPromiseNode<void>::~ArrayJoinPromiseNode() {}

void ArrayJoinPromiseNode<void>::destroy() { freePromise(this); }

void ArrayJoinPromiseNode<void>::getNoError(ExceptionOrValue& output) noexcept {
  output.as<_::Void>() = _::Void();
}

RaceSuccessfulPromiseNodeBase::RaceSuccessfulPromiseNodeBase(
    Array<OwnPromiseNode> promises, ExceptionOrValue &output,
    SourceLocation location)
    : output(output), countLeft(promises.size()) {
  // Make the branches.
  auto builder = heapArrayBuilder<Branch>(promises.size());
  for (uint i : indices(promises)) {
    builder.add(*this, kj::mv(promises[i]), location);
  }
  branches = builder.finish();

  if (branches.size() == 0) {
    onReadyEvent.arm();
  }
}
RaceSuccessfulPromiseNodeBase::~RaceSuccessfulPromiseNodeBase() noexcept(
    false) {}

void RaceSuccessfulPromiseNodeBase::onReady(Event *event) noexcept {
  onReadyEvent.init(event);
}

void RaceSuccessfulPromiseNodeBase::get(ExceptionOrValue &output) noexcept {
  KJ_IF_SOME(exception, this->output.exception) {
    output.addException(kj::mv(exception));
  } else {
    getNoError(output);
  }
}

void RaceSuccessfulPromiseNodeBase::tracePromise(TraceBuilder &builder,
                                                 bool stopAtNextEvent) {
  if (stopAtNextEvent)
    return;

  // Trace the first branch I guess.
  if (branches != nullptr) {
    branches[0].promise->tracePromise(builder, false);
  }
}

RaceSuccessfulPromiseNodeBase::Branch::Branch(
    RaceSuccessfulPromiseNodeBase &parent, OwnPromiseNode dependencyParam,
    SourceLocation location)
    : Event(location), parent(parent), promise(kj::mv(dependencyParam)) {
  promise->setSelfPointer(&promise);
  promise->onReady(this);
}

RaceSuccessfulPromiseNodeBase::Branch::~Branch() noexcept(false) {}

void RaceSuccessfulPromiseNodeBase::Branch::fire() {
  if (parent.armed) {
    // the parent node has already received the value, no need to bother with
    // anything
    return;
  }

  auto count = --parent.countLeft;
  // This is either the first fire() or all previous ones have failed.
  // In such case we need to clear the previous exception.
  parent.output.exception = kj::none;
  promise->get(parent.output);

  if (parent.output.exception == kj::none) {
    // our promise was successful

    // cancel the others, ignore errors caused by cancellations
    for (auto& otherBranch: parent.branches) {
      if (this != &otherBranch) {
        kj::runCatchingExceptions([&]() { otherBranch.promise = nullptr; });
      }
    }
  }

  if (parent.output.exception == kj::none || count == 0) {
    // we're either successful or the only one left, trigger the parent
    parent.armed = true;
    parent.onReadyEvent.arm();
  }
}

void RaceSuccessfulPromiseNodeBase::Branch::traceEvent(TraceBuilder &builder) {
  promise->tracePromise(builder, true);
  parent.onReadyEvent.traceEvent(builder);
}

RaceSuccessfulPromiseNode<void>::RaceSuccessfulPromiseNode(
    Array<OwnPromiseNode> promises, SourceLocation location)
    : RaceSuccessfulPromiseNodeBase(kj::mv(promises), output, location) {}

}  // namespace _ (private)

Promise<void> joinPromises(Array<Promise<void>>&& promises, SourceLocation location) {
  return _::PromiseNode::to<Promise<void>>(_::allocPromise<_::ArrayJoinPromiseNode<void>>(
      KJ_MAP(p, promises) { return _::PromiseNode::from(kj::mv(p)); },
      heapArray<_::ExceptionOr<_::Void>>(promises.size()), location,
      _::ArrayJoinBehavior::LAZY));
}

Promise<void> joinPromisesFailFast(Array<Promise<void>>&& promises, SourceLocation location) {
  return _::PromiseNode::to<Promise<void>>(_::allocPromise<_::ArrayJoinPromiseNode<void>>(
      KJ_MAP(p, promises) { return _::PromiseNode::from(kj::mv(p)); },
      heapArray<_::ExceptionOr<_::Void>>(promises.size()), location,
      _::ArrayJoinBehavior::EAGER));
}

Promise<void> yield() {
  class YieldPromiseNode final: public _::PromiseNode {
  public:
    void destroy() override {}

    void onReady(_::Event* event) noexcept override {
      if (event) event->armBreadthFirst();
    }
    void get(_::ExceptionOrValue& output) noexcept override {
      output.as<_::Void>() = _::Void();
    }
    void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {
      builder.add(reinterpret_cast<void*>(&kj::yield));
    }
  };

  static YieldPromiseNode NODE;
  return _::PromiseNode::to<Promise<void>>(_::OwnPromiseNode(&NODE));
}

Promise<void> yieldDepthFirst() {
  class YieldDepthFirstPromiseNode final: public _::PromiseNode {
  public:
    void destroy() override {}

    void onReady(_::Event* event) noexcept override {
      if (event) event->armDepthFirst();
    }
    void get(_::ExceptionOrValue& output) noexcept override {
      output.as<_::Void>() = _::Void();
    }
    void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {
      builder.add(reinterpret_cast<void*>(&kj::yieldDepthFirst));
    }
  };

  static YieldDepthFirstPromiseNode NODE;
  return _::PromiseNode::to<Promise<void>>(_::OwnPromiseNode(&NODE));
}

Promise<void> yieldUntilQueueEmpty() {
  class YieldUntilQueueEmptyPromiseNode final: public _::PromiseNode {
  public:
    void destroy() override {}

    void onReady(_::Event* event) noexcept override {
      if (event) event->armLast();
    }
    void get(_::ExceptionOrValue& output) noexcept override {
      output.as<_::Void>() = _::Void();
    }
    void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {
      builder.add(reinterpret_cast<void*>(&kj::yieldUntilQueueEmpty));
    }
  };

  static YieldUntilQueueEmptyPromiseNode NODE;
  return _::PromiseNode::to<Promise<void>>(_::OwnPromiseNode(&NODE));
}

Promise<void> yieldUntilWouldSleep() {
  class YieldUntilWouldSleepPromiseNode final: public _::PromiseNode {
  public:
    void destroy() override {}

    void onReady(_::Event* event) noexcept override {
      if (event) event->armWhenWouldSleep();
    }
    void get(_::ExceptionOrValue& output) noexcept override {
      output.as<_::Void>() = _::Void();
    }
    void tracePromise(_::TraceBuilder& builder, bool stopAtNextEvent) override {
      builder.add(reinterpret_cast<void*>(&kj::yieldUntilWouldSleep));
    }
  };

  static YieldUntilWouldSleepPromiseNode NODE;
  return _::PromiseNode::to<Promise<void>>(_::OwnPromiseNode(&NODE));
}

namespace _ {  // (private)

// -------------------------------------------------------------------

EagerPromiseNodeBase::EagerPromiseNodeBase(
    OwnPromiseNode&& dependencyParam, ExceptionOrValue& resultRef, SourceLocation location)
    : Event(location), dependency(kj::mv(dependencyParam)), resultRef(resultRef) {
  dependency->setSelfPointer(&dependency);
  dependency->onReady(this);
}

void EagerPromiseNodeBase::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void EagerPromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // TODO(debug): Maybe use KJ_CALLING_ADDRESS() to get the locations that called
  //   eagerlyEvaluate()? But note that if a non-null exception handler was passed to it, that
  //   creates a TransformPromiseNode which will report the location anyhow.

  if (stopAtNextEvent) return;
  if (dependency.get() != nullptr) {
    dependency->tracePromise(builder, stopAtNextEvent);
  }
}

void EagerPromiseNodeBase::traceEvent(TraceBuilder& builder) {
  if (dependency.get() != nullptr) {
    dependency->tracePromise(builder, true);
  }
  onReadyEvent.traceEvent(builder);
}

void EagerPromiseNodeBase::fire() {
  dependency->get(resultRef);
  KJ_IF_SOME(exception, kj::runCatchingExceptions([this]() {
    dependency = nullptr;
  })) {
    resultRef.addException(kj::mv(exception));
  }

  onReadyEvent.arm();
}

// -------------------------------------------------------------------

void AdapterPromiseNodeBase::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void AdapterPromiseNodeBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  // Maybe returning the address of get() will give us a function name with meaningful type
  // information.
  builder.add(getMethodStartAddress(implicitCast<PromiseNode&>(*this), &PromiseNode::get));
}

void END_FULFILLER_STACK_START_LISTENER_STACK() {}
// Dummy symbol used when reporting how a PromiseFulfiller was destroyed without fulfilling the
// promise. We end up combining two stack traces into one and we use this as a separator.

void WeakFulfillerBase::disposeImpl(void* pointer) const {
  if (inner == nullptr) {
    // Already detached.
    delete this;
  } else {
    if (inner->isWaiting()) {
      // Let's find out if there's an exception being thrown. If so, we'll use it to reject the
      // promise.
      inner->reject(getDestructionReason(
          reinterpret_cast<void*>(&END_FULFILLER_STACK_START_LISTENER_STACK),
          kj::Exception::Type::FAILED, __FILE__, __LINE__,
          "PromiseFulfiller was destroyed without fulfilling the promise."_kj));
    }
    inner = nullptr;
  }
}

}  // namespace _ (private)

// -------------------------------------------------------------------

namespace _ {  // (private)

Promise<void> IdentityFunc<Promise<void>>::operator()() const { return READY_NOW; }

}  // namespace _ (private)

// -------------------------------------------------------------------

namespace _ {  // (private)

CoroutineBase::CoroutineBase(stdcoro::coroutine_handle<> coroutine, SourceLocation location)
    : Event(location),
      coroutine(coroutine) {}
CoroutineBase::~CoroutineBase() noexcept(false) {
  readMaybe(maybeDisposalResults)->destructorRan = true;
}

bool UnwindAwareCoroutineBase::isUnwinding() const {
  return UnwindDetector::uncaughtExceptionCount() > uncaughtCountAtEntry;
}

void CoroutineBase::unhandledExceptionImpl(ExceptionOrValue& resultRef) {
  // Pretty self-explanatory, we propagate the exception to the promise which owns us, unless
  // we're being destroyed, in which case we propagate it back to our disposer. Note that all
  // unhandled exceptions end up here, not just ones after the first co_await.

  auto exception = getCaughtExceptionAsKj();

  KJ_IF_SOME(disposalResults, maybeDisposalResults) {
    // Exception during coroutine destruction.
    if (!isDone()) {
      // do not report destructor exception during cancellation.
      return;
    }

    // Record only the first one.
    if (disposalResults.exception == kj::none) {
      disposalResults.exception = kj::mv(exception);
    }
  } else {
    resultRef.addException(kj::mv(exception));
    if (!onReadyEvent.armed()) {
      // Exception during coroutine execution.
      onReadyEvent.arm();
    }
    // Otherwise this is an exception during during coroutine frame-unwind
    // in-between co_return and final_suspend().
  }
}

void CoroutineBase::onReady(Event* event) noexcept {
  onReadyEvent.init(event);
}

void CoroutineBase::tracePromise(TraceBuilder& builder, bool stopAtNextEvent) {
  if (stopAtNextEvent) return;

  KJ_IF_SOME(promise, promiseNodeForTrace) {
    promise->tracePromise(builder, stopAtNextEvent);
  }

  // Maybe returning the address of coroutine() will give us a function name with meaningful type
  // information. (Narrator: It doesn't.)
  builder.add(GetFunctorStartAddress<>::apply(coroutine));
};

void CoroutineBase::fire() {
  // Call PromiseAwaiter::await_resume() and proceed with the coroutine. Note that this will not
  // destroy the coroutine if control flows off the end of it, because we return suspend_always()
  // from final_suspend().
  //
  // It's tempting to arrange to check for exceptions right now and reject the promise that owns
  // us without resuming the coroutine, which would save us from throwing an exception when we
  // already know where it's going. But, we don't really know: the `co_await` might be in a
  // try-catch block, so we have no choice but to resume and throw later.

  coroutine.resume();
}

void UnwindAwareCoroutineBase::fire() {
  uncaughtCountAtEntry = UnwindDetector::uncaughtExceptionCount();
  CoroutineBase::fire();
}

void SelfCancelableCoroutineState::afterFire(CoroutineBase& coroutine) {
  if (state == CANCELED) {
    // The coroutine is suspended again, at a `co_await` or at its end, so its frame can be
    // destroyed now. Nobody is left to receive an exception it may have ended with.
    KJ_IF_SOME(exception, result->exception) {
      KJ_LOG(ERROR, "canceled self-cancelable coroutine discarded an exception", exception);
    }
    coroutine.permitSelfDestruction();
    KJ_TRY {
      coroutine.CoroutineBase::destroy();
    } KJ_CATCH(exception) {
      KJ_LOG(ERROR, "exception destroying canceled self-cancelable coroutine", exception);
    }
  } else {
    state = SUSPENDED;
  }
}

bool SelfCancelableCoroutineState::deferDestroy(CoroutineBase& coroutine) {
  if (state != RUNNING) return false;

  // The coroutine body is on the stack, so afterFire() has to destroy the frame. Forget the
  // consumer's event, since the consumer is about to be destroyed.
  state = CANCELED;
  coroutine.onReadyEvent.init(nullptr);

  // An awaiter only skips suspension for a coroutine that has suspended before. Make the next
  // `co_await` suspend even if the promise it awaits is ready.
  coroutine.hasSuspendedAtLeastOnce = false;
  return true;
}

void CoroutineBase::traceEvent(TraceBuilder& builder) {
  KJ_IF_SOME(promise, promiseNodeForTrace) {
    promise->tracePromise(builder, true);
  }

  // Maybe returning the address of coroutine() will give us a function name with meaningful type
  // information. (Narrator: It doesn't.)
  builder.add(GetFunctorStartAddress<>::apply(coroutine));

  onReadyEvent.traceEvent(builder);
}

void CoroutineBase::destroy() {
  // Called by PromiseDisposer to delete the object. Basically a wrapper around coroutine.destroy()
  // with some stuff to propagate exceptions appropriately.

  // Objects in the coroutine frame might throw from their destructors, so unhandled_exception()
  // will need some way to communicate those exceptions back to us. Separately, we also want
  // confirmation that our own ~Coroutine() destructor ran. To solve this, we put a
  // DisposalResults object on the stack and set a pointer to it in the Coroutine object. This
  // indicates to unhandled_exception() and ~Coroutine() where to store the results of the
  // destruction operation.
  DisposalResults disposalResults;
  maybeDisposalResults = &disposalResults;

  do {
    // Clang's implementation of Coroutines does not destroy the Coroutine object or deallocate the
    // coroutine frame if a destructor of an object on the frame threw an exception. This is despite
    // the fact that it delivered the exception to _us_ via unhandled_exception(). Anyway, it
    // appears we can work around this by running coroutine.destroy() a second time.
    //
    // On Clang, `disposalResults.exception != kj::none` implies `!disposalResults.destructorRan`.
    // We could optimize out the separate `destructorRan` flag if we verify that other compilers
    // behave the same way.
    coroutine.destroy();
  } while (!disposalResults.destructorRan);

  // WARNING: `this` is now a dangling pointer.

  KJ_IF_SOME(exception, disposalResults.exception) {
    if (UnwindDetector::uncaughtExceptionCount() == 0) {
      // Technically this does not equal the `UnwindDetector` logic,
      // but this behaviour will never lead to trouble, is almost always true on practice
      // (only coroutines _created_ during unwind could notice a difference in behaviour),
      // and, more importantly, much faster.
      kj::throwException(kj::mv(exception));
    } else {
      // An exception is already unwinding the stack, so throwing this secondary exception would
      // call std::terminate().
    }
  }
}

PromiseAwaiterBase::PromiseAwaiterBase(CoroutineBase& coroutine, OwnPromiseNode&& node)
    : coroutine(coroutine), node(kj::mv(node)) {}
PromiseAwaiterBase::~PromiseAwaiterBase() noexcept(false) {
  if (KJ_UNLIKELY(node.get() != nullptr)) {
    // Cancellation of a suspended awaiter.

    // Make sure it's safe to generate an async stack trace between now and when the Coroutine is
    // destroyed.
    coroutine.clearPromiseNodeForTrace();

    try {
      node = nullptr;
    } catch (...) {
      // Ignore exceptions that happen during co_await cancellation: most likely it happens in the
      // error path already, and there is not much for the user to do if cancellation fails.
    }
  }
}

void PromiseAwaiterBase::awaitResumeImpl(ExceptionOrValue& result, void* awaitedAt) {
  coroutine.clearPromiseNodeForTrace();

  node->get(result);

  try {
    node = nullptr;
  } catch (...) {
    result.addException(getCaughtExceptionAsKj());
  }

  KJ_IF_SOME(exception, result.exception) {
    // Manually extend the stack trace with the instruction address where the co_await occurred.
    exception.addTrace(awaitedAt);

    // Pass kj::maxValue for ignoreCount here so that `throwException()` doesn't try to
    // extend the stack trace. There's no point in extending the trace beyond the single frame we
    // added above, as the rest of the trace will always be async framework stuff that no one wants
    // to see.
    kj::throwException(kj::mv(exception), kj::maxValue);
  }
}

bool PromiseAwaiterBase::awaitSuspendImpl() {
  node->setSelfPointer(&node);
  node->onReady(&coroutine);

  if (coroutine.canImmediatelyResume()) {
    // The result is immediately ready and this coroutine is running on the event loop's stack, not
    // a user code stack. Let's cancel our event and immediately resume. It's important that we
    // don't perform this optimization if this is the first suspension, because our caller may
    // depend on running code before this promise's continuations fire.
    coroutine.disarm();

    // We can resume ourselves by returning false. This accomplishes the same thing as if we had
    // returned true from await_ready().
    return false;
  } else {
    // Otherwise, we must suspend. Store a reference to the OwnPromiseNode we're waiting on for
    // tracing purposes; await_resume() and/or ~PromiseAwaiterBase() will clear it.
    coroutine.setPromiseNodeForTrace(node);

    return true;
  }
}

// ---------------------------------------------------------
// Helpers for coCapture()

void throwMultipleCoCaptureInvocations() {
  KJ_FAIL_REQUIRE("Attempted to invoke CaptureForCoroutine functor multiple times");
}

}  // namespace _ (private)

}  // namespace kj
