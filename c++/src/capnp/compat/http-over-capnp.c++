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

#include "http-over-capnp.h"
#include "http-over-capnp-internal.h"
#include <kj/debug.h>
#include <kj/sticky-flag.h>
#include <capnp/schema.h>
#include <capnp/message.h>

namespace capnp {

using kj::uint;
using kj::byte;

namespace {

// Computes the server-side CompressionParameters matching kj::HttpServer's MANUAL_COMPRESSION
// negotiation of request and response `Sec-WebSocket-Extensions` headers.
kj::Maybe<kj::CompressionParameters> negotiateManualCompression(
    const kj::HttpHeaders& requestHeaders, const kj::HttpHeaders& responseHeaders) {
#if KJ_HAS_ZLIB
  KJ_IF_SOME(value, responseHeaders.get(kj::HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
    KJ_IF_SOME(manualConfig, kj::_::tryParseExtensionOffers(value)) {
      KJ_IF_SOME(requestOffers, requestHeaders.get(kj::HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
        return kj::_::tryParseAllExtensionOffers(requestOffers, manualConfig);
      }
    }
  }
#endif  // KJ_HAS_ZLIB
  return kj::none;
}

// Encodes server-side `kj::CompressionParameters` onto the wire (server's perspective).
// Paired with `decodeClientCompression()` below, which swaps inbound/outbound for the client side.
void encodeServerCompression(
    const kj::CompressionParameters& c,
    capnp::WebSocketCompressionParameters::Builder comp) {
  comp.setServerNoContextTakeover(c.outboundNoContextTakeover);
  comp.setClientNoContextTakeover(c.inboundNoContextTakeover);
  KJ_IF_SOME(bits, c.outboundMaxWindowBits) {
    comp.setServerMaxWindowBits(static_cast<uint8_t>(bits));
  }
  KJ_IF_SOME(bits, c.inboundMaxWindowBits) {
    comp.setClientMaxWindowBits(static_cast<uint8_t>(bits));
  }
}

kj::Maybe<kj::CompressionParameters> decodeClientCompression(
    capnp::HttpService::ClientRequestContext::StartRawWebSocketParams::Reader params) {
  if (!params.hasCompression()) {
    return kj::none;
  }
#if KJ_HAS_ZLIB
  auto c = params.getCompression();
  uint8_t serverBits = c.getServerMaxWindowBits();
  uint8_t clientBits = c.getClientMaxWindowBits();
  KJ_REQUIRE(serverBits == 0 || (serverBits >= 8 && serverBits <= 15),
      "invalid serverMaxWindowBits in startRawWebSocket()", serverBits);
  KJ_REQUIRE(clientBits == 0 || (clientBits >= 8 && clientBits <= 15),
      "invalid clientMaxWindowBits in startRawWebSocket()", clientBits);
  // Parameters on the wire are from the server's perspective; swap for the client side.
  return kj::CompressionParameters {
    .outboundNoContextTakeover = c.getClientNoContextTakeover(),
    .inboundNoContextTakeover = c.getServerNoContextTakeover(),
    .outboundMaxWindowBits = clientBits == 0 ? kj::Maybe<size_t>(kj::none) : kj::Maybe<size_t>(clientBits),
    .inboundMaxWindowBits = serverBits == 0 ? kj::Maybe<size_t>(kj::none) : kj::Maybe<size_t>(serverBits),
  };
#else
  KJ_FAIL_REQUIRE("raw WebSocket compression is not supported without zlib");
#endif  // KJ_HAS_ZLIB
}

// Owns raw-WebSocket-only client state, down/abort tasks, overload-close, and teardown for a
// `ClientRequestContextImpl` that handled `startRawWebSocket()`. Allocated only on raw upgrades
// so ordinary HTTP and legacy `startWebSocket()` contexts pay no field or teardown complexity.
class RawWebSocketSession {
public:
  explicit RawWebSocketSession(kj::Rc<_::SharedEndTask> upEndTask)
      : upEndTask(kj::mv(upEndTask)) {}

  ~RawWebSocketSession() noexcept(false) {
    cancelTasks();
    KJ_IF_SOME(f, downAbortFulfiller) {
      // Idempotent if finishRawPump() already fulfilled on clean close; otherwise propagates
      // request cancellation to the server's whenAborted() across RPC boundaries.
      f->reject(KJ_EXCEPTION(DISCONNECTED, "request canceled"));
    }
    KJ_IF_SOME(rawDown, maybeRawDownStream) {
      rawDown.cancel();
    }
  }

  void cancelTasks() {
    clientAbortTask = kj::none;
    downPumpTask = kj::none;
  }

  bool hasDownClosedWithFrame() const {
    return rpcWebSocket != kj::none && downEndResult == _::DownEndKind::CLOSED_WITH_FRAME;
  }

  kj::Promise<void> finishDownPump() {
    KJ_IF_SOME(d, downPumpTask) {
      auto promise = kj::mv(d);
      downPumpTask = kj::none;
      return promise;
    } else {
      return kj::READY_NOW;
    }
  }

  kj::Promise<void> drainDownPump() {
    return finishDownPump().catch_([](kj::Exception&&) {});
  }

  kj::Promise<void> finishRawPump(kj::Maybe<kj::Promise<void>> up) {
    auto& rpcWs = *KJ_ASSERT_NONNULL(rpcWebSocket);
    kj::Maybe<kj::Exception> downError;
    KJ_IF_SOME(d, downPumpTask) {
      auto down = kj::mv(d);
      downPumpTask = kj::none;
      KJ_TRY {
        co_await down;
      } KJ_CATCH(e) {
        downError = kj::mv(e);
      }
    }

    bool downClosedCleanly =
        downError == kj::none && downEndResult == _::DownEndKind::CLOSED_WITH_FRAME;

    kj::Maybe<kj::Exception> upError;
    if (downClosedCleanly && !upFinished) {
      if (upPumpAttached) {
        // Signal clean completion inside the active pump targeting `rpcWs` and await `up` normally
        // so any independently held outer pump promise (e.g. through WebSocketPipe::BlockedPumpTo)
        // fulfills cleanly instead of being canceled with DISCONNECTED.
        KJ_IF_SOME(f, upCleanCloseFulfiller) {
          f->fulfill();
        }
        KJ_IF_SOME(u, up) {
          KJ_TRY {
            co_await u;
          } KJ_CATCH(e) {
            upError = kj::mv(e);
          }
        }
      } else {
        // `up` never attached an incoming pump to `rpcWs` (e.g. an idle WebSocketPipe whose client
        // never called close() or pumpTo()). Dropping `up` here does not cancel an outer pump.
        up = kj::none;
        rpcWs.disconnect();
      }
    } else KJ_IF_SOME(u, up) {
      KJ_TRY {
        co_await u;
      } KJ_CATCH(e) {
        upError = kj::mv(e);
      }
    }

    if (upError == kj::none && downError == kj::none) {
      co_await upEndTask->finish();
      KJ_IF_SOME(f, downAbortFulfiller) {
        f->fulfill();
      }
    } else {
      KJ_IF_SOME(f, downAbortFulfiller) {
        f->reject(KJ_EXCEPTION(DISCONNECTED, "WebSocket pump failed"));
      }
    }

    KJ_IF_SOME(e, upError) {
      kj::throwException(kj::mv(e));
    }
    KJ_IF_SOME(e, downError) {
      kj::throwException(kj::mv(e));
    }
  }

  kj::Promise<void> closeForOverload(kj::WebSocket& webSocket) {
    KJ_IF_SOME(rawDown, maybeRawDownStream) {
      switch (rawDown.prepareForOverloadClose()) {
        case _::RawWebSocketDownStream::OverloadCloseStatus::READY:
          return rawDown.sendOverloadClose()
              .then([this]() { return finishDownPump(); })
              .catch_([this, &webSocket](kj::Exception&&) {
            downPumpTask = kj::none;
            kj::runCatchingExceptions([&webSocket]() { webSocket.abort(); });
          });
        case _::RawWebSocketDownStream::OverloadCloseStatus::WRITE_IN_PROGRESS:
          rawDown.cancel();
          downPumpTask = kj::none;
          kj::runCatchingExceptions([&webSocket]() { webSocket.abort(); });
          return kj::READY_NOW;
        case _::RawWebSocketDownStream::OverloadCloseStatus::CLOSED:
          return finishDownPump().catch_([](kj::Exception&&) {});
      }
      KJ_UNREACHABLE;
    } else {
      // The peer already closed/ended `down`; let the down pump drain if still active.
      return finishDownPump().catch_([](kj::Exception&&) {});
    }
  }

  kj::Rc<_::SharedEndTask> upEndTask;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> downAbortFulfiller;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> upCleanCloseFulfiller;
  kj::Maybe<_::DownEndKind> downEndResult;
  bool upFinished = false;
  bool upPumpAttached = false;
  kj::Maybe<kj::Own<kj::WebSocket>> rpcWebSocket;
  kj::Maybe<_::RawWebSocketDownStream&> maybeRawDownStream;
  kj::Maybe<kj::Promise<void>> downPumpTask;
  kj::Maybe<kj::Promise<void>> clientAbortTask;
};

}  // namespace

// =======================================================================================

// Every method in KJ_HTTP_FOR_EACH_REQUEST_METHOD has a capnp enumerant of the same name; a missing
// one fails to compile. CONNECT has none, because a request call can't carry it.

capnp::HttpMethod httpMethodToCapnp(const kj::HttpMethod& method) {
  switch (method.known()) {
#define CASE(m) case kj::HttpMethod::Known::m: return capnp::HttpMethod::m;
    KJ_HTTP_FOR_EACH_REQUEST_METHOD(CASE)
#undef CASE
    case kj::HttpMethod::Known::CONNECT:
      KJ_FAIL_REQUIRE("use connect() for CONNECT requests");
    case kj::HttpMethod::Known::OTHER:
      return capnp::HttpMethod::OTHER;
  }
  KJ_UNREACHABLE;
}

kj::HttpMethod httpMethodFromCapnp(capnp::HttpMethod method, capnp::Text::Reader methodName) {
  switch (method) {
#define CASE(m) case capnp::HttpMethod::m: return kj::HttpMethod::m;
    KJ_HTTP_FOR_EACH_REQUEST_METHOD(CASE)
#undef CASE
    case capnp::HttpMethod::OTHER: {
      auto result = kj::HttpMethod::parse(methodName);
      KJ_REQUIRE(result != kj::HttpMethod::CONNECT, "use connect() for CONNECT requests");
      return result;
    }
  }
  KJ_FAIL_REQUIRE("unknown method", method);
}

void setHttpMethod(capnp::HttpRequest::Builder request, const kj::HttpMethod& method) {
  auto capnpMethod = httpMethodToCapnp(method);
  request.setMethod(capnpMethod);
  if (capnpMethod == capnp::HttpMethod::OTHER) {
    auto name = method.name();
    request.initMethodName(name.size()).asArray().copyFrom(name);
  } else if (request.hasMethodName()) {
    request.disownMethodName();
  }
}

kj::HttpMethod getHttpMethod(capnp::HttpRequest::Reader request) {
  return httpMethodFromCapnp(request.getMethod(), request.getMethodName());
}

// =======================================================================================

class HttpOverCapnpFactory::CapnpToKjWebSocketAdapter final: public capnp::WebSocket::Server {
public:
  CapnpToKjWebSocketAdapter(kj::WebSocket& webSocket,
                            kj::Promise<Capability::Client> shorteningPromise,
                            kj::Maybe<kj::Maybe<CapnpToKjWebSocketAdapter&>&> selfRef)
      : webSocket(webSocket),
        shorteningPromise(kj::mv(shorteningPromise)),
        selfRef(selfRef) {
    KJ_IF_SOME(s, selfRef) {
      s = *this;
    }
  }
  CapnpToKjWebSocketAdapter(kj::Own<kj::WebSocket> webSocket,
                            kj::Promise<Capability::Client> shorteningPromise)
      : webSocket(*webSocket), ownWebSocket(kj::mv(webSocket)),
        shorteningPromise(kj::mv(shorteningPromise)) {}
  // `onEnd` is resolved if and when the stream (in this direction) ends cleanly.
  //
  // `selfRef`, if given, will be initialized to point back to this object, and will be nulled
  // out in the destructor. This is intended to allow the caller to arrange to call cancel() if
  // the capability still exists when the underlying `webSocket` is about to go away.
  //
  // The second version of the constructor takes ownership of the underlying `webSocket`. In
  // this case, a `selfRef` isn't needed since there's no need to call `cancel()`.

  ~CapnpToKjWebSocketAdapter() noexcept(false) {
    // The peer dropped the capability, which means the WebSocket stream has ended. We want to
    // translate this to a `disconnect()` call on the `kj::WebSocket`, if it is still around.

    // Null out our self-ref, if any.
    KJ_IF_SOME(s, selfRef) {
      s = kj::none;
    }

    if (!shortened) {
      KJ_IF_SOME(ws, webSocket) {
        // We didn't get a close(), so this is an unexpected disconnect.
        //
        // Exception: If we path-shortened, then we expect that this capability will be dropped in
        // favor of the new shorter path, but we do NOT want to call `disconnect()` in this case
        // because it will raise an error. TODO(bug): This seems to be dependent on the
        // implementation details of WebSocketPipeImpl. WebSocketPipeEnd invokes in->abort() and
        // out->abort() in its destructor. BlockedPumpTo treats abort() as a non-erroneous
        // shutdown, which seems wrong, but treats disconnect() as erronous, which seems right, but
        // is what leads to the problem here. What we really want to do is cancel the pump when
        // the path is shortened. See KjToCapnpWebSocketAdapter::pumpTo() where
        // `shorteningFulfiller` is fulfilled, and then we start pumping -- that pump should be
        // canceled / complete without error at this point. Once that is fixed, we should change
        // WebSocketPipeImpl so that it doesn't treat simply dropping one of the ends as
        // successfully completing the pump! This a bit more refactoring than I want to do right
        // this moment.
        ws.disconnect();
      }
    }
  }

  void cancel() {
    // Called when the overall HTTP request completes or is canceled while this capability still
    // exists. Since we can't force the peer to drop the capability, we have to disable it.
    // Further access to `webSocket` must be blocked since it is no longer valid.
    //
    // Arguably we could instead use capnp::RevocableServer to accomplish something similar. The
    // problem is, we also do actually want to know when the peer drops this capability. With
    // RevocableServer, we no longer get notification of that -- the destructor runs when we tell
    // it to, rather than when the peer drops the cap.
    //
    // TODO(cleanup): Could RevocableServer be improved to allow us to notice the drop?
    //   Alternatively, maybe it's not really that important for us to call disconnect()
    //   proactively, considering:
    //   - The application can send a close message for explicit end.
    //   - A client->server disconnect will presumably cancel the whole request anyway.
    //   - A server->client disconnect will presumably be followed by the server returning from
    //     the request() RPC.

    // cancel() is only invoked in cases where we don't own the WebSocket.
    KJ_REQUIRE(ownWebSocket.get() == nullptr);

    // We don't call webSocket.disconnect() because the immediate caller is about to drop the
    // WebSocket anyway.

    selfRef = kj::none;
    webSocket = kj::none;

    if (!canceler.isEmpty()) {
      canceler.cancel(KJ_EXCEPTION(DISCONNECTED, "request canceled"));
    }
  }

  kj::Maybe<kj::Promise<Capability::Client>> shortenPath() override {
    auto onAbort = canceler.wrap(KJ_ASSERT_NONNULL(webSocket).whenAborted())
        .then([]() -> kj::Promise<Capability::Client> {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket was aborted");
    });
    return shorteningPromise
        .then([this](Capability::Client&& shorterPath) {
      shortened = true;
      return kj::mv(shorterPath);
    }).exclusiveJoin(kj::mv(onAbort));
  }

  kj::Promise<void> sendText(SendTextContext context) override {
    return wrap([&](kj::WebSocket& ws) { return ws.send(context.getParams().getText()); });
  }
  kj::Promise<void> sendData(SendDataContext context) override {
    return wrap([&](kj::WebSocket& ws) { return ws.send(context.getParams().getData()); });
  }
  kj::Promise<void> close(CloseContext context) override {
    auto params = context.getParams();
    return wrap([&](kj::WebSocket& ws) {
      // We shouldn't receive any more messages after close(), so null out `webSocket` here.
      // (This is actually important to prevent concurrent writes, since close() is NOT a
      // streaming method so won't block other method delivery.)
      webSocket = kj::none;

      return ws.close(params.getCode(), params.getReason())
          .attach(kj::mv(ownWebSocket));
    });
  }

  enum class OverloadCloseStatus { READY, WRITE_IN_PROGRESS, CLOSED };

  // Reports whether it's safe to send an overload Close frame. The caller (ClientRequestContextImpl)
  // performs the close/abort itself because it, not this adapter, owns the underlying WebSocket.
  OverloadCloseStatus prepareForOverloadClose() {
    if (webSocket == kj::none) {
      return OverloadCloseStatus::CLOSED;
    }
    if (activeWriteCount > 0) {
      return OverloadCloseStatus::WRITE_IN_PROGRESS;
    }

    // Prevent any later RPCs from starting another write while the context sends the Close frame.
    webSocket = kj::none;
    return OverloadCloseStatus::READY;
  }

private:
  kj::Maybe<kj::WebSocket&> webSocket;  // becomes none when canceled
  kj::Own<kj::WebSocket> ownWebSocket;
  kj::Promise<Capability::Client> shorteningPromise;
  kj::Maybe<kj::Maybe<CapnpToKjWebSocketAdapter&>&> selfRef;

  kj::Canceler canceler;

  kj::Maybe<kj::Own<kj::Exception>> error;

  bool shortened = false;
  uint activeWriteCount = 0;

  kj::WebSocket& getWebSocket() {
    return KJ_REQUIRE_NONNULL(webSocket, "request canceled");
  }

  template <typename Func>
  kj::Promise<void> wrap(Func&& func) {
    KJ_IF_SOME(e, error) {
      kj::throwException(e->clone());
    }

    ++activeWriteCount;

    // Detect cancellation (of the operation) and mark the object broken in this case.
    bool done = false;
    KJ_DEFER({
      --activeWriteCount;
      if (!done && error == kj::none) {
        error = kj::heap(KJ_EXCEPTION(FAILED,
            "a write was canceled before completing, breaking the WebSocket"));
      }
    });

    KJ_TRY {
      KJ_IF_SOME(ws, webSocket) {
        co_await canceler.wrap(func(ws));
      } else {
        kj::throwException(KJ_EXCEPTION(DISCONNECTED, "request canceled"));
      }
    } KJ_CATCH(e) {
      error = kj::heap(e.clone());
      kj::throwException(kj::mv(e));
    }

    done = true;
  }
};

class HttpOverCapnpFactory::KjToCapnpWebSocketAdapter final: public kj::WebSocket {
public:
  KjToCapnpWebSocketAdapter(
      kj::Maybe<kj::Own<kj::WebSocket>> in, capnp::WebSocket::Client out,
      kj::Own<kj::PromiseFulfiller<kj::Promise<Capability::Client>>> shorteningFulfiller)
      : in(kj::mv(in)), out(kj::mv(out)), shorteningFulfiller(kj::mv(shorteningFulfiller)) {}
  ~KjToCapnpWebSocketAdapter() noexcept(false) {
    KJ_IF_SOME(flag, disconnected) {
      flag.signal();
    }
    if (shorteningFulfiller->isWaiting()) {
      // We want to make sure the fulfiller is not rejected with a bogus "PromiseFulfiller
      // destroyed" error, so fulfill it with never-done.
      shorteningFulfiller->fulfill(kj::NEVER_DONE);
    }
  }

  kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
    auto req = KJ_REQUIRE_NONNULL(out, "already called disconnect()").sendDataRequest(
        MessageSize { 8 + message.size() / sizeof(word), 0 });
    req.setData(message);
    sentBytes += message.size();
    return req.send();
  }

  kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
    auto req = KJ_REQUIRE_NONNULL(out, "already called disconnect()").sendTextRequest(
        MessageSize { 8 + message.size() / sizeof(word), 0 });
    req.initText(message.size()).asArray().copyFrom(message);
    sentBytes += message.size();
    return req.send();
  }

  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    auto req = KJ_REQUIRE_NONNULL(out, "already called disconnect()").closeRequest();
    req.setCode(code);
    req.setReason(reason);
    sentBytes += reason.size() + 2;
    return req.sendIgnoringResult();
  }

