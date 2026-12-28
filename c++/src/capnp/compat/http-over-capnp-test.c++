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

class AnnouncementRecordingServer final: public capnp::HttpService::Server {
  // Records the `maxResponseForm` of the request it gets, and answers 204.

public:
  explicit AnnouncementRecordingServer(kj::Maybe<uint8_t>& maxResponseForm)
      : maxResponseForm(maxResponseForm) {}

  kj::Promise<void> request(RequestContext context) override {
    auto params = context.getParams();
    maxResponseForm = params.getRequest().getMaxResponseForm();
    auto req = params.getContext().startResponseRequest();
    auto response = req.initResponse();
    response.setStatusCode(204);
    response.getBodySize().setFixed(0);
    return req.send().ignoreResult();
  }

private:
  kj::Maybe<uint8_t>& maxResponseForm;
};

KJ_TEST("HTTP-over-Cap'n-Proto client announces the response forms it reads at every level") {
  for (auto level: { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3 }) {
    KJ_CONTEXT(static_cast<uint>(level));
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory factory(streamFactory, tableBuilder, level);
    auto headerTable = tableBuilder.build();

    kj::Maybe<uint8_t> announced;
    auto service = factory.capnpToKj(kj::heap<AnnouncementRecordingServer>(announced));
    auto client = kj::newHttpClient(*service);
    auto response = client->request(kj::HttpMethod::GET, "/", kj::HttpHeaders(*headerTable))
        .response.wait(waitScope);
    KJ_EXPECT(response.statusCode == 204);
    KJ_EXPECT(KJ_ASSERT_NONNULL(announced) == HIGHEST_RESPONSE_FORM);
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

namespace {

// Synchronous in-memory `kj::AsyncInputStream` with configurable `tryGetLength()` and
// `tryReadSync()` behavior for testing `HttpRequest.inlineBody`.
class TestSyncRequestBody final: public kj::AsyncInputStream {
public:
  TestSyncRequestBody(kj::ArrayPtr<const byte> data,
                      kj::Maybe<uint64_t> length,
                      bool allowSync = true)
      : remaining(data), advertisedRemaining(length), allowSync(allowSync) {}

  kj::Maybe<uint64_t> tryGetLength() override {
    return advertisedRemaining;
  }

  kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<byte> buffer, size_t minBytes) override {
    if (!allowSync) return kj::none;
    size_t n = kj::min(buffer.size(), remaining.size());
    if (n > 0) {
      buffer.write(remaining.first(n));
      remaining = remaining.slice(n, remaining.size());
      KJ_IF_SOME(r, advertisedRemaining) {
        r = r >= n ? r - n : 0;
      }
    }
    return n;
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    size_t n = kj::min(maxBytes, remaining.size());
    if (n > 0) {
      kj::arrayPtr(reinterpret_cast<byte*>(buffer), n).copyFrom(remaining.first(n));
      remaining = remaining.slice(n, remaining.size());
      KJ_IF_SOME(r, advertisedRemaining) {
        r = r >= n ? r - n : 0;
      }
    }
    return n;
  }

private:
  kj::ArrayPtr<const byte> remaining;
  kj::Maybe<uint64_t> advertisedRemaining;
  bool allowSync;
};

struct RecordedRequestInline {
  bool hasInlineBody = false;
  kj::String inlineBody;
  bool bodySizeIsFixed = false;
  uint64_t fixedSize = 0;
  bool returnedRequestBodyStream = false;
};

class SpyRequestInlineServer final: public capnp::HttpService::Server {
public:
  SpyRequestInlineServer(capnp::HttpService::Client inner, RecordedRequestInline& recorded)
      : inner(kj::mv(inner)), recorded(recorded) {}

  kj::Promise<void> request(RequestContext context) override {
    auto req = context.getParams().getRequest();
    recorded.hasInlineBody = req.hasInlineBody();
    if (req.hasInlineBody()) {
      recorded.inlineBody = kj::str(req.getInlineBody().asChars());
    } else {
      recorded.inlineBody = nullptr;
    }
    recorded.bodySizeIsFixed = req.getBodySize().isFixed();
    if (recorded.bodySizeIsFixed) {
      recorded.fixedSize = req.getBodySize().getFixed();
    } else {
      recorded.fixedSize = 0;
    }
    auto forward = inner.requestRequest();
    forward.setRequest(req);
    forward.setContext(context.getParams().getContext());
    auto pipeline = forward.send();
    if (!recorded.hasInlineBody && !(recorded.bodySizeIsFixed && recorded.fixedSize == 0)) {
      PipelineBuilder<RequestResults> pb;
      pb.setRequestBody(pipeline.getRequestBody());
      context.setPipeline(pb.build());
    }
    auto res = co_await pipeline;
    recorded.returnedRequestBodyStream = res.hasRequestBody();
    auto out = context.initResults();
    if (res.hasRequestBody()) {
      out.setRequestBody(res.getRequestBody());
    }
    if (res.hasResponse()) {
      out.setResponse(res.getResponse());
    }
  }

private:
  capnp::HttpService::Client inner;
  RecordedRequestInline& recorded;
};

class EchoKjHttpService final: public kj::HttpService {
public:
  EchoKjHttpService(const kj::HttpHeaderTable& table, kj::Maybe<uint64_t>& observedLength)
      : table(table), observedLength(observedLength) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    observedLength = requestBody.tryGetLength();
    auto body = co_await requestBody.readAllText();
    kj::HttpHeaders respHeaders(table);
    auto out = response.send(200, "OK", respHeaders, body.size());
    if (body.size() > 0) {
      co_await out->write(body.asBytes());
    }
  }

private:
  const kj::HttpHeaderTable& table;
  kj::Maybe<uint64_t>& observedLength;
};

class CustomBodyHandlerService final: public kj::HttpService {
public:
  using Fn = kj::Function<kj::Promise<void>(kj::AsyncInputStream&)>;

  CustomBodyHandlerService(const kj::HttpHeaderTable& table, Fn fn)
      : table(table), fn(kj::mv(fn)) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    co_await fn(requestBody);
    response.send(204, "No Content", kj::HttpHeaders(table));
  }

private:
  const kj::HttpHeaderTable& table;
  Fn fn;
};

