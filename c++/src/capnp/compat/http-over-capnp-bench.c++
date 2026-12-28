// Copyright (c) 2022 Cloudflare, Inc. and contributors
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


#include <benchmark/benchmark.h>
#include "http-over-capnp.h"
#include <kj/compat/http.h>
#include <kj/async.h>
#include <kj/debug.h>
#include <capnp/rpc-twoparty.h>
#include <stdlib.h>


#if KJ_BENCHMARK_MALLOC
#include <dlfcn.h>
#endif

// =======================================================================================
// Metrics-gathering
//
// TODO(cleanup): Generalize for other benchmarks?

static size_t globalMallocCount = 0;
static size_t globalMallocBytes = 0;

#if KJ_BENCHMARK_MALLOC
// If KJ_BENCHMARK_MALLOC is defined then we are instructed to override malloc() in order to
// measure total allocations. We are careful only to define this when the build is set up in a
// way that this won't cause build failures (e.g., we must not be statically linking a malloc
// implementation).

extern "C" {

void* malloc(size_t size) {
  typedef void* Malloc(size_t);
  static Malloc* realMalloc = reinterpret_cast<Malloc*>(dlsym(RTLD_NEXT, "malloc"));

  ++globalMallocCount;
  globalMallocBytes += size;
  return realMalloc(size);
}

}  // extern "C"

#endif  // KJ_BENCHMARK_MALLOC

class Metrics {
public:
  Metrics()
      : startMallocCount(globalMallocCount), startMallocBytes(globalMallocBytes),
        upBandwidth(0), downBandwidth(0),
        clientReadCount(0), clientWriteCount(0),
        serverReadCount(0), serverWriteCount(0) {}
  ~Metrics() noexcept(false) {
  #if KJ_BENCHMARK_MALLOC
    size_t mallocCount = globalMallocCount - startMallocCount;
    size_t mallocBytes = globalMallocBytes - startMallocBytes;
    KJ_LOG(WARNING, mallocCount, mallocBytes);
  #endif

    if (hadStreamPair) {
      KJ_LOG(WARNING, upBandwidth, downBandwidth,
          clientReadCount, clientWriteCount, serverReadCount, serverWriteCount);
    }
  }

  enum Side { CLIENT, SERVER };

  class StreamWrapper final: public kj::AsyncIoStream {
    // Wrap a stream and count metrics.

  public:
    StreamWrapper(Metrics& metrics, kj::AsyncIoStream& inner, Side side)
        : metrics(metrics), inner(inner), side(side) {}

    ~StreamWrapper() noexcept(false) {
      switch (side) {
        case CLIENT:
          metrics.clientReadCount += readCount;
          metrics.clientWriteCount += writeCount;
          metrics.upBandwidth += writeBytes;
          metrics.downBandwidth += readBytes;
          break;
        case SERVER:
          metrics.serverReadCount += readCount;
          metrics.serverWriteCount += writeCount;
          break;
      }
    }

    kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      return inner.tryRead(buffer, minBytes, maxBytes)
          .then([this](size_t n) {
        ++readCount;
        readBytes += n;
        return n;
      });
    }

    kj::Maybe<uint64_t> tryGetLength() override {
      return inner.tryGetLength();
    }

    kj::Promise<void> write(kj::ArrayPtr<const kj::byte> buffer)  override {
      ++writeCount;
      writeBytes += buffer.size();
      return inner.write(buffer);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const kj::byte>> pieces) override {
      ++writeCount;
      for (auto& piece: pieces) {
        writeBytes += piece.size();
      }
      return inner.write(pieces);
    }

