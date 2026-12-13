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
  // Records the `maxResponseForm` and `supportsRawWebSocket` of the request it gets, and answers
  // 204.

public:
  AnnouncementRecordingServer(kj::Maybe<uint8_t>& maxResponseForm,
                              kj::Maybe<bool>& supportsRawWebSocket)
      : maxResponseForm(maxResponseForm), supportsRawWebSocket(supportsRawWebSocket) {}

  kj::Promise<void> request(RequestContext context) override {
    auto params = context.getParams();
    auto request = params.getRequest();
    maxResponseForm = request.getMaxResponseForm();
    supportsRawWebSocket = request.getSupportsRawWebSocket();
    auto req = params.getContext().startResponseRequest();
    auto response = req.initResponse();
    response.setStatusCode(204);
    response.getBodySize().setFixed(0);
    return req.send().ignoreResult();
  }

private:
  kj::Maybe<uint8_t>& maxResponseForm;
  kj::Maybe<bool>& supportsRawWebSocket;
};

KJ_TEST("HTTP-over-Cap'n-Proto client announces the response forms it reads at every level") {
  for (auto level: { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3,
                     HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_5 }) {
    KJ_CONTEXT(static_cast<uint>(level));
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory factory(streamFactory, tableBuilder, level);
    auto headerTable = tableBuilder.build();

    kj::Maybe<uint8_t> announced;
    kj::Maybe<bool> rawWs;
    auto service = factory.capnpToKj(kj::heap<AnnouncementRecordingServer>(announced, rawWs));
    auto client = kj::newHttpClient(*service);
    auto response = client->request(kj::HttpMethod::GET, "/", kj::HttpHeaders(*headerTable))
        .response.wait(waitScope);
    KJ_EXPECT(response.statusCode == 204);
    KJ_EXPECT(KJ_ASSERT_NONNULL(announced) == HIGHEST_RESPONSE_FORM);
    KJ_EXPECT(KJ_ASSERT_NONNULL(rawWs));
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

KJ_TEST("HTTP-over-Cap'n-Proto E2E at LEVEL_5, no path shortening") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_5);
  HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_5);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, factory1, factory2, waitScope);
}

KJ_TEST("HTTP-over-Cap'n-Proto E2E, LEVEL_5 client and LEVEL_2 server") {
  // The request bodies in these steps are read from a connection, so a LEVEL_5 client cannot read
  // them synchronously: it holds each such request for a turn of the event loop and then streams
  // the body. It also takes its responses from startResponse(), which is all a LEVEL_2 server
  // sends.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  ByteStreamFactory streamFactory1;
  ByteStreamFactory streamFactory2;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_5);
  HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, HttpOverCapnpFactory::LEVEL_2);
  auto headerTable = tableBuilder.build();

  runEndToEndTests(timer, *headerTable, clientFactory, serverFactory, waitScope);
}

class RecordingHttpService final: public capnp::HttpService::Server {
  // Records the order in which its calls arrive, and how the body of the last request arrived:
  // inside request(), or through the stream that request() returned. Responds 200 with no body
  // once it has the whole request body. Of a request whose URL does not start with a slash, it
  // only records the place among the calls.

public:
  explicit RecordingHttpService(ByteStreamFactory& streamFactory): streamFactory(streamFactory) {}

  kj::Vector<kj::String> calls;
  // The URL of each request, and "connect" for each connect().

  bool received = false;
  kj::Maybe<uint64_t> declaredSize;
  kj::Maybe<kj::String> inlineBody;
  kj::Maybe<kj::String> streamedBody;

  kj::Vector<kj::String> inlineBodies;
  kj::Vector<kj::String> streamedBodies;
  // Of all requests, as "<url>=<body>": those that arrived inside request(), in the order in
  // which the requests arrived, and those that arrived through the stream.

  kj::Promise<void> request(RequestContext context) override {
    auto request = context.getParams().getRequest();
    calls.add(kj::str(request.getUrl()));
    if (!request.getUrl().startsWith("/")) {
      auto response = context.getParams().getContext().startResponseRequest();
      response.getResponse().setStatusCode(200);
      response.getResponse().getBodySize().setFixed(0);
      co_await response.send();
      co_return;
    }
    received = true;
    declaredSize = kj::none;
    if (request.getBodySize().isFixed()) {
      declaredSize = request.getBodySize().getFixed();
    }
    inlineBody = kj::none;
    streamedBody = kj::none;
    if (request.hasInlineBody()) {
      inlineBody = kj::str(request.getInlineBody().asChars());
      inlineBodies.add(kj::str(request.getUrl(), "=", request.getInlineBody().asChars()));
    } else if (declaredSize.orDefault(1) != 0) {
      auto pipe = kj::newOneWayPipe();
      auto cap = streamFactory.kjToCapnp(kj::mv(pipe.out));
      PipelineBuilder<RequestResults> pipeline;
      pipeline.setRequestBody(kj::cp(cap));
      context.setPipeline(pipeline.build());
      context.getResults().setRequestBody(kj::mv(cap));
      auto url = kj::str(request.getUrl());
      auto body = co_await pipe.in->readAllText();
      streamedBodies.add(kj::str(url, "=", body));
      streamedBody = kj::mv(body);
    }

    auto response = context.getParams().getContext().startResponseRequest();
    response.getResponse().setStatusCode(200);
    response.getResponse().getBodySize().setFixed(0);
    co_await response.send();
  }

