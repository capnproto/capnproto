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
      httpMethodFromCapnp(capnp::HttpMethod::OTHER, "block"));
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

KJ_TEST("HTTP-over-Cap'n-Proto E2E at LEVEL_3, no path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, factory1, factory2, waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto E2E, LEVEL_3 server and LEVEL_2 client") {
  // Receiving an inline body does not depend on the receiver's own level.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
  HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, clientFactory, serverFactory, waitScope);
}

class TwoPartBodyService final: public kj::HttpService {
  // Responds with a text/plain body of `declaredSize`, written as `first`, then (after `pause`,
  // if any) `second`.

public:
  TwoPartBodyService(const kj::HttpHeaderTable& headerTable, uint64_t declaredSize,
                     kj::StringPtr first, kj::StringPtr second,
                     kj::Maybe<kj::Promise<void>> pause)
      : headerTable(headerTable), declaredSize(declaredSize), first(first), second(second),
        pause(kj::mv(pause)) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    kj::HttpHeaders responseHeaders(headerTable);
    responseHeaders.setPtr(kj::HttpHeaderId::CONTENT_TYPE, "text/plain");
    auto body = response.send(200, "OK", responseHeaders, declaredSize);
    co_await body->write(first.asBytes());
    KJ_IF_SOME(p, pause) {
      co_await p;
    }
    if (second.size() > 0) {
      co_await body->write(second.asBytes());
    }
  }

private:
  const kj::HttpHeaderTable& headerTable;
  uint64_t declaredSize;
  kj::StringPtr first;
  kj::StringPtr second;
  kj::Maybe<kj::Promise<void>> pause;
};

class HandlerService final: public kj::HttpService {
  // Leaves the response to a function, which gets the header table to build its headers with.

public:
  typedef kj::Function<kj::Promise<void>(const kj::HttpHeaderTable&, Response&)> Handler;

  HandlerService(const kj::HttpHeaderTable& headerTable, Handler handler)
      : headerTable(headerTable), handler(kj::mv(handler)) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    return handler(headerTable, response);
  }

private:
  const kj::HttpHeaderTable& headerTable;
  Handler handler;
};

class FailingOutputStream final: public kj::AsyncOutputStream {
  // Fails every write.

public:
  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    return KJ_EXCEPTION(FAILED, "test stream failed");
  }
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    return KJ_EXCEPTION(FAILED, "test stream failed");
  }
  kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }
};

class RecordingClientRequestContext final
    : public capnp::HttpService::ClientRequestContext::Server {
  // Records how the response body arrived: inside startResponse(), or through the stream that
  // startResponse() returned.

public:
  explicit RecordingClientRequestContext(ByteStreamFactory& streamFactory)
      : streamFactory(streamFactory) {}

  kj::Maybe<capnp::ByteStream::Client> streamOverride;

  bool started = false;
  uint64_t declaredSize = 0;
  kj::Maybe<kj::String> inlineBody;
  kj::Maybe<kj::Own<kj::AsyncInputStream>> streamedBody;

  kj::Promise<void> startResponse(StartResponseContext context) override {
    KJ_REQUIRE(!started, "startResponse() called twice");
    started = true;
    auto response = context.getParams().getResponse();
    declaredSize = response.getBodySize().getFixed();
    if (response.hasInlineBody()) {
      inlineBody = kj::str(response.getInlineBody().asChars());
    } else KJ_IF_SOME(stream, streamOverride) {
      context.getResults().setBody(stream);
    } else {
      auto pipe = kj::newOneWayPipe();
      context.getResults().setBody(streamFactory.kjToCapnp(kj::mv(pipe.out)));
      streamedBody = kj::mv(pipe.in);
    }
    return kj::READY_NOW;
  }

private:
  ByteStreamFactory& streamFactory;
};

static constexpr uint8_t HIGHEST_RESPONSE_FORM = capnp::HttpRequest::RESPONSE_FORM_RETURNED;
// What a client that reads every form of response announces in `HttpRequest.maxResponseForm`.

struct InlineBodyTest {
  // One request through kjToCapnp() to a TwoPartBodyService or to a HandlerService, with the
  // response recorded. The request announces that its client reads `maxResponseForm`.

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope;
  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory;
  kj::Own<kj::HttpHeaderTable> headerTable;
  kj::Own<kj::PromiseFulfiller<void>> resume;
  RecordingClientRequestContext* recorded = nullptr;
  capnp::HttpService::ClientRequestContext::Client context = nullptr;
  // Keeps `recorded` alive after the service has finished and dropped its reference.
  kj::Maybe<capnp::Response<capnp::HttpService::RequestResults>> results;
  // Set once `done` resolves.
  kj::Promise<void> done = nullptr;

  InlineBodyTest(HttpOverCapnpFactory::OptimizationLevel level, uint64_t declaredSize,
                 kj::StringPtr first, kj::StringPtr second, bool pauseBetween,
                 uint8_t maxResponseForm = HIGHEST_RESPONSE_FORM)
      : InlineBodyTest(level, maxResponseForm) {
    kj::Maybe<kj::Promise<void>> pause;
    if (pauseBetween) {
      auto paf = kj::newPromiseAndFulfiller<void>();
      pause = kj::mv(paf.promise);
      resume = kj::mv(paf.fulfiller);
    }
    start(kj::heap<TwoPartBodyService>(*headerTable, declaredSize, first, second, kj::mv(pause)));
  }

  InlineBodyTest(HttpOverCapnpFactory::OptimizationLevel level, HandlerService::Handler handler,
                 capnp::HttpMethod method = capnp::HttpMethod::GET,
                 uint8_t maxResponseForm = HIGHEST_RESPONSE_FORM)
      : InlineBodyTest(level, maxResponseForm) {
    start(kj::heap<HandlerService>(*headerTable, kj::mv(handler)), method);
  }

  kj::Maybe<capnp::HttpResponse::Reader> returnedResponse() {
    // The response that came back as the result of request(), if `done` has resolved and one did.
    KJ_IF_SOME(r, results) {
      if (r.hasResponse()) {
        return r.getResponse();
      }
    }
    return kj::none;
  }

  kj::Promise<kj::String> readStreamedBody() {
    // The service's writes do not finish until the stream is read, so start this before waiting
    // for `done`.
    return KJ_ASSERT_NONNULL(recorded->streamedBody)->readAllText();
  }

private:
  uint8_t maxResponseForm;

  InlineBodyTest(HttpOverCapnpFactory::OptimizationLevel level, uint8_t maxResponseForm)
      : waitScope(eventLoop), factory(streamFactory, tableBuilder, level),
        headerTable(tableBuilder.build()), maxResponseForm(maxResponseForm) {}

  void start(kj::Own<kj::HttpService> kjService,
             capnp::HttpMethod method = capnp::HttpMethod::GET) {
    auto service = factory.kjToCapnp(kj::mv(kjService));
    auto contextServer = kj::heap<RecordingClientRequestContext>(streamFactory);
    recorded = contextServer;
    context = kj::mv(contextServer);

    auto req = service.requestRequest();
    auto httpReq = req.initRequest();
    httpReq.setMethod(method);
    httpReq.setUrl("/");
    httpReq.getBodySize().setFixed(0);
    if (maxResponseForm != capnp::HttpRequest::RESPONSE_FORM_STREAMED) {
      // A client that predates the field does not set it.
      httpReq.setMaxResponseForm(maxResponseForm);
    }
    req.setContext(context);
    done = req.send().then([this](capnp::Response<capnp::HttpService::RequestResults>&& r) {
      results = kj::mv(r);
    }).eagerlyEvaluate(nullptr);
  }
};

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 sends a small body inside startResponse()") {
  // With a client that announces inline bodies and no more, the response goes through
  // startResponse() rather than the results of request().
  constexpr uint8_t INLINE_ONLY = capnp::HttpRequest::RESPONSE_FORM_INLINE_BODY;

  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", false, INLINE_ONLY);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 6);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }

  // Written in two pieces without waiting for anything in between.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foo", "bar", false, INLINE_ONLY);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }

  // The largest body that is sent inline.
  {
    auto limit = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE));
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, limit.size(), limit, "", false, INLINE_ONLY);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_EXPECT(test.recorded->declaredSize == limit.size());
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == limit);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 streams a body that is not ready at once") {
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foo", "bar", true);

  // The service is waiting, so the event loop goes idle. The head is sent without the body, and
  // what has been written so far arrives through the stream.
  KJ_EXPECT(!test.done.poll(test.waitScope));
  KJ_ASSERT(test.recorded->started);
  KJ_EXPECT(test.recorded->inlineBody == kj::none);
  KJ_EXPECT(test.recorded->declaredSize == 6);

  auto body = test.readStreamedBody();
  test.resume->fulfill();
  test.done.wait(test.waitScope);
  KJ_EXPECT(body.wait(test.waitScope) == "foobar");
  KJ_EXPECT(test.returnedResponse() == kj::none);
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 reports a body that ends early") {
  // The service declares six bytes, writes three and returns.
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foo", "", false);
  test.done.wait(test.waitScope);
  test.waitScope.poll();
  KJ_ASSERT(test.recorded->started);
  KJ_EXPECT(test.recorded->declaredSize == 6);
  KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foo");
}

// Handlers for HandlerService that are coroutines. They are functions, which the tests call from
// plain lambdas, because GCC cannot compile a lambda that is itself a coroutine.

kj::Promise<void> writeThenThrow(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response, kj::StringPtr data) {
  // Declares six bytes, writes `data` and throws.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  co_await body->write(data.asBytes());
  KJ_FAIL_REQUIRE("test exception");
}

kj::Promise<void> writeThenHang(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response, kj::StringPtr data,
    kj::PromiseFulfiller<void>& reached) {
  // Declares six bytes, writes `data`, says so through `reached`, and never finishes.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  co_await body->write(data.asBytes());
  reached.fulfill();
  co_await kj::Promise<void>(kj::NEVER_DONE);
}

kj::Promise<void> writeTooLongInPieces(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
  // Declares six bytes and writes eight, in one write of two pieces.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  kj::ArrayPtr<const byte> pieces[] = { "foo"_kjb, "barba"_kjb };
  co_await body->write(pieces);
}

kj::Promise<void> writePiecesWhoseSizesWrap(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
  // Declares six bytes and makes one write of two pieces whose sizes add up to zero in a size_t.
  // The second piece has no such bytes behind it; the write has to fail without reading them.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  auto first = "x"_kjb;
  kj::ArrayPtr<const byte> pieces[] = { first, kj::arrayPtr(first.begin(), size_t(kj::maxValue)) };
  co_await body->write(pieces);
}

kj::Promise<void> writeThenEmptyWrites(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
  // Writes the whole body, and then writes that add nothing to it.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  co_await body->write("foobar"_kjb);
  co_await body->write(""_kjb);
  kj::ArrayPtr<const byte> pieces[] = { ""_kjb, ""_kjb };
  co_await body->write(pieces);
}

kj::Promise<void> writeHalfThenAwaitDisconnect(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
  // Asks for whenWriteDisconnected() before it writes half of the body, and then waits for it.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  auto disconnected = body->whenWriteDisconnected();
  co_await body->write("foo"_kjb);
  co_await disconnected;
}

kj::Promise<void> writeAllAfterAskingForDisconnect(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response,
    kj::Maybe<kj::Promise<void>>& disconnected) {
  // Asks for whenWriteDisconnected() before it writes the whole body, and hands the promise out.
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  disconnected = body->whenWriteDisconnected();
  co_await body->write("foobar"_kjb);
}

kj::Promise<void> writeThenWait(
    const kj::HttpHeaderTable& table, kj::HttpService::Response& response, kj::StringPtr data,
    kj::Promise<void> finish) {
  // Declares six bytes, writes `data`, drops the stream, and waits for `finish`.
  {
    auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
    co_await body->write(data.asBytes());
  }
  co_await finish;
}

kj::Promise<void> writeAndClose(const kj::HttpHeaderTable& table,
    kj::HttpService::Response& response, kj::Promise<void> resume, kj::StringPtr suffix) {
  auto body = response.send(200, "OK", kj::HttpHeaders(table), uint64_t(6));
  co_await body->write("foo"_kjb);
  co_await resume;
  if (suffix.size() > 0) co_await body->write(suffix.asBytes());
  KJ_IF_SOME(stream, kj::dynamicDowncastIfAvailable<ExplicitEndOutputStream>(*body)) {
    co_await stream.end();
  }
}

class DelayedEndStream final: public capnp::ByteStream::Server {
public:
  explicit DelayedEndStream(kj::Promise<void> endReply): endReply(kj::mv(endReply)) {}

  kj::Vector<char> bytes;
  uint endCalls = 0;

  kj::Promise<void> write(WriteContext context) override {
    bytes.addAll(context.getParams().getBytes().asChars());
    return kj::READY_NOW;
  }
  kj::Promise<void> end(EndContext context) override {
    KJ_REQUIRE(++endCalls == 1);
    return kj::mv(endReply);
  }

private:
  kj::Promise<void> endReply;
};

KJ_TEST("HTTP-over-Cap'n-Proto streaming fallback preserves the end reply") {
  for (auto level: { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3 }) {
    KJ_CONTEXT(static_cast<uint>(level));
    auto resume = kj::newPromiseAndFulfiller<void>();
    InlineBodyTest test(level, [&](const kj::HttpHeaderTable& table,
                                  kj::HttpService::Response& response) {
      return writeAndClose(table, response, kj::mv(resume.promise), "bar");
    });
    auto ack = kj::newPromiseAndFulfiller<void>();
    auto sink = kj::heap<DelayedEndStream>(kj::mv(ack.promise));
    auto& recorded = *sink;
    test.recorded->streamOverride = capnp::ByteStream::Client(kj::mv(sink));

    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started && test.recorded->inlineBody == kj::none);
    KJ_EXPECT(kj::str(recorded.bytes.asPtr()) == "foo");
    resume.fulfiller->fulfill();
    test.waitScope.poll();
    KJ_EXPECT(kj::str(recorded.bytes.asPtr()) == "foobar");
    KJ_EXPECT(recorded.endCalls == 1);
#if KJ_NO_RTTI
    // A producer that cannot discover end() closes by dropping the writer.
    KJ_EXPECT(test.done.poll(test.waitScope));
    ack.fulfiller->fulfill();
    test.done.wait(test.waitScope);
#else
    KJ_EXPECT(!test.done.poll(test.waitScope));
    ack.fulfiller->reject(KJ_EXCEPTION(FAILED, "receiver rejected end"));
    KJ_EXPECT_THROW_MESSAGE("receiver rejected end", test.done.wait(test.waitScope));
#endif
    test.waitScope.poll();
    KJ_EXPECT(recorded.endCalls == 1);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto explicit close sends a buffered inline response") {
  for (auto suffix: { "bar"_kj, ""_kj }) {
    auto expected = kj::str("foo", suffix);
    auto handler = [suffix](const kj::HttpHeaderTable& table,
                            kj::HttpService::Response& response) {
      return writeAndClose(table, response, kj::READY_NOW, suffix);
    };

    {
      InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, handler, capnp::HttpMethod::GET,
          capnp::HttpRequest::RESPONSE_FORM_INLINE_BODY);
      test.done.wait(test.waitScope);
      test.waitScope.poll();
      KJ_EXPECT(test.returnedResponse() == kj::none);
      KJ_EXPECT(test.recorded->declaredSize == 6);
      KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == expected);
    }

    {
      InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, handler);
      test.done.wait(test.waitScope);
      test.waitScope.poll();
      if (expected.size() == 6) {
        auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
        KJ_EXPECT(response.getBodySize().getFixed() == 6);
        KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == expected);
        KJ_EXPECT(!test.recorded->started);
      } else {
        KJ_EXPECT(test.returnedResponse() == kj::none);
        KJ_EXPECT(test.recorded->declaredSize == 6);
        KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == expected);
      }
    }
  }
}

#if !KJ_NO_RTTI
KJ_TEST("HTTP-over-Cap'n-Proto explicit close reports a failed buffered write") {
  auto resume = kj::newPromiseAndFulfiller<void>();
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, [&](const kj::HttpHeaderTable& table,
                                                        kj::HttpService::Response& response) {
    return writeAndClose(table, response, kj::mv(resume.promise), "");
  });
  test.recorded->streamOverride = test.streamFactory.kjToCapnp(kj::heap<FailingOutputStream>());
  test.waitScope.poll();
  KJ_ASSERT(test.recorded->started && test.recorded->inlineBody == kj::none);
  resume.fulfiller->fulfill();
  KJ_EXPECT_THROW_MESSAGE("test stream failed", test.done.wait(test.waitScope));
}
#endif

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 sends a partial body if the handler fails or is canceled") {
  // The handler throws after writing half of the body.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [](const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
      return writeThenThrow(table, response, "foo"_kj);
    });
    KJ_EXPECT_THROW_MESSAGE("test exception", test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 6);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foo");
  }

  // The call is canceled after half of the body was written, before the event loop goes idle.
  {
    auto reached = kj::newPromiseAndFulfiller<void>();
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [&reached](const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
      return writeThenHang(table, response, "foo"_kj, *reached.fulfiller);
    });
    auto cancel = reached.promise.then([&test]() { test.done = nullptr; });
    cancel.wait(test.waitScope);
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 6);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foo");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 rejects a body longer than the declared size") {
  static constexpr kj::StringPtr MESSAGE =
      "response body is longer than the size passed to send()"_kj;

  // In one write. Nothing of it is sent: the receiver sees a body that ends before its first byte.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobarba", "", false);
    KJ_EXPECT_THROW_MESSAGE(MESSAGE, test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 6);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "");
  }

  // In one write of several pieces.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, writeTooLongInPieces);
    KJ_EXPECT_THROW_MESSAGE(MESSAGE, test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "");
  }

  // In one write of pieces whose sizes cannot be added up, as on a system where size_t is
  // 32 bits.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, writePiecesWhoseSizesWrap);
    KJ_EXPECT_THROW_MESSAGE(MESSAGE, test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "");
  }

  // In a write of its own, after the declared size was reached and the body sent.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "ba", false);
    KJ_EXPECT_THROW_MESSAGE(MESSAGE, test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 accepts an empty write after the body was sent inline") {
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, writeThenEmptyWrites);
  test.done.wait(test.waitScope);
  test.waitScope.poll();
  auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
  KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == "foobar");
  KJ_EXPECT(!test.recorded->started);
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 whenWriteDisconnected() asked before the body is sent") {
  // The body ends up being streamed. The promise then follows the stream.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, writeHalfThenAwaitDisconnect);
    KJ_EXPECT(!test.done.poll(test.waitScope));
    KJ_ASSERT(test.recorded->started);

    // The receiver stops reading.
    test.recorded->streamedBody = kj::none;
    KJ_ASSERT(test.done.poll(test.waitScope));
    test.done.wait(test.waitScope);
  }

  // The body is sent inline. A response sent that way is finished at once, so there is no
  // disconnect to report.
  {
    kj::Maybe<kj::Promise<void>> disconnected;
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [&disconnected](const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
      return writeAllAfterAskingForDisconnect(table, response, disconnected);
    });
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
    KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == "foobar");
    KJ_EXPECT(!test.recorded->started);
    KJ_EXPECT(!KJ_ASSERT_NONNULL(disconnected).poll(test.waitScope));
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto client reports an inline body that ends early") {
  // Whatever its own level, a client must not pass off a short inline body as a complete one.
  for (kj::StringPtr written: { "foo"_kj, ""_kj }) {
    KJ_CONTEXT(written);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
    HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
    auto headerTable = tableBuilder.build();

    // The service declares six bytes, writes `written` and returns.
    auto service = clientFactory.capnpToKj(serverFactory.kjToCapnp(
        kj::heap<TwoPartBodyService>(*headerTable, 6, written, "", kj::none)));
    auto client = kj::newHttpClient(*service);
    auto response = client->request(kj::HttpMethod::GET, "/", kj::HttpHeaders(*headerTable))
        .response.wait(waitScope);
    KJ_EXPECT(response.statusCode == 200);
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.body->tryGetLength()) == 6);
    KJ_EXPECT_THROW_MESSAGE("ended prematurely", response.body->readAllText().wait(waitScope));
  }
}