    kj::Promise<uint64_t> pumpTo(
        kj::AsyncOutputStream& output, uint64_t amount = kj::maxValue) override {
      // Our benchmarks don't depend on this currently. If they do we need to think about how to
      // apply it.
      KJ_UNIMPLEMENTED("pump metrics");
    }
    kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
        AsyncInputStream& input, uint64_t amount = kj::maxValue) override {
      // Our benchmarks don't depend on this currently. If they do we need to think about how to
      // apply it.
      KJ_UNIMPLEMENTED("pump metrics");
    }

    kj::Promise<void> whenWriteDisconnected() override {
      return inner.whenWriteDisconnected();
    }

    void shutdownWrite() override {
      inner.shutdownWrite();
    }
    void abortRead() override {
      inner.abortRead();
    }

  private:
    Metrics& metrics;
    kj::AsyncIoStream& inner;
    Side side;

    size_t readCount = 0;
    size_t readBytes = 0;
    size_t writeCount = 0;
    size_t writeBytes = 0;
  };

  struct StreamPair {
    kj::TwoWayPipe pipe;
    StreamWrapper client;
    StreamWrapper server;

    StreamPair(Metrics& metrics)
        : pipe(kj::newTwoWayPipe()),
          client(metrics, *pipe.ends[0], CLIENT),
          server(metrics, *pipe.ends[1], SERVER) {
      metrics.hadStreamPair = true;
    }
  };

private:
  size_t startMallocCount KJ_UNUSED;
  size_t startMallocBytes KJ_UNUSED;
  size_t upBandwidth;
  size_t downBandwidth;
  size_t clientReadCount;
  size_t clientWriteCount;
  size_t serverReadCount;
  size_t serverWriteCount;

  bool hadStreamPair = false;
};

// =======================================================================================

static constexpr auto HELLO_WORLD = "Hello, world!"_kj;

class NullInputStream final: public kj::AsyncInputStream {
public:
  NullInputStream(kj::Maybe<size_t> expectedLength = size_t(0))
      : expectedLength(expectedLength) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return size_t(0);
  }

  kj::Maybe<uint64_t> tryGetLength() override {
    return expectedLength;
  }

  kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
    return uint64_t(0);
  }

private:
  kj::Maybe<size_t> expectedLength;
};

class VectorOutputStream: public kj::AsyncOutputStream {
public:
  kj::String consume() {
    chars.add('\0');
    return kj::String(chars.releaseAsArray());
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::byte> buffer) override {
    chars.addAll(buffer);
    return kj::READY_NOW;
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const kj::byte>> pieces) override {
    for (auto piece: pieces) {
      chars.addAll(piece.asChars());
    }
    return kj::READY_NOW;
  }

  kj::Promise<void> whenWriteDisconnected() override {
    return kj::NEVER_DONE;
  }

private:
  kj::Vector<char> chars;
};

class MockService: public kj::HttpService {
public:
  MockService(kj::HttpHeaderTable::Builder& headerTableBuilder)
      : headerTable(headerTableBuilder.getFutureTable()),
        customHeaderId(headerTableBuilder.add("X-Custom-Header")) {}

  kj::Promise<void> request(
      kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_ASSERT(method == kj::HttpMethod::GET);
    KJ_ASSERT(url == "http://foo"_kj);
    KJ_ASSERT(headers.get(customHeaderId) == "corge"_kj);

    kj::HttpHeaders responseHeaders(headerTable);
    responseHeaders.setPtr(kj::HttpHeaderId::CONTENT_TYPE, "text/plain");
    responseHeaders.setPtr(customHeaderId, "foobar"_kj);
    auto stream = response.send(200, "OK", responseHeaders);
    auto promise = stream->write(HELLO_WORLD.asBytes());
    return promise.attach(kj::mv(stream));
  }

private:
  const kj::HttpHeaderTable& headerTable;
  kj::HttpHeaderId customHeaderId;
};

class MockSender: private kj::HttpService::Response {
public:
  MockSender(kj::HttpHeaderTable::Builder& headerTableBuilder)
      : headerTable(headerTableBuilder.getFutureTable()),
        customHeaderId(headerTableBuilder.add("X-Custom-Header")) {}