// The test handler sends a bodyless 204; no response stream is needed.
class NoopClientCtx final: public capnp::HttpService::ClientRequestContext::Server {
public:
  kj::Promise<void> startResponse(StartResponseContext context) override {
    return kj::READY_NOW;
  }
};

class CaptureResponse final: public kj::HttpService::Response {
public:
  kj::Own<kj::AsyncOutputStream> send(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize) override {
    this->statusCode = statusCode;
    auto pipe = kj::newOneWayPipe(expectedBodySize);
    auto& inRef = *pipe.in;
    bodyRead = inRef.readAllText().attach(kj::mv(pipe.in)).eagerlyEvaluate(nullptr);
    return kj::mv(pipe.out);
  }

  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
    KJ_UNREACHABLE;
  }

  uint statusCode = 0;
  kj::Maybe<kj::Promise<kj::String>> bodyRead;
};

class CollectingOutputStream final: public kj::AsyncOutputStream {
public:
  explicit CollectingOutputStream(bool allowSyncWrite): allowSyncWrite(allowSyncWrite) {}

  bool tryWriteSync(kj::ArrayPtr<const byte> buffer) override {
    if (!allowSyncWrite) return false;
    data.addAll(buffer);
    return true;
  }

  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    data.addAll(buffer);
    return kj::READY_NOW;
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    for (auto piece: pieces) data.addAll(piece);
    return kj::READY_NOW;
  }

  kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }

  kj::String text() const { return kj::str(data.asPtr().asChars()); }

private:
  bool allowSyncWrite;
  kj::Vector<byte> data;
};

class ForwardingKjHttpService final: public kj::HttpService {
public:
  explicit ForwardingKjHttpService(kj::HttpService& downstream): downstream(downstream) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    return downstream.request(method, url, headers, requestBody, response);
  }

private:
  kj::HttpService& downstream;
};

}  // namespace

