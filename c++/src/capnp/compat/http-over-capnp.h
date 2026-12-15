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

#pragma once
// Bridges from KJ HTTP to Cap'n Proto HTTP-over-RPC.

#include <capnp/compat/http-over-capnp.capnp.h>
#include <kj/compat/http.h>
#include <kj/function.h>
#include <kj/map.h>
#include "byte-stream.h"

CAPNP_BEGIN_HEADER

namespace capnp {

class HttpOverCapnpFactory {
public:
  class HeaderIdBundle {
  public:
    HeaderIdBundle(kj::HttpHeaderTable::Builder& builder);

    HeaderIdBundle clone() const;

  private:
    HeaderIdBundle(const kj::HttpHeaderTable& table, kj::Array<kj::HttpHeaderId> nameCapnpToKj,
        size_t maxHeaderId);
    // Constructor for clone().

    const kj::HttpHeaderTable& table;

    kj::Array<kj::HttpHeaderId> nameCapnpToKj;
    size_t maxHeaderId = 0;

    friend class HttpOverCapnpFactory;
  };

  enum OptimizationLevel {
    // Clients at both levels call `HttpService.request()` and accept streamed, inline and returned
    // responses. A LEVEL_3 server may send an inline response or return one, if the request
    // advertises support for it. Raw ByteStream-backed WebSockets are configured independently via
    // `Settings::enableRawWebSocket`.

    // There used to be a LEVEL_1, which used `startRequest()`, the original version of the
    // protocol. Support for this level was removed in the v2 branch in order to simplify the code.
    // If you have existing servers in the wild implementing this protocol that don't support
    // LEVEL_2, then your clients will have to stick to Cap'n Proto 1.x until those servers are all
    // updated.

    LEVEL_2,
    // Use request(). This is more efficient than startRequest() but won't work with old peers that
    // only implement startRequest().

    LEVEL_3
    // When serving a request, send a response body of known, small size inside startResponse(),
    // as `HttpResponse.inlineBody`, when the application has written all of it by the time the
    // event loop next goes idle. This saves the calls that otherwise stream the body.
    //
    // When the request handler also finishes before the event loop goes idle, return the response
    // as the result of request() rather than by calling startResponse(). This saves the call back
    // to the client. It applies to a response whose body is sent inline and to one that has no
    // body. If the handler is still running when the loop goes idle, the response is sent with
    // startResponse(), so a handler that keeps working after responding does not hold its response
    // back.
    //
    // This level does not break compatibility with a peer that fills in its own requests: a
    // server only uses a response form that the client's request says it reads
    // (`HttpRequest.maxResponseForm`), answering a client that only reads inline bodies with
    // startResponse(), and every other client as at LEVEL_2. The clients that this class makes say
    // that they read a returned response, and do, at every level. The exception is an intermediary
    // that copies the `HttpRequest` it received into a request of its own and implements
    // `ClientRequestContext` itself: it passes the announcement on, so it has to read `inlineBody`
    // and look for a response in the results of `request()`, or lower the field, before a server
    // behind it uses this level.
  };

  struct Settings {
    bool enableRawWebSocket = false;
    // Enables raw RFC 6455 ByteStream-backed WebSockets (`ClientRequestContext.startRawWebSocket`)
    // independently of `OptimizationLevel` (so HTTP response-form optimizations and raw WebSocket
    // transport can be enabled or rolled back separately).
    //
    // When `false` (the default), clients neither advertise `HttpRequest.rawWebSocketSupport` nor
    // accept `startRawWebSocket()` calls (even if `entropySource` is provided), and servers use
    // legacy `startWebSocket()`. When `true`, `entropySource` MUST also be provided (checked at
    // `HttpOverCapnpFactory` construction): clients advertise raw support and accept
    // `startRawWebSocket()`, and servers select `startRawWebSocket()` whenever the client's
    // advertised `HttpRequest.rawWebSocketSupport` covers the negotiated compression mode (falling
    // back to `startWebSocket()` otherwise).
    //
    // Behavioral notes vs. legacy `startWebSocket()` message RPC (matching local `kj::HttpServer`
    // `WebSocketImpl` semantics):
    // - Control frames (Ping/Pong) are answered while `receive()` is pending. Because
    //   `WebSocketImpl::tryPumpFrom()` assumes a bidirectional pass-through, a service that reads
    //   one direction locally while forwarding the other should forward messages in an explicit
    //   `receive()`/`send()` loop rather than one-way `other->pumpTo(*serverWs)` (which suppresses
    //   automatic Pong writes on `serverWs`).
    // - Terminating services finish cleanly once `request()` returns after a Close frame without
    //   waiting for client EOF (including when another owner is pumping into a
    //   `kj::newHttpClient(HttpService&)` socket); half-close without a Close frame and
    //   pass-through proxies using `WebSocket::pumpTo()` match local
    //   `WebSocketImpl::optimizedPumpTo()` and wait for client EOF or abort.
    // - Overload Close(1013) is best-effort: a handler that releases its `WebSocket` before
    //   rejecting `request()` with `OVERLOADED` may cause the client to observe `DISCONNECTED`
    //   instead of Close(1013) (same as legacy `startWebSocket()`); send Close(1013) before
    //   releasing the socket if delivery must be attempted.

