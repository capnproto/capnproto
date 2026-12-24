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
    // Clients at every level call `HttpService.request()` and accept streamed, inline and returned
    // responses. Servers at every level accept `HttpRequest.inlineBody` and advertise
    // `HttpService.capInlineRequestBody` in `RequestResults.serverCapabilities`. A LEVEL_3 server
    // may send an inline response or return one, if the request advertises support for it. A
    // LEVEL_3 client may also send a small, synchronously available request body inline in
    // `HttpRequest.inlineBody`, once the peer server has advertised
    // `HttpService.capInlineRequestBody`.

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
    // When sending a request whose body has a known size up to `MAX_INLINE_BODY_SIZE` and can be
    // read synchronously via `AsyncInputStream::tryReadSync()`, send the body inside
    // `HttpRequest.inlineBody` instead of streaming it over a pipelined `requestBody` ByteStream,
    // once a previous `request()` response on the same `kj::HttpService` adapter has advertised
    // `HttpService.capInlineRequestBody` in `RequestResults.serverCapabilities`. The first request
    // on an adapter streams its body while discovering the peer's capabilities. Local
    // `autoReconnect()` clients repeat discovery after each reconnect or controller reset.
    // Other wrappers that can switch targets must guarantee support across all targets or
    // mask the bit, including when forwarding through another RPC connection.
    //
    // This level does not break compatibility with older peers:
    // - A server only uses a response form that the client's request says it reads
    //   (`HttpRequest.maxResponseForm`), answering a client that only reads inline bodies with
    //   startResponse(), and every other client as at LEVEL_2. The clients that this class makes
    //   say that they read a returned response, and do, at every level.
    // - A client only sends `HttpRequest.inlineBody` after the peer advertises
    //   `HttpService.capInlineRequestBody` in `RequestResults.serverCapabilities`. The servers
    //   that this class makes advertise and accept `inlineBody` at every level.
    //
    // The exception is an intermediary that forwards requests or results without honoring the
    // corresponding capabilities:
    // - An intermediary that copies `HttpRequest` into a request of its own and implements
    //   `ClientRequestContext` itself passes `maxResponseForm` on, so it has to read `inlineBody`
    //   and look for a response in the results of `request()`, or lower the field, before a server
    //   behind it uses this level.
    // - An intermediary that forwards `request()` results (e.g. via tail call or copying
    //   `serverCapabilities`) passes `capInlineRequestBody` on, so it must preserve
    //   `HttpRequest.inlineBody` (and not expect a `requestBody` stream when set), or mask off
    //   unsupported bits in `serverCapabilities`.
  };

  static constexpr size_t MAX_INLINE_BODY_SIZE = 16384;
  // The largest response or request body that LEVEL_3 sends inline.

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