  void disconnect() override {
    out = kj::none;
    KJ_IF_SOME(flag, disconnected) {
      flag.signal();
    }
  }

  void abort() override {
    KJ_ASSERT_NONNULL(in)->abort();
  }

  kj::Promise<void> whenAborted() override {
    KJ_IF_SOME(o, out) {
      if (disconnected == kj::none) {
        disconnected.emplace();
      }
      auto& flag = KJ_ASSERT_NONNULL(disconnected);
      auto resolveBranch = o.whenResolved().then([]() -> kj::Promise<bool> {
        // It would seem this capability resolved to an implementation of the WebSocket RPC
        // interface that does not support further path-shortening (so, it's not the implementation
        // found in this file). Since the path-shortening facility is also how we discover
        // disconnects, we apparently have no way to be alerted on disconnect. We have to assume
        // the other end never aborts.
        return false;
      }, [](kj::Exception&& e) -> kj::Promise<bool> {
        if (e.getType() == kj::Exception::Type::DISCONNECTED) {
          // Looks like we were aborted!
          return true;
        } else {
          // Some other error... propagate it.
          return kj::mv(e);
        }
      });
      auto disconnectBranch = flag.whenSignaled().then([]() -> bool {
        // Local disconnect() released `out`; cancel `whenResolved()` so it stops pinning the
        // remote capability, without reporting a peer abort.
        return false;
      });
      return resolveBranch.exclusiveJoin(kj::mv(disconnectBranch))
          .then([](bool aborted) -> kj::Promise<void> {
        if (aborted) {
          return kj::READY_NOW;
        } else {
          return kj::NEVER_DONE;
        }
      });
    } else {
      return kj::NEVER_DONE;
    }
  }

  kj::Promise<Message> receive(size_t maxSize) override {
    return KJ_ASSERT_NONNULL(in)->receive(maxSize);
  }

