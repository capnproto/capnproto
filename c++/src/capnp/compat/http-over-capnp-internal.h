// Copyright (c) 2026 Cloudflare, Inc. and contributors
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

#include <capnp/compat/byte-stream.h>
#include <kj/async-io.h>
#include <kj/debug.h>
#include <kj/refcount.h>

KJ_BEGIN_HEADER

namespace capnp {
namespace _ {

enum class DownEndKind {
  CLOSED_WITH_FRAME,  // Stream ended at a frame boundary after a valid RFC 6455 Close frame.
  HALF_CLOSED,        // Server called end() cleanly without a Close frame.
  ABORTED,            // Stream dropped without end(), mid-frame, or canceled/broken.
};

// Tracks an in-flight outbound operation with zero heap allocations.
// - Increments `*activeCount` (if non-null) once on construction.
// - Disarms moved-from instances so each operation is accounted for exactly once.
// - On destruction without `complete()`, marks `*broken = true` (canceled or failed).
// - Always decrements `*activeCount` (if non-null) once on destruction.
struct OutOpGuard {
  bool* broken;
  kj::uint* activeCount;
  bool completed = false;

  explicit OutOpGuard(bool& broken, kj::uint* activeCount = nullptr)
      : broken(&broken), activeCount(activeCount) {
    if (activeCount != nullptr) {
      ++(*activeCount);
    }
  }
  OutOpGuard(OutOpGuard&& other) noexcept
      : broken(other.broken), activeCount(other.activeCount), completed(other.completed) {
    other.broken = nullptr;
    other.activeCount = nullptr;
    other.completed = true;
  }
  KJ_DISALLOW_COPY(OutOpGuard);
  ~OutOpGuard() noexcept {
    if (activeCount != nullptr) {
      --(*activeCount);
    }
    if (!completed && broken != nullptr) {
      *broken = true;
    }
  }
  void complete() { completed = true; }
};

// Shared holder for an outbound ByteStream `end()` RPC task so callers can wait for `end()` to
// finish even if the `kj::WebSocket` (and its `ByteStreamIoStream`) is destroyed first.
struct SharedEndTask final: public kj::Refcounted {
  kj::Maybe<kj::Promise<void>> task;

  kj::Promise<void> finish() {
    KJ_IF_SOME(t, task) {
      auto owned = kj::mv(t);
      task = kj::none;
      return kj::mv(owned);
    }
    return kj::READY_NOW;
  }
};

// Combines an AsyncInputStream and an ExplicitEndOutputStream into a bidirectional AsyncIoStream
// for kj::newWebSocket(). Peer-abort observation is kept on a separate canceler from local writes
// so calling shutdownWrite() (WebSocket::disconnect()) does not settle an outstanding
// whenWriteDisconnected() / whenAborted() watcher.
class ByteStreamIoStream final: public kj::AsyncIoStream {
public:
  ByteStreamIoStream(kj::Own<kj::AsyncInputStream> inParam,
                     kj::Own<ExplicitEndOutputStream> outParam,
                     kj::Promise<void> peerAbortPromise,
                     kj::Rc<SharedEndTask> sharedEndTask,
                     kj::Maybe<const kj::Maybe<DownEndKind>&> readEndResult = kj::none)
      : in(kj::mv(inParam)), out(kj::mv(outParam)),
        peerAbortFork(peerAbortPromise.fork()),
        sharedEndTask(kj::mv(sharedEndTask)),
        readEndResult(readEndResult) {}

  void abortWrite(kj::Exception&& exception) override {
    writeAborted = true;
    outCanceler.cancel(exception.clone());
    out = kj::none;
    // Release peerAbortFork (which holds a reference to `down` on the server side) so abort()
    // immediately drops the remote `down` capability without waiting for ~ByteStreamIoStream().
    abortWatchCanceler.cancel(kj::mv(exception));
    peerAbortFork = kj::none;
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    KJ_IF_SOME(i, in) {
      return inCanceler.wrap(i->tryRead(buffer, minBytes, maxBytes)
          .then([this](size_t actual) -> kj::Promise<size_t> {
        if (actual == 0 && readEndedWithAbort()) {
          return KJ_EXCEPTION(DISCONNECTED, "peer aborted WebSocket");
        }
        return actual;
      }));
    } else {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket read aborted");
    }
  }

  kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<kj::byte> buffer, size_t minBytes) override {
    KJ_IF_SOME(i, in) {
      KJ_IF_SOME(actual, i->tryReadSync(buffer, minBytes)) {
        if (actual == 0 && readEndedWithAbort()) {
          return kj::none;
        }
        return actual;
      }
      return kj::none;
    } else {
      return kj::none;
    }
  }