  kj::Promise<void> sendRequest(kj::HttpClient& client) {
    kj::HttpHeaders headers(headerTable);
    headers.setPtr(customHeaderId, "corge"_kj);
    auto req = client.request(kj::HttpMethod::GET, "http://foo"_kj, headers);
    req.body = nullptr;
    auto resp = co_await req.response;
    KJ_ASSERT(resp.statusCode == 200);
    KJ_ASSERT(resp.statusText == "OK"_kj);
    KJ_ASSERT(resp.headers->get(customHeaderId) == "foobar"_kj);

    auto body = co_await resp.body->readAllText();
    KJ_ASSERT(body == HELLO_WORLD);
  }

  kj::Promise<void> sendRequest(kj::HttpService& service) {
    kj::HttpHeaders headers(headerTable);
    headers.setPtr(customHeaderId, "corge"_kj);
    NullInputStream requestBody;
    co_await service.request(kj::HttpMethod::GET, "http://foo"_kj, headers, requestBody, *this);
    KJ_ASSERT(responseBody.consume() == HELLO_WORLD);
  }

private:
  const kj::HttpHeaderTable& headerTable;
  kj::HttpHeaderId customHeaderId;

  VectorOutputStream responseBody;

  kj::Own<kj::AsyncOutputStream> send(
      kj::uint statusCode, kj::StringPtr statusText, const kj::HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    KJ_ASSERT(statusCode == 200);
    KJ_ASSERT(statusText == "OK"_kj);
    KJ_ASSERT(headers.get(customHeaderId) == "foobar"_kj);

    return kj::attachRef(responseBody);
  }

  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders& headers) override {
    KJ_UNIMPLEMENTED("no WebSockets here");
  }
};

static void bm_Http_Baseline(benchmark::State &state) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;

  kj::HttpHeaderTable::Builder headerTableBuilder;
  MockService service(headerTableBuilder);
  MockSender sender(headerTableBuilder);
  auto headerTable = headerTableBuilder.build();

  for (auto _ : state) {
    sender.sendRequest(service).wait(waitScope);
  }
}

BENCHMARK(bm_Http_Baseline);

static void bm_Http_ClientWrapper(benchmark::State &state) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;

  kj::HttpHeaderTable::Builder headerTableBuilder;
  MockService service(headerTableBuilder);
  MockSender sender(headerTableBuilder);
  auto headerTable = headerTableBuilder.build();

  auto client = kj::newHttpClient(service);

  for (auto _ : state) {
    sender.sendRequest(*client).wait(waitScope);
  }
}

BENCHMARK(bm_Http_ClientWrapper);

static void bm_Http_FullProtocol(benchmark::State &state) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;
  Metrics::StreamPair pair(metrics);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  kj::HttpHeaderTable::Builder headerTableBuilder;
  MockService service(headerTableBuilder);
  MockSender sender(headerTableBuilder);
  auto headerTable = headerTableBuilder.build();

  kj::HttpServer server(timer, *headerTable, service);
  auto listenLoop = server.listenHttp({&pair.server, kj::NullDisposer::instance})
      .eagerlyEvaluate([](kj::Exception&& e) noexcept { kj::throwException(kj::mv(e)); });
  auto client = kj::newHttpClient(*headerTable, pair.client);

  for (auto _ : state) {
    sender.sendRequest(*client).wait(waitScope);
  } ;
}

BENCHMARK(bm_Http_FullProtocol);