class RecordingResponse final: public kj::HttpService::Response {
  // Successful writes record the received bytes in a continuation, once the promise is evaluated.

public:
  enum class WriteBehavior { RECORD, THROW, REJECT };
  WriteBehavior writeBehavior = WriteBehavior::RECORD;
  bool sent = false;
  bool bodyDropped = false;
  uint writeCount = 0;
  kj::Vector<char> written;

  kj::Own<kj::AsyncOutputStream> send(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    sent = true;
    return kj::heap<Body>(*this);
  }

  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
    KJ_UNIMPLEMENTED("this test accepts no WebSocket");
  }

private:
  class Body final: public kj::AsyncOutputStream {
  public:
    explicit Body(RecordingResponse& response): response(response) {}
    ~Body() noexcept(false) { response.bodyDropped = true; }

    kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
      if (response.writeBehavior == WriteBehavior::THROW) {
        KJ_FAIL_REQUIRE("response body write failed");
      }
      return kj::Promise<void>(kj::READY_NOW).then([this, buffer]() {
        if (response.writeBehavior == WriteBehavior::REJECT) {
          KJ_FAIL_REQUIRE("response body write failed");
        }
        ++response.writeCount;
        response.written.addAll(buffer.asChars());
      });
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
      KJ_UNIMPLEMENTED("this test makes no gathered write");
    }
    kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }

  private:
    RecordingResponse& response;
  };
};

KJ_TEST("HTTP-over-Cap'n-Proto request reports an inline response body write failure") {
  using WriteBehavior = RecordingResponse::WriteBehavior;
  for (bool keepRunning: { false, true }) {
    for (auto behavior: { WriteBehavior::REJECT, WriteBehavior::THROW }) {
      KJ_CONTEXT(keepRunning, static_cast<int>(behavior));
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);
      ByteStreamFactory clientStreams, serverStreams;
      kj::HttpHeaderTable::Builder tableBuilder;
      HttpOverCapnpFactory clientFactory(clientStreams, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
      HttpOverCapnpFactory serverFactory(serverStreams, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
      auto headerTable = tableBuilder.build();

      kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> resume;
      kj::Maybe<kj::Promise<void>> pause;
      if (keepRunning) {
        auto paf = kj::newPromiseAndFulfiller<void>();
        pause = kj::mv(paf.promise);
        resume = kj::mv(paf.fulfiller);
      }
      auto service = clientFactory.capnpToKj(serverFactory.kjToCapnp(
          kj::heap<TwoPartBodyService>(*headerTable, 6, "foobar", "", kj::mv(pause))));
      kj::HttpHeaders headers(*headerTable);
      kj::NullStream requestBody;

      RecordingResponse response;
      response.writeBehavior = behavior;
      auto done = service->request(kj::HttpMethod::GET, "/", headers, requestBody, response);
      KJ_IF_SOME(r, resume) {
        // Let the idle task send the response via startResponse() before the handler finishes.
        KJ_EXPECT(!done.poll(waitScope));
        r->fulfill();
      }
      KJ_EXPECT_THROW_MESSAGE("response body write failed", done.wait(waitScope));
      KJ_EXPECT(response.bodyDropped);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto client delivers an inline body while request() is still running") {
  // A service can keep running after it has responded. Its response must not wait for it: the
  // client writes the body, and drops the stream, without anything waiting for request().
  for (kj::StringPtr written: { "foobar"_kj, "foo"_kj, ""_kj }) {
    KJ_CONTEXT(written);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
    HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_3);
    auto headerTable = tableBuilder.build();

    // The service declares six bytes, writes `written`, drops the stream, and keeps running.
    auto paf = kj::newPromiseAndFulfiller<void>();
    auto service = clientFactory.capnpToKj(serverFactory.kjToCapnp(kj::heap<HandlerService>(
        *headerTable, [written, finish = kj::mv(paf.promise)](
            const kj::HttpHeaderTable& table,
            kj::HttpService::Response& response) mutable {
      return writeThenWait(table, response, written, kj::mv(finish));
    })));

    RecordingResponse response;
    kj::HttpHeaders headers(*headerTable);
    kj::NullStream requestBody;
    auto done = service->request(kj::HttpMethod::GET, "/", headers, requestBody, response)
        .eagerlyEvaluate(nullptr);
    waitScope.poll();
    KJ_ASSERT(response.sent);
    KJ_EXPECT(kj::str(response.written.asPtr()) == written);
    // The stream of a response that has no body does not take a write, so none is made for an
    // empty one.
    KJ_EXPECT(response.writeCount == (written.size() > 0 ? 1 : 0), response.writeCount);
    KJ_EXPECT(response.bodyDropped);
    KJ_EXPECT(!done.poll(waitScope));

    paf.fulfiller->fulfill();
    done.wait(waitScope);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 logs nothing if the write of buffered bytes fails") {
  // The body ends up being streamed, and the client's stream fails the write of what the service
  // had written until then. The service learns of that from its next write.
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foo", "bar", true);
  test.recorded->streamOverride = test.streamFactory.kjToCapnp(kj::heap<FailingOutputStream>());
  test.waitScope.poll();
  KJ_ASSERT(test.recorded->started);
  KJ_EXPECT(test.recorded->inlineBody == kj::none);

  // An ERROR log would fail the test.
  test.resume->fulfill();
  KJ_EXPECT_THROW_MESSAGE("test stream failed", test.done.wait(test.waitScope));
  test.waitScope.poll();
}

class TestEntropySource final: public kj::EntropySource {
public:
  void generate(kj::ArrayPtr<byte> buffer) override {
    ++callCount;
    for (byte& b: buffer) b = static_cast<byte>(++n);
  }
  uint callCount = 0;
  uint8_t n = 0;
};

class AnnouncementRecordingServer final: public capnp::HttpService::Server {
  // Records the `maxResponseForm` and `rawWebSocketSupport` of the request it gets, and answers
  // 204.

public:
  AnnouncementRecordingServer(kj::Maybe<uint8_t>& maxResponseForm,
                              kj::Maybe<capnp::RawWebSocketSupport>& rawWebSocketSupport)
      : maxResponseForm(maxResponseForm), rawWebSocketSupport(rawWebSocketSupport) {}

  kj::Promise<void> request(RequestContext context) override {
    auto params = context.getParams();
    auto request = params.getRequest();
    maxResponseForm = request.getMaxResponseForm();
    rawWebSocketSupport = request.getRawWebSocketSupport();
    auto req = params.getContext().startResponseRequest();
    auto response = req.initResponse();
    response.setStatusCode(204);
    response.getBodySize().setFixed(0);
    return req.send().ignoreResult();
  }

private:
  kj::Maybe<uint8_t>& maxResponseForm;
  kj::Maybe<capnp::RawWebSocketSupport>& rawWebSocketSupport;
};

KJ_TEST("HTTP-over-Cap'n-Proto client announces the response forms it reads at every level") {
  TestEntropySource entropy;
  for (auto level: { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3 }) {
    for (bool enableRaw: { false, true }) {
      KJ_CONTEXT(static_cast<uint>(level), enableRaw);
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);

      ByteStreamFactory streamFactory;
      kj::HttpHeaderTable::Builder tableBuilder;
      HttpOverCapnpFactory factory(
          streamFactory, tableBuilder, level,
          {.enableRawWebSocket = enableRaw, .entropySource = entropy});
      auto headerTable = tableBuilder.build();

      kj::Maybe<uint8_t> announced;
      kj::Maybe<capnp::RawWebSocketSupport> rawWs;
      auto service = factory.capnpToKj(kj::heap<AnnouncementRecordingServer>(announced, rawWs));
      auto client = kj::newHttpClient(*service);
      auto response = client->request(kj::HttpMethod::GET, "/", kj::HttpHeaders(*headerTable))
          .response.wait(waitScope);
      KJ_EXPECT(response.statusCode == 204);
      KJ_EXPECT(KJ_ASSERT_NONNULL(announced) == HIGHEST_RESPONSE_FORM);
      if (enableRaw) {
#if KJ_HAS_ZLIB
        KJ_EXPECT(KJ_ASSERT_NONNULL(rawWs) == capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE);
#else
        KJ_EXPECT(KJ_ASSERT_NONNULL(rawWs) == capnp::RawWebSocketSupport::UNCOMPRESSED);
#endif
      } else {
        KJ_EXPECT(KJ_ASSERT_NONNULL(rawWs) == capnp::RawWebSocketSupport::NONE);
      }
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 returns a small response as the result of request()") {
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", false);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
    KJ_EXPECT(response.getStatusCode() == 200);
    KJ_EXPECT(response.getStatusText() == "OK");
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.factory.capnpToKj(response.getHeaders())
        .get(kj::HttpHeaderId::CONTENT_TYPE)) == "text/plain");
    KJ_EXPECT(response.getBodySize().getFixed() == 6);
    KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == "foobar");
    KJ_EXPECT(!test.recorded->started);
  }

  // Written in two pieces without waiting for anything in between.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foo", "bar", false);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
    KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == "foobar");
    KJ_EXPECT(!test.recorded->started);
  }

  // The largest body that is returned.
  {
    auto limit = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE));
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, limit.size(), limit, "", false);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
    KJ_EXPECT(response.getBodySize().getFixed() == limit.size());
    KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == limit);
    KJ_EXPECT(!test.recorded->started);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 returns a response without a body") {
  struct BodilessResponse {
    capnp::HttpMethod method;
    uint statusCode;
    kj::StringPtr statusText;
    kj::Maybe<uint64_t> declaredSize;
  };
  const BodilessResponse bodilessResponses[] = {
    { capnp::HttpMethod::GET, 204, "No Content"_kj, kj::none },
    { capnp::HttpMethod::GET, 304, "Not Modified"_kj, kj::none },
    { capnp::HttpMethod::GET, 200, "OK"_kj, uint64_t(0) },
    { capnp::HttpMethod::HEAD, 200, "OK"_kj, uint64_t(6) },
  };

  for (auto& bodiless: bodilessResponses) {
    KJ_CONTEXT(bodiless.statusCode, bodiless.method);
    auto handler = [&bodiless](const kj::HttpHeaderTable& table,
                               kj::HttpService::Response& response) -> kj::Promise<void> {
      response.send(bodiless.statusCode, bodiless.statusText, kj::HttpHeaders(table),
          bodiless.declaredSize);
      return kj::READY_NOW;
    };

    {
      InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, handler, bodiless.method);
      test.done.wait(test.waitScope);
      test.waitScope.poll();
      auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
      KJ_EXPECT(response.getStatusCode() == bodiless.statusCode);
      KJ_EXPECT(response.getStatusText() == bodiless.statusText);
      KJ_EXPECT(response.getBodySize().getFixed() == 0);
      KJ_EXPECT(!response.hasInlineBody());
      KJ_EXPECT(!test.recorded->started);
    }

    // Below LEVEL_3 it is sent with startResponse().
    {
      InlineBodyTest test(HttpOverCapnpFactory::LEVEL_2, handler, bodiless.method);
      test.done.wait(test.waitScope);
      test.waitScope.poll();
      KJ_EXPECT(test.returnedResponse() == kj::none);
      KJ_ASSERT(test.recorded->started);
      KJ_EXPECT(test.recorded->declaredSize == 0);
      KJ_EXPECT(test.recorded->inlineBody == kj::none);
    }
  }

  // A handler that keeps running does not hold such a response back either.
  {
    auto finish = kj::newPromiseAndFulfiller<void>();
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [&finish](const kj::HttpHeaderTable& table, kj::HttpService::Response& response)
            -> kj::Promise<void> {
      response.send(204, "No Content", kj::HttpHeaders(table));
      return kj::mv(finish.promise);
    });
    KJ_EXPECT(!test.done.poll(test.waitScope));
    KJ_ASSERT(test.recorded->started);

    finish.fulfiller->fulfill();
    test.done.wait(test.waitScope);
    KJ_EXPECT(test.returnedResponse() == kj::none);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 calls startResponse() if the handler fails or is canceled") {
  // In each case the response is complete and waiting for the handler when the handler ends
  // without a result to put it in. RecordingClientRequestContext fails a second startResponse().

  // The handler throws.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [](const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
      return writeThenThrow(table, response, "foobar"_kj);
    });
    KJ_EXPECT_THROW_MESSAGE("test exception", test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }

  // The handler throws after a response without a body.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [](const kj::HttpHeaderTable& table, kj::HttpService::Response& response)
            -> kj::Promise<void> {
      response.send(204, "No Content", kj::HttpHeaders(table));
      KJ_FAIL_REQUIRE("test exception");
    });
    KJ_EXPECT_THROW_MESSAGE("test exception", test.done.wait(test.waitScope));
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
  }

  // The call is canceled before the event loop goes idle.
  {
    auto reached = kj::newPromiseAndFulfiller<void>();
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
        [&reached](const kj::HttpHeaderTable& table, kj::HttpService::Response& response) {
      return writeThenHang(table, response, "foobar"_kj, *reached.fulfiller);
    });
    auto cancel = reached.promise.then([&test]() { test.done = nullptr; });
    cancel.wait(test.waitScope);
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 calls startResponse() if the handler keeps running") {
  // The service writes the whole body, then waits before it returns.
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", true);

  // The event loop goes idle with the handler still running, so the response is not held for it.
  KJ_EXPECT(!test.done.poll(test.waitScope));
  KJ_ASSERT(test.recorded->started);
  KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");

  test.resume->fulfill();
  test.done.wait(test.waitScope);
  KJ_EXPECT(test.returnedResponse() == kj::none);
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 calls startResponse() if the body completes after request()") {
  // The handler returns while still holding the InlineResponseBody, so ReturnedResponse is closed
  // before the body finishes writing and holdOrSend() sends via startResponse().
  kj::Maybe<kj::Own<kj::AsyncOutputStream>> savedBody;
  InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3,
      [&savedBody](const kj::HttpHeaderTable& table, kj::HttpService::Response& response)
          -> kj::Promise<void> {
    savedBody = response.send(200, "OK", kj::HttpHeaders(table), 6);
    return kj::READY_NOW;
  });

  test.done.wait(test.waitScope);
  KJ_EXPECT(test.returnedResponse() == kj::none);
  KJ_EXPECT(!test.recorded->started);

  auto body = KJ_ASSERT_NONNULL(kj::mv(savedBody));
  body->write("foobar"_kjb).wait(test.waitScope);
  body = nullptr;
  test.waitScope.poll();
  KJ_ASSERT(test.recorded->started);
  KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 sends a client no form of response it did not announce") {
  auto noContent = [](const kj::HttpHeaderTable& table, kj::HttpService::Response& response)
      -> kj::Promise<void> {
    response.send(204, "No Content", kj::HttpHeaders(table));
    return kj::READY_NOW;
  };

  // A client that does not set `maxResponseForm` gets the head in startResponse() and the body
  // through the stream that it returns.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", false,
        capnp::HttpRequest::RESPONSE_FORM_STREAMED);
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 6);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    auto body = test.readStreamedBody();
    test.done.wait(test.waitScope);
    KJ_EXPECT(body.wait(test.waitScope) == "foobar");
    KJ_EXPECT(test.returnedResponse() == kj::none);
  }
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, noContent, capnp::HttpMethod::GET,
        capnp::HttpRequest::RESPONSE_FORM_STREAMED);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 0);
  }

  // A client that announces inline bodies and no more gets the body inside startResponse(), and
  // no response in the results.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", false,
        capnp::HttpRequest::RESPONSE_FORM_INLINE_BODY);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
  }
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, noContent, capnp::HttpMethod::GET,
        capnp::HttpRequest::RESPONSE_FORM_INLINE_BODY);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    KJ_EXPECT(test.returnedResponse() == kj::none);
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->declaredSize == 0);
  }

  // A client that announces a form this server does not know yet gets the highest form that the
  // server does know.
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, 6, "foobar", "", false, 255);
    test.done.wait(test.waitScope);
    test.waitScope.poll();
    auto response = KJ_ASSERT_NONNULL(test.returnedResponse());
    KJ_EXPECT(kj::str(response.getInlineBody().asChars()) == "foobar");
    KJ_EXPECT(!test.recorded->started);
  }
}

class ReturningServer final: public capnp::HttpService::Server {
  // Answers request() with a response in the results, which `fill` fills in. Before that, it
  // reads `readFirst` bytes of the request body, and leaves the rest unread. If
  // `alsoStartResponse`, it sends the same response with startResponse() as well, which a server
  // must not do.

public:
  typedef kj::Function<void(capnp::HttpResponse::Builder)> Fill;

  ReturningServer(ByteStreamFactory& streamFactory, Fill fill, size_t readFirst = 0,
                  bool alsoStartResponse = false)
      : streamFactory(streamFactory), fill(kj::mv(fill)), readFirst(readFirst),
        alsoStartResponse(alsoStartResponse) {}

  kj::Promise<void> request(RequestContext context) override {
    auto pipe = kj::newOneWayPipe();
    auto requestBody = streamFactory.kjToCapnp(kj::mv(pipe.out));
    PipelineBuilder<RequestResults> pipeline;
    pipeline.setRequestBody(kj::cp(requestBody));
    context.setPipeline(pipeline.build());
    auto results = context.getResults();
    results.setRequestBody(kj::mv(requestBody));

    auto buffer = kj::heapArray<byte>(readFirst);
    co_await pipe.in->read(buffer);

    if (alsoStartResponse) {
      auto req = context.getParams().getContext().startResponseRequest();
      fill(req.initResponse());
      co_await req.send();
    }
    fill(results.initResponse());
  }

private:
  ByteStreamFactory& streamFactory;
  Fill fill;
  size_t readFirst;
  bool alsoStartResponse;
};

struct ReturnedResponseClientTest {
  // A LEVEL_2 client, as a kj::HttpClient, in front of a ReturningServer.

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope;
  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory;
  kj::Own<kj::HttpHeaderTable> headerTable;
  kj::Own<kj::HttpService> service;
  kj::Own<kj::HttpClient> client;

  explicit ReturnedResponseClientTest(ReturningServer::Fill fill, size_t readFirst = 0,
                                      bool alsoStartResponse = false)
      : waitScope(eventLoop), factory(streamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_2),
        headerTable(tableBuilder.build()),
        service(factory.capnpToKj(kj::heap<ReturningServer>(
            streamFactory, kj::mv(fill), readFirst, alsoStartResponse))),
        client(kj::newHttpClient(*service)) {}
};

void fillSmallResponse(capnp::HttpResponse::Builder response) {
  response.setStatusCode(203);
  response.setStatusText("Non-Authoritative Information");
  auto header = response.initHeaders(1)[0].initCommon();
  header.setName(capnp::CommonHeaderName::CONTENT_TYPE);
  header.setValue("text/plain");
  response.getBodySize().setFixed(6);
  response.setInlineBody("foobar"_kjb);
}