KJ_TEST("HTTP-over-Cap'n-Proto inlines small synchronous request bodies on the first call") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory clientStreams;
  ByteStreamFactory serverStreams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory::HeaderIdBundle headerIds(tableBuilder);
  HttpOverCapnpFactory clientFactory(
      clientStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_3);
  HttpOverCapnpFactory serverFactory(
      serverStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  {
    kj::Maybe<uint64_t> observedLength;
    RecordedRequestInline recorded;
    auto rawServer = serverFactory.kjToCapnp(
        kj::heap<EchoKjHttpService>(*table, observedLength));
    auto spyOwned = kj::heap<SpyRequestInlineServer>(kj::mv(rawServer), recorded);
    auto clientService = clientFactory.capnpToKj(kj::mv(spyOwned));

    // Exercise a small request and the exact inline limit.
    auto payloads = kj::arr<kj::String>(
        kj::str(R"({"id":1,"title":"hello"})"),
        kj::str(kj::repeat('a', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE)));
    for (const auto& payload: payloads) {
      TestSyncRequestBody body(payload.asBytes(), payload.size(), /*allowSync=*/true);
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::POST, "/items", kj::HttpHeaders(*table), body, resp).wait(waitScope);

      KJ_EXPECT(recorded.hasInlineBody);
      KJ_EXPECT(recorded.bodySizeIsFixed);
      KJ_EXPECT(recorded.fixedSize == payload.size());
      KJ_EXPECT(recorded.inlineBody == payload);
      KJ_EXPECT(!recorded.returnedRequestBodyStream);
      KJ_EXPECT(observedLength == payload.size());
      KJ_EXPECT(resp.statusCode == 200);
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
    }

    // Stream when a synchronous read is unavailable.
    {
      auto payload = "streamed-body"_kj;
      TestSyncRequestBody body(payload.asBytes(), payload.size(), /*allowSync=*/false);
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::POST, "/stream", kj::HttpHeaders(*table), body, resp).wait(waitScope);

      KJ_EXPECT(!recorded.hasInlineBody);
      KJ_EXPECT(recorded.returnedRequestBodyStream);
      KJ_EXPECT(observedLength == payload.size());
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
    }

    // Stream bodies above the inline limit.
    {
      auto payload = kj::str(kj::repeat('b', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE + 1));
      TestSyncRequestBody body(payload.asBytes(), payload.size(), /*allowSync=*/true);
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::POST, "/big", kj::HttpHeaders(*table), body, resp).wait(waitScope);

      KJ_EXPECT(!recorded.hasInlineBody);
      KJ_EXPECT(recorded.returnedRequestBodyStream);
      KJ_EXPECT(observedLength == payload.size());
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
    }

    // Synchronous availability alone is not enough without a known length.
    {
      auto payload = "unknown-length"_kj;
      TestSyncRequestBody body(payload.asBytes(), kj::none);
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::POST, "/unknown", kj::HttpHeaders(*table), body, resp).wait(waitScope);
      KJ_EXPECT(!recorded.hasInlineBody);
      KJ_EXPECT(!recorded.bodySizeIsFixed);
      KJ_EXPECT(recorded.returnedRequestBodyStream);
      KJ_EXPECT(observedLength == kj::none);
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
    }
  }

  // A bodiless request needs neither an inline field nor a stream.
  {
    kj::Maybe<uint64_t> observedLength;
    RecordedRequestInline recorded;
    auto rawServer = serverFactory.kjToCapnp(
        kj::heap<EchoKjHttpService>(*table, observedLength));
    auto spyServer = kj::heap<SpyRequestInlineServer>(kj::mv(rawServer), recorded);
    auto clientService = clientFactory.capnpToKj(kj::mv(spyServer));

    {
      kj::NullStream emptyBody;
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::GET, "/ping", kj::HttpHeaders(*table), emptyBody, resp).wait(waitScope);
      KJ_EXPECT(!recorded.hasInlineBody);
      KJ_EXPECT(!recorded.returnedRequestBodyStream);
    }
  }

  // A LEVEL_2 proxy can receive and forward the inline body without a warm-up request.
  {
    ByteStreamFactory proxyClientStreams;
    ByteStreamFactory proxyServerStreams;
    HttpOverCapnpFactory proxyClientFactory(
        proxyClientStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_2);
    HttpOverCapnpFactory proxyServerFactory(
        proxyServerStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_2);

    kj::Maybe<uint64_t> backendObservedLength;
    RecordedRequestInline hop1Recorded;
    RecordedRequestInline hop2Recorded;

    auto backendCap = serverFactory.kjToCapnp(
        kj::heap<EchoKjHttpService>(*table, backendObservedLength));
    auto hop2Spy = kj::heap<SpyRequestInlineServer>(kj::mv(backendCap), hop2Recorded);
    auto proxyDownstream = proxyClientFactory.capnpToKj(kj::mv(hop2Spy));
    auto proxyCap = proxyServerFactory.kjToCapnp(
        kj::heap<ForwardingKjHttpService>(*proxyDownstream));
    auto hop1Spy = kj::heap<SpyRequestInlineServer>(kj::mv(proxyCap), hop1Recorded);
    auto clientService = clientFactory.capnpToKj(kj::mv(hop1Spy));

    {
      auto payload = "multi-hop-inline"_kj;
      TestSyncRequestBody body(payload.asBytes(), payload.size(), /*allowSync=*/true);
      CaptureResponse resp;
      clientService->request(
          kj::HttpMethod::POST, "/hop", kj::HttpHeaders(*table), body, resp).wait(waitScope);
      KJ_EXPECT(hop1Recorded.hasInlineBody);
      KJ_EXPECT(hop2Recorded.hasInlineBody);
      KJ_EXPECT(hop2Recorded.inlineBody == payload);
      KJ_EXPECT(!hop1Recorded.returnedRequestBodyStream);
      KJ_EXPECT(!hop2Recorded.returnedRequestBodyStream);
      KJ_EXPECT(backendObservedLength == payload.size());
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto propagates synchronous request read failures before dispatch") {
  class FailingBody final: public kj::AsyncInputStream {
  public:
    // Advertise a nonempty body small enough to trigger the inline probe.
    kj::Maybe<uint64_t> tryGetLength() override { return uint64_t(10); }

    // Model a probe that consumed a prefix before failing to satisfy the full read.
    kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<byte> buffer, size_t) override {
      buffer.write("abc"_kjb);
      kj::throwException(kj::Exception(type, __FILE__, __LINE__, kj::str("inline probe failed")));
    }

    // A failed probe may have consumed data, so neither fallback API is safe to call.
    kj::Promise<size_t> tryRead(void*, size_t, size_t) override {
      retried = true;
      return size_t(0);
    }

    // Record a pump even if it bypasses tryRead().
    kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream&, uint64_t) override {
      retried = true;
      return uint64_t(0);
    }

    kj::Exception::Type type;
    bool retried = false;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streams, HttpOverCapnpFactory::HeaderIdBundle(tableBuilder),
                               HttpOverCapnpFactory::LEVEL_2);
  auto table = tableBuilder.build();
  bool dispatched = false;
  auto client = factory.capnpToKj(factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
      [&](kj::AsyncInputStream&) -> kj::Promise<void> {
    dispatched = true;
    return kj::READY_NOW;
  })));
  for (auto type: {kj::Exception::Type::FAILED, kj::Exception::Type::DISCONNECTED}) {
    FailingBody body;
    body.type = type;
    CaptureResponse response;
    auto error = kj::runCatchingExceptions([&]() {
      client->request(kj::HttpMethod::POST, "/fail", kj::HttpHeaders(*table), body, response)
          .wait(waitScope);
    });
    auto& e = KJ_ASSERT_NONNULL(error);
    KJ_EXPECT(e.getType() == type);
    KJ_EXPECT(e.getDescription() == "inline probe failed");
    waitScope.poll();  // Give any incorrectly queued local call a chance to run.
    KJ_EXPECT(!dispatched);
    KJ_EXPECT(!body.retried);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 handles fixed-length OneWayPipe bodies") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streams, HttpOverCapnpFactory::HeaderIdBundle(tableBuilder),
                               HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  // 1. A pre-written fixed-length OneWayPipe is read synchronously and inlined.
  {
    kj::Maybe<uint64_t> observedLength;
    RecordedRequestInline recorded;
    auto rawServer = factory.kjToCapnp(kj::heap<EchoKjHttpService>(*table, observedLength));
    auto client = factory.capnpToKj(kj::heap<SpyRequestInlineServer>(kj::mv(rawServer), recorded));

    auto payload = "pipe-inline-body"_kj;
    auto pipe = kj::newOneWayPipe(uint64_t(payload.size()));
    auto writePromise = pipe.out->write(payload.asBytes());
    CaptureResponse resp;
    client->request(kj::HttpMethod::POST, "/pipe", kj::HttpHeaders(*table), *pipe.in, resp)
        .wait(waitScope);
    writePromise.wait(waitScope);

    KJ_EXPECT(recorded.hasInlineBody);
    KJ_EXPECT(recorded.inlineBody == payload);
    KJ_EXPECT(!recorded.returnedRequestBodyStream);
    KJ_EXPECT(observedLength == payload.size());
    KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);
  }

  // 2. A pending prefix is not EOF. The probe must leave it for the streaming pump.
  {
    kj::Maybe<uint64_t> observedLength;
    RecordedRequestInline recorded;
    auto rawServer = factory.kjToCapnp(kj::heap<EchoKjHttpService>(*table, observedLength));
    auto client = factory.capnpToKj(kj::heap<SpyRequestInlineServer>(kj::mv(rawServer), recorded));

    auto pipe = kj::newOneWayPipe(uint64_t(10));
    auto prefix = pipe.out->write("abc"_kjb);
    kj::HttpHeaders headers(*table);
    CaptureResponse resp;
    auto request = client->request(kj::HttpMethod::POST, "/partial", headers, *pipe.in, resp);
    prefix.wait(waitScope);
    pipe.out->write("defghij"_kjb).wait(waitScope);
    pipe.out = nullptr;
    request.wait(waitScope);

    KJ_EXPECT(!recorded.hasInlineBody);
    KJ_EXPECT(recorded.returnedRequestBodyStream);
    KJ_EXPECT(observedLength == uint64_t(10));
    KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == "abcdefghij");
  }

  // 3. A closed fixed-length pipe throws rather than returning zero. Even a handler that
  // ignores the body must not receive a fabricated empty upload.
  {
    bool dispatched = false;
    auto client = factory.capnpToKj(factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
        [&](kj::AsyncInputStream&) -> kj::Promise<void> {
      dispatched = true;
      return kj::READY_NOW;
    })));
    auto pipe = kj::newOneWayPipe(uint64_t(10));
    pipe.out = nullptr;
    CaptureResponse resp;
    KJ_EXPECT_THROW(DISCONNECTED,
        client->request(kj::HttpMethod::POST, "/closed", kj::HttpHeaders(*table), *pipe.in, resp)
            .wait(waitScope));
    waitScope.poll();
    KJ_EXPECT(!dispatched);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto forwards truncated inline bodies before reporting early EOF") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory(streams, HttpOverCapnpFactory::HeaderIdBundle(tableBuilder),
                               HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  byte prefix[3]{};
  auto backend = factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
      [&](kj::AsyncInputStream& body) -> kj::Promise<void> {
    KJ_EXPECT(body.tryGetLength() == uint64_t(10));
    return body.read(kj::arrayPtr(prefix));  // Deliberately stop before the premature EOF.
  }));
  RecordedRequestInline backendRequest;
  auto downstream = factory.capnpToKj(
      kj::heap<SpyRequestInlineServer>(kj::mv(backend), backendRequest));
  auto proxy = factory.kjToCapnp(kj::heap<ForwardingKjHttpService>(*downstream));
  RecordedRequestInline proxyRequest;
  auto client = factory.capnpToKj(kj::heap<SpyRequestInlineServer>(kj::mv(proxy), proxyRequest));

  TestSyncRequestBody body("abc"_kjb, 10);
  CaptureResponse response;
  client->request(kj::HttpMethod::POST, "/", kj::HttpHeaders(*table), body, response).wait(waitScope);
  KJ_EXPECT(proxyRequest.hasInlineBody);
  KJ_EXPECT(!backendRequest.hasInlineBody);
  KJ_EXPECT(backendRequest.returnedRequestBodyStream);
  KJ_EXPECT(kj::arrayPtr(prefix) == "abc"_kjb);
  KJ_EXPECT(response.statusCode == 204);
}

