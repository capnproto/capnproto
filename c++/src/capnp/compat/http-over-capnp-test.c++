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
#include <capnp/message.h>
#include <capnp/rpc-twoparty.h>
#include <kj/test.h>

#ifndef TEST_PEER_OPTIMIZATION_LEVEL
#define TEST_PEER_OPTIMIZATION_LEVEL HttpOverCapnpFactory::LEVEL_2
#endif

namespace capnp {
namespace {

KJ_TEST("HttpOverCapnpFactory::capnpToKj rejects out of range common values") {
  MallocMessageBuilder message;
  auto orphanage = message.getOrphanage();

  kj::HttpHeaderTable::Builder headerBuilder;

  ByteStreamFactory streamFactory;
  HttpOverCapnpFactory factory(streamFactory, headerBuilder, TEST_PEER_OPTIMIZATION_LEVEL);

  auto headerTable = headerBuilder.build();

  {
    auto invalidName = orphanage.newOrphan<List<HttpHeader>>(1);
    auto invalidNameHeader = invalidName.get()[0];
    auto common = invalidNameHeader.initCommon();
    common.setName(static_cast<CommonHeaderName>(999));
    common.setValue("value");

    KJ_EXPECT_THROW_MESSAGE("unknown common header name", factory.capnpToKj(invalidName.get()));
  }

  {
    auto invalidName = orphanage.newOrphan<List<HttpHeader>>(1);
    auto invalidNameHeader = invalidName.get()[0];
    auto common = invalidNameHeader.initCommon();
    common.setName(CommonHeaderName::INVALID);
    common.setValue("value");

    KJ_EXPECT_THROW_MESSAGE("unknown common header name", factory.capnpToKj(invalidName.get()));
  }

  {
    auto invalidValue = orphanage.newOrphan<List<HttpHeader>>(1);
    auto invalidValueHeader = invalidValue.get()[0];
    auto common = invalidValueHeader.initCommon();
    common.setName(CommonHeaderName::ACCEPT_CHARSET);
    common.setCommonValue(static_cast<CommonHeaderValue>(999));

    KJ_EXPECT_THROW_MESSAGE("unknown common header value", factory.capnpToKj(invalidValue.get()));
  }
  
  {
    auto invalidValue = orphanage.newOrphan<List<HttpHeader>>(1);
    auto invalidValueHeader = invalidValue.get()[0];
    auto common = invalidValueHeader.initCommon();
    common.setName(CommonHeaderName::ACCEPT_CHARSET);
    common.setCommonValue(CommonHeaderValue::INVALID);

    KJ_EXPECT_THROW_MESSAGE("unknown common header value", factory.capnpToKj(invalidValue.get()));
  }
}

KJ_TEST("HTTP method conversion") {
  // Every method kj lists except CONNECT travels as the capnp enumerant of the same name.
#define EXPECT_ROUND_TRIP(METHOD) \
  KJ_EXPECT(httpMethodToCapnp(kj::HttpMethod::METHOD) == capnp::HttpMethod::METHOD); \
  KJ_EXPECT(httpMethodFromCapnp(capnp::HttpMethod::METHOD, nullptr) == kj::HttpMethod::METHOD);

  KJ_HTTP_FOR_EACH_REQUEST_METHOD(EXPECT_ROUND_TRIP);
#undef EXPECT_ROUND_TRIP

  auto block = KJ_ASSERT_NONNULL(kj::HttpMethod::tryParse("BLOCK"_kj));
  KJ_EXPECT(httpMethodToCapnp(block) == capnp::HttpMethod::OTHER);
  KJ_EXPECT(httpMethodFromCapnp(capnp::HttpMethod::OTHER, "BLOCK") == block);

  // A known method sent as OTHER is recognized as the known method.
  KJ_EXPECT(httpMethodFromCapnp(capnp::HttpMethod::OTHER, "GET") == kj::HttpMethod::GET);

  // CONNECT can't travel in a request call, not even named as OTHER.
  KJ_EXPECT_THROW_MESSAGE("use connect() for CONNECT requests",
      httpMethodToCapnp(kj::HttpMethod::CONNECT));
  KJ_EXPECT_THROW_MESSAGE("use connect() for CONNECT requests",
      httpMethodFromCapnp(capnp::HttpMethod::OTHER, "CONNECT"));

  KJ_EXPECT_THROW_MESSAGE("invalid HTTP method",
      httpMethodFromCapnp(capnp::HttpMethod::OTHER, "BL OCK"));
  KJ_EXPECT_THROW_MESSAGE("invalid HTTP method",
      httpMethodFromCapnp(capnp::HttpMethod::OTHER, nullptr));

  // A long invalid name from the peer isn't copied into the exception wholesale.
  auto longName = kj::str(kj::repeat('X', 100000));
  KJ_IF_SOME(e, kj::runCatchingExceptions([&]() {
    httpMethodFromCapnp(capnp::HttpMethod::OTHER, longName);
  })) {
    KJ_EXPECT(e.getDescription().size() < 200, e.getDescription().size());
  } else {
    KJ_FAIL_EXPECT("expected an exception");
  }

  // Bytes outside ASCII in a bad name are escaped, so they don't reach logs raw.
  KJ_IF_SOME(e, kj::runCatchingExceptions([&]() {
    httpMethodFromCapnp(capnp::HttpMethod::OTHER, "BL\xc3\xb6" "CK");
  })) {
    for (char c: e.getDescription()) {
      KJ_EXPECT(static_cast<kj::byte>(c) < 0x80, e.getDescription());
    }
  } else {
    KJ_FAIL_EXPECT("expected an exception");
  }
  KJ_EXPECT_THROW_MESSAGE("unknown method",
      httpMethodFromCapnp(static_cast<capnp::HttpMethod>(100), nullptr));

  capnp::MallocMessageBuilder message;
  auto request = message.initRoot<capnp::HttpRequest>();
  setHttpMethod(request, block);
  KJ_EXPECT(request.getMethod() == capnp::HttpMethod::OTHER);
  KJ_EXPECT(request.getMethodName() == "BLOCK");
  KJ_EXPECT(getHttpMethod(request.asReader()) == block);

  setHttpMethod(request, kj::HttpMethod::POST);
  KJ_EXPECT(request.getMethod() == capnp::HttpMethod::POST);
  KJ_EXPECT(!request.hasMethodName());
  KJ_EXPECT(getHttpMethod(request.asReader()) == kj::HttpMethod::POST);
}

// =======================================================================================

kj::Promise<void> expectRead(kj::AsyncInputStream& in, kj::StringPtr expected) {
  if (expected.size() == 0) return kj::READY_NOW;

  auto buffer = kj::heapArray<char>(expected.size());

  auto promise = in.tryRead(buffer.begin(), 1, buffer.size());
  return promise.then([&in,expected,buffer=kj::mv(buffer)](size_t amount) {
    if (amount == 0) {
      KJ_FAIL_ASSERT("expected data never sent", expected);
    }

    auto actual = buffer.first(amount);
    if (actual != expected.first(amount)) {
      KJ_FAIL_ASSERT("data from stream doesn't match expected", expected, actual);
    }

    return expectRead(in, expected.slice(amount));
  });
}

enum Direction {
  CLIENT_TO_SERVER,
  SERVER_TO_CLIENT
};

struct TestStep {
  Direction direction;
  kj::StringPtr send;
  kj::StringPtr receive;