  kj::Promise<void> pumpTo(WebSocket& other) override {
    KJ_IF_SOME(optimized, kj::dynamicDowncastIfAvailable<KjToCapnpWebSocketAdapter>(other)) {
      shorteningFulfiller->fulfill(
          kj::cp(KJ_REQUIRE_NONNULL(optimized.out, "already called disconnect()")));

      // We expect the `in` pipe will stop receiving messages after the redirect, but we need to
      // pump anything already in-flight.
      return KJ_ASSERT_NONNULL(in)->pumpTo(other);
    } else KJ_IF_SOME(promise, other.tryPumpFrom(*this)) {
      // We may have unwrapped some layers around `other` leading to a shorter path.
      return kj::mv(promise);
    } else {
      return KJ_ASSERT_NONNULL(in)->pumpTo(other);
    }
  }

  uint64_t sentByteCount() override { return sentBytes; }
  uint64_t receivedByteCount() override { return KJ_ASSERT_NONNULL(in)->receivedByteCount(); }

  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    // TODO(someday): Optimized pump is tricky with HttpOverCapnp, we may want to revisit
    // this but for now we always return none (indicating no preference).
    return kj::none;
  };

private:
  kj::Maybe<kj::Own<kj::WebSocket>> in;   // One end of a WebSocketPipe, used only for receiving.
  kj::Maybe<capnp::WebSocket::Client> out;  // Used only for sending.
  kj::Maybe<kj::StickyFlag> disconnected;
  kj::Own<kj::PromiseFulfiller<kj::Promise<Capability::Client>>> shorteningFulfiller;
  uint64_t sentBytes = 0;
};

// =======================================================================================

namespace {

kj::Promise<void> writeInlineBody(
    kj::Own<kj::AsyncOutputStream> bodyStream, Data::Reader inlineBody) {
  // Writes a body that arrived with the head of its response, and drops the stream. If the body
  // is shorter than the promised size, dropping the stream reports the early end, as when a
  // streamed body is cut short.

  // Nothing is written for an empty body: the stream of a response that has no body does not
  // take a write.
  if (inlineBody.size() == 0) return kj::READY_NOW;

  auto body = kj::heapArray<byte>(inlineBody);
  // Keep a synchronous write exception in the promise that request() awaits.
  auto write = kj::evalNow([&]() { return bodyStream->write(body.asPtr()); });
  // Nothing waits for the result until request() returns, and the server may keep that running
  // after it has responded. The write must not wait for it, so it is evaluated eagerly: it makes
  // progress on its own, and the stream is dropped as soon as it is done.
  return write.attach(kj::mv(bodyStream), kj::mv(body)).eagerlyEvaluate(nullptr);
}

}  // namespace

class HttpOverCapnpFactory::ClientRequestContextImpl final
    : public capnp::HttpService::ClientRequestContext::Server {
public:
  ClientRequestContextImpl(HttpOverCapnpFactory& factory,
                           kj::HttpService::Response& kjResponse)
      : factory(factory), kjResponse(kjResponse) {}

  ~ClientRequestContextImpl() noexcept(false) {
    overloadCloseTask = kj::none;
    // Drop tasks before releasing sockets or canceling adapters (preserving exact teardown order:
    // raw tasks -> responsePumpTask -> reject downAbortFulfiller & cancel rawDown -> cancel legacy).
    KJ_IF_SOME(s, rawSession) {
      s->cancelTasks();
    }
    responsePumpTask = kj::none;
    rawSession = kj::none;
    KJ_IF_SOME(ws, maybeWebSocket) {
      ws.cancel();
    }
  }

  kj::Promise<void> startResponse(StartResponseContext context) override {
    auto rpcResponse = context.getParams().getResponse();
    auto bodyStream = sendResponseHead(rpcResponse);

    if (rpcResponse.hasInlineBody()) {
      // The whole body arrived with the head.
      responsePumpTask = writeInlineBody(kj::mv(bodyStream), rpcResponse.getInlineBody());
      return kj::READY_NOW;
    }

    auto bodySize = rpcResponse.getBodySize();
    bool hasBody = !bodySize.isFixed() || bodySize.getFixed() > 0;
    auto results = context.getResults(MessageSize { 16, 1 });
    if (hasBody) {
      auto pipe = kj::newOneWayPipe();
      results.setBody(factory.streamFactory.kjToCapnp(kj::mv(pipe.out)));
      responsePumpTask = pipe.in->pumpTo(*bodyStream)
          .ignoreResult()
          .attach(kj::mv(bodyStream), kj::mv(pipe.in));
    }
    return kj::READY_NOW;
  }

  void deliverReturnedResponse(capnp::HttpResponse::Reader rpcResponse) {
    // The response came back as the result of request() (LEVEL_3), not through startResponse().
    auto bodyStream = sendResponseHead(rpcResponse);
    // No stream comes with a returned response, so a null `inlineBody` is an empty body.
    responsePumpTask = writeInlineBody(kj::mv(bodyStream), rpcResponse.getInlineBody());
  }

  kj::Promise<void> startWebSocket(StartWebSocketContext context) override {
    KJ_REQUIRE(!sentResponse, "already called startResponse() or startWebSocket()");
    sentResponse = true;

    auto params = context.getParams();

    auto shorteningPaf = kj::newPromiseAndFulfiller<kj::Promise<Capability::Client>>();

    auto webSocket = kjResponse.acceptWebSocket(factory.capnpToKj(params.getHeaders()));

    auto upWrapper = kj::heap<KjToCapnpWebSocketAdapter>(
        kj::none, params.getUpSocket(), kj::mv(shorteningPaf.fulfiller));
    responsePumpTask = webSocket->pumpTo(*upWrapper).attach(kj::mv(upWrapper))
        .catch_([this, &webSocket=*webSocket](kj::Exception&& e) -> kj::Promise<void> {
      // The pump in the client -> server direction failed. The error may have originated from
      // either the client or the server. In case it came from the server, we want to call .abort()
      // to propagate the problem back to the client. If the error came from the client, then
      // .abort() probably is a noop.
      if (e.getType() == kj::Exception::Type::OVERLOADED) {
        if (closingForOverload) {
          return kj::mv(e);
        }

        // Send a Close frame to the client before propagating, rather than aborting into a raw
        // disconnect.
        return closeWebSocketForOverload()
            .then([e = kj::mv(e)]() mutable -> kj::Promise<void> {
          return kj::mv(e);
        });
      }
      webSocket.abort();
      return kj::mv(e);
    });

    auto results = context.getResults(MessageSize { 16, 1 });
    auto downSocket = kj::heap<CapnpToKjWebSocketAdapter>(
        *webSocket, kj::mv(shorteningPaf.promise), maybeWebSocket);
    results.setDownSocket(kj::mv(downSocket));

    // We need to hold onto this WebSocket until `CapnpToKjWebSocketAdapter` is canceled or
    // destroyed. If `responsePumpTask`completes successfully, then `CapnpToKjWebSocketAdapter`
    // has to have been destroyed, since `downPaf.promise` doesn't resolve until that point. But
    // in the case of request cancellation, it is our own destructor that will call `cancel()`
    // on the `CapnpToKjWebSocketAdapter`, so we should make sure the `webSocket` outlives that.
    //
    // (Additionally, the WebSocket must outlive `responsePumpTask` itself, even when it is
    // canceled.)
    ownWebSocket = kj::mv(webSocket);

    return kj::READY_NOW;
  }

  kj::Promise<void> startRawWebSocket(StartRawWebSocketContext context) override {
    KJ_REQUIRE(!sentResponse, "already called startResponse() or startWebSocket()");
    KJ_REQUIRE(factory.settings.enableRawWebSocket,
        "startRawWebSocket() requires HttpOverCapnpFactory::Settings::enableRawWebSocket");
    auto& entropySource = KJ_ASSERT_NONNULL(factory.settings.entropySource);

    auto params = context.getParams();
    KJ_REQUIRE(params.hasUp(), "startRawWebSocket() requires a non-null up stream");
    auto clientCompression = decodeClientCompression(params);
    auto responseHeaders = factory.capnpToKj(params.getHeaders());

    sentResponse = true;
    auto webSocket = kjResponse.acceptWebSocket(responseHeaders);

    auto upEndTask = kj::rc<_::SharedEndTask>();
    auto session = kj::heap<RawWebSocketSession>(upEndTask.addRef());
    auto& raw = *session;

    auto downPipe = kj::newOneWayPipe();
    auto downEndPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    auto downAbortPaf = kj::newPromiseAndFulfiller<void>();
    raw.downAbortFulfiller = kj::mv(downAbortPaf.fulfiller);
    auto rawDownStream = kj::heap<_::RawWebSocketDownStream>(
        kj::mv(downPipe.out), raw.maybeRawDownStream, raw.downEndResult,
        kj::mv(downEndPaf.fulfiller));
    auto results = context.getResults(MessageSize { 16, 1 });
    results.setDown(kj::heap<_::AbortableByteStream>(
        kj::mv(rawDownStream), kj::mv(downAbortPaf.promise)));

    auto peerAbortPromise = downEndPaf.promise.then([](_::DownEndKind kind) -> kj::Promise<void> {
      // Only an abnormal abort of `down` disconnects the reverse `up` direction. Explicit
      // server half-close (`HALF_CLOSED`) and clean Close (`CLOSED_WITH_FRAME`) leave `up` open.
      if (kind == _::DownEndKind::ABORTED) {
        return kj::READY_NOW;
      }
      return kj::NEVER_DONE;
    }, [](kj::Exception&&) -> kj::Promise<void> {
      return kj::READY_NOW;
    });

    auto upCleanClosePaf = kj::newPromiseAndFulfiller<void>();
    raw.upCleanCloseFulfiller = kj::mv(upCleanClosePaf.fulfiller);

    auto upStream = factory.streamFactory.capnpToKjExplicitEnd(params.getUp());
    auto rpcStream = kj::heap<_::ByteStreamIoStream>(
        kj::mv(downPipe.in), kj::mv(upStream), kj::mv(peerAbortPromise), kj::mv(upEndTask),
        raw.downEndResult);
    auto rpcSocket = kj::_::newWebSocketWithIncomingPumpComplete(
        kj::mv(rpcStream),
        kj::WebSocketSettings {
          .maskEntropySource = entropySource,
          .compressionConfig = kj::mv(clientCompression),
          .errorHandler = factory.settings.webSocketErrorHandler,
          .maxFallbackPumpMessageSize = factory.settings.maxFallbackWebSocketMessageSize,
        },
        [&raw, promise = kj::mv(upCleanClosePaf.promise)]() mutable {
          raw.upPumpAttached = true;
          return kj::mv(promise);
        });

    ownWebSocket = kj::mv(webSocket);
    raw.rpcWebSocket = kj::mv(rpcSocket);
    rawSession = kj::mv(session);
    auto& ws = *KJ_ASSERT_NONNULL(ownWebSocket);
    auto& rpcWs = *KJ_ASSERT_NONNULL(raw.rpcWebSocket);

    // Watch the client WebSocket directly for abnormal aborts even after `down` has been cleanly
    // half-closed (when downPumpTask has already finished and HttpServer has stopped watching
    // write disconnect).
    raw.clientAbortTask = ws.whenAborted().then([this, &raw]() {
      if (!closingForOverload && raw.downEndResult != _::DownEndKind::CLOSED_WITH_FRAME) {
        KJ_IF_SOME(f, raw.downAbortFulfiller) {
          f->reject(KJ_EXCEPTION(DISCONNECTED, "client WebSocket aborted"));
        }
      }
    }).eagerlyEvaluate([](kj::Exception&&) {});

    // Client -> server pump. Eagerly evaluated so that when message-level pumping stops at a Close
    // frame (e.g. a WebSocketPipe client), rpcWs.disconnect() sends up.end() immediately while
    // request() is still in flight, and pump errors propagate abort immediately.
    responsePumpTask = ws.pumpTo(rpcWs)
        .then([&raw, &rpcWs]() {
      raw.upFinished = true;
      rpcWs.disconnect();
    }).catch_([this, &raw, &ws, &rpcWs](kj::Exception&& e) -> kj::Promise<void> {
      raw.upFinished = true;
      if (e.getType() == kj::Exception::Type::OVERLOADED) {
        if (closingForOverload) {
          return kj::mv(e);
        }
        return closeWebSocketForOverload()
            .then([e = kj::mv(e)]() mutable -> kj::Promise<void> {
          return kj::mv(e);
        });
      }
      if (!closingForOverload) {
        // Notify the server first and squelch any ENOTCONN from ws.abort() so cleanup always
        // completes and the original exception is preserved.
        rpcWs.abort();
        KJ_IF_SOME(f, raw.downAbortFulfiller) {
          f->reject(KJ_EXCEPTION(DISCONNECTED, "WebSocket aborted"));
        }
        if (raw.downEndResult != _::DownEndKind::CLOSED_WITH_FRAME ||
            e.getType() != kj::Exception::Type::DISCONNECTED) {
          kj::runCatchingExceptions([&ws]() { ws.abort(); });
        }
      }
      return kj::mv(e);
    }).eagerlyEvaluate(nullptr);

    // Server -> client pump.
    raw.downPumpTask = rpcWs.pumpTo(ws)
        .catch_([this, &raw, &rpcWs](kj::Exception&& e) -> kj::Promise<void> {
      if (!closingForOverload && raw.downEndResult == _::DownEndKind::HALF_CLOSED &&
          e.getType() == kj::Exception::Type::DISCONNECTED) {
        // Server cleanly half-closed `down` without a Close frame. Leave `rpcWs` and the reverse
        // `up` direction open, and don't reject `downAbortFulfiller`.
        return kj::READY_NOW;
      }
      // Always abort rpcWs (even during closingForOverload) so that if the client aborts
      // without reading the 1013 Close frame, downPipe.in closes and unblocks
      // RawWebSocketDownStream::sendOverloadClose().
      rpcWs.abort();
      KJ_IF_SOME(f, raw.downAbortFulfiller) {
        f->reject(KJ_EXCEPTION(DISCONNECTED, "WebSocket aborted"));
      }
      return kj::mv(e);
    }).eagerlyEvaluate(nullptr);

    return kj::READY_NOW;
  }

  kj::Promise<void> finishPump() {
    if (sentResponse) {
      return finishPumpInner();
    } else {
      // It seems the client->server request() RPC finished before we got a server->client
      // startResponse() call. Maybe the server forgot to call it, but another possibility is
      // an ordering issue: When a call is received, it is delayed by kj::evalLater(). It's
      // possible the return message was delivered during this delay, giving the impression that
      // the return beat the call. We can compensate by yielding here.
      //
      // TODO(someday): Perhaps calls *shouldn't* yield? The `evalLater()`'s purpose is really
      //   only to make sure the call doesn't occur synchronously, but it's perhaps a little
      //   too aggressive to schedule it breadth-first. A depth-first schedule probably makes
      //   more sense, and would allow the call to be fully delivered before more messages
      //   are handled. That's kind of a big change though, needs testing.
      return kj::yield().then([this]() { return finishPumpInner(); });
    }
  }

  bool hasSentResponse() {
    return sentResponse;
  }

  bool hasStartedWebSocket() {
    return ownWebSocket != kj::none;
  }

  bool hasRawDownClosedWithFrame() const {
    KJ_IF_SOME(s, rawSession) {
      return s->hasDownClosedWithFrame();
    }
    return false;
  }

  kj::Promise<void> drainRawDownPump() {
    KJ_IF_SOME(s, rawSession) {
      return s->drainDownPump();
    }
    return kj::READY_NOW;
  }

  kj::Promise<void> closeWebSocketForOverload() {
    KJ_IF_SOME(task, overloadCloseTask) {
      return task.addBranch();
    }

    closingForOverload = true;
    auto task = closeWebSocketForOverloadImpl().fork();
    auto result = task.addBranch();
    overloadCloseTask = kj::mv(task);
    return result;
  }

private:
  HttpOverCapnpFactory& factory;
  kj::Maybe<kj::Own<kj::WebSocket>> ownWebSocket;
  kj::Maybe<kj::Promise<void>> responsePumpTask;
  kj::Maybe<kj::ForkedPromise<void>> overloadCloseTask;
  kj::Maybe<CapnpToKjWebSocketAdapter&> maybeWebSocket;
  kj::Maybe<kj::Own<RawWebSocketSession>> rawSession;

  kj::HttpService::Response& kjResponse;
  bool sentResponse = false;
  bool closingForOverload = false;

  kj::Promise<void> closeWebSocketForOverloadImpl() {
    auto& webSocket = *KJ_ASSERT_NONNULL(ownWebSocket);
    KJ_IF_SOME(s, rawSession) {
      return s->closeForOverload(webSocket);
    }

    KJ_IF_SOME(adapter, maybeWebSocket) {
      switch (adapter.prepareForOverloadClose()) {
        case CapnpToKjWebSocketAdapter::OverloadCloseStatus::READY:
          break;
        case CapnpToKjWebSocketAdapter::OverloadCloseStatus::WRITE_IN_PROGRESS:
          kj::runCatchingExceptions([&webSocket]() { webSocket.abort(); });
          return kj::READY_NOW;
        case CapnpToKjWebSocketAdapter::OverloadCloseStatus::CLOSED:
          return kj::READY_NOW;
      }
    } else {
      kj::runCatchingExceptions([&webSocket]() { webSocket.abort(); });
      return kj::READY_NOW;
    }

    // 1013 ("Try Again Later") is the WebSocket protocol's standard signal to retry later.
    return kj::evalNow([&webSocket]() {
      return webSocket.close(1013, "Service overloaded; retry later.");
    }).catch_([&webSocket](kj::Exception&&) {
      kj::runCatchingExceptions([&webSocket]() { webSocket.abort(); });
    });
  }

  kj::Own<kj::AsyncOutputStream> sendResponseHead(capnp::HttpResponse::Reader rpcResponse) {
    KJ_REQUIRE(!sentResponse, "already called startResponse() or startWebSocket()");
    sentResponse = true;

    auto bodySize = rpcResponse.getBodySize();
    kj::Maybe<uint64_t> expectedSize;
    if (bodySize.isFixed()) {
      expectedSize = bodySize.getFixed();
    }

    return kjResponse.send(rpcResponse.getStatusCode(), rpcResponse.getStatusText(),
        factory.capnpToKj(rpcResponse.getHeaders()), expectedSize);
  }

  kj::Promise<void> finishPumpInner() {
    kj::Maybe<kj::Promise<void>> up;
    KJ_IF_SOME(r, responsePumpTask) {
      up = kj::mv(r);
      // Null out the task so a second call can't await the moved-from (null) promise.
      responsePumpTask = kj::none;
    }

    KJ_IF_SOME(s, rawSession) {
      return s->finishRawPump(kj::mv(up));
    }

    KJ_IF_SOME(u, up) {
      return kj::mv(u);
    } else {
      return kj::READY_NOW;
    }
  }
};