  kj::Promise<void> connect(ConnectContext context) override {
    calls.add(kj::str("connect"));
    return kj::READY_NOW;
  }

private:
  ByteStreamFactory& streamFactory;
};

struct InlineRequestBodyTest {
  // One POST through capnpToKj() to a RecordingHttpService, made the way an HttpClient makes it:
  // the request is started first, and its body is written afterwards.

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope;
  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory;
  kj::Own<kj::HttpHeaderTable> headerTable;
  RecordingHttpService* recorded = nullptr;
  // Keeps `recorded` alive.
  capnp::HttpService::Client server = nullptr;
  kj::Own<kj::HttpService> service;
  kj::Own<kj::HttpClient> client;
  kj::Own<kj::AsyncOutputStream> body;
  kj::Promise<void> done = nullptr;

  InlineRequestBodyTest(HttpOverCapnpFactory::OptimizationLevel level,
                        kj::Maybe<uint64_t> declaredSize)
      : waitScope(eventLoop), factory(streamFactory, tableBuilder, level),
        headerTable(tableBuilder.build()) {
    auto recording = kj::heap<RecordingHttpService>(streamFactory);
    recorded = recording;
    server = kj::mv(recording);
    service = factory.capnpToKj(server);
    client = kj::newHttpClient(*service);

    auto request = client->request(
        kj::HttpMethod::POST, "/", kj::HttpHeaders(*headerTable), declaredSize);
    body = kj::mv(request.body);
    done = request.response.then([](kj::HttpClient::Response&& response) {
      KJ_EXPECT(response.statusCode == 200);
    }).eagerlyEvaluate(nullptr);
  }

  void write(kj::StringPtr text) {
    writes.add(body->write(text.asBytes()).eagerlyEvaluate(nullptr));
  }

  void finish() {
    // Waits for the response. A write only finishes once it has been read.
    done.wait(waitScope);
    for (auto& write: writes) {
      write.wait(waitScope);
    }
  }

  kj::Vector<kj::Promise<void>> writes;
};

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 sends a small request body inside request()") {
  {
    InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_5, uint64_t(6));
    test.write("foobar");
    test.finish();

    KJ_ASSERT(test.recorded->received);
    KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
  }

  // The largest body that is sent inline.
  {
    auto limit = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE));
    InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_5, limit.size());
    test.write(limit);
    test.finish();
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == limit);
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 streams a request body that is not ready at once") {
  InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_5, uint64_t(6));
  test.write("foo");

  // Only half of the body can be read one turn of the event loop later, so the head is sent
  // without waiting for the rest.
  test.waitScope.poll();
  KJ_ASSERT(test.recorded->received);
  KJ_EXPECT(test.recorded->inlineBody == kj::none);
  KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));

  test.write("bar");
  test.finish();
  KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
}

KJ_TEST("HTTP-over-Cap'n-Proto does not send inline request bodies below LEVEL_5, above the size "
        "limit, or of unknown size") {
  {
    InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_4, uint64_t(6));
    test.write("foobar");
    test.finish();
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
  }

  {
    auto big = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE + 1));
    InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_5, big.size());
    test.write(big);
    test.finish();
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == big);
  }

  {
    InlineRequestBodyTest test(HttpOverCapnpFactory::LEVEL_5, kj::none);
    test.write("foobar");
    test.waitScope.poll();
    test.body = nullptr;
    test.finish();
    KJ_EXPECT(test.recorded->declaredSize == kj::none);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 streams a request body whose stream fails") {
  // The caller drops the body without writing it. One turn later the read of it throws, and the
  // request goes out as it does at LEVEL_4: with the declared size, without an inline body, and
  // with a stream that the server is left reading.
  for (auto level: {HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_5}) {
    KJ_CONTEXT(level);
    InlineRequestBodyTest test(level, uint64_t(6));
    test.body = nullptr;
    test.waitScope.poll();
    KJ_ASSERT(test.recorded->received);
    KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
  }
}

class ScriptedBody final: public kj::AsyncInputStream {
  // A request body of a declared length whose synchronous reads do what the test tells them to.
  // Reads that wait work, except on a stream that fails.

public:
  enum SyncRead { READY, NEVER, FAILS };

  ScriptedBody(uint64_t declaredLength, kj::StringPtr content, SyncRead syncRead)
      : declaredLength(declaredLength), content(content.asBytes()), syncRead(syncRead) {}

  uint asyncReads = 0;

  kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<byte> buffer, size_t minBytes) override {
    switch (syncRead) {
      case READY: return readNow(buffer);
      case NEVER: return kj::none;
      case FAILS: break;
    }
    KJ_FAIL_REQUIRE("the body's stream failed");
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    ++asyncReads;
    if (syncRead == FAILS) {
      return KJ_EXCEPTION(FAILED, "the body's stream failed");
    }
    return readNow(kj::arrayPtr(reinterpret_cast<byte*>(buffer), maxBytes));
  }

  kj::Maybe<uint64_t> tryGetLength() override {
    return declaredLength;
  }

private:
  uint64_t declaredLength;
  kj::ArrayPtr<const byte> content;  // what has not been read yet
  SyncRead syncRead;

  size_t readNow(kj::ArrayPtr<byte> buffer) {
    size_t n = kj::min(buffer.size(), content.size());
    buffer.write(content.first(n));
    content = content.slice(n, content.size());
    return n;
  }
};