// Keep these as named coroutines. GCC instantiates KJ's allocator selection before a coroutine
// lambda's closure type is complete.

// Exercise both sink paths and check that premature EOF is reported after the available prefix.
kj::Promise<void> expectTruncatedInlinePump(
    kj::AsyncInputStream& body, bool allowSyncWrite, kj::StringPtr delivered) {
  CollectingOutputStream sink(allowSyncWrite);
  bool threw = false;
  KJ_TRY {
    co_await body.pumpTo(sink);
  } KJ_CATCH(e) {
    threw = true;
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
    KJ_EXPECT(e.getDescription().contains("ended prematurely"), e.getDescription());
  }
  KJ_EXPECT(threw);
  KJ_EXPECT(sink.text() == delivered);
}

// Pump an unknown-length inline body to both sync and async sinks and verify clean EOF.
kj::Promise<void> expectUnknownLengthInlinePump(
    kj::AsyncInputStream& body, bool allowSyncWrite, kj::StringPtr expected) {
  KJ_EXPECT(body.tryGetLength() == kj::none);
  CollectingOutputStream sink(allowSyncWrite);
  KJ_EXPECT((co_await body.pumpTo(sink)) == expected.size());
  KJ_EXPECT(sink.text() == expected);
  KJ_EXPECT((co_await body.pumpTo(sink)) == 0);
}