KJ_TEST("HTTP-over-Cap'n-Proto client accepts a response in the results of request()") {
  // The client's own level does not matter, and neither does how the server came to return one.

  {
    ReturnedResponseClientTest test(fillSmallResponse);
    auto response = test.client->request(
        kj::HttpMethod::GET, "/", kj::HttpHeaders(*test.headerTable)).response.wait(test.waitScope);
    KJ_EXPECT(response.statusCode == 203);
    KJ_EXPECT(response.statusText == "Non-Authoritative Information");
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(kj::HttpHeaderId::CONTENT_TYPE))
        == "text/plain");
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.body->tryGetLength()) == 6);
    KJ_EXPECT(response.body->readAllText().wait(test.waitScope) == "foobar");
  }

  // The response arrives while the request body is still being sent: the client has sent half
  // of it when the server answers.
  {
    ReturnedResponseClientTest test(fillSmallResponse, 3);
    auto request = test.client->request(
        kj::HttpMethod::POST, "/", kj::HttpHeaders(*test.headerTable), uint64_t(6));
    auto write = request.body->write("foo"_kjb);
    auto response = request.response.wait(test.waitScope);
    KJ_EXPECT(response.statusCode == 203);
    KJ_EXPECT(response.body->readAllText().wait(test.waitScope) == "foobar");
  }

  // A null `inlineBody` is an empty body, here one of unknown length.
  {
    ReturnedResponseClientTest test([](capnp::HttpResponse::Builder response) {
      response.setStatusCode(200);
      response.setStatusText("OK");
    });
    auto response = test.client->request(
        kj::HttpMethod::GET, "/", kj::HttpHeaders(*test.headerTable)).response.wait(test.waitScope);
    KJ_EXPECT(response.statusCode == 200);
    KJ_EXPECT(response.body->tryGetLength() == kj::none);
    KJ_EXPECT(response.body->readAllText().wait(test.waitScope) == "");
  }

  // A response without a body, as LEVEL_3 returns it.
  {
    ReturnedResponseClientTest test([](capnp::HttpResponse::Builder response) {
      response.setStatusCode(204);
      response.setStatusText("No Content");
      response.getBodySize().setFixed(0);
    });
    auto response = test.client->request(
        kj::HttpMethod::GET, "/", kj::HttpHeaders(*test.headerTable)).response.wait(test.waitScope);
    KJ_EXPECT(response.statusCode == 204);
    KJ_EXPECT(response.body->readAllText().wait(test.waitScope) == "");
  }

  // A body shorter than the declared size ended early, also when all of it is missing.
  for (bool partly: { true, false }) {
    KJ_CONTEXT(partly);
    ReturnedResponseClientTest test([partly](capnp::HttpResponse::Builder response) {
      response.setStatusCode(200);
      response.setStatusText("OK");
      response.getBodySize().setFixed(6);
      if (partly) response.setInlineBody("foo"_kjb);
    });
    auto response = test.client->request(
        kj::HttpMethod::GET, "/", kj::HttpHeaders(*test.headerTable)).response.wait(test.waitScope);
    KJ_EXPECT(response.statusCode == 200);
    KJ_EXPECT_THROW_MESSAGE("ended prematurely",
        response.body->readAllText().wait(test.waitScope));
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto client rejects a response both sent and returned") {
  ReturnedResponseClientTest test(fillSmallResponse, 0, true);
  auto response = test.client->request(
      kj::HttpMethod::GET, "/", kj::HttpHeaders(*test.headerTable)).response.wait(test.waitScope);
  KJ_EXPECT(response.statusCode == 203);
  KJ_EXPECT_THROW_MESSAGE("already called startResponse() or startWebSocket()",
      response.body->readAllText().wait(test.waitScope));
}

KJ_TEST("HTTP-over-Cap'n-Proto does not send inline bodies below LEVEL_3 or above the size limit") {
  {
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_2, 6, "foobar", "", false);
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    auto body = test.readStreamedBody();
    test.done.wait(test.waitScope);
    KJ_EXPECT(body.wait(test.waitScope) == "foobar");
  }

  {
    auto big = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE + 1));
    InlineBodyTest test(HttpOverCapnpFactory::LEVEL_3, big.size(), big, "", false);
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->started);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    auto body = test.readStreamedBody();
    test.done.wait(test.waitScope);
    KJ_EXPECT(body.wait(test.waitScope) == big);
  }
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

// Plain-struct Cap'n Proto HTTP hop: owns client/server ByteStreamFactory & HttpOverCapnpFactory
// plus a shared HttpHeaderTable, and wraps a backend service directly or across TwoParty RPC.
struct TwoPartyHop {
  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory;
  HttpOverCapnpFactory serverFactory;
  kj::Own<kj::HttpHeaderTable> table;

  kj::Maybe<kj::TwoWayPipe> rpcPipe;
  kj::Maybe<kj::Own<TwoPartyServer>> rpcServer;
  kj::Maybe<kj::Own<TwoPartyClient>> rpcClient;
  kj::Maybe<kj::Own<kj::HttpService>> ingress;

  explicit TwoPartyHop(
      HttpOverCapnpFactory::OptimizationLevel clientLevel = TEST_PEER_OPTIMIZATION_LEVEL,
      HttpOverCapnpFactory::OptimizationLevel serverLevel = TEST_PEER_OPTIMIZATION_LEVEL,
      HttpOverCapnpFactory::Settings clientSettings = {},
      HttpOverCapnpFactory::Settings serverSettings = {})
      : clientFactory(clientStreamFactory, tableBuilder, clientLevel, kj::mv(clientSettings)),
        serverFactory(serverStreamFactory, tableBuilder, serverLevel, kj::mv(serverSettings)),
        table(tableBuilder.build()) {}

  kj::HttpService& wrapDirect(kj::Own<kj::HttpService> backend) {
    ingress = clientFactory.capnpToKj(serverFactory.kjToCapnp(kj::mv(backend)));
    return *KJ_ASSERT_NONNULL(ingress);
  }

  kj::HttpService& wrapOverRpc(kj::Own<kj::HttpService> backend) {
    return wrapCapnpOverRpc(serverFactory.kjToCapnp(kj::mv(backend)));
  }

  kj::HttpService& wrapCapnpOverRpc(capnp::HttpService::Client capnpBackend) {
    rpcPipe = kj::newTwoWayPipe();
    rpcServer = kj::heap<TwoPartyServer>(kj::mv(capnpBackend));
    KJ_ASSERT_NONNULL(rpcServer)->accept(kj::mv(KJ_ASSERT_NONNULL(rpcPipe).ends[1]));
    rpcClient = kj::heap<TwoPartyClient>(*KJ_ASSERT_NONNULL(rpcPipe).ends[0]);
    ingress = clientFactory.capnpToKj(
        KJ_ASSERT_NONNULL(rpcClient)->bootstrap().castAs<capnp::HttpService>());
    return *KJ_ASSERT_NONNULL(ingress);
  }
};

// Plain-struct HttpServer + TwoWayPipe + HttpClient front for real HTTP/1.1 WebSocket upgrades.
struct HttpServerFront {
  kj::TimerImpl timer;
  kj::HttpServer server;
  kj::TwoWayPipe pipe;
  kj::Promise<void> listenTask;
  kj::Own<kj::HttpClient> client;

  HttpServerFront(kj::HttpHeaderTable& table, kj::HttpService& service,
                  kj::HttpClientSettings settings)
      : timer(kj::origin<kj::TimePoint>()),
        server(timer, table, service),
        pipe(kj::newTwoWayPipe()),
        listenTask(server.listenHttp(kj::mv(pipe.ends[1]))),
        client(kj::newHttpClient(table, *pipe.ends[0], settings)) {}

  HttpServerFront(kj::HttpHeaderTable& table, kj::HttpService& service,
                  kj::EntropySource& entropy)
      : HttpServerFront(table, service, [&]() {
          kj::HttpClientSettings s;
          s.entropySource = entropy;
          return s;
        }()) {}

  kj::HttpClient::WebSocketResponse openWebSocket(
      kj::StringPtr url, kj::HttpHeaders headers, kj::WaitScope& waitScope) {
    return client->openWebSocket(url, headers).wait(waitScope);
  }