  constexpr TestStep(Direction direction, kj::StringPtr send, kj::StringPtr receive)
      : direction(direction), send(send), receive(receive) {}
  constexpr TestStep(Direction direction, kj::StringPtr data)
      : direction(direction), send(data), receive(data) {}
};

constexpr TestStep TEST_STEPS[] = {
  // Test basic request.
  {
    CLIENT_TO_SERVER,

    "GET / HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "\r\n"
    "foo"_kj
  },

  // Try PUT, vary path, vary status
  {
    CLIENT_TO_SERVER,

    "PUT /foo/bar HTTP/1.1\r\n"
    "Content-Length: 5\r\n"
    "Host: example.com\r\n"
    "\r\n"
    "corge"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 403 Unauthorized\r\n"
    "Content-Length: 4\r\n"
    "\r\n"
    "nope"_kj
  },

  // A method not listed in KJ_HTTP_FOR_EACH_METHOD.
  {
    CLIENT_TO_SERVER,

    "BLOCK /foo/bar HTTP/1.1\r\n"
    "Content-Length: 5\r\n"
    "Host: example.com\r\n"
    "\r\n"
    "corge"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "\r\n"
    "foo"_kj
  },

  // An OTHER method without a body. Like any method but GET and HEAD, the client sends an explicit
  // Content-Length: 0.
  {
    CLIENT_TO_SERVER,

    "GEOLOCATION /foo/bar HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,

    "GEOLOCATION /foo/bar HTTP/1.1\r\n"
    "Content-Length: 0\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "\r\n"
    "foo"_kj
  },

  // HEAD request
  {
    CLIENT_TO_SERVER,

    "HEAD /foo/bar HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 4\r\n"
    "\r\n"_kj
  },

  // Empty-body response
  {
    CLIENT_TO_SERVER,

    "GET /foo/bar HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 304 Not Modified\r\n"
    "Server: foo\r\n"
    "\r\n"_kj
  },

  // Chonky body
  {
    CLIENT_TO_SERVER,

    "POST / HTTP/1.1\r\n"
    "Transfer-Encoding: chunked\r\n"
    "Host: example.com\r\n"
    "\r\n"
    "3\r\n"
    "foo\r\n"
    "5\r\n"
    "corge\r\n"
    "0\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Transfer-Encoding: chunked\r\n"
    "\r\n"
    "6\r\n"
    "barbaz\r\n"
    "6\r\n"
    "garply\r\n"
    "0\r\n"
    "\r\n"_kj
  },

  // Streaming
  {
    CLIENT_TO_SERVER,

    "POST / HTTP/1.1\r\n"
    "Content-Length: 9\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "foo"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "bar"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "baz"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Transfer-Encoding: chunked\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "6\r\n"
    "barbaz\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "6\r\n"
    "garply\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "0\r\n"
    "\r\n"_kj
  },

  // Bidirectional.
  {
    CLIENT_TO_SERVER,

    "POST / HTTP/1.1\r\n"
    "Content-Length: 9\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Transfer-Encoding: chunked\r\n"
    "\r\n"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "foo"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "6\r\n"
    "barbaz\r\n"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "bar"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "6\r\n"
    "garply\r\n"_kj,
  },
  {
    CLIENT_TO_SERVER,

    "baz"_kj,
  },
  {
    SERVER_TO_CLIENT,

    "0\r\n"
    "\r\n"_kj
  },

  // Test headers being re-ordered by KJ. This isn't necessary behavior, but it does prove that
  // we're not testing a pure streaming pass-through...
  {
    CLIENT_TO_SERVER,

    "GET / HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "Accept: text/html\r\n"
    "Foo-Header: 123\r\n"
    "User-Agent: kj\r\n"
    "Accept-Language: en\r\n"
    "\r\n"_kj,

    "GET / HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "Accept-Language: en\r\n"
    "Accept: text/html\r\n"
    "User-Agent: kj\r\n"
    "Foo-Header: 123\r\n"
    "\r\n"_kj
  },
  {
    SERVER_TO_CLIENT,

    "HTTP/1.1 200 OK\r\n"
    "Server: kj\r\n"
    "Bar: 321\r\n"
    "Content-Length: 3\r\n"
    "\r\n"
    "foo"_kj,

    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "Server: kj\r\n"
    "Bar: 321\r\n"
    "\r\n"
    "foo"_kj
  },

  // We finish up a request with no response, to test cancellation.
  {
    CLIENT_TO_SERVER,

    "GET / HTTP/1.1\r\n"
    "Host: example.com\r\n"
    "\r\n"_kj,
  },
};

class OneConnectNetworkAddress final: public kj::NetworkAddress {
public:
  OneConnectNetworkAddress(kj::Own<kj::AsyncIoStream> stream)
      : stream(kj::mv(stream)) {}

  kj::Promise<kj::Own<kj::AsyncIoStream>> connect() override {
    auto result = KJ_ASSERT_NONNULL(kj::mv(stream));
    stream = kj::none;
    return kj::mv(result);
  }

  kj::Own<kj::ConnectionReceiver> listen() override { KJ_UNIMPLEMENTED("test"); }
  kj::Own<kj::NetworkAddress> clone() override { KJ_UNIMPLEMENTED("test"); }
  kj::String toString() override { KJ_UNIMPLEMENTED("test"); }

private:
  kj::Maybe<kj::Own<kj::AsyncIoStream>> stream;
};

void runEndToEndTests(kj::Timer& timer, kj::HttpHeaderTable& headerTable,
                      HttpOverCapnpFactory& clientFactory, HttpOverCapnpFactory& serverFactory,
                      kj::WaitScope& waitScope) {
  auto clientPipe = kj::newTwoWayPipe();
  auto serverPipe = kj::newTwoWayPipe();

  OneConnectNetworkAddress oneConnectAddr(kj::mv(serverPipe.ends[0]));

  auto backHttp = kj::newHttpClient(timer, headerTable, oneConnectAddr);
  auto backCapnp = serverFactory.kjToCapnp(kj::newHttpService(*backHttp));
  auto frontCapnp = clientFactory.capnpToKj(backCapnp);
  kj::HttpServerSettings frontSettings;
  frontSettings.allowOtherMethods = true;
  kj::HttpServer frontKj(timer, headerTable, *frontCapnp, frontSettings);
  auto listenTask = frontKj.listenHttp(kj::mv(clientPipe.ends[1]))
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  for (auto& step: TEST_STEPS) {
    KJ_CONTEXT(step.send);

    kj::AsyncOutputStream* out;
    kj::AsyncInputStream* in;

    switch (step.direction) {
      case CLIENT_TO_SERVER:
        out = clientPipe.ends[0];
        in = serverPipe.ends[1];
        break;
      case SERVER_TO_CLIENT:
        out = serverPipe.ends[1];
        in = clientPipe.ends[0];
        break;
    }

    auto writePromise = out->write(step.send.asBytes());
    auto readPromise = expectRead(*in, step.receive);
    if (!writePromise.poll(waitScope)) {
      if (readPromise.poll(waitScope)) {
        readPromise.wait(waitScope);
        KJ_FAIL_ASSERT("write hung, read worked fine");
      } else {
        KJ_FAIL_ASSERT("write and read both hung");
      }
    }

    writePromise.wait(waitScope);
    KJ_ASSERT(readPromise.poll(waitScope), "read hung");
    readPromise.wait(waitScope);
  }

  // The last test message was a request with no response. If we now close the client end, this
  // should propagate all the way through to close the server end!
  clientPipe.ends[0] = nullptr;
  auto lastRead = serverPipe.ends[1]->readAllText();
  KJ_ASSERT(lastRead.poll(waitScope), "last read hung");
  KJ_EXPECT(lastRead.wait(waitScope) == nullptr);
}

KJ_TEST("HTTP-over-Cap'n-Proto E2E, no path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, factory1, factory2, waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto E2E, with path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, factory, factory, waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto 205 bug with HttpClientAdapter") {
  // Test that a 205 with a hanging body doesn't prevent headers from being delivered. (This was
  // a bug at one point. See, 205 responses are supposed to have empty bodies. But they must
  // explicitly indicate an empty body. http-over-capnp, though, *assumed* an empty body when it
  // saw a 205. But, on the client side, when HttpClientAdapter sees an empty body, it blocks
  // delivery of the *headers* until the service promise resolves, in order to avoid prematurely
  // cancelling the service. But on the server side, the service method is left hanging because
  // it's waiting for the 205 to actually produce its empty body. If that didn't make any sense,
  // consider yourself lucky.)

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  auto pipe = kj::newTwoWayPipe();

  OneConnectNetworkAddress oneConnectAddr(kj::mv(pipe.ends[0]));

  auto backHttp = kj::newHttpClient(timer, *headerTable, oneConnectAddr);
  auto backCapnp = factory.kjToCapnp(kj::newHttpService(*backHttp));
  auto frontCapnp = factory.capnpToKj(backCapnp);

  auto frontClient = kj::newHttpClient(*frontCapnp);

  auto req = frontClient->request(kj::HttpMethod::GET, "/", kj::HttpHeaders(*headerTable));

  {
    auto readPromise = expectRead(*pipe.ends[1], "GET / HTTP/1.1\r\n\r\n");
    KJ_ASSERT(readPromise.poll(waitScope));
    readPromise.wait(waitScope);
  }

  KJ_EXPECT(!req.response.poll(waitScope));

  {
    // A 205 response with no content-length or transfer-encoding is terminated by EOF (but also
    // the body is required to be empty). We don't send the EOF yet, just the response line and
    // empty headers.
    pipe.ends[1]->write("HTTP/1.1 205 Reset Content\r\n\r\n"_kjb).wait(waitScope);
  }

  // On the client end, we should get a response now!
  KJ_ASSERT(req.response.poll(waitScope));

  auto resp = req.response.wait(waitScope);
  KJ_EXPECT(resp.statusCode == 205);

  // But the body is still blocked.
  auto promise = resp.body->readAllText();
  KJ_EXPECT(!promise.poll(waitScope));

  // OK now send the EOF it's waiting for.
  pipe.ends[1]->shutdownWrite();

  // And now the body is unblocked.
  KJ_ASSERT(promise.poll(waitScope));
  KJ_EXPECT(promise.wait(waitScope) == "");
}

// =======================================================================================

class WebSocketAccepter final: public kj::HttpService {
public:
  WebSocketAccepter(kj::HttpHeaderTable& headerTable,
                    kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller,
                    kj::Promise<void> done)
      : headerTable(headerTable), fulfiller(kj::mv(fulfiller)), done(kj::mv(done)) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    kj::HttpHeaders respHeaders(headerTable);
    respHeaders.addPtrPtr("X-Foo", "bar");
    fulfiller->fulfill(response.acceptWebSocket(respHeaders));
    return kj::mv(done);
  }

private:
  kj::HttpHeaderTable& headerTable;
  kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller;
  kj::Promise<void> done;
};

void runWebSocketBasicTestCase(
    kj::WebSocket& clientWs, kj::WebSocket& serverWs, kj::WaitScope& waitScope) {
  // Called by `runWebSocketTests()`.

  {
    auto promise = clientWs.send("foo"_kj);
    auto message = serverWs.receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "foo");
  }