class HttpOverCapnpFactory::ConnectClientRequestContextImpl final
    : public capnp::HttpService::ConnectClientRequestContext::Server {
public:
  ConnectClientRequestContextImpl(HttpOverCapnpFactory& factory,
      kj::HttpService::ConnectResponse& connResponse)
      : factory(factory), connResponse(connResponse) {}

  kj::Promise<void> startConnect(StartConnectContext context) override {
    KJ_REQUIRE(!sent, "already called startConnect() or startError()");
    sent = true;

    auto params = context.getParams();
    auto resp = params.getResponse();

    auto headers = factory.capnpToKj(resp.getHeaders());
    connResponse.accept(resp.getStatusCode(), resp.getStatusText(), headers);

    return kj::READY_NOW;
  }

  kj::Promise<void> startError(StartErrorContext context) override {
    KJ_REQUIRE(!sent, "already called startConnect() or startError()");
    sent = true;

    auto params = context.getParams();
    auto resp = params.getResponse();

    auto headers = factory.capnpToKj(resp.getHeaders());

    auto bodySize = resp.getBodySize();
    kj::Maybe<uint64_t> expectedSize;
    if (bodySize.isFixed()) {
      expectedSize = bodySize.getFixed();
    }

    auto stream = connResponse.reject(
        resp.getStatusCode(), resp.getStatusText(), headers, expectedSize);

    context.initResults().setBody(factory.streamFactory.kjToCapnp(kj::mv(stream)));

    return kj::READY_NOW;
  }

private:
  HttpOverCapnpFactory& factory;
  bool sent = false;

  kj::HttpService::ConnectResponse& connResponse;
};