  void closeAndWait(kj::WaitScope& waitScope) {
    client = nullptr;
    pipe.ends[0] = nullptr;
    listenTask.wait(waitScope);
  }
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
                              kj::WaitScope& waitScope,
                              bool rawWebSocket) {
  enum class Scenario { IDLE, PENDING_WRITE, CLOSED, CLIENT_ABORT_DURING_OVERLOAD };
  for (auto scenario: {Scenario::IDLE, Scenario::PENDING_WRITE, Scenario::CLOSED,
                       Scenario::CLIENT_ABORT_DURING_OVERLOAD}) {
    KJ_CONTEXT(static_cast<int>(scenario), rawWebSocket);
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

      if (rawWebSocket) {
        KJ_EXPECT_THROW(DISCONNECTED, send.wait(waitScope));
        KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
      } else {
        auto message = clientWs->receive().wait(waitScope);
        KJ_ASSERT(message.is<kj::String>());
        KJ_EXPECT(message.get<kj::String>() == "message before overload");
        send.wait(waitScope);
        KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
      }
    } else if (scenario == Scenario::CLOSED) {
      auto close = serverWs->close(1234, "closed before overload"_kj);
      auto message = clientWs->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::WebSocket::Close>());
      KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1234);
      KJ_EXPECT(message.get<kj::WebSocket::Close>().reason == "closed before overload");
      close.wait(waitScope);

      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
      KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    } else if (scenario == Scenario::CLIENT_ABORT_DURING_OVERLOAD) {
      // If the client aborts without reading the 1013 Close frame, closeWebSocketForOverload()
      // must unblock instead of hanging on the pipe write.
      auto aborted = serverWs->whenAborted();
      donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
      kj::evalLater([]() {}).wait(waitScope);
      clientWs->abort();
      clientWs = nullptr;
      aborted.wait(waitScope);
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

  TwoPartyHop hop;
  runWebSocketTests(*hop.table, hop.clientFactory, hop.serverFactory, waitScope);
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
  TestEntropySource entropy;
  for (bool enableRaw: {false, true}) {
    KJ_CONTEXT(enableRaw);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    HttpOverCapnpFactory::Settings settings =
        enableRaw ? HttpOverCapnpFactory::Settings{.enableRawWebSocket = true,
                                                   .entropySource = entropy}
                  : HttpOverCapnpFactory::Settings{};
    TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                    settings, settings);
    runWebSocketOverloadTest(
        *hop.table, hop.clientFactory, hop.serverFactory, waitScope, enableRaw);
  }
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket over HttpServer and TwoParty RPC") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_2);
  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto& ingress = hop.wrapOverRpc(kj::heap<WebSocketAccepter>(
      *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto serverWs = wsPaf.promise.wait(waitScope);

  runWebSocketBasicTestCase(*clientWs, *serverWs, waitScope);
  serverWs = nullptr;
  donePaf.fulfiller->fulfill();
  clientWs = nullptr;
  front.closeAndWait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto LEVEL_2 WebSocket disconnect releases downSocket with active whenAborted watchers") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  // Part 1: Two concurrent whenAborted() watchers, local disconnect(), repeated disconnect(),
  // and post-disconnect whenAborted() do not pin downSocket or report a peer abort.
  {
    TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_2);
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto& ingress = hop.wrapOverRpc(kj::heap<WebSocketAccepter>(
        *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto client = kj::newHttpClient(ingress);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*hop.table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto watch1 = serverWs->whenAborted();
    auto watch2 = serverWs->whenAborted();
    KJ_EXPECT(!watch1.poll(waitScope));
    KJ_EXPECT(!watch2.poll(waitScope));

    // Local disconnect() and repeated disconnect() release `out` and cancel both `whenResolved()`
    // branches on the next turn without reporting a peer abort.
    serverWs->disconnect();
    serverWs->disconnect();

    // Poll watchers once so the signaled StickyFlag cancels `whenResolved()` and releases the
    // remote downSocket capability; neither watcher may resolve.
    KJ_EXPECT(!watch1.poll(waitScope));
    KJ_EXPECT(!watch2.poll(waitScope));

    // Post-disconnect whenAborted() stays pending (NEVER_DONE) rather than throwing.
    auto watchAfter = serverWs->whenAborted();
    KJ_EXPECT(!watchAfter.poll(waitScope));

    // Because downSocket was actually released on the wire, clientWs->receive() sees DISCONNECTED
    // even while all three watchers remain alive.
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    KJ_EXPECT(!watch1.poll(waitScope));
    KJ_EXPECT(!watch2.poll(waitScope));
    KJ_EXPECT(!watchAfter.poll(waitScope));

    watch1 = kj::READY_NOW;
    watch2 = kj::READY_NOW;
    watchAfter = kj::READY_NOW;
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
  }

  // Part 2: Independent real-peer-abort control — without local disconnect(), client abort still
  // resolves serverWs->whenAborted().
  {
    TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_2);
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto& ingress = hop.wrapOverRpc(kj::heap<WebSocketAccepter>(
        *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
    auto client = kj::newHttpClient(ingress);

    auto resp = client->openWebSocket("/ws", kj::HttpHeaders(*hop.table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto watch = serverWs->whenAborted();
    KJ_EXPECT(!watch.poll(waitScope));
    clientWs->abort();
    watch.wait(waitScope);

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
  }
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

KJ_TEST("OutOpGuard tracks active count and broken state with zero heap allocations") {
  bool broken = false;
  uint activeCount = 0;

  // Successful completion: increments once, move disarms source, decrements once, broken stays false.
  {
    _::OutOpGuard g1(broken, &activeCount);
    KJ_EXPECT(activeCount == 1);
    KJ_EXPECT(!broken);
    _::OutOpGuard g2(kj::mv(g1));
    KJ_EXPECT(activeCount == 1);
    g2.complete();
  }
  KJ_EXPECT(activeCount == 0);
  KJ_EXPECT(!broken);

  // Incomplete exit (cancel/failure): decrements once and sets broken = true.
  {
    _::OutOpGuard g1(broken, &activeCount);
    _::OutOpGuard g2(kj::mv(g1));
    KJ_EXPECT(activeCount == 1);
    KJ_EXPECT(!broken);
  }
  KJ_EXPECT(activeCount == 0);
  KJ_EXPECT(broken);

  // Without an activeCount pointer, still marks broken only on incomplete exit.
  broken = false;
  {
    _::OutOpGuard g(broken);
    g.complete();
  }
  KJ_EXPECT(!broken);
  {
    _::OutOpGuard g(broken);
  }
  KJ_EXPECT(broken);
}

KJ_TEST("ByteStreamIoStream distinguishes clean shutdownWrite, canceled write, abortWrite, and peer abort") {
  class MockExplicitEndStream final: public ExplicitEndOutputStream {
  public:
    MockExplicitEndStream(bool& sawEnd,
                          kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& writeFulfiller)
        : sawEnd(sawEnd), writeFulfiller(writeFulfiller) {}

    kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
      auto paf = kj::newPromiseAndFulfiller<void>();
      writeFulfiller = kj::mv(paf.fulfiller);
      return kj::mv(paf.promise);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
      return write(kj::ArrayPtr<const byte>());
    }
    kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }
    kj::Promise<void> end() override {
      sawEnd = true;
      return kj::READY_NOW;
    }

  private:
    bool& sawEnd;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& writeFulfiller;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  // 1) Clean write + shutdownWrite() calls end() via SharedEndTask and keeps whenWriteDisconnected pending.
  {
    auto pipe = kj::newOneWayPipe();
    bool sawEnd = false;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> wf;
    auto abortPaf = kj::newPromiseAndFulfiller<void>();
    auto sharedEnd = kj::rc<_::SharedEndTask>();
    _::ByteStreamIoStream stream(
        kj::mv(pipe.in), kj::heap<MockExplicitEndStream>(sawEnd, wf),
        kj::mv(abortPaf.promise), sharedEnd.addRef());

    auto watch = stream.whenWriteDisconnected();
    KJ_EXPECT(!watch.poll(waitScope));

    auto writeTask = stream.write("ok"_kjb);
    KJ_ASSERT_NONNULL(wf)->fulfill();
    writeTask.wait(waitScope);

    stream.shutdownWrite();
    sharedEnd->finish().wait(waitScope);
    KJ_EXPECT(sawEnd);
    KJ_EXPECT(!watch.poll(waitScope));
  }

  // 2) Canceled in-flight write prevents shutdownWrite() from calling end().
  {
    auto pipe = kj::newOneWayPipe();
    bool sawEnd = false;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> wf;
    auto sharedEnd = kj::rc<_::SharedEndTask>();
    _::ByteStreamIoStream stream(
        kj::mv(pipe.in), kj::heap<MockExplicitEndStream>(sawEnd, wf),
        kj::NEVER_DONE, sharedEnd.addRef());

    {
      auto writeTask = stream.write("blocked"_kjb);
      KJ_EXPECT(!writeTask.poll(waitScope));
      // Drop writeTask without resolving -> OutOpGuard marks outBroken.
    }
    stream.shutdownWrite();
    sharedEnd->finish().wait(waitScope);
    KJ_EXPECT(!sawEnd);
  }

  // 3) abortWrite() skips end() and releases peerAbortFork.
  {
    auto pipe = kj::newOneWayPipe();
    bool sawEnd = false;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> wf;
    auto sharedEnd = kj::rc<_::SharedEndTask>();
    _::ByteStreamIoStream stream(
        kj::mv(pipe.in), kj::heap<MockExplicitEndStream>(sawEnd, wf),
        kj::NEVER_DONE, sharedEnd.addRef());

    stream.abortWrite(KJ_EXCEPTION(DISCONNECTED, "aborted"));
    stream.shutdownWrite();
    sharedEnd->finish().wait(waitScope);
    KJ_EXPECT(!sawEnd);
  }

  // 4) Peer abort turns EOF on tryRead() into DISCONNECTED when readEndResult == ABORTED.
  {
    auto pipe = kj::newOneWayPipe();
    bool sawEnd = false;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> wf;
    kj::Maybe<_::DownEndKind> endKind = _::DownEndKind::ABORTED;
    auto sharedEnd = kj::rc<_::SharedEndTask>();
    _::ByteStreamIoStream stream(
        kj::mv(pipe.in), kj::heap<MockExplicitEndStream>(sawEnd, wf),
        kj::NEVER_DONE, sharedEnd.addRef(), endKind);

    pipe.out = nullptr;
    byte buf[4] = {};
    KJ_EXPECT_THROW(DISCONNECTED, stream.tryRead(buf, 1, sizeof(buf)).wait(waitScope));
  }
}

KJ_TEST("RawWebSocketFrameTracker parses RFC 6455 frame boundaries across arbitrary chunks") {
  // Helper feeding the same wire bytes both all-at-once and 1 byte at a time.
  auto checkBytes = [](kj::ArrayPtr<const byte> bytes, bool expectBoundary, bool expectClose) {
    for (bool oneByteAtATime: {false, true}) {
      KJ_CONTEXT(oneByteAtATime);
      _::RawWebSocketFrameTracker tracker;
      if (oneByteAtATime) {
        for (size_t i = 0; i < bytes.size(); ++i) {
          tracker.consume(bytes.slice(i, i + 1));
        }
      } else {
        tracker.consume(bytes);
      }
      KJ_EXPECT(tracker.atFrameBoundary() == expectBoundary);
      KJ_EXPECT(tracker.hasSeenClose() == expectClose);
    }
  };

  // 1) Empty stream starts at a frame boundary with no Close seen.
  checkBytes(nullptr, /*expectBoundary=*/true, /*expectClose=*/false);

  // 2) Short (7-bit) unmasked text frame "hi": complete vs truncated.
  {
    const byte frame[] = {0x81, 0x02, 'h', 'i'};
    checkBytes(frame, true, false);
    checkBytes(kj::arrayPtr(frame, 3), false, false);
  }

  // 3) 16-bit extended length (len7 == 126, length == 130) text frame.
  {
    auto frame = kj::heapArray<byte>(4 + 130);
    frame[0] = 0x82;
    frame[1] = 126;
    frame[2] = 0x00;
    frame[3] = 130;
    frame.slice(4, frame.size()).fill(byte(0xab));
    checkBytes(frame, true, false);
    checkBytes(frame.slice(0, frame.size() - 1), false, false);
  }

  // 4) 64-bit extended length (len7 == 127, length == 200) binary frame.
  {
    auto frame = kj::heapArray<byte>(10 + 200);
    frame[0] = 0x82;
    frame[1] = 127;
    frame.slice(2, 9).fill(byte(0));
    frame[9] = 200;
    frame.slice(10, frame.size()).fill(byte(0xcd));
    checkBytes(frame, true, false);
    checkBytes(frame.slice(0, frame.size() - 1), false, false);
  }

  // 5) Masked frame (mask bit set + 4-byte mask key + 3-byte payload).
  {
    const byte masked[] = {0x81, 0x83, 0x11, 0x22, 0x33, 0x44, 'a', 'b', 'c'};
    checkBytes(masked, true, false);
    checkBytes(kj::arrayPtr(masked, 8), false, false);
  }

  // 6) 64-bit payload length with MSB set (invalid per RFC 6455 section 5.2).
  {
    const byte badMsb[] = {0x82, 127, 0x80, 0, 0, 0, 0, 0, 0, 1, 'x'};
    checkBytes(badMsb, false, false);
  }

  // 7) Valid Close frame vs non-FIN Close vs RSV-bit Close vs Close followed by truncated frame.
  {
    const byte validClose[] = {0x88, 0x02, 0x03, 0xe8};  // FIN=1, RSV=0, Close(1000)
    checkBytes(validClose, true, true);

    const byte nonFinClose[] = {0x08, 0x02, 0x03, 0xe8};  // FIN=0
    checkBytes(nonFinClose, true, false);

    const byte rsvClose[] = {0x98, 0x02, 0x03, 0xe8};  // RSV3=1
    checkBytes(rsvClose, true, false);

    const byte closePlusTruncated[] = {0x88, 0x02, 0x03, 0xe8, 0x81, 0x04, 'a', 'b'};
    checkBytes(closePlusTruncated, false, true);
  }
}

KJ_TEST("RawWebSocketDownStream tracks writes, canceled writes, overload 1013, and DownEndKind") {
  class BlockingOutputStream final: public kj::AsyncOutputStream {
  public:
    explicit BlockingOutputStream(kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfiller)
        : fulfiller(fulfiller) {}
    kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
      auto paf = kj::newPromiseAndFulfiller<void>();
      fulfiller = kj::mv(paf.fulfiller);
      return kj::mv(paf.promise);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
      return write(kj::ArrayPtr<const byte>());
    }
    kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }

  private:
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>>& fulfiller;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  // 1) Successful Close frame write -> CLOSED_WITH_FRAME.
  {
    auto pipe = kj::newOneWayPipe();
    kj::Maybe<_::RawWebSocketDownStream&> selfRef;
    kj::Maybe<_::DownEndKind> endResult;
    auto endPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    const byte closeFrame[] = {0x88, 0x02, 0x03, 0xe8};
    {
      _::RawWebSocketDownStream down(
          kj::mv(pipe.out), selfRef, endResult, kj::mv(endPaf.fulfiller));
      auto drain = pipe.in->readAllBytes();
      down.write(closeFrame).wait(waitScope);
      KJ_EXPECT(down.prepareForOverloadClose() == _::RawWebSocketDownStream::OverloadCloseStatus::CLOSED);
      drain.wait(waitScope);
    }
    KJ_EXPECT(endResult == _::DownEndKind::CLOSED_WITH_FRAME);
    KJ_EXPECT(endPaf.promise.wait(waitScope) == _::DownEndKind::CLOSED_WITH_FRAME);
    KJ_EXPECT(selfRef == kj::none);
  }

  // 2) Canceled blocked write marks broken -> prepareForOverloadClose() returns WRITE_IN_PROGRESS
  //    and destruction without prior cancel() cleanly unwinds writeCanceler -> ABORTED.
  {
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> wf;
    kj::Maybe<_::RawWebSocketDownStream&> selfRef;
    kj::Maybe<_::DownEndKind> endResult;
    auto endPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    const byte textFrame[] = {0x81, 0x02, 'h', 'i'};
    {
      _::RawWebSocketDownStream down(
          kj::heap<BlockingOutputStream>(wf), selfRef, endResult, kj::mv(endPaf.fulfiller));
      auto writeTask = down.write(textFrame);
      KJ_EXPECT(!writeTask.poll(waitScope));
      // Active write in flight -> WRITE_IN_PROGRESS.
      KJ_EXPECT(down.prepareForOverloadClose() ==
                _::RawWebSocketDownStream::OverloadCloseStatus::WRITE_IN_PROGRESS);
      // Drop writeTask before resolving (canceled write).
      writeTask = kj::READY_NOW;
      down.markExplicitEnd();
    }
    KJ_EXPECT(endResult == _::DownEndKind::ABORTED);
    KJ_EXPECT(endPaf.promise.wait(waitScope) == _::DownEndKind::ABORTED);
  }

  // 3) Idle stream: prepareForOverloadClose() == READY and sendOverloadClose() writes a valid
  //    RFC 6455 1013 Close frame and signals EOF.
  {
    auto pipe = kj::newOneWayPipe();
    kj::Maybe<_::RawWebSocketDownStream&> selfRef;
    kj::Maybe<_::DownEndKind> endResult;
    auto endPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    auto drain = pipe.in->readAllBytes();
    {
      _::RawWebSocketDownStream down(
          kj::mv(pipe.out), selfRef, endResult, kj::mv(endPaf.fulfiller));
      KJ_EXPECT(down.prepareForOverloadClose() ==
                _::RawWebSocketDownStream::OverloadCloseStatus::READY);
      down.sendOverloadClose().wait(waitScope);
    }
    auto bytes = drain.wait(waitScope);
    KJ_ASSERT(bytes.size() >= 4);
    KJ_EXPECT(bytes[0] == 0x88);
    KJ_EXPECT(((uint16_t(bytes[2]) << 8) | bytes[3]) == 1013);
    KJ_EXPECT(endResult == _::DownEndKind::CLOSED_WITH_FRAME);
  }

  // 4) AbortableByteStream: explicit end() -> HALF_CLOSED without rejecting shortenPath;
  //    abortPromise rejection propagates DISCONNECTED through shortenPath().
  {
    auto pipe = kj::newOneWayPipe();
    kj::Maybe<_::RawWebSocketDownStream&> selfRef;
    kj::Maybe<_::DownEndKind> endResult;
    auto endPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    auto abortPaf = kj::newPromiseAndFulfiller<void>();
    capnp::ByteStream::Client client = kj::heap<_::AbortableByteStream>(
        kj::heap<_::RawWebSocketDownStream>(
            kj::mv(pipe.out), selfRef, endResult, kj::mv(endPaf.fulfiller)),
        kj::mv(abortPaf.promise));
    auto resolved = client.whenResolved();
    KJ_EXPECT(!resolved.poll(waitScope));
    client.endRequest().send().wait(waitScope);
    KJ_EXPECT(endPaf.promise.wait(waitScope) == _::DownEndKind::HALF_CLOSED);
    KJ_EXPECT(!resolved.poll(waitScope));

    abortPaf.fulfiller->reject(KJ_EXCEPTION(DISCONNECTED, "client aborted"));
    KJ_EXPECT_THROW(DISCONNECTED, resolved.wait(waitScope));
  }

  // 5) cancel() clears the owner's stream reference immediately (preventing a later call on a
  //    destroyed stream after the server drops `down`) and records ABORTED.
  {
    auto pipe = kj::newOneWayPipe();
    kj::Maybe<_::RawWebSocketDownStream&> selfRef;
    kj::Maybe<_::DownEndKind> endResult;
    auto endPaf = kj::newPromiseAndFulfiller<_::DownEndKind>();
    auto down = kj::heap<_::RawWebSocketDownStream>(
        kj::mv(pipe.out), selfRef, endResult, kj::mv(endPaf.fulfiller));
    KJ_EXPECT(selfRef != kj::none);

    down->cancel();
    // Both owner references must be updated/cleared immediately on cancel(), before destruction.
    KJ_EXPECT(selfRef == kj::none);
    KJ_EXPECT(endResult == _::DownEndKind::ABORTED);
    KJ_EXPECT(endPaf.promise.wait(waitScope) == _::DownEndKind::ABORTED);

    // Destroying `down` later must not corrupt the owner's state or leave a dangling reference.
    down = nullptr;
    KJ_EXPECT(selfRef == kj::none);
    KJ_EXPECT(endResult == _::DownEndKind::ABORTED);
  }
}

class RawWebSocketSupportInspector final: public capnp::HttpService::Server {
public:
  RawWebSocketSupportInspector(
      kj::Maybe<capnp::RawWebSocketSupport>& observed,
      bool attemptRawWebSocket = false,
      kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> startRawErrorFulfiller = kj::none)
      : observed(observed), attemptRawWebSocket(attemptRawWebSocket),
        startRawErrorFulfiller(kj::mv(startRawErrorFulfiller)) {}

  kj::Promise<void> request(RequestContext context) override {
    auto params = context.getParams();
    observed = params.getRequest().getRawWebSocketSupport();

    if (attemptRawWebSocket) {
      auto rawReq = params.getContext().startRawWebSocketRequest();
      auto dummyPipe = kj::newOneWayPipe();
      ByteStreamFactory sf;
      rawReq.setUp(sf.kjToCapnp(kj::mv(dummyPipe.out)));
      return rawReq.send().then([](auto&&) {
        KJ_FAIL_EXPECT("startRawWebSocket should have failed when disabled");
      }, [this](kj::Exception&& e) {
        KJ_IF_SOME(f, startRawErrorFulfiller) {
          f->reject(kj::mv(e));
        }
      });
    }

    auto respReq = params.getContext().startResponseRequest();
    auto resp = respReq.initResponse();
    resp.setStatusCode(200);
    resp.setStatusText("OK");
    resp.getBodySize().setFixed(0);
    return respReq.send().ignoreResult();
  }

private:
  kj::Maybe<capnp::RawWebSocketSupport>& observed;
  bool attemptRawWebSocket;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> startRawErrorFulfiller;
};

KJ_TEST("HTTP-over-Cap'n-Proto Settings::enableRawWebSocket requires opt-in and entropySource") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  // Enabling raw WebSockets without entropySource fails fast at factory construction.
  {
    ByteStreamFactory streamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory::HeaderIdBundle ids(tableBuilder);
    KJ_EXPECT_THROW_MESSAGE("entropySource", HttpOverCapnpFactory(
        streamFactory, kj::mv(ids), HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true}));
  }

  // Supplying entropySource while enableRawWebSocket is false keeps advertisement off and rejects
  // direct startRawWebSocket() calls.
  {
    TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                    {.enableRawWebSocket = false, .entropySource = entropy});
    kj::Maybe<capnp::RawWebSocketSupport> observed;
    auto errPaf = kj::newPromiseAndFulfiller<void>();
    auto& ingress = hop.wrapCapnpOverRpc(
        kj::heap<RawWebSocketSupportInspector>(observed, true, kj::mv(errPaf.fulfiller)));
    auto client = kj::newHttpClient(ingress);

    auto req = client->request(kj::HttpMethod::GET, "/test", kj::HttpHeaders(*hop.table));
    KJ_EXPECT_THROW(FAILED, req.response.wait(waitScope));
    KJ_EXPECT(observed == capnp::RawWebSocketSupport::NONE);
    KJ_EXPECT_THROW_MESSAGE("enableRawWebSocket", errPaf.promise.wait(waitScope));
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto client startRawWebSocket exchanges frames with an explicit raw peer") {
  // Directly exercises ClientRequestContext::startRawWebSocket() and RawWebSocketSession against
  // an explicit raw capnp::HttpService::Server before advertisement and server selection are
  // activated.
  class ExplicitRawEchoServer final: public capnp::HttpService::Server {
  public:
    explicit ExplicitRawEchoServer(ByteStreamFactory& streamFactory)
        : streamFactory(streamFactory) {}

    kj::Promise<void> request(RequestContext context) override {
      auto params = context.getParams();
      KJ_EXPECT(params.getRequest().getRawWebSocketSupport() !=
                capnp::RawWebSocketSupport::NONE);

      auto upPipe = kj::newOneWayPipe();
      auto rawReq = params.getContext().startRawWebSocketRequest();
      rawReq.setUp(streamFactory.kjToCapnp(kj::mv(upPipe.out)));
      auto downCap = rawReq.send().getDown();

      auto downStream = streamFactory.capnpToKjExplicitEnd(kj::mv(downCap));
      auto endTask = kj::rc<_::SharedEndTask>();
      auto ioStream = kj::heap<_::ByteStreamIoStream>(
          kj::mv(upPipe.in), kj::mv(downStream), kj::NEVER_DONE, endTask.addRef());
      auto serverWs = kj::newWebSocket(kj::mv(ioStream), kj::none);

      auto msg = co_await serverWs->receive();
      KJ_ASSERT(msg.is<kj::String>());
      KJ_EXPECT(msg.get<kj::String>() == "hello raw");
      co_await serverWs->send("echo raw"_kj);

      auto closeMsg = co_await serverWs->receive();
      KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1000);
      co_await serverWs->close(1000, "bye"_kj);
      serverWs->disconnect();
      serverWs = nullptr;
      co_await endTask->finish();
    }

  private:
    ByteStreamFactory& streamFactory;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto& ingress = hop.wrapCapnpOverRpc(
      kj::heap<ExplicitRawEchoServer>(hop.serverStreamFactory));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/raw", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  clientWs->send("hello raw"_kj).wait(waitScope);
  auto reply = clientWs->receive().wait(waitScope);
  KJ_ASSERT(reply.is<kj::String>());
  KJ_EXPECT(reply.get<kj::String>() == "echo raw");

  clientWs->close(1000, "done"_kj).wait(waitScope);
  auto closeMsg = clientWs->receive().wait(waitScope);
  KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
  KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1000);
  KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().reason == "bye");

  clientWs = nullptr;
  front.closeAndWait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto WebSocket interoperability across raw settings and optimization levels") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  struct PeerPair {
    HttpOverCapnpFactory::OptimizationLevel clientLevel;
    bool clientRaw;
    HttpOverCapnpFactory::OptimizationLevel serverLevel;
    bool serverRaw;
  };
  PeerPair pairs[] = {
    { HttpOverCapnpFactory::LEVEL_3, true,  HttpOverCapnpFactory::LEVEL_3, true  },
    { HttpOverCapnpFactory::LEVEL_3, true,  HttpOverCapnpFactory::LEVEL_3, false },
    { HttpOverCapnpFactory::LEVEL_3, false, HttpOverCapnpFactory::LEVEL_3, true  },
    { HttpOverCapnpFactory::LEVEL_3, false, HttpOverCapnpFactory::LEVEL_3, false },
    { HttpOverCapnpFactory::LEVEL_2, true,  HttpOverCapnpFactory::LEVEL_3, true  },
    { HttpOverCapnpFactory::LEVEL_3, true,  HttpOverCapnpFactory::LEVEL_2, true  },
    { HttpOverCapnpFactory::LEVEL_2, true,  HttpOverCapnpFactory::LEVEL_2, true  },
    { HttpOverCapnpFactory::LEVEL_2, true,  HttpOverCapnpFactory::LEVEL_3, false },
    { HttpOverCapnpFactory::LEVEL_3, false, HttpOverCapnpFactory::LEVEL_2, true  },
  };

  for (auto pair: pairs) {
    KJ_CONTEXT(static_cast<int>(pair.clientLevel), pair.clientRaw,
               static_cast<int>(pair.serverLevel), pair.serverRaw);
    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory::Settings clientSettings;
    if (pair.clientRaw) {
      clientSettings.enableRawWebSocket = true;
      clientSettings.entropySource = entropy;
    }
    HttpOverCapnpFactory::Settings serverSettings;
    if (pair.serverRaw) {
      serverSettings.enableRawWebSocket = true;
      serverSettings.entropySource = entropy;
    }
    HttpOverCapnpFactory clientFactory(
        streamFactory1, tableBuilder, pair.clientLevel, clientSettings);
    HttpOverCapnpFactory serverFactory(
        streamFactory2, tableBuilder, pair.serverLevel, serverSettings);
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

#if KJ_HAS_ZLIB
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

#endif  // KJ_HAS_ZLIB

KJ_TEST("HTTP-over-Cap'n-Proto enableRawWebSocket respects rawWebSocketSupport, compression, and HTTP level") {
  enum class WebSocketMethod { NONE, LEGACY, RAW };

  class RecordingContext final: public capnp::HttpService::ClientRequestContext::Server {
  public:
    RecordingContext(WebSocketMethod& called, bool& hadCompression,
                     ByteStreamFactory& streamFactory)
        : called(called), hadCompression(hadCompression), streamFactory(streamFactory) {}

    kj::Promise<void> startWebSocket(StartWebSocketContext context) override {
      called = WebSocketMethod::LEGACY;
      return kj::READY_NOW;
    }

    kj::Promise<void> startRawWebSocket(StartRawWebSocketContext context) override {
      called = WebSocketMethod::RAW;
      hadCompression = context.getParams().hasCompression();
      context.getResults().setDown(streamFactory.kjToCapnp(kj::heap<kj::NullStream>()));
      return kj::READY_NOW;
    }

  private:
    WebSocketMethod& called;
    bool& hadCompression;
    ByteStreamFactory& streamFactory;
  };

  struct Case {
    HttpOverCapnpFactory::OptimizationLevel serverLevel;
    bool serverRawEnabled;
    capnp::RawWebSocketSupport support;
    bool negotiateDeflate;
    WebSocketMethod expected;
    bool expectCompression;
  };

  Case cases[] = {
    { HttpOverCapnpFactory::LEVEL_3, true,  capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, false,
      WebSocketMethod::RAW, false },
    { HttpOverCapnpFactory::LEVEL_2, true,  capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, false,
      WebSocketMethod::RAW, false },
    { HttpOverCapnpFactory::LEVEL_3, true,  capnp::RawWebSocketSupport::UNCOMPRESSED, false,
      WebSocketMethod::RAW, false },
    { HttpOverCapnpFactory::LEVEL_3, true,  capnp::RawWebSocketSupport::NONE, false,
      WebSocketMethod::LEGACY, false },
    { HttpOverCapnpFactory::LEVEL_3, false, capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, false,
      WebSocketMethod::LEGACY, false },
    { HttpOverCapnpFactory::LEVEL_2, false, capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, false,
      WebSocketMethod::LEGACY, false },
#if KJ_HAS_ZLIB
    { HttpOverCapnpFactory::LEVEL_3, true,  capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, true,
      WebSocketMethod::RAW, true },
    { HttpOverCapnpFactory::LEVEL_2, true,  capnp::RawWebSocketSupport::PERMESSAGE_DEFLATE, true,
      WebSocketMethod::RAW, true },
    // An uncompressed-only client (e.g. built without zlib) falls back to startWebSocket() when
    // compression is negotiated.
    { HttpOverCapnpFactory::LEVEL_3, true,  capnp::RawWebSocketSupport::UNCOMPRESSED, true,
      WebSocketMethod::LEGACY, false },
#endif
  };

  TestEntropySource entropy;
  for (auto testCase: cases) {
    KJ_CONTEXT(static_cast<uint>(testCase.serverLevel), testCase.serverRawEnabled,
               static_cast<uint>(testCase.support), testCase.negotiateDeflate);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
#if KJ_HAS_ZLIB
    auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
#endif
    HttpOverCapnpFactory::Settings serverSettings;
    if (testCase.serverRawEnabled) {
      serverSettings.enableRawWebSocket = true;
      serverSettings.entropySource = entropy;
    }
    HttpOverCapnpFactory serverFactory(
        streamFactory1, tableBuilder, testCase.serverLevel, serverSettings);
    auto headerTable = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    kj::Own<kj::HttpService> innerService;
#if KJ_HAS_ZLIB
    if (testCase.negotiateDeflate) {
      innerService = kj::heap<CustomExtWebSocketAccepter>(
          *headerTable, extHeaderId, kj::StringPtr("permessage-deflate"_kj),
          kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise));
    } else
#endif
    {
      innerService = kj::heap<WebSocketAccepter>(
          *headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise));
    }
    auto service = serverFactory.kjToCapnp(kj::mv(innerService));

    WebSocketMethod called = WebSocketMethod::NONE;
    bool hadCompression = false;
    auto req = service.requestRequest();
    auto metadata = req.initRequest();
    metadata.setMethod(capnp::HttpMethod::GET);
    metadata.setUrl("/ws");
    metadata.getBodySize().setFixed(0);
    metadata.setRawWebSocketSupport(testCase.support);
    if (testCase.negotiateDeflate) {
      auto hdrs = metadata.initHeaders(1);
      auto nv = hdrs[0].initUncommon();
      nv.setName("Sec-WebSocket-Extensions");
      nv.setValue("permessage-deflate");
    }
    req.setContext(kj::heap<RecordingContext>(called, hadCompression, streamFactory2));

    auto call = req.send();
    auto serverWs = wsPaf.promise.wait(waitScope);
    waitScope.poll();
    KJ_EXPECT(called == testCase.expected);
    KJ_EXPECT(hadCompression == testCase.expectCompression);

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    call.wait(waitScope);
  }
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket uses factory EntropySource and WebSocketErrorHandler") {
  // Verifies:
  // 1) Fallback masking for non-WebSocketImpl callers invokes HttpOverCapnpFactory's
  //    Settings::entropySource (never an internal predictable PRNG).
  // 2) Protocol errors from a malformed client frame invoke Settings::webSocketErrorHandler on
  //    the server raw WebSocket.
  class CustomWebSocketErrorHandler final: public kj::WebSocketErrorHandler {
  public:
    kj::Exception handleWebSocketProtocolError(kj::WebSocket::ProtocolError err) override {
      ++errorCount;
      lastStatusCode = err.statusCode;
      return KJ_EXCEPTION(FAILED, "custom-ws-error", err.statusCode);
    }
    uint errorCount = 0;
    uint16_t lastStatusCode = 0;
  };

  // Part 1: Verify factory entropySource is used when forwarding non-WebSocketImpl frames.
  {
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource factoryEntropy;
    TestEntropySource originClientEntropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = factoryEntropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = originClientEntropy});
    auto table = tableBuilder.build();

    auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto originDonePaf = kj::newPromiseAndFulfiller<void>();
    WebSocketAccepter originService(
        *table, kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
    kj::HttpServer originServer(timer, *table, originService);
    auto originPipe = kj::newTwoWayPipe();
    auto originListen = originServer.listenHttp(kj::mv(originPipe.ends[0]));
    kj::HttpClientSettings originSettings;
    originSettings.entropySource = originClientEntropy;
    auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], originSettings);

    auto capnpService = serverFactory.kjToCapnp(
        kj::heap<WebSocketPassthroughService>(*originClient));
    auto frontService = clientFactory.capnpToKj(kj::mv(capnpService));
    // kj::newHttpClient(*frontService) uses a WebSocketPipe (not WebSocketImpl), so client->server
    // frames are masked by rpcWs using clientFactory's entropySource and pumped raw to origin.
    auto frontClient = kj::newHttpClient(*frontService);

    auto resp = frontClient->openWebSocket("/mask", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto originWs = originWsPaf.promise.wait(waitScope);

    uint before = factoryEntropy.callCount;
    auto sendTask = clientWs->send("secret"_kj);
    auto msg = originWs->receive().wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::String>());
    KJ_EXPECT(msg.get<kj::String>() == "secret");
    KJ_EXPECT(factoryEntropy.callCount > before);

    originWs->abort();
    originWs = nullptr;
    originDonePaf.fulfiller->fulfill();
    clientWs = nullptr;
    originClient = nullptr;
    originListen.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Part 2: Verify server Settings::webSocketErrorHandler is invoked on malformed client frame.
  {
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;
    CustomWebSocketErrorHandler errorHandler;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true,
         .entropySource = entropy,
         .webSocketErrorHandler = errorHandler});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true,
         .entropySource = entropy,
         .webSocketErrorHandler = errorHandler});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto ingressService = clientFactory.capnpToKj(serverFactory.kjToCapnp(
        kj::heap<WebSocketAccepter>(*table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))));

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    // Send a raw HTTP WebSocket upgrade followed by a masked frame with RSV1 set (no compression).
    static constexpr kj::StringPtr rawUpgrade =
        "GET /bad-rsv HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"_kj;
    pipe.ends[1]->write(rawUpgrade.asBytes()).wait(waitScope);
    auto serverWs = wsPaf.promise.wait(waitScope);

    // Drain the 101 Switching Protocols response so HttpServer completes the upgrade on TwoWayPipe.
    byte responseBuf[512] = {};
    size_t respLen = pipe.ends[1]->tryRead(responseBuf, 1, sizeof(responseBuf)).wait(waitScope);
    KJ_ASSERT(kj::str(kj::arrayPtr(reinterpret_cast<const char*>(responseBuf), respLen))
                  .startsWith("HTTP/1.1 101 "));

    // FIN=1, RSV1..3=1 (0x70), opcode=1 (text), MASK=1, len=0, 4-byte mask.
    static constexpr byte badFrame[] = { 0xf1, 0x80, 0x01, 0x02, 0x03, 0x04 };
    auto writeBad = pipe.ends[1]->write(kj::arrayPtr(badFrame, sizeof(badFrame)));
    // WebSocketImpl sends a 1002 Close frame before invoking WebSocketErrorHandler; drain it from
    // the raw pipe concurrently so the write completes on TwoWayPipe.
    byte closeBuf[256] = {};
    auto drainClose = pipe.ends[1]->tryRead(closeBuf, 4, sizeof(closeBuf));
    KJ_EXPECT_THROW_MESSAGE("custom-ws-error", serverWs->receive().wait(waitScope));
    size_t closeLen = drainClose.wait(waitScope);
    KJ_ASSERT(closeLen >= 4);
    KJ_EXPECT(closeBuf[0] == 0x88);  // FIN=1, opcode=CLOSE
    KJ_EXPECT(((uint16_t(closeBuf[2]) << 8) | closeBuf[3]) == 1002);
    KJ_EXPECT(errorHandler.errorCount == 1);
    KJ_EXPECT(errorHandler.lastStatusCode == 1002);

    writeBad.catch_([](kj::Exception&&) {}).wait(waitScope);
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    pipe.ends[1] = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }
}