  {
    auto promise = serverWs.send("bar"_kjb);
    auto message = clientWs.receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::Array<kj::byte>>());
    KJ_EXPECT(kj::str(message.get<kj::Array<kj::byte>>().asChars()) == "bar");
  }

  {
    auto promise = clientWs.close(1234, "baz"_kj);
    auto message = serverWs.receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::WebSocket::Close>());
    KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1234);
    KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "baz");
  }

  {
    serverWs.disconnect();
    auto receivePromise = clientWs.receive();
    KJ_EXPECT(receivePromise.poll(waitScope));
    KJ_EXPECT_THROW(DISCONNECTED, receivePromise.wait(waitScope));
  }
}

void runWebSocketAbortTestCase(
    kj::WebSocket& clientWs, kj::WebSocket& serverWs, kj::WaitScope& waitScope) {
  auto onAbort = serverWs.whenAborted();
  KJ_EXPECT(!onAbort.poll(waitScope));
  clientWs.abort();

  // At one time, this promise hung forever.
  KJ_EXPECT(onAbort.poll(waitScope));
  onAbort.wait(waitScope);
}

void runWebSocketTests(kj::HttpHeaderTable& headerTable,
                       HttpOverCapnpFactory& clientFactory, HttpOverCapnpFactory& serverFactory,
                       kj::WaitScope& waitScope) {
  // We take a different approach here, because writing out raw WebSocket frames is a pain.
  // It's easier to test WebSockets at the KJ API level.

  for (auto testCase: {
    runWebSocketBasicTestCase,
    runWebSocketAbortTestCase,
  }) {
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();

    auto back = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
      headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto front = clientFactory.capnpToKj(back);
    auto client = kj::newHttpClient(*front);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(headerTable)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());

    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    testCase(*clientWs, *serverWs, waitScope);
  }
}

void runWebSocketOverloadTest(kj::HttpHeaderTable& headerTable,
                              HttpOverCapnpFactory& clientFactory,
                              HttpOverCapnpFactory& serverFactory,
                              kj::WaitScope& waitScope) {
  enum class Scenario { IDLE, PENDING_WRITE, CLOSED };
  for (auto scenario: {Scenario::IDLE, Scenario::PENDING_WRITE, Scenario::CLOSED}) {
    KJ_CONTEXT(static_cast<int>(scenario));
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();

    auto back = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
        headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto front = clientFactory.capnpToKj(back);
    auto client = kj::newHttpClient(*front);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(headerTable)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());

    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);
    if (scenario == Scenario::PENDING_WRITE) {
      auto send = serverWs->send("message before overload"_kj);
      KJ_EXPECT(!send.poll(waitScope));
      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));

      KJ_EXPECT_THROW(DISCONNECTED, send.wait(waitScope));
      KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    } else if (scenario == Scenario::CLOSED) {
      auto close = serverWs->close(1234, "closed before overload"_kj);
      auto message = clientWs->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::WebSocket::Close>());
      KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1234);
      KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "closed before overload");
      close.wait(waitScope);

      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
      KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    } else {
      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));

      auto message = clientWs->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::WebSocket::Close>());
      KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1013);
      KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "Service overloaded; retry later.");
    }
  }
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket, no path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  runWebSocketTests(*headerTable, factory1, factory2, waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket, with path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  runWebSocketTests(*headerTable, factory, factory, waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket reports overload") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  runWebSocketOverloadTest(*headerTable, factory1, factory2, waitScope);
}

KJ_TEST("HttpOverCapnpFactory::connectWebSocket()") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  for (auto testCase: {
    runWebSocketBasicTestCase,
    runWebSocketAbortTestCase,
  }) {
    // The server side receives the client's capability first, as the callee of an RPC that
    // carries it would, and the client side gets the server's capability back as a promise.
    auto serverCapPaf = kj::newPromiseAndFulfiller<capnp::WebSocket::Client>();
    kj::Own<kj::WebSocket> serverWs;
    auto clientWs = HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client clientCap) {
      serverWs = HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client serverCap) {
        serverCapPaf.fulfiller->fulfill(kj::mv(serverCap));
        return kj::mv(clientCap);
      });
      return capnp::WebSocket::Client(kj::mv(serverCapPaf.promise));
    });

    testCase(*clientWs, *serverWs, waitScope);
  }
}

KJ_TEST("HttpOverCapnpFactory::connectWebSocket() sends before the peer's capability resolves") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto serverCapPaf = kj::newPromiseAndFulfiller<capnp::WebSocket::Client>();
  kj::Maybe<capnp::WebSocket::Client> clientCap;
  auto clientWs = HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client cap) {
    clientCap = kj::mv(cap);
    return capnp::WebSocket::Client(kj::mv(serverCapPaf.promise));
  });
  auto sent = clientWs->send("early"_kj);
  KJ_EXPECT(!sent.poll(waitScope));

  auto serverWs = HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client serverCap) {
    serverCapPaf.fulfiller->fulfill(kj::mv(serverCap));
    return KJ_ASSERT_NONNULL(kj::mv(clientCap));
  });
  auto message = serverWs->receive().wait(waitScope);
  sent.wait(waitScope);
  KJ_ASSERT(message.is<kj::String>());
  KJ_EXPECT(message.get<kj::String>() == "early");
}