class HttpOverCapnpFactory::KjToCapnpHttpServiceAdapter final: public kj::HttpService {
public:
  KjToCapnpHttpServiceAdapter(HttpOverCapnpFactory& factory, capnp::HttpService::Client inner)
      : factory(factory), inner(kj::mv(inner)) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, kj::HttpService::Response& kjResponse) override {
    // Redundant with httpMethodToCapnp(), but states the rule where requests are sent.
    KJ_REQUIRE(method != kj::HttpMethod::CONNECT, "use connect() for CONNECT requests");
    auto rpcRequest = inner.requestRequest();

    auto metadata = rpcRequest.initRequest();
    setHttpMethod(metadata, method);
    metadata.setUrl(url);
    // Reading a response does not depend on the level, so this is the same at every level.
    metadata.setMaxResponseForm(capnp::HttpRequest::RESPONSE_FORM_RETURNED);
    if (factory.settings.enableRawWebSocket) {
#if KJ_HAS_ZLIB
      metadata.setRawWebSocketSupport(capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE);
#else
      metadata.setRawWebSocketSupport(capnp::RawWebSocketSupport::UNCOMPRESSED);
#endif
    }
    metadata.adoptHeaders(factory.headersToCapnp(
        headers, Orphanage::getForMessageContaining(metadata)));

    kj::Maybe<kj::AsyncInputStream&> maybeRequestBody;

    KJ_IF_SOME(s, requestBody.tryGetLength()) {
      metadata.getBodySize().setFixed(s);
      if (s == 0) {
        maybeRequestBody = kj::none;
      } else {
        maybeRequestBody = requestBody;
      }
    } else if ((method == kj::HttpMethod::GET || method == kj::HttpMethod::HEAD) &&
               headers.get(kj::HttpHeaderId::TRANSFER_ENCODING) == kj::none) {
      maybeRequestBody = kj::none;
      metadata.getBodySize().setFixed(0);
    } else {
      metadata.getBodySize().setUnknown();
      maybeRequestBody = requestBody;
    }

    ClientRequestContextImpl context(factory, kjResponse);
    RevocableServer<capnp::HttpService::ClientRequestContext> revocableContext(context);
    KJ_DEFER({
      if (!context.hasSentResponse()) {
        // Client is disconnecting before server has sent a response. Make sure to revoke with a
        // DISCONNECTED exception here so that the server side doesn't log a spurious error.
        revocableContext.revoke(KJ_EXCEPTION(DISCONNECTED,
            "client disconnected before HTTP-over-capnp response was sent"));
      } else if (revocableContext.isInUse()) {
        // Since someone still holds a capability to the `ClientRequestContext`, the destructor
        // of `RevocableServer` will revoke it with a FAILED-type exception with the description
        // "capability was revoked  (RevocableServer was destroyed)", unless we revoke with some
        // other exception first.
        //
        // But, since `hasSentResponse()` is true, the server must have already made its one RPC
        // call to the context, to deliver the response headers. So, we don't expect any more
        // calls anyway, so it shouldn't really matter what revocation exception we use.
        //
        // However, somehow, we've observed in production the "capability was revoked" exception
        // being logged in `dontWaitForRpc()` on the server side. In fact, it is logged a lot. This
        // doesn't make sense because `HttpServiceResponseImpl` on the server side is very careful
        // to ensure that it only makes one call. I stared at the code for a while and couldn't
        // figure out how this is possible. But we have no report of there being any actual
        // problem as a result of the error, so I'm inclined to believe it's just a spurrious side
        // effect of a canceled request.
        //
        // To make the log stop happening, we will use a DISCONNECTED exception here, which
        // `dontWaitForRpc()` won't log.
        //
        // TODO(perf): On another note, I observe in Workers Runtime process-sandboxing tests we
        //   commonly do hit this branch on requests that have bodies and complete successfully.
        //   Those test cases do NOT have the problem where they log the exception on the server
        //   side; the only problem is that `isInUse()` apparently returns true even after the
        //   whole request has successfully completed, which leads us to construct an exception
        //   object for no reason. (And if we didn't do it here, ~RevocableServer would do it
        //   instead.) Might be worth investigating in order to optimize?
        revocableContext.revoke(KJ_EXCEPTION(DISCONNECTED,
            "client disconnected before HTTP-over-capnp response completed (but after it "
            "started)"));
      }
    });

    rpcRequest.setContext(revocableContext.getClient());

    auto pipeline = rpcRequest.send();

    // Make sure the request message isn't pinned into memory through the co_await below.
    { auto drop = kj::mv(rpcRequest); }

    // Pump upstream -- unless we don't expect a request body.
    kj::Maybe<kj::Own<kj::Exception>> pumpRequestFailedReason;
    kj::Maybe<kj::Promise<void>> pumpRequestTask;
    KJ_IF_SOME(rb, maybeRequestBody) {
      auto bodyOut = factory.streamFactory.capnpToKjExplicitEnd(pipeline.getRequestBody());
      pumpRequestTask = rb.pumpTo(*bodyOut)
          .then([&bodyOut = *bodyOut](uint64_t) mutable {
        return bodyOut.end();
      }).eagerlyEvaluate([&pumpRequestFailedReason, bodyOut = kj::mv(bodyOut)]
                         (kj::Exception&& e) mutable {
        // A DISCONNECTED exception probably means the server decided not to read the whole request
        // before responding. In that case we simply want the pump to end, so that on this end it
        // also appears that the service simply didn't read everything. So we don't propagate the
        // exception in that case. For any other exception, we want to merge the exception with
        // the final result.
        if (e.getType() != kj::Exception::Type::DISCONNECTED) {
          pumpRequestFailedReason = kj::heap(kj::mv(e));
        }
      });
    }

    // Wait for the server to indicate completion. Meanwhile, if the
    // promise is canceled from the client side, we propagate cancellation naturally.
    kj::Maybe<capnp::Response<capnp::HttpService::RequestResults>> results;
    KJ_TRY {
      results = co_await pipeline;
    } KJ_CATCH(exception) {
      if (exception.getType() == kj::Exception::Type::OVERLOADED &&
          context.hasStartedWebSocket()) {
        // Keep the upgraded transport alive until the Close frame has been written.
        auto originalException = kj::mv(exception);
        co_await context.closeWebSocketForOverload();
        kj::throwException(kj::mv(originalException));
      }
      if (exception.getType() == kj::Exception::Type::DISCONNECTED &&
          context.hasRawDownClosedWithFrame()) {
        // The server already sent a complete Close frame and finished `down.end()` before
        // returning DISCONNECTED (for example, a pass-through proxy whose origin closed TCP
        // immediately after sending Close). Drain the bounded `down` pipe to the client before
        // tearing down the request context.
        auto originalException = kj::mv(exception);
        co_await context.drainRawDownPump();
        kj::throwException(kj::mv(originalException));
      }
      kj::throwException(kj::mv(exception));
    }

    {
      auto r = KJ_ASSERT_NONNULL(kj::mv(results));
      if (r.hasResponse()) {
        context.deliverReturnedResponse(r.getResponse());
      }
    }

    // Once the server indicates it is done, then we can cancel pumping the request, because
    // obviously the server won't use it. We should not cancel pumping the response since there
    // could be data in-flight still.
    { auto drop = kj::mv(pumpRequestTask); }

    // If the request pump failed (for a non-disconnect reason) we'd better propagate that
    // exception.
    KJ_IF_SOME(e, pumpRequestFailedReason) {
      kj::throwException(kj::mv(*e));
    }

    // Finish pumping the response or WebSocket. (Probably it's already finished.)
    KJ_TRY {
      co_await context.finishPump();
    } KJ_CATCH(exception) {
      // Ignore DISCONNECTED exceptions from this pump, because it should have been the server's
      // responsibility to propagate any exceptions from pushing the response. If this were a local
      // HttpService (with no RPC layer), such exceptions would not propagate here, so we want to
      // do the same. Actually, technically, even non-DISCONNECTED exceptions arguably shouldn't
      // propagate here for the same reason. But, non-DISCONNECTED exceptions are more likely to
      // flag some real bug, so I'm leaving them alone for now. This could be revisited later.
      if (exception.getType() != kj::Exception::Type::DISCONNECTED) {
        kj::throwException(kj::mv(exception));
      }
    }
  }

  kj::Promise<void> connect(
      kj::StringPtr host, const kj::HttpHeaders& headers, kj::AsyncIoStream& connection,
      ConnectResponse& tunnel, kj::HttpConnectSettings settings) override {
    auto rpcRequest = inner.connectRequest();
    auto downPipe = kj::newOneWayPipe();
    rpcRequest.setHost(host);
    rpcRequest.setDown(factory.streamFactory.kjToCapnp(kj::mv(downPipe.out)));
    auto settingsBuilder = rpcRequest.initSettings();
    settingsBuilder.setUseTls(settings.useTls);
    // Tell the server whether we can act on a startTls() call on the `up` stream, which is the
    // case exactly when our own caller gave us a tlsStarter to fill in below.
    settingsBuilder.setClientStartTls(settings.tlsStarter != kj::none
            ? ConnectSettings::StartTlsSupport::YES
            : ConnectSettings::StartTlsSupport::NO);

    ConnectClientRequestContextImpl context(factory, tunnel);
    RevocableServer<capnp::HttpService::ConnectClientRequestContext> revocableContext(context);

    auto builder = capnp::Request<
        capnp::HttpService::ConnectParams,
        capnp::HttpService::ConnectResults>::Builder(rpcRequest);
    rpcRequest.adoptHeaders(factory.headersToCapnp(headers,
        Orphanage::getForMessageContaining(builder)));
    rpcRequest.setContext(revocableContext.getClient());
    RemotePromise<capnp::HttpService::ConnectResults> pipeline = rpcRequest.send();

    // Make sure the request message isn't pinned into memory through the co_await below.
    { auto drop = kj::mv(rpcRequest); }

    // We read from `downPipe` (the other side writes into it.)
    auto downPumpTask = downPipe.in->pumpTo(connection)
        .then([&connection, down = kj::mv(downPipe.in)](uint64_t) -> kj::Promise<void> {
      connection.shutdownWrite();
      return kj::NEVER_DONE;
    });
    // We write to `up` (the other side reads from it).
    auto up = pipeline.getUp();

    // We need to create a tlsStarter callback which sends a startTls request to the capnp server.
    KJ_IF_SOME(tlsStarter, settings.tlsStarter) {
      kj::Function<kj::Promise<void>(kj::StringPtr)> cb =
          [upForStartTls = kj::cp(up)]
          (kj::StringPtr expectedServerHostname)
          mutable -> kj::Promise<void> {
        auto startTlsRpcRequest = upForStartTls.startTlsRequest();
        startTlsRpcRequest.setExpectedServerHostname(expectedServerHostname);
        return startTlsRpcRequest.sendIgnoringResult();
      };
      tlsStarter = kj::mv(cb);
    }

    auto upStream = factory.streamFactory.capnpToKjExplicitEnd(up);
    auto upPumpTask = connection.pumpTo(*upStream)
        .then([&upStream = *upStream](uint64_t) mutable {
      return upStream.end();
    }).then([up = kj::mv(up), upStream = kj::mv(upStream)]() mutable
        -> kj::Promise<void> {
      return kj::NEVER_DONE;
    });

    co_await pipeline;
  }


private:
  HttpOverCapnpFactory& factory;
  capnp::HttpService::Client inner;
};

kj::Own<kj::HttpService> HttpOverCapnpFactory::capnpToKj(capnp::HttpService::Client rpcService) {
  return kj::heap<KjToCapnpHttpServiceAdapter>(*this, kj::mv(rpcService));
}

// =======================================================================================

namespace {

using StartResponseRequest =
    Request<capnp::HttpService::ClientRequestContext::StartResponseParams,
            capnp::HttpService::ClientRequestContext::StartResponseResults>;

template <typename T>
void dontWaitForRpc(kj::Promise<T> promise) {
  // When we call clientContext.startResponse(), we really don't want to actually wait for
  // the reply to this RPC, because in many cases we will call this, write a response body,
  // and then immediately return from the HttpService::request() handler. At that point, we
  // would like CapnpToKjHttpServiceAdapter::request() to be able to propagate this return
  // immediately *without* waiting for a round trip to the client, so without waiting for
  // `startResponse()` to finish. However, we also do not want to inadvertently cancel
  // `startResponse()`, so we have to save the promise somewhere. Since this is an RPC that
  // doesn't depend on the lifetime of any other object... we will just detach() it.

  promise.detach([](kj::Exception&& e) {
    if (e.getType() == kj::Exception::Type::FAILED) {
      KJ_LOG(ERROR, e);
    }
  });
}

}  // namespace

class HttpOverCapnpFactory::ReturnedResponse final: public kj::Refcounted {
  // Where a complete response waits, at LEVEL_3, to see which comes first. If request() finishes,
  // the response becomes the call's result. If the event loop goes idle, or request() fails or is
  // canceled, the response is sent with startResponse().
  //
  // Refcounted because InlineResponseBody holds a reference to it and may outlive request() if
  // the handler keeps the body stream alive past returning.

public:
  void holdOrSend(StartResponseRequest request) {
    if (state.is<Open>()) {
      state = Held { kj::mv(request) };
      idleTask = kj::evalLast([this]() { sendHeld(); }).eagerlyEvaluate(nullptr);
    } else {
      dontWaitForRpc(request.send());
    }
  }