class DiscardingResponse final: public kj::HttpService::Response {
public:
  kj::Own<kj::AsyncOutputStream> send(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize) override {
    return kj::heap<kj::NullStream>();
  }

  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
    KJ_UNIMPLEMENTED("test");
  }
};

struct IgnoringConnectResponse final: public kj::HttpService::ConnectResponse {
  void accept(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers) override {}
  kj::Own<kj::AsyncOutputStream> reject(
      uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize) override {
    return kj::heap<kj::NullStream>();
  }
};

struct SentRequestTest {
  // Requests made on capnpToKj() itself to a RecordingHttpService, each with the body stream
  // that the test gives it.

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope;
  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory;
  kj::Own<kj::HttpHeaderTable> headerTable;
  kj::HttpHeaders headers;
  RecordingHttpService* recorded = nullptr;
  // Keeps `recorded` alive.
  capnp::HttpService::Client server = nullptr;
  kj::Own<kj::HttpService> service;
  kj::NullStream noBody;
  DiscardingResponse response;
  kj::Vector<kj::Promise<void>> marks;

  explicit SentRequestTest(HttpOverCapnpFactory::OptimizationLevel level)
      : waitScope(eventLoop), factory(streamFactory, tableBuilder, level),
        headerTable(tableBuilder.build()), headers(*headerTable) {
    auto recording = kj::heap<RecordingHttpService>(streamFactory);
    recorded = recording;
    server = kj::mv(recording);
    service = factory.capnpToKj(server);
  }

  kj::Promise<void> post(kj::StringPtr url, kj::AsyncInputStream& body) {
    return service->request(kj::HttpMethod::POST, url, headers, body, response);
  }

  kj::Promise<void> get(kj::StringPtr url) {
    return service->request(kj::HttpMethod::GET, url, headers, noBody, response);
  }

  kj::Promise<void> connect(kj::AsyncIoStream& connection,
                            kj::HttpService::ConnectResponse& tunnel) {
    return service->connect("example.org", headers, connection, tunnel, {});
  }

  void mark(kj::StringPtr name) {
    // Makes a call on the server itself, now. The server receives calls in the order in which
    // they were made, so order() shows which requests had been sent by this point, and which
    // were waiting a turn of the event loop.

    auto req = server.requestRequest();
    auto httpReq = req.initRequest();
    httpReq.setMethod(capnp::HttpMethod::GET);
    httpReq.setUrl(name);
    httpReq.getBodySize().setFixed(0);
    req.setContext(kj::heap<RecordingClientRequestContext>(streamFactory));
    marks.add(req.send().ignoreResult().eagerlyEvaluate(nullptr));
  }

  kj::String order() {
    // The URLs of the requests and the names of the marks, in the order in which their calls
    // were made.

    for (auto& mark: marks) {
      mark.wait(waitScope);
    }
    marks.clear();
    return kj::strArray(recorded->calls, " ");
  }
};

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 sends a request body that is readable at once without "
        "waiting") {
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    auto write = pipe.out->write("foobar"_kjb).eagerlyEvaluate(nullptr);
    auto done = test.post("/", *pipe.in);
    test.mark("sent");

    done.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
    KJ_EXPECT(test.order() == "/ sent");
  }

  // A body that ends before its declared size is sent as far as it goes.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    ScriptedBody body(6, "foo", ScriptedBody::READY);
    auto done = test.post("/", body);
    test.mark("sent");

    done.wait(test.waitScope);
    KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foo");
    KJ_EXPECT(body.asyncReads == 0);
    KJ_EXPECT(test.order() == "/ sent");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 waits one turn of the event loop for a request body") {
  // Written by an event that is already queued when the request is made, so before the turn is
  // over.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    kj::Promise<void> write = nullptr;
    auto queued = kj::evalLater([&]() {
      write = pipe.out->write("foobar"_kjb);
    }).eagerlyEvaluate(nullptr);
    auto done = test.post("/", *pipe.in);
    test.mark("held");

    done.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
    KJ_EXPECT(test.order() == "held /");
  }

  // Written by an event that is queued just after the request is made, so after the turn. The
  // request does not wait for it.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    kj::Promise<void> write = nullptr;
    auto done = test.post("/", *pipe.in);
    test.mark("held");
    auto queued = kj::evalLater([&]() {
      test.mark("one-turn-later");
      write = pipe.out->write("foobar"_kjb);
    }).eagerlyEvaluate(nullptr);

    done.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
    KJ_EXPECT(test.order() == "held / one-turn-later");
  }

  // A stream that can never be read synchronously, as one that is read from a connection.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    ScriptedBody body(6, "foobar", ScriptedBody::NEVER);
    auto done = test.post("/", body);
    test.mark("held");

    done.wait(test.waitScope);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
    KJ_EXPECT(test.order() == "held /");
  }

  // Below LEVEL_5, over the size limit and without a known size there is nothing to wait for.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_4);
    ScriptedBody body(6, "foobar", ScriptedBody::NEVER);
    auto done = test.post("/", body);
    test.mark("sent");
    done.wait(test.waitScope);
    KJ_EXPECT(test.order() == "/ sent");
  }
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto big = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE + 1));
    ScriptedBody body(big.size(), big, ScriptedBody::NEVER);
    auto done = test.post("/", body);
    test.mark("sent");
    done.wait(test.waitScope);
    KJ_EXPECT(test.order() == "/ sent");
  }
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe();
    auto done = test.post("/", *pipe.in);
    test.mark("sent");
    pipe.out = nullptr;
    done.wait(test.waitScope);
    KJ_EXPECT(test.order() == "/ sent");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 does not wait for a request body whose stream has failed") {
  SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
  ScriptedBody body(6, "foobar", ScriptedBody::FAILS);
  auto done = test.post("/", body);
  test.mark("sent");

  // The request is sent as one with a streamed body, whose pump then meets the failure.
  KJ_EXPECT(test.order() == "/ sent");
  test.waitScope.poll();
  KJ_EXPECT(test.recorded->declaredSize == uint64_t(6));
  KJ_EXPECT(test.recorded->inlineBody == kj::none);
  KJ_EXPECT(body.asyncReads == 1);
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 sends nothing for a request that is dropped while it "
        "waits for its body") {
  SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
  ScriptedBody body(6, "foobar", ScriptedBody::NEVER);
  {
    auto done = test.post("/", body);
  }

  // The request is no longer there to be flushed, nor to hold back a request made after it.
  test.factory.flushHeldRequests();
  auto after = test.get("/after");
  test.mark("sent");

  after.wait(test.waitScope);
  KJ_EXPECT(test.order() == "/after sent");
  KJ_EXPECT(body.asyncReads == 0);
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 drops one of several requests that are waiting") {
  SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
  ScriptedBody never(6, "foobar", ScriptedBody::NEVER);
  ScriptedBody dropped(6, "foobar", ScriptedBody::NEVER);
  auto a = test.post("/a", never);
  kj::Maybe<kj::Promise<void>> b = test.post("/b", dropped);
  auto c = test.get("/c");
  b = kj::none;
  test.mark("held");

  a.wait(test.waitScope);
  c.wait(test.waitScope);
  KJ_EXPECT(test.order() == "held /a /c");
  KJ_EXPECT(dropped.asyncReads == 0);
}