// Pump strictly within the available prefix of a truncated fixed-length inline body (must succeed),
// then verify that pumping past the prefix throws DISCONNECTED.
kj::Promise<void> expectBoundedTruncatedInlinePump(
    kj::AsyncInputStream& body, bool allowSyncWrite) {
  CollectingOutputStream sink(allowSyncWrite);
  KJ_EXPECT((co_await body.pumpTo(sink, 2)) == 2);
  KJ_EXPECT(sink.text() == "ab");
  KJ_EXPECT(body.tryGetLength() == uint64_t(8));
  KJ_EXPECT((co_await body.pumpTo(sink, 1)) == 1);
  KJ_EXPECT(sink.text() == "abc");
  KJ_EXPECT(body.tryGetLength() == uint64_t(7));

  bool threw = false;
  KJ_TRY {
    co_await body.pumpTo(sink, 1);
  } KJ_CATCH(e) {
    threw = true;
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
    KJ_EXPECT(e.getDescription().contains("ended prematurely"), e.getDescription());
  }
  KJ_EXPECT(threw);
}

// Interleave reads and pumps on the same stream to verify that each operation advances the cursor.
kj::Promise<void> expectPartialInlineReadsAndPumps(kj::AsyncInputStream& body) {
  byte chunk[3]{};
  KJ_EXPECT(body.tryGetLength() == uint64_t(10));
  auto n = co_await body.tryRead(chunk, 1, 3);
  KJ_EXPECT(n == 3);
  KJ_EXPECT(kj::str(kj::arrayPtr(chunk, 3).asChars()) == "012");
  KJ_EXPECT(body.tryGetLength() == uint64_t(7));

  CollectingOutputStream syncSink(/*allowSyncWrite=*/true);
  auto pumped1 = co_await body.pumpTo(syncSink, 4);
  KJ_EXPECT(pumped1 == 4);
  KJ_EXPECT(syncSink.text() == "3456");
  KJ_EXPECT(body.tryGetLength() == uint64_t(3));

  CollectingOutputStream asyncSink(/*allowSyncWrite=*/false);
  auto pumped2 = co_await body.pumpTo(asyncSink);
  KJ_EXPECT(pumped2 == 3);
  KJ_EXPECT(asyncSink.text() == "789");
  KJ_EXPECT(body.tryGetLength() == uint64_t(0));
  KJ_EXPECT((co_await body.pumpTo(asyncSink)) == 0);
}

// Hold the actual slice passed to write(), not a copy. Check it when the write completes or
// is canceled, which is the last point at which the output is entitled to read the buffer.
class DeferredBodySink final: public kj::AsyncOutputStream {
public:
  kj::PromiseFulfillerPair<void> readGate = kj::newPromiseAndFulfiller<void>();
  kj::PromiseFulfillerPair<void> writeGate = kj::newPromiseAndFulfiller<void>();
  bool reading = false;
  bool writing = false;
  bool checked = false;
  bool completed = false;

  // Bypass the client adapter so these tests exercise the receiver independently of rollout.
  auto start(capnp::HttpService::Client client, kj::WaitScope& ws) {
    auto req = client.requestRequest();
    auto meta = req.initRequest();
    meta.setMethod(capnp::HttpMethod::POST);
    meta.setUrl("/");
    meta.getBodySize().setFixed(6);
    meta.setInlineBody("abcdef"_kjb);
    req.setContext(kj::heap<NoopClientCtx>());
    auto call = req.send();
    KJ_ASSERT(!call.poll(ws) && reading && !writing);
    return call;
  }

  // Suspend before accessing the stream. On disconnect, check the unread prefix during unwind.
  kj::Promise<void> consume(kj::AsyncInputStream& body) {
    reading = true;
    KJ_DEFER({
      if (!writing) {
        byte prefix[3]{};
        KJ_EXPECT(body.tryReadSync(kj::arrayPtr(prefix), 3) == size_t(3));
        KJ_EXPECT(kj::arrayPtr(prefix) == "abc"_kjb);
        checked = true;
      }
    });
    co_await readGate.promise;
    auto count = co_await body.pumpTo(*this);
    KJ_EXPECT(count == 6);
  }

  // The coroutine frame retains only the view while the RPC call owns the message.
  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    writing = true;
    KJ_DEFER({
      KJ_EXPECT(buffer == "abcdef"_kjb);
      checked = true;
    });
    co_await writeGate.promise;
    completed = true;
  }

  // InlineRequestBodyStream pumps a single contiguous slice.
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    KJ_UNREACHABLE;
  }

  // Only the caller can cancel the pending write in these tests.
  kj::Promise<void> whenWriteDisconnected() override { return kj::NEVER_DONE; }
};