kj::Promise<void> forwardWebSocketMessagesLoop(kj::Own<kj::WebSocket> from, kj::WebSocket& to) {
  while (true) {
    auto msg = co_await from->receive();
    KJ_SWITCH_ONEOF(msg) {
      KJ_CASE_ONEOF(text, kj::String) { co_await to.send(text); }
      KJ_CASE_ONEOF(data, kj::Array<byte>) { co_await to.send(data); }
      KJ_CASE_ONEOF(close, kj::WebSocket::Close) {
        co_await to.close(close.code, close.reason);
        co_return;
      }
    }
  }
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket answers control Ping with active receive and explicit forwarding loop") {
  // Verifies real RFC 6455 control Ping -> Pong over TwoPartyClient raw WebSocket RPC for both:
  // 1) A terminating service with an active receive().
  // 2) An asymmetric service that reads client messages locally while forwarding origin messages
  //    in an explicit receive()/send() loop (the supported alternative to one-way pumpTo()).
  static constexpr kj::StringPtr rawUpgrade =
      "GET /ping HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
      "Sec-WebSocket-Version: 13\r\n\r\n"_kj;

  // Masked Ping frame with payload "hi" (mask = 0x11, 0x22, 0x33, 0x44).
  static constexpr byte maskedPing[] = {
    0x89, 0x82, 0x11, 0x22, 0x33, 0x44,
    byte('h' ^ 0x11), byte('i' ^ 0x22)
  };
  // Masked Text frame with payload "ok" (mask = 0x55, 0x66, 0x77, 0x88).
  static constexpr byte maskedText[] = {
    0x81, 0x82, 0x55, 0x66, 0x77, 0x88,
    byte('o' ^ 0x55), byte('k' ^ 0x66)
  };

  for (bool asymmetricForward: {false, true}) {
    KJ_CONTEXT(asymmetricForward);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto ingressService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    pipe.ends[1]->write(rawUpgrade.asBytes()).wait(waitScope);
    auto serverWs = wsPaf.promise.wait(waitScope);

    byte responseBuf[512] = {};
    size_t respLen = pipe.ends[1]->tryRead(responseBuf, 1, sizeof(responseBuf)).wait(waitScope);
    KJ_ASSERT(kj::str(kj::arrayPtr(reinterpret_cast<const char*>(responseBuf), respLen))
                  .startsWith("HTTP/1.1 101 "));

    // Optional origin pipe forwarded to serverWs via an explicit receive()/send() loop (NOT
    // one-way origin->pumpTo(*serverWs)).
    kj::Maybe<kj::Own<kj::WebSocket>> originSide;
    kj::Maybe<kj::Promise<void>> forwardTask;
    if (asymmetricForward) {
      auto originWsPipe = kj::newWebSocketPipe();
      originSide = kj::mv(originWsPipe.ends[0]);
      forwardTask = forwardWebSocketMessagesLoop(kj::mv(originWsPipe.ends[1]), *serverWs);
    }

    auto serverRecv = serverWs->receive();
    byte pongBuf[16] = {};
    auto readPong = pipe.ends[1]->tryRead(pongBuf, 4, sizeof(pongBuf));

    pipe.ends[1]->write(kj::arrayPtr(maskedPing, sizeof(maskedPing))).wait(waitScope);
    pipe.ends[1]->write(kj::arrayPtr(maskedText, sizeof(maskedText))).wait(waitScope);

    // Client receives real Pong(0x8a) with payload "hi", and server receives "ok".
    size_t pongLen = readPong.wait(waitScope);
    KJ_ASSERT(pongLen == 4);
    KJ_EXPECT(pongBuf[0] == 0x8a);  // FIN=1, opcode=PONG
    KJ_EXPECT(pongBuf[1] == 0x02);  // unmasked, len=2
    KJ_EXPECT(pongBuf[2] == byte('h'));
    KJ_EXPECT(pongBuf[3] == byte('i'));

    auto msg = serverRecv.wait(waitScope);
    KJ_ASSERT(msg.is<kj::String>());
    KJ_EXPECT(msg.get<kj::String>() == "ok");

    if (asymmetricForward) {
      // Also confirm origin -> client message still flows through the explicit loop.
      byte textBuf[16] = {};
      auto readText = pipe.ends[1]->tryRead(textBuf, 6, sizeof(textBuf));
      auto sendFromOrigin = KJ_ASSERT_NONNULL(originSide)->send("push"_kj);
      size_t textLen = readText.wait(waitScope);
      sendFromOrigin.wait(waitScope);
      KJ_ASSERT(textLen == 6);
      KJ_EXPECT(textBuf[0] == 0x81);
      KJ_EXPECT(textBuf[1] == 0x04);
      KJ_EXPECT(memcmp(textBuf + 2, "push", 4) == 0);
      forwardTask = kj::none;
      originSide = kj::none;
    }

    serverWs->abort();
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    pipe.ends[1] = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }
}

KJ_TEST("HTTP-over-Cap'n Proto Settings::enableRawWebSocket is orthogonal to LEVEL_2 and LEVEL_3 HTTP responses") {
  // Verifies that enabling raw WebSockets at LEVEL_2 does not activate LEVEL_3 inline/returned
  // HTTP responses, and disabling raw WebSockets at LEVEL_3 keeps LEVEL_3 HTTP responses active.
  class SmallHttpService final: public kj::HttpService {
  public:
    explicit SmallHttpService(const kj::HttpHeaderTable& table) : table(table) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&,
                              kj::AsyncInputStream&, Response& response) override {
      kj::HttpHeaders headers(table);
      auto out = response.send(200, "OK", headers, 5);
      return out->write("hello"_kj.asBytes()).attach(kj::mv(out));
    }
  private:
    const kj::HttpHeaderTable& table;
  };

  class ResponseFormRecorder final: public capnp::HttpService::ClientRequestContext::Server {
  public:
    ResponseFormRecorder(bool& sawStartResponse, bool& sawInlineBody,
                         ByteStreamFactory& streamFactory)
        : sawStartResponse(sawStartResponse), sawInlineBody(sawInlineBody),
          streamFactory(streamFactory) {}

    kj::Promise<void> startResponse(StartResponseContext context) override {
      sawStartResponse = true;
      auto resp = context.getParams().getResponse();
      sawInlineBody = resp.hasInlineBody();
      if (!sawInlineBody) {
        context.getResults().setBody(streamFactory.kjToCapnp(kj::heap<kj::NullStream>()));
      }
      return kj::READY_NOW;
    }

  private:
    bool& sawStartResponse;
    bool& sawInlineBody;
    ByteStreamFactory& streamFactory;
  };

  TestEntropySource entropy;
  for (auto level: {HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3}) {
    for (bool enableRaw: {false, true}) {
      KJ_CONTEXT(static_cast<uint>(level), enableRaw);
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);

      ByteStreamFactory sf1;
      ByteStreamFactory sf2;
      kj::HttpHeaderTable::Builder tableBuilder;
      HttpOverCapnpFactory::Settings settings;
      if (enableRaw) {
        settings.enableRawWebSocket = true;
        settings.entropySource = entropy;
      }
      HttpOverCapnpFactory serverFactory(sf1, tableBuilder, level, settings);
      auto table = tableBuilder.build();

      auto service = serverFactory.kjToCapnp(kj::heap<SmallHttpService>(*table));
      bool sawStartResponse = false;
      bool sawInlineBody = false;

      auto req = service.requestRequest();
      auto meta = req.initRequest();
      meta.setMethod(capnp::HttpMethod::GET);
      meta.setUrl("/small");
      meta.getBodySize().setFixed(0);
      meta.setMaxResponseForm(capnp::HttpRequest::RESPONSE_FORM_RETURNED);
      req.setContext(kj::heap<ResponseFormRecorder>(sawStartResponse, sawInlineBody, sf2));

      auto res = req.send().wait(waitScope);
      if (level == HttpOverCapnpFactory::LEVEL_3) {
        KJ_EXPECT(res.hasResponse());
        KJ_EXPECT(!sawStartResponse);
      } else {
        KJ_EXPECT(!res.hasResponse());
        KJ_EXPECT(sawStartResponse);
        KJ_EXPECT(!sawInlineBody);
      }
    }
  }
}


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket pass-through >32 MiB") {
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
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  auto table = tableBuilder.build();

  auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto originDonePaf = kj::newPromiseAndFulfiller<void>();
  WebSocketAccepter originService(
      *table, kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
  kj::HttpServer originServer(timer, *table, originService);
  auto originPipe = kj::newTwoWayPipe();
  auto originListenTask = originServer.listenHttp(kj::mv(originPipe.ends[0]));
  auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

  auto capnpService = serverFactory.kjToCapnp(
      kj::heap<WebSocketPassthroughService>(*originClient));
  auto ingressService = clientFactory.capnpToKj(kj::mv(capnpService));

  kj::HttpServer frontServer(timer, *table, *ingressService);
  auto frontPipe = kj::newTwoWayPipe();
  auto frontListenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
  auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);

  auto resp = frontClient->openWebSocket("/big", kj::HttpHeaders(*table)).wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto originWs = originWsPaf.promise.wait(waitScope);

  constexpr size_t BIG_SIZE = (32u << 20) + 1024;
  auto payload = kj::heapArray<byte>(BIG_SIZE);
  payload.asPtr().fill(byte(0x5a));
  payload[0] = byte(0x11);
  payload[BIG_SIZE / 2] = byte(0x77);
  payload[BIG_SIZE - 1] = byte(0x99);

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


#if KJ_HAS_ZLIB
KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket permessage-deflate pass-through") {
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
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    kj::HttpServerSettings manualServerSettings;
    manualServerSettings.webSocketCompressionMode = kj::HttpServerSettings::MANUAL_COMPRESSION;

    kj::HttpClientSettings manualClientSettings;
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

    auto compressible = kj::heapString(64 * 1024);
    compressible.asArray().fill('A');
    kj::StringPtr text(compressible);

    {
      auto sendTask = clientWs->send(text);
      auto msg = originWs->receive().wait(waitScope);
      sendTask.wait(waitScope);
      KJ_ASSERT(msg.is<kj::String>());
      KJ_EXPECT(msg.get<kj::String>() == text);
    }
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

#endif  // KJ_HAS_ZLIB

// Forwarding WebSocket for fallback-only and delegating wrapper-chain tests (zero hidden behavior).
// Matches production wrappers (e.g. MetricsWebSocket, DelayedCloseWebSocket) when `delegatePumps`
// is true, or forces message-level fallback when false.
class ForwardingWebSocket final: public kj::WebSocket {
public:
  explicit ForwardingWebSocket(kj::Own<kj::WebSocket> inner, bool delegatePumps = false)
      : inner(kj::mv(inner)), delegatePumps(delegatePumps) {}
  kj::Promise<void> send(kj::ArrayPtr<const byte> msg) override { return inner->send(msg); }
  kj::Promise<void> send(kj::ArrayPtr<const char> msg) override { return inner->send(msg); }
  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    return inner->close(code, reason);
  }
  void disconnect() override { inner->disconnect(); }
  void abort() override { inner->abort(); }
  kj::Promise<void> whenAborted() override { return inner->whenAborted(); }
  kj::Promise<Message> receive(size_t maxSize) override { return inner->receive(maxSize); }
  kj::Promise<void> pumpTo(kj::WebSocket& other) override {
    return delegatePumps ? inner->pumpTo(other) : kj::WebSocket::pumpTo(other);
  }
  kj::Maybe<kj::Promise<void>> tryPumpFrom(kj::WebSocket& other) override {
    if (delegatePumps) {
      return other.pumpTo(*inner);
    }
    return kj::none;
  }
  uint64_t sentByteCount() override { return inner->sentByteCount(); }
  uint64_t receivedByteCount() override { return inner->receivedByteCount(); }
  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    return inner->getPreferredExtensions(ctx);
  }
private:
  kj::Own<kj::WebSocket> inner;
  bool delegatePumps;
};

kj::Own<kj::WebSocket> makeDelegatingWebSocket(kj::Own<kj::WebSocket> inner) {
  return kj::heap<ForwardingWebSocket>(kj::mv(inner), /*delegatePumps=*/true);
}

// Wraps acceptWebSocket() on an HttpService using a caller-supplied wrapper function.
template <typename WrapFn>
class WebSocketWrappingService final: public kj::HttpService {
public:
  WebSocketWrappingService(kj::Own<kj::HttpService> inner, WrapFn wrapFn)
      : inner(kj::mv(inner)), wrapFn(kj::mv(wrapFn)) {}
  kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url,
                            const kj::HttpHeaders& headers, kj::AsyncInputStream& body,
                            Response& response) override {
    class WrappedResponse final: public Response {
    public:
      WrappedResponse(Response& inner, WrapFn& wrapFn) : inner(inner), wrapFn(wrapFn) {}
      kj::Own<kj::AsyncOutputStream> send(
          uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
          kj::Maybe<uint64_t> expectedBodySize) override {
        return inner.send(statusCode, statusText, headers, expectedBodySize);
      }
      kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
        return wrapFn(inner.acceptWebSocket(headers));
      }
    private:
      Response& inner;
      WrapFn& wrapFn;
    };
    auto wrapped = kj::heap<WrappedResponse>(response, wrapFn);
    auto& wrappedRef = *wrapped;
    return inner->request(method, url, headers, body, wrappedRef).attach(kj::mv(wrapped));
  }
private:
  kj::Own<kj::HttpService> inner;
  WrapFn wrapFn;
};

template <typename WrapFn>
kj::Own<kj::HttpService> wrapAcceptedWebSockets(kj::Own<kj::HttpService> inner, WrapFn wrapFn) {
  return kj::heap<WebSocketWrappingService<WrapFn>>(kj::mv(inner), kj::mv(wrapFn));
}