KJ_TEST("HttpOverCapnpFactory::connectWebSocket() sockets pumped to each other") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  // Returns a socket connected to a new socket in `peerWs`.
  auto connect = [&](kj::Own<kj::WebSocket>& peerWs) {
    return HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client cap) {
      kj::Maybe<capnp::WebSocket::Client> peerCap;
      peerWs = HttpOverCapnpFactory::connectWebSocket([&](capnp::WebSocket::Client c) {
        peerCap = kj::mv(c);
        return kj::mv(cap);
      });
      return KJ_ASSERT_NONNULL(kj::mv(peerCap));
    });
  };

  // A client and a server, connected through a middle that pumps both ways.
  kj::Own<kj::WebSocket> clientWs;
  kj::Own<kj::WebSocket> serverWs;
  auto middleToClient = connect(clientWs);
  auto middleToServer = connect(serverWs);
  auto upPump = middleToClient->pumpTo(*middleToServer);
  auto downPump = middleToServer->pumpTo(*middleToClient);

  {
    auto promise = clientWs->send("foo"_kj);
    auto message = serverWs->receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "foo");
  }

  {
    auto promise = serverWs->send("bar"_kjb);
    auto message = clientWs->receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::Array<kj::byte>>());
    KJ_EXPECT(kj::str(message.get<kj::Array<kj::byte>>().asChars()) == "bar");
  }

  // The pumps shortened the path, so messages no longer need them.
  upPump = nullptr;
  downPump = nullptr;

  {
    auto promise = serverWs->send("qux"_kj);
    auto message = clientWs->receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "qux");
  }

  {
    auto promise = clientWs->close(1234, "baz"_kj);
    auto message = serverWs->receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::WebSocket::Close>());
    KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1234);
    KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "baz");
  }

  {
    auto promise = serverWs->close(4321, "corge"_kj);
    auto message = clientWs->receive().wait(waitScope);
    promise.wait(waitScope);
    KJ_ASSERT(message.is<kj::WebSocket::Close>());
    KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 4321);
    KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "corge");
  }
}

// =======================================================================================
// bug fixes

class HangingHttpService final: public kj::HttpService {
public:
  HangingHttpService(bool& called, bool& destroyed)
      : called(called), destroyed(destroyed) {}
  ~HangingHttpService() noexcept(false) {
    destroyed = true;
  }

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    called = true;
    return kj::NEVER_DONE;
  }

private:
  bool& called;
  bool& destroyed;
};

KJ_TEST("HttpService isn't destroyed while call outstanding") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  bool called = false;
  bool destroyed = false;
  auto service = factory.kjToCapnp(kj::heap<HangingHttpService>(called, destroyed));

  KJ_EXPECT(!called);
  KJ_EXPECT(!destroyed);

  auto req = service.requestRequest();
  auto httpReq = req.initRequest();
  httpReq.setMethod(capnp::HttpMethod::GET);
  httpReq.setUrl("/");
  auto promise = req.send();
  service = nullptr;

  KJ_EXPECT(!promise.poll(waitScope));

  KJ_EXPECT(called);
  KJ_EXPECT(!destroyed);
}

KJ_TEST("HTTP-over-Cap'n-Proto won't send CONNECT in request()") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  auto headerTable = tableBuilder.build();

  class NoRequestServer final: public capnp::HttpService::Server {
  protected:
    kj::Promise<void> request(RequestContext context) override {
      KJ_FAIL_ASSERT("request() reached the server");
    }
  };

  class NoResponse final: public kj::HttpService::Response {
  public:
    kj::Own<kj::AsyncOutputStream> send(
        uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize) override {
      KJ_UNREACHABLE;
    }

    kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
      KJ_UNREACHABLE;
    }
  };

  auto frontService = factory.capnpToKj(kj::heap<NoRequestServer>());
  kj::NullStream requestBody;
  NoResponse response;
  KJ_EXPECT_THROW_MESSAGE("use connect() for CONNECT requests",
      frontService->request(kj::HttpMethod::CONNECT, "example.org:443",
          kj::HttpHeaders(*headerTable), requestBody, response).wait(waitScope));
}


class ConnectWriteCloseService final: public kj::HttpService {
  // A simple CONNECT server that will accept a connection, write some data and close the
  // connection.
public:
  ConnectWriteCloseService(kj::HttpHeaderTable& headerTable)
      : headerTable(headerTable) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, kj::HttpService::Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(
      kj::StringPtr host, const kj::HttpHeaders& headers, kj::AsyncIoStream& io,
      kj::HttpService::ConnectResponse& response,
      kj::HttpConnectSettings settings) override {
    response.accept(200, "OK", kj::HttpHeaders(headerTable));
    return io.write("test"_kjb).then([&io]() mutable {
      io.shutdownWrite();
    });
  }

private:
  kj::HttpHeaderTable& headerTable;
};

class ConnectWriteRespService final: public kj::HttpService {
public:
  ConnectWriteRespService(kj::HttpHeaderTable& headerTable)
      : headerTable(headerTable) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, kj::HttpService::Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(
      kj::StringPtr host, const kj::HttpHeaders& headers, kj::AsyncIoStream& io,
      kj::HttpService::ConnectResponse& response,
      kj::HttpConnectSettings settings) override {
    response.accept(200, "OK", kj::HttpHeaders(headerTable));
    // TODO(later): `io.pumpTo(io).ignoreResult;` doesn't work here,
    // it causes startTls to come back in a loop. The below avoids this.
    auto buffer = kj::heapArray<byte>(4096);
    return manualPumpLoop(buffer, io).attach(kj::mv(buffer));
  }

  kj::Promise<void> manualPumpLoop(kj::ArrayPtr<byte> buffer, kj::AsyncIoStream& io) {
    return io.tryRead(buffer.begin(), 1, buffer.size()).then(
        [this,&io,buffer](size_t amount) mutable -> kj::Promise<void> {
      if (amount == 0) { return kj::READY_NOW; }
      return io.write(buffer.first(amount)).then([this,&io,buffer]() mutable -> kj::Promise<void>  {
        return manualPumpLoop(buffer, io);
      });
    });
  }

private:
  kj::HttpHeaderTable& headerTable;
};

class ConnectRejectService final: public kj::HttpService {
  // A simple CONNECT server that will reject a connection.
public:
  ConnectRejectService(kj::HttpHeaderTable& headerTable)
      : headerTable(headerTable) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, kj::HttpService::Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(
      kj::StringPtr host, const kj::HttpHeaders& headers, kj::AsyncIoStream& io,
      kj::HttpService::ConnectResponse& response,
      kj::HttpConnectSettings settings) override {
    auto body = response.reject(500, "Internal Server Error", kj::HttpHeaders(headerTable), 5);
    return body->write("Error"_kjb).attach(kj::mv(body));
  }

private:
  kj::HttpHeaderTable& headerTable;
};