  void finish(
      capnp::CallContext<capnp::HttpService::RequestParams,
                         capnp::HttpService::RequestResults>& context) {
    // Called when request() resolves normally. Copies a held response into `results` and closes
    // this slot so nothing further is held.
    KJ_IF_SOME(held, state.tryGet<Held>()) {
      auto response = held.request.getResponse().asReader();
      context.getResults(MessageSize { response.totalSize().wordCount + 4, 0 })
          .setResponse(response);
    }
    state = Closed();
    idleTask = nullptr;
  }

  void close() {
    // Sends a held response via startResponse(), if one is waiting, and closes this slot.
    sendHeld();
    idleTask = nullptr;
  }

  static void holdOrSend(kj::Maybe<kj::Own<ReturnedResponse>>& returned,
                         StartResponseRequest request) {
    KJ_IF_SOME(r, returned) {
      r->holdOrSend(kj::mv(request));
    } else {
      dontWaitForRpc(request.send());
    }
  }

  static void close(kj::Maybe<kj::Own<ReturnedResponse>>& returned) {
    KJ_IF_SOME(r, returned) {
      r->close();
    }
  }

private:
  struct Open {};
  struct Held {
    StartResponseRequest request;
  };
  struct Closed {};

  kj::OneOf<Open, Held, Closed> state = Open();

  kj::Promise<void> idleTask = nullptr;
  // Sends a held response if the event loop goes idle while still Held. Not part of `Held`, so
  // the callback can transition `state` to `Closed` without destroying itself.

  void sendHeld() {
    KJ_IF_SOME(held, state.tryGet<Held>()) {
      auto request = kj::mv(held.request);
      state = Closed();
      dontWaitForRpc(request.send());
      return;
    }
    state = Closed();
  }
};

class HttpOverCapnpFactory::InlineResponseBody final: public ExplicitEndOutputStream {
  // The body stream of a response that may be sent inside startResponse() (LEVEL_3).
  //
  // startResponse() is held back while the application writes the body. If the whole body has been
  // written by the time the event loop goes idle, the call is sent with the body in it. Otherwise
  // the call is sent as usual, and what was written so far, and everything after, goes through
  // the ByteStream it returns. So the head of a response whose body is not ready at once is
  // delayed by no more than the current batch of events.
  //
  // The client accepts startResponse() only until request() returns, so the call has to be sent
  // before the Return is. Completing the body in write(), closing it with end(), or dropping the
  // stream sends the call. If the body stays open when the loop goes idle, the idle task sends
  // it. Relying on stream destruction requires the service to be done with the stream by the
  // time request() resolves, as kj::HttpServer does too: it treats a body that is unfinished
  // then as abandoned. A service that resolves request() in the same batch of events as send(),
  // while something else keeps this stream alive and unfinished, has its response dropped by the
  // client.
  //
  // This stream does not implement tryPumpFrom(), so a ByteStream pumped into it is not
  // path-shortened, also once the body is being streamed: every write is copied through here. That
  // is cheap for bodies up to MAX_INLINE_BODY_SIZE, and the cost grows with that limit.
  //
  // For an inline body, end() only needs to send the response if it is still pending.
  // After fallback, end() waits for the buffered bytes and forwards the close to the stream.
  // Dropping the writer also lets the buffered bytes drain before dropping the stream.
  //
  // If the response may be returned (LEVEL_3), a complete one is handed to `ReturnedResponse`
  // rather than sent; see there.

public:
  InlineResponseBody(HttpOverCapnpFactory& factory, StartResponseRequest request,
                     uint64_t expectedSize, kj::Maybe<kj::Own<ReturnedResponse>> returned)
      : factory(factory), returned(kj::mv(returned)),
        state(Pending { kj::mv(request), expectedSize, kj::Vector<byte>(), kj::none }),
        idleTask(kj::evalLast([this]() { startStreaming(); }).eagerlyEvaluate(nullptr)) {}

  ~InlineResponseBody() noexcept(false) {
    KJ_SWITCH_ONEOF(state) {
      KJ_CASE_ONEOF(pending, Pending) {
        // Dropped with the body incomplete, before the loop went idle. Send what there is; the
        // receiver sees a body that ends early, as it would with a stream.
        sendInline(pending);
      }
      KJ_CASE_ONEOF(streaming, Streaming) {
        KJ_IF_SOME(p, streaming.prefixWrite) {
          // The buffered writes already reported success. Keep the sink alive until the prefix
          // write finishes. A later write or an explicit end() can observe its error. Dropping
          // the writer discards that result.
          p.addBranch().attach(kj::mv(streaming.sink)).detach([](kj::Exception&&) {});
        }
      }
      KJ_CASE_ONEOF(done, Done) {}
    }
  }

  kj::Promise<void> end() override {
    KJ_SWITCH_ONEOF(state) {
      KJ_CASE_ONEOF(pending, Pending) {
        sendInline(pending);
        return kj::READY_NOW;
      }
      KJ_CASE_ONEOF(streaming, Streaming) {
        return endStream();
      }
      KJ_CASE_ONEOF(done, Done) {
        return kj::READY_NOW;
      }
    }
    KJ_UNREACHABLE;
  }

  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    KJ_IF_SOME(streaming, state.tryGet<Streaming>()) {
      return writeToSink(streaming, buffer);
    }
    bufferPieces(kj::arrayPtr(buffer));
    return kj::READY_NOW;
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    KJ_IF_SOME(streaming, state.tryGet<Streaming>()) {
      return writeToSink(streaming, pieces);
    }
    bufferPieces(pieces);
    return kj::READY_NOW;
  }

  kj::Promise<void> whenWriteDisconnected() override {
    KJ_SWITCH_ONEOF(state) {
      KJ_CASE_ONEOF(pending, Pending) {
        // Nothing has been sent yet, so no disconnect could have been noticed. If the body ends
        // up being streamed, the sink reports it.
        KJ_IF_SOME(d, pending.earlyDisconnect) {
          return d.promise.addBranch();
        }
        auto paf = kj::newPromiseAndFulfiller<kj::Promise<void>>();
        return pending.earlyDisconnect
            .emplace(Disconnect { paf.promise.fork(), kj::mv(paf.fulfiller) })
            .promise.addBranch();
      }
      KJ_CASE_ONEOF(streaming, Streaming) {
        return streaming.sink->whenWriteDisconnected();
      }
      KJ_CASE_ONEOF(done, Done) {
        return kj::NEVER_DONE;
      }
    }
    KJ_UNREACHABLE;
  }

private:
  struct Disconnect {
    kj::ForkedPromise<void> promise;
    kj::Own<kj::PromiseFulfiller<kj::Promise<void>>> fulfiller;
  };

  struct Pending {
    // startResponse() has not been sent. The body written so far is in `buffered`.

    StartResponseRequest request;
    uint64_t expectedSize;
    kj::Vector<byte> buffered;
    kj::Maybe<Disconnect> earlyDisconnect;  // set if whenWriteDisconnected() was called
  };

  struct Streaming {
    // startResponse() was sent without the body, which goes to `sink`.

    kj::Own<kj::AsyncOutputStream> sink;

    kj::Maybe<kj::ForkedPromise<void>> prefixWrite;
    // The write to `sink` of what was buffered while pending, if anything was. Later writes wait
    // for it, and `sink` has to live until it is done.
  };

  struct Done {
    // The response left this object with its body inline, sent or handed to `returned`, or the
    // sink was closed with end(). Nothing more can be written.
  };

  HttpOverCapnpFactory& factory;
  kj::Maybe<kj::Own<ReturnedResponse>> returned;  // set if the response may be returned
  kj::OneOf<Pending, Streaming, Done> state;

  kj::Promise<void> idleTask;
  // Starts streaming if the body is still pending when the event loop goes idle. Not part of
  // `Pending`, so that the task can change the state without destroying itself.

  void bufferPieces(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) {
    // Handles a write made while nothing is being streamed. Throws, and keeps none of the
    // pieces, if they would take the body past the declared size.
    KJ_SWITCH_ONEOF(state) {
      KJ_CASE_ONEOF(pending, Pending) {
        // Compare each piece with what is left of the allowance: a sum of the sizes could wrap.
        uint64_t allowance = pending.expectedSize - pending.buffered.size();
        for (auto piece: pieces) {
          KJ_REQUIRE(piece.size() <= allowance,
              "response body is longer than the size passed to send()");
          allowance -= piece.size();
        }
        for (auto piece: pieces) pending.buffered.addAll(piece);
        if (allowance == 0) sendInline(pending);
      }
      KJ_CASE_ONEOF(streaming, Streaming) {
        KJ_UNREACHABLE;
      }
      KJ_CASE_ONEOF(done, Done) {
        for (auto piece: pieces) {
          KJ_REQUIRE(piece.size() == 0,
              "response body is longer than the size passed to send()");
        }
      }
    }
  }

  void sendInline(Pending& pending) {
    bool complete = pending.buffered.size() == pending.expectedSize;
    pending.request.getResponse().setInlineBody(pending.buffered.asPtr());
    auto request = kj::mv(pending.request);
    auto disconnect = kj::mv(pending.earlyDisconnect);
    // The request has its own copy of the body, so this also frees the buffer.
    state = Done();
    idleTask = nullptr;
    KJ_IF_SOME(d, disconnect) {
      d.fulfiller->fulfill(kj::NEVER_DONE);
    }
    // An incomplete body means the writer was closed or dropped early rather than completing
    // normally; send it with startResponse() right away instead of holding it to return.
    if (complete) {
      ReturnedResponse::holdOrSend(returned, kj::mv(request));
    } else {
      dontWaitForRpc(request.send());
    }
  }

  void startStreaming() {
    // Runs as `idleTask`, so the body is pending.
    auto& pending = state.get<Pending>();
    auto pipeline = pending.request.send();
    auto sink = factory.streamFactory.capnpToKj(pipeline.getBody());
    dontWaitForRpc(kj::mv(pipeline));
    kj::Maybe<kj::ForkedPromise<void>> prefixWrite;
    if (pending.buffered.size() > 0) {
      // Later writes have to wait for this one: the caller was told the buffered writes were
      // done, so it may already be writing again. The write can outlive this object, so it owns
      // its bytes.
      auto bytes = pending.buffered.releaseAsArray();
      prefixWrite = sink->write(bytes.asPtr()).attach(kj::mv(bytes)).fork();
    }
    KJ_IF_SOME(d, pending.earlyDisconnect) {
      d.fulfiller->fulfill(sink->whenWriteDisconnected());
    }
    state = Streaming { kj::mv(sink), kj::mv(prefixWrite) };
  }

  kj::Promise<void> endStream() {
    KJ_IF_SOME(p, state.get<Streaming>().prefixWrite) {
      co_await p.addBranch();
    }
    // The sink stays in `state` until here, so that dropping this promise and then the writer
    // still lets the prefix drain.
    KJ_IF_SOME(streaming, state.tryGet<Streaming>()) {
      auto sink = kj::mv(streaming.sink);
      state = Done();
      KJ_IF_SOME(explicitEnd, kj::dynamicDowncastIfAvailable<ExplicitEndOutputStream>(*sink)) {
        co_await explicitEnd.end();
      }
    }
  }

  template <typename Buffers>
  kj::Promise<void> writeToSink(Streaming& streaming, Buffers buffers) {
    auto& sink = *streaming.sink;
    KJ_IF_SOME(p, streaming.prefixWrite) {
      return p.addBranch().then([&sink, buffers]() { return sink.write(buffers); });
    }
    return sink.write(buffers);
  }
};