KJ_TEST("HTTP-over-Cap'n-Proto sends requests in the order in which they were made") {
  // A request whose body becomes readable a turn later, then one without a body.
  for (auto level: {HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_5}) {
    KJ_CONTEXT(level);
    SentRequestTest test(level);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    auto a = test.post("/a", *pipe.in);
    auto write = pipe.out->write("foobar"_kjb).eagerlyEvaluate(nullptr);
    auto b = test.get("/b");

    a.wait(test.waitScope);
    b.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(test.order() == "/a /b");
  }

  // A request that is streamed after its turn, then one whose body is readable at once, one
  // whose body is over the size limit, and one without a body.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    ScriptedBody never(6, "foobar", ScriptedBody::NEVER);
    ScriptedBody ready(6, "foobar", ScriptedBody::READY);
    auto big = kj::str(kj::repeat('x', HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE + 1));
    ScriptedBody bigBody(big.size(), big, ScriptedBody::NEVER);
    auto a = test.post("/a", never);
    auto b = test.post("/b", ready);
    auto c = test.post("/c", bigBody);
    auto d = test.get("/d");
    test.mark("held");

    a.wait(test.waitScope);
    b.wait(test.waitScope);
    c.wait(test.waitScope);
    d.wait(test.waitScope);
    KJ_EXPECT(kj::strArray(test.recorded->inlineBodies, " ") == "/b=foobar");

    // Nothing is waiting any more, so a request is sent as it is made.
    auto e = test.get("/e");
    test.mark("sent");
    e.wait(test.waitScope);
    KJ_EXPECT(test.order() == "held /a /b /c /d /e sent");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 gives each of several requests a turn for its body") {
  // Requests made one after the other without waiting, each with its body written right after it
  // is made. The first waits a turn for its body. The others wait a turn behind it, and send
  // their bodies inline all the same.
  SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
  kj::Vector<kj::Promise<void>> done;
  kj::Vector<kj::Promise<void>> writes;
  kj::Vector<kj::Own<kj::AsyncInputStream>> bodies;
  for (auto url: {"/0"_kj, "/1"_kj, "/2"_kj, "/3"_kj}) {
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    done.add(test.post(url, *pipe.in));
    writes.add(pipe.out->write("foobar"_kjb).attach(kj::mv(pipe.out)).eagerlyEvaluate(nullptr));
    bodies.add(kj::mv(pipe.in));
  }
  test.mark("held");

  for (auto& promise: done) {
    promise.wait(test.waitScope);
  }
  for (auto& write: writes) {
    write.wait(test.waitScope);
  }
  KJ_EXPECT(test.order() == "held /0 /1 /2 /3");
  KJ_EXPECT(kj::strArray(test.recorded->inlineBodies, " ") ==
      "/0=foobar /1=foobar /2=foobar /3=foobar");
  KJ_EXPECT(test.recorded->streamedBodies.empty());
}