KJ_TEST("HTTP-over-Cap'n-Proto Connect with close") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto pipe = kj::newTwoWayPipe();

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  kj::Own<kj::HttpHeaderTable> table = tableBuilder.build();
  ConnectWriteCloseService service(*table);
  kj::HttpServer server(timer, *table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(*table, *pipe.ends[1]);

  capnp::HttpService::Client httpService = factory.kjToCapnp(newHttpService(*client));
  auto frontCapnpHttpService = factory.capnpToKj(httpService);

  struct ResponseImpl final: public kj::HttpService::ConnectResponse {
    kj::Own<kj::PromiseFulfiller<kj::HttpClient::ConnectRequest::Status>> fulfiller;
    ResponseImpl(kj::Own<kj::PromiseFulfiller<kj::HttpClient::ConnectRequest::Status>> fulfiller)
      : fulfiller(kj::mv(fulfiller)) {}
    void accept(uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers) override {
      KJ_REQUIRE(statusCode >= 200 && statusCode < 300, "the statusCode must be 2xx for accept");
      fulfiller->fulfill(
        kj::HttpClient::ConnectRequest::Status(
          statusCode,
          kj::str(statusText),
          kj::heap(headers.clone()),
          kj::none
        )
      );
    }

    kj::Own<kj::AsyncOutputStream> reject(
        uint statusCode,
        kj::StringPtr statusText,
        const kj::HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize) override {
      KJ_UNREACHABLE;
    }
  };

  auto clientPipe = kj::newTwoWayPipe();
  auto paf = kj::newPromiseAndFulfiller<kj::HttpClient::ConnectRequest::Status>();
  ResponseImpl response(kj::mv(paf.fulfiller));

  auto promise = frontCapnpHttpService->connect(
      "https://example.org"_kj, kj::HttpHeaders(*table), *clientPipe.ends[0],
      response, {}).attach(kj::mv(clientPipe.ends[0]));

  paf.promise.then(
      [io = kj::mv(clientPipe.ends[1])](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);

    auto buf = kj::heapArray<char>(4);
    return io->tryRead(buf.begin(), 4, 4).then(
        [buf = kj::mv(buf), io = kj::mv(io)](size_t count) mutable {
      KJ_ASSERT(count == 4, "Expecting the stream to read 4 chars.");
      return io->tryRead(buf.begin(), 1, 1).then(
          [buf = kj::mv(buf)](size_t count) mutable {
        KJ_ASSERT(count == 0, "Expecting the stream to get disconnected.");
      }).attach(kj::mv(io));
    });
  }).wait(waitScope);

  listenTask.wait(waitScope);
}


KJ_TEST("HTTP-over-Cap'n-Proto Connect Reject") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto pipe = kj::newTwoWayPipe();

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  kj::Own<kj::HttpHeaderTable> table = tableBuilder.build();
  ConnectRejectService service(*table);
  kj::HttpServer server(timer, *table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(*table, *pipe.ends[1]);

  capnp::HttpService::Client httpService = factory.kjToCapnp(newHttpService(*client));
  auto frontCapnpHttpService = factory.capnpToKj(httpService);

  struct ResponseImpl final: public kj::HttpService::ConnectResponse {
    kj::Own<kj::PromiseFulfiller<kj::Own<kj::AsyncInputStream>>> fulfiller;
    ResponseImpl(kj::Own<kj::PromiseFulfiller<kj::Own<kj::AsyncInputStream>>> fulfiller)
      : fulfiller(kj::mv(fulfiller)) {}
    void accept(uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers) override {
      KJ_UNREACHABLE;
    }

    kj::Own<kj::AsyncOutputStream> reject(
        uint statusCode,
        kj::StringPtr statusText,
        const kj::HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize) override {
      KJ_ASSERT(statusCode == 500);
      KJ_ASSERT(statusText == "Internal Server Error");
      KJ_ASSERT(expectedBodySize.orDefault(5));
      auto pipe = kj::newOneWayPipe();
      fulfiller->fulfill(kj::mv(pipe.in));
      return kj::mv(pipe.out);
    }
  };

  auto clientPipe = kj::newTwoWayPipe();
  auto paf = kj::newPromiseAndFulfiller<kj::Own<kj::AsyncInputStream>>();
  ResponseImpl response(kj::mv(paf.fulfiller));

  auto promise = frontCapnpHttpService->connect(
      "https://example.org"_kj, kj::HttpHeaders(*table), *clientPipe.ends[0],
      response, {}).attach(kj::mv(clientPipe.ends[0]));

  paf.promise.then(
      [](auto body) mutable {
    auto buf = kj::heapArray<char>(5);
    return body->tryRead(buf.begin(), 5, 5).then(
        [buf = kj::mv(buf), body = kj::mv(body)](size_t count) mutable {
      KJ_ASSERT(count == 5, "Expecting the stream to read 5 chars.");
    });
  }).attach(kj::mv(promise)).wait(waitScope);

  listenTask.wait(waitScope);
}

kj::Promise<void> expectEnd(kj::AsyncInputStream& in) {
  static char buffer;

  auto promise = in.tryRead(&buffer, 1, 1);
  return promise.then([](size_t amount) {
    KJ_ASSERT(amount == 0, "expected EOF");
  });
}

// Fills in the tlsStarter of every CONNECT it passes on with `startTls`.
class StartTlsHttpClient final: public kj::HttpClient {
public:
  StartTlsHttpClient(kj::HttpClient& inner, kj::Function<kj::Promise<void>()> startTls)
      : inner(inner), startTls(kj::mv(startTls)) {}

  kj::Promise<WebSocketResponse> openWebSocket(
    kj::StringPtr url, const kj::HttpHeaders& headers) override { KJ_UNREACHABLE; }
  Request request(kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
                kj::Maybe<uint64_t> expectedBodySize = kj::none) override { KJ_UNREACHABLE; }

  ConnectRequest connect(kj::StringPtr host, const kj::HttpHeaders& headers,
      kj::HttpConnectSettings settings) override {
    KJ_IF_SOME(starter, settings.tlsStarter) {
      starter = [this](kj::StringPtr) { return startTls(); };
    }
    return inner.connect(host, headers, settings);
  }

private:
  kj::HttpClient& inner;
  kj::Function<kj::Promise<void>()> startTls;
};

KJ_TEST("HTTP-over-Cap'n-Proto Connect with startTls") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto pipe = kj::newTwoWayPipe();

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  kj::Own<kj::HttpHeaderTable> table = tableBuilder.build();
  ConnectWriteRespService service(*table);
  kj::HttpServer server(timer, *table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(*table, *pipe.ends[1]);

  // Only need this wrapper to define a dummy tlsStarter.
  auto wrappedClient = kj::heap<StartTlsHttpClient>(
      *client, []() -> kj::Promise<void> { return kj::READY_NOW; });
  capnp::HttpService::Client httpService = factory.kjToCapnp(newHttpService(*wrappedClient));
  auto frontCapnpHttpService = factory.capnpToKj(httpService);

  auto frontCapnpHttpClient = kj::newHttpClient(*frontCapnpHttpService);

  kj::Own<kj::TlsStarterCallback> tlsStarter = kj::heap<kj::TlsStarterCallback>();
  kj::HttpConnectSettings settings = { .useTls = false, .tlsStarter = kj::none };
  settings.tlsStarter = tlsStarter;

  auto request = frontCapnpHttpClient->connect(
      "https://example.org"_kj, kj::HttpHeaders(*table), settings);

  KJ_ASSERT(*tlsStarter != kj::none);

  request.status.then(
      [io=kj::mv(request.connection), &tlsStarter](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);

    return KJ_ASSERT_NONNULL(*tlsStarter)("example.com").then([io = kj::mv(io)]() mutable {
      return io->write("hello"_kjb).then([io = kj::mv(io)]() mutable {
        auto buffer = kj::heapArray<byte>(5);
        return io->tryRead(buffer.begin(), 5, 5).then(
            [io = kj::mv(io), buffer = kj::mv(buffer)](size_t) mutable {
          io->shutdownWrite();
          return expectEnd(*io).attach(kj::mv(io));
        });
      });
    });
  }).wait(waitScope);

  listenTask.wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto Connect reports the outcome of startTls") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto pipe = kj::newTwoWayPipe();
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
  kj::Own<kj::HttpHeaderTable> table = tableBuilder.build();
  ConnectWriteRespService service(*table);
  kj::HttpServer server(timer, *table, service);
  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
  auto client = newHttpClient(*table, *pipe.ends[1]);

  // The upgrade on the far side of the capnp hop takes as long as the test says, and fails.
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> upgrade;
  auto wrappedClient = kj::heap<StartTlsHttpClient>(*client, [&upgrade]() {
    auto paf = kj::newPromiseAndFulfiller<void>();
    upgrade = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  });
  capnp::HttpService::Client httpService = factory.kjToCapnp(newHttpService(*wrappedClient));
  auto frontCapnpHttpService = factory.capnpToKj(httpService);
  auto frontCapnpHttpClient = kj::newHttpClient(*frontCapnpHttpService);

  kj::TlsStarterCallback tlsStarter;
  auto request = frontCapnpHttpClient->connect(
      "https://example.org"_kj, kj::HttpHeaders(*table), {.useTls = false, .tlsStarter = tlsStarter});
  KJ_ASSERT(request.status.wait(waitScope).statusCode == 200);

  auto started = KJ_ASSERT_NONNULL(tlsStarter)("example.com");
  KJ_EXPECT(!started.poll(waitScope));
  KJ_ASSERT_NONNULL(upgrade)->reject(KJ_EXCEPTION(FAILED, "handshake failed"));
  KJ_EXPECT_THROW_MESSAGE("handshake failed", started.wait(waitScope));

  request.connection->shutdownWrite();
  expectEnd(*request.connection).wait(waitScope);
  listenTask.wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket LEVEL_2 and LEVEL_3 interoperability") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  struct LevelPair {
    HttpOverCapnpFactory::OptimizationLevel clientLevel;
    HttpOverCapnpFactory::OptimizationLevel serverLevel;
  };
  LevelPair pairs[] = {
    { HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3 },
    { HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_2 },
    { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3 },
  };

  for (auto pair: pairs) {
    KJ_CONTEXT(static_cast<int>(pair.clientLevel), static_cast<int>(pair.serverLevel));
    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(streamFactory1, tableBuilder, pair.clientLevel);
    HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, pair.serverLevel);
    auto headerTable = tableBuilder.build();

    for (auto testCase: {runWebSocketBasicTestCase, runWebSocketAbortTestCase}) {
      auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
      auto donePaf = kj::newPromiseAndFulfiller<void>();

      auto back = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
          *headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
      auto front = clientFactory.capnpToKj(kj::mv(back));
      auto client = kj::newHttpClient(*front);

      auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*headerTable)).wait(waitScope);
      KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
      auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
      auto serverWs = wsPaf.promise.wait(waitScope);

      testCase(*clientWs, *serverWs, waitScope);
    }

    // Also check overload close (1013) at this level pair.
    {
      auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
      auto donePaf = kj::newPromiseAndFulfiller<void>();

      auto back = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
          *headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
      auto front = clientFactory.capnpToKj(kj::mv(back));
      auto client = kj::newHttpClient(*front);

      auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*headerTable)).wait(waitScope);
      KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
      auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
      auto serverWs = wsPaf.promise.wait(waitScope);

      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
      auto message = clientWs->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::WebSocket::Close>());
      KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1013);
      KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "Service overloaded; retry later.");
    }
  }
}