  kj::Maybe<uint64_t> tryGetLength() override {
    KJ_IF_SOME(i, in) {
      return i->tryGetLength();
    } else {
      return kj::none;
    }
  }

  kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
    KJ_IF_SOME(i, in) {
      return inCanceler.wrap(i->pumpTo(output, amount)
          .then([this, amount](uint64_t actual) -> kj::Promise<uint64_t> {
        if (actual < amount && readEndedWithAbort()) {
          return KJ_EXCEPTION(DISCONNECTED, "peer aborted WebSocket");
        }
        return actual;
      }));
    } else {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket read aborted");
    }
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::byte> buffer) override {
    KJ_IF_SOME(o, out) {
      return trackOutVoid(o->write(buffer));
    } else {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket write shut down");
    }
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const kj::byte>> pieces) override {
    KJ_IF_SOME(o, out) {
      return trackOutVoid(o->write(pieces));
    } else {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket write shut down");
    }
  }

  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
      kj::AsyncInputStream& input, uint64_t amount) override {
    KJ_IF_SOME(o, out) {
      KJ_IF_SOME(pump, o->tryPumpFrom(input, amount)) {
        return trackOutPump(kj::mv(pump));
      }
    }
    return kj::none;
  }

  kj::Promise<void> whenWriteDisconnected() override {
    KJ_IF_SOME(fork, peerAbortFork) {
      return abortWatchCanceler.wrap(fork.addBranch());
    } else {
      return kj::READY_NOW;
    }
  }

  void shutdownWrite() override {
    outCanceler.cancel("WebSocket write shut down");
    KJ_IF_SOME(o, out) {
      auto owned = kj::mv(o);
      out = kj::none;
      // Only send `end()` when closing cleanly with no canceled or failed write/substream pump;
      // calling `end()` after canceling a borrowed substream (for example when `exclusiveJoin`
      // cancels an active `tryPumpFrom()` before `completeTask` calls `shutdownWrite()`) races
      // with `CapnpToKjStreamAdapter` release and trips "concurrent streaming calls disallowed".
      if (!writeAborted && !outBroken) {
        auto endPromise = owned->end();
        sharedEndTask->task =
            endPromise.attach(kj::mv(owned)).eagerlyEvaluate([](kj::Exception&&) {});
      }
    }
  }

  void abortRead() override {
    inCanceler.cancel("WebSocket read aborted");
    in = kj::none;
  }

  void getsockopt(int level, int option, void* value, kj::uint* length) override {
    KJ_UNIMPLEMENTED("ByteStreamIoStream does not support getsockopt");
  }
  void setsockopt(int level, int option, const void* value, kj::uint length) override {
    KJ_UNIMPLEMENTED("ByteStreamIoStream does not support setsockopt");
  }
  void getsockname(struct sockaddr* addr, kj::uint* length) override {
    KJ_UNIMPLEMENTED("ByteStreamIoStream does not support getsockname");
  }
  void getpeername(struct sockaddr* addr, kj::uint* length) override {
    KJ_UNIMPLEMENTED("ByteStreamIoStream does not support getpeername");
  }
  kj::Maybe<int> getFd() const override { return kj::none; }

private:
  kj::Promise<void> trackOutVoid(kj::Promise<void> promise) {
    return outCanceler.wrap(kj::mv(promise).then([guard = OutOpGuard(outBroken)]() mutable {
      guard.complete();
    }));
  }

  kj::Promise<uint64_t> trackOutPump(kj::Promise<uint64_t> promise) {
    return outCanceler.wrap(kj::mv(promise).then([guard = OutOpGuard(outBroken)](uint64_t n) mutable {
      guard.complete();
      return n;
    }));
  }

  bool readEndedWithAbort() const {
    return readEndResult.map([](const kj::Maybe<DownEndKind>& r) {
      return r == DownEndKind::ABORTED;
    }).orDefault(false);
  }

  kj::Maybe<kj::Own<kj::AsyncInputStream>> in;
  kj::Maybe<kj::Own<ExplicitEndOutputStream>> out;
  kj::Maybe<kj::ForkedPromise<void>> peerAbortFork;
  kj::Rc<SharedEndTask> sharedEndTask;
  kj::Maybe<const kj::Maybe<DownEndKind>&> readEndResult;
  bool writeAborted = false;
  bool outBroken = false;
  // Declared after `in`, `out`, `peerAbortFork`, and `outBroken` so active reads, writes, pumps,
  // and disconnect watches are canceled before the underlying streams and flags are destroyed.
  kj::Canceler inCanceler;
  kj::Canceler outCanceler;
  kj::Canceler abortWatchCanceler;
};

}  // namespace _
}  // namespace capnp

KJ_END_HEADER
