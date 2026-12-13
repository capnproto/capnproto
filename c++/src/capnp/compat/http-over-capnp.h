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
#include <kj/list.h>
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
    // Clients at every level call `HttpService.request()`, accept streamed, inline and returned
    // responses, and implement `ClientRequestContext.startRawWebSocket()`. A LEVEL_3 server may
    // send an inline response or return one, and a LEVEL_4 server may also use
    // `startRawWebSocket()`, if the request advertises support for it. So LEVEL_3 and LEVEL_4 work
    // with any peer.
    //
    // Each level includes the ones below it. LEVEL_5 changes what this side sends when it makes a
    // request, so it depends on what its servers understand: setting it breaks compatibility with
    // servers that don't implement it.

    // There used to be a LEVEL_1, which used `startRequest()`, the original version of the
    // protocol. Support for this level was removed in the v2 branch in order to simplify the code.
    // If you have existing servers in the wild implementing this protocol that don't support
    // LEVEL_2, then your clients will have to stick to Cap'n Proto 1.x until those servers are all
    // updated.

    LEVEL_2,
    // Use request(). This is more efficient than startRequest() but won't work with old peers that
    // only implement startRequest().

    LEVEL_3,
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

    LEVEL_4,
    // As LEVEL_3, and use `ClientRequestContext.startRawWebSocket()` for WebSocket upgrades,
    // carrying raw RFC 6455 frames over a pair of ByteStreams instead of per-message WebSocket
    // RPCs. This enables zero-parse pass-through pumping, arbitrary message sizes, and extension
    // pass-through.
    //
    // Like LEVEL_3, this level does not break compatibility with a peer that fills in its own
    // requests: a server only calls `startRawWebSocket()` if the request sets
    // `HttpRequest.supportsRawWebSocket`, falling back to `startWebSocket()` otherwise. The
    // clients that this class makes set `supportsRawWebSocket` and implement `startRawWebSocket()`
    // at every level. The exception is the same as at LEVEL_3: an intermediary that copies the
    // `HttpRequest` it received and implements `ClientRequestContext` itself has to implement
    // `startRawWebSocket()`, or clear the field, before a server behind it uses this level.

    LEVEL_5
    // As LEVEL_4, and send a request body of known, small size inside request(), as
    // `HttpRequest.inlineBody`, when all of it can be read with tryReadSync(), either at once or
    // one turn of the event loop later. This saves the calls that otherwise stream the body, and
    // the stream capability in the results.
    //
    // A body of that size that cannot be read at once holds its request back for that one turn.
    // If it cannot be read then either, it is streamed as at LEVEL_4. That is the case for every
    // body that is read from a connection or pumped in from another stream. Requests made through
    // this factory while a request is held are held too, and are sent after it in the order in
    // which they were made. A connect() sends the held requests first. See flushHeldRequests()
    // for other calls that have to stay in order with requests.
    //
    // Won't work with old peers, which don't know `inlineBody`. They hand the application a
    // stream that nothing is written to, so an application that reads the body waits until the
    // client cancels the request, and neither side reports an error. Receiving such requests
    // works at every level.
  };

  static constexpr size_t MAX_INLINE_BODY_SIZE = 16384;
  // The largest body that is sent inline, in a response (LEVEL_3) or in a request (LEVEL_5).

  HttpOverCapnpFactory(ByteStreamFactory& streamFactory, HeaderIdBundle headerIds,
                       OptimizationLevel peerOptimizationLevel);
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

  void flushHeldRequests() {
    // Makes the call of every request that is waiting a turn of the event loop for its body (see
    // LEVEL_5), now and in the order in which the requests were made. A body that can be read by
    // now is sent inside its call, and one that cannot is streamed.
    //
    // For a caller that makes other calls to the peer which have to arrive in order with the
    // requests it makes through this factory, such as calls on the capability that an
    // `HttpService` was obtained from. It calls this and then makes its call, with no wait in
    // between. Costs one comparison when nothing is waiting, which is always the case below
    // LEVEL_5.

    if (!heldRequests.empty()) sendHeldRequests();
  }

private:
  class InlineResponseBody;
  class ReturnedResponse;

  ByteStreamFactory& streamFactory;
  const kj::HttpHeaderTable& headerTable;
  OptimizationLevel peerOptimizationLevel;
  kj::Array<capnp::CommonHeaderName> nameKjToCapnp;
  kj::Array<kj::HttpHeaderId> nameCapnpToKj;
  kj::Array<kj::StringPtr> valueCapnpToKj;
  kj::HashMap<kj::StringPtr, capnp::CommonHeaderValue> valueKjToCapnp;

  class HeldRequest {
    // A request that is waiting a turn of the event loop before it makes its call.
  public:
    virtual void send() = 0;
    // Makes the call. Called once, after the request has been removed from `heldRequests`.

    kj::ListLink<HeldRequest> link;
  };

  kj::List<HeldRequest, &HeldRequest::link> heldRequests;
  // In the order in which the requests were made. While it is not empty, a new request waits as
  // well.

  void sendHeldRequests();

  class CapnpToKjWebSocketAdapter;
  class KjToCapnpWebSocketAdapter;
  class RawWebSocketDownStream;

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
