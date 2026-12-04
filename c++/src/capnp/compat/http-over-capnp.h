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
    // Specifies the protocol optimization level supported by the remote peer. Setting this higher
    // will improve efficiency but breaks compatibility with older peers that don't implement newer
    // levels.

    // There used to be a LEVEL_1, which used `startRequest()`, the original version of the
    // protocol. Support for this level was removed in the v2 branch in order to simplify the code.
    // If you have existing servers in the wild implementing this protocol that don't support
    // LEVEL_2, then your clients will have to stick to Cap'n Proto 1.x until those servers are all
    // updated.

    LEVEL_2
    // Use request(). This is more efficient than startRequest() but won't work with old peers that
    // only implement startRequest().
  };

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

  static kj::Maybe<capnp::WebSocket::Client> tryGetOutgoingCapnpClient(kj::WebSocket& webSocket);
  // If `webSocket` sends its messages as calls on a capnp `WebSocket`, returns that capability.
  // A WebSocket returned by `acceptWebSocket()` on the response of a request that arrived through
  // `kjToCapnp()` does: its outgoing capability is the `downSocket` that the client returned from
  // `startWebSocket()`. So does one returned by `connectWebSocket()` or `newServerWebSocket()`.
  // Returns kj::none for any other WebSocket, including one wrapped by another implementation, and
  // once the WebSocket has been disconnected.
  //
  // This covers the outgoing direction only. `webSocket` still receives the messages the peer
  // sends to the capability `webSocket` handed it, so continuing the WebSocket elsewhere with
  // `newServerWebSocket()` needs the peer's cooperation: it must switch its sends to the new
  // `upSocket`, and the two ends must agree on which messages the old end already handled.

  struct ServerWebSocket {
    kj::Own<kj::WebSocket> webSocket;
    // Receives the messages the client sends to `upSocket`, and sends messages to `downSocket`.

    capnp::WebSocket::Client upSocket;
    // The capability the client sends its messages to.
  };

  static ServerWebSocket newServerWebSocket(capnp::WebSocket::Client downSocket);
  // Like `connectWebSocket()`, for a peer whose capability is already in hand: for example, to
  // continue a WebSocket on a new server whose client already hosts `downSocket`. Hand `upSocket`
  // to the client to complete it. See `tryGetOutgoingCapnpClient()` for what moving an existing
  // WebSocket requires of the client.

private:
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