#if KJ_HAS_ZLIB
KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket fallback respects maxFallbackWebSocketMessageSize") {
  // With AUTOMATIC_COMPRESSION at ingress and no extension from the backend, both directions use
  // message-level fallback forwarding, which must honor `Settings::maxFallbackWebSocketMessageSize`
  // (default 32 MiB) in both directions.
  KJ_EXPECT(HttpOverCapnpFactory::Settings{}.maxFallbackWebSocketMessageSize ==
            kj::WebSocket::SUGGESTED_MAX_MESSAGE_SIZE);

  // Part 1: Explicit budget > 32 MiB allows > 32 MiB in BOTH download and upload directions on
  // a non-raw fallback WebSocket (verifying neither direction hits a hardcoded 32 MiB cap, while
  // avoiding redundant zlib work here since the delegating-wrapper test exercises > 32 MiB with
  // compression mismatch).
  {
    constexpr size_t BIG_SIZE = (32u << 20) + 1024;
    auto payload = kj::heapArray<byte>(BIG_SIZE);
    payload.asPtr().fill(byte(0x42));

    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true,
         .entropySource = entropy,
         .maxFallbackWebSocketMessageSize = BIG_SIZE + 65536});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto ingressService = wrapAcceptedWebSockets(
        clientFactory.capnpToKj(serverFactory.kjToCapnp(
            kj::heap<WebSocketAccepter>(
                *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)))),
        [](kj::Own<kj::WebSocket> ws) -> kj::Own<kj::WebSocket> {
          return kj::heap<ForwardingWebSocket>(kj::mv(ws));
        });

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/big-fallback", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    // Download (server -> client): >32 MiB.
    {
      auto sendTask = serverWs->send(payload);
      auto msg = clientWs->receive(BIG_SIZE + 65536).wait(waitScope);
      sendTask.wait(waitScope);
      KJ_ASSERT(msg.is<kj::Array<byte>>());
      KJ_EXPECT(msg.get<kj::Array<byte>>().size() == BIG_SIZE);
    }

    // Upload (client -> server): >32 MiB.
    {
      auto sendTask = clientWs->send(payload);
      auto msg = serverWs->receive(BIG_SIZE + 65536).wait(waitScope);
      sendTask.wait(waitScope);
      KJ_ASSERT(msg.is<kj::Array<byte>>());
      KJ_EXPECT(msg.get<kj::Array<byte>>().size() == BIG_SIZE);
    }

    auto sClose = serverWs->close(1000, "done"_kj);
    KJ_ASSERT(clientWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
    sClose.wait(waitScope);
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
    client = nullptr;
    listenTask.wait(waitScope);
  }

  // Part 2: Budget caps inflated download from a compressed hop (preventing a small compressed
  // write from forcing unbounded buffering in the hop client). Uses a 64 KiB budget with a 128 KiB
  // compressible payload so this stays fast under sanitizers.
  {
    constexpr size_t LIMIT = 64 * 1024;
    auto overLimitPayload = kj::heapArray<byte>(LIMIT * 2);
    overLimitPayload.asPtr().fill(byte(0x42));

    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true,
         .entropySource = entropy,
         .maxFallbackWebSocketMessageSize = LIMIT});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto ingressService = clientFactory.capnpToKj(serverFactory.kjToCapnp(
        kj::heap<CustomExtWebSocketAccepter>(
            *table, extHeaderId, kj::StringPtr("permessage-deflate"_kj),
            kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))));

    // Front server has compression disabled while the hop negotiates permessage-deflate, forcing
    // the fallback down loop.
    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    clientSettings.webSocketCompressionMode = kj::HttpClientSettings::MANUAL_COMPRESSION;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    kj::HttpHeaders reqHeaders(*table);
    reqHeaders.setPtr(extHeaderId, "permessage-deflate"_kj);
    auto resp = client->openWebSocket("/deflate-bomb", reqHeaders).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto sendTask = serverWs->send(overLimitPayload);
    // The hop's rpcWs->receive(LIMIT) rejects the inflated 128 KiB message with Close(1009) back
    // to serverWs and disconnects clientWs instead of buffering past the budget.
    auto serverRecv = serverWs->receive().wait(waitScope);
    KJ_ASSERT(serverRecv.is<kj::WebSocket::Close>());
    KJ_EXPECT(serverRecv.get<kj::WebSocket::Close>().code == 1009);
    sendTask.catch_([](kj::Exception&&) {}).wait(waitScope);
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive(LIMIT * 4).wait(waitScope));

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
    client = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Part 3: Budget also caps upload in the fallback up loop with Close(1009).
  {
    constexpr size_t LIMIT = 64 * 1024;
    auto overLimitPayload = kj::heapArray<byte>(LIMIT * 2);
    overLimitPayload.asPtr().fill(byte(0x42));

    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true,
         .entropySource = entropy,
         .maxFallbackWebSocketMessageSize = LIMIT});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto ingressService = clientFactory.capnpToKj(serverFactory.kjToCapnp(
        kj::heap<CustomExtWebSocketAccepter>(
            *table, extHeaderId, kj::none, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))));

    kj::HttpServerSettings serverSettings;
    serverSettings.webSocketCompressionMode = kj::HttpServerSettings::AUTOMATIC_COMPRESSION;
    kj::HttpServer server(timer, *table, *ingressService, serverSettings);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    clientSettings.webSocketCompressionMode = kj::HttpClientSettings::AUTOMATIC_COMPRESSION;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/upload-cap", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
    auto sendTask = clientWs->send(overLimitPayload);
    auto closeMsg = clientWs->receive().wait(waitScope);
    KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1009);
    sendTask.catch_([](kj::Exception&&) {}).wait(waitScope);
    KJ_EXPECT_THROW(DISCONNECTED, serverWs->receive(LIMIT * 4).wait(waitScope));

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
    client = nullptr;
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }
}


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket fallback budget applies through delegating wrapper chains") {
  auto wrapTwoLayers = [](kj::Own<kj::WebSocket> ws) -> kj::Own<kj::WebSocket> {
    return makeDelegatingWebSocket(makeDelegatingWebSocket(kj::mv(ws)));
  };

  // Part 1: Budget > 32 MiB allows > 32 MiB in BOTH download and upload directions through the
  // 2-layer wrapper chain under compression mismatch (each direction on a fresh connection).
  {
    constexpr size_t BIG_SIZE = (32u << 20) + 1024;
    auto payload = kj::heapArray<byte>(BIG_SIZE);
    payload.asPtr().fill(byte(0x42));

    for (bool testUpload: {false, true}) {
      KJ_CONTEXT(testUpload);
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);
      kj::TimerImpl timer(kj::origin<kj::TimePoint>());
      TestEntropySource entropy;

      ByteStreamFactory clientStreamFactory;
      ByteStreamFactory serverStreamFactory;
      kj::HttpHeaderTable::Builder tableBuilder;
      auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
      HttpOverCapnpFactory clientFactory(
          clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
          {.enableRawWebSocket = true,
           .entropySource = entropy,
           .maxFallbackWebSocketMessageSize = BIG_SIZE + 65536});
      HttpOverCapnpFactory serverFactory(
          serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
          {.enableRawWebSocket = true, .entropySource = entropy});
      auto table = tableBuilder.build();

      auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
      auto donePaf = kj::newPromiseAndFulfiller<void>();
      auto ingressService = wrapAcceptedWebSockets(
          clientFactory.capnpToKj(serverFactory.kjToCapnp(
              kj::heap<CustomExtWebSocketAccepter>(
                  *table, extHeaderId, kj::none,
                  kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)))),
          wrapTwoLayers);

      kj::HttpServerSettings serverSettings;
      serverSettings.webSocketCompressionMode = kj::HttpServerSettings::AUTOMATIC_COMPRESSION;
      kj::HttpServer server(timer, *table, *ingressService, serverSettings);
      auto pipe = kj::newTwoWayPipe();
      auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

      kj::HttpClientSettings clientSettings;
      clientSettings.entropySource = entropy;
      clientSettings.webSocketCompressionMode = kj::HttpClientSettings::AUTOMATIC_COMPRESSION;
      auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

      auto resp = client->openWebSocket("/wrapped-big", kj::HttpHeaders(*table)).wait(waitScope);
      KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
      auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
      auto serverWs = wsPaf.promise.wait(waitScope);

      if (testUpload) {
        auto sendTask = clientWs->send(payload);
        auto msg = serverWs->receive(BIG_SIZE + 65536).wait(waitScope);
        sendTask.wait(waitScope);
        KJ_ASSERT(msg.is<kj::Array<byte>>());
        KJ_EXPECT(msg.get<kj::Array<byte>>().size() == BIG_SIZE);
      } else {
        auto sendTask = serverWs->send(payload);
        auto msg = clientWs->receive(BIG_SIZE + 65536).wait(waitScope);
        sendTask.wait(waitScope);
        KJ_ASSERT(msg.is<kj::Array<byte>>());
        KJ_EXPECT(msg.get<kj::Array<byte>>().size() == BIG_SIZE);
      }

      auto sClose = serverWs->close(1000, "done"_kj);
      KJ_ASSERT(clientWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
      sClose.wait(waitScope);
      serverWs = nullptr;
      donePaf.fulfiller->fulfill();
      clientWs = nullptr;
      client = nullptr;
      listenTask.wait(waitScope);
    }
  }


  // Part 2: Tight 64 KiB budget rejects 128 KiB with Close(1009) in BOTH upload and download
  // directions through the 2-layer wrapper chain when compression mismatches (observing 1009 at
  // the sending peer with the receiver's cap > 128 KiB), yet matched compression takes raw
  // pass-through and passes 128 KiB cleanly in both directions.
  {
    constexpr size_t LIMIT = 64 * 1024;
    auto bigPayload = kj::heapArray<byte>(LIMIT * 2);
    bigPayload.asPtr().fill(byte(0x42));

    enum class Mode { MISMATCH_UPLOAD, MISMATCH_DOWNLOAD, MATCHED };
    for (auto mode: {Mode::MISMATCH_UPLOAD, Mode::MISMATCH_DOWNLOAD, Mode::MATCHED}) {
      bool matchedCompression = (mode == Mode::MATCHED);
      KJ_CONTEXT(static_cast<int>(mode));
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);
      kj::TimerImpl timer(kj::origin<kj::TimePoint>());
      TestEntropySource entropy;

      ByteStreamFactory clientStreamFactory;
      ByteStreamFactory serverStreamFactory;
      kj::HttpHeaderTable::Builder tableBuilder;
      auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
      HttpOverCapnpFactory clientFactory(
          clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
          {.enableRawWebSocket = true,
           .entropySource = entropy,
           .maxFallbackWebSocketMessageSize = LIMIT});
      HttpOverCapnpFactory serverFactory(
          serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
          {.enableRawWebSocket = true, .entropySource = entropy});
      auto table = tableBuilder.build();

      auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
      auto donePaf = kj::newPromiseAndFulfiller<void>();
      kj::Maybe<kj::StringPtr> backendExt = matchedCompression
          ? kj::Maybe<kj::StringPtr>(kj::StringPtr("permessage-deflate"_kj))
          : kj::Maybe<kj::StringPtr>(kj::none);
      auto ingressService = wrapAcceptedWebSockets(
          clientFactory.capnpToKj(serverFactory.kjToCapnp(
              kj::heap<CustomExtWebSocketAccepter>(
                  *table, extHeaderId, backendExt,
                  kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)))),
          wrapTwoLayers);

      kj::HttpServerSettings serverSettings;
      serverSettings.webSocketCompressionMode = matchedCompression
          ? kj::HttpServerSettings::MANUAL_COMPRESSION
          : kj::HttpServerSettings::AUTOMATIC_COMPRESSION;
      kj::HttpServer server(timer, *table, *ingressService, serverSettings);
      auto pipe = kj::newTwoWayPipe();
      auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

      kj::HttpClientSettings clientSettings;
      clientSettings.entropySource = entropy;
      clientSettings.webSocketCompressionMode = matchedCompression
          ? kj::HttpClientSettings::MANUAL_COMPRESSION
          : kj::HttpClientSettings::AUTOMATIC_COMPRESSION;
      auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

      kj::HttpHeaders reqHeaders(*table);
      if (matchedCompression) {
        reqHeaders.setPtr(extHeaderId, "permessage-deflate"_kj);
      }
      auto resp = client->openWebSocket("/wrapped-cap", reqHeaders).wait(waitScope);
      KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
      auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
      auto serverWs = wsPaf.promise.wait(waitScope);

      if (mode == Mode::MATCHED) {
        auto sendUp = clientWs->send(bigPayload);
        auto recvUp = serverWs->receive(LIMIT * 4).wait(waitScope);
        sendUp.wait(waitScope);
        KJ_ASSERT(recvUp.is<kj::Array<byte>>());
        KJ_EXPECT(recvUp.get<kj::Array<byte>>().size() == bigPayload.size());

        auto sendDown = serverWs->send(bigPayload);
        auto recvDown = clientWs->receive(LIMIT * 4).wait(waitScope);
        sendDown.wait(waitScope);
        KJ_ASSERT(recvDown.is<kj::Array<byte>>());
        KJ_EXPECT(recvDown.get<kj::Array<byte>>().size() == bigPayload.size());

        auto sClose = serverWs->close(1000, "done"_kj);
        KJ_ASSERT(clientWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
        sClose.wait(waitScope);
        serverWs = nullptr;
        donePaf.fulfiller->fulfill();
        clientWs = nullptr;
        client = nullptr;
        listenTask.wait(waitScope);
      } else if (mode == Mode::MISMATCH_UPLOAD) {
        KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
        auto sendUp = clientWs->send(bigPayload);
        auto closeMsg = clientWs->receive().wait(waitScope);
        KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
        KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1009);
        sendUp.catch_([](kj::Exception&&) {}).wait(waitScope);
        KJ_EXPECT_THROW(DISCONNECTED, serverWs->receive(LIMIT * 4).wait(waitScope));

        serverWs = nullptr;
        donePaf.fulfiller->fulfill();
        clientWs = nullptr;
        client = nullptr;
        listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
      } else {
        // MISMATCH_DOWNLOAD: client endpoint receive limit (LIMIT * 4) exceeds the 128 KiB payload
        // so the test cannot pass by tripping clientWs's own cap; the sending backend must observe
        // Close(1009) from the 64 KiB fallback pump cap.
        auto sendDown = serverWs->send(bigPayload);
        auto closeMsg = serverWs->receive().wait(waitScope);
        KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
        KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1009);
        sendDown.catch_([](kj::Exception&&) {}).wait(waitScope);
        KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive(LIMIT * 4).wait(waitScope));

        serverWs = nullptr;
        donePaf.fulfiller->fulfill();
        clientWs = nullptr;
        client = nullptr;
        listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
      }
    }
  }
}
#endif  // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload close after server releases down") {
  // Regression test for UAF when closeRawWebSocketForOverload() cancels `down` and the server
  // releases `down` before ClientRequestContextImpl is destroyed.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  TestEntropySource entropy;

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  auto extHeaderId = tableBuilder.add("Sec-WebSocket-Extensions"_kj);
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  auto table = tableBuilder.build();

  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto ingressService = clientFactory.capnpToKj(serverFactory.kjToCapnp(
      kj::heap<CustomExtWebSocketAccepter>(
          *table, extHeaderId, kj::StringPtr("permessage-deflate"_kj),
          kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))));

  // Front server does not compress and the hop does, forcing the fallback message loop.
  kj::HttpServer server(timer, *table, *ingressService);
  auto pipe = kj::newTwoWayPipe();
  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
  kj::HttpClientSettings clientSettings;
  clientSettings.entropySource = entropy;
  clientSettings.webSocketCompressionMode = kj::HttpClientSettings::MANUAL_COMPRESSION;
  auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

  kj::HttpHeaders reqHeaders(*table);
  reqHeaders.setPtr(extHeaderId, "permessage-deflate"_kj);
  auto resp = client->openWebSocket("/ws", reqHeaders).wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto serverWs = wsPaf.promise.wait(waitScope);

  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
  donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
  waitScope.poll();

  // Server releases `down` while the client has not yet finished reading the 1013 Close frame.
  serverWs = nullptr;
  waitScope.poll();

  auto message = clientWs->receive().wait(waitScope);
  KJ_ASSERT(message.is<kj::WebSocket::Close>());
  KJ_EXPECT(message.get<kj::WebSocket::Close>().code == 1013);

  clientWs = nullptr;
  client = nullptr;
  listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}
#endif  // KJ_HAS_ZLIB

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer (idle)") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto& ingress = hop.wrapDirect(kj::heap<WebSocketAccepter>(
      *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto serverWs = wsPaf.promise.wait(waitScope);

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

  clientWs = nullptr;
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer (already closed)") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto& ingress = hop.wrapDirect(kj::heap<WebSocketAccepter>(
      *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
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
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