KJ_TEST("HTTP-over-Cap'n-Proto keeps inline request bytes alive through suspension and cancellation") {
  kj::EventLoop loop;
  kj::WaitScope ws(loop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder builder;
  HttpOverCapnpFactory factory(streams, builder, HttpOverCapnpFactory::LEVEL_2);
  auto table = builder.build();

  // Exercise both LocalCallContext's message builder and RpcCallContext's incoming message.
  for (bool remote: {false, true}) {
    for (bool cancel: {false, true}) {
      KJ_CONTEXT(remote, cancel);
      DeferredBodySink sink;
      auto server = factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
          [&](kj::AsyncInputStream& body) { return sink.consume(body); }));
      auto run = [&](capnp::HttpService::Client client) {
        auto call = sink.start(kj::mv(client), ws);
        sink.readGate.fulfiller->fulfill();
        KJ_ASSERT(!call.poll(ws) && sink.writing && !sink.checked);
        if (!cancel) {
          sink.writeGate.fulfiller->fulfill();
          call.wait(ws);
        }
        // Otherwise drop both the response promise and its pipeline with the write pending.
      };
      if (remote) {
        auto pipe = kj::newTwoWayPipe();
        TwoPartyClient serverRpc(*pipe.ends[1], kj::mv(server), rpc::twoparty::Side::SERVER);
        TwoPartyClient clientRpc(*pipe.ends[0]);
        run(clientRpc.bootstrap().castAs<capnp::HttpService>());
        ws.poll();  // Deliver Finish before tearing down the connection.
        KJ_EXPECT(sink.checked);
      } else {
        run(kj::mv(server));
        ws.poll();
        KJ_EXPECT(sink.checked);
      }
      KJ_EXPECT(sink.completed == !cancel);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto cancels an inline body pump left running by the handler") {
  kj::EventLoop loop;
  kj::WaitScope ws(loop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder builder;
  HttpOverCapnpFactory factory(streams, builder, HttpOverCapnpFactory::LEVEL_2);
  auto table = builder.build();
  DeferredBodySink sink;
  kj::Promise<uint64_t> pump = nullptr;
  auto server = factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
      [&](kj::AsyncInputStream& body) {
    sink.reading = true;
    return sink.readGate.promise.then([&]() {
      // Deliberately outlive the handler without allowing the pending write to complete.
      pump = body.pumpTo(sink);
      KJ_ASSERT(sink.writing && !sink.checked);
    });
  }));
  auto call = sink.start(kj::mv(server), ws);
  sink.readGate.fulfiller->fulfill();
  call.wait(ws);
  KJ_EXPECT(sink.checked && !sink.completed);
  KJ_EXPECT_THROW(DISCONNECTED, pump.wait(ws));
}

KJ_TEST("HTTP-over-Cap'n-Proto retains an unread inline body during client disconnect") {
  kj::EventLoop loop;
  kj::WaitScope ws(loop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder builder;
  HttpOverCapnpFactory factory(streams, builder, HttpOverCapnpFactory::LEVEL_2);
  auto table = builder.build();
  DeferredBodySink sink;
  auto server = factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
      [&](kj::AsyncInputStream& body) { return sink.consume(body); }));
  auto pipe = kj::newTwoWayPipe();
  TwoPartyClient serverRpc(*pipe.ends[1], kj::mv(server), rpc::twoparty::Side::SERVER);
  auto clientRpc = kj::heap<TwoPartyClient>(*pipe.ends[0]);
  auto call = sink.start(clientRpc->bootstrap().castAs<capnp::HttpService>(), ws);
  // Keep the call live so cancellation comes from transport EOF, not a Finish message.
  clientRpc = nullptr;
  pipe.ends[0] = nullptr;
  ws.poll();
  KJ_EXPECT(sink.checked);
}