KJ_TEST("HTTP-over-Cap'n-Proto flushHeldRequests() sends the requests that are waiting") {
  // Nothing to send, which is always the case below LEVEL_5.
  for (auto level: {HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_5}) {
    KJ_CONTEXT(level);
    SentRequestTest test(level);
    ScriptedBody body(6, "foobar", ScriptedBody::READY);
    auto a = test.post("/a", body);
    test.factory.flushHeldRequests();
    a.wait(test.waitScope);
    KJ_EXPECT(test.order() == "/a");
  }

  // A body that has been written by the time of the flush is sent inside the call.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    auto a = test.post("/a", *pipe.in);
    auto write = pipe.out->write("foobar"_kjb).eagerlyEvaluate(nullptr);
    test.mark("held");
    test.factory.flushHeldRequests();
    test.mark("sent");

    // The request finishes as one that was never held, and its call is not made a second time.
    a.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->inlineBody) == "foobar");
    KJ_EXPECT(test.recorded->streamedBody == kj::none);
    KJ_EXPECT(test.order() == "held /a sent");
  }

  // A body that has not been written by then is streamed, although it is written before the
  // request's turn is over.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    auto pipe = kj::newOneWayPipe(uint64_t(6));
    auto a = test.post("/a", *pipe.in);
    test.factory.flushHeldRequests();
    test.mark("sent");
    auto write = pipe.out->write("foobar"_kjb).eagerlyEvaluate(nullptr);

    a.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(test.recorded->inlineBody == kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(test.recorded->streamedBody) == "foobar");
    KJ_EXPECT(test.order() == "/a sent");
  }

  // Several requests are sent in the order in which they were made: one whose body is never
  // readable without waiting, one whose body is, one whose body is written before the flush, and
  // one without a body. A request made after the flush is sent at once.
  {
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    ScriptedBody never(6, "foobar", ScriptedBody::NEVER);
    ScriptedBody ready(3, "bar", ScriptedBody::READY);
    auto pipe = kj::newOneWayPipe(uint64_t(3));
    auto a = test.post("/a", never);
    auto b = test.post("/b", ready);
    auto c = test.post("/c", *pipe.in);
    auto write = pipe.out->write("baz"_kjb).eagerlyEvaluate(nullptr);
    auto d = test.get("/d");
    test.mark("held");
    test.factory.flushHeldRequests();
    test.mark("flushed");
    auto e = test.get("/e");
    test.mark("sent");

    a.wait(test.waitScope);
    b.wait(test.waitScope);
    c.wait(test.waitScope);
    d.wait(test.waitScope);
    e.wait(test.waitScope);
    write.wait(test.waitScope);
    KJ_EXPECT(kj::strArray(test.recorded->streamedBodies, " ") == "/a=foobar");
    KJ_EXPECT(kj::strArray(test.recorded->inlineBodies, " ") == "/b=bar /c=baz");
    KJ_EXPECT(test.order() == "held /a /b /c /d flushed /e sent");
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto connect() sends the requests that are waiting first") {
  SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
  ScriptedBody never(6, "foobar", ScriptedBody::NEVER);
  auto connection = kj::newTwoWayPipe();
  IgnoringConnectResponse tunnel;
  auto a = test.post("/a", never);
  auto b = test.get("/b");
  test.mark("held");
  auto c = test.connect(*connection.ends[0], tunnel);
  test.mark("connected");
  auto d = test.get("/d");
  test.mark("sent");

  a.wait(test.waitScope);
  b.wait(test.waitScope);
  c.wait(test.waitScope);
  d.wait(test.waitScope);
  KJ_EXPECT(test.order() == "held /a /b connect connected /d sent");
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 cancels a flushed request that is dropped") {
  // Dropped before the turn that it was waiting for, or after it: the call that the flush made
  // is canceled either way, as that of any request that is dropped.
  for (bool pollFirst: {false, true}) {
    KJ_CONTEXT(pollFirst);
    SentRequestTest test(HttpOverCapnpFactory::LEVEL_5);
    ScriptedBody never(6, "foo", ScriptedBody::NEVER);
    {
      auto a = test.post("/a", never);
      test.factory.flushHeldRequests();
      if (pollFirst) {
        test.waitScope.poll();
      }
    }

    // A request made afterwards is not held back, and completes. The canceled call was made
    // before it, and reached the server unless it was canceled in the turn in which it was made.
    auto b = test.get("/b");
    test.mark("sent");
    b.wait(test.waitScope);
    KJ_EXPECT(test.order() == (pollFirst ? "/a /b sent"_kj : "/b sent"_kj));
  }
}

class BodyReadingService final: public kj::HttpService {
  // Reads up to `bytesToRead` bytes of the request body it is given, records them or how reading
  // them failed, and responds 200.

public:
  BodyReadingService(const kj::HttpHeaderTable& headerTable, size_t bytesToRead)
      : headerTable(headerTable), bytesToRead(bytesToRead) {}

  kj::Maybe<uint64_t> length;
  kj::Maybe<kj::String> body;
  kj::Maybe<kj::Exception> failure;

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    length = requestBody.tryGetLength();
    try {
      auto buffer = kj::heapArray<char>(bytesToRead);
      size_t n = bytesToRead == 0 ? 0 : co_await requestBody.read(buffer.asBytes(), bytesToRead);
      body = kj::str(buffer.first(n));
    } catch (...) {
      failure = kj::getCaughtExceptionAsKj();
    }
    response.send(200, "OK", kj::HttpHeaders(headerTable), uint64_t(0));
  }

private:
  const kj::HttpHeaderTable& headerTable;
  size_t bytesToRead;
};

struct ReceivedInlineRequestBodyTest {
  // One request sent to a BodyReadingService through kjToCapnp(), with `inlineBody` as its
  // body and `declaredSize` as the size it declares, unknown if none.

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope;
  ByteStreamFactory streamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory factory;
  kj::Own<kj::HttpHeaderTable> headerTable;
  BodyReadingService* service = nullptr;
  // Keeps `service` alive.
  capnp::HttpService::Client server = nullptr;
  RecordingClientRequestContext* context = nullptr;
  capnp::HttpService::ClientRequestContext::Client contextClient = nullptr;
  // Keeps `context` alive after the service has finished and dropped its reference.
  kj::Maybe<capnp::Response<capnp::HttpService::RequestResults>> results;
  // Set once `done` resolves.
  kj::Promise<void> done = nullptr;