static void bm_Http_OverCapnpLocalCall(benchmark::State &state) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;

  kj::HttpHeaderTable::Builder headerTableBuilder;
  MockService service(headerTableBuilder);
  MockSender sender(headerTableBuilder);
  capnp::HttpOverCapnpFactory::HeaderIdBundle headerIds(headerTableBuilder);
  auto headerTable = headerTableBuilder.build();

  // Client and server use different HttpOverCapnpFactory instances to block path-shortening.
  capnp::ByteStreamFactory bsFactory;
  capnp::HttpOverCapnpFactory hocFactory(bsFactory, headerIds.clone(), capnp::HttpOverCapnpFactory::LEVEL_2);
  capnp::ByteStreamFactory bsFactory2;
  capnp::HttpOverCapnpFactory hocFactory2(bsFactory2, kj::mv(headerIds), capnp::HttpOverCapnpFactory::LEVEL_2);

  auto cap = hocFactory.kjToCapnp(kj::attachRef(service));
  auto roundTrip = hocFactory2.capnpToKj(kj::mv(cap));

  for (auto _ : state) {
    sender.sendRequest(*roundTrip).wait(waitScope);
  }
}

BENCHMARK(bm_Http_OverCapnpLocalCall);

static void bm_Http_OverCapnpFullRPC(benchmark::State &state) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;
  Metrics::StreamPair pair(metrics);

  kj::HttpHeaderTable::Builder headerTableBuilder;
  MockService service(headerTableBuilder);
  MockSender sender(headerTableBuilder);
  capnp::HttpOverCapnpFactory::HeaderIdBundle headerIds(headerTableBuilder);
  auto headerTable = headerTableBuilder.build();

  // Client and server use different HttpOverCapnpFactory instances to block path-shortening.
  capnp::ByteStreamFactory bsFactory;
  capnp::HttpOverCapnpFactory hocFactory(bsFactory, headerIds.clone(), capnp::HttpOverCapnpFactory::LEVEL_2);
  capnp::ByteStreamFactory bsFactory2;
  capnp::HttpOverCapnpFactory hocFactory2(bsFactory2, kj::mv(headerIds), capnp::HttpOverCapnpFactory::LEVEL_2);

  capnp::TwoPartyServer server(hocFactory.kjToCapnp(kj::attachRef(service)));

  auto pipe = kj::newTwoWayPipe();
  auto listenLoop = server.accept(pair.server);

  capnp::TwoPartyClient client(pair.client);

  auto roundTrip = hocFactory2.capnpToKj(client.bootstrap().castAs<capnp::HttpService>());

  for (auto _ : state) {
    sender.sendRequest(*roundTrip).wait(waitScope);
  }
}

BENCHMARK(bm_Http_OverCapnpFullRPC);

namespace {

// Both cases have the same fixed length and backing storage. Only the synchronous probe differs,
// so the streaming control needs neither a producer task nor a pipe on the sender side.
class PostBody final: public kj::AsyncInputStream {
public:
  PostBody(kj::ArrayPtr<const kj::byte> data, bool synchronous)
      : remaining(data), synchronous(synchronous) {}

  // Keep the length known even when the caller must use the asynchronous read API.
  kj::Maybe<uint64_t> tryGetLength() override { return remaining.size(); }

  // Decline the probe without consuming any of the streaming control's bytes.
  kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<kj::byte> buffer, size_t minBytes) override {
    if (!synchronous) return kj::none;
    return consume(buffer);
  }

  // Complete immediately to avoid injecting artificial I/O latency into the control.
  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return consume(kj::arrayPtr(static_cast<kj::byte*>(buffer), maxBytes));
  }

private:
  kj::ArrayPtr<const kj::byte> remaining;
  bool synchronous;

  // Both read APIs can fill the entire buffer unless they reach EOF.
  size_t consume(kj::ArrayPtr<kj::byte> buffer) {
    auto n = kj::min(buffer.size(), remaining.size());
    buffer.write(remaining.first(n));
    remaining = remaining.slice(n, remaining.size());
    return n;
  }
};

// Wait for the entire upload before replying, but keep response-body transport out of the timing.
class PostService final: public kj::HttpService, public kj::HttpService::Response {
public:
  PostService(size_t size, const kj::HttpHeaderTable& table): size(size), responseHeaders(table) {}