    kj::Maybe<kj::EntropySource&> entropySource = kj::none;
    // Cryptographic entropy source for masking client->server WebSocket frames when
    // `startRawWebSocket()` cannot pump the incoming socket directly (for example, non-WebSocketImpl
    // callers or mismatched compression). Because those masked frames may be forwarded verbatim to
    // an external origin server, this must be cryptographically secure whenever untrusted data may
    // reach external servers. Required when `enableRawWebSocket` is `true`.

    kj::Maybe<kj::WebSocketErrorHandler&> webSocketErrorHandler = kj::none;
    // Passed to `kj::newWebSocket()` when constructing raw WebSocket endpoints.

    size_t maxFallbackWebSocketMessageSize = kj::WebSocket::SUGGESTED_MAX_MESSAGE_SIZE;
    // Maximum message size buffered in memory when `startRawWebSocket()` cannot raw-pump a
    // direction (for example, mismatched `permessage-deflate` settings or a non-WebSocketImpl
    // caller such as a message-RPC hop) and falls back to message-level forwarding. Defaults to
    // `kj::WebSocket::SUGGESTED_MAX_MESSAGE_SIZE` (32 MiB) so an untrusted peer cannot force
    // unbounded buffering or decompression. Has no effect when raw ByteStream pumping is active
    // (which streams arbitrary message sizes without buffering).
  };

  static constexpr size_t MAX_INLINE_BODY_SIZE = 16384;
  // The largest response body that LEVEL_3 sends inline.

  HttpOverCapnpFactory(ByteStreamFactory& streamFactory, HeaderIdBundle headerIds,
                       OptimizationLevel peerOptimizationLevel);
  HttpOverCapnpFactory(ByteStreamFactory& streamFactory, HeaderIdBundle headerIds,
                       OptimizationLevel peerOptimizationLevel, Settings settings);
  // Note: `peerOptimizationLevel` use to be optional, but defaulted to LEVEL_1. However, any
  // client still setting this to LEVEL_1 will be unable to talk to any server who is running new
  // code where LEVEL_1 was removed. So if you hit a compile error because your code is not setting
  // this option, you will need to roll back to an older version of Cap'n Proto for now, until you
  // can update all code in production to pass LEVEL_2 here.

  kj::Own<kj::HttpService> capnpToKj(capnp::HttpService::Client rpcService);
  capnp::HttpService::Client kjToCapnp(kj::Own<kj::HttpService> service);

  kj::HttpHeaders capnpToKj(capnp::List<capnp::HttpHeader>::Reader capnpHeaders) const;
  // Returned headers may alias into `capnpHeaders`.

  static kj::Own<kj::WebSocket> connectWebSocket(
      kj::FunctionParam<capnp::WebSocket::Client(capnp::WebSocket::Client)> exchange);
  // Returns a WebSocket whose peer is reached over Cap'n Proto, for protocols that pass WebSocket
  // capabilities outside of an HttpService request.
  //
  // Calls `exchange` once, before returning, with the capability that the peer calls to send
  // messages to the returned WebSocket. `exchange` returns the capability that the returned
  // WebSocket calls to send messages to the peer, which may be a promise, such as a pipelined
  // result of the call that passes the first capability. An HttpService request's WebSockets are
  // connected the same way, so a pump between the returned WebSocket and another one that
  // HttpOverCapnpFactory made shortens the path.

private:
  class InlineResponseBody;
  class ReturnedResponse;

  ByteStreamFactory& streamFactory;
  const kj::HttpHeaderTable& headerTable;
  OptimizationLevel peerOptimizationLevel;
  Settings settings;
  kj::Array<capnp::CommonHeaderName> nameKjToCapnp;
  kj::Array<kj::HttpHeaderId> nameCapnpToKj;
  kj::Array<kj::StringPtr> valueCapnpToKj;
  kj::HashMap<kj::StringPtr, capnp::CommonHeaderValue> valueKjToCapnp;

  class CapnpToKjWebSocketAdapter;
  class KjToCapnpWebSocketAdapter;

  class ClientRequestContextImpl;
  class ConnectClientRequestContextImpl;
  class KjToCapnpHttpServiceAdapter;

  class HttpServiceResponseImpl;
  class HttpOverCapnpConnectResponseImpl;
  class ServerRequestContextImpl;
  class CapnpToKjHttpServiceAdapter;

  capnp::Orphan<capnp::List<capnp::HttpHeader>> headersToCapnp(
      const kj::HttpHeaders& headers, capnp::Orphanage orphanage);
};

capnp::HttpMethod httpMethodToCapnp(const kj::HttpMethod& method);
// Converts `method` for a capnp `HttpMethod` field. Returns `HttpMethod::OTHER` when
// `method.known()` is `OTHER`, in which case `method.name()` must be sent alongside it (as in
// `HttpRequest.methodName`). Throws for CONNECT, which has no capnp::HttpMethod.

kj::HttpMethod httpMethodFromCapnp(capnp::HttpMethod method, capnp::Text::Reader methodName);
// Inverse of httpMethodToCapnp(). `methodName` is only used if `method` is `OTHER`. Throws if
// `method` is not recognized, or if `methodName` is not a valid method name or names CONNECT.

void setHttpMethod(capnp::HttpRequest::Builder request, const kj::HttpMethod& method);
kj::HttpMethod getHttpMethod(capnp::HttpRequest::Reader request);

}  // namespace capnp

CAPNP_END_HEADER