class HttpOverCapnpFactory::HttpServiceResponseImpl final
    : public kj::HttpService::Response {
public:
  HttpServiceResponseImpl(HttpOverCapnpFactory& factory,
                          capnp::HttpRequest::Reader request,
                          capnp::HttpService::ClientRequestContext::Client clientContext)
      : factory(factory),
        method(getHttpMethod(request)),
        url(request.getUrl()),
        headers(factory.capnpToKj(request.getHeaders())),
        maxResponseForm(request.getMaxResponseForm()),
        clientRawWebSocketSupport(request.getRawWebSocketSupport()),
        clientContext(kj::mv(clientContext)) {
    KJ_DASSERT(method != kj::HttpMethod::CONNECT);
  }

  kj::Own<kj::AsyncOutputStream> send(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    KJ_REQUIRE(!responseSent, "already called send() or acceptWebSocket()");
    responseSent = true;

    auto req = clientContext.startResponseRequest();

    if (method == kj::HttpMethod::HEAD ||
        statusCode == 204 || statusCode == 304) {
      expectedBodySize = uint64_t(0);
    }

    auto rpcResponse = req.initResponse();
    rpcResponse.setStatusCode(statusCode);
    rpcResponse.setStatusText(statusText);
    rpcResponse.adoptHeaders(factory.headersToCapnp(
        headers, Orphanage::getForMessageContaining(rpcResponse)));
    bool hasBody = true;
    KJ_IF_SOME(s, expectedBodySize) {
      rpcResponse.getBodySize().setFixed(s);
      hasBody = s > 0;
    }

    KJ_IF_SOME(s, expectedBodySize) {
      if (factory.peerOptimizationLevel >= LEVEL_3 &&
          maxResponseForm >= capnp::HttpRequest::RESPONSE_FORM_INLINE_BODY &&
          s > 0 && s <= MAX_INLINE_BODY_SIZE) {
        return kj::heap<InlineResponseBody>(factory, kj::mv(req), s,
            returned.map([](kj::Own<ReturnedResponse>& r) { return kj::addRef(*r); }));
      }
    }

    if (hasBody) {
      auto pipeline = req.send();
      auto result = factory.streamFactory.capnpToKj(pipeline.getBody());
      dontWaitForRpc(kj::mv(pipeline));
      return result;
    } else {
      // A response without a body is complete as it is.
      ReturnedResponse::holdOrSend(returned, kj::mv(req));
      return kj::heap<kj::NullStream>();
    }
  }

  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& responseHeaders) override {
    KJ_REQUIRE(!responseSent, "already called send() or acceptWebSocket()");
    responseSent = true;

    if (factory.settings.enableRawWebSocket &&
        clientRawWebSocketSupport != capnp::RawWebSocketSupport::NONE) {
      auto compression = negotiateManualCompression(headers, responseHeaders);
      if (compression == kj::none ||
          clientRawWebSocketSupport == capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE) {
        auto req = clientContext.startRawWebSocketRequest();
        req.adoptHeaders(factory.headersToCapnp(
            responseHeaders, Orphanage::getForMessageContaining(
                capnp::HttpService::ClientRequestContext::StartRawWebSocketParams::Builder(req))));
        KJ_IF_SOME(c, compression) {
          encodeServerCompression(c, req.initCompression());
        }

        auto upPipe = kj::newOneWayPipe();
        req.setUp(factory.streamFactory.kjToCapnp(kj::mv(upPipe.out)));

        auto pipeline = req.send();
        auto downClient = pipeline.getDown();
        auto downStream = factory.streamFactory.capnpToKjExplicitEnd(downClient);
        dontWaitForRpc(kj::mv(pipeline));

        auto peerAbortPromise = downClient.whenResolved().then(
            []() -> kj::Promise<void> { return kj::NEVER_DONE; },
            [](kj::Exception&&) -> kj::Promise<void> { return kj::READY_NOW; })
            .attach(kj::mv(downClient));
        auto endHolder = kj::rc<_::SharedEndTask>();
        rawEndTask = endHolder.addRef();
        auto ioStream = kj::heap<_::ByteStreamIoStream>(
            kj::mv(upPipe.in), kj::mv(downStream), kj::mv(peerAbortPromise), kj::mv(endHolder));
        return kj::newWebSocket(kj::mv(ioStream), kj::WebSocketSettings {
          .compressionConfig = kj::mv(compression),
          .errorHandler = factory.settings.webSocketErrorHandler,
          .maxFallbackPumpMessageSize = factory.settings.maxFallbackWebSocketMessageSize,
        });
      }
    }

    auto req = clientContext.startWebSocketRequest();

    req.adoptHeaders(factory.headersToCapnp(
        responseHeaders, Orphanage::getForMessageContaining(
            capnp::HttpService::ClientRequestContext::StartWebSocketParams::Builder(req))));

    return connectWebSocket([&](capnp::WebSocket::Client upSocket) {
      req.setUpSocket(kj::mv(upSocket));
      auto pipeline = req.send();
      auto downSocket = pipeline.getDownSocket();
      dontWaitForRpc(kj::mv(pipeline));
      return downSocket;
    });
  }

  kj::Promise<void> finishRawWebSocketEnd() {
    KJ_IF_SOME(e, rawEndTask) {
      return e->finish();
    }
    return kj::READY_NOW;
  }

  HttpOverCapnpFactory& factory;
  kj::HttpMethod method;
  kj::StringPtr url;
  kj::HttpHeaders headers;
  uint8_t maxResponseForm;  // the request's `HttpRequest.maxResponseForm`
  capnp::RawWebSocketSupport clientRawWebSocketSupport;
  capnp::HttpService::ClientRequestContext::Client clientContext;
  bool responseSent = false;
  kj::Maybe<kj::Own<ReturnedResponse>> returned;  // set if the response may be returned
  kj::Maybe<kj::Rc<_::SharedEndTask>> rawEndTask;
};

class HttpOverCapnpFactory::HttpOverCapnpConnectResponseImpl final :
    public kj::HttpService::ConnectResponse {
public:
  HttpOverCapnpConnectResponseImpl(
      HttpOverCapnpFactory& factory,
      capnp::HttpService::ConnectClientRequestContext::Client context) :
      context(context), factory(factory) {}

  void accept(uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers) override {
    KJ_REQUIRE(replyTask == kj::none, "already called accept() or reject()");

    auto req = context.startConnectRequest();
    auto rpcResponse = req.initResponse();
    rpcResponse.setStatusCode(statusCode);
    rpcResponse.setStatusText(statusText);
    rpcResponse.adoptHeaders(factory.headersToCapnp(
        headers, Orphanage::getForMessageContaining(rpcResponse)));

    replyTask = req.sendIgnoringResult();
  }

  kj::Own<kj::AsyncOutputStream> reject(
      uint statusCode,
      kj::StringPtr statusText,
      const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    KJ_REQUIRE(replyTask == kj::none, "already called accept() or reject()");
    auto pipe = kj::newOneWayPipe(expectedBodySize);

    auto req = context.startErrorRequest();
    auto rpcResponse = req.initResponse();
    rpcResponse.setStatusCode(statusCode);
    rpcResponse.setStatusText(statusText);
    rpcResponse.adoptHeaders(factory.headersToCapnp(
        headers, Orphanage::getForMessageContaining(rpcResponse)));

    auto errorBody = kj::mv(pipe.in);
    // Set the body size if the error body exists.
    KJ_IF_SOME(size, errorBody->tryGetLength()) {
      rpcResponse.getBodySize().setFixed(size);
    }

    replyTask = req.send().then(
        [this, errorBody = kj::mv(errorBody)](auto resp) mutable -> kj::Promise<void> {
      auto body = factory.streamFactory.capnpToKjExplicitEnd(resp.getBody());
      return errorBody->pumpTo(*body)
          .then([&body = *body](uint64_t) mutable {
        return body.end();
      }).attach(kj::mv(errorBody), kj::mv(body));
    });

    return kj::mv(pipe.out);
  }

  capnp::HttpService::ConnectClientRequestContext::Client context;
  capnp::HttpOverCapnpFactory& factory;
  kj::Maybe<kj::Promise<void>> replyTask;
};


class HttpOverCapnpFactory::CapnpToKjHttpServiceAdapter final: public capnp::HttpService::Server {
public:
  CapnpToKjHttpServiceAdapter(HttpOverCapnpFactory& factory, kj::Own<kj::HttpService> inner)
      : factory(factory), inner(kj::mv(inner)) {}

  kj::Promise<void> request(RequestContext context) override {
    auto params = context.getParams();
    auto metadata = params.getRequest();

    auto bodySize = metadata.getBodySize();
    kj::Maybe<uint64_t> expectedSize;
    bool hasBody = true;
    if (bodySize.isFixed()) {
      auto size = bodySize.getFixed();
      expectedSize = bodySize.getFixed();
      hasBody = size > 0;
    }

    kj::Own<kj::AsyncInputStream> requestBody;
    if (hasBody) {
      auto results = context.getResults(MessageSize {8, 2});
      auto pipe = kj::newOneWayPipe(expectedSize);
      auto requestBodyCap = factory.streamFactory.kjToCapnp(kj::mv(pipe.out));

      // For request(), use context.setPipeline() to enable pipelined calls to the request body
      // stream before this RPC completes.
      PipelineBuilder<RequestResults> pipeline;
      pipeline.setRequestBody(kj::cp(requestBodyCap));
      context.setPipeline(pipeline.build());

      results.setRequestBody(kj::mv(requestBodyCap));
      requestBody = kj::mv(pipe.in);
    } else {
      requestBody = kj::heap<kj::NullStream>();
    }

    HttpServiceResponseImpl impl(factory, metadata, params.getContext());
    if (factory.peerOptimizationLevel >= LEVEL_3 &&
        impl.maxResponseForm >= capnp::HttpRequest::RESPONSE_FORM_RETURNED) {
      impl.returned = kj::refcounted<ReturnedResponse>();
    }
    // If the handler fails or is canceled while a response is waiting, send the response the
    // ordinary way, as it would have been sent already at a lower level.
    KJ_DEFER(ReturnedResponse::close(impl.returned));
    kj::Maybe<kj::Exception> requestError;
    KJ_TRY {
      co_await inner->request(impl.method, impl.url, impl.headers, *requestBody, impl);
    } KJ_CATCH(e) {
      requestError = kj::mv(e);
    }
    bool shouldFinishEnd = true;
    KJ_IF_SOME(e, requestError) {
      shouldFinishEnd = e.getType() == kj::Exception::Type::DISCONNECTED;
    }
    if (shouldFinishEnd) {
      // Wait for any clean server-side `down.end()` RPC to finish before returning (including on
      // DISCONNECTED when the reverse pump ended because an origin closed TCP right after sending
      // Close) so the client sees `CLOSED_WITH_FRAME` before handling the request result.
      co_await impl.finishRawWebSocketEnd();
    }
    KJ_IF_SOME(e, requestError) {
      kj::throwException(kj::mv(e));
    }
    KJ_IF_SOME(r, impl.returned) {
      r->finish(context);
    }
  }