  ReceivedInlineRequestBodyTest(HttpOverCapnpFactory::OptimizationLevel level,
                                kj::Maybe<uint64_t> declaredSize, kj::StringPtr inlineBody,
                                size_t bytesToRead)
      : waitScope(eventLoop), factory(streamFactory, tableBuilder, level),
        headerTable(tableBuilder.build()) {
    auto ownService = kj::heap<BodyReadingService>(*headerTable, bytesToRead);
    service = ownService;
    server = factory.kjToCapnp(kj::mv(ownService));

    auto req = server.requestRequest();
    auto httpReq = req.initRequest();
    httpReq.setMethod(capnp::HttpMethod::POST);
    httpReq.setUrl("/");
    KJ_IF_SOME(size, declaredSize) {
      httpReq.getBodySize().setFixed(size);
    } else {
      httpReq.getBodySize().setUnknown();
    }
    httpReq.setInlineBody(inlineBody.asBytes());
    httpReq.setMaxResponseForm(HIGHEST_RESPONSE_FORM);
    auto ownContext = kj::heap<RecordingClientRequestContext>(streamFactory);
    context = ownContext;
    contextClient = kj::mv(ownContext);
    req.setContext(contextClient);
    done = req.send().then([this](capnp::Response<capnp::HttpService::RequestResults>&& r) {
      results = kj::mv(r);
    }).eagerlyEvaluate(nullptr);
  }

  void finish() {
    // Waits for the call to return. A receiver that expected a stream would never get there.
    KJ_ASSERT(done.poll(waitScope), "the request is waiting for a body that is not coming");
    done.wait(waitScope);
    waitScope.poll();
  }

  void expectAnswered(HttpOverCapnpFactory::OptimizationLevel level) {
    // The call returned no stream to write the body to. At LEVEL_3 and above the response came
    // back in the results too, so the whole request took one call and its return.
    auto& r = KJ_ASSERT_NONNULL(results);
    KJ_EXPECT(!r.hasRequestBody());
    if (level >= HttpOverCapnpFactory::LEVEL_3) {
      KJ_EXPECT(r.getResponse().getStatusCode() == 200);
      KJ_EXPECT(!context->started);
    } else {
      KJ_EXPECT(!r.hasResponse());
      KJ_EXPECT(context->started);
    }
  }
};

const HttpOverCapnpFactory::OptimizationLevel ALL_LEVELS[] = {
  HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_3,
  HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_5,
};