class WebSocketPassthroughService final: public kj::HttpService {
  // Proxies an incoming WebSocket request to an upstream HttpClient using WebSocket::pumpTo().
public:
  WebSocketPassthroughService(kj::HttpClient& upstream) : upstream(upstream) {}

  kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url,
                            const kj::HttpHeaders& headers,
                            kj::AsyncInputStream& requestBody,
                            Response& response) override {
    auto upstreamResp = co_await upstream.openWebSocket(url, headers);
    KJ_ASSERT(upstreamResp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto upstreamWs = kj::mv(upstreamResp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto downstreamWs = response.acceptWebSocket(*upstreamResp.headers);

    auto up = downstreamWs->pumpTo(*upstreamWs);
    auto down = upstreamWs->pumpTo(*downstreamWs);
    co_await kj::joinPromises(kj::arr(kj::mv(up), kj::mv(down)));
  }

private:
  kj::HttpClient& upstream;
};

class TestEntropySource final: public kj::EntropySource {
public:
  void generate(kj::ArrayPtr<byte> buffer) override {
    for (auto& b: buffer) {
      b = static_cast<byte>(++counter);
    }
  }
private:
  uint8_t counter = 0;
};

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket pass-through >32 MiB") {
  // End-to-end client -> HttpServer -> HttpOverCapnp -> proxy -> origin HttpServer, sending a
  // message larger than WebSocket::SUGGESTED_MAX_MESSAGE_SIZE (32 MiB) in both directions.
  // Only possible when raw byte-stream pumping (optimizedPumpTo) is engaged across the RPC hop.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  TestEntropySource entropy;
  kj::HttpClientSettings clientSettings;
  clientSettings.entropySource = entropy;

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  // Origin server accepting WebSockets.
  auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto originDonePaf = kj::newPromiseAndFulfiller<void>();
  WebSocketAccepter originService(
      *table, kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
  kj::HttpServer originServer(timer, *table, originService);
  auto originPipe = kj::newTwoWayPipe();
  auto originListenTask = originServer.listenHttp(kj::mv(originPipe.ends[0]));
  auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

  // Proxy service behind HttpOverCapnp.
  auto capnpService = serverFactory.kjToCapnp(
      kj::heap<WebSocketPassthroughService>(*originClient));
  auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

  // Front HttpServer talking to the external WebSocket client.
  kj::HttpServer frontServer(timer, *table, *ingressService);
  auto frontPipe = kj::newTwoWayPipe();
  auto frontListenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
  auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);

  auto resp = frontClient->openWebSocket("/big", kj::HttpHeaders(*table)).wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto originWs = originWsPaf.promise.wait(waitScope);

  // 33 MiB > SUGGESTED_MAX_MESSAGE_SIZE (32 MiB).
  constexpr size_t BIG_SIZE = 33 * 1024 * 1024;
  auto payload = kj::heapArray<byte>(BIG_SIZE);
  for (size_t i = 0; i < BIG_SIZE; ++i) {
    payload[i] = static_cast<byte>((i * 31) & 0xff);
  }

  // Client -> Origin (>32 MiB).
  {
    auto sendTask = clientWs->send(payload);
    auto recvTask = originWs->receive(BIG_SIZE + 1024);
    auto msg = recvTask.wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::Array<byte>>());
    auto& received = msg.get<kj::Array<byte>>();
    KJ_ASSERT(received.size() == BIG_SIZE);
    KJ_EXPECT(memcmp(received.begin(), payload.begin(), BIG_SIZE) == 0);
  }

  // Origin -> Client (>32 MiB).
  {
    auto sendTask = originWs->send(payload);
    auto recvTask = clientWs->receive(BIG_SIZE + 1024);
    auto msg = recvTask.wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::Array<byte>>());
    auto& received = msg.get<kj::Array<byte>>();
    KJ_ASSERT(received.size() == BIG_SIZE);
    KJ_EXPECT(memcmp(received.begin(), payload.begin(), BIG_SIZE) == 0);
  }

  // Clean close handshake.
  auto clientClose = clientWs->close(1000, "done"_kj);
  auto originCloseMsg = originWs->receive().wait(waitScope);
  KJ_ASSERT(originCloseMsg.is<kj::WebSocket::Close>());
  KJ_EXPECT(originCloseMsg.get<kj::WebSocket::Close>().code == 1000);
  clientClose.wait(waitScope);

  auto originClose = originWs->close(1000, "bye"_kj);
  auto clientCloseMsg = clientWs->receive().wait(waitScope);
  KJ_ASSERT(clientCloseMsg.is<kj::WebSocket::Close>());
  KJ_EXPECT(clientCloseMsg.get<kj::WebSocket::Close>().code == 1000);
  originClose.wait(waitScope);

  originWs = nullptr;
  clientWs = nullptr;
  originDonePaf.fulfiller->fulfill();
  frontListenTask.wait(waitScope);
  originListenTask.wait(waitScope);
}

class CustomExtWebSocketAccepter final: public kj::HttpService {
public:
  CustomExtWebSocketAccepter(const kj::HttpHeaderTable& table,
                             kj::HttpHeaderId extHeaderId,
                             kj::Maybe<kj::StringPtr> responseExt,
                             kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> wsFulfiller,
                             kj::Promise<void> donePromise)
      : table(table), extHeaderId(extHeaderId), responseExt(responseExt),
        wsFulfiller(kj::mv(wsFulfiller)), donePromise(kj::mv(donePromise)) {}

  kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url,
                            const kj::HttpHeaders& headers,
                            kj::AsyncInputStream& requestBody,
                            Response& response) override {
    kj::HttpHeaders respHeaders(table);
    KJ_IF_SOME(ext, responseExt) {
      respHeaders.setPtr(extHeaderId, ext);
    }
    wsFulfiller->fulfill(response.acceptWebSocket(respHeaders));
    return kj::mv(donePromise);
  }

private:
  const kj::HttpHeaderTable& table;
  kj::HttpHeaderId extHeaderId;
  kj::Maybe<kj::StringPtr> responseExt;
  kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> wsFulfiller;
  kj::Promise<void> donePromise;
};

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket permessage-deflate pass-through") {
  // Tests permessage-deflate negotiation through HttpOverCapnp with MANUAL_COMPRESSION:
  // 1) Agreed asymmetric parameters (client_no_context_takeover; server_max_window_bits=10)
  // 2) Origin declines compression even though client offered it.
  struct Case {
    kj::StringPtr requestOffer;
    kj::Maybe<kj::StringPtr> originAccept;
    bool expectCompressedHeader;
  };
  Case cases[] = {
    {
      "permessage-deflate; client_no_context_takeover; server_max_window_bits=10"_kj,
      kj::StringPtr("permessage-deflate; client_no_context_takeover; server_max_window_bits=10"_kj),
      true,
    },
    {
      "permessage-deflate"_kj,
      kj::none,
      false,
    },
  };

  for (auto& testCase: cases) {
    KJ_CONTEXT(testCase.requestOffer, testCase.expectCompressedHeader);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, TEST_PEER_OPTIMIZATION_LEVEL);
    auto table = tableBuilder.build();

    kj::HttpServerSettings manualServerSettings;
    manualServerSettings.webSocketCompressionMode = kj::HttpServerSettings::MANUAL_COMPRESSION;

    kj::HttpClientSettings manualClientSettings;
    TestEntropySource entropy;
    manualClientSettings.entropySource = entropy;
    manualClientSettings.webSocketCompressionMode = kj::HttpClientSettings::MANUAL_COMPRESSION;

    auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto originDonePaf = kj::newPromiseAndFulfiller<void>();
    CustomExtWebSocketAccepter originService(
        *table, extHeaderId, testCase.originAccept,
        kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
    kj::HttpServer originServer(timer, *table, originService, manualServerSettings);
    auto originPipe = kj::newTwoWayPipe();
    auto originListenTask = originServer.listenHttp(kj::mv(originPipe.ends[0]));
    auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], manualClientSettings);

    auto capnpService = serverFactory.kjToCapnp(
        kj::heap<WebSocketPassthroughService>(*originClient));
    auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

    kj::HttpServer frontServer(timer, *table, *ingressService, manualServerSettings);
    auto frontPipe = kj::newTwoWayPipe();
    auto frontListenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
    auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], manualClientSettings);

    kj::HttpHeaders reqHeaders(*table);
    reqHeaders.setPtr(extHeaderId, testCase.requestOffer);
    auto resp = frontClient->openWebSocket("/deflate", reqHeaders).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    if (testCase.expectCompressedHeader) {
      KJ_EXPECT(resp.headers->get(extHeaderId) != kj::none);
    } else {
      KJ_EXPECT(resp.headers->get(extHeaderId) == kj::none);
    }

    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto originWs = originWsPaf.promise.wait(waitScope);

    // Highly compressible payload (exercises deflate when negotiated).
    auto compressible = kj::heapString(64 * 1024);
    compressible.asArray().fill('A');
    kj::StringPtr text(compressible);

    // Client -> Origin
    {
      auto sendTask = clientWs->send(text);
      auto msg = originWs->receive().wait(waitScope);
      sendTask.wait(waitScope);
      KJ_ASSERT(msg.is<kj::String>());
      KJ_EXPECT(msg.get<kj::String>() == text);
    }

    // Origin -> Client
    {
      auto sendTask = originWs->send(text);
      auto msg = clientWs->receive().wait(waitScope);
      sendTask.wait(waitScope);
      KJ_ASSERT(msg.is<kj::String>());
      KJ_EXPECT(msg.get<kj::String>() == text);
    }

    auto cClose = clientWs->close(1000, "ok"_kj);
    KJ_ASSERT(originWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
    cClose.wait(waitScope);
    auto oClose = originWs->close(1000, "ok"_kj);
    KJ_ASSERT(clientWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
    oClose.wait(waitScope);

    originWs = nullptr;
    clientWs = nullptr;
    originDonePaf.fulfiller->fulfill();
    frontListenTask.wait(waitScope);
    originListenTask.wait(waitScope);
  }
}

class MidFrameOverloadServer final: public capnp::HttpService::Server {
  // Calls startRawWebSocket, writes an incomplete RFC 6455 frame header+partial payload to `down`,
  // then rejects request() with OVERLOADED to verify that no corrupt Close(1013) frame is injected.
public:
  MidFrameOverloadServer(ByteStreamFactory& streamFactory,
                         kj::Own<kj::PromiseFulfiller<void>> wrotePartialFulfiller,
                         kj::Promise<void> triggerOverload)
      : streamFactory(streamFactory),
        wrotePartialFulfiller(kj::mv(wrotePartialFulfiller)),
        triggerOverload(kj::mv(triggerOverload)) {}

  kj::Promise<void> request(RequestContext context) override {
    auto ctx = context.getParams().getContext();
    auto upPipe = kj::newOneWayPipe();
    auto req = ctx.startRawWebSocketRequest();
    req.setUp(streamFactory.kjToCapnp(kj::mv(upPipe.out)));
    auto pipeline = req.send();
    auto down = streamFactory.capnpToKjExplicitEnd(pipeline.getDown());

    // Write a 10-byte text frame header + only 3 bytes of payload (incomplete frame).
    static constexpr byte partialFrame[] = { 0x81, 0x0a, 'a', 'b', 'c' };
    auto writePromise = down->write(kj::arrayPtr(partialFrame, sizeof(partialFrame)));
    return writePromise.then([this, down = kj::mv(down), upIn = kj::mv(upPipe.in)]() mutable {
      wrotePartialFulfiller->fulfill();
      return kj::mv(triggerOverload).then([down = kj::mv(down), upIn = kj::mv(upIn)]()
          -> kj::Promise<void> {
        return KJ_EXCEPTION(OVERLOADED, "mid-frame overload");
      });
    });
  }

private:
  ByteStreamFactory& streamFactory;
  kj::Own<kj::PromiseFulfiller<void>> wrotePartialFulfiller;
  kj::Promise<void> triggerOverload;
};

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer") {
  // Exercises closeRawWebSocketForOverload() under real kj::HttpServer (WebSocketImpl
  // optimizedPumpTo): IDLE -> Close(1013), CLOSED -> preserves prior Close, MID_FRAME -> abort.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  TestEntropySource entropy;
  kj::HttpClientSettings clientSettings;
  clientSettings.entropySource = entropy;

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  // Case 1: IDLE after exchanging messages -> receives Close(1013).
  {
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto capnpService = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
        *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    // Exchange a message first to confirm frame tracking returns to a clean boundary.
    auto sendTask = serverWs->send("hello"_kj);
    auto msg = clientWs->receive().wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::String>());
    KJ_EXPECT(msg.get<kj::String>() == "hello");

    KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
    donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
    auto closeMsg = clientWs->receive().wait(waitScope);
    KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1013);
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().reason == "Service overloaded; retry later.");

    // HttpServer logs OVERLOADED via default error handler if connection stays; clean up.
    clientWs = nullptr;
    client = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Case 2: CLOSED -> peer already sent Close(1234), no duplicate 1013.
  {
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto capnpService = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
        *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto closeTask = serverWs->close(1234, "closed before overload"_kj);
    auto closeMsg = clientWs->receive().wait(waitScope);
    closeTask.wait(waitScope);
    KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1234);
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().reason == "closed before overload");

    KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
    donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));

    clientWs = nullptr;
    client = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Case 3: MID_FRAME -> partial frame written before OVERLOADED -> abort, no corrupt 1013.
  {
    auto wrotePartialPaf = kj::newPromiseAndFulfiller<void>();
    auto triggerOverloadPaf = kj::newPromiseAndFulfiller<void>();
    capnp::HttpService::Client capnpService = kj::heap<MidFrameOverloadServer>(
        serverStreamFactory,
        kj::mv(wrotePartialPaf.fulfiller),
        kj::mv(triggerOverloadPaf.promise));
    auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

    // Start receiving so the partial frame drains through the pipe and the server write settles.
    auto recvTask = clientWs->receive();
    wrotePartialPaf.promise.wait(waitScope);
    KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
    triggerOverloadPaf.fulfiller->fulfill();
    KJ_EXPECT_THROW(DISCONNECTED, recvTask.wait(waitScope));

    clientWs = nullptr;
    client = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }
}