KJ_TEST("HTTP-over-Cap'n-Proto forwards an inline request body over a streamed hop") {
  kj::EventLoop loop;
  kj::WaitScope ws(loop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder builder;
  HttpOverCapnpFactory factory(streams, builder, HttpOverCapnpFactory::LEVEL_2);
  auto table = builder.build();

  for (auto delivered: {"foobar"_kjb, "foo"_kjb}) {
    KJ_CONTEXT(delivered.size());
    // The intermediary streams the available bytes before seeing premature EOF. The last
    // server can respond after reading just the prefix, without waiting for the missing bytes.
    auto received = kj::heapArray<byte>(delivered.size());
    auto origin = factory.kjToCapnp(kj::heap<CustomBodyHandlerService>(*table,
        [&](kj::AsyncInputStream& body) {
      KJ_EXPECT(body.tryGetLength() == uint64_t(6));
      return body.read(received.asPtr());
    }));
    auto proxy = factory.kjToCapnp(factory.capnpToKj(kj::mv(origin)));
    auto req = proxy.requestRequest();
    auto meta = req.initRequest();
    meta.setMethod(capnp::HttpMethod::POST);
    meta.setUrl("/");
    meta.getBodySize().setFixed(6);
    meta.setInlineBody(delivered);
    req.setContext(kj::heap<NoopClientCtx>());
    auto result = req.send().wait(ws);
    KJ_EXPECT(!result.hasRequestBody());
    KJ_EXPECT(received.asPtr() == delivered);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 returns an inline POST body without a callback") {
  class EchoService final: public kj::HttpService {
  public:
    // Echo the request so the result verifies both directions of the transfer.
    kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url,
        const kj::HttpHeaders& headers, kj::AsyncInputStream& body, Response& response) override {
      KJ_EXPECT(method == kj::HttpMethod::POST);
      auto out = response.send(200, "OK", headers, body.tryGetLength());
      co_await body.pumpTo(*out);
    }
  };

  kj::EventLoop loop;
  kj::WaitScope ws(loop);
  ByteStreamFactory streams;
  kj::HttpHeaderTable::Builder builder;
  HttpOverCapnpFactory factory(streams, builder, HttpOverCapnpFactory::LEVEL_3);
  auto table = builder.build();
  auto server = factory.kjToCapnp(kj::heap<EchoService>());
  auto recorder = kj::heap<RecordingClientRequestContext>(streams);
  auto& recorded = *recorder;
  capnp::HttpService::ClientRequestContext::Client context = kj::mv(recorder);

  auto req = server.requestRequest();
  auto meta = req.initRequest();
  meta.setMethod(capnp::HttpMethod::POST);
  meta.setUrl("/");
  meta.getBodySize().setFixed(6);
  meta.setInlineBody("abcdef"_kjb);
  meta.setMaxResponseForm(capnp::HttpRequest::RESPONSE_FORM_RETURNED);
  req.setContext(context);
  auto result = req.send().wait(ws);
  ws.poll();  // Deliver any queued startResponse() before checking the recorder.
  KJ_EXPECT(!recorded.started);
  KJ_EXPECT(!result.hasRequestBody());
  KJ_ASSERT(result.hasResponse());
  KJ_EXPECT(result.getResponse().getStatusCode() == 200);
  KJ_EXPECT(result.getResponse().getInlineBody() == "abcdef"_kjb);
}

KJ_TEST("HTTP-over-Cap'n-Proto InlineRequestBodyStream semantics and edge cases") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory serverStreams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory::HeaderIdBundle headerIds(tableBuilder);
  HttpOverCapnpFactory l2ServerFactory(
      serverStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_2);
  auto table = tableBuilder.build();


  auto runCustom = [&](kj::Function<void(capnp::HttpRequest::Builder)> fillRequest,
                       CustomBodyHandlerService::Fn handler) {
    auto server = l2ServerFactory.kjToCapnp(
        kj::heap<CustomBodyHandlerService>(*table, kj::mv(handler)));
    auto req = server.requestRequest();
    auto meta = req.initRequest();
    meta.setMethod(capnp::HttpMethod::POST);
    meta.setUrl("/test");
    fillRequest(meta);
    req.setContext(kj::heap<NoopClientCtx>());
    return req.send();
  };

  // 1. Truncated fixed-length inlineBody (partial and empty) throws DISCONNECTED on readAllText(),
  //    asynchronous reads past the prefix, and pumpTo() (sync and async sinks).
  for (kj::StringPtr delivered: { "abc"_kj, ""_kj }) {
    KJ_CONTEXT(delivered);

    // readAllText() rejects with premature EOF.
    {
      auto promise = runCustom(
          [delivered](capnp::HttpRequest::Builder meta) {
            meta.getBodySize().setFixed(10);
            meta.setInlineBody(delivered.asBytes());
          },
          [](kj::AsyncInputStream& body) -> kj::Promise<void> {
            KJ_EXPECT(body.tryGetLength() == uint64_t(10));
            return body.readAllText().ignoreResult();
          });
      KJ_EXPECT_THROW_MESSAGE("ended prematurely", promise.wait(waitScope));
    }

    // A failed synchronous probe must leave the prefix available for smaller reads.
    {
      auto promise = runCustom(
          [delivered](capnp::HttpRequest::Builder meta) {
            meta.getBodySize().setFixed(10);
            meta.setInlineBody(delivered.asBytes());
          },
          [delivered](kj::AsyncInputStream& body) -> kj::Promise<void> {
            byte buf[16]{};
            KJ_EXPECT(body.tryReadSync(kj::arrayPtr(buf), 10) == kj::none);
            KJ_EXPECT(body.tryGetLength() == uint64_t(10));
            if (delivered.size() > 0) {
              auto n = KJ_ASSERT_NONNULL(body.tryReadSync(kj::arrayPtr(buf), 1));
              KJ_EXPECT(n == delivered.size());
              KJ_EXPECT(kj::str(kj::arrayPtr(buf, n).asChars()) == delivered);
              KJ_EXPECT(body.tryGetLength() == uint64_t(10 - delivered.size()));
            }
            KJ_EXPECT(body.tryReadSync(kj::arrayPtr(buf), 1) == kj::none);
            return kj::READY_NOW;
          });
      auto res = promise.wait(waitScope);
      KJ_EXPECT(!res.hasRequestBody());
    }

    // pumpTo() rejects with premature EOF on both sync-write and async-write sinks.
    for (bool allowSyncWrite: { true, false }) {
      KJ_CONTEXT(allowSyncWrite);
      auto promise = runCustom(
          [delivered](capnp::HttpRequest::Builder meta) {
            meta.getBodySize().setFixed(10);
            meta.setInlineBody(delivered.asBytes());
          },
          [allowSyncWrite, delivered](kj::AsyncInputStream& body) {
            return expectTruncatedInlinePump(body, allowSyncWrite, delivered);
          });
      promise.wait(waitScope);
    }
  }

  // 2. Oversized inlineBody (> declared fixed size, including fixed == 0) is rejected.
  for (uint64_t declared: { uint64_t(2), uint64_t(0) }) {
    KJ_CONTEXT(declared);
    auto promise = runCustom(
        [declared](capnp::HttpRequest::Builder meta) {
          meta.getBodySize().setFixed(declared);
          meta.setInlineBody("abcd"_kjb);
        },
        [](kj::AsyncInputStream&) -> kj::Promise<void> { return kj::READY_NOW; });
    KJ_EXPECT_THROW_MESSAGE("inline request body exceeds declared fixed bodySize",
        promise.wait(waitScope));
  }

  // 3. fixed == 0 with empty inlineBody succeeds cleanly.
  {
    auto promise = runCustom(
        [](capnp::HttpRequest::Builder meta) {
          meta.getBodySize().setFixed(0);
          meta.setInlineBody(""_kjb);
        },
        [](kj::AsyncInputStream& body) {
          KJ_EXPECT(body.tryGetLength() == uint64_t(0));
          return body.readAllText().then([](kj::String text) { KJ_EXPECT(text == ""); });
        });
    auto res = promise.wait(waitScope);
    KJ_EXPECT(!res.hasRequestBody());
  }

  // 4. unknown bodySize with inlineBody succeeds cleanly via readAllText() and pumpTo()
  //    (sync and async sinks) with tryGetLength() == none.
  {
    auto promise = runCustom(
        [](capnp::HttpRequest::Builder meta) {
          meta.getBodySize().setUnknown();
          meta.setInlineBody("chunked-inline"_kjb);
        },
        [](kj::AsyncInputStream& body) {
          KJ_EXPECT(body.tryGetLength() == kj::none);
          return body.readAllText().then([](kj::String text) { KJ_EXPECT(text == "chunked-inline"); });
        });
    auto res = promise.wait(waitScope);
    KJ_EXPECT(!res.hasRequestBody());

    for (bool allowSyncWrite: { true, false }) {
      KJ_CONTEXT(allowSyncWrite);
      auto pumpPromise = runCustom(
          [](capnp::HttpRequest::Builder meta) {
            meta.getBodySize().setUnknown();
            meta.setInlineBody("chunked-inline"_kjb);
          },
          [allowSyncWrite](kj::AsyncInputStream& body) {
            return expectUnknownLengthInlinePump(body, allowSyncWrite, "chunked-inline");
          });
      pumpPromise.wait(waitScope);
    }
  }

  // 5. Partial multi-chunk tryRead() and bounded pumpTo() (sync and async sinks).
  {
    auto promise = runCustom(
        [](capnp::HttpRequest::Builder meta) {
          meta.getBodySize().setFixed(10);
          meta.setInlineBody("0123456789"_kjb);
        },
        expectPartialInlineReadsAndPumps);
    promise.wait(waitScope);
  }

  // 6. Bounded pumpTo() within the available prefix of a truncated fixed-length inlineBody
  //    succeeds without throwing until a read/pump crosses the prefix.
  for (bool allowSyncWrite: { true, false }) {
    KJ_CONTEXT(allowSyncWrite);
    auto promise = runCustom(
        [](capnp::HttpRequest::Builder meta) {
          meta.getBodySize().setFixed(10);
          meta.setInlineBody("abc"_kjb);
        },
        [allowSyncWrite](kj::AsyncInputStream& body) {
          return expectBoundedTruncatedInlinePump(body, allowSyncWrite);
        });
    promise.wait(waitScope);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_3 inline request body over TwoParty RPC") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  auto pipe = kj::newTwoWayPipe();
  ByteStreamFactory clientStreams;
  ByteStreamFactory serverStreams;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory::HeaderIdBundle headerIds(tableBuilder);
  HttpOverCapnpFactory clientFactory(
      clientStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_3);
  HttpOverCapnpFactory serverFactory(
      serverStreams, headerIds.clone(), HttpOverCapnpFactory::LEVEL_3);
  auto table = tableBuilder.build();

  kj::Maybe<uint64_t> observedLength;
  RecordedRequestInline recorded;
  auto rawServer = serverFactory.kjToCapnp(
      kj::heap<EchoKjHttpService>(*table, observedLength));
  auto spyServer = kj::heap<SpyRequestInlineServer>(kj::mv(rawServer), recorded);

  TwoPartyClient serverRpc(*pipe.ends[1], kj::mv(spyServer), rpc::twoparty::Side::SERVER);
  TwoPartyClient clientRpc(*pipe.ends[0]);
  auto clientService = clientFactory.capnpToKj(
      clientRpc.bootstrap().castAs<capnp::HttpService>());

  // Send the first request over the unresolved bootstrap capability.
  auto payload = "rpc-first-inlined"_kj;
  TestSyncRequestBody body(payload.asBytes(), payload.size());
  CaptureResponse resp;
  clientService->request(
      kj::HttpMethod::POST, "/rpc", kj::HttpHeaders(*table), body, resp).wait(waitScope);
  KJ_EXPECT(recorded.hasInlineBody);
  KJ_EXPECT(recorded.inlineBody == payload);
  KJ_EXPECT(!recorded.returnedRequestBodyStream);
  KJ_EXPECT(observedLength == payload.size());
  KJ_EXPECT(KJ_ASSERT_NONNULL(resp.bodyRead).wait(waitScope) == payload);

  // Queue a request before any upload bytes are available. An absent inlineBody alone would
  // not catch a discarded allocation still occupying 16 KiB in the serialized RPC message.
  constexpr auto limit = HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE;
  auto upload = kj::newOneWayPipe(uint64_t(limit));
  CaptureResponse streamed;
  auto pending = clientService->request(
      kj::HttpMethod::POST, "/stream", kj::HttpHeaders(*table), *upload.in, streamed);
  KJ_EXPECT(clientRpc.getCurrentQueueSize() > 0);
  KJ_EXPECT(clientRpc.getCurrentQueueSize() < limit);
  auto data = kj::str(kj::repeat('x', limit));
  auto write = upload.out->write(data.asBytes());
  pending.wait(waitScope);
  write.wait(waitScope);
  KJ_EXPECT(!recorded.hasInlineBody);
  KJ_EXPECT(KJ_ASSERT_NONNULL(streamed.bodyRead).wait(waitScope) == data);

  // EOF differs from a blocked read: send just the prefix (even if empty) and preserve the
  // declared length so the receiver detects premature EOF.
  for (auto prefix: {"abc"_kj, ""_kj}) {
    TestSyncRequestBody truncated(prefix.asBytes(), limit);
    CaptureResponse unused;
    auto call = clientService->request(
        kj::HttpMethod::POST, "/short", kj::HttpHeaders(*table), truncated, unused);
    KJ_EXPECT(clientRpc.getCurrentQueueSize() < limit);
    KJ_EXPECT_THROW_MESSAGE("ended prematurely", call.wait(waitScope));
    KJ_EXPECT(recorded.hasInlineBody);
    KJ_EXPECT(recorded.inlineBody == prefix);
    KJ_EXPECT(recorded.fixedSize == limit);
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

      auto message = clientWs->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::String>());
      KJ_EXPECT(message.get<kj::String>() == "message before overload");
      send.wait(waitScope);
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

}  // namespace
}  // namespace capnp