KJ_TEST("HTTP-over-Cap'n-Proto delivers a request body that arrives inside request()") {
  // Receiving does not depend on the receiver's own level.
  for (auto level: ALL_LEVELS) {
    KJ_CONTEXT(level);

    {
      ReceivedInlineRequestBodyTest test(level, uint64_t(6), "foobar", 6);
      test.finish();
      KJ_EXPECT(test.service->length == uint64_t(6));
      KJ_EXPECT(KJ_ASSERT_NONNULL(test.service->body) == "foobar");
      test.expectAnswered(level);
    }

    // The application reads part of the body, or none of it.
    {
      ReceivedInlineRequestBodyTest test(level, uint64_t(6), "foobar", 3);
      test.finish();
      KJ_EXPECT(KJ_ASSERT_NONNULL(test.service->body) == "foo");
      test.expectAnswered(level);
    }
    {
      ReceivedInlineRequestBodyTest test(level, uint64_t(6), "foobar", 0);
      test.finish();
      KJ_EXPECT(test.service->length == uint64_t(6));
      test.expectAnswered(level);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto reports a request body inside request() that ends early") {
  for (auto level: ALL_LEVELS) {
    KJ_CONTEXT(level);

    // The request declares six bytes and carries three, or none.
    for (auto inlineBody: {"foo"_kj, ""_kj}) {
      KJ_CONTEXT(inlineBody);
      ReceivedInlineRequestBodyTest test(level, uint64_t(6), inlineBody, 6);
      test.finish();
      KJ_EXPECT(test.service->length == uint64_t(6));
      KJ_EXPECT(test.service->body == kj::none);
      auto& failure = KJ_ASSERT_NONNULL(test.service->failure);
      KJ_EXPECT(failure.getType() == kj::Exception::Type::DISCONNECTED);
      KJ_EXPECT(failure.getDescription().contains("request body ended before its declared size"),
          failure);
      test.expectAnswered(level);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto forwards what there is of a request body inside request() that "
        "ends early") {
  // An intermediary is sent a request that declares six bytes and carries three inside the
  // call, and passes it on. The server behind it reads those three bytes, as it does when the
  // body is streamed all the way, and learns that the body ended early when it reads on.
  for (auto level: ALL_LEVELS) {
    for (size_t bytesToRead: {3, 6}) {
      KJ_CONTEXT(level, bytesToRead);
      kj::EventLoop eventLoop;
      kj::WaitScope waitScope(eventLoop);
      ByteStreamFactory streamFactory;
      kj::HttpHeaderTable::Builder tableBuilder;
      HttpOverCapnpFactory factory(streamFactory, tableBuilder, level);
      auto headerTable = tableBuilder.build();

      auto ownService = kj::heap<BodyReadingService>(*headerTable, bytesToRead);
      auto& service = *ownService;
      auto intermediary = factory.kjToCapnp(factory.capnpToKj(factory.kjToCapnp(kj::mv(ownService))));

      auto req = intermediary.requestRequest();
      auto httpReq = req.initRequest();
      httpReq.setMethod(capnp::HttpMethod::POST);
      httpReq.setUrl("/");
      httpReq.getBodySize().setFixed(6);
      httpReq.setInlineBody("foo"_kjb);
      httpReq.setMaxResponseForm(HIGHEST_RESPONSE_FORM);
      capnp::HttpService::ClientRequestContext::Client context =
          kj::heap<RecordingClientRequestContext>(streamFactory);
      req.setContext(context);
      req.send().wait(waitScope);

      if (bytesToRead == 3) {
        KJ_EXPECT(service.failure == kj::none, service.failure);
        KJ_EXPECT(KJ_ASSERT_NONNULL(service.body) == "foo");
      } else {
        KJ_EXPECT(service.body == kj::none);
        KJ_EXPECT(KJ_ASSERT_NONNULL(service.failure).getType() ==
            kj::Exception::Type::DISCONNECTED);
      }
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto rejects a request whose inline body breaks the rules") {
  for (auto level: ALL_LEVELS) {
    KJ_CONTEXT(level);

    // No declared size. The sender is not going to write to a stream, so the request must not
    // be left waiting for one.
    {
      ReceivedInlineRequestBodyTest test(level, kj::none, "foobar", 6);
      KJ_ASSERT(test.done.poll(test.waitScope),
          "the request is waiting for a body that is not coming");
      KJ_EXPECT_THROW_MESSAGE("a request with inlineBody must declare a fixed bodySize",
          test.done.wait(test.waitScope));
      KJ_EXPECT(test.service->length == kj::none);
    }

    // Longer than the declared size.
    {
      ReceivedInlineRequestBodyTest test(level, uint64_t(3), "foobar", 3);
      KJ_ASSERT(test.done.poll(test.waitScope));
      KJ_EXPECT_THROW_MESSAGE("inlineBody is longer than the declared bodySize",
          test.done.wait(test.waitScope));
      KJ_EXPECT(test.service->body == kj::none);
    }
  }
}

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_5 client to a server at every level") {
  // The body goes inline from a LEVEL_5 client whatever the server's level, and reaches the
  // application as the body of the request.
  for (auto level: ALL_LEVELS) {
    KJ_CONTEXT(level);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);
    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory clientFactory(
        streamFactory1, tableBuilder, HttpOverCapnpFactory::LEVEL_5);
    HttpOverCapnpFactory serverFactory(streamFactory2, tableBuilder, level);
    auto headerTable = tableBuilder.build();

    auto ownService = kj::heap<BodyReadingService>(*headerTable, 6);
    auto& service = *ownService;
    auto front = clientFactory.capnpToKj(serverFactory.kjToCapnp(kj::mv(ownService)));
    auto client = kj::newHttpClient(*front);

    auto request = client->request(
        kj::HttpMethod::POST, "/", kj::HttpHeaders(*headerTable), uint64_t(6));
    auto write = request.body->write("foobar"_kjb).eagerlyEvaluate(nullptr);
    auto response = request.response.wait(waitScope);
    write.wait(waitScope);
    KJ_EXPECT(response.statusCode == 200);
    KJ_EXPECT(service.length == uint64_t(6));
    KJ_EXPECT(KJ_ASSERT_NONNULL(service.body) == "foobar");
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
        send.wait(waitScope);
        KJ_ASSERT(message.is<kj::String>());
        KJ_EXPECT(message.get<kj::String>() == "message before overload");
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
  for (auto level: {HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_4}) {
    KJ_CONTEXT(static_cast<uint>(level));
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory factory1(streamFactory1, tableBuilder, level);
    HttpOverCapnpFactory factory2(streamFactory2, tableBuilder, level);
    auto headerTable = tableBuilder.build();

    runWebSocketOverloadTest(
        *headerTable, factory1, factory2, waitScope, level >= HttpOverCapnpFactory::LEVEL_4);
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

KJ_TEST("HTTP-over-Cap'n Proto WebSocket LEVEL_2, LEVEL_3, and LEVEL_4 interoperability") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  struct LevelPair {
    HttpOverCapnpFactory::OptimizationLevel clientLevel;
    HttpOverCapnpFactory::OptimizationLevel serverLevel;
  };
  LevelPair pairs[] = {
    { HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_4 },
    { HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_3 },
    { HttpOverCapnpFactory::LEVEL_3, HttpOverCapnpFactory::LEVEL_4 },
    { HttpOverCapnpFactory::LEVEL_4, HttpOverCapnpFactory::LEVEL_2 },
    { HttpOverCapnpFactory::LEVEL_2, HttpOverCapnpFactory::LEVEL_4 },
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
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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
        clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
    HttpOverCapnpFactory serverFactory(
        serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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
#endif  // KJ_HAS_ZLIB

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
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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
        streamFactoryFront, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
    HttpOverCapnpFactory factoryMid(
        streamFactoryMid, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
    HttpOverCapnpFactory factoryBack(
        streamFactoryBack, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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

KJ_TEST("HTTP-over-Cap'n-Proto LEVEL_4 only uses startRawWebSocket() when the request announces it") {
  enum class WebSocketMethod { NONE, LEGACY, RAW };

  class RecordingContext final: public capnp::HttpService::ClientRequestContext::Server {
  public:
    RecordingContext(WebSocketMethod& called, ByteStreamFactory& streamFactory)
        : called(called), streamFactory(streamFactory) {}

    kj::Promise<void> startWebSocket(StartWebSocketContext context) override {
      called = WebSocketMethod::LEGACY;
      return kj::READY_NOW;
    }

    kj::Promise<void> startRawWebSocket(StartRawWebSocketContext context) override {
      called = WebSocketMethod::RAW;
      context.getResults().setDown(streamFactory.kjToCapnp(kj::heap<kj::NullStream>()));
      return kj::READY_NOW;
    }

  private:
    WebSocketMethod& called;
    ByteStreamFactory& streamFactory;
  };

  struct Case {
    HttpOverCapnpFactory::OptimizationLevel serverLevel;
    bool announceRawWebSocket;
    WebSocketMethod expected;
  };

  Case cases[] = {
    { HttpOverCapnpFactory::LEVEL_4, true, WebSocketMethod::RAW },
    { HttpOverCapnpFactory::LEVEL_4, false, WebSocketMethod::LEGACY },
    { HttpOverCapnpFactory::LEVEL_3, true, WebSocketMethod::LEGACY },
    { HttpOverCapnpFactory::LEVEL_2, true, WebSocketMethod::LEGACY },
  };

  for (auto testCase: cases) {
    KJ_CONTEXT(static_cast<uint>(testCase.serverLevel), testCase.announceRawWebSocket);
    kj::EventLoop eventLoop;
    kj::WaitScope waitScope(eventLoop);

    ByteStreamFactory streamFactory1;
    ByteStreamFactory streamFactory2;
    kj::HttpHeaderTable::Builder tableBuilder;
    HttpOverCapnpFactory serverFactory(streamFactory1, tableBuilder, testCase.serverLevel);
    auto headerTable = tableBuilder.build();

    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();
    auto service = serverFactory.kjToCapnp(kj::heap<WebSocketAccepter>(
        *headerTable, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise)));

    WebSocketMethod called = WebSocketMethod::NONE;
    auto req = service.requestRequest();
    auto metadata = req.initRequest();
    metadata.setMethod(capnp::HttpMethod::GET);
    metadata.setUrl("/ws");
    metadata.getBodySize().setFixed(0);
    metadata.setSupportsRawWebSocket(testCase.announceRawWebSocket);
    req.setContext(kj::heap<RecordingContext>(called, streamFactory2));

    auto call = req.send();
    auto serverWs = wsPaf.promise.wait(waitScope);
    waitScope.poll();
    KJ_EXPECT(called == testCase.expected);

    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    call.wait(waitScope);
  }
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket propagates client request cancellation over RPC") {
  // Canceling the client's HttpService::request() over a real TwoPartyClient RPC connection must
  // reject AbortableByteStream::shortenPath() so the remote server's whenAborted() resolves.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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

  // Cancel the client's HttpService::request() directly (without closing the WebSocket).
  requestTask = kj::READY_NOW;
  serverAborted.wait(waitScope);

  clientWs = nullptr;
  serverWs = nullptr;
  donePaf.fulfiller->fulfill();
}

KJ_TEST("HTTP-over-Cap'n Proto raw WebSocket abort during in-flight I/O is safe") {
  // Regression test for UAFs in ByteStreamIoStream::abortRead() and shutdownWrite() when an
  // in-flight read/pump or write/pump is active on the stream at the moment abort() runs.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);

  ByteStreamFactory clientStreamFactory;
  ByteStreamFactory serverStreamFactory;
  kj::HttpHeaderTable::Builder tableBuilder;
  HttpOverCapnpFactory clientFactory(
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
  HttpOverCapnpFactory serverFactory(
      serverStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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

  // Start both an in-flight read and an in-flight write on serverWs, then abort serverWs directly
  // while both promises are still alive.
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
  // Verifies that RawWebSocketDownStream does not mark the stream cleanly closed as soon as a
  // Close frame is written: if a truncated frame follows before `down` closes, the disconnect
  // must be reported as abnormal.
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

      // Valid empty Close frame (FIN=1, opcode=8, len=0), followed by a truncated text frame
      // header+partial payload (10-byte text frame with only 2 payload bytes).
      static constexpr byte closeFrame[] = { 0x88, 0x00 };
      static constexpr byte partialFrame[] = { 0x81, 0x0a, 'h', 'i' };
      co_await down->write(kj::arrayPtr(closeFrame, sizeof(closeFrame)));
      co_await down->write(kj::arrayPtr(partialFrame, sizeof(partialFrame)));
      writtenFulfiller->fulfill();
      co_await finishPromise;
      // Drop `down` without completing the second frame.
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
      clientStreamFactory, tableBuilder, HttpOverCapnpFactory::LEVEL_4);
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
  // The client must see an abnormal abort because the stream ended mid-frame after Close.
  KJ_EXPECT_THROW(DISCONNECTED, recvAfterClose.wait(waitScope));
  clientAborted.wait(waitScope);

  clientWs = nullptr;
  client = nullptr;
  listenTask.catch_([](kj::Exception&&) {}).wait(waitScope);
}

}  // namespace
}  // namespace capnp