class MidFrameOverloadServer final: public capnp::HttpService::Server {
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


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer (mid-frame)") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wrotePartialPaf = kj::newPromiseAndFulfiller<void>();
  auto triggerOverloadPaf = kj::newPromiseAndFulfiller<void>();
  capnp::HttpService::Client capnpService = kj::heap<MidFrameOverloadServer>(
      hop.serverStreamFactory,
      kj::mv(wrotePartialPaf.fulfiller),
      kj::mv(triggerOverloadPaf.promise));
  auto ingress = hop.clientFactory.capnpToKj(kj::mv(capnpService));
  HttpServerFront front(*hop.table, *ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  auto recvTask = clientWs->receive();
  wrotePartialPaf.promise.wait(waitScope);
  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
  triggerOverloadPaf.fulfiller->fulfill();
  KJ_EXPECT_THROW(DISCONNECTED, recvTask.wait(waitScope));

  clientWs = nullptr;
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket mid-frame overload cancel before server drops down") {
  // End-to-end regression test for RawWebSocketDownStream::cancel() clearing the owner's
  // stream reference: partial frame written -> overload cancellation calls cancel() ->
  // server drops `down` (destroying RawWebSocketDownStream) -> client context finishes and
  // destroys RawWebSocketSession without calling cancel() on the freed stream.
  class HeldDownMidFrameServer final: public capnp::HttpService::Server {
  public:
    HeldDownMidFrameServer(
        ByteStreamFactory& streamFactory,
        kj::Own<kj::PromiseFulfiller<void>> wrotePartialFulfiller,
        kj::Promise<void> triggerOverload,
        kj::Maybe<kj::Own<kj::AsyncOutputStream>>& heldDown,
        kj::Maybe<capnp::HttpService::ClientRequestContext::Client>& heldCtx)
        : streamFactory(streamFactory),
          wrotePartialFulfiller(kj::mv(wrotePartialFulfiller)),
          triggerOverload(kj::mv(triggerOverload)),
          heldDown(heldDown),
          heldCtx(heldCtx) {}

    kj::Promise<void> request(RequestContext context) override {
      auto ctx = context.getParams().getContext();
      heldCtx = ctx;
      auto upPipe = kj::newOneWayPipe();
      auto req = ctx.startRawWebSocketRequest();
      req.setUp(streamFactory.kjToCapnp(kj::mv(upPipe.out)));
      auto pipeline = req.send();
      auto down = streamFactory.capnpToKjExplicitEnd(pipeline.getDown());

      static constexpr byte partialFrame[] = { 0x81, 0x0a, 'a', 'b', 'c' };
      auto writePromise = down->write(kj::arrayPtr(partialFrame, sizeof(partialFrame)));
      return writePromise.then([this, down = kj::mv(down), upIn = kj::mv(upPipe.in)]() mutable {
        heldDown = kj::mv(down);
        wrotePartialFulfiller->fulfill();
        return kj::mv(triggerOverload).then([upIn = kj::mv(upIn)]() -> kj::Promise<void> {
          return KJ_EXCEPTION(OVERLOADED, "mid-frame overload");
        });
      });
    }

  private:
    ByteStreamFactory& streamFactory;
    kj::Own<kj::PromiseFulfiller<void>> wrotePartialFulfiller;
    kj::Promise<void> triggerOverload;
    kj::Maybe<kj::Own<kj::AsyncOutputStream>>& heldDown;
    kj::Maybe<capnp::HttpService::ClientRequestContext::Client>& heldCtx;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wrotePartialPaf = kj::newPromiseAndFulfiller<void>();
  auto triggerOverloadPaf = kj::newPromiseAndFulfiller<void>();
  kj::Maybe<kj::Own<kj::AsyncOutputStream>> heldDown;
  kj::Maybe<capnp::HttpService::ClientRequestContext::Client> heldCtx;
  auto& ingress = hop.wrapCapnpOverRpc(kj::heap<HeldDownMidFrameServer>(
      hop.serverStreamFactory,
      kj::mv(wrotePartialPaf.fulfiller),
      kj::mv(triggerOverloadPaf.promise),
      heldDown,
      heldCtx));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  auto recvTask = clientWs->receive();
  wrotePartialPaf.promise.wait(waitScope);

  // Reject request() with OVERLOADED while server still holds `down` and `ctx`; client runs
  // closeForOverload() -> rawDown.cancel().
  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
  triggerOverloadPaf.fulfiller->fulfill();
  KJ_EXPECT_THROW(DISCONNECTED, recvTask.wait(waitScope));
  waitScope.poll();

  // Server drops `down` first (destroying RawWebSocketDownStream), then drops `ctx` (destroying
  // ClientRequestContextImpl / RawWebSocketSession).
  heldDown = kj::none;
  waitScope.poll();
  heldCtx = kj::none;
  waitScope.poll();

  clientWs = nullptr;
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer (server releases socket before overload)") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto& ingress = hop.wrapOverRpc(kj::heap<WebSocketAccepter>(
      *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto serverWs = wsPaf.promise.wait(waitScope);

  auto recvTask = clientWs->receive();
  serverWs = nullptr;
  // Allow the release of `down` to propagate before request() rejects with OVERLOADED.
  waitScope.poll();
  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
  donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
  KJ_EXPECT_THROW(DISCONNECTED, recvTask.wait(waitScope));

  clientWs = nullptr;
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket overload 1013 over HttpServer (same-turn release and overload after send)") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                  {.enableRawWebSocket = true, .entropySource = entropy},
                  {.enableRawWebSocket = true, .entropySource = entropy});
  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto& ingress = hop.wrapOverRpc(kj::heap<WebSocketAccepter>(
      *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));
  HttpServerFront front(*hop.table, ingress, entropy);

  auto resp = front.openWebSocket("/ws", kj::HttpHeaders(*hop.table), waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
  auto serverWs = wsPaf.promise.wait(waitScope);

  auto sendTask = serverWs->send("last"_kj);
  auto msg = clientWs->receive().wait(waitScope);
  sendTask.wait(waitScope);
  KJ_ASSERT(msg.is<kj::String>());

  auto recvTask = clientWs->receive();
  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");
  serverWs = nullptr;
  donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));
  KJ_TRY {
    auto closeMsg = recvTask.wait(waitScope);
    KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());
    KJ_EXPECT(closeMsg.get<kj::WebSocket::Close>().code == 1013);
  } KJ_CATCH(e) {
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
  }

  clientWs = nullptr;
  front.client = nullptr;
  front.listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto mixed-hop overload after server half-close preserves OVERLOADED") {
  // Regression test for a legacy message-RPC hop in front of a raw WebSocket hop where the middle
  // service forwards `Response` straight on (both bare and through a DelegatingWebSocket wrapper):
  // 1) When the backend half-closes `down` and then rejects with OVERLOADED, the legacy
  //    KjToCapnpWebSocketAdapter must release `downSocket` despite an active whenAborted() watcher
  //    (even when wrapped), and closeForOverload() must preserve OVERLOADED.
  // 2) On a raw WebSocket hop after server half-close, a later real client abort must still
  //    resolve serverWs->whenAborted().
  class CapturingResponse final: public kj::HttpService::Response {
  public:
    explicit CapturingResponse(kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller)
        : fulfiller(kj::mv(fulfiller)) {}
    kj::Own<kj::AsyncOutputStream> send(
        uint, kj::StringPtr, const kj::HttpHeaders&, kj::Maybe<uint64_t>) override {
      KJ_FAIL_ASSERT("expected WebSocket");
    }
    kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders&) override {
      auto pipe = kj::newWebSocketPipe();
      fulfiller->fulfill(kj::mv(pipe.ends[0]));
      return kj::mv(pipe.ends[1]);
    }
  private:
    kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller;
  };

  for (bool wrapMidSocket: {false, true}) {
    KJ_CONTEXT(wrapMidSocket);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    TestEntropySource entropy;

    ByteStreamFactory sfFront;
    ByteStreamFactory sfMid;
    ByteStreamFactory sfBack;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory frontFactory(sfFront, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
    HttpOverCapnpFactory midServerFactory(sfMid, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
    HttpOverCapnpFactory midClientFactory(
        sfMid, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory backFactory(
        sfBack, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto backCapnp = backFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
        *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));

    auto midForwarding = midClientFactory.capnpToKj(kj::mv(backCapnp));
    if (wrapMidSocket) {
      midForwarding = wrapAcceptedWebSockets(
          kj::mv(midForwarding),
          [](kj::Own<kj::WebSocket> ws) -> kj::Own<kj::WebSocket> {
            return makeDelegatingWebSocket(kj::mv(ws));
          });
    }
    auto midCapnp = midServerFactory.kjToCapnp(kj::mv(midForwarding));
    auto frontService = frontFactory.capnpToKj(kj::mv(midCapnp));

    auto clientWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    CapturingResponse response(kj::mv(clientWsPaf.fulfiller));
    kj::NullStream emptyBody;
    kj::HttpHeaders reqHeaders(*table);
    auto requestTask = frontService->request(
        kj::HttpMethod::GET, "/mixed-overload", reqHeaders, emptyBody, response);

    auto clientWs = clientWsPaf.promise.wait(waitScope);
    auto serverWs = wsPaf.promise.wait(waitScope);

    // Server half-closes `down` without a Close frame, then rejects with OVERLOADED.
    serverWs->disconnect();
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    donePaf.fulfiller->reject(KJ_EXCEPTION(OVERLOADED, "backend overloaded"));

    KJ_EXPECT_THROW(OVERLOADED, requestTask.wait(waitScope));
    serverWs = nullptr;
    clientWs = nullptr;
  }

  // Control: on a wrapped raw WebSocket hop after server half-close, a later real client abort
  // still resolves serverWs->whenAborted().
  {
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    TestEntropySource entropy;

    TwoPartyHop hop(HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_3,
                    {.enableRawWebSocket = true, .entropySource = entropy},
                    {.enableRawWebSocket = true, .entropySource = entropy});
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto ingress = wrapAcceptedWebSockets(
        hop.clientFactory.capnpToKj(hop.serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *hop.table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)))),
        [](kj::Own<kj::WebSocket> ws) -> kj::Own<kj::WebSocket> {
          return makeDelegatingWebSocket(kj::mv(ws));
        });
    auto clientWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    CapturingResponse response(kj::mv(clientWsPaf.fulfiller));
    kj::NullStream emptyBody;
    kj::HttpHeaders reqHeaders(*hop.table);
    auto requestTask = ingress->request(
        kj::HttpMethod::GET, "/wrapped-abort", reqHeaders, emptyBody, response);

    auto clientWs = clientWsPaf.promise.wait(waitScope);
    auto serverWs = wsPaf.promise.wait(waitScope);
    auto serverAborted = serverWs->whenAborted();

    serverWs->disconnect();
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    KJ_EXPECT(!serverAborted.poll(waitScope));

    clientWs->abort();
    serverAborted.wait(waitScope);

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
    requestTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }
}

class TrackingPassthroughService final: public kj::HttpService {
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
    KJ_DEFER(if (!returnedCleanly && upstreamWs.get() != nullptr) {
      kj::runCatchingExceptions([&]() { upstreamWs->abort(); });
    });
    auto downstreamWs = response.acceptWebSocket(*upstreamResp.headers);

    auto up = downstreamWs->pumpTo(*upstreamWs);
    auto down = upstreamWs->pumpTo(*downstreamWs);
    co_await kj::joinPromisesFailFast(kj::arr(kj::mv(up), kj::mv(down)));
    downstreamWs = nullptr;
    upstreamWs = nullptr;
    returnedCleanly = true;
  }

private:
  kj::HttpClient& upstream;
  bool& returnedCleanly;
};


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket propagates client request cancellation over RPC") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  auto headerTable = tableBuilder.build();

  auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  auto donePaf = kj::newPromiseAndFulfiller<void>();
  auto rpcPipe = kj::newTwoWayPipe();
  capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
      serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
          *headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
      rpc::twoparty::Side::SERVER);
  capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
  auto frontService = clientFactory.capnpToKj(
      rpcClient.bootstrap().castAs<capnp::HttpService>());

  class PipeWebSocketResponse final: public kj::HttpService::Response {
  public:
    PipeWebSocketResponse(kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller)
        : fulfiller(kj::mv(fulfiller)) {}
    kj::Own<kj::AsyncOutputStream> send(
        uint, kj::StringPtr, const kj::HttpHeaders&, kj::Maybe<uint64_t>) override {
      KJ_FAIL_ASSERT("expected WebSocket");
    }
    kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders&) override {
      auto pipe = kj::newWebSocketPipe();
      fulfiller->fulfill(kj::mv(pipe.ends[0]));
      return kj::mv(pipe.ends[1]);
    }
  private:
    kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> fulfiller;
  };

  auto clientWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
  PipeWebSocketResponse response(kj::mv(clientWsPaf.fulfiller));
  kj::NullStream emptyBody;
  kj::HttpHeaders reqHeaders(*headerTable);
  auto requestTask = frontService->request(
      kj::HttpMethod::GET, "/ws", reqHeaders, emptyBody, response);

  auto clientWs = clientWsPaf.promise.wait(waitScope);
  auto serverWs = wsPaf.promise.wait(waitScope);
  auto serverAborted = serverWs->whenAborted();
  KJ_EXPECT(!serverAborted.poll(waitScope));

  requestTask = kj::READY_NOW;
  serverAborted.wait(waitScope);

  clientWs = nullptr;
  serverWs = nullptr;
  donePaf.fulfiller->fulfill();
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket abort during in-flight I/O is safe") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  TestEntropySource entropy;

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  auto headerTable = tableBuilder.build();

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

  auto serverRecv = serverWs->receive();
  auto serverSend = serverWs->send("in-flight message"_kj);
  KJ_EXPECT(!serverRecv.poll(waitScope));
  KJ_EXPECT(!serverSend.poll(waitScope));

  serverWs->abort();
  KJ_EXPECT_THROW(DISCONNECTED, serverRecv.wait(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, serverSend.wait(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));

  serverWs = nullptr;
  clientWs = nullptr;
  donePaf.fulfiller->fulfill();
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket Close followed by truncated frame is not clean") {
  class TruncatedAfterCloseServer final: public capnp::HttpService::Server {
  public:
    TruncatedAfterCloseServer(ByteStreamFactory& streamFactory,
                              kj::Own<kj::PromiseFulfiller<void>> writtenFulfiller,
                              kj::Promise<void> finishPromise)
        : streamFactory(streamFactory),
          writtenFulfiller(kj::mv(writtenFulfiller)),
          finishPromise(kj::mv(finishPromise)) {}

    kj::Promise<void> request(RequestContext context) override {
      auto ctx = context.getParams().getContext();
      auto upPipe = kj::newOneWayPipe();
      auto req = ctx.startRawWebSocketRequest();
      req.setUp(streamFactory.kjToCapnp(kj::mv(upPipe.out)));
      auto pipeline = req.send();
      auto down = streamFactory.capnpToKjExplicitEnd(pipeline.getDown());

      static constexpr byte closeFrame[] = { 0x88, 0x00 };
      static constexpr byte partialFrame[] = { 0x81, 0x0a, 'h', 'i' };
      co_await down->write(kj::arrayPtr(closeFrame, sizeof(closeFrame)));
      co_await down->write(kj::arrayPtr(partialFrame, sizeof(partialFrame)));
      writtenFulfiller->fulfill();
      co_await finishPromise;
    }

  private:
    ByteStreamFactory& streamFactory;
    kj::Own<kj::PromiseFulfiller<void>> writtenFulfiller;
    kj::Promise<void> finishPromise;
  };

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
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
      {.enableRawWebSocket = true, .entropySource = entropy});
  auto table = tableBuilder.build();

  auto writtenPaf = kj::newPromiseAndFulfiller<void>();
  auto finishPaf = kj::newPromiseAndFulfiller<void>();
  auto ingressService = clientFactory.capnpToKj(kj::heap<TruncatedAfterCloseServer>(
      serverStreamFactory, kj::mv(writtenPaf.fulfiller), kj::mv(finishPaf.promise)));

  kj::HttpServer server(timer, *table, *ingressService);
  auto pipe = kj::newTwoWayPipe();
  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
  auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

  auto resp = client->openWebSocket("/truncated-after-close", kj::HttpHeaders(*table))
      .wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  auto closeMsg = clientWs->receive().wait(waitScope);
  KJ_ASSERT(closeMsg.is<kj::WebSocket::Close>());

  auto recvAfterClose = clientWs->receive();
  writtenPaf.promise.wait(waitScope);
  auto clientAborted = clientWs->whenAborted();
  finishPaf.fulfiller->fulfill();
  KJ_EXPECT_THROW(DISCONNECTED, recvAfterClose.wait(waitScope));
  clientAborted.wait(waitScope);

  clientWs = nullptr;
  client = nullptr;
  listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket server disconnect preserves reverse direction and whenAborted") {
  // Over TwoPartyClient RPC:
  // 1) Calling serverWs->disconnect() without a Close frame does not settle serverWs->whenAborted()
  //    while the client is still connected.
  // 2) Client observes DISCONNECTED on receive, yet can still send messages to the server.
  // 3) A real client abort still resolves serverWs->whenAborted() (both standalone over HttpServer
  //    and after serverWs->disconnect() over a WebSocketPipe client).
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  TestEntropySource entropy;

  // Part 1: Over HttpServer, serverWs->disconnect() leaves whenAborted() pending and keeps
  // client -> server open.
  {
    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto ingressService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/half-close", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto abortWatch = serverWs->whenAborted();
    KJ_EXPECT(!abortWatch.poll(waitScope));

    serverWs->disconnect();
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    KJ_EXPECT(!abortWatch.poll(waitScope));

    auto sendLate = clientWs->send("late"_kj);
    auto lateMsg = serverWs->receive().wait(waitScope);
    sendLate.wait(waitScope);
    KJ_ASSERT(lateMsg.is<kj::String>());
    KJ_EXPECT(lateMsg.get<kj::String>() == "late");
    KJ_EXPECT(!abortWatch.poll(waitScope));

    clientWs->disconnect();
    KJ_EXPECT_THROW(DISCONNECTED, serverWs->receive().wait(waitScope));
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    clientWs = nullptr;
    client = nullptr;
    listenTask.wait(waitScope);
  }

  // Part 2: Over HttpServer, a real client abort notifies serverWs->whenAborted().
  {
    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto ingressService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));
    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/real-abort", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto abortWatch = serverWs->whenAborted();
    KJ_EXPECT(!abortWatch.poll(waitScope));

    clientWs->abort();
    clientWs = nullptr;
    client = nullptr;
    abortWatch.wait(waitScope);

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Part 3: Over WebSocketPipe client, serverWs->disconnect() leaves whenAborted() pending AND
  // a subsequent clientWs->abort() still resolves that exact same whenAborted() watcher.
  {
    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto ingressService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());
    auto client = kj::newHttpClient(*ingressService);

    auto resp = client->openWebSocket("/pipe-half-close", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    auto abortWatch = serverWs->whenAborted();
    KJ_EXPECT(!abortWatch.poll(waitScope));

    serverWs->disconnect();
    KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));
    KJ_EXPECT(!abortWatch.poll(waitScope));

    auto sendLate = clientWs->send("late-pipe"_kj);
    auto lateMsg = serverWs->receive().wait(waitScope);
    sendLate.wait(waitScope);
    KJ_ASSERT(lateMsg.is<kj::String>());
    KJ_EXPECT(lateMsg.get<kj::String>() == "late-pipe");
    KJ_EXPECT(!abortWatch.poll(waitScope));

    clientWs->abort();
    abortWatch.wait(waitScope);

    clientWs = nullptr;
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
  }
}


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket pass-through waits for client EOF and distinguishes abort") {
  // Single two-party RPC pass-through hop:
  // 1) CLEAN_EOF: after final payloads and both Close frames, holding the client write half open
  //    keeps the proxy waiting cleanly (no error), and calling clientWs->disconnect() completes
  //    frontListen and the proxy handler cleanly.
  // 2) CLIENT_ABORT: a real client abort while the session is open propagates DISCONNECTED to the
  //    origin and does not report clean proxy completion.
  // 3) ORIGIN_ABORT: an origin abort propagates DISCONNECTED to the client and does not report
  //    clean proxy completion.
  enum class Mode { CLEAN_EOF, CLIENT_ABORT, ORIGIN_ABORT };
  for (auto mode: {Mode::CLEAN_EOF, Mode::CLIENT_ABORT, Mode::ORIGIN_ABORT}) {
    KJ_CONTEXT(static_cast<int>(mode));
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
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    kj::Maybe<kj::Own<kj::WebSocket>> originWs;
    bool originHandlerExited = false;
    auto originReadyPaf = kj::newPromiseAndFulfiller<void>();
    auto originDonePaf = kj::newPromiseAndFulfiller<void>();
    class ScopedOriginService final: public kj::HttpService {
    public:
      ScopedOriginService(const kj::HttpHeaderTable& table,
                          kj::Maybe<kj::Own<kj::WebSocket>>& wsOut,
                          bool& exited,
                          kj::Own<kj::PromiseFulfiller<void>> readyFulfiller,
                          kj::Promise<void> donePromise)
          : table(table), wsOut(wsOut), exited(exited),
            readyFulfiller(kj::mv(readyFulfiller)), donePromise(kj::mv(donePromise)) {}
      kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&,
                                kj::AsyncInputStream&, Response& response) override {
        // Ensure `wsOut` is always destroyed before `request()` unwinds (including on HttpServer
        // write-disconnect cancellation) so HttpServer's Connection never outlives the WebSocket.
        wsOut = response.acceptWebSocket(kj::HttpHeaders(table));
        KJ_DEFER({
          wsOut = kj::none;
          exited = true;
        });
        readyFulfiller->fulfill();
        co_await donePromise;
      }
    private:
      const kj::HttpHeaderTable& table;
      kj::Maybe<kj::Own<kj::WebSocket>>& wsOut;
      bool& exited;
      kj::Own<kj::PromiseFulfiller<void>> readyFulfiller;
      kj::Promise<void> donePromise;
    };

    ScopedOriginService originService(
        *table, originWs, originHandlerExited,
        kj::mv(originReadyPaf.fulfiller), kj::mv(originDonePaf.promise));
    kj::HttpServer originServer(timer, *table, originService);
    auto originPipe = kj::newTwoWayPipe();
    auto originListen = originServer.listenHttp(kj::mv(originPipe.ends[0]));
    auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

    bool proxyClean = false;
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<TrackingPassthroughService>(*originClient, proxyClean)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto frontService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer frontServer(timer, *table, *frontService);
    auto frontPipe = kj::newTwoWayPipe();
    auto frontListen = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
    auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);

    auto resp = frontClient->openWebSocket("/one-hop", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    originReadyPaf.promise.wait(waitScope);
    auto& originWsRef = *KJ_ASSERT_NONNULL(originWs);

    // Deliver final payloads in both directions.
    {
      auto s1 = clientWs->send("final-in"_kj);
      auto m1 = originWsRef.receive().wait(waitScope);
      s1.wait(waitScope);
      KJ_ASSERT(m1.is<kj::String>());
      KJ_EXPECT(m1.get<kj::String>() == "final-in");

      auto s2 = originWsRef.send("final-out"_kj);
      auto m2 = clientWs->receive().wait(waitScope);
      s2.wait(waitScope);
      KJ_ASSERT(m2.is<kj::String>());
      KJ_EXPECT(m2.get<kj::String>() == "final-out");
    }

    if (mode == Mode::CLEAN_EOF) {
      auto cClose = clientWs->close(1000, "client-close"_kj);
      auto oCloseMsg = originWsRef.receive().wait(waitScope);
      cClose.wait(waitScope);
      KJ_ASSERT(oCloseMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(oCloseMsg.get<kj::WebSocket::Close>().code == 1000);

      auto oClose = originWsRef.close(1000, "origin-close"_kj);
      auto cCloseMsg = clientWs->receive().wait(waitScope);
      oClose.wait(waitScope);
      KJ_ASSERT(cCloseMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(cCloseMsg.get<kj::WebSocket::Close>().code == 1000);

      originWsRef.disconnect();

      // Hold the client write half open: proxy must stay pending without erroring.
      waitScope.poll();
      KJ_EXPECT(!frontListen.poll(waitScope));
      KJ_EXPECT(!proxyClean);

      // Now half-close the client write side: both frontListen and the proxy complete cleanly.
      clientWs->disconnect();
      frontListen.wait(waitScope);
      KJ_EXPECT(proxyClean);

      clientWs = nullptr;
      frontClient = nullptr;
      originWs = kj::none;
      originDonePaf.fulfiller->fulfill();
      originClient = nullptr;
      originListen.wait(waitScope);
    } else if (mode == Mode::CLIENT_ABORT) {
      clientWs->abort();
      clientWs = nullptr;
      frontClient = nullptr;

      frontListen.catch_([](kj::Exception&&) {}).wait(waitScope);
      originListen.catch_([](kj::Exception&&) {}).wait(waitScope);
      KJ_EXPECT(originHandlerExited);
      KJ_EXPECT(!proxyClean);

      originDonePaf.fulfiller->fulfill();
      originClient = nullptr;
    } else {
      originWsRef.abort();
      originWs = kj::none;
      originDonePaf.fulfiller->fulfill();
      KJ_EXPECT_THROW(DISCONNECTED, clientWs->receive().wait(waitScope));

      clientWs = nullptr;
      frontClient = nullptr;
      frontListen.catch_([](kj::Exception&&) {}).wait(waitScope);
      originClient = nullptr;
      originListen.catch_([](kj::Exception&&) {}).wait(waitScope);
      KJ_EXPECT(!proxyClean);
    }
  }
}


KJ_TEST("HTTP-over-Cap'n Proto 2-hop RPC raw WebSocket close and abort") {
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
        streamFactoryFront, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory factoryMid(
        streamFactoryMid, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory factoryBack(
        streamFactoryBack, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto originWsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto originDonePaf = kj::newPromiseAndFulfiller<void>();
    WebSocketAccepter originService(
        *table, kj::mv(originWsPaf.fulfiller), kj::mv(originDonePaf.promise));
    kj::HttpServer originServer(timer, *table, originService);
    auto originPipe = kj::newTwoWayPipe();
    auto originListen = originServer.listenHttp(kj::mv(originPipe.ends[0]));
    auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

    bool proxy2Clean = false;
    auto hop2Pipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient hop2Server(*hop2Pipe.ends[1],
        factoryBack.kjToCapnp(kj::heap<TrackingPassthroughService>(*originClient, proxy2Clean)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient hop2Client(*hop2Pipe.ends[0]);
    auto midUpstreamService = factoryMid.capnpToKj(
        hop2Client.bootstrap().castAs<capnp::HttpService>());
    auto midUpstreamClient = kj::newHttpClient(*midUpstreamService);

    bool proxy1Clean = false;
    auto hop1Pipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient hop1Server(*hop1Pipe.ends[1],
        factoryMid.kjToCapnp(kj::heap<TrackingPassthroughService>(*midUpstreamClient, proxy1Clean)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient hop1Client(*hop1Pipe.ends[0]);
    auto frontService = factoryFront.capnpToKj(
        hop1Client.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer frontServer(timer, *table, *frontService);
    auto frontPipe = kj::newTwoWayPipe();
    auto frontListen = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));
    auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);

    auto resp = frontClient->openWebSocket("/two-hop", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto originWs = originWsPaf.promise.wait(waitScope);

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
      // Pass-through proxy waits cleanly for client EOF without erroring while the client holds
      // its write half open after both Close frames.
      waitScope.poll();
      KJ_EXPECT(!frontListen.poll(waitScope));
      KJ_EXPECT(!proxy1Clean);
      KJ_EXPECT(!proxy2Clean);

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
      waitScope.poll();
      KJ_EXPECT(!frontListen.poll(waitScope));
      KJ_EXPECT(!proxy1Clean);
      KJ_EXPECT(!proxy2Clean);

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


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket clean close finishes without client disconnect or tryPumpFrom") {
  // Verifies clean Close completion completes listenHttp() without an extra client disconnect(),
  // both when the outer stream delegates to tryPumpFrom() and when it bypasses tryPumpFrom().
  class NoTryPumpFromIoStream final: public kj::AsyncIoStream {
  public:
    explicit NoTryPumpFromIoStream(kj::Own<kj::AsyncIoStream> inner) : inner(kj::mv(inner)) {}
    kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      return inner->tryRead(buffer, minBytes, maxBytes);
    }
    kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
      return inner->write(buffer);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
      return inner->write(pieces);
    }
    kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
      // Pump directly via tryRead/write, deliberately bypassing output.tryPumpFrom().
      auto buf = kj::heapArray<byte>(4096);
      uint64_t total = 0;
      while (total < amount) {
        size_t maxRead = kj::min<uint64_t>(buf.size(), amount - total);
        size_t n = co_await inner->tryRead(buf.begin(), 1, maxRead);
        if (n == 0) break;
        co_await output.write(buf.first(n));
        total += n;
      }
      co_return total;
    }
    kj::Promise<void> whenWriteDisconnected() override { return inner->whenWriteDisconnected(); }
    void shutdownWrite() override { inner->shutdownWrite(); }
    void abortRead() override { inner->abortRead(); }
  private:
    kj::Own<kj::AsyncIoStream> inner;
  };

  for (bool bypassTryPumpFrom: {false, true}) {
    KJ_CONTEXT(bypassTryPumpFrom);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    class EchoAndCloseService final: public kj::HttpService {
    public:
      explicit EchoAndCloseService(const kj::HttpHeaderTable& table) : table(table) {}
      kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&,
                                kj::AsyncInputStream&, Response& response) override {
        auto ws = response.acceptWebSocket(kj::HttpHeaders(table));
        auto m1 = co_await ws->receive();
        KJ_ASSERT(m1.is<kj::String>());
        co_await ws->send(m1.get<kj::String>());
        auto m2 = co_await ws->receive();
        KJ_ASSERT(m2.is<kj::WebSocket::Close>());
        co_await ws->close(1000, "server-bye"_kj);
        ws->disconnect();
      }
    private:
      const kj::HttpHeaderTable& table;
    };

    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<EchoAndCloseService>(*table)),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto ingressService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    kj::HttpServer server(timer, *table, *ingressService);
    auto pipe = kj::newTwoWayPipe();
    kj::Own<kj::AsyncIoStream> serverStream = kj::mv(pipe.ends[0]);
    if (bypassTryPumpFrom) {
      serverStream = kj::heap<NoTryPumpFromIoStream>(kj::mv(serverStream));
    }
    auto listenTask = server.listenHttp(kj::mv(serverStream));
    kj::HttpClientSettings clientSettings;
    clientSettings.entropySource = entropy;
    auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

    auto resp = client->openWebSocket("/clean-close", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

    auto sendTask = clientWs->send("last-message"_kj);
    auto echoMsg = clientWs->receive().wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(echoMsg.is<kj::String>());
    KJ_EXPECT(echoMsg.get<kj::String>() == "last-message");

    auto closeTask = clientWs->close(1000, "client-bye"_kj);
    auto closeReply = clientWs->receive().wait(waitScope);
    closeTask.wait(waitScope);
    KJ_ASSERT(closeReply.is<kj::WebSocket::Close>());
    KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().code == 1000);
    KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().reason == "server-bye");

    // listenHttp() must finish cleanly WITHOUT calling clientWs->disconnect().
    listenTask.wait(waitScope);
    clientWs = nullptr;
    client = nullptr;
  }
}


KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket clean close fulfills outer pump over newHttpClient(HttpService&)") {
  // Repro for coupling the WebSocket returned by `kj::newHttpClient(HttpService&)` to a local
  // server-role `kj::newWebSocket()` with two `pumpTo()` calls over a `TwoPartyClient` raw hop:
  // 1) CLEAN_CLOSE: terminating service delivers final message, exchanges Close(1000), drops its
  //    socket and fulfills request() while client keeps its write half open -> both outer pumps
  //    fulfill cleanly (no false DISCONNECTED: operation canceled from dropping `up`).
  // 2) BACKEND_ABORT: backend aborts without Close -> both outer pumps report DISCONNECTED.
  // 3) BACKEND_HALF_CLOSE: backend calls disconnect() without Close -> half-close stays distinct
  //    from clean Close (outer up pump stays pending while client holds write half open, then
  //    finishes when client disconnects).
  // 4) CLIENT_ABORT_RACE: client aborts while handler finishes -> real error propagates cleanly.
  enum class Case { CLEAN_CLOSE, BACKEND_ABORT, BACKEND_HALF_CLOSE, CLIENT_ABORT_RACE };
  for (auto testCase: {Case::CLEAN_CLOSE, Case::BACKEND_ABORT, Case::BACKEND_HALF_CLOSE,
                       Case::CLIENT_ABORT_RACE}) {
    KJ_CONTEXT(static_cast<int>(testCase));
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    TestEntropySource entropy;

    ByteStreamFactory clientStreamFactory;
    ByteStreamFactory serverStreamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3,
        {.enableRawWebSocket = true, .entropySource = entropy});
    auto table = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto rpcPipe = kj::newTwoWayPipe();
    capnp::TwoPartyClient rpcServer(*rpcPipe.ends[1],
        serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
            *table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise))),
        rpc::twoparty::Side::SERVER);
    capnp::TwoPartyClient rpcClient(*rpcPipe.ends[0]);
    auto capnpService = clientFactory.capnpToKj(
        rpcClient.bootstrap().castAs<capnp::HttpService>());

    auto httpClient = kj::newHttpClient(*capnpService);
    auto resp = httpClient->openWebSocket("/coupled", kj::HttpHeaders(*table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto httpClientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    // Couple `httpClientWs` to a local server-role `kj::newWebSocket()` with two `pumpTo()` calls.
    auto outerPipe = kj::newTwoWayPipe();
    auto rawClientWs = kj::newWebSocket(kj::mv(outerPipe.ends[0]), entropy);
    auto outerServerWs = kj::newWebSocket(kj::mv(outerPipe.ends[1]), kj::none);

    auto upOuter = outerServerWs->pumpTo(*httpClientWs);
    auto downOuter = httpClientWs->pumpTo(*outerServerWs);

    // Exchange a payload in both directions first.
    {
      auto s1 = rawClientWs->send("from-client"_kj);
      auto m1 = serverWs->receive().wait(waitScope);
      s1.wait(waitScope);
      KJ_ASSERT(m1.is<kj::String>());
      KJ_EXPECT(m1.get<kj::String>() == "from-client");

      auto s2 = serverWs->send("last-from-server"_kj);
      auto m2 = rawClientWs->receive().wait(waitScope);
      s2.wait(waitScope);
      KJ_ASSERT(m2.is<kj::String>());
      KJ_EXPECT(m2.get<kj::String>() == "last-from-server");
    }

    if (testCase == Case::CLEAN_CLOSE) {
      auto cClose = rawClientWs->close(1000, "bye"_kj);
      auto sCloseMsg = serverWs->receive().wait(waitScope);
      cClose.wait(waitScope);
      KJ_ASSERT(sCloseMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(sCloseMsg.get<kj::WebSocket::Close>().code == 1000);

      auto sClose = serverWs->close(1000, "ack"_kj);
      auto cCloseMsg = rawClientWs->receive().wait(waitScope);
      sClose.wait(waitScope);
      KJ_ASSERT(cCloseMsg.is<kj::WebSocket::Close>());
      KJ_EXPECT(cCloseMsg.get<kj::WebSocket::Close>().code == 1000);

      // Drop backend socket and fulfill handler while client keeps its write half open.
      serverWs = nullptr;
      donePaf.fulfiller->fulfill();

      // Both outer pumps MUST fulfill cleanly without client EOF.
      downOuter.wait(waitScope);
      upOuter.wait(waitScope);
    } else if (testCase == Case::BACKEND_ABORT) {
      serverWs->abort();
      serverWs = nullptr;
      donePaf.fulfiller->fulfill();

      KJ_EXPECT_THROW(DISCONNECTED, rawClientWs->receive().wait(waitScope));
      KJ_EXPECT_THROW(DISCONNECTED, downOuter.wait(waitScope));
      KJ_EXPECT_THROW(DISCONNECTED, upOuter.wait(waitScope));
    } else if (testCase == Case::BACKEND_HALF_CLOSE) {
      serverWs->disconnect();
      serverWs = nullptr;
      donePaf.fulfiller->fulfill();

      KJ_EXPECT_THROW(DISCONNECTED, rawClientWs->receive().wait(waitScope));
      downOuter.wait(waitScope);
      // Half-close without a Close frame must NOT falsely fulfill `upOuter` while client holds its
      // write half open.
      waitScope.poll();
      KJ_EXPECT(!upOuter.poll(waitScope));

      // Once the client closes its write half, `upOuter` completes.
      rawClientWs->disconnect();
      upOuter.wait(waitScope);
    } else {
      auto cClose = rawClientWs->close(1000, "bye"_kj);
      KJ_ASSERT(serverWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
      cClose.wait(waitScope);

      auto sClose = serverWs->close(1000, "ack"_kj);
      KJ_ASSERT(rawClientWs->receive().wait(waitScope).is<kj::WebSocket::Close>());
      sClose.wait(waitScope);

      // Client aborts before handler returns: real disconnect propagates rather than being masked.
      rawClientWs->abort();
      waitScope.poll();
      serverWs = nullptr;
      donePaf.fulfiller->fulfill();
      KJ_EXPECT_THROW(DISCONNECTED, downOuter.wait(waitScope));
      upOuter.catch_([](kj::Exception&&) {}).wait(waitScope);
    }

    rawClientWs = nullptr;
    outerServerWs = nullptr;
    httpClientWs = nullptr;
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto raw WebSocket proxy delivers Close when origin disconnects immediately") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  TestEntropySource entropy;
  HttpOverCapnpFactory::Settings settings;
  settings.enableRawWebSocket = true;
  settings.entropySource = entropy;
  HttpOverCapnpFactory factory(
      streamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_3, kj::mv(settings));
  auto table = tableBuilder.build();

  // Origin WebSocket endpoint that replies with Close and immediately closes its connection.
  class ImmediateCloseOrigin final: public kj::HttpService {
  public:
    ImmediateCloseOrigin(const kj::HttpHeaderTable& table): table(table) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders& headers,
                              kj::AsyncInputStream&, Response& response) override {
      KJ_ASSERT(headers.isWebSocket());
      kj::HttpHeaders respHeaders(table);
      auto ws = response.acceptWebSocket(respHeaders);
      auto msg = co_await ws->receive();
      KJ_ASSERT(msg.is<kj::WebSocket::Close>());
      auto& c = msg.get<kj::WebSocket::Close>();
      co_await ws->close(c.code, c.reason);
      // Return immediately, dropping the origin WebSocket and closing its transport.
    }
  private:
    const kj::HttpHeaderTable& table;
  };

  // Pass-through proxy over raw WebSocket RPC that couples the incoming socket to the origin.
  class ProxyService final: public kj::HttpService {
  public:
    explicit ProxyService(kj::HttpClient& originClient): originClient(originClient) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr url, const kj::HttpHeaders& headers,
                              kj::AsyncInputStream&, Response& response) override {
      auto originResp = co_await originClient.openWebSocket(url, headers);
      KJ_ASSERT(originResp.statusCode == 101);
      auto originWs = kj::mv(originResp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
      auto clientWs = response.acceptWebSocket(*originResp.headers);
      auto up = clientWs->pumpTo(*originWs).eagerlyEvaluate(nullptr);
      auto down = originWs->pumpTo(*clientWs).eagerlyEvaluate(nullptr);
      co_await kj::joinPromises(kj::arr(kj::mv(up), kj::mv(down)));
    }
  private:
    kj::HttpClient& originClient;
  };

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto originPipe = kj::newTwoWayPipe();
  ImmediateCloseOrigin originService(*table);
  kj::HttpServer originServer(timer, *table, originService);
  auto originListenTask = originServer.listenHttp(kj::mv(originPipe.ends[0]));

  kj::HttpClientSettings clientSettings;
  clientSettings.entropySource = entropy;
  auto originClient = kj::newHttpClient(*table, *originPipe.ends[1], clientSettings);

  auto capnpProxy = factory.kjToCapnp(kj::heap<ProxyService>(*originClient));
  auto kjProxy = factory.capnpToKj(kj::mv(capnpProxy));

  auto frontPipe = kj::newTwoWayPipe();
  kj::HttpServer frontServer(timer, *table, *kjProxy);
  auto frontListenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[0]));

  auto frontClient = kj::newHttpClient(*table, *frontPipe.ends[1], clientSettings);
  kj::HttpHeaders reqHeaders(*table);
  auto resp = frontClient->openWebSocket("http://example.com/ws", reqHeaders).wait(waitScope);
  KJ_ASSERT(resp.statusCode == 101);
  auto ws = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  auto closeSend = ws->close(1000, "bye"_kj);
  auto closeReply = ws->receive().wait(waitScope);
  closeSend.wait(waitScope);
  KJ_ASSERT(closeReply.is<kj::WebSocket::Close>());
  KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().code == 1000);
  KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().reason == "bye");

  ws = nullptr;
  frontClient = nullptr;
  frontListenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
  originClient = nullptr;
  originListenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto two-hop raw WebSocket clean close does not race substream end") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  // Use separate ByteStreamFactory instances across the two hops to force `PathProber` +
  // `getSubstream()` shortening (matching cross-process hops).
  ByteStreamFactory hop1Streams;
  ByteStreamFactory hop2Streams;
  kj::HttpHeaderTable::Builder tableBuilder;
  TestEntropySource entropy;
  HttpOverCapnpFactory::Settings settings1;
  settings1.enableRawWebSocket = true;
  settings1.entropySource = entropy;
  HttpOverCapnpFactory factory1(
      hop1Streams, tableBuilder, HttpOverCapnpFactory::LEVEL_3, kj::mv(settings1));
  HttpOverCapnpFactory::Settings settings2;
  settings2.enableRawWebSocket = true;
  settings2.entropySource = entropy;
  HttpOverCapnpFactory factory2(
      hop2Streams, tableBuilder, HttpOverCapnpFactory::LEVEL_3, kj::mv(settings2));
  auto table = tableBuilder.build();

  class EchoCloseService final: public kj::HttpService {
  public:
    EchoCloseService(const kj::HttpHeaderTable& table): table(table) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders& headers,
                              kj::AsyncInputStream&, Response& response) override {
      KJ_ASSERT(headers.isWebSocket());
      kj::HttpHeaders respHeaders(table);
      auto ws = response.acceptWebSocket(respHeaders);
      for (;;) {
        auto msg = co_await ws->receive();
        KJ_SWITCH_ONEOF(msg) {
          KJ_CASE_ONEOF(s, kj::String) {
            co_await ws->send(s);
          }
          KJ_CASE_ONEOF(b, kj::Array<byte>) {
            co_await ws->send(b);
          }
          KJ_CASE_ONEOF(c, kj::WebSocket::Close) {
            co_await ws->close(c.code, c.reason);
            co_return;
          }
        }
      }
    }
  private:
    const kj::HttpHeaderTable& table;
  };

  // Chain two raw WebSocket hops: front -> hop1 -> hop2 -> EchoCloseService.
  auto hop2Capnp = factory2.kjToCapnp(kj::heap<EchoCloseService>(*table));
  auto hop2Kj = factory2.capnpToKj(kj::mv(hop2Capnp));
  auto hop1Capnp = factory1.kjToCapnp(kj::mv(hop2Kj));
  auto hop1Kj = factory1.capnpToKj(kj::mv(hop1Capnp));

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = kj::newTwoWayPipe();
  kj::HttpServer server(timer, *table, *hop1Kj);
  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  kj::HttpClientSettings clientSettings;
  clientSettings.entropySource = entropy;
  auto client = kj::newHttpClient(*table, *pipe.ends[1], clientSettings);

  kj::HttpHeaders reqHeaders(*table);
  auto resp = client->openWebSocket("http://example.com/ws", reqHeaders).wait(waitScope);
  KJ_ASSERT(resp.statusCode == 101);
  auto ws = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  ws->send("hello-2hop"_kj).wait(waitScope);
  auto msg = ws->receive().wait(waitScope);
  KJ_ASSERT(msg.is<kj::String>());
  KJ_EXPECT(msg.get<kj::String>() == "hello-2hop");

  auto closeSend = ws->close(1000, "clean"_kj);
  auto closeReply = ws->receive().wait(waitScope);
  closeSend.wait(waitScope);
  KJ_ASSERT(closeReply.is<kj::WebSocket::Close>());
  KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().code == 1000);
  KJ_EXPECT(closeReply.get<kj::WebSocket::Close>().reason == "clean");

  ws = nullptr;
  client = nullptr;
  listenTask.wait(waitScope);
}

}  // namespace
}  // namespace capnp