class TrackingPassthroughService final: public kj::HttpService {
  // Like WebSocketPassthroughService, and records whether request() returned without throwing.
public:
  TrackingPassthroughService(kj::HttpClient& upstream, bool& returnedCleanly)
      : upstream(upstream), returnedCleanly(returnedCleanly) {}

  kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url,
                            const kj::HttpHeaders& headers,
                            kj::AsyncInputStream& requestBody,
                            Response& response) override {
    auto upstreamResp = co_await upstream.openWebSocket(url, headers);
    KJ_ASSERT(upstreamResp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto upstreamWs = kj::mv(upstreamResp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto downstreamWs = response.acceptWebSocket(*upstreamResp.headers);

    auto up = downstreamWs->pumpTo(*upstreamWs);
    auto down = upstreamWs->pumpTo(*downstreamWs);
    co_await kj::joinPromises(kj::arr(kj::mv(up), kj::mv(down)));
    downstreamWs = nullptr;
    upstreamWs = nullptr;
    returnedCleanly = true;
  }

private:
  kj::HttpClient& upstream;
  bool& returnedCleanly;
};

KJ_TEST("HTTP-over-Cap'n Proto 2-hop RPC raw WebSocket close and abort") {
  // Exercises client -> HttpServer -> RPC hop 1 -> proxy 1 -> RPC hop 2 -> proxy 2 -> origin
  // HttpServer over real TwoPartyClient RPC pipes for:
  // 1) client-initiated clean close
  // 2) origin-initiated clean close
  // 3) abnormal disconnect mid-stream (origin drops WebSocket without Close frame)
  enum class Mode { CLIENT_CLOSE, ORIGIN_CLOSE, ORIGIN_ABORT };
  for (auto mode: {Mode::CLIENT_CLOSE, Mode::ORIGIN_CLOSE, Mode::ORIGIN_ABORT}) {
    KJ_CONTEXT(static_cast<int>(mode));
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;
    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;

    ByteStreamFactory streamFactoryFront;
    ByteStreamFactory streamFactoryMid;
    ByteStreamFactory streamFactoryBack;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory factoryFront(
        streamFactoryFront, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
    HttpOverCapnpFactory factoryMid(
        streamFactoryMid, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
    HttpOverCapnpFactory factoryBack(
        streamFactoryBack, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
    auto table = tableBuilder.build();

    // Origin HttpServer.
    auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto originDonePaf = kj::newPromiseAndFulfiller<void>();
    WebSocketAccepter originService(
        *table, kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
    kj::HttpServer originServer(timer, *table, originService);
    auto originPipe = kj::newTwoWayPipe();
    auto originListen = originServer.listenHttp(kj::mv(originPipe.ends[0]));
    auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

    // Hop 2 (mid -> back) over real TwoPartyClient RPC.
    bool proxy2Clean = false;
    auto hop2Pipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient hop2Server(*hop2Pipe.ends[1],
        factoryBack.kjToCapnp(kj::heap<TrackingPassthroughService>(*originClient, proxy2Clean)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient hop2Client(*hop2Pipe.ends[0]);
    auto midUpstreamService = factoryMid.capnpToKj(
        hop2Client.bootstrap().castAs<capnp::HttpService>());
    auto midUpstreamClient = kj::newHttpClient(*midUpstreamService);

    // Hop 1 (front -> mid) over real TwoPartyClient RPC.
    bool proxy1Clean = false;
    auto hop1Pipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient hop1Server(*hop1Pipe.ends[1],
        factoryMid.kjToCapnp(kj::heap<TrackingPassthroughService>(*midUpstreamClient, proxy1Clean)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient hop1Client(*hop1Pipe.ends[0]);
    auto frontService = factoryFront.capnpToKj(
        hop1Client.bootstrap().castAs<capnp::HttpService>());

    // Front HttpServer.
    kj::HttpServer frontServer(timer, *table, *frontService);
    auto frontPipe = kj::newTwoWayPipe();
    auto frontListen = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
    auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);

    auto resp = frontClient->openWebSocket("/two-hop", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto originWs = originWsPaf.promise.wait(waitScope);

    // Exchange messages in both directions first.
    {
      auto s1 = clientWs->send("ping"_kj);
      auto m1 = originWs->receive().wait(waitScope);
      s1.wait(waitScope);
      KJ_ASSERT(m1.is<kj::String>());
      KJ_EXPECT(m1.get<kj::String>() == "ping");

      auto s2 = originWs->send("pong"_kj);
      auto m2 = clientWs->receive().wait(waitScope);
      s2.wait(waitScope);
      KJ_ASSERT(m2.is<kj::String>());
      KJ_EXPECT(m2.get<kj::String>() == "pong");
    }

    if (mode == Mode::CLIENT_CLOSE) {
      auto cClose = clientWs->close(1000, "client bye"_kj);
      auto oMsg = originWs->receive().wait(waitScope);
      cClose.wait(waitScope);
      KJ_ASSERT(oMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(oMsg.get<kj::WebSocket::Close>().code == 1000);

      auto oClose = originWs->close(1000, "origin bye"_kj);
      auto cMsg = clientWs->receive().wait(waitScope);
      oClose.wait(waitScope);
      KJ_ASSERT(cMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(cMsg.get<kj::WebSocket::Close>().code == 1000);

      originWs->disconnect();
      clientWs->disconnect();
      frontListen.wait(waitScope);
      clientWs = nullptr;
      frontClient = nullptr;
      originWs = nullptr;
      originDonePaf.fulfiller->fulfill();
      originClient = nullptr;
      originListen.wait(waitScope);
      KJ_EXPECT(proxy1Clean);
      KJ_EXPECT(proxy2Clean);
    } else if (mode == Mode::ORIGIN_CLOSE) {
      auto oClose = originWs->close(1001, "going away"_kj);
      auto cMsg = clientWs->receive().wait(waitScope);
      oClose.wait(waitScope);
      KJ_ASSERT(cMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(cMsg.get<kj::WebSocket::Close>().code == 1001);

      auto cClose = clientWs->close(1001, "ack"_kj);
      auto oMsg = originWs->receive().wait(waitScope);
      cClose.wait(waitScope);
      KJ_ASSERT(oMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(oMsg.get<kj::WebSocket::Close>().code == 1001);

      originWs->disconnect();
      clientWs->disconnect();
      frontListen.wait(waitScope);
      clientWs = nullptr;
      frontClient = nullptr;
      originWs = nullptr;
      originDonePaf.fulfiller->fulfill();
      originClient = nullptr;
      originListen.wait(waitScope);
      KJ_EXPECT(proxy1Clean);
      KJ_EXPECT(proxy2Clean);
    } else {
      // ORIGIN_ABORT: drop origin WebSocket without sending a Close frame.
      originWs->abort();
      originWs = nullptr;
      originDonePaf.fulfiller->fulfill();
      KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));

      clientWs = nullptr;
      frontClient = nullptr;
      frontListen.catch_([](kj::Exception&&) {}).wait(waitScope);
      originClient = nullptr;
      originListen.catch_([](kj::Exception&&) {}).wait(waitScope);
    }
  }
}

}  // namespace
}  // namespace capnp