  // Drain to EOF so a streamed upload cannot appear faster by being canceled early.
  kj::Promise<void> request(kj::HttpMethod method, kj::StringPtr url, const kj::HttpHeaders& headers,
                            kj::AsyncInputStream& body, kj::HttpService::Response& response) override {
    kj::NullStream sink;
    auto received = co_await body.pumpTo(sink);
    KJ_ASSERT(received == size);
    response.send(204, "No Content", responseHeaders, uint64_t(0));
  }

private:
  size_t size;
  kj::HttpHeaders responseHeaders;

  // The response has no payload, so the sender needs no accumulation buffer.
  kj::Own<kj::AsyncOutputStream> send(kj::uint statusCode, kj::StringPtr statusText,
      const kj::HttpHeaders& headers, kj::Maybe<uint64_t> expectedBodySize) override {
    KJ_ASSERT(statusCode == 204);
    return kj::heap<kj::NullStream>();
  }

  // Upgrading instead of completing a POST would invalidate the measurement.
  kj::Own<kj::WebSocket> acceptWebSocket(const kj::HttpHeaders&) override {
    KJ_UNREACHABLE;
  }
};

// Reuse the connection and payload across iterations, as in the GET benchmarks above.
void bm_Http_OverCapnpPost(benchmark::State& state, bool fullRpc, bool synchronous) {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  Metrics metrics;
  kj::HttpHeaderTable::Builder builder;
  capnp::HttpOverCapnpFactory::HeaderIdBundle ids(builder);
  auto table = builder.build();
  kj::HttpHeaders headers(*table);
  auto payload = kj::str(kj::repeat('x', size_t(state.range(0))));
  PostService endpoint(payload.size(), *table);
  capnp::ByteStreamFactory serverStreams, clientStreams;
  using Factory = capnp::HttpOverCapnpFactory;
  Factory serverFactory(serverStreams, ids.clone(), Factory::LEVEL_2);
  Factory clientFactory(clientStreams, kj::mv(ids), Factory::LEVEL_2);
  auto serverCap = serverFactory.kjToCapnp(kj::attachRef(endpoint));

  auto run = [&](capnp::HttpService::Client cap) {
    auto service = clientFactory.capnpToKj(kj::mv(cap));
    for (auto _ : state) {
      PostBody body(payload.asBytes(), synchronous);
      service->request(kj::HttpMethod::POST, "http://foo", headers, body, endpoint).wait(waitScope);
    }
    state.SetBytesProcessed(state.iterations() * state.range(0));
  };

  if (fullRpc) {
    Metrics::StreamPair pair(metrics);
    capnp::TwoPartyServer server(kj::mv(serverCap));
    auto listenLoop = server.accept(pair.server);
    capnp::TwoPartyClient client(pair.client);
    run(client.bootstrap().castAs<capnp::HttpService>());
  } else {
    run(kj::mv(serverCap));
  }
}

// Keep the 1 KiB boundary cases for comparison with the previous temporary-buffer implementation.
void postSizes(benchmark::Benchmark* bench) {
  constexpr auto limit = capnp::HttpOverCapnpFactory::MAX_INLINE_BODY_SIZE;
  bench->Arg(128)->Arg(1024)->Arg(1025)->Arg(limit)->Arg(limit + 1);
}

BENCHMARK_CAPTURE(bm_Http_OverCapnpPost, LocalSync, false, true)->Apply(postSizes);
BENCHMARK_CAPTURE(bm_Http_OverCapnpPost, LocalStreaming, false, false)->Apply(postSizes);
BENCHMARK_CAPTURE(bm_Http_OverCapnpPost, FullRpcSync, true, true)->Apply(postSizes);
BENCHMARK_CAPTURE(bm_Http_OverCapnpPost, FullRpcStreaming, true, false)->Apply(postSizes);

}  // namespace

BENCHMARK_MAIN();