  kj::Promise<void> connect(ConnectContext context) override {
    auto params = context.getParams();
    auto host = params.getHost();
    kj::Own<kj::TlsStarterCallback> tlsStarter = kj::heap<kj::TlsStarterCallback>();
    kj::HttpConnectSettings settings = {
        .useTls = params.getSettings().getUseTls(),
        .tlsStarter = kj::none };
    if (params.getSettings().getClientStartTls() != ConnectSettings::StartTlsSupport::NO) {
      // The client is prepared to call startTls() on the `up` stream, which invokes whatever
      // callback the service below fills in here. A client that says it is not must not be offered
      // a tlsStarter at all: a service which can only upgrade in cooperation with the client would
      // otherwise wait forever for a request that can never arrive.
      settings.tlsStarter = tlsStarter;
    }
    auto headers = factory.capnpToKj(params.getHeaders());
    auto pipe = kj::newTwoWayPipe();

    class EofDetector final: public kj::AsyncOutputStream {
    public:
      EofDetector(kj::Rc<kj::AsyncIoStream> inner)
          : inner(kj::mv(inner)) {}
      ~EofDetector() {
        inner->shutdownWrite();
      }

      kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
          kj::AsyncInputStream& input, uint64_t amount = kj::maxValue) override {
        return inner->tryPumpFrom(input, amount);
      }

      kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
        return inner->write(buffer);
      }

      kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
        return inner->write(pieces);
      }

      kj::Promise<void> whenWriteDisconnected() override {
        return inner->whenWriteDisconnected();
      }
    private:
      kj::Rc<kj::AsyncIoStream> inner;
    };

    auto stream = factory.streamFactory.capnpToKjExplicitEnd(context.getParams().getDown());

    // We want to keep the stream alive even after EofDetector is destroyed, so we need to create
    // a refcounted AsyncIoStream.
    kj::Rc<kj::AsyncIoStream> refcounted(kj::mv(pipe.ends[1]));

    // We write to the `down` pipe.
    auto pumpTask = refcounted->pumpTo(*stream)
          .then([&stream = *stream](uint64_t) mutable {
      return stream.end();
    }).then([httpProxyStream = refcounted.addRef(), stream = kj::mv(stream)]() mutable
        -> kj::Promise<void> {
      return kj::NEVER_DONE;
    });

    {
      PipelineBuilder<ConnectResults> pb;
      auto eofWrapper = kj::heap<EofDetector>(refcounted.addRef());
      auto up = factory.streamFactory.kjToCapnp(kj::mv(eofWrapper), kj::mv(tlsStarter));
      pb.setUp(kj::cp(up));

      context.setPipeline(pb.build());
      context.initResults(capnp::MessageSize { 4, 1 }).setUp(kj::mv(up));
    }

    { auto drop = kj::mv(refcounted); }

    HttpOverCapnpConnectResponseImpl response(factory, context.getParams().getContext());
    co_await inner->connect(host, headers, *pipe.ends[0], response, settings)
        .exclusiveJoin(kj::mv(pumpTask));
  }

private:
  HttpOverCapnpFactory& factory;
  kj::Own<kj::HttpService> inner;
};

capnp::HttpService::Client HttpOverCapnpFactory::kjToCapnp(kj::Own<kj::HttpService> service) {
  return kj::heap<CapnpToKjHttpServiceAdapter>(*this, kj::mv(service));
}

// =======================================================================================

kj::Own<kj::WebSocket> HttpOverCapnpFactory::connectWebSocket(
    kj::FunctionParam<capnp::WebSocket::Client(capnp::WebSocket::Client)> exchange) {
  auto pipe = kj::newWebSocketPipe();
  auto shorteningPaf = kj::newPromiseAndFulfiller<kj::Promise<Capability::Client>>();
  // If `exchange` throws, its capability may live on, as ~KjToCapnpWebSocketAdapter() would
  // leave it.
  KJ_ON_SCOPE_FAILURE(shorteningPaf.fulfiller->fulfill(kj::NEVER_DONE));

  // The capability owns its end of the pipe, so it doesn't need to be canceled later: dropping
  // the returned WebSocket, which owns the other end, has the same effect.
  auto peer = exchange(kj::heap<CapnpToKjWebSocketAdapter>(
      kj::mv(pipe.ends[0]), kj::mv(shorteningPaf.promise)));

  return kj::heap<KjToCapnpWebSocketAdapter>(
      kj::mv(pipe.ends[1]), kj::mv(peer), kj::mv(shorteningPaf.fulfiller));
}

// =======================================================================================

static constexpr uint64_t COMMON_TEXT_ANNOTATION = 0x857745131db6fc83ull;
// Type ID of `commonText` from `http.capnp`.
// TODO(cleanup): Cap'n Proto should auto-generate constants for these.

HttpOverCapnpFactory::HeaderIdBundle::HeaderIdBundle(kj::HttpHeaderTable::Builder& builder)
    : table(builder.getFutureTable()) {
  auto commonHeaderNames = Schema::from<capnp::CommonHeaderName>().getEnumerants();
  nameCapnpToKj = kj::heapArray<kj::HttpHeaderId>(commonHeaderNames.size());
  for (size_t i = 1; i < commonHeaderNames.size(); i++) {
    kj::StringPtr nameText;
    for (auto ann: commonHeaderNames[i].getProto().getAnnotations()) {
      if (ann.getId() == COMMON_TEXT_ANNOTATION) {
        nameText = ann.getValue().getText();
        break;
      }
    }
    KJ_ASSERT(nameText != nullptr);
    kj::HttpHeaderId headerId = builder.add(nameText);
    nameCapnpToKj[i] = headerId;
    maxHeaderId = kj::max(maxHeaderId, headerId.hashCode());
  }
}

HttpOverCapnpFactory::HeaderIdBundle::HeaderIdBundle(
    const kj::HttpHeaderTable& table, kj::Array<kj::HttpHeaderId> nameCapnpToKj, size_t maxHeaderId)
    : table(table), nameCapnpToKj(kj::mv(nameCapnpToKj)), maxHeaderId(maxHeaderId) {}

HttpOverCapnpFactory::HeaderIdBundle HttpOverCapnpFactory::HeaderIdBundle::clone() const {
  return HeaderIdBundle(table, kj::heapArray<kj::HttpHeaderId>(nameCapnpToKj), maxHeaderId);
}

HttpOverCapnpFactory::HttpOverCapnpFactory(ByteStreamFactory& streamFactory,
                                           HeaderIdBundle headerIds,
                                           OptimizationLevel peerOptimizationLevel)
    : HttpOverCapnpFactory(streamFactory, kj::mv(headerIds), peerOptimizationLevel, Settings{}) {}

HttpOverCapnpFactory::HttpOverCapnpFactory(ByteStreamFactory& streamFactory,
                                           HeaderIdBundle headerIds,
                                           OptimizationLevel peerOptimizationLevel,
                                           Settings settings)
    : streamFactory(streamFactory), headerTable(headerIds.table),
      peerOptimizationLevel(peerOptimizationLevel), settings(kj::mv(settings)),
      nameCapnpToKj(kj::mv(headerIds.nameCapnpToKj)) {
  KJ_REQUIRE(!this->settings.enableRawWebSocket || this->settings.entropySource != kj::none,
      "HttpOverCapnpFactory::Settings::enableRawWebSocket requires entropySource");
  auto commonHeaderNames = Schema::from<capnp::CommonHeaderName>().getEnumerants();
  nameKjToCapnp = kj::heapArray<capnp::CommonHeaderName>(headerIds.maxHeaderId + 1);
  for (auto& slot: nameKjToCapnp) slot = capnp::CommonHeaderName::INVALID;

  for (size_t i = 1; i < commonHeaderNames.size(); i++) {
    auto& slot = nameKjToCapnp[nameCapnpToKj[i].hashCode()];
    KJ_ASSERT(slot == capnp::CommonHeaderName::INVALID);
    slot = static_cast<capnp::CommonHeaderName>(i);
  }

  auto commonHeaderValues = Schema::from<capnp::CommonHeaderValue>().getEnumerants();
  valueCapnpToKj = kj::heapArray<kj::StringPtr>(commonHeaderValues.size());
  for (size_t i = 1; i < commonHeaderValues.size(); i++) {
    kj::StringPtr valueText;
    for (auto ann: commonHeaderValues[i].getProto().getAnnotations()) {
      if (ann.getId() == COMMON_TEXT_ANNOTATION) {
        valueText = ann.getValue().getText();
        break;
      }
    }
    KJ_ASSERT(valueText != nullptr);
    valueCapnpToKj[i] = valueText;
    valueKjToCapnp.insert(valueText, static_cast<capnp::CommonHeaderValue>(i));
  }
}

Orphan<List<capnp::HttpHeader>> HttpOverCapnpFactory::headersToCapnp(
    const kj::HttpHeaders& headers, Orphanage orphanage) {
  auto result = orphanage.newOrphan<List<capnp::HttpHeader>>(headers.size());
  auto rpcHeaders = result.get();
  uint i = 0;
  headers.forEach([&](kj::HttpHeaderId id, kj::StringPtr value) {
    auto capnpName = id.hashCode() < nameKjToCapnp.size()
        ? nameKjToCapnp[id.hashCode()]
        : capnp::CommonHeaderName::INVALID;
    if (capnpName == capnp::CommonHeaderName::INVALID) {
      auto header = rpcHeaders[i++].initUncommon();
      header.setName(id.toString());
      header.setValue(value);
    } else {
      auto header = rpcHeaders[i++].initCommon();
      header.setName(capnpName);
      header.setValue(value);
    }
  }, [&](kj::StringPtr name, kj::StringPtr value) {
    auto header = rpcHeaders[i++].initUncommon();
    header.setName(name);
    header.setValue(value);
  });
  KJ_ASSERT(i == rpcHeaders.size());
  return result;
}

kj::HttpHeaders HttpOverCapnpFactory::capnpToKj(
    List<capnp::HttpHeader>::Reader capnpHeaders) const {
  kj::HttpHeaders result(headerTable);

  for (auto header: capnpHeaders) {
    switch (header.which()) {
      case capnp::HttpHeader::COMMON: {
        auto nv = header.getCommon();
        auto nameInt = static_cast<uint>(nv.getName());
        KJ_REQUIRE(nameInt > 0 && nameInt < nameCapnpToKj.size(), "unknown common header name", nv.getName());

        switch (nv.which()) {
          case capnp::HttpHeader::Common::COMMON_VALUE: {
            auto cvInt = static_cast<uint>(nv.getCommonValue());
            KJ_REQUIRE(cvInt > 0 && cvInt < valueCapnpToKj.size(),
                "unknown common header value", nv.getCommonValue());
            result.setPtr(nameCapnpToKj[nameInt], valueCapnpToKj[cvInt]);
            break;
          }
          case capnp::HttpHeader::Common::VALUE: {
            auto headerId = nameCapnpToKj[nameInt];
            if (result.get(headerId) == kj::none) {
              result.setPtr(headerId, nv.getValue());
            } else {
              // Unusual: This is a duplicate header, so fall back to add(), which may trigger
              //   comma-concatenation, except in certain cases where comma-concatentaion would
              //   be problematic.
              result.addPtrPtr(headerId.toString(), nv.getValue());
            }
            break;
          }
        }
        break;
      }
      case capnp::HttpHeader::UNCOMMON: {
        auto nv = header.getUncommon();
        result.addPtrPtr(nv.getName(), nv.getValue());
      }
    }
  }

  return result;
}

}  // namespace capnp
