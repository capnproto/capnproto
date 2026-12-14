// Copyright (c) 2017 Sandstorm Development Group, Inc. and contributors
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

#define KJ_TESTING_KJ 1

#include "http.h"
#include <kj/debug.h>
#include <kj/test.h>
#include <kj/encoding.h>
#include <kj/vector.h>
#include <kj/mutex.h>
#include <kj/thread.h>
#include <map>

#if KJ_HTTP_TEST_USE_OS_PIPE
// Run the test using OS-level socketpairs. (See http-socketpair-test.c++.)
#define KJ_HTTP_TEST_SETUP_IO \
  auto io = kj::setupAsyncIo(); \
  auto& waitScope KJ_UNUSED = io.waitScope
#define KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR \
  auto listener = io.provider->getNetwork().parseAddress("localhost", 0) \
      .wait(waitScope)->listen(); \
  auto addr = io.provider->getNetwork().parseAddress("localhost", listener->getPort()) \
      .wait(waitScope)
#define KJ_HTTP_TEST_CREATE_2PIPE \
  io.provider->newTwoWayPipe()
#else
// Run the test using in-process two-way pipes.
#define KJ_HTTP_TEST_SETUP_IO \
  auto io = kj::setupAsyncIo(); \
  auto& waitScope KJ_UNUSED = io.waitScope
#define KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR \
  auto capPipe = newCapabilityPipe(); \
  auto listener = kj::heap<kj::CapabilityStreamConnectionReceiver>(*capPipe.ends[0]); \
  auto addr = kj::heap<kj::CapabilityStreamNetworkAddress>(kj::none, *capPipe.ends[1])
#define KJ_HTTP_TEST_CREATE_2PIPE \
  kj::newTwoWayPipe()
#endif

namespace kj {
namespace {

KJ_TEST("HttpMethod parse / stringify") {
#define TRY(name) \
  KJ_EXPECT(kj::str(HttpMethod::name) == #name); \
  KJ_IF_SOME(parsed, tryParseHttpMethod(#name)) { \
    KJ_EXPECT(parsed == HttpMethod::name); \
  } else { \
    KJ_FAIL_EXPECT("couldn't parse \"" #name "\" as HttpMethod"); \
  }

  KJ_HTTP_FOR_EACH_METHOD(TRY)
#undef TRY

  // OTHER methods can only be created by HttpMethod::tryParse(), and out-of-range values (e.g. from
  // a careless cast) are rejected rather than read out of bounds by name().
  KJ_EXPECT_THROW(FAILED, (void)HttpMethod(HttpMethod::Known::OTHER));
  KJ_EXPECT_THROW(FAILED, (void)HttpMethod(static_cast<HttpMethod::Known>(101)));

  KJ_EXPECT(tryParseHttpMethod("FOO") == kj::none);
  KJ_EXPECT(tryParseHttpMethod("") == kj::none);
  KJ_EXPECT(tryParseHttpMethod("G") == kj::none);
  KJ_EXPECT(tryParseHttpMethod("GE") == kj::none);
  KJ_EXPECT(tryParseHttpMethod("GET ") == kj::none);
  KJ_EXPECT(tryParseHttpMethod("get") == kj::none);
  KJ_EXPECT(tryParseHttpMethod(kj::StringPtr("GET\0foo", 7)) == kj::none);
  KJ_EXPECT(tryParseHttpMethod(kj::StringPtr("CONNECT\0", 8)) == kj::none);

  KJ_EXPECT(KJ_ASSERT_NONNULL(tryParseHttpMethod("CONNECT")) == HttpMethod::CONNECT);
  KJ_EXPECT(tryParseHttpMethod("connect") == kj::none);
}

KJ_TEST("HttpMethod::tryParse") {
  // Every known method parses to its known constant, not to an OTHER method with the same name.
#define TRY(name) \
  { \
    auto method = KJ_ASSERT_NONNULL(HttpMethod::tryParse(kj::StringPtr(#name))); \
    KJ_EXPECT(method == HttpMethod::name, #name); \
  }
  KJ_HTTP_FOR_EACH_METHOD(TRY)
#undef TRY

  auto block = KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCK"_kj));
  KJ_EXPECT(block.known() == HttpMethod::Known::OTHER);
  KJ_EXPECT(block.name() == "BLOCK"_kj);
  KJ_EXPECT(kj::str(block) == "BLOCK");
  KJ_EXPECT(block != HttpMethod::GET);
  KJ_EXPECT(block == KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCK"_kj)));
  KJ_EXPECT(block.hashCode() == KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCK"_kj)).hashCode());
  KJ_EXPECT(block != KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCKS"_kj)));
  KJ_EXPECT(block != KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOC"_kj)));

  // HttpMethod is a value type: copies keep the name, even after the original is gone.
  kj::Maybe<HttpMethod> copy;
  {
    auto geolocation = KJ_ASSERT_NONNULL(HttpMethod::tryParse(kj::str("GEOLOCATION")));
    copy = geolocation;
  }
  KJ_EXPECT(KJ_ASSERT_NONNULL(copy).name() == "GEOLOCATION"_kj);

  // A name with a lowercase letter is not accepted.
  KJ_EXPECT(HttpMethod::tryParse("block"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("Block"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("BLOCk"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("get"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("GETx"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("connect"_kj) == kj::none);

  // Any other RFC 9110 token is accepted, including names with characters a C++ identifier can't
  // have.
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("M-SEARCH"_kj)).name() == "M-SEARCH"_kj);
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("!#$%&'*+-.^_`|~09AZ"_kj)).name() ==
      "!#$%&'*+-.^_`|~09AZ"_kj);

  // The name need not be NUL-terminated.
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("GETX"_kj.first(3))) == HttpMethod::GET);
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("PUTS"_kj.first(3))) == HttpMethod::PUT);
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCKED"_kj.first(5))).name() == "BLOCK"_kj);

  // A name that ends partway through a known one is a method of its own.
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("PROPFIND"_kj.first(3))).name() == "PRO"_kj);
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("MKACTIVITY"_kj.first(5))).name() ==
      "MKACT"_kj);

  // Length limit.
  auto longest = kj::str(kj::repeat('X', HttpMethod::MAX_NAME_SIZE));
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse(longest)).name() == longest.asArray());
  KJ_EXPECT(HttpMethod::tryParse(kj::str(longest, "X")) == kj::none);

  // CONNECT is a known method; a longer name that starts with it is not.
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("CONNECT"_kj)) == HttpMethod::CONNECT);
  KJ_EXPECT(KJ_ASSERT_NONNULL(HttpMethod::tryParse("CONNECTS"_kj)).name() == "CONNECTS"_kj);

  // Invalid tokens.
  KJ_EXPECT(HttpMethod::tryParse(""_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("GET "_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse(" GET"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("GE T"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("GET\r\nHost: evil"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("A/B"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("A:B"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse("\x80"_kj) == kj::none);
  KJ_EXPECT(HttpMethod::tryParse(kj::arrayPtr("A\0B", 3)) == kj::none);

  // parse() is like tryParse(), but throws.
  KJ_EXPECT(HttpMethod::parse("BLOCK"_kj) == block);
  KJ_EXPECT_THROW_MESSAGE("invalid HTTP method", HttpMethod::parse("GE T"_kj));
}

KJ_TEST("HttpHeaderTable") {
  HttpHeaderTable::Builder builder;

  auto host = builder.add("Host");
  auto host2 = builder.add("hOsT");
  auto fooBar = builder.add("Foo-Bar");
  auto bazQux = builder.add("baz-qux");
  auto bazQux2 = builder.add("Baz-Qux");

  auto table = builder.build();

  uint builtinHeaderCount = 0;
#define INCREMENT(id, name) ++builtinHeaderCount;
  KJ_HTTP_FOR_EACH_BUILTIN_HEADER(INCREMENT)
#undef INCREMENT

  KJ_EXPECT(table->idCount() == builtinHeaderCount + 2);

  KJ_EXPECT(host == HttpHeaderId::HOST);
  KJ_EXPECT(host != HttpHeaderId::DATE);
  KJ_EXPECT(host2 == host);

  KJ_EXPECT(host != fooBar);
  KJ_EXPECT(host != bazQux);
  KJ_EXPECT(fooBar != bazQux);
  KJ_EXPECT(bazQux == bazQux2);

  KJ_EXPECT(kj::str(host) == "Host");
  KJ_EXPECT(kj::str(host2) == "Host");
  KJ_EXPECT(kj::str(fooBar) == "Foo-Bar");
  KJ_EXPECT(kj::str(bazQux) == "baz-qux");
  KJ_EXPECT(kj::str(HttpHeaderId::HOST) == "Host");

  KJ_EXPECT(table->idToString(HttpHeaderId::DATE) == "Date");
  KJ_EXPECT(table->idToString(fooBar) == "Foo-Bar");

  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("Date")) == HttpHeaderId::DATE);
  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("dATE")) == HttpHeaderId::DATE);
  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("Foo-Bar")) == fooBar);
  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("foo-BAR")) == fooBar);
  KJ_EXPECT(table->stringToId("foobar") == kj::none);
  KJ_EXPECT(table->stringToId("barfoo") == kj::none);
}

KJ_TEST("HttpHeaders::parseRequest") {
  HttpHeaderTable::Builder builder;

  auto fooBar = builder.add("Foo-Bar");
  auto bazQux = builder.add("baz-qux");

  auto table = builder.build();

  HttpHeaders headers(*table);
  auto text = kj::heapString(
      "POST   /some/path \t   HTTP/1.1\r\n"
      "Foo-BaR: Baz\r\n"
      "Host: example.com\r\n"
      "Content-Length: 123\r\n"
      "DATE:     early\r\n"
      "other-Header: yep\r\n"
      "with.dots: sure\r\n"
      "\r\n");
  auto result = headers.tryParseRequest(text.asArray()).get<HttpHeaders::Request>();

  KJ_EXPECT(result.method == HttpMethod::POST);
  KJ_EXPECT(result.url == "/some/path");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::HOST)) == "example.com");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::DATE)) == "early");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(fooBar)) == "Baz");
  KJ_EXPECT(headers.get(bazQux) == kj::none);
  KJ_EXPECT(headers.get(HttpHeaderId::CONTENT_TYPE) == kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::CONTENT_LENGTH)) == "123");
  KJ_EXPECT(headers.get(HttpHeaderId::TRANSFER_ENCODING) == kj::none);

  std::map<kj::StringPtr, kj::StringPtr> unpackedHeaders;
  headers.forEach([&](kj::StringPtr name, kj::StringPtr value) {
    KJ_EXPECT(unpackedHeaders.insert(std::make_pair(name, value)).second);
  });
  KJ_EXPECT(unpackedHeaders.size() == 6);
  KJ_EXPECT(unpackedHeaders["Content-Length"] == "123");
  KJ_EXPECT(unpackedHeaders["Host"] == "example.com");
  KJ_EXPECT(unpackedHeaders["Date"] == "early");
  KJ_EXPECT(unpackedHeaders["Foo-Bar"] == "Baz");
  KJ_EXPECT(unpackedHeaders["other-Header"] == "yep");
  KJ_EXPECT(unpackedHeaders["with.dots"] == "sure");

  KJ_EXPECT(headers.serializeRequest(result.method, result.url) ==
      "POST /some/path HTTP/1.1\r\n"
      "Content-Length: 123\r\n"
      "Host: example.com\r\n"
      "Date: early\r\n"
      "Foo-Bar: Baz\r\n"
      "other-Header: yep\r\n"
      "with.dots: sure\r\n"
      "\r\n");
}

KJ_TEST("HttpHeaders::parseResponse") {
  HttpHeaderTable::Builder builder;

  auto fooBar = builder.add("Foo-Bar");
  auto bazQux = builder.add("baz-qux");

  auto table = builder.build();

  HttpHeaders headers(*table);
  auto text = kj::heapString(
      "HTTP/1.1\t\t  418\t    I'm a teapot\r\n"
      "Foo-BaR: Baz\r\n"
      "Host: example.com\r\n"
      "Content-Length: 123\r\n"
      "DATE:     early\r\n"
      "other-Header: yep\r\n"
      "\r\n");
  auto result = headers.tryParseResponse(text.asArray()).get<HttpHeaders::Response>();

  KJ_EXPECT(result.statusCode == 418);
  KJ_EXPECT(result.statusText == "I'm a teapot");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::HOST)) == "example.com");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::DATE)) == "early");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(fooBar)) == "Baz");
  KJ_EXPECT(headers.get(bazQux) == kj::none);
  KJ_EXPECT(headers.get(HttpHeaderId::CONTENT_TYPE) == kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::CONTENT_LENGTH)) == "123");
  KJ_EXPECT(headers.get(HttpHeaderId::TRANSFER_ENCODING) == kj::none);

  std::map<kj::StringPtr, kj::StringPtr> unpackedHeaders;
  headers.forEach([&](kj::StringPtr name, kj::StringPtr value) {
    KJ_EXPECT(unpackedHeaders.insert(std::make_pair(name, value)).second);
  });
  KJ_EXPECT(unpackedHeaders.size() == 5);
  KJ_EXPECT(unpackedHeaders["Content-Length"] == "123");
  KJ_EXPECT(unpackedHeaders["Host"] == "example.com");
  KJ_EXPECT(unpackedHeaders["Date"] == "early");
  KJ_EXPECT(unpackedHeaders["Foo-Bar"] == "Baz");
  KJ_EXPECT(unpackedHeaders["other-Header"] == "yep");

  KJ_EXPECT(headers.serializeResponse(
        result.statusCode, result.statusText) ==
      "HTTP/1.1 418 I'm a teapot\r\n"
      "Content-Length: 123\r\n"
      "Host: example.com\r\n"
      "Date: early\r\n"
      "Foo-Bar: Baz\r\n"
      "other-Header: yep\r\n"
      "\r\n");
}

KJ_TEST("HttpHeaders parse invalid") {
  auto table = HttpHeaderTable::Builder().build();
  HttpHeaders headers(*table);

  // NUL byte in request.
  {
    auto input = kj::heapString(
        "POST  \0 /some/path \t   HTTP/1.1\r\n"
        "Foo-BaR: Baz\r\n"
        "Host: example.com\r\n"
        "DATE:     early\r\n"
        "other-Header: yep\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.description == "Request headers have no terminal newline.",
        protocolError.description);
    KJ_EXPECT(protocolError.rawContent.asChars() == input);
  }

  // Control character in header name.
  {
    auto input = kj::heapString(
        "POST   /some/path \t   HTTP/1.1\r\n"
        "Foo-BaR: Baz\r\n"
        "Cont\001ent-Length: 123\r\n"
        "DATE:     early\r\n"
        "other-Header: yep\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.description == "The headers sent by your client are not valid.",
        protocolError.description);
    KJ_EXPECT(protocolError.rawContent.asChars() == input);
  }

  // Separator character in header name.
  {
     auto input = kj::heapString(
        "POST   /some/path \t   HTTP/1.1\r\n"
        "Foo-BaR: Baz\r\n"
        "Host: example.com\r\n"
        "DATE/:     early\r\n"
        "other-Header: yep\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.description == "The headers sent by your client are not valid.",
        protocolError.description);
    KJ_EXPECT(protocolError.rawContent.asChars() == input);
  }

  // Response status code not numeric.
  {
     auto input = kj::heapString(
      "HTTP/1.1\t\t  abc\t    I'm a teapot\r\n"
      "Foo-BaR: Baz\r\n"
      "Host: example.com\r\n"
      "DATE:     early\r\n"
      "other-Header: yep\r\n"
      "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.description == "Unrecognized request method.",
        protocolError.description);
    KJ_EXPECT(protocolError.rawContent.asChars() == input);
  }
}

KJ_TEST("HttpHeaders parse requests with other methods") {
  auto table = HttpHeaderTable::Builder().build();

  // Rejected by default.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString("BLOCK /foo HTTP/1.1\r\nHost: example.com\r\n\r\n");
    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 501);
    KJ_EXPECT(protocolError.description == "Unrecognized request method.",
        protocolError.description);
  }

  // Accepted when allowed.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString("BLOCK /foo HTTP/1.1\r\nHost: example.com\r\n\r\n");
    auto request = headers.tryParseRequest(input, true).get<HttpHeaders::Request>();
    KJ_EXPECT(request.method.known() == HttpMethod::Known::OTHER);
    KJ_EXPECT(request.method.name() == "BLOCK"_kj);
    KJ_EXPECT(request.url == "/foo");
    KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::HOST)) == "example.com");
  }

  // A known method followed by more token characters is a different, OTHER method.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString("GETX /foo HTTP/1.1\r\n\r\n");
    auto request = headers.tryParseRequest(input, true).get<HttpHeaders::Request>();
    KJ_EXPECT(request.method.known() == HttpMethod::Known::OTHER);
    KJ_EXPECT(request.method.name() == "GETX"_kj);
  }

  // A name with a lowercase letter is rejected even when OTHER methods are allowed.
  for (auto name: {"block"_kj, "Block"_kj, "BLOCk"_kj, "get"_kj, "GETx"_kj}) {
    HttpHeaders headers(*table);
    auto input = kj::str(name, " /foo HTTP/1.1\r\nHost: example.com\r\n\r\n");
    auto protocolError = headers.tryParseRequest(input, true).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 501, name);
    KJ_EXPECT(protocolError.description == "Unrecognized request method.", name,
        protocolError.description);
  }

  // Known methods, including CONNECT, parse the same as when OTHER methods aren't allowed.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString("GET /foo HTTP/1.1\r\n\r\n");
    auto request = headers.tryParseRequest(input, true).get<HttpHeaders::Request>();
    KJ_EXPECT(request.method == HttpMethod::GET);
  }
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString("CONNECT example.com:443 HTTP/1.1\r\n\r\n");
    auto request = headers.tryParseRequestOrConnect(input, true)
        .get<HttpHeaders::ConnectRequest>();
    KJ_EXPECT(request.authority == "example.com:443");
  }

  // Methods that aren't valid tokens, or are too long, are still rejected.
  for (auto text: {"BL/OCK /foo HTTP/1.1\r\n\r\n"_kj,
                   "BL\x80OCK /foo HTTP/1.1\r\n\r\n"_kj,
                   " /foo HTTP/1.1\r\n\r\n"_kj,
                   "ABCDEFGHIJABCDEFGHIJABCDEFGHIJABC /foo HTTP/1.1\r\n\r\n"_kj}) {
    KJ_CONTEXT(text);
    HttpHeaders headers(*table);
    auto input = kj::heapString(text);
    auto protocolError = headers.tryParseRequest(input, true).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 501);
  }
}

KJ_TEST("HttpHeaders reject whitespace before colon") {
  // RFC 9112 section 5.1 requires rejecting a header with whitespace between the field name and the
  // colon. Historically KJ silently stripped it, which -- paired with a peer that treats the space
  // as part of the name -- could enable HTTP desync / request smuggling.
  auto table = HttpHeaderTable::Builder().build();

  // Space before the colon.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "POST   /some/path   HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Content-Length : 0\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.statusCode == 400, protocolError.statusCode);
    KJ_EXPECT(protocolError.description == "The headers sent by your client are not valid.",
        protocolError.description);
  }

  // Tab before the colon.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "POST   /some/path   HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Content-Length\t: 0\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();

    KJ_EXPECT(protocolError.statusCode == 400, protocolError.statusCode);
  }

  // Whitespace *after* the colon (i.e. before the value) is still allowed and stripped.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "POST   /some/path   HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Content-Length:    123\r\n"
        "\r\n");

    auto result = headers.tryParseRequest(input).get<HttpHeaders::Request>();
    KJ_EXPECT(result.method == HttpMethod::POST);
    KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(HttpHeaderId::CONTENT_LENGTH)) == "123");
  }
}

KJ_TEST("HttpHeaders reject obsolete line folding") {
  // RFC 9112 section 7.1.4 deprecates line folding and allows rejecting it with 400 (Bad Request).
  // Folding has historically been a source of HTTP desync when peers disagree about whether a
  // folded line is a continuation or a new header, so KJ rejects it.
  auto table = HttpHeaderTable::Builder().build();

  // Folded value with a leading space on the continuation line.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "POST   /some/path   HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Some-Header: a really long\r\n"
        "   header value\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 400, protocolError.statusCode);
  }

  // Folded value with a leading tab on the continuation line.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "POST   /some/path   HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Some-Header: a really long\r\n"
        "\theader value\r\n"
        "\r\n");

    auto protocolError = headers.tryParseRequest(input).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 400, protocolError.statusCode);
  }

  // Folding used to smuggle what looks like a separate header.
  {
    HttpHeaders headers(*table);
    auto input = kj::heapString(
        "HTTP/1.1 200 OK\r\n"
        "Host: example.com\r\n"
        "Some-Header: value\r\n"
        " Smuggled-Header: value\r\n"
        "\r\n");

    auto protocolError = headers.tryParseResponse(input).get<HttpHeaders::ProtocolError>();
    KJ_EXPECT(protocolError.statusCode == 502, protocolError.statusCode);
  }
}

KJ_TEST("HttpHeaders require valid HttpHeaderTable") {
  const auto ERROR_MESSAGE =
      "HttpHeaders object was constructed from HttpHeaderTable "
      "that wasn't fully built yet at the time of construction"_kj;

  {
    // A tabula rasa is valid.
    HttpHeaderTable table;
    KJ_REQUIRE(table.isReady());

    HttpHeaders headers(table);
  }

  {
    // A future table is not valid.
    HttpHeaderTable::Builder builder;

    auto& futureTable = builder.getFutureTable();
    KJ_REQUIRE(!futureTable.isReady());

    auto makeHeadersThenBuild = [&]() {
      HttpHeaders headers(futureTable);
      auto table = builder.build();
    };
    KJ_EXPECT_THROW_MESSAGE(ERROR_MESSAGE, makeHeadersThenBuild());
  }

  {
    // A well built table is valid.
    HttpHeaderTable::Builder builder;

    auto& futureTable = builder.getFutureTable();
    KJ_REQUIRE(!futureTable.isReady());

    auto ownedTable = builder.build();
    KJ_REQUIRE(futureTable.isReady());
    KJ_REQUIRE(ownedTable->isReady());

    HttpHeaders headers(futureTable);
  }
}

KJ_TEST("HttpHeaders validation") {
  auto table = HttpHeaderTable::Builder().build();
  HttpHeaders headers(*table);

  headers.addPtrPtr("Valid-Name", "valid value");

  // The HTTP RFC prohibits control characters, but browsers only prohibit \0, \r, and \n. KJ goes
  // with the browsers for compatibility.
  headers.addPtrPtr("Valid-Name", "valid\x01value");

  // The HTTP RFC does not permit non-ASCII values.
  // KJ chooses to interpret them as UTF-8, to avoid the need for any expensive conversion.
  // Browsers apparently interpret them as LATIN-1. Applications can reinterpet these strings as
  // LATIN-1 easily enough if they really need to.
  headers.addPtrPtr("Valid-Name", u8"valid€value");

  KJ_EXPECT_THROW_MESSAGE("invalid header name", headers.addPtrPtr("Invalid Name", "value"));
  KJ_EXPECT_THROW_MESSAGE("invalid header name", headers.addPtrPtr("Invalid@Name", "value"));

  KJ_EXPECT_THROW_MESSAGE("invalid header value", headers.setPtr(HttpHeaderId::HOST, "in\nvalid"));
  KJ_EXPECT_THROW_MESSAGE("invalid header value", headers.addPtrPtr("Valid-Name", "in\nvalid"));
}

KJ_TEST("HttpHeaders serialization validation") {
  // The serialization functions must reject request URLs and status texts containing characters
  // that would allow HTTP desync / request smuggling (e.g. when http-over-capnp forwards untrusted
  // metadata to a plain-HTTP connection). See GHSL-2026-146.
  auto table = HttpHeaderTable::Builder().build();
  HttpHeaders headers(*table);

  // Valid values serialize fine.
  KJ_EXPECT(headers.serializeRequest(HttpMethod::GET, "/some/path?query=1") ==
      "GET /some/path?query=1 HTTP/1.1\r\n\r\n");
  KJ_EXPECT(headers.serializeResponse(200, "OK") ==
      "HTTP/1.1 200 OK\r\n\r\n");

  // A CRLF in the URL could inject headers or an entire second request.
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      headers.serializeRequest(HttpMethod::GET, "/foo\r\nX-Injected: 1"));

  // A bare LF is equally dangerous.
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      headers.serializeRequest(HttpMethod::GET, "/foo\nbar"));

  // A space in the request-target would introduce an extra token into the request line.
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      headers.serializeRequest(HttpMethod::GET, "/foo bar"));

  // A NUL byte terminates the C string and could truncate the request line.
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      headers.serializeRequest(HttpMethod::GET, kj::StringPtr("/foo\0bar", 8)));

  // CONNECT authority is validated too.
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      headers.serializeConnectRequest("example.com:443\r\nX-Injected: 1"));

  // A CRLF in the status text could inject headers into the response.
  KJ_EXPECT_THROW_MESSAGE("invalid status text",
      headers.serializeResponse(200, "OK\r\nX-Injected: 1"));

  // A bare LF is equally dangerous.
  KJ_EXPECT_THROW_MESSAGE("invalid status text",
      headers.serializeResponse(200, "OK\nfoo"));

  // Status text may legitimately contain spaces.
  KJ_EXPECT(headers.serializeResponse(418, "I'm a teapot") ==
      "HTTP/1.1 418 I'm a teapot\r\n\r\n");
}

KJ_TEST("HttpHeaders walks set headers in id order, in a table of any size") {
  // More ids than the set-slot bits cover, so some headers are past them.
  HttpHeaderTable::Builder builder;
  kj::Vector<kj::String> names;  // The table refers to them.
  kj::Vector<HttpHeaderId> ids;
  for (auto i: kj::range(0, 300)) {
    ids.add(builder.add(names.add(kj::str("X-H", i))));
  }
  auto table = builder.build();

  HttpHeaders headers(*table);
  headers.setPtr(ids[290], "d");
  headers.setPtr(ids[3], "a");
  headers.setPtr(ids[200], "c");
  headers.addPtrPtr("x-h100", "b");
  headers.setPtr(ids[250], "gone");
  headers.unset(ids[250]);
  headers.setPtr(ids[299], "gone");
  headers.unset(ids[299]);
  headers.setPtr(HttpHeaderId::HOST, "h");
  headers.addPtrPtr("X-Other", "o");

  auto expected =
      "Host: h\r\nX-H3: a\r\nX-H100: b\r\nX-H200: c\r\nX-H290: d\r\nX-Other: o\r\n\r\n"_kj;
  KJ_EXPECT(headers.toString() == expected, headers.toString());
  KJ_EXPECT(headers.size() == 6);
  KJ_EXPECT(headers.clone().toString() == expected);
  KJ_EXPECT(headers.cloneShallow().toString() == expected);

  kj::Vector<kj::String> seen;
  headers.forEach(
      [&](HttpHeaderId id, kj::StringPtr value) { seen.add(kj::str(id.toString(), "=", value)); },
      [&](kj::StringPtr name, kj::StringPtr value) { seen.add(kj::str(name, "=", value)); });
  KJ_EXPECT(kj::strArray(seen, " ") == "Host=h X-H3=a X-H100=b X-H200=c X-H290=d X-Other=o",
      kj::strArray(seen, " "));

  // The request line's connection headers stand in for the first ids.
  kj::StringPtr connection[HttpHeaders::CONNECTION_HEADERS_COUNT];
  connection[HttpHeaders::BuiltinIndices::CONTENT_LENGTH] = "0";
  auto request = headers.serializeRequest(HttpMethod::GET, "/", connection);
  KJ_EXPECT(request.startsWith("GET / HTTP/1.1\r\nContent-Length: 0\r\nHost: h\r\nX-H3: a\r\n"),
      request);

  headers.clear();
  KJ_EXPECT(headers.size() == 0);
  KJ_EXPECT(headers.toString() == "\r\n");
  headers.setPtr(ids[290], "again");
  KJ_EXPECT(headers.toString() == "X-H290: again\r\n\r\n");
}

KJ_TEST("HttpHeaders keeps any number of indexed headers, in id order") {
  // More than the headers keep inline, set out of order, so they move to the heap mid-way.
  HttpHeaderTable::Builder builder;
  kj::Vector<kj::String> names;  // The table refers to them.
  kj::Vector<HttpHeaderId> ids;
  for (auto i: kj::range(0, 40)) {
    ids.add(builder.add(names.add(kj::str("X-H", i))));
  }
  auto table = builder.build();

  HttpHeaders headers(*table);
  for (auto i: kj::range(0, 40)) {
    uint id = (i * 7) % 40;  // Every id once, not in order.
    headers.setPtr(ids[id], names[id]);
  }
  KJ_EXPECT(headers.size() == 40);
  kj::Vector<kj::String> expected;
  for (auto i: kj::range(0, 40)) {
    KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(ids[i])) == names[i]);
    expected.add(kj::str(names[i], ": ", names[i], "\r\n"));
  }
  KJ_EXPECT(headers.toString() == kj::str(kj::strArray(expected, ""), "\r\n"));

  // Unset, replace, add to and empty some of them.
  headers.unset(ids[0]);
  headers.unset(ids[20]);
  headers.unset(ids[20]);
  headers.setPtr(ids[39], "last");
  headers.addPtrPtr("x-h10", "more");
  headers.setPtr(ids[30], "");
  KJ_EXPECT(headers.get(ids[0]) == kj::none);
  KJ_EXPECT(headers.get(ids[20]) == kj::none);
  KJ_EXPECT(headers.get(ids[30]) == kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(ids[39])) == "last");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(ids[10])) == "X-H10, more");
  KJ_EXPECT(headers.size() == 37);
  KJ_EXPECT(headers.clone().toString() == headers.toString());
  KJ_EXPECT(headers.cloneShallow().toString() == headers.toString());

  // Cleared, they start over inline.
  headers.clear();
  KJ_EXPECT(headers.size() == 0);
  headers.setPtr(ids[5], "b");
  headers.setPtr(ids[2], "a");
  headers.addPtrPtr("X-H2", "c");
  KJ_EXPECT(headers.toString() == "X-H2: a, c\r\nX-H5: b\r\n\r\n", headers.toString());

  // An empty value reads as unset, as it always has.
  headers.setPtr(ids[5], "");
  KJ_EXPECT(headers.get(ids[5]) == kj::none);
  headers.addPtrPtr("X-H5", "d");
  KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(ids[5])) == "d");
}

KJ_TEST("HttpHeaders moves leave the source empty") {
  HttpHeaderTable::Builder builder;
  kj::Vector<kj::String> names;  // The table refers to them.
  kj::Vector<HttpHeaderId> ids;
  for (auto i: kj::range(0, 40)) {
    ids.add(builder.add(names.add(kj::str("X-H", i))));
  }
  auto table = builder.build();

  // Once with the indexed headers inline, once with them spilled to the heap.
  for (uint count: {3u, 30u}) {
    HttpHeaders source(*table);
    for (auto i: kj::range(0u, count)) {
      source.set(ids[i], kj::str("v", i));
    }
    source.addPtrPtr("X-Other", "o");
    auto expected = source.toString();

    HttpHeaders moved(kj::mv(source));
    KJ_EXPECT(moved.toString() == expected, count);
    KJ_EXPECT(moved.size() == count + 1, count);
    KJ_EXPECT(source.size() == 0, count);
    KJ_EXPECT(source.toString() == "\r\n", count);
    KJ_EXPECT(source.get(ids[0]) == kj::none, count);

    // The moved-from object is usable again.
    source.setPtr(ids[1], "again");
    KJ_EXPECT(source.toString() == "X-H1: again\r\n\r\n", count);

    // Assigning replaces what the target held.
    HttpHeaders assigned(*table);
    assigned.setPtr(ids[39], "old");
    assigned.addPtrPtr("X-Stale", "s");
    assigned = kj::mv(moved);
    KJ_EXPECT(assigned.toString() == expected, count);
    KJ_EXPECT(assigned.get(ids[39]) == kj::none, count);
    KJ_EXPECT(moved.size() == 0, count);
    KJ_EXPECT(moved.get(ids[0]) == kj::none, count);
  }
}

KJ_TEST("HttpHeaders move assignment disposes of the old contents only once it is done") {
  HttpHeaderTable::Builder builder;
  auto hFoo = builder.add("X-Foo");
  auto table = builder.build();

  // Attached to the target's old contents. Checks, when they are disposed of, that the target
  // already holds exactly the new ones.
  struct Check {
    const HttpHeaders& target;
    bool& ran;
    ~Check() noexcept(false) {
      KJ_EXPECT(target.toString() == "X-Foo: new\r\n\r\n", target.toString());
      ran = true;
    }
  };

  bool ran = false;
  HttpHeaders target(*table);
  target.set(hFoo, kj::str("old"));
  target.takeOwnership(kj::heapArray<char>(1).attach(kj::heap<Check>(target, ran)));

  HttpHeaders source(*table);
  source.set(hFoo, kj::str("new"));
  target = kj::mv(source);
  KJ_EXPECT(ran);
}

KJ_TEST("HttpHeaderTable matches names case-insensitively, at any length") {
  HttpHeaderTable::Builder builder;
  kj::Vector<kj::String> names;  // The table refers to them.
  kj::Vector<HttpHeaderId> ids;
  // Lengths on both sides of each eight-byte word, and enough names to grow the table.
  for (auto length: kj::range(1, 41)) {
    auto name = kj::heapString(length);
    for (auto i: kj::indices(name)) name[i] = "abcdefghijklmnopqrstuvwxyz"[(i + length) % 26];
    ids.add(builder.add(name));
    names.add(kj::mv(name));
  }
  for (auto i: kj::range(0, 100)) {
    ids.add(builder.add(names.add(kj::str("X-Name-", i))));
  }
  auto caret = builder.add("X-Mark^");
  auto tilde = builder.add("X-Mark~");
  auto table = builder.build();

  for (auto i: kj::indices(names)) {
    auto& name = names[i];
    KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId(name)) == ids[i], name);

    auto upper = kj::heapString(name);
    for (auto& c: upper) if ('a' <= c && c <= 'z') c = c - 'a' + 'A';
    KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId(upper)) == ids[i], upper);

    // Shorter, longer, and different in the last byte: no match. (The letter-only names are
    // shifted by their length, so no two share a prefix.)
    if (i < 40) {
      KJ_EXPECT(table->stringToId(kj::heapString(name.first(name.size() - 1))) == kj::none, name);
      KJ_EXPECT(table->stringToId(kj::str(name, "q")) == kj::none, name);
    }
    auto changed = kj::heapString(name);
    changed[changed.size() - 1] = '!';
    KJ_EXPECT(table->stringToId(changed) == kj::none, changed);
  }

  // Only letters fold: '^' and '~' differ in the same bit as a letter's case, but are two names.
  KJ_EXPECT(caret != tilde);
  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("x-mark^")) == caret);
  KJ_EXPECT(KJ_ASSERT_NONNULL(table->stringToId("X-MARK~")) == tilde);
  // Likewise for characters that can't be in a name, which lookups don't check for.
  KJ_EXPECT(table->stringToId("X-Mark@") == kj::none);
  KJ_EXPECT(table->stringToId("X-Mark`") == kj::none);
  KJ_EXPECT(table->stringToId("X-Mark>") == kj::none);

  // Adding a name again, in any case, gives the same id.
  HttpHeaderTable::Builder again;
  auto first = again.add("X-Same");
  KJ_EXPECT(again.add("x-same") == first);
  KJ_EXPECT(again.add("X-SAME") == first);
  KJ_EXPECT(again.add("Host") == HttpHeaderId::HOST);
  auto built = again.build();
  KJ_EXPECT(built->idCount() == HttpHeaderTable().idCount() + 1);
  KJ_EXPECT(built->idToString(first) == "X-Same");
}

KJ_TEST("HttpHeaders parses header values of every length") {
  HttpHeaderTable::Builder builder;
  auto hValue = builder.add("X-Value");
  auto table = builder.build();

  for (auto length: kj::range(0, 50)) {
    auto value = kj::heapString(length);
    for (auto i: kj::indices(value)) value[i] = 'a' + (i % 26);

    // Each line ending, and the header both last and followed by another.
    for (kj::StringPtr ending: {"\r\n"_kj, "\n"_kj}) {
      auto text = kj::str("GET / HTTP/1.1", ending, "X-Value: ", value, ending,
          "X-Other: ", value, ending, "X-Value: ", value, ending, ending);
      HttpHeaders headers(*table);
      auto result = headers.tryParseRequest(text.asArray());
      KJ_ASSERT(result.is<HttpHeaders::Request>(), length);
      if (length == 0) {
        // An empty value is no value.
        KJ_EXPECT(headers.get(hValue) == kj::none, length);
      } else {
        KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(hValue)) == kj::str(value, ", ", value), length);
      }
      KJ_EXPECT(headers.size() == (length == 0 ? 1 : 2), length);
    }

    // Folding is still rejected wherever it falls.
    auto folded = kj::str("GET / HTTP/1.1\r\nX-Value: ", value, "\r\n more\r\n\r\n");
    HttpHeaders headers(*table);
    KJ_EXPECT(headers.tryParseRequest(folded.asArray()).is<HttpHeaders::ProtocolError>(), length);

    // So is a NUL in a value.
    auto nul = kj::str("GET / HTTP/1.1\r\nX-Value: ", value, "x\r\n\r\n");
    nul[nul.size() - 5] = '\0';
    HttpHeaders headers2(*table);
    KJ_EXPECT(headers2.tryParseRequest(nul.asArray()).is<HttpHeaders::ProtocolError>(), length);
  }
}

KJ_TEST("HttpHeaders unset() by name") {
  HttpHeaderTable::Builder builder;
  auto hIndexed = builder.add("X-Indexed");
  auto hSetCookie = builder.add("Set-Cookie");
  auto table = builder.build();

  HttpHeaders headers(*table);
  headers.setPtr(hIndexed, "i");
  headers.addPtrPtr("X-Plain", "p1");
  headers.addPtrPtr("Set-Cookie", "a=1");
  headers.addPtrPtr("X-Kept", "k");
  headers.addPtrPtr("set-cookie", "b=2");
  headers.addPtrPtr("x-plain", "p2");
  KJ_EXPECT(headers.size() == 6);

  headers.unset("x-INDEXED");
  KJ_EXPECT(headers.get(hIndexed) == kj::none);
  headers.unset("X-PLAIN");
  headers.unset("X-Absent");
  KJ_EXPECT(headers.toString() == "Set-Cookie: a=1\r\nX-Kept: k\r\nset-cookie: b=2\r\n\r\n",
      headers.toString());

  // Set-Cookie is indexed but its repeats aren't; unsetting by name removes them all.
  headers.unset("SET-COOKIE");
  KJ_EXPECT(headers.get(hSetCookie) == kj::none);
  KJ_EXPECT(headers.toString() == "X-Kept: k\r\n\r\n", headers.toString());
}

KJ_TEST("HttpHeaders clone() owns copies of every string") {
  HttpHeaderTable::Builder builder;
  auto hIndexed = builder.add("X-Indexed");
  auto table = builder.build();

  kj::Maybe<HttpHeaders> copy;
  kj::String expected;
  {
    // Strings that go away before the copy is read.
    auto value = kj::str("indexed value");
    auto name = kj::str("X-Unindexed");
    auto value2 = kj::str("unindexed value");
    HttpHeaders headers(*table);
    headers.setPtr(hIndexed, value);
    headers.addPtrPtr(name, value2);
    headers.addPtrPtr("X-Empty", "");
    expected = headers.toString();
    copy = headers.clone();
  }
  auto& c = KJ_ASSERT_NONNULL(copy);
  KJ_EXPECT(c.toString() == expected, c.toString());
  KJ_EXPECT(KJ_ASSERT_NONNULL(c.get(hIndexed)) == "indexed value");
  KJ_EXPECT(KJ_ASSERT_NONNULL(c.get(hIndexed)).cStr()[13] == '\0');

  // An empty set copies without allocating anything.
  HttpHeaders empty(*table);
  KJ_EXPECT(empty.clone().size() == 0);
}

// A model of what a header set should hold, to check HttpHeaders against under random changes.
struct HeaderModel {
  const HttpHeaderTable& table;
  struct Entry {
    HttpHeaderId id;
    kj::String value;
  };
  std::map<uint, Entry> indexed;
  kj::Vector<std::pair<kj::String, kj::String>> unindexed;

  explicit HeaderModel(const HttpHeaderTable& table): table(table) {}

  HeaderModel copy() const {
    HeaderModel result(table);
    for (auto& entry: indexed) {
      result.indexed.emplace(entry.first, Entry { entry.second.id, kj::str(entry.second.value) });
    }
    for (auto& entry: unindexed) {
      result.unindexed.add(kj::str(entry.first), kj::str(entry.second));
    }
    return result;
  }

  static bool sameName(kj::StringPtr a, kj::StringPtr b) {
    if (a.size() != b.size()) return false;
    for (auto i: kj::indices(a)) {
      char x = a[i], y = b[i];
      if ('A' <= x && x <= 'Z') x = x - 'A' + 'a';
      if ('A' <= y && y <= 'Z') y = y - 'A' + 'a';
      if (x != y) return false;
    }
    return true;
  }

  void set(HttpHeaderId id, kj::StringPtr value) {
    if (value.size() == 0) {
      indexed.erase(id.hashCode());
    } else {
      indexed.insert_or_assign(id.hashCode(), Entry { id, kj::str(value) });
    }
  }
  void add(kj::StringPtr name, kj::StringPtr value) {
    KJ_IF_SOME(id, table.stringToId(name)) {
      auto iter = indexed.find(id.hashCode());
      if (iter == indexed.end()) {
        set(id, value);
      } else if (sameName(name, "set-cookie")) {
        unindexed.add(kj::str(name), kj::str(value));
      } else {
        iter->second.value = kj::str(iter->second.value, ", ", value);
      }
    } else {
      unindexed.add(kj::str(name), kj::str(value));
    }
  }
  void unset(kj::StringPtr name) {
    KJ_IF_SOME(id, table.stringToId(name)) {
      indexed.erase(id.hashCode());
    }
    kj::Vector<std::pair<kj::String, kj::String>> kept;
    for (auto& entry: unindexed) {
      if (!sameName(entry.first, name)) kept.add(kj::mv(entry));
    }
    unindexed = kj::mv(kept);
  }
  kj::String toString() const {
    kj::Vector<kj::String> lines;
    for (auto& entry: indexed) {
      lines.add(kj::str(table.idToString(entry.second.id), ": ", entry.second.value, "\r\n"));
    }
    for (auto& entry: unindexed) {
      lines.add(kj::str(entry.first, ": ", entry.second, "\r\n"));
    }
    lines.add(kj::str("\r\n"));
    return kj::strArray(lines, "");
  }
};

KJ_TEST("HttpHeaders match a model under random changes") {
  for (uint tableSize: {20u, 300u}) {
    HttpHeaderTable::Builder builder;
    kj::Vector<kj::String> names;  // The table refers to them.
    kj::Vector<HttpHeaderId> ids;
    for (auto i: kj::range(0u, tableSize)) {
      ids.add(builder.add(names.add(kj::str("X-H", i))));
    }
    ids.add(builder.add("Set-Cookie"));
    auto table = builder.build();

    kj::Vector<kj::String> pool;  // Values and names the header sets refer to.
    uint64_t state = 0x1234567 + tableSize;
    auto next = [&](uint bound) {
      state = state * 6364136223846793005ull + 1442695040888963407ull;
      return static_cast<uint>((state >> 33) % bound);
    };
    auto someName = [&]() -> kj::StringPtr {
      switch (next(4)) {
        case 0: return pool.add(kj::str("x-h", next(tableSize)));
        case 1: return pool.add(kj::str("X-Un", next(4)));
        case 2: return next(2) ? "Set-Cookie"_kj : "set-cookie"_kj;
        default: return pool.add(kj::str("X-H", next(tableSize)));
      }
    };
    auto someValue = [&]() -> kj::StringPtr {
      return next(8) == 0 ? ""_kj : pool.add(kj::str("v", next(1000)));
    };

    for (uint round = 0; round < 200; round++) {
      HttpHeaders base(*table);
      HeaderModel baseModel(*table);
      auto change = [&](HttpHeaders& headers, HeaderModel& model) {
        switch (next(5)) {
          case 0: {
            auto& id = ids[next(ids.size())];
            auto value = someValue();
            headers.setPtr(id, value);
            model.set(id, value);
            break;
          }
          case 1: {
            auto& id = ids[next(ids.size())];
            headers.unset(id);
            model.indexed.erase(id.hashCode());
            break;
          }
          case 2:
          case 3: {
            auto name = someName();
            auto value = someValue();
            headers.addPtrPtr(name, value);
            model.add(name, value);
            break;
          }
          case 4: {
            auto name = someName();
            headers.unset(name);
            model.unset(name);
            break;
          }
        }
      };

      for (uint i = next(60); i > 0; i--) {
        change(base, baseModel);
        KJ_ASSERT(base.toString() == baseModel.toString(), round, i);
        KJ_ASSERT(base.size() == baseModel.indexed.size() + baseModel.unindexed.size(), round, i);
      }

      // Copies match, and keep matching after either side changes.
      auto deep = base.clone();
      auto shallow = base.cloneShallow();
      KJ_ASSERT(deep.toString() == baseModel.toString(), round);
      KJ_ASSERT(shallow.toString() == baseModel.toString(), round);
      auto shallowModel = baseModel.copy();
      for (uint i = next(20); i > 0; i--) change(shallow, shallowModel);
      KJ_ASSERT(shallow.toString() == shallowModel.toString(), round);
      KJ_ASSERT(base.toString() == baseModel.toString(), round);

      // A deep copy doesn't need the strings the original refers to. (Drop every set that refers
      // to `pool` first: debug builds check that no pointer into a string outlives it.)
      auto deepModel = baseModel.copy();
      base = HttpHeaders(*table);
      shallow = HttpHeaders(*table);
      pool.clear();
      KJ_ASSERT(deep.toString() == deepModel.toString(), round);
      auto moved = kj::mv(deep);
      KJ_ASSERT(moved.toString() == deepModel.toString(), round);
      KJ_ASSERT(deep.size() == 0, round);

      for (auto& id: ids) {
        auto expected = deepModel.indexed.find(id.hashCode());
        KJ_IF_SOME(value, moved.get(id)) {
          KJ_ASSERT(expected != deepModel.indexed.end() && expected->second.value == value,
              round);
        } else {
          KJ_ASSERT(expected == deepModel.indexed.end(), round);
        }
      }
    }
  }
}

KJ_TEST("HttpHeaders Set-Cookie handling") {
  HttpHeaderTable::Builder builder;
  auto hCookie = builder.add("Cookie");
  auto hSetCookie = builder.add("Set-Cookie");
  auto table = builder.build();

  HttpHeaders headers(*table);
  headers.setPtr(hCookie, "Foo");
  headers.addPtrPtr("Cookie", "Bar");
  headers.addPtrPtr("Cookie", "Baz");
  headers.setPtr(hSetCookie, "Foo");
  headers.addPtrPtr("Set-Cookie", "Bar");
  headers.addPtrPtr("Set-Cookie", "Baz");

  auto text = headers.toString();
  KJ_EXPECT(text ==
      "Cookie: Foo, Bar, Baz\r\n"
      "Set-Cookie: Foo\r\n"
      "Set-Cookie: Bar\r\n"
      "Set-Cookie: Baz\r\n"
      "\r\n", text);
}

// =======================================================================================

class ReadFragmenter final: public kj::AsyncIoStream {
public:
  ReadFragmenter(AsyncIoStream& inner, size_t limit): inner(inner), limit(limit) {}

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner.tryRead(buffer, minBytes, kj::max(minBytes, kj::min(limit, maxBytes)));
  }

  Maybe<uint64_t> tryGetLength() override { return inner.tryGetLength(); }

  Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) override {
    return inner.pumpTo(output, amount);
  }

  Promise<void> write(ArrayPtr<const byte> buffer) override {
    return inner.write(buffer);
  }
  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return inner.write(pieces);
  }

  Maybe<Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input, uint64_t amount) override {
    return inner.tryPumpFrom(input, amount);
  }

  Promise<void> whenWriteDisconnected() override {
    return inner.whenWriteDisconnected();
  }

  void shutdownWrite() override {
    return inner.shutdownWrite();
  }

  void abortRead() override { return inner.abortRead(); }

  void getsockopt(int level, int option, void* value, uint* length) override {
    return inner.getsockopt(level, option, value, length);
  }
  void setsockopt(int level, int option, const void* value, uint length) override {
    return inner.setsockopt(level, option, value, length);
  }

  void getsockname(struct sockaddr* addr, uint* length) override {
    return inner.getsockname(addr, length);
  }
  void getpeername(struct sockaddr* addr, uint* length) override {
    return inner.getsockname(addr, length);
  }

private:
  kj::AsyncIoStream& inner;
  size_t limit;
};

template <typename T>
class InitializeableArray: public Array<T> {
public:
  InitializeableArray(std::initializer_list<T> init)
      : Array<T>(kj::heapArray(init)) {}
};

enum Side { BOTH, CLIENT_ONLY, SERVER_ONLY };

struct HeaderTestCase {
  HttpHeaderId id;
  kj::StringPtr value;
};

struct HttpRequestTestCase {
  kj::StringPtr raw;

  HttpMethod method;
  kj::StringPtr path;
  InitializeableArray<HeaderTestCase> requestHeaders;
  kj::Maybe<uint64_t> requestBodySize;
  InitializeableArray<kj::StringPtr> requestBodyParts;

  Side side = BOTH;
};

struct HttpResponseTestCase {
  kj::StringPtr raw;

  uint64_t statusCode;
  kj::StringPtr statusText;
  InitializeableArray<HeaderTestCase> responseHeaders;
  kj::Maybe<uint64_t> responseBodySize;
  InitializeableArray<kj::StringPtr> responseBodyParts;

  HttpMethod method = HttpMethod::GET;

  Side side = BOTH;
};

struct HttpTestCase {
  HttpRequestTestCase request;
  HttpResponseTestCase response;
};

kj::Promise<void> writeEach(kj::AsyncOutputStream& out, kj::ArrayPtr<const kj::StringPtr> parts) {
  for (auto part: parts) co_await out.write(part.asBytes());
}

kj::Promise<void> expectRead(kj::AsyncInputStream& in, kj::StringPtr expected) {
  if (expected.size() == 0) return kj::READY_NOW;

  auto buffer = kj::heapArray<char>(expected.size());

  auto promise = in.tryRead(buffer.begin(), 1, buffer.size());
  return promise.then([&in,expected,buffer=kj::mv(buffer)](size_t amount) {
    if (amount == 0) {
      KJ_FAIL_ASSERT("expected data never sent", expected);
    }

    auto actual = buffer.first(amount);
    if (actual != expected.asBytes().first(amount)) {
      KJ_FAIL_ASSERT("data from stream doesn't match expected", expected, actual);
    }

    return expectRead(in, expected.slice(amount));
  });
}

kj::Promise<void> expectRead(kj::AsyncInputStream& in, kj::ArrayPtr<const byte> expected) {
  if (expected.size() == 0) return kj::READY_NOW;

  auto buffer = kj::heapArray<byte>(expected.size());

  auto promise = in.tryRead(buffer.begin(), 1, buffer.size());
  return promise.then([&in,expected,buffer=kj::mv(buffer)](size_t amount) {
    if (amount == 0) {
      KJ_FAIL_ASSERT("expected data never sent", expected);
    }

    auto actual = buffer.first(amount);
    if (actual != expected.first(amount)) {
      KJ_FAIL_ASSERT("data from stream doesn't match expected", expected, actual);
    }

    return expectRead(in, expected.slice(amount, expected.size()));
  });
}

kj::Promise<void> expectEnd(kj::AsyncInputStream& in) {
  static char buffer;

  auto promise = in.tryRead(&buffer, 1, 1);
  return promise.then([](size_t amount) {
    KJ_ASSERT(amount == 0, "expected EOF");
  });
}

void testHttpClientRequest(kj::WaitScope& waitScope, const HttpRequestTestCase& testCase,
                           kj::TwoWayPipe pipe) {

  auto serverTask = expectRead(*pipe.ends[1], testCase.raw).then([&]() {
    static const auto SIMPLE_RESPONSE =
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 0\r\n"
        "\r\n"_kjb;
    return pipe.ends[1]->write(SIMPLE_RESPONSE);
  }).then([&]() -> kj::Promise<void> {
    return kj::NEVER_DONE;
  });

  HttpHeaderTable table;
  auto client = newHttpClient(table, *pipe.ends[0]);

  HttpHeaders headers(table);
  for (auto& header: testCase.requestHeaders) {
    headers.setPtr(header.id, header.value);
  }

  auto request = client->request(testCase.method, testCase.path, headers, testCase.requestBodySize);
  if (testCase.requestBodyParts.size() > 0) {
    writeEach(*request.body, testCase.requestBodyParts).wait(waitScope);
  }
  request.body = nullptr;
  auto clientTask = request.response
      .then([&](HttpClient::Response&& response) {
    auto promise = response.body->readAllText();
    return promise.attach(kj::mv(response.body));
  }).ignoreResult();

  serverTask.exclusiveJoin(kj::mv(clientTask)).wait(waitScope);

  // Verify no more data written by client.
  client = nullptr;
  pipe.ends[0]->shutdownWrite();
  KJ_EXPECT(pipe.ends[1]->readAllText().wait(waitScope) == "");
}

void testHttpClientResponse(kj::WaitScope& waitScope, const HttpResponseTestCase& testCase,
                            size_t readFragmentSize, kj::TwoWayPipe pipe) {
  ReadFragmenter fragmenter(*pipe.ends[0], readFragmentSize);

  auto expectedReqText = testCase.method == HttpMethod::GET || testCase.method == HttpMethod::HEAD
      ? kj::str(testCase.method, " / HTTP/1.1\r\n\r\n")
      : kj::str(testCase.method, " / HTTP/1.1\r\nContent-Length: 0\r\n");

  auto serverTask = expectRead(*pipe.ends[1], expectedReqText).then([&]() {
    return pipe.ends[1]->write(testCase.raw.asBytes());
  }).then([&]() -> kj::Promise<void> {
    pipe.ends[1]->shutdownWrite();
    return kj::NEVER_DONE;
  });

  HttpHeaderTable table;
  auto client = newHttpClient(table, fragmenter);

  HttpHeaders headers(table);
  auto request = client->request(testCase.method, "/", headers, uint64_t(0));
  request.body = nullptr;
  auto clientTask = request.response
      .then([&](HttpClient::Response&& response) {
    KJ_EXPECT(response.statusCode == testCase.statusCode);
    KJ_EXPECT(response.statusText == testCase.statusText);

    for (auto& header: testCase.responseHeaders) {
      KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(header.id)) == header.value);
    }
    auto promise = response.body->readAllText();
    return promise.attach(kj::mv(response.body));
  }).then([&](kj::String body) {
    KJ_EXPECT(body == kj::strArray(testCase.responseBodyParts, ""), body);
  });

  serverTask.exclusiveJoin(kj::mv(clientTask)).wait(waitScope);

  // Verify no more data written by client.
  client = nullptr;
  pipe.ends[0]->shutdownWrite();
  KJ_EXPECT(pipe.ends[1]->readAllText().wait(waitScope) == "");
}

void testHttpClient(kj::WaitScope& waitScope, HttpHeaderTable& table,
                    HttpClient& client, const HttpTestCase& testCase) {
  KJ_CONTEXT(testCase.request.raw, testCase.response.raw);

  HttpHeaders headers(table);
  for (auto& header: testCase.request.requestHeaders) {
    headers.setPtr(header.id, header.value);
  }

  auto request = client.request(
      testCase.request.method, testCase.request.path, headers, testCase.request.requestBodySize);
  for (auto& part: testCase.request.requestBodyParts) {
    request.body->write(part.asBytes()).wait(waitScope);
  }
  request.body = nullptr;

  auto response = request.response.wait(waitScope);

  KJ_EXPECT(response.statusCode == testCase.response.statusCode);
  auto body = response.body->readAllText().wait(waitScope);
  if (testCase.request.method == HttpMethod::HEAD) {
    KJ_EXPECT(body == "");
  } else {
    KJ_EXPECT(body == kj::strArray(testCase.response.responseBodyParts, ""), body);
  }
}

class TestHttpService final: public HttpService {
public:
  TestHttpService(const HttpRequestTestCase& expectedRequest,
                  const HttpResponseTestCase& response,
                  HttpHeaderTable& table)
      : singleExpectedRequest(&expectedRequest),
        singleResponse(&response),
        responseHeaders(table) {}
  TestHttpService(kj::ArrayPtr<const HttpTestCase> testCases,
                  HttpHeaderTable& table)
      : singleExpectedRequest(nullptr),
        singleResponse(nullptr),
        testCases(testCases),
        responseHeaders(table) {}

  uint getRequestCount() { return requestCount; }

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& responseSender) override {
    auto& expectedRequest = testCases == nullptr ? *singleExpectedRequest :
        testCases[requestCount % testCases.size()].request;
    auto& response = testCases == nullptr ? *singleResponse :
        testCases[requestCount % testCases.size()].response;

    ++requestCount;

    KJ_EXPECT(method == expectedRequest.method, method);
    KJ_EXPECT(url == expectedRequest.path, url);

    for (auto& header: expectedRequest.requestHeaders) {
      KJ_EXPECT(KJ_ASSERT_NONNULL(headers.get(header.id)) == header.value);
    }

    auto size = requestBody.tryGetLength();
    KJ_IF_SOME(expectedSize, expectedRequest.requestBodySize) {
      KJ_IF_SOME(s, size) {
        KJ_EXPECT(s == expectedSize, s);
      } else {
        KJ_FAIL_EXPECT("tryGetLength() returned nullptr; expected known size");
      }
    } else {
      KJ_EXPECT(size == kj::none);
    }

    return requestBody.readAllText()
        .then([this,&expectedRequest,&response,&responseSender](kj::String text) {
      KJ_EXPECT(text == kj::strArray(expectedRequest.requestBodyParts, ""), text);

      responseHeaders.clear();
      for (auto& header: response.responseHeaders) {
        responseHeaders.setPtr(header.id, header.value);
      }

      auto stream = responseSender.send(response.statusCode, response.statusText,
                                        responseHeaders, response.responseBodySize);
      auto promise = writeEach(*stream, response.responseBodyParts);
      return promise.attach(kj::mv(stream));
    });
  }

private:
  const HttpRequestTestCase* singleExpectedRequest;
  const HttpResponseTestCase* singleResponse;
  kj::ArrayPtr<const HttpTestCase> testCases;
  HttpHeaders responseHeaders;
  uint requestCount = 0;
};

void testHttpServerRequest(kj::WaitScope& waitScope, kj::Timer& timer,
                           const HttpRequestTestCase& requestCase,
                           const HttpResponseTestCase& responseCase,
                           kj::TwoWayPipe pipe) {
  HttpHeaderTable table;
  TestHttpService service(requestCase, responseCase, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  pipe.ends[1]->write(requestCase.raw.asBytes()).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1], responseCase.raw).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_EXPECT(service.getRequestCount() == 1);
}

kj::ArrayPtr<const HttpRequestTestCase> requestTestCases() {
  static const auto HUGE_STRING = kj::strArray(kj::repeat("abcdefgh", 4096), "");
  static const auto HUGE_REQUEST = kj::str(
      "GET / HTTP/1.1\r\n"
      "Host: ", HUGE_STRING, "\r\n"
      "\r\n");

  static const HttpRequestTestCase REQUEST_TEST_CASES[] {
    {
      "GET /foo/bar HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n",

      HttpMethod::GET,
      "/foo/bar",
      {{HttpHeaderId::HOST, "example.com"}},
      uint64_t(0), {},
    },

    {
      "HEAD /foo/bar HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n",

      HttpMethod::HEAD,
      "/foo/bar",
      {{HttpHeaderId::HOST, "example.com"}},
      uint64_t(0), {},
    },

    {
      "POST / HTTP/1.1\r\n"
      "Content-Length: 9\r\n"
      "Host: example.com\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "foobarbaz",

      HttpMethod::POST,
      "/",
      {
        {HttpHeaderId::HOST, "example.com"},
        {HttpHeaderId::CONTENT_TYPE, "text/plain"},
      },
      9, { "foo", "bar", "baz" },
    },

    {
      "POST / HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Host: example.com\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "3\r\n"
      "foo\r\n"
      "6\r\n"
      "barbaz\r\n"
      "0\r\n"
      "\r\n",

      HttpMethod::POST,
      "/",
      {
        {HttpHeaderId::HOST, "example.com"},
        {HttpHeaderId::CONTENT_TYPE, "text/plain"},
      },
      kj::none, { "foo", "barbaz" },
    },

    {
      "POST / HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Host: example.com\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "1d\r\n"
      "0123456789abcdef0123456789abc\r\n"
      "0\r\n"
      "\r\n",

      HttpMethod::POST,
      "/",
      {
        {HttpHeaderId::HOST, "example.com"},
        {HttpHeaderId::CONTENT_TYPE, "text/plain"},
      },
      kj::none, { "0123456789abcdef0123456789abc" },
    },

    {
      HUGE_REQUEST,

      HttpMethod::GET,
      "/",
      {{HttpHeaderId::HOST, HUGE_STRING}},
      uint64_t(0), {}
    },

    {
      "GET /foo/bar HTTP/1.1\r\n"
      "Content-Length: 6\r\n"
      "Host: example.com\r\n"
      "\r\n"
      "foobar",

      HttpMethod::GET,
      "/foo/bar",
      {{HttpHeaderId::HOST, "example.com"}},
      uint64_t(6), { "foobar" },
    },

    {
      "GET /foo/bar HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Host: example.com\r\n"
      "\r\n"
      "3\r\n"
      "foo\r\n"
      "3\r\n"
      "bar\r\n"
      "0\r\n"
      "\r\n",

      HttpMethod::GET,
      "/foo/bar",
      {{HttpHeaderId::HOST, "example.com"},
       {HttpHeaderId::TRANSFER_ENCODING, "chunked"}},
      kj::none, { "foo", "bar" },
    }
  };

  // TODO(cleanup): A bug in GCC 4.8, fixed in 4.9, prevents REQUEST_TEST_CASES from implicitly
  //   casting to our return type.
  return kj::arrayPtr(REQUEST_TEST_CASES, kj::size(REQUEST_TEST_CASES));
}

kj::ArrayPtr<const HttpResponseTestCase> responseTestCases() {
  static const HttpResponseTestCase RESPONSE_TEST_CASES[] {
    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/plain\r\n"
      "Connection: close\r\n"
      "\r\n"
      "baz qux",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      kj::none, {"baz qux"},

      HttpMethod::GET,
      CLIENT_ONLY,   // Server never sends connection: close
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/plain\r\n"
      "Transfer-Encoding: identity\r\n"
      "Content-Length: foobar\r\n"  // intentionally wrong
      "\r\n"
      "baz qux",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      kj::none, {"baz qux"},

      HttpMethod::GET,
      CLIENT_ONLY,   // Server never sends transfer-encoding: identity
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "baz qux",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      kj::none, {"baz qux"},

      HttpMethod::GET,
      CLIENT_ONLY,   // Server never sends non-delimited message
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 123\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      123, {},

      HttpMethod::HEAD,
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: foobar\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"},
       {HttpHeaderId::CONTENT_LENGTH, "foobar"}},
      123, {},

      HttpMethod::HEAD,
    },

    // Zero-length expected size response to HEAD request has no Content-Length header.
    {
      "HTTP/1.1 200 OK\r\n"
      "\r\n",

      200, "OK",
      {},
      uint64_t(0), {},

      HttpMethod::HEAD,
    },

    {
      "HTTP/1.1 204 No Content\r\n"
      "\r\n",

      204, "No Content",
      {},
      uint64_t(0), {},
    },

    {
      "HTTP/1.1 205 Reset Content\r\n"
      "Content-Length: 0\r\n"
      "\r\n",

      205, "Reset Content",
      {},
      uint64_t(0), {},
    },

    {
      "HTTP/1.1 304 Not Modified\r\n"
      "\r\n",

      304, "Not Modified",
      {},
      uint64_t(0), {},
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 8\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "quxcorge",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      8, { "qux", "corge" }
    },

    {
      "HTTP/1.1 200 OK\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "3\r\n"
      "qux\r\n"
      "5\r\n"
      "corge\r\n"
      "0\r\n"
      "\r\n",

      200, "OK",
      {{HttpHeaderId::CONTENT_TYPE, "text/plain"}},
      kj::none, { "qux", "corge" }
    },
  };

  // TODO(cleanup): A bug in GCC 4.8, fixed in 4.9, prevents RESPONSE_TEST_CASES from implicitly
  //   casting to our return type.
  return kj::arrayPtr(RESPONSE_TEST_CASES, kj::size(RESPONSE_TEST_CASES));
}

KJ_TEST("HttpClient requests") {
  KJ_HTTP_TEST_SETUP_IO;

  for (auto& testCase: requestTestCases()) {
    if (testCase.side == SERVER_ONLY) continue;
    KJ_CONTEXT(testCase.raw);
    testHttpClientRequest(waitScope, testCase, KJ_HTTP_TEST_CREATE_2PIPE);
  }
}

KJ_TEST("HttpClient responses") {
  KJ_HTTP_TEST_SETUP_IO;
  size_t FRAGMENT_SIZES[] = { 1, 2, 3, 4, 5, 6, 7, 8, 16, 31, kj::maxValue };

  for (auto& testCase: responseTestCases()) {
    if (testCase.side == SERVER_ONLY) continue;
    for (size_t fragmentSize: FRAGMENT_SIZES) {
      KJ_CONTEXT(testCase.raw, fragmentSize);
      testHttpClientResponse(waitScope, testCase, fragmentSize, KJ_HTTP_TEST_CREATE_2PIPE);
    }
  }
}

KJ_TEST("HttpClient canceled write") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto serverPromise = pipe.ends[1]->readAllText();

  {
    HttpHeaderTable table;
    auto client = newHttpClient(table, *pipe.ends[0]);

    auto body = kj::heapArray<byte>(4096);
    body.asPtr().fill(0xcf);

    auto req = client->request(HttpMethod::POST, "/", HttpHeaders(table), uint64_t(4096));

    // Note: This poll() forces the server to receive what was written so far. Otherwise,
    //   cancelling the write below may in fact cancel the previous write as well.
    KJ_EXPECT(!serverPromise.poll(waitScope));

    // Start a write and immediately cancel it.
    {
      auto ignore KJ_UNUSED = req.body->write(body);
    }

    KJ_EXPECT_THROW_MESSAGE("overwrote", req.body->write("foo"_kjb).wait(waitScope));
    req.body = nullptr;

    KJ_EXPECT(!serverPromise.poll(waitScope));

    KJ_EXPECT_THROW_MESSAGE("can't start new request until previous request body",
        client->request(HttpMethod::GET, "/", HttpHeaders(table)).response.wait(waitScope));
  }

  pipe.ends[0]->shutdownWrite();
  auto text = serverPromise.wait(waitScope);
  KJ_EXPECT(text == "POST / HTTP/1.1\r\nContent-Length: 4096\r\n\r\n", text);
}

KJ_TEST("HttpClient chunked body gather-write") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto serverPromise = pipe.ends[1]->readAllText();

  {
    HttpHeaderTable table;
    auto client = newHttpClient(table, *pipe.ends[0]);

    auto req = client->request(HttpMethod::POST, "/", HttpHeaders(table));

    kj::ArrayPtr<const byte> bodyParts[] = {
      "foo"_kjb, " "_kjb,
      "bar"_kjb, " "_kjb,
      "baz"_kjb
    };

    req.body->write(kj::arrayPtr(bodyParts, kj::size(bodyParts))).wait(waitScope);
    req.body = nullptr;

    // Wait for a response so the client has a chance to end the request body with a 0-chunk.
    kj::StringPtr responseText = "HTTP/1.1 204 No Content\r\n\r\n";
    pipe.ends[1]->write(responseText.asBytes()).wait(waitScope);
    auto response = req.response.wait(waitScope);
  }

  pipe.ends[0]->shutdownWrite();

  auto text = serverPromise.wait(waitScope);
  KJ_EXPECT(text == "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "b\r\nfoo bar baz\r\n0\r\n\r\n", text);
}

KJ_TEST("HttpClient fixed-length body tryWriteSync") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  {
    HttpHeaderTable table;
    auto client = newHttpClient(table, *pipe.ends[0]);

    auto req = client->request(HttpMethod::POST, "/", HttpHeaders(table), uint64_t(6));

    // The headers are still queued and have not been flushed, so a synchronous body write is
    // refused.
    KJ_EXPECT(!req.body->tryWriteSync("foo"_kjb));

    // Write the first part of the body asynchronously; this flushes the headers.
    auto readHeaders = expectRead(*pipe.ends[1],
        "POST / HTTP/1.1\r\nContent-Length: 6\r\n\r\nfoo");
    req.body->write("foo"_kjb).wait(waitScope);
    readHeaders.wait(waitScope);

    // Now start a read on the server end, then try a synchronous write.
    auto readBody = expectRead(*pipe.ends[1], "bar");
    if (!req.body->tryWriteSync("bar"_kjb)) {
#if KJ_HTTP_TEST_USE_OS_PIPE
      // OS sockets don't support synchronous writes; fall back to the async path.
      req.body->write("bar"_kjb).wait(waitScope);
#else
      KJ_FAIL_EXPECT("expected in-memory pipe to accept synchronous write");
      req.body->write("bar"_kjb).wait(waitScope);
#endif
    }
    readBody.wait(waitScope);
    req.body = nullptr;

    kj::StringPtr responseText = "HTTP/1.1 204 No Content\r\n\r\n";
    pipe.ends[1]->write(responseText.asBytes()).wait(waitScope);
    auto response = req.response.wait(waitScope);
    KJ_EXPECT(response.statusCode == 204);

    // A 204 response has no body; EOF is available synchronously.
    byte buf[8]{};
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.body->tryReadSync(arrayPtr(buf), 1)) == 0);
  }
}

KJ_TEST("HttpClient chunked body tryWriteSync") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  {
    HttpHeaderTable table;
    auto client = newHttpClient(table, *pipe.ends[0]);

    auto req = client->request(HttpMethod::POST, "/", HttpHeaders(table));

    // The headers are still queued and have not been flushed, so a synchronous body write is
    // refused.
    KJ_EXPECT(!req.body->tryWriteSync("foo"_kjb));

    // Write the first chunk asynchronously; this flushes the headers.
    auto readHeaders = expectRead(*pipe.ends[1],
        "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nfoo\r\n");
    req.body->write("foo"_kjb).wait(waitScope);
    readHeaders.wait(waitScope);

    // A single-buffer synchronous write is delivered as one complete chunk.
    {
      auto readChunk = expectRead(*pipe.ends[1], "3\r\nbar\r\n");
      if (!req.body->tryWriteSync("bar"_kjb)) {
#if KJ_HTTP_TEST_USE_OS_PIPE
        req.body->write("bar"_kjb).wait(waitScope);
#else
        KJ_FAIL_EXPECT("expected in-memory pipe to accept synchronous write");
        req.body->write("bar"_kjb).wait(waitScope);
#endif
      }
      readChunk.wait(waitScope);
    }

    // A gather synchronous write is delivered as a single chunk.
    {
      auto readChunk = expectRead(*pipe.ends[1], "6\r\nbazqux\r\n");
      kj::ArrayPtr<const byte> parts[] = {"baz"_kjb, "qux"_kjb};
      if (!req.body->tryWriteSync(kj::arrayPtr(parts, kj::size(parts)))) {
#if KJ_HTTP_TEST_USE_OS_PIPE
        req.body->write(kj::arrayPtr(parts, kj::size(parts))).wait(waitScope);
#else
        KJ_FAIL_EXPECT("expected in-memory pipe to accept synchronous write");
        req.body->write(kj::arrayPtr(parts, kj::size(parts))).wait(waitScope);
#endif
      }
      readChunk.wait(waitScope);
    }

    // Finish the body; the terminating chunk is written asynchronously via the queue.
    auto readEnd = expectRead(*pipe.ends[1], "0\r\n\r\n");
    req.body = nullptr;

    kj::StringPtr responseText = "HTTP/1.1 204 No Content\r\n\r\n";
    pipe.ends[1]->write(responseText.asBytes()).wait(waitScope);
    auto response = req.response.wait(waitScope);
    KJ_EXPECT(response.statusCode == 204);
    readEnd.wait(waitScope);
  }
}

KJ_TEST("HttpClient response body tryReadSync") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  auto client = newHttpClient(table, *pipe.ends[0]);

  auto req = client->request(HttpMethod::GET, "/", HttpHeaders(table));
  req.body = nullptr;

  auto serverTask = expectRead(*pipe.ends[1], "GET / HTTP/1.1\r\n\r\n")
      .then([&]() {
    return pipe.ends[1]->write("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nfoo"_kjb);
  });

  auto response = req.response.wait(waitScope);
  serverTask.wait(waitScope);
  KJ_EXPECT(response.statusCode == 200);

  byte buf[8]{};

  // At most three bytes are buffered. A failed probe must leave the asynchronous read intact.
  KJ_EXPECT(response.body->tryReadSync(arrayPtr(buf), 4) == kj::none);
  KJ_EXPECT(buf[0] == 0);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.body->tryGetLength()) == 6);

  KJ_EXPECT(response.body->tryRead(buf, 3, 3).wait(waitScope) == 3);
  KJ_EXPECT(arrayPtr(buf).first(3) == "foo"_kjb);
  auto writeRest = pipe.ends[1]->write("bar"_kjb);
  KJ_EXPECT(response.body->tryRead(buf, 3, 3).wait(waitScope) == 3);
  KJ_EXPECT(arrayPtr(buf).first(3) == "bar"_kjb);
  writeRest.wait(waitScope);

  // The reader reached Content-Length, so EOF is now available synchronously.
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.body->tryReadSync(arrayPtr(buf), 1)) == 0);
}

KJ_TEST("HttpClient chunked body pump from fixed length stream") {
  class FixedBodyStream final: public kj::AsyncInputStream {
    Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      auto n = kj::min(body.size(), maxBytes);
      n = kj::max(n, minBytes);
      n = kj::min(n, body.size());
      memcpy(buffer, body.begin(), n);
      body = body.slice(n);
      return n;
    }

    Maybe<uint64_t> tryGetLength() override { return body.size(); }

    kj::StringPtr body = "foo bar baz";
  };

  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto serverPromise = pipe.ends[1]->readAllText();

  {
    HttpHeaderTable table;
    auto client = newHttpClient(table, *pipe.ends[0]);

    auto req = client->request(HttpMethod::POST, "/", HttpHeaders(table));

    FixedBodyStream bodyStream;
    bodyStream.pumpTo(*req.body).wait(waitScope);
    req.body = nullptr;

    // Wait for a response so the client has a chance to end the request body with a 0-chunk.
    kj::StringPtr responseText = "HTTP/1.1 204 No Content\r\n\r\n";
    pipe.ends[1]->write(responseText.asBytes()).wait(waitScope);
    auto response = req.response.wait(waitScope);
  }

  pipe.ends[0]->shutdownWrite();

  auto text = serverPromise.wait(waitScope);
  KJ_EXPECT(text == "POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "b\r\nfoo bar baz\r\n0\r\n\r\n", text);
}

KJ_TEST("HttpServer handles 'chunked, chunked' as 'chunked'") {
  // Test that "Transfer-Encoding: chunked, chunked" is treated as equivalent to "chunked"
  // This is technically invalid per HTTP spec but needed for compatibility
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpRequestTestCase REQUEST_WITH_CHUNKED_CHUNKED = {
    "POST /foo HTTP/1.1\r\n"
    "Transfer-Encoding: chunked, chunked\r\n"
    "\r\n"
    "6\r\n"
    "foobar\r\n"
    "0\r\n"
    "\r\n",

    HttpMethod::POST,
    "/foo",
    {},
    kj::none,  // chunked encoding, no fixed length
    { "foobar" }
  };

  HttpRequestTestCase REQUEST_WITH_CHUNKED_CHUNKED_NO_SPACE = {
    "POST /bar HTTP/1.1\r\n"
    "Transfer-Encoding: chunked,chunked\r\n"
    "\r\n"
    "3\r\n"
    "baz\r\n"
    "0\r\n"
    "\r\n",

    HttpMethod::POST,
    "/bar",
    {},
    kj::none,  // chunked encoding, no fixed length
    { "baz" }
  };

  HttpResponseTestCase RESPONSE = {
    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 2\r\n"
    "\r\n"
    "ok",

    200, "OK",
    {},
    2, {"ok"}
  };

  // Test with "chunked, chunked" (with space)
  testHttpServerRequest(waitScope, timer, REQUEST_WITH_CHUNKED_CHUNKED, RESPONSE,
                        KJ_HTTP_TEST_CREATE_2PIPE);

  // Test with "chunked,chunked" (no space)
  testHttpServerRequest(waitScope, timer, REQUEST_WITH_CHUNKED_CHUNKED_NO_SPACE, RESPONSE,
                        KJ_HTTP_TEST_CREATE_2PIPE);
}

KJ_TEST("HttpServer requests") {
  HttpResponseTestCase RESPONSE = {
    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "\r\n"
    "foo",

    200, "OK",
    {},
    3, {"foo"}
  };

  HttpResponseTestCase HEAD_RESPONSE = {
    "HTTP/1.1 200 OK\r\n"
    "Content-Length: 3\r\n"
    "\r\n",

    200, "OK",
    {},
    3, {"foo"}
  };

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  for (auto& testCase: requestTestCases()) {
    if (testCase.side == CLIENT_ONLY) continue;
    KJ_CONTEXT(testCase.raw);
    testHttpServerRequest(waitScope, timer, testCase,
        testCase.method == HttpMethod::HEAD ? HEAD_RESPONSE : RESPONSE,
        KJ_HTTP_TEST_CREATE_2PIPE);
  }
}

KJ_TEST("HttpClient and HttpServer handle other methods") {
  auto block = KJ_ASSERT_NONNULL(HttpMethod::tryParse("BLOCK"_kj));

  // An OTHER method's request body is framed by its headers, like any other method's, so requests
  // can be pipelined after it.
  const HttpTestCase testCases[] = {
    {
      {
        "BLOCK /foo HTTP/1.1\r\n"
        "Content-Length: 6\r\n"
        "\r\n"
        "grault",

        block, "/foo", {}, uint64_t(6), { "grault" },
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 7\r\n"
        "\r\n"
        "foo bar",

        200, "OK", {}, 7, { "foo bar" }
      },
    },
    {
      {
        "GET / HTTP/1.1\r\n"
        "\r\n",

        HttpMethod::GET, "/", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 5\r\n"
        "\r\n"
        "corge",

        200, "OK", {}, 5, { "corge" }
      },
    },
  };

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  // The client sends OTHER methods as-is.
  for (auto& testCase: testCases) {
    KJ_CONTEXT(testCase.request.raw);
    testHttpClientRequest(waitScope, testCase.request, KJ_HTTP_TEST_CREATE_2PIPE);
  }

  // The server passes them to the service when allowed.
  {
    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
    HttpHeaderTable table;
    TestHttpService service(testCases, table);
    HttpServerSettings settings;
    settings.allowOtherMethods = true;
    HttpServer server(timer, table, service, settings);

    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    for (auto& testCase: testCases) {
      KJ_CONTEXT(testCase.request.raw, testCase.response.raw);
      pipe.ends[1]->write(testCase.request.raw.asBytes()).wait(waitScope);
      expectRead(*pipe.ends[1], testCase.response.raw).wait(waitScope);
    }

    pipe.ends[1]->shutdownWrite();
    listenTask.wait(waitScope);

    KJ_EXPECT(service.getRequestCount() == kj::size(testCases));
  }

  // By default, the server rejects them without calling the service.
  {
    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
    HttpHeaderTable table;
    TestHttpService service(testCases, table);
    HttpServer server(timer, table, service);

    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    pipe.ends[1]->write(testCases[0].request.raw.asBytes()).wait(waitScope);
    expectRead(*pipe.ends[1],
        "HTTP/1.1 501 Not Implemented\r\n"
        "Connection: close\r\n"
        "Content-Length: 35\r\n"
        "Content-Type: text/plain\r\n"
        "\r\n"
        "ERROR: Unrecognized request method."_kj).wait(waitScope);

    listenTask.wait(waitScope);

    KJ_EXPECT(service.getRequestCount() == 0);
  }
}

KJ_TEST("HttpServer gives a response body to every method but exactly HEAD") {
  // A method whose name only begins with HEAD is a different method than HEAD, and the response to
  // it has a body like any other.
  auto heads = KJ_ASSERT_NONNULL(HttpMethod::tryParse("HEADS"_kj));

  const HttpTestCase testCases[] = {
    {
      {
        "HEADS /foo HTTP/1.1\r\n"
        "\r\n",

        heads, "/foo", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 3\r\n"
        "\r\n"
        "foo",

        200, "OK", {}, 3, { "foo" }
      },
    },
    {
      {
        "HEAD /foo HTTP/1.1\r\n"
        "\r\n",

        HttpMethod::HEAD, "/foo", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 3\r\n"
        "\r\n",

        200, "OK", {}, 3, { "foo" }
      },
    },
  };

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  TestHttpService service(testCases, table);
  HttpServerSettings settings;
  settings.allowOtherMethods = true;
  HttpServer server(timer, table, service, settings);
  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  for (auto& testCase: testCases) {
    KJ_CONTEXT(testCase.request.raw, testCase.response.raw);
    pipe.ends[1]->write(testCase.request.raw.asBytes()).wait(waitScope);
    expectRead(*pipe.ends[1], testCase.response.raw).wait(waitScope);
  }

  pipe.ends[1]->shutdownWrite();
  listenTask.wait(waitScope);

  KJ_EXPECT(service.getRequestCount() == kj::size(testCases));
}

KJ_TEST("HttpServer responses") {
  HttpRequestTestCase REQUEST = {
    "GET / HTTP/1.1\r\n"
    "\r\n",

    HttpMethod::GET,
    "/",
    {},
    uint64_t(0), {},
  };

  HttpRequestTestCase HEAD_REQUEST = {
    "HEAD / HTTP/1.1\r\n"
    "\r\n",

    HttpMethod::HEAD,
    "/",
    {},
    uint64_t(0), {},
  };

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  for (auto& testCase: responseTestCases()) {
    if (testCase.side == CLIENT_ONLY) continue;
    KJ_CONTEXT(testCase.raw);
    testHttpServerRequest(waitScope, timer,
        testCase.method == HttpMethod::HEAD ? HEAD_REQUEST : REQUEST, testCase,
        KJ_HTTP_TEST_CREATE_2PIPE);
  }
}

// -----------------------------------------------------------------------------

kj::ArrayPtr<const HttpTestCase> pipelineTestCases() {
  static const HttpTestCase PIPELINE_TESTS[] = {
    {
      {
        "GET / HTTP/1.1\r\n"
        "\r\n",

        HttpMethod::GET, "/", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 7\r\n"
        "\r\n"
        "foo bar",

        200, "OK", {}, 7, { "foo bar" }
      },
    },

    {
      {
        "POST /foo HTTP/1.1\r\n"
        "Content-Length: 6\r\n"
        "\r\n"
        "grault",

        HttpMethod::POST, "/foo", {}, 6, { "grault" },
      },
      {
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Length: 13\r\n"
        "\r\n"
        "baz qux corge",

        404, "Not Found", {}, 13, { "baz qux corge" }
      },
    },

    // Throw a zero-size request/response into the pipeline to check for a bug that existed with
    // them previously.
    {
      {
        "POST /foo HTTP/1.1\r\n"
        "Content-Length: 0\r\n"
        "\r\n",

        HttpMethod::POST, "/foo", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 0\r\n"
        "\r\n",

        200, "OK", {}, uint64_t(0), {}
      },
    },

    // Also a zero-size chunked request/response.
    {
      {
        "POST /foo HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n",

        HttpMethod::POST, "/foo", {}, kj::none, {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n",

        200, "OK", {}, kj::none, {}
      },
    },

    {
      {
        "POST /bar HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "6\r\n"
        "garply\r\n"
        "5\r\n"
        "waldo\r\n"
        "0\r\n"
        "\r\n",

        HttpMethod::POST, "/bar", {}, kj::none, { "garply", "waldo" },
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "4\r\n"
        "fred\r\n"
        "5\r\n"
        "plugh\r\n"
        "0\r\n"
        "\r\n",

        200, "OK", {}, kj::none, { "fred", "plugh" }
      },
    },

    {
      {
        "HEAD / HTTP/1.1\r\n"
        "\r\n",

        HttpMethod::HEAD, "/", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 7\r\n"
        "\r\n",

        200, "OK", {}, 7, { "foo bar" }
      },
    },

    // Zero-length expected size response to HEAD request has no Content-Length header.
    {
      {
        "HEAD / HTTP/1.1\r\n"
        "\r\n",

        HttpMethod::HEAD, "/", {}, uint64_t(0), {},
      },
      {
        "HTTP/1.1 200 OK\r\n"
        "\r\n",

        200, "OK", {}, uint64_t(0), {}, HttpMethod::HEAD,
      },
    },
  };

  // TODO(cleanup): A bug in GCC 4.8, fixed in 4.9, prevents RESPONSE_TEST_CASES from implicitly
  //   casting to our return type.
  return kj::arrayPtr(PIPELINE_TESTS, kj::size(PIPELINE_TESTS));
}

KJ_TEST("HttpClient pipeline") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::Promise<void> writeResponsesPromise = kj::READY_NOW;
  for (auto& testCase: PIPELINE_TESTS) {
    writeResponsesPromise = writeResponsesPromise
        .then([&]() {
      return expectRead(*pipe.ends[1], testCase.request.raw);
    }).then([&]() {
      return pipe.ends[1]->write(testCase.response.raw.asBytes());
    });
  }

  HttpHeaderTable table;
  auto client = newHttpClient(table, *pipe.ends[0]);

  for (auto& testCase: PIPELINE_TESTS) {
    testHttpClient(waitScope, table, *client, testCase);
  }

  client = nullptr;
  pipe.ends[0]->shutdownWrite();

  writeResponsesPromise.wait(waitScope);
}

KJ_TEST("HttpClient parallel pipeline") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::Promise<void> readRequestsPromise = kj::READY_NOW;
  kj::Promise<void> writeResponsesPromise = kj::READY_NOW;
  for (auto& testCase: PIPELINE_TESTS) {
    auto forked = readRequestsPromise
        .then([&]() {
      return expectRead(*pipe.ends[1], testCase.request.raw);
    }).fork();
    readRequestsPromise = forked.addBranch();

    // Don't write each response until the corresponding request is received.
    auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
    promises.add(forked.addBranch());
    promises.add(kj::mv(writeResponsesPromise));
    writeResponsesPromise = kj::joinPromises(promises.finish()).then([&]() {
      return pipe.ends[1]->write(testCase.response.raw.asBytes());
    });
  }

  HttpHeaderTable table;
  auto client = newHttpClient(table, *pipe.ends[0]);

  auto responsePromises = KJ_MAP(testCase, PIPELINE_TESTS) {
    KJ_CONTEXT(testCase.request.raw, testCase.response.raw);

    HttpHeaders headers(table);
    for (auto& header: testCase.request.requestHeaders) {
      headers.setPtr(header.id, header.value);
    }

    auto request = client->request(
        testCase.request.method, testCase.request.path, headers, testCase.request.requestBodySize);
    for (auto& part: testCase.request.requestBodyParts) {
      request.body->write(part.asBytes()).wait(waitScope);
    }

    return kj::mv(request.response);
  };

  for (auto i: kj::indices(PIPELINE_TESTS)) {
    auto& testCase = PIPELINE_TESTS[i];
    auto response = responsePromises[i].wait(waitScope);

    KJ_EXPECT(response.statusCode == testCase.response.statusCode);
    auto body = response.body->readAllText().wait(waitScope);
    if (testCase.request.method == HttpMethod::HEAD) {
      KJ_EXPECT(body == "");
    } else {
      KJ_EXPECT(body == kj::strArray(testCase.response.responseBodyParts, ""), body);
    }
  }

  client = nullptr;
  pipe.ends[0]->shutdownWrite();

  writeResponsesPromise.wait(waitScope);
}

KJ_TEST("HttpServer pipeline") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  for (auto& testCase: PIPELINE_TESTS) {
    KJ_CONTEXT(testCase.request.raw, testCase.response.raw);
    pipe.ends[1]->write(testCase.request.raw.asBytes()).wait(waitScope);
    expectRead(*pipe.ends[1], testCase.response.raw).wait(waitScope);
  }

  pipe.ends[1]->shutdownWrite();
  listenTask.wait(waitScope);

  KJ_EXPECT(service.getRequestCount() == kj::size(PIPELINE_TESTS));
}

KJ_TEST("HttpServer parallel pipeline") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto allRequestText =
      kj::strArray(KJ_MAP(testCase, PIPELINE_TESTS) { return testCase.request.raw; }, "");
  auto allResponseText =
      kj::strArray(KJ_MAP(testCase, PIPELINE_TESTS) { return testCase.response.raw; }, "");

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  pipe.ends[1]->write(allRequestText.asBytes()).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  auto rawResponse = pipe.ends[1]->readAllText().wait(waitScope);
  KJ_EXPECT(rawResponse == allResponseText, rawResponse);

  listenTask.wait(waitScope);

  KJ_EXPECT(service.getRequestCount() == kj::size(PIPELINE_TESTS));
}

KJ_TEST("HttpClient <-> HttpServer") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[1]));
  auto client = newHttpClient(table, *pipe.ends[0]);

  for (auto& testCase: PIPELINE_TESTS) {
    testHttpClient(waitScope, table, *client, testCase);
  }

  client = nullptr;
  pipe.ends[0]->shutdownWrite();
  listenTask.wait(waitScope);
  KJ_EXPECT(service.getRequestCount() == kj::size(PIPELINE_TESTS));
}

// -----------------------------------------------------------------------------

KJ_TEST("HttpInputStream synchronous fixed-length reads stop at the next request") {
  KJ_HTTP_TEST_SETUP_IO;

  HttpHeaderTable table;
  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);
  auto write = pipe.out->write(
      "POST / HTTP/1.1\r\nContent-Length: 6\r\n\r\nfoobarGET /next HTTP/1.1\r\n\r\n"_kjb);
  auto req = input->readRequest().wait(waitScope);
  write.wait(waitScope);

  byte buf[8]{};
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryReadSync(arrayPtr(buf).first(3), 1)) == 3);
  KJ_EXPECT(arrayPtr(buf).first(3) == "foo"_kjb);
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryGetLength()) == 3);

  // The remaining body is shorter than the minimum, despite more bytes in the parser.
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryReadSync(arrayPtr(buf), 8)) == 3);
  KJ_EXPECT(arrayPtr(buf).first(3) == "bar"_kjb);
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryGetLength()) == 0);
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryReadSync(arrayPtr(buf), 1)) == 0);
  auto next = input->readRequest().wait(waitScope);
  KJ_EXPECT(next.url == "/next");
}

KJ_TEST("HttpInputStream synchronous fixed-length read with a partially buffered body") {
  KJ_HTTP_TEST_SETUP_IO;

  HttpHeaderTable table;
  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);
  auto write = pipe.out->write("POST / HTTP/1.1\r\nContent-Length: 6\r\n\r\nfoo"_kjb);
  auto req = input->readRequest().wait(waitScope);
  write.wait(waitScope);

  byte buf[8]{};
  KJ_EXPECT(req.body->tryReadSync(arrayPtr(buf), 4) == kj::none);
  KJ_EXPECT(buf[0] == 0);
  KJ_EXPECT(KJ_ASSERT_NONNULL(req.body->tryReadSync(arrayPtr(buf), 1)) == 3);
  KJ_EXPECT(arrayPtr(buf).first(3) == "foo"_kjb);
  KJ_EXPECT(req.body->tryReadSync(arrayPtr(buf), 1) == kj::none);
  auto rest = pipe.out->write("bar"_kjb);
  KJ_EXPECT(req.body->readAllText().wait(waitScope) == "bar");
  rest.wait(waitScope);
}

KJ_TEST("HttpInputStream requests") {
  KJ_HTTP_TEST_SETUP_IO;

  kj::HttpHeaderTable table;

  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);

  kj::Promise<void> writeQueue = kj::READY_NOW;

  for (auto& testCase: requestTestCases()) {
    writeQueue = writeQueue.then([&]() {
      return pipe.out->write(testCase.raw.asBytes());
    });
  }
  writeQueue = writeQueue.then([&]() {
    pipe.out = nullptr;
  });

  for (auto& testCase: requestTestCases()) {
    KJ_CONTEXT(testCase.raw);

    KJ_ASSERT(input->awaitNextMessage().wait(waitScope));

    auto req = input->readRequest().wait(waitScope);
    KJ_EXPECT(req.method == testCase.method);
    KJ_EXPECT(req.url == testCase.path);
    for (auto& header: testCase.requestHeaders) {
      KJ_EXPECT(KJ_ASSERT_NONNULL(req.headers.get(header.id)) == header.value);
    }
    auto body = req.body->readAllText().wait(waitScope);
    KJ_EXPECT(body == kj::strArray(testCase.requestBodyParts, ""));
  }

  writeQueue.wait(waitScope);
  KJ_EXPECT(!input->awaitNextMessage().wait(waitScope));
}

KJ_TEST("HttpInputStream responses") {
  KJ_HTTP_TEST_SETUP_IO;

  kj::HttpHeaderTable table;

  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);

  kj::Promise<void> writeQueue = kj::READY_NOW;

  for (auto& testCase: responseTestCases()) {
    if (testCase.side == CLIENT_ONLY) continue;  // skip Connection: close case.
    writeQueue = writeQueue.then([&]() {
      return pipe.out->write(testCase.raw.asBytes());
    });
  }
  writeQueue = writeQueue.then([&]() {
    pipe.out = nullptr;
  });

  for (auto& testCase: responseTestCases()) {
    if (testCase.side == CLIENT_ONLY) continue;  // skip Connection: close case.
    KJ_CONTEXT(testCase.raw);

    KJ_ASSERT(input->awaitNextMessage().wait(waitScope));

    auto resp = input->readResponse(testCase.method).wait(waitScope);
    KJ_EXPECT(resp.statusCode == testCase.statusCode);
    KJ_EXPECT(resp.statusText == testCase.statusText);
    for (auto& header: testCase.responseHeaders) {
      KJ_EXPECT(KJ_ASSERT_NONNULL(resp.headers.get(header.id)) == header.value);
    }
    auto body = resp.body->readAllText().wait(waitScope);
    KJ_EXPECT(body == kj::strArray(testCase.responseBodyParts, ""));
  }

  writeQueue.wait(waitScope);
  KJ_EXPECT(!input->awaitNextMessage().wait(waitScope));
}

KJ_TEST("HttpInputStream bare messages") {
  KJ_HTTP_TEST_SETUP_IO;

  kj::HttpHeaderTable table;

  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);

  kj::StringPtr messages =
      "Content-Length: 6\r\n"
      "\r\n"
      "foobar"
      "Content-Length: 11\r\n"
      "Content-Type: some/type\r\n"
      "\r\n"
      "bazquxcorge"
      "Transfer-Encoding: chunked\r\n"
      "\r\n"
      "6\r\n"
      "grault\r\n"
      "b\r\n"
      "garplywaldo\r\n"
      "0\r\n"
      "\r\n"_kj;

  kj::Promise<void> writeTask = pipe.out->write(messages.asBytes())
      .then([&]() { pipe.out = nullptr; });

  {
    KJ_ASSERT(input->awaitNextMessage().wait(waitScope));
    auto message = input->readMessage().wait(waitScope);
    KJ_EXPECT(KJ_ASSERT_NONNULL(message.headers.get(HttpHeaderId::CONTENT_LENGTH)) == "6");
    KJ_EXPECT(message.body->readAllText().wait(waitScope) == "foobar");
  }
  {
    KJ_ASSERT(input->awaitNextMessage().wait(waitScope));
    auto message = input->readMessage().wait(waitScope);
    KJ_EXPECT(KJ_ASSERT_NONNULL(message.headers.get(HttpHeaderId::CONTENT_LENGTH)) == "11");
    KJ_EXPECT(KJ_ASSERT_NONNULL(message.headers.get(HttpHeaderId::CONTENT_TYPE)) == "some/type");
    KJ_EXPECT(message.body->readAllText().wait(waitScope) == "bazquxcorge");
  }
  {
    KJ_ASSERT(input->awaitNextMessage().wait(waitScope));
    auto message = input->readMessage().wait(waitScope);
    KJ_EXPECT(KJ_ASSERT_NONNULL(message.headers.get(HttpHeaderId::TRANSFER_ENCODING)) == "chunked");
    KJ_EXPECT(message.body->readAllText().wait(waitScope) == "graultgarplywaldo");
  }

  writeTask.wait(waitScope);
  KJ_EXPECT(!input->awaitNextMessage().wait(waitScope));
}

KJ_TEST("HttpInputStream bare message grows buffer after exactly consumed body") {
  KJ_HTTP_TEST_SETUP_IO;

  kj::HttpHeaderTable table;
  auto pipe = kj::newOneWayPipe();
  auto input = newHttpInputStream(*pipe.in, table);

  auto first = kj::str("Content-Length: 6\r\n\r\nfoobar");
  auto firstWrite = pipe.out->write(first.asBytes());
  {
    auto message = input->readMessage().wait(waitScope);
    KJ_EXPECT(message.body->readAllText().wait(waitScope) == "foobar");
  }
  firstWrite.wait(waitScope);

  auto body = kj::strArray(kj::repeat("x"_kj, 5000), "");
  auto second = kj::str("Content-Length: ", body.size(), "\r\n\r\n", body);
  auto secondWrite = pipe.out->write(second.asBytes());
  {
    auto message = input->readMessage().wait(waitScope);
    KJ_EXPECT(message.body->readAllText().wait(waitScope) == body);
  }
  secondWrite.wait(waitScope);
}

// -----------------------------------------------------------------------------

KJ_TEST("WebSocket core protocol") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = newWebSocket(kj::mv(pipe.ends[0]), kj::none);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

  auto mediumString = kj::strArray(kj::repeat("123456789"_kj, 30), "");
  auto bigString = kj::strArray(kj::repeat("123456789"_kj, 10000), "");

  auto clientTask = client->send("hello"_kj)
      .then([&]() { return client->send(mediumString); })
      .then([&]() { return client->send(bigString); })
      .then([&]() { return client->send("world"_kjb); })
      .then([&]() { return client->close(1234, "bored"); })
      .then([&]() { KJ_EXPECT(client->sentByteCount() == 90307)});

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello");
  }

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == mediumString);
  }

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == bigString);
  }

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::Array<byte>>());
    KJ_EXPECT(kj::str(message.get<kj::Array<byte>>().asChars()) == "world");
  }

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 1234);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "bored");
    KJ_EXPECT(server->receivedByteCount() == 90307);
  }

  auto serverTask = server->close(4321, "whatever");

  {
    auto message = client->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 4321);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "whatever");
    KJ_EXPECT(client->receivedByteCount() == 12);
  }

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket fragmented") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

  byte DATA[] = {
    0x01, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',

    0x00, 0x03, 'w', 'o', 'r',

    0x80, 0x02, 'l', 'd',
  };

  auto clientTask = client->write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello world");
  }

  clientTask.wait(waitScope);
}

#if KJ_HAS_ZLIB
KJ_TEST("WebSocket compressed fragment") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, CompressionParameters{
      .outboundNoContextTakeover = false,
      .inboundNoContextTakeover = false,
      .outboundMaxWindowBits=15,
      .inboundMaxWindowBits=15,
  });

  // The message is "Hello", sent in two fragments, see the fragmented example at the bottom of:
  // https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.3.1
  byte COMPRESSED_DATA[] = {
    0x41, 0x03, 0xf2, 0x48, 0xcd,

    0x80, 0x04, 0xc9, 0xc9, 0x07, 0x00
  };

  auto clientTask = client->write(COMPRESSED_DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }

  clientTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

class FakeEntropySource final: public EntropySource {
public:
  void generate(kj::ArrayPtr<byte> buffer) override {
    static constexpr byte DUMMY[4] = { 12, 34, 56, 78 };

    for (auto i: kj::indices(buffer)) {
      buffer[i] = DUMMY[i % sizeof(DUMMY)];
    }
  }
};

KJ_TEST("WebSocket masked") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
  FakeEntropySource maskGenerator;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), maskGenerator);

  byte DATA[] = {
    0x81, 0x86, 12, 34, 56, 78, 'h' ^ 12, 'e' ^ 34, 'l' ^ 56, 'l' ^ 78, 'o' ^ 12, ' ' ^ 34,
  };

  auto clientTask = client->write(DATA);
  auto serverTask = server->send("hello "_kj);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello ");
  }

  expectRead(*client, DATA).wait(waitScope);

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket masked lengths, fragment alignments, and zero-byte masks") {
  KJ_HTTP_TEST_SETUP_IO;

  static constexpr byte MASKS[][4] = {
    {0x00, 0xaa, 0x00, 0x55},
    {0xde, 0xad, 0x00, 0xef},
    {0x00, 0x00, 0x00, 0x01},
    {0x80, 0x00, 0x00, 0x00},
    {0x12, 0x34, 0x56, 0x78},
  };

  auto buildMaskedFrame = [](bool fin, byte opcode, const byte mask[4],
                             kj::ArrayPtr<const byte> payload) {
    kj::Vector<byte> frame;
    frame.add((fin ? 0x80 : 0x00) | opcode);
    if (payload.size() < 126) {
      frame.add(0x80 | static_cast<byte>(payload.size()));
    } else if (payload.size() < 65536) {
      frame.add(0x80 | 126);
      frame.add(static_cast<byte>(payload.size() >> 8));
      frame.add(static_cast<byte>(payload.size() & 0xff));
    } else {
      frame.add(0x80 | 127);
      uint64_t len64 = payload.size();
      for (int shift = 56; shift >= 0; shift -= 8) {
        frame.add(static_cast<byte>((len64 >> shift) & 0xff));
      }
    }
    for (size_t i = 0; i < 4; i++) frame.add(mask[i]);
    for (size_t i = 0; i < payload.size(); i++) {
      frame.add(payload[i] ^ mask[i % 4]);
    }
    return frame.releaseAsArray();
  };

  // Exhaustively verify every length 0..136 crossed with every start offset 0..15 (using a
  // preceding fragment of length `offset` so the final fragment's `payloadTarget` lands at
  // `message.begin() + offset` with every alignment mod 16).
  {
    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto client = kj::mv(pipe.ends[0]);
    auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

    size_t maskIdx = 0;
    auto checkReceive = [&](size_t offset, size_t len, bool splitRead) {
      const byte* mask1 = MASKS[maskIdx % kj::size(MASKS)];
      const byte* mask2 = MASKS[(maskIdx + 1) % kj::size(MASKS)];
      maskIdx++;

      auto expected = kj::heapArray<byte>(offset + len);
      for (size_t i = 0; i < expected.size(); i++) {
        expected[i] = static_cast<byte>((i * 37 + offset * 13 + len * 7) & 0xff);
      }

      kj::Promise<void> writeTask = kj::READY_NOW;
      if (offset == 0) {
        auto frame = buildMaskedFrame(true, 0x02, mask2, expected);
        if (splitRead) {
          // Split header and payload across separate writes so receive() takes the deferred-read
          // unmask path (payloadLen > recvData.size()).
          size_t headerLen = (len < 126 ? 2 : (len < 65536 ? 4 : 10)) + 4;
          kj::ArrayPtr<const byte> headerPart = frame.slice(0, headerLen);
          kj::ArrayPtr<const byte> payloadPart = frame.slice(headerLen, frame.size());
          writeTask = client->write(headerPart)
              .then([&client, payloadPart]() {
                return kj::evalLater([&client, payloadPart]() {
                  return client->write(payloadPart);
                });
              })
              .attach(kj::mv(frame));
        } else {
          writeTask = client->write(frame).attach(kj::mv(frame));
        }
      } else {
        auto frame1 = buildMaskedFrame(false, 0x02, mask1, expected.slice(0, offset));
        auto frame2 = buildMaskedFrame(true, 0x00, mask2, expected.slice(offset, expected.size()));
        if (splitRead) {
          size_t header2Len = (len < 126 ? 2 : (len < 65536 ? 4 : 10)) + 4;
          kj::ArrayPtr<const byte> header2Part = frame2.slice(0, header2Len);
          kj::ArrayPtr<const byte> payload2Part = frame2.slice(header2Len, frame2.size());
          writeTask = client->write(frame1)
              .then([&client, header2Part]() {
                return kj::evalLater([&client, header2Part]() {
                  return client->write(header2Part);
                });
              })
              .then([&client, payload2Part]() {
                return kj::evalLater([&client, payload2Part]() {
                  return client->write(payload2Part);
                });
              })
              .attach(kj::mv(frame1), kj::mv(frame2));
        } else {
          auto parts = kj::heapArray<kj::ArrayPtr<const byte>>({frame1, frame2});
          auto partsPtr = parts.asPtr();
          writeTask = client->write(partsPtr).attach(kj::mv(frame1), kj::mv(frame2), kj::mv(parts));
        }
      }

      auto message = server->receive().wait(waitScope);
      writeTask.wait(waitScope);
      KJ_ASSERT(message.is<kj::Array<byte>>());
      KJ_EXPECT(message.get<kj::Array<byte>>() == expected, offset, len, splitRead);
    };

    for (size_t offset = 0; offset < 16; offset++) {
      for (size_t len = 0; len <= 136; len++) {
        checkReceive(offset, len, false);
      }
    }

    // Exercise multiple iterations of the 128-byte vector loop plus remainders, both buffered
    // and across split header/payload reads (hitting the separately inlined unmask path).
    static constexpr size_t LONG_LENS[] = {255, 256, 257, 1000, 4097, 65543};
    static constexpr size_t OFFSETS[] = {0, 1, 7, 15};
    for (size_t offset: OFFSETS) {
      for (size_t len: LONG_LENS) {
        checkReceive(offset, len, false);
        checkReceive(offset, len, true);
      }
    }
  }

  // Also verify masked send (client role) wire bytes directly against the reference byte-loop
  // encoder across all lengths 0..136 plus a large 4097-byte payload with zero-byte masks.
  {
    class SequenceEntropySource final: public EntropySource {
    public:
      void generate(ArrayPtr<byte> buffer) override {
        KJ_ASSERT(buffer.size() == 4);
        memcpy(buffer.begin(), MASKS[idx++ % kj::size(MASKS)], 4);
      }
    private:
      size_t idx = 0;
    };

    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
    SequenceEntropySource maskGenerator;
    auto clientWs = newWebSocket(kj::mv(pipe.ends[0]), maskGenerator);
    auto rawServer = kj::mv(pipe.ends[1]);

    size_t maskIdx = 0;
    auto testSend = [&](size_t len) {
      const byte* mask = MASKS[maskIdx++ % kj::size(MASKS)];
      auto payload = kj::heapArray<byte>(len);
      for (size_t i = 0; i < len; i++) {
        payload[i] = static_cast<byte>((i * 53 + len) & 0xff);
      }
      auto expectedFrame = buildMaskedFrame(true, 0x02, mask, payload);
      auto sendTask = clientWs->send(payload);
      expectRead(*rawServer, expectedFrame).wait(waitScope);
      sendTask.wait(waitScope);
    };

    for (size_t len = 0; len <= 136; len++) {
      testSend(len);
    }
    testSend(4097);
  }
}

class WebSocketErrorCatcher : public WebSocketErrorHandler {
public:
  kj::Vector<kj::WebSocket::ProtocolError> errors;

  kj::Exception handleWebSocketProtocolError(kj::WebSocket::ProtocolError protocolError) override {
    auto exception = KJ_EXCEPTION(FAILED, protocolError.description);
    errors.add(kj::mv(protocolError));
    return exception;
  }
};

void assertContainsWebSocketClose(kj::ArrayPtr<kj::byte> data, uint16_t code, kj::Maybe<kj::StringPtr> messageSubstr) {
  KJ_ASSERT(data.size() >= 2);  // The smallest possible Close frame has size 2.
  KJ_ASSERT(data.size() <= 127);  // Maximum size for control frames.
  KJ_ASSERT((data[0] & 0xf0) == 0x80);  // Only the FIN flag is set.
  KJ_ASSERT((data[0] & 0x0f) == 8);  // OPCODE_CLOSE

  size_t payloadSize = data[1] & 0x7f;

  if (payloadSize == 0) {
    // A Close frame with no body has no status code and no reason.
    KJ_ASSERT(code == 1005);
    KJ_ASSERT(messageSubstr == kj::none);
  } else {
    KJ_ASSERT(code != 1005);
  }
  auto payload = data.slice(2);

  KJ_ASSERT(payload.size() >= 2);  // The first two bytes are the status code, so we better have at least two bytes.
  uint16_t gotCode = (payload[0] << 8) | payload[1];
  KJ_ASSERT(gotCode == code);

  KJ_IF_SOME(needle, messageSubstr) {
    auto reason = kj::str(payload.asChars().slice(2));
    KJ_ASSERT(reason.contains(needle), reason, needle);
  }
}

KJ_TEST("WebSocket unexpected RSV bits") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x01, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',

    0xF0, 0x05, 'w', 'o', 'r', 'l', 'd'  // all RSV bits set, plus FIN
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {}, [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "RSV bits"_kjc);
}

KJ_TEST("WebSocket RSV1 on control frame") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    // Ping frame with FIN and RSV1 (per-message-compressed) set. RSV1 is only valid on the first
    // frame of a data message. On a control frame it caused the payload buffer to be allocated
    // four bytes larger than the payload actually written into it, and the whole buffer -- trailing
    // uninitialized bytes included -- was echoed back to the peer in the Pong reply.
    0xC9, 0x05, 'h', 'e', 'l', 'l', 'o'
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(256);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  auto serverTask = server->receive()
      .then([](auto&& m) { KJ_FAIL_EXPECT("expected the frame to be rejected"); },
            [](kj::Exception&& ex) {})
      .eagerlyEvaluate(nullptr);

  // Check the reply first: on unfixed builds the server replies with a Pong whose payload is
  // longer than the Ping we sent, rather than closing the connection.
  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "RSV1"_kjc);

  serverTask.wait(waitScope);
  KJ_ASSERT(errorCatcher.errors.size() == 1);
  KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
}

KJ_TEST("WebSocket RSV1 on continuation frame") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x01, 0x03, 'a', 'b', 'c',  // Text frame, not FIN
    0xC0, 0x03, 'd', 'e', 'f',  // Continuation frame with FIN and RSV1 set
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(256);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {},
        [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "RSV1"_kjc);
}

#if KJ_HAS_ZLIB
KJ_TEST("WebSocket RSV1 on close frame with compression enabled") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none,
      CompressionParameters {}, errorCatcher);

  byte DATA[] = {
    // Close frame with FIN and RSV1 set, status code 1000 and reason "bye". Unfixed builds
    // over-allocate by four bytes, so the reason string handed to the application is four bytes
    // of uninitialized heap longer than what the peer actually sent.
    0xC8, 0x05, 0x03, 0xE8, 'b', 'y', 'e'
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(256);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {},
        [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "RSV1"_kjc);
}
#endif // KJ_HAS_ZLIB

void expectWebSocketControlError(kj::ArrayPtr<const byte> frame, kj::StringPtr reason,
    kj::Maybe<CompressionParameters> compression) {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none,
      kj::mv(compression), errorCatcher);

  bool gotException = false;
  auto serverTask = server->receive().then([](auto&&) {},
      [&](kj::Exception&&) { gotException = true; });
  // A rejected header need not consume any payload, so the write may remain pending.
  auto clientWrite = client->write(frame);
  auto rawCloseMessage = kj::heapArray<byte>(129);
  size_t closeSize = reason.size() + 4;
  auto clientRead = client->tryRead(rawCloseMessage.begin(), closeSize, closeSize);
  serverTask.wait(waitScope);
  KJ_ASSERT(gotException);
  KJ_ASSERT(errorCatcher.errors.size() == 1);
  KJ_EXPECT(errorCatcher.errors[0].statusCode == 1002);
  auto nread = clientRead.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, reason);
}

void doWebSocketInvalidControlTest(kj::Maybe<CompressionParameters> compression) {
  for (byte opcode = 8; opcode <= 10; ++opcode) {
    const byte compressed[] = {
      static_cast<byte>(0xc0 | opcode), 0x04, 'd', 'a', 't', 'a',
    };
    expectWebSocketControlError(compressed,
        "Received frame had RSV1 set on a control or continuation frame", compression);
    // With no payload available, rejection must happen from the header alone.
    expectWebSocketControlError(kj::arrayPtr(compressed).first(2),
        "Received frame had RSV1 set on a control or continuation frame", compression);

    byte oversized[130] = {};
    oversized[0] = 0x80 | opcode;
    oversized[1] = 126;
    oversized[3] = 126;
    expectWebSocketControlError(oversized,
        "Received control frame with payload larger than 125 bytes", compression);
    expectWebSocketControlError(kj::arrayPtr(oversized).first(4),
        "Received control frame with payload larger than 125 bytes", compression);
  }
}

KJ_TEST("WebSocket rejects compressed and oversized control frames without compression") {
  doWebSocketInvalidControlTest(kj::none);
}

#if KJ_HAS_ZLIB
KJ_TEST("WebSocket rejects compressed and oversized control frames with compression") {
  doWebSocketInvalidControlTest(CompressionParameters{});
}

KJ_TEST("WebSocket control frames between compressed fragments retain their exact payload") {
  for (bool splitPayload: {false, true}) {
    for (size_t pingSize: {size_t(0), size_t(3), size_t(125)}) {
      KJ_HTTP_TEST_SETUP_IO;
      auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;
      auto client = kj::mv(pipe.ends[0]);
      auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, CompressionParameters{});

      // The compressed message is the RFC 7692 example "Hello". Interleaved control frames
      // retain their own payload length and do not use the data message's trailer storage.
      const byte firstFragment[] = {0x41, 0x03, 0xf2, 0x48, 0xcd};
      const byte pongAndLastFragment[] = {
        0x8a, 0x03, 'b', 'a', 'r',
        0x80, 0x04, 0xc9, 0xc9, 0x07, 0x00,
      };
      kj::Vector<byte> data;
      data.addAll(kj::arrayPtr(firstFragment));
      data.add(0x89);
      data.add(static_cast<byte>(pingSize));
      for (auto i: kj::zeroTo(pingSize)) data.add(static_cast<byte>(i));
      data.addAll(kj::arrayPtr(pongAndLastFragment));

      auto serverTask = server->receive();
      auto clientWrite = client->write(data.asPtr().first(splitPayload ? 7 : data.size()));
      if (splitPayload) {
        KJ_ASSERT(!serverTask.poll(waitScope));
        clientWrite.wait(waitScope);
        clientWrite = client->write(data.asPtr().slice(7));
      }
      auto message = serverTask.wait(waitScope);
      KJ_ASSERT(message.is<kj::String>());
      KJ_EXPECT(message.get<kj::String>() == "Hello");
      clientWrite.wait(waitScope);

      // A following close also verifies that no extra bytes follow the declared PONG payload.
      auto closeTask = server->close(1000, "");
      kj::Vector<byte> expected;
      expected.add(0x8a);
      expected.add(static_cast<byte>(pingSize));
      for (auto i: kj::zeroTo(pingSize)) expected.add(static_cast<byte>(i));
      const byte close[] = {0x88, 0x02, 0x03, 0xe8};
      expected.addAll(kj::arrayPtr(close));
      expectRead(*client, expected.asPtr()).wait(waitScope);
      closeTask.wait(waitScope);
    }
  }
}
#endif  // KJ_HAS_ZLIB

KJ_TEST("WebSocket unexpected continuation frame") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x80, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',  // Continuation frame with no start frame, plus FIN
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {}, [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "Unexpected continuation frame"_kjc);
}

KJ_TEST("WebSocket missing continuation frame") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x01, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',  // Start frame
    0x01, 0x06, 'w', 'o', 'r', 'l', 'd', '!',  // Another start frame
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {}, [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "Missing continuation frame"_kjc);
}

KJ_TEST("WebSocket fragmented control frame") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x09, 0x04, 'd', 'a', 't', 'a'  // Fragmented ping frame
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {}, [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "Received fragmented control frame"_kjc);
}

KJ_TEST("WebSocket unknown opcode") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  byte DATA[] = {
    0x85, 0x04, 'd', 'a', 't', 'a'  // 5 is a reserved opcode
  };

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->write(DATA).then([&]() {
    return client->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
  });

  {
    bool gotException = false;
    auto serverTask = server->receive().then([](auto&& m) {}, [&gotException](kj::Exception&& ex) { gotException = true; });
    serverTask.wait(waitScope);
    KJ_ASSERT(gotException);
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1002);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1002, "Unknown opcode 5"_kjc);
}

KJ_TEST("WebSocket unsolicited pong") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

  byte DATA[] = {
    0x01, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',

    0x8A, 0x03, 'f', 'o', 'o',

    0x80, 0x05, 'w', 'o', 'r', 'l', 'd',
  };

  auto clientTask = client->write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello world");
  }

  clientTask.wait(waitScope);
}

KJ_TEST("WebSocket many buffered pongs do not stack overflow") {
  // Regression test: many zero-length PONG (or PING) control frames already buffered
  // in the receive buffer must be handled iteratively. Previously, each control frame
  // caused a recursive call to receive(), and thousands of pre-buffered frames (e.g.
  // injected in HTTP upgrade leftover data) would exhaust the native stack.
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

  // Build a buffer with many zero-length PONG frames followed by a text message.
  // Each PONG frame is 2 bytes: 0x8A (FIN + opcode 0x0A) 0x00 (zero-length payload).
  // 10000 frames would overflow a typical 8 MB stack with the old recursive code.
  constexpr size_t NUM_PONGS = 10000;
  kj::Vector<byte> data(NUM_PONGS * 2 + 20);
  for (size_t i = 0; i < NUM_PONGS; i++) {
    data.add(0x8A);  // FIN + PONG opcode
    data.add(0x00);  // zero-length payload
  }

  // Append a text message "hello" so receive() has something to return.
  byte textFrame[] = { 0x81, 0x05, 'h', 'e', 'l', 'l', 'o' };
  for (auto b : textFrame) data.add(b);

  auto clientTask = client->write(data.asPtr().asBytes());

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello");
  }

  clientTask.wait(waitScope);
}

void doWebSocketPingTest(kj::Maybe<EntropySource&> maskGenerator) {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), maskGenerator);

  // Be extra-annoying by having the ping arrive between fragments.
  byte DATA[] = {
    0x01, 0x06, 'h', 'e', 'l', 'l', 'o', ' ',

    0x89, 0x03, 'f', 'o', 'o',

    0x80, 0x05, 'w', 'o', 'r', 'l', 'd',
  };

  auto clientTask = client->write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "hello world");
  }

  auto serverTask = server->send("bar"_kj);

  kj::ArrayPtr<const byte> expected;

  if (maskGenerator == kj::none) {
    static const byte EXPECTED[] = {
      0x8A, 0x03, 'f', 'o', 'o',  // pong
      0x81, 0x03, 'b', 'a', 'r',  // message
    };
    expected = EXPECTED;
  } else {
    static const byte EXPECTED[] = {
      0x8A, 0x83, 12, 34, 56, 78, 'f'^12, 'o'^34, 'o'^56,  // masked pong
      0x81, 0x83, 12, 34, 56, 78, 'b'^12, 'a'^34, 'r'^56,  // masked message
    };
    expected = EXPECTED;
  }

  expectRead(*client, expected).wait(waitScope);

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket ping") {
  doWebSocketPingTest(kj::none);
}

KJ_TEST("WebSocket ping with mask") {
  FakeEntropySource maskGenerator;
  doWebSocketPingTest(maskGenerator);
}

KJ_TEST("WebSocket ping mid-send") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto client = kj::mv(pipe.ends[0]);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none);

  auto bigString = kj::strArray(kj::repeat("12345678"_kj, 65536), "");
  auto serverTask = server->send(bigString).eagerlyEvaluate(nullptr);

  byte DATA[] = {
    0x89, 0x03, 'f', 'o', 'o',  // ping
    0x81, 0x03, 'b', 'a', 'r',  // some other message
  };

  auto clientTask = client->write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "bar");
  }

  byte EXPECTED1[] = { 0x81, 0x7f, 0, 0, 0, 0, 0, 8, 0, 0 };
  expectRead(*client, EXPECTED1).wait(waitScope);
  expectRead(*client, bigString).wait(waitScope);

  byte EXPECTED2[] = { 0x8A, 0x03, 'f', 'o', 'o' };
  expectRead(*client, EXPECTED2).wait(waitScope);

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

class InputOutputPair final: public kj::AsyncIoStream {
  // Creates an AsyncIoStream out of an AsyncInputStream and an AsyncOutputStream.

public:
  InputOutputPair(kj::Own<kj::AsyncInputStream> in, kj::Own<kj::AsyncOutputStream> out)
      : in(kj::mv(in)), out(kj::mv(out)) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return in->tryRead(buffer, minBytes, maxBytes);
  }

  Maybe<uint64_t> tryGetLength() override {
    return in->tryGetLength();
  }

  Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount = kj::maxValue) override {
    return in->pumpTo(output, amount);
  }

  kj::Promise<void> write(ArrayPtr<const byte> buffer) override {
    return out->write(buffer);
  }

  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    return out->write(pieces);
  }

  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
      kj::AsyncInputStream& input, uint64_t amount = kj::maxValue) override {
    return out->tryPumpFrom(input, amount);
  }

  Promise<void> whenWriteDisconnected() override {
    return out->whenWriteDisconnected();
  }

  void shutdownWrite() override {
    out = nullptr;
  }

private:
  kj::Own<kj::AsyncInputStream> in;
  kj::Own<kj::AsyncOutputStream> out;
};

KJ_TEST("WebSocket double-ping mid-send") {
  KJ_HTTP_TEST_SETUP_IO;

  auto upPipe = newOneWayPipe();
  auto downPipe = newOneWayPipe();
  InputOutputPair client(kj::mv(downPipe.in), kj::mv(upPipe.out));
  auto server = newWebSocket(kj::heap<InputOutputPair>(kj::mv(upPipe.in), kj::mv(downPipe.out)),
                             kj::none);

  auto bigString = kj::strArray(kj::repeat("12345678"_kj, 65536), "");
  auto serverTask = server->send(bigString).eagerlyEvaluate(nullptr);

  byte DATA[] = {
    0x89, 0x03, 'f', 'o', 'o',  // ping
    0x89, 0x03, 'q', 'u', 'x',  // ping2
    0x81, 0x03, 'b', 'a', 'r',  // some other message
  };

  auto clientTask = client.write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "bar");
  }

  byte EXPECTED1[] = { 0x81, 0x7f, 0, 0, 0, 0, 0, 8, 0, 0 };
  expectRead(client, EXPECTED1).wait(waitScope);
  expectRead(client, bigString).wait(waitScope);

  byte EXPECTED2[] = { 0x8A, 0x03, 'q', 'u', 'x' };
  expectRead(client, EXPECTED2).wait(waitScope);

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket multiple ping outside of send") {
  KJ_HTTP_TEST_SETUP_IO;

  auto upPipe = newOneWayPipe();
  auto downPipe = newOneWayPipe();
  InputOutputPair client(kj::mv(downPipe.in), kj::mv(upPipe.out));
  auto server = newWebSocket(kj::heap<InputOutputPair>(kj::mv(upPipe.in), kj::mv(downPipe.out)),
                             kj::none);

  byte DATA[] = {
    0x89, 0x05, 'p', 'i', 'n', 'g', '1',
    0x89, 0x05, 'p', 'i', 'n', 'g', '2',
    0x89, 0x05, 'p', 'i', 'n', 'g', '3',
    0x89, 0x05, 'p', 'i', 'n', 'g', '4',
    0x81, 0x05, 'o', 't', 'h', 'e', 'r',
  };

  auto clientTask = client.write(DATA);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "other");
  }

  auto bigString = kj::strArray(kj::repeat("12345678"_kj, 65536), "");
  auto serverTask = server->send(bigString).eagerlyEvaluate(nullptr);

  // We expect to receive pongs for only the first and last pings, because the server has the
  // option of only sending pongs for the most recently processed ping, and the last three pings
  // were processed while waiting for the write of the first pong to complete.
  byte EXPECTED1[] = {
    0x8A, 0x05, 'p', 'i', 'n', 'g', '1',
    0x8A, 0x05, 'p', 'i', 'n', 'g', '4',
  };
  expectRead(client, EXPECTED1).wait(waitScope);

  byte EXPECTED2[] = { 0x81, 0x7f, 0, 0, 0, 0, 0, 8, 0, 0 };
  expectRead(client, EXPECTED2).wait(waitScope);
  expectRead(client, bigString).wait(waitScope);

  clientTask.wait(waitScope);
  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket ping received during pong send") {
  KJ_HTTP_TEST_SETUP_IO;

  auto upPipe = newOneWayPipe();
  auto downPipe = newOneWayPipe();
  InputOutputPair client(kj::mv(downPipe.in), kj::mv(upPipe.out));
  auto server = newWebSocket(kj::heap<InputOutputPair>(kj::mv(upPipe.in), kj::mv(downPipe.out)),
      kj::none);

  // The unbuffered output pipe keeps the first PONG pending while the second PING is received.
  byte PREFIX[] = { 0x89, 125 };
  auto payload = kj::strArray(kj::repeat("12345"_kj, 25), "");
  byte POSTFIX[] = {
    0x89, 0x03, 'f', 'o', 'o',
    0x81, 0x03, 'b', 'a', 'r',
  };

  kj::ArrayPtr<const byte> parts[] = {PREFIX, payload.asBytes(), POSTFIX};
  auto clientTask = client.write(parts);

  {
    auto message = server->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "bar");
  }

  byte EXPECTED1[] = { 0x8A, 125 };
  expectRead(client, EXPECTED1).wait(waitScope);
  expectRead(client, payload).wait(waitScope);

  byte EXPECTED2[] = { 0x8A, 0x03, 'f', 'o', 'o' };
  expectRead(client, EXPECTED2).wait(waitScope);

  clientTask.wait(waitScope);
}

KJ_TEST("WebSocket pump byte counting") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe1 = KJ_HTTP_TEST_CREATE_2PIPE;
  auto pipe2 = KJ_HTTP_TEST_CREATE_2PIPE;

  FakeEntropySource maskGenerator;
  auto server1 = newWebSocket(kj::mv(pipe1.ends[1]), kj::none);
  auto client2 = newWebSocket(kj::mv(pipe2.ends[0]), maskGenerator);
  auto server2 = newWebSocket(kj::mv(pipe2.ends[1]), kj::none);

  auto pumpTask = server1->pumpTo(*client2);
  auto receiveTask = server2->receive();

  // Client sends three bytes of a valid message then disconnects.
  const byte DATA[] = {0x01, 0x06, 'h'};
  pipe1.ends[0]->write(DATA).wait(waitScope);
  pipe1.ends[0] = nullptr;

  // The pump completes successfully, forwarding the disconnect.
  pumpTask.wait(waitScope);

  // The eventual receiver gets a disconnect exception.
  KJ_EXPECT_THROW(DISCONNECTED, receiveTask.wait(waitScope));

  KJ_EXPECT(server1->receivedByteCount() == 3);
#if KJ_NO_RTTI
  // Optimized socket pump will be disabled, so only whole messages are counted by client2/server2.
  KJ_EXPECT(client2->sentByteCount() == 0);
  KJ_EXPECT(server2->receivedByteCount() == 0);
#else
  KJ_EXPECT(client2->sentByteCount() == 3);
  KJ_EXPECT(server2->receivedByteCount() == 3);
#endif
}

KJ_TEST("WebSocket pump disconnect on send") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe1 = KJ_HTTP_TEST_CREATE_2PIPE;
  auto pipe2 = KJ_HTTP_TEST_CREATE_2PIPE;

  FakeEntropySource maskGenerator;
  auto client1 = newWebSocket(kj::mv(pipe1.ends[0]), maskGenerator);
  auto server1 = newWebSocket(kj::mv(pipe1.ends[1]), kj::none);
  auto client2 = newWebSocket(kj::mv(pipe2.ends[0]), maskGenerator);

  auto pumpTask = server1->pumpTo(*client2);
  auto sendTask = client1->send("hello"_kj);

  // Endpoint reads three bytes and then disconnects.
  byte buffer[3]{};
  pipe2.ends[1]->read(buffer).wait(waitScope);
  pipe2.ends[1] = nullptr;

  // Pump throws disconnected.
  KJ_EXPECT_THROW(DISCONNECTED, pumpTask.wait(waitScope));

  // client1 may or may not have been able to send its whole message depending on buffering.
  sendTask.catch_([](kj::Exception&& e) {
    KJ_EXPECT(e.getType() == kj::Exception::Type::DISCONNECTED);
  }).wait(waitScope);
}

KJ_TEST("WebSocket pump disconnect on receive") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe1 = KJ_HTTP_TEST_CREATE_2PIPE;
  auto pipe2 = KJ_HTTP_TEST_CREATE_2PIPE;

  FakeEntropySource maskGenerator;
  auto server1 = newWebSocket(kj::mv(pipe1.ends[1]), kj::none);
  auto client2 = newWebSocket(kj::mv(pipe2.ends[0]), maskGenerator);
  auto server2 = newWebSocket(kj::mv(pipe2.ends[1]), kj::none);

  auto pumpTask = server1->pumpTo(*client2);
  auto receiveTask = server2->receive();

  // Client sends three bytes of a valid message then disconnects.
  const byte DATA[] = {0x01, 0x06, 'h'};
  pipe1.ends[0]->write(DATA).wait(waitScope);
  pipe1.ends[0] = nullptr;

  // The pump completes successfully, forwarding the disconnect.
  pumpTask.wait(waitScope);

  // The eventual receiver gets a disconnect exception.
  KJ_EXPECT_THROW(DISCONNECTED, receiveTask.wait(waitScope));
}

KJ_TEST("WebSocket abort propagates through pipe") {
  // Pumping one end of a WebSocket pipe into another WebSocket which later becomes aborted will
  // cancel the pump promise with a DISCONNECTED exception.

  KJ_HTTP_TEST_SETUP_IO;
  auto pipe1 = KJ_HTTP_TEST_CREATE_2PIPE;

  auto server = newWebSocket(kj::mv(pipe1.ends[1]), kj::none);
  auto client = newWebSocket(kj::mv(pipe1.ends[0]), kj::none);

  auto wsPipe = newWebSocketPipe();

  auto downstreamPump = wsPipe.ends[0]->pumpTo(*server);
  KJ_EXPECT(!downstreamPump.poll(waitScope));

  client->abort();

  KJ_EXPECT(downstreamPump.poll(waitScope));
  KJ_EXPECT_THROW(DISCONNECTED, downstreamPump.wait(waitScope));
}

KJ_TEST("WebSocket pipe abort notifies current and future observers") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = newWebSocketPipe();

  auto aborted1 = pipe.ends[0]->whenAborted();
  auto aborted2 = pipe.ends[0]->whenAborted();
  KJ_EXPECT(!aborted1.poll(waitScope));
  KJ_EXPECT(!aborted2.poll(waitScope));

  pipe.ends[1]->abort();

  aborted1.wait(waitScope);
  aborted2.wait(waitScope);
  pipe.ends[0]->whenAborted().wait(waitScope);
}

KJ_TEST("WebSocket maximum message size") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe =KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  FakeEntropySource maskGenerator;
  auto* rawClient = pipe.ends[0].get();
  auto client = newWebSocket(kj::mv(pipe.ends[0]), maskGenerator);
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, kj::none, errorCatcher);

  size_t maxSize = 100;
  auto biggestAllowedString = kj::strArray(kj::repeat("A"_kj, maxSize), "");
  auto tooBigString = kj::strArray(kj::repeat("B"_kj, maxSize + 1), "");

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->send(biggestAllowedString)
      .then([&]() { return client->send(tooBigString); })
      .then([&]() {
        return rawClient->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
      });

  {
    auto message = server->receive(maxSize).wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>().size() == maxSize);
  }

  {
    KJ_EXPECT_THROW_MESSAGE("too large",
        server->receive(maxSize).ignoreResult().wait(waitScope));
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1009);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1009, "too large"_kjc);
}

#if KJ_HAS_ZLIB
KJ_TEST("WebSocket maximum compressed message size") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe =KJ_HTTP_TEST_CREATE_2PIPE;

  WebSocketErrorCatcher errorCatcher;
  FakeEntropySource maskGenerator;
  auto* rawClient = pipe.ends[0].get();
  auto client = newWebSocket(kj::mv(pipe.ends[0]), maskGenerator, CompressionParameters{
      .outboundNoContextTakeover = false,
      .inboundNoContextTakeover = false,
      .outboundMaxWindowBits=15,
      .inboundMaxWindowBits=15,
  });
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, CompressionParameters{
      .outboundNoContextTakeover = false,
      .inboundNoContextTakeover = false,
      .outboundMaxWindowBits=15,
      .inboundMaxWindowBits=15,
  }, errorCatcher);

  size_t maxSize = 100;
  auto biggestAllowedString = kj::strArray(kj::repeat("A"_kj, maxSize), "");
  auto tooBigString = kj::strArray(kj::repeat("B"_kj, maxSize + 1), "");

  auto rawCloseMessage = kj::heapArray<kj::byte>(129);
  auto clientTask = client->send(biggestAllowedString)
      .then([&]() { return client->send(tooBigString); })
      .then([&]() {
        return rawClient->tryRead(rawCloseMessage.begin(), 2, rawCloseMessage.size());
      });

  {
    auto message = server->receive(maxSize).wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>().size() == maxSize);
  }

  {
    KJ_EXPECT_THROW_MESSAGE("too large",
        server->receive(maxSize).ignoreResult().wait(waitScope));
    KJ_ASSERT(errorCatcher.errors.size() == 1);
    KJ_ASSERT(errorCatcher.errors[0].statusCode == 1009);
  }

  auto nread = clientTask.wait(waitScope);
  assertContainsWebSocketClose(rawCloseMessage.first(nread), 1009, "too large"_kjc);
}

KJ_TEST("WebSocket proxy answers Ping after consuming a compressed message") {
  kj::EventLoop loop;
  kj::WaitScope waitScope(loop);
  FakeEntropySource maskGenerator;
  CompressionParameters config{
    .outboundNoContextTakeover = false,
    .inboundNoContextTakeover = false,
  };
  auto front = kj::newTwoWayPipe();
  auto back = kj::newTwoWayPipe();
  auto& wire = *front.ends[0];
  auto client = newWebSocket(kj::mv(front.ends[0]), maskGenerator, config);
  auto proxyIn = newWebSocket(kj::mv(front.ends[1]), kj::none, config);
  auto proxyOut = newWebSocket(kj::mv(back.ends[0]), maskGenerator, config);
  auto origin = newWebSocket(kj::mv(back.ends[1]), kj::none, config);

  // Only the client-to-origin direction has used its compression context.
  auto first = client->send("Hello"_kj);
  KJ_ASSERT(proxyIn->receive().wait(waitScope).get<kj::String>() == "Hello");
  first.wait(waitScope);
  auto up = proxyIn->pumpTo(*proxyOut).eagerlyEvaluate(nullptr);
  auto down = proxyOut->pumpTo(*proxyIn).eagerlyEvaluate(nullptr);

  // Inject a masked Ping between sends. Once the next message reaches the origin,
  // the proxy must have processed the Ping and queued its Pong.
  byte ping[] = {0x89, 0x81, 1, 2, 3, 4, 'x' ^ 1};
  byte pong[3];
  auto reply = wire.read(pong);
  wire.write(ping).wait(waitScope);
  auto second = client->send("Hello"_kj);
  KJ_ASSERT(origin->receive().wait(waitScope).get<kj::String>() == "Hello");
  second.wait(waitScope);
  KJ_ASSERT(reply.poll(waitScope));
  reply.wait(waitScope);
  KJ_EXPECT(pong[0] == 0x8a && pong[1] == 1 && pong[2] == 'x');
}

KJ_TEST("WebSocket tryPumpFrom rejects used DEFLATE contexts with context takeover") {
  KJ_HTTP_TEST_SETUP_IO;
  FakeEntropySource maskGenerator;
  CompressionParameters takeoverConfig{
      .outboundNoContextTakeover = false,
      .inboundNoContextTakeover = false,
      .outboundMaxWindowBits = 15,
      .inboundMaxWindowBits = 15,
  };

  // Case 1: Both source inbound and destination outbound have used context takeover.
  // Pumping raw frames here would silently corrupt "Hello" into "Horld".
  {
    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto client = newWebSocket(kj::mv(frontPipe.ends[0]), maskGenerator, takeoverConfig);
    auto proxyIn = newWebSocket(kj::mv(frontPipe.ends[1]), kj::none, takeoverConfig);
    auto proxyOut = newWebSocket(kj::mv(backPipe.ends[0]), maskGenerator, takeoverConfig);
    auto origin = newWebSocket(kj::mv(backPipe.ends[1]), kj::none, takeoverConfig);

    auto sendFirst = client->send("Hello"_kj);
    auto msg1 = proxyIn->receive().wait(waitScope);
    sendFirst.wait(waitScope);
    KJ_ASSERT(msg1.is<kj::String>());
    KJ_EXPECT(msg1.get<kj::String>() == "Hello");

    auto sendOriginFirst = proxyOut->send("World"_kj);
    auto originMsg1 = origin->receive().wait(waitScope);
    sendOriginFirst.wait(waitScope);
    KJ_ASSERT(originMsg1.is<kj::String>());
    KJ_EXPECT(originMsg1.get<kj::String>() == "World");

    // tryPumpFrom() must refuse raw forwarding and fall back to message pumping.
    KJ_EXPECT(proxyOut->tryPumpFrom(*proxyIn) == kj::none);

    auto pump = proxyIn->pumpTo(*proxyOut);
    auto clientTask = client->send("Hello"_kj)
        .then([&]() { return client->close(1000, "bye"_kj); });
    auto originMsg2 = origin->receive().wait(waitScope);
    KJ_ASSERT(originMsg2.is<kj::String>());
    KJ_EXPECT(originMsg2.get<kj::String>() == "Hello");
    auto originClose = origin->receive().wait(waitScope);
    KJ_ASSERT(originClose.is<WebSocket::Close>());
    KJ_EXPECT(originClose.get<WebSocket::Close>().code == 1000);
    clientTask.wait(waitScope);
    pump.wait(waitScope);
  }

  // Case 2: Only source inbound has used context takeover; destination is fresh.
  // Pumping raw frames here would trigger 1002 Invalid compressed data at the origin.
  {
    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto client = newWebSocket(kj::mv(frontPipe.ends[0]), maskGenerator, takeoverConfig);
    auto proxyIn = newWebSocket(kj::mv(frontPipe.ends[1]), kj::none, takeoverConfig);
    auto proxyOut = newWebSocket(kj::mv(backPipe.ends[0]), maskGenerator, takeoverConfig);
    auto origin = newWebSocket(kj::mv(backPipe.ends[1]), kj::none, takeoverConfig);

    auto sendFirst = client->send("Hello"_kj);
    auto msg1 = proxyIn->receive().wait(waitScope);
    sendFirst.wait(waitScope);
    KJ_ASSERT(msg1.is<kj::String>());
    KJ_EXPECT(msg1.get<kj::String>() == "Hello");

    KJ_EXPECT(proxyOut->tryPumpFrom(*proxyIn) == kj::none);

    auto pump = proxyIn->pumpTo(*proxyOut);
    auto clientTask = client->send("Hello"_kj)
        .then([&]() { return client->close(1000, "bye"_kj); });
    auto originMsg2 = origin->receive().wait(waitScope);
    KJ_ASSERT(originMsg2.is<kj::String>());
    KJ_EXPECT(originMsg2.get<kj::String>() == "Hello");
    auto originClose = origin->receive().wait(waitScope);
    KJ_ASSERT(originClose.is<WebSocket::Close>());
    clientTask.wait(waitScope);
    pump.wait(waitScope);
  }

  // Case 3: Fresh compressed sockets with context takeover still use optimized raw pumping.
  {
    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto client = newWebSocket(kj::mv(frontPipe.ends[0]), maskGenerator, takeoverConfig);
    auto proxyIn = newWebSocket(kj::mv(frontPipe.ends[1]), kj::none, takeoverConfig);
    auto proxyOut = newWebSocket(kj::mv(backPipe.ends[0]), maskGenerator, takeoverConfig);
    auto origin = newWebSocket(kj::mv(backPipe.ends[1]), kj::none, takeoverConfig);

    auto maybePump = proxyOut->tryPumpFrom(*proxyIn);
    KJ_ASSERT(maybePump != kj::none);
    auto pump = KJ_ASSERT_NONNULL(kj::mv(maybePump));

    auto clientTask = client->send("Hello"_kj)
        .then([&]() { return client->send("Hello"_kj); })
        .then([&]() { return client->close(1000, "bye"_kj); })
        .then([&]() { client->disconnect(); });
    for (int i = 0; i < 2; ++i) {
      auto msg = origin->receive().wait(waitScope);
      KJ_ASSERT(msg.is<kj::String>());
      KJ_EXPECT(msg.get<kj::String>() == "Hello");
    }
    auto originClose = origin->receive().wait(waitScope);
    KJ_ASSERT(originClose.is<WebSocket::Close>());
    clientTask.wait(waitScope);
    pump.wait(waitScope);
  }

  // Case 4: With no_context_takeover, prior messages do not prevent optimized raw pumping.
  {
    CompressionParameters noTakeoverConfig{
        .outboundNoContextTakeover = true,
        .inboundNoContextTakeover = true,
        .outboundMaxWindowBits = 15,
        .inboundMaxWindowBits = 15,
    };
    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto client = newWebSocket(kj::mv(frontPipe.ends[0]), maskGenerator, noTakeoverConfig);
    auto proxyIn = newWebSocket(kj::mv(frontPipe.ends[1]), kj::none, noTakeoverConfig);
    auto proxyOut = newWebSocket(kj::mv(backPipe.ends[0]), maskGenerator, noTakeoverConfig);
    auto origin = newWebSocket(kj::mv(backPipe.ends[1]), kj::none, noTakeoverConfig);

    auto sendFirst = client->send("Hello"_kj);
    auto msg1 = proxyIn->receive().wait(waitScope);
    sendFirst.wait(waitScope);
    KJ_ASSERT(msg1.is<kj::String>());

    auto sendOriginFirst = proxyOut->send("World"_kj);
    auto originMsg1 = origin->receive().wait(waitScope);
    sendOriginFirst.wait(waitScope);
    KJ_ASSERT(originMsg1.is<kj::String>());

    auto maybePump = proxyOut->tryPumpFrom(*proxyIn);
    KJ_ASSERT(maybePump != kj::none);
    auto pump = KJ_ASSERT_NONNULL(kj::mv(maybePump));

    auto clientTask = client->send("Hello"_kj)
        .then([&]() { return client->close(1000, "bye"_kj); })
        .then([&]() { client->disconnect(); });
    auto originMsg2 = origin->receive().wait(waitScope);
    KJ_ASSERT(originMsg2.is<kj::String>());
    KJ_EXPECT(originMsg2.get<kj::String>() == "Hello");
    auto originClose = origin->receive().wait(waitScope);
    KJ_ASSERT(originClose.is<WebSocket::Close>());
    clientTask.wait(waitScope);
    pump.wait(waitScope);
  }
}
#endif

class TestWebSocketService final: public HttpService, private kj::TaskSet::ErrorHandler {
public:
  TestWebSocketService(HttpHeaderTable& headerTable, HttpHeaderId hMyHeader)
      : headerTable(headerTable), hMyHeader(hMyHeader), tasks(*this) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_ASSERT(headers.isWebSocket());

    HttpHeaders responseHeaders(headerTable);
    KJ_IF_SOME(h, headers.get(hMyHeader)) {
      responseHeaders.set(hMyHeader, kj::str("respond-", h));
    }

    if (url == "/return-error") {
      response.send(404, "Not Found", responseHeaders, uint64_t(0));
      return kj::READY_NOW;
    } else if (url == "/websocket") {
      auto ws = response.acceptWebSocket(responseHeaders);
      return doWebSocket(*ws, "start-inline").attach(kj::mv(ws));
    } else {
      KJ_FAIL_ASSERT("unexpected path", url);
    }
  }

private:
  HttpHeaderTable& headerTable;
  HttpHeaderId hMyHeader;
  kj::TaskSet tasks;

  void taskFailed(kj::Exception&& exception) override {
    KJ_LOG(ERROR, exception);
  }

  static kj::Promise<void> doWebSocket(WebSocket& ws, kj::StringPtr message) {
    auto copy = kj::str(message);
    return ws.send(copy).attach(kj::mv(copy))
        .then([&ws]() {
      return ws.receive();
    }).then([&ws](WebSocket::Message&& message) {
      KJ_SWITCH_ONEOF(message) {
        KJ_CASE_ONEOF(str, kj::String) {
          return doWebSocket(ws, kj::str("reply:", str));
        }
        KJ_CASE_ONEOF(data, kj::Array<byte>) {
          return doWebSocket(ws, kj::str("reply:", data));
        }
        KJ_CASE_ONEOF(close, WebSocket::Close) {
          auto reason = kj::str("close-reply:", close.reason);
          return ws.close(close.code + 1, reason).attach(kj::mv(reason));
        }
      }
      KJ_UNREACHABLE;
    });
  }
};

const char WEBSOCKET_REQUEST_HANDSHAKE[] =
    " HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Key: DCI4TgwiOE4MIjhODCI4Tg==\r\n"
    "Sec-WebSocket-Version: 13\r\n"
    "My-Header: foo\r\n"
    "\r\n";
const auto WEBSOCKET_RESPONSE_HANDSHAKE =
    "HTTP/1.1 101 Switching Protocols\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Accept: pShtIFKT0s8RYZvnWY/CrjQD8CM=\r\n"
    "My-Header: respond-foo\r\n"
    "\r\n"_kjb;
#if KJ_HAS_ZLIB
const char WEBSOCKET_COMPRESSION_HANDSHAKE[] =
    " HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Key: DCI4TgwiOE4MIjhODCI4Tg==\r\n"
    "Sec-WebSocket-Version: 13\r\n"
    "Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover\r\n"
    "\r\n";
const auto WEBSOCKET_COMPRESSION_RESPONSE_HANDSHAKE =
    "HTTP/1.1 101 Switching Protocols\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Accept: pShtIFKT0s8RYZvnWY/CrjQD8CM=\r\n"
    "Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover\r\n"
    "\r\n"_kjb;
const char WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_HANDSHAKE[] =
    " HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Key: DCI4TgwiOE4MIjhODCI4Tg==\r\n"
    "Sec-WebSocket-Version: 13\r\n"
    "Sec-WebSocket-Extensions: permessage-deflate; client_no_context_takeover; "
        "server_no_context_takeover\r\n"
    "\r\n";
const auto WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_RESPONSE_HANDSHAKE =
    "HTTP/1.1 101 Switching Protocols\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Accept: pShtIFKT0s8RYZvnWY/CrjQD8CM=\r\n"
    "Sec-WebSocket-Extensions: permessage-deflate; client_no_context_takeover; "
        "server_no_context_takeover\r\n"
    "\r\n"_kjb;
#endif // KJ_HAS_ZLIB
const auto WEBSOCKET_RESPONSE_HANDSHAKE_ERROR =
    "HTTP/1.1 404 Not Found\r\n"
    "Content-Length: 0\r\n"
    "My-Header: respond-foo\r\n"
    "\r\n"_kjb;
const byte WEBSOCKET_FIRST_MESSAGE_INLINE[] =
    { 0x81, 0x0c, 's','t','a','r','t','-','i','n','l','i','n','e' };
const byte WEBSOCKET_SEND_MESSAGE[] =
    { 0x81, 0x83, 12, 34, 56, 78, 'b'^12, 'a'^34, 'r'^56 };
const byte WEBSOCKET_REPLY_MESSAGE[] =
    { 0x81, 0x09, 'r','e','p','l','y',':','b','a','r' };
#if KJ_HAS_ZLIB
const byte WEBSOCKET_SEND_HI[] =
    { 0x81, 0x82, 12, 34, 56, 78, 'H'^12, 'i'^34 };
#endif  // KJ_HAS_ZLIB
const byte WEBSOCKET_SEND_CLOSE[] =
    { 0x88, 0x85, 12, 34, 56, 78, 0x12^12, 0x34^34, 'q'^56, 'u'^78, 'x'^12 };
const byte WEBSOCKET_REPLY_CLOSE[] =
    { 0x88, 0x11, 0x12, 0x35, 'c','l','o','s','e','-','r','e','p','l','y',':','q','u','x' };

#if KJ_HAS_ZLIB
const byte WEBSOCKET_FIRST_COMPRESSED_MESSAGE[] =
    { 0xc1, 0x07, 0xf2, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00 };
// See this example: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.3.2
const byte WEBSOCKET_SEND_COMPRESSED_MESSAGE[] =
    { 0xc1, 0x87, 12, 34, 56, 78, 0xf2^12, 0x48^34, 0xcd^56, 0xc9^78, 0xc9^12, 0x07^34, 0x00^56 };
const byte WEBSOCKET_SEND_COMPRESSED_MESSAGE_REUSE_CTX[] =
    { 0xc1, 0x85, 12, 34, 56, 78, 0xf2^12, 0x00^34, 0x11^56, 0x00^78, 0x00^12};
const byte WEBSOCKET_COMPRESSED_HI[] =
    { 0xc1, 0x84, 12, 34, 56, 78, 0xf2^12, 0xc8^34, 0x04^56, 0x00^78 };
// See same compression example, but where `client_no_context_takeover` is used (saves 2 bytes).
const byte WEBSOCKET_DEFLATE_NO_COMPRESSION_MESSAGE[] =
    { 0xc1, 0x0b, 0x00, 0x05, 0x00, 0xfa, 0xff, 0x48, 0x65, 0x6c, 0x6c, 0x6f, 0x00 };
// See this example: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.3.3
// This uses a DEFLATE block with no compression.
const byte WEBSOCKET_BFINAL_SET_MESSAGE[] =
    { 0xc1, 0x08, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00, 0x00 };
// See this example: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.3.4
// This uses a DEFLATE block with BFINAL set to 1.
const byte WEBSOCKET_TWO_DEFLATE_BLOCKS_MESSAGE[] =
    {  0xc1, 0x0d, 0xf2, 0x48, 0x05, 0x00, 0x00, 0x00, 0xff, 0xff, 0xca, 0xc9, 0xc9, 0x07, 0x00 };
// See this example: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.3.5
// This uses two DEFLATE blocks in a single message.
const byte WEBSOCKET_EMPTY_COMPRESSED_MESSAGE[] =
    { 0xc1, 0x01, 0x00 };
const byte WEBSOCKET_EMPTY_SEND_COMPRESSED_MESSAGE[] =
    { 0xc1, 0x81, 12, 34, 56, 78, 0x00^12 };
const byte WEBSOCKET_SEND_COMPRESSED_HELLO_REUSE_CTX[] =
    { 0xc1, 0x85, 12, 34, 56, 78, 0xf2^12, 0x00^34, 0x51^56, 0x00^78, 0x00^12};

KJ_TEST("WebSocket initializes compression on first send") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // An invalid outbound window size makes initialization fail when it is attempted.
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, CompressionParameters{
    .outboundMaxWindowBits = 7,
  });

  // Receiving compressed data and sending control frames must not initialize the compressor.
  const byte INPUT[] = {
    0x89, 0x00,  // ping
    0xc1, 0x07, 0xf2, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00,  // compressed "Hello"
  };
  auto write = pipe.ends[0]->write(INPUT);
  auto message = server->receive().wait(waitScope);
  KJ_EXPECT(message.get<kj::String>() == "Hello");
  write.wait(waitScope);

  const byte PONG[] = { 0x8a, 0x00 };
  expectRead(*pipe.ends[0], PONG).wait(waitScope);

  KJ_EXPECT_THROW_MESSAGE("Failed to initialize compression context",
      server->send("Hello"_kj).wait(waitScope));
}

KJ_TEST("WebSocket initializes decompression on first compressed receive") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // An invalid inbound window size makes initialization fail when it is attempted.
  auto server = newWebSocket(kj::mv(pipe.ends[1]), kj::none, CompressionParameters{
    .inboundMaxWindowBits = 7,
  });

  // Sending compressed data and receiving uncompressed data must not initialize the decompressor.
  auto send = server->send("Hello"_kj);
  expectRead(*pipe.ends[0], WEBSOCKET_FIRST_COMPRESSED_MESSAGE).wait(waitScope);
  send.wait(waitScope);

  const byte UNCOMPRESSED[] = { 0x81, 0x05, 'H', 'e', 'l', 'l', 'o' };
  auto write = pipe.ends[0]->write(UNCOMPRESSED);
  auto message = server->receive().wait(waitScope);
  KJ_EXPECT(message.get<kj::String>() == "Hello");
  write.wait(waitScope);

  write = pipe.ends[0]->write(WEBSOCKET_FIRST_COMPRESSED_MESSAGE);
  KJ_EXPECT_THROW_MESSAGE("Failed to initialize decompression context",
      server->receive().wait(waitScope));
  write.wait(waitScope);
}

#if !KJ_NO_RTTI
KJ_TEST("WebSocket optimized pumps do not initialize compression contexts") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe1 = KJ_HTTP_TEST_CREATE_2PIPE;
  auto pipe2 = KJ_HTTP_TEST_CREATE_2PIPE;

  // Compatible settings allow raw pumping, but initializing any zlib context would fail.
  CompressionParameters config{
    .outboundMaxWindowBits = 7,
    .inboundMaxWindowBits = 7,
  };
  FakeEntropySource maskGenerator;
  auto server = newWebSocket(kj::mv(pipe1.ends[1]), kj::none, config);
  auto client = newWebSocket(kj::mv(pipe2.ends[0]), maskGenerator, config);

  auto upstreamPump = server->pumpTo(*client);
  auto downstreamPump = client->pumpTo(*server);

  // Masked compressed frames, including context takeover, are forwarded unchanged.
  kj::ArrayPtr<const byte> upstreamFrames[] = {
    WEBSOCKET_SEND_COMPRESSED_MESSAGE,
    WEBSOCKET_SEND_COMPRESSED_MESSAGE_REUSE_CTX,
    WEBSOCKET_SEND_CLOSE,
  };
  for (auto frame: upstreamFrames) {
    auto write = pipe1.ends[0]->write(frame);
    expectRead(*pipe2.ends[1], frame).wait(waitScope);
    write.wait(waitScope);
  }

  // The reverse direction forwards unmasked compressed frames without initializing either context.
  kj::ArrayPtr<const byte> downstreamFrames[] = {
    WEBSOCKET_FIRST_COMPRESSED_MESSAGE,
    WEBSOCKET_EMPTY_COMPRESSED_MESSAGE,
    WEBSOCKET_REPLY_CLOSE,
  };
  for (auto frame: downstreamFrames) {
    auto write = pipe2.ends[1]->write(frame);
    expectRead(*pipe1.ends[0], frame).wait(waitScope);
    write.wait(waitScope);
  }

  pipe1.ends[0]->shutdownWrite();
  pipe2.ends[1]->shutdownWrite();
  upstreamPump.wait(waitScope);
  downstreamPump.wait(waitScope);
  expectEnd(*pipe1.ends[0]).wait(waitScope);
  expectEnd(*pipe2.ends[1]).wait(waitScope);
}
#endif // !KJ_NO_RTTI
#endif // KJ_HAS_ZLIB

void testWebSocketClient(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                         kj::HttpHeaderId hMyHeader, HttpClient& client) {
  kj::HttpHeaders headers(headerTable);
  headers.setPtr(hMyHeader, "foo");
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(hMyHeader)) == "respond-foo");
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "start-inline");
  }

  ws->send("bar"_kj).wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "reply:bar");
  }

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}

#if KJ_HAS_ZLIB
void testWebSocketTwoMessageCompression(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                                        kj::HttpHeaderId extHeader, kj::StringPtr extensions,
                                        HttpClient& client) {
  // In this test, the server will always use `server_no_context_takeover` (since we can just reuse
  // the message). However, we will modify the client's compressor in different ways to see how the
  // compressed message changes.

  kj::HttpHeaders headers(headerTable);
  headers.setPtr(extHeader, extensions);
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(extHeader)).startsWith("permessage-deflate"));
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
void testWebSocketThreeMessageCompression(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                                          kj::HttpHeaderId extHeader, kj::StringPtr extensions,
                                          HttpClient& client) {
  // The first message we receive is compressed, and so it our reply.
  // The second message we receive is not compressed, but our response to it is.
  // The third message is the same as the first (from the application code's perspective).

  kj::HttpHeaders headers(headerTable);
  headers.setPtr(extHeader, extensions);
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(extHeader)).startsWith("permessage-deflate"));
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  // Compressed message.
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  // The message we receive is not compressed, but the one we send is.
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hi");
  }
  ws->send("Hi"_kj).wait(waitScope);

  // Compressed message.
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
void testWebSocketEmptyMessageCompression(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                                        kj::HttpHeaderId extHeader, kj::StringPtr extensions,
                                        HttpClient& client) {
  // Confirm that we can send empty messages when compression is enabled.

  kj::HttpHeaders headers(headerTable);
  headers.setPtr(extHeader, extensions);
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(extHeader)).startsWith("permessage-deflate"));
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "");
  }
  ws->send(""_kj).wait(waitScope);

  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<kj::String>());
    KJ_EXPECT(message.get<kj::String>() == "Hello");
  }
  ws->send("Hello"_kj).wait(waitScope);

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
void testWebSocketOptimizePumpProxy(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                                    kj::HttpHeaderId extHeader, kj::StringPtr extensions,
                                    HttpClient& client) {
  // Suppose we are proxying a websocket conversation between a client and a server.
  // This looks something like: CLIENT <--> (proxyServer <==PUMP==> proxyClient) <--> SERVER
  //
  // We want to enable optimizedPumping from the proxy's server (which communicates with the client),
  // to the proxy's client (which communicates with the origin server).
  //
  // For this to work, proxyServer's inbound settings must map to proxyClient's outbound settings
  // (and vice versa). In this case, `ws` is `proxyClient`, so we want to take `ws`'s compression
  // configuration and pass it to `proxyServer` in a way that would allow for optimizedPumping.

  kj::HttpHeaders headers(headerTable);
  headers.setPtr(extHeader, extensions);
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(extHeader)).startsWith("permessage-deflate"));
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  auto maybeExt = ws->getPreferredExtensions(kj::WebSocket::ExtensionsContext::REQUEST);
  // Should be none since we are asking `ws` (a client) to give us extensions that we can give to
  // another client. Since clients cannot `optimizedPumpTo` each other, we must get null.
  KJ_ASSERT(maybeExt == kj::none);

  maybeExt = ws->getPreferredExtensions(kj::WebSocket::ExtensionsContext::RESPONSE);
  kj::StringPtr extStr = KJ_ASSERT_NONNULL(maybeExt);
  KJ_ASSERT(extStr == "permessage-deflate; server_no_context_takeover");
  // We got back the string the client sent!
  // We could then pass this string as a header to `acceptWebSocket` and ensure the `proxyServer`s
  // inbound settings match the `proxyClient`s outbound settings.

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}
#endif // KJ_HAS_ZLIB
#if KJ_HAS_ZLIB
void testWebSocketFourMessageCompression(kj::WaitScope& waitScope, HttpHeaderTable& headerTable,
                                          kj::HttpHeaderId extHeader, kj::StringPtr extensions,
                                          HttpClient& client) {
  // In this test, the server will always use `server_no_context_takeover` (since we can just reuse
  // the message). We will receive three messages.

  kj::HttpHeaders headers(headerTable);
  headers.setPtr(extHeader, extensions);
  auto response = client.openWebSocket("/websocket", headers).wait(waitScope);

  KJ_EXPECT(response.statusCode == 101);
  KJ_EXPECT(response.statusText == "Switching Protocols", response.statusText);
  KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(extHeader)).startsWith("permessage-deflate"));
  KJ_ASSERT(response.webSocketOrBody.is<kj::Own<WebSocket>>());
  auto ws = kj::mv(response.webSocketOrBody.get<kj::Own<WebSocket>>());

  for (size_t i = 0; i < 4; i++) {
    {
      auto message = ws->receive().wait(waitScope);
      KJ_ASSERT(message.is<kj::String>());
      KJ_EXPECT(message.get<kj::String>() == "Hello");
    }
  }

  ws->close(0x1234, "qux").wait(waitScope);
  {
    auto message = ws->receive().wait(waitScope);
    KJ_ASSERT(message.is<WebSocket::Close>());
    KJ_EXPECT(message.get<WebSocket::Close>().code == 0x1235);
    KJ_EXPECT(message.get<WebSocket::Close>().reason == "close-reply:qux");
  }
}
#endif // KJ_HAS_ZLIB

inline kj::Promise<void> writeA(kj::AsyncOutputStream& out, kj::ArrayPtr<const byte> data) {
  return out.write(data);
}

KJ_TEST("HttpClient WebSocket handshake") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_REQUEST_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_MESSAGE_INLINE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  testWebSocketClient(waitScope, *headerTable, hMyHeader, *client);

  serverTask.wait(waitScope);
}

KJ_TEST("WebSocket Compression String Parsing (splitNext)") {
  // Test `splitNext()`.
  // We want to assert that:
  // If a delimiter is found:
  // - `input` is updated to point to the rest of the string after the delimiter.
  // - The text before the delimiter is returned.
  // If no delimiter is found:
  // - `input` is updated to an empty string.
  // - The text that had been in `input` is returned.

  const auto s =  "permessage-deflate;   client_max_window_bits=10;server_no_context_takeover"_kj;

  const auto expectedPartOne = "permessage-deflate"_kj;
  const auto expectedRemainingOne = "client_max_window_bits=10;server_no_context_takeover"_kj;

  auto cursor = s.asArray();
  auto actual = _::splitNext(cursor, ';');
  KJ_ASSERT(actual == expectedPartOne);

  _::stripLeadingAndTrailingSpace(cursor);
  KJ_ASSERT(cursor == expectedRemainingOne.asArray());

  const auto expectedPartTwo = "client_max_window_bits=10"_kj;
  const auto expectedRemainingTwo = "server_no_context_takeover"_kj;

  actual = _::splitNext(cursor, ';');
  KJ_ASSERT(actual == expectedPartTwo);
  KJ_ASSERT(cursor == expectedRemainingTwo);

  const auto expectedPartThree = "server_no_context_takeover"_kj;
  const auto expectedRemainingThree = ""_kj;
  actual = _::splitNext(cursor, ';');
  KJ_ASSERT(actual == expectedPartThree);
  KJ_ASSERT(cursor == expectedRemainingThree);
}

KJ_TEST("WebSocket Compression String Parsing (splitParts)") {
  // Test `splitParts()`.
  // We want to assert that we:
  //  1. Correctly split by the delimiter.
  //  2. Strip whitespace before/after the extracted part.
  const auto permitted = "permessage-deflate"_kj;

  const auto s =  "permessage-deflate; client_max_window_bits=10;server_no_context_takeover,    "
                  "    permessage-deflate;  ;   ,"  // strips leading whitespace
                  "permessage-deflate"_kj;

  // These are the expected values.
  const auto extOne = "permessage-deflate; client_max_window_bits=10;server_no_context_takeover"_kj;
  const auto extTwo = "permessage-deflate;  ;"_kj;
  const auto extThree = "permessage-deflate"_kj;

  auto actualExtensions = kj::_::splitParts(s, ',');
  KJ_ASSERT(actualExtensions.size() == 3);
  KJ_ASSERT(actualExtensions[0] == extOne);
  KJ_ASSERT(actualExtensions[1] == extTwo);
  KJ_ASSERT(actualExtensions[2] == extThree);
  // Splitting by ',' was fine, now let's try splitting the parameters (split by ';').

  const auto paramOne = "client_max_window_bits=10"_kj;
  const auto paramTwo = "server_no_context_takeover"_kj;

  auto actualParamsFirstExt = kj::_::splitParts(actualExtensions[0], ';');
  KJ_ASSERT(actualParamsFirstExt.size() == 3);
  KJ_ASSERT(actualParamsFirstExt[0] == permitted);
  KJ_ASSERT(actualParamsFirstExt[1] == paramOne);
  KJ_ASSERT(actualParamsFirstExt[2] == paramTwo);

  auto actualParamsSecondExt = kj::_::splitParts(actualExtensions[1], ';');
  KJ_ASSERT(actualParamsSecondExt.size() == 2);
  KJ_ASSERT(actualParamsSecondExt[0] == permitted);
  KJ_ASSERT(actualParamsSecondExt[1] == ""_kj); // Note that the whitespace was stripped.

  auto actualParamsThirdExt = kj::_::splitParts(actualExtensions[2], ';');
  // No parameters supplied in the third offer. We expect to only see the extension name.
  KJ_ASSERT(actualParamsThirdExt.size() == 1);
  KJ_ASSERT(actualParamsThirdExt[0] == permitted);
}

KJ_TEST("WebSocket Compression String Parsing (toKeysAndVals)") {
  // If an "=" is found, everything before the "=" goes into the `Key` and everything after goes
  // into the `Value`. Otherwise, everything goes into the `Key` and the `Value` remains null.
  const auto cleanParameters =  "client_no_context_takeover; client_max_window_bits; "
                                "server_max_window_bits=10"_kj;
  auto parts = _::splitParts(cleanParameters, ';');
  auto keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(keysMaybeValues.size() == 3);

  auto firstKey = "client_no_context_takeover"_kj;
  KJ_ASSERT(keysMaybeValues[0].key == firstKey.asArray());
  KJ_ASSERT(keysMaybeValues[0].val == kj::none);

  auto secondKey = "client_max_window_bits"_kj;
  KJ_ASSERT(keysMaybeValues[1].key == secondKey.asArray());
  KJ_ASSERT(keysMaybeValues[1].val == kj::none);

  auto thirdKey = "server_max_window_bits"_kj;
  auto thirdVal = "10"_kj;
  KJ_ASSERT(keysMaybeValues[2].key == thirdKey.asArray());
  KJ_ASSERT(keysMaybeValues[2].val == thirdVal.asArray());

  const auto weirdParameters =  "= 14 ; client_max_window_bits= ; server_max_window_bits =hello"_kj;
  // This is weird because:
  //  1. Parameter 1 has no key.
  //  2. Parameter 2 has an "=" but no subsequent value.
  //  3. Parameter 3 has an "=" with an invalid value.
  // That said, we don't mind if the parameters are weird when calling this function. The point
  // is to create KeyMaybeVal pairs and process them later.

  parts = _::splitParts(weirdParameters, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(keysMaybeValues.size() == 3);

  firstKey = ""_kj;
  auto firstVal = "14"_kj;
  KJ_ASSERT(keysMaybeValues[0].key == firstKey.asArray());
  KJ_ASSERT(keysMaybeValues[0].val == firstVal.asArray());

  secondKey = "client_max_window_bits"_kj;
  auto secondVal = ""_kj;
  KJ_ASSERT(keysMaybeValues[1].key == secondKey.asArray());
  KJ_ASSERT(keysMaybeValues[1].val == secondVal.asArray());

  thirdKey = "server_max_window_bits"_kj;
  thirdVal = "hello"_kj;
  KJ_ASSERT(keysMaybeValues[2].key == thirdKey.asArray());
  KJ_ASSERT(keysMaybeValues[2].val == thirdVal.asArray());
}

KJ_TEST("WebSocket Compression String Parsing (populateUnverifiedConfig)") {
  // First we'll cover cases where the `UnverifiedConfig` is successfully constructed,
  // which indicates the offer was structured in a parseable way. Next, we'll cover cases where the
  // offer is structured incorrectly.
  const auto cleanParameters =  "client_no_context_takeover; client_max_window_bits; "
                                "server_max_window_bits=10"_kj;
  auto parts = _::splitParts(cleanParameters, ';');
  auto keysMaybeValues = _::toKeysAndVals(parts.asPtr());

  auto unverified = _::populateUnverifiedConfig(keysMaybeValues);
  auto config = KJ_ASSERT_NONNULL(unverified);
  KJ_ASSERT(config.clientNoContextTakeover == true);
  KJ_ASSERT(config.serverNoContextTakeover == false);

  auto clientBits = KJ_ASSERT_NONNULL(config.clientMaxWindowBits);
  KJ_ASSERT(clientBits == ""_kj);
  auto serverBits = KJ_ASSERT_NONNULL(config.serverMaxWindowBits);
  KJ_ASSERT(serverBits == "10"_kj);
  // Valid config can be populated successfully.

  const auto weirdButValidParameters =  "client_no_context_takeover; client_max_window_bits; "
                                        "server_max_window_bits=this_should_be_a_number"_kj;
  parts = _::splitParts(weirdButValidParameters, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());

  unverified = _::populateUnverifiedConfig(keysMaybeValues);
  config = KJ_ASSERT_NONNULL(unverified);
  KJ_ASSERT(config.clientNoContextTakeover == true);
  KJ_ASSERT(config.serverNoContextTakeover == false);

  clientBits = KJ_ASSERT_NONNULL(config.clientMaxWindowBits);
  KJ_ASSERT(clientBits == ""_kj);
  serverBits = KJ_ASSERT_NONNULL(config.serverMaxWindowBits);
  KJ_ASSERT(serverBits == "this_should_be_a_number"_kj);
  // Note that while the value associated with `server_max_window_bits` is not a number,
  // `populateUnverifiedConfig` succeeds because the parameter[=value] is generally structured
  // correctly.

  // --- HANDLE INCORRECTLY STRUCTURED OFFERS ---
  auto invalidKey = "somethingKey; client_max_window_bits;"_kj;
  parts = _::splitParts(invalidKey, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to invalid key name

  auto invalidKeyTwo = "client_max_window_bitsJUNK; server_no_context_takeover"_kj;
  parts = _::splitParts(invalidKeyTwo, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to invalid key name (invalid characters after valid parameter name).

  auto repeatedKey = "client_no_context_takeover; client_no_context_takeover"_kj;
  parts = _::splitParts(repeatedKey, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to repeated key name.

  auto unexpectedValue = "client_no_context_takeover="_kj;
  parts = _::splitParts(unexpectedValue, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to value in `x_no_context_takeover` parameter (unexpected value).

  auto unexpectedValueTwo = "client_no_context_takeover=   "_kj;
  parts = _::splitParts(unexpectedValueTwo, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to value in `x_no_context_takeover` parameter.

  auto emptyValue = "client_max_window_bits="_kj;
  parts = _::splitParts(emptyValue, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to empty value in `x_max_window_bits` parameter.
  // "Empty" in this case means an "=" was provided, but no subsequent value was provided.

  auto emptyValueTwo = "client_max_window_bits=   "_kj;
  parts = _::splitParts(emptyValueTwo, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  KJ_ASSERT(_::populateUnverifiedConfig(keysMaybeValues) == kj::none);
  // Fail to populate due to empty value in `x_max_window_bits` parameter.
  // "Empty" in this case means an "=" was provided, but no subsequent value was provided.
}

KJ_TEST("WebSocket Compression String Parsing (validateCompressionConfig)") {
  // We've tested `toKeysAndVals()` and `populateUnverifiedConfig()`, so we only need to test
  // correctly structured offers/agreements here.
  const auto cleanParameters =  "client_no_context_takeover; client_max_window_bits; "
                                "server_max_window_bits=10"_kj;
  auto parts = _::splitParts(cleanParameters, ';');
  auto keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  auto maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  auto unverified = KJ_ASSERT_NONNULL(maybeUnverified);
  auto maybeValid = _::validateCompressionConfig(kj::mv(unverified), false); // Validate as Server.
  auto valid = KJ_ASSERT_NONNULL(maybeValid);
  KJ_ASSERT(valid.inboundNoContextTakeover == true);
  KJ_ASSERT(valid.outboundNoContextTakeover == false);
  auto inboundBits = KJ_ASSERT_NONNULL(valid.inboundMaxWindowBits);
  KJ_ASSERT(inboundBits == 15); // `client_max_window_bits` can be empty in an offer.
  auto outboundBits = KJ_ASSERT_NONNULL(valid.outboundMaxWindowBits);
  KJ_ASSERT(outboundBits == 10);
  // Valid config successfully constructed.

  const auto correctStructureButInvalid = "client_no_context_takeover; client_max_window_bits; "
                                          "server_max_window_bits=this_should_be_a_number"_kj;
  parts = _::splitParts(correctStructureButInvalid, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());

  maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  unverified = KJ_ASSERT_NONNULL(maybeUnverified);
  maybeValid = _::validateCompressionConfig(kj::mv(unverified), false); // Validate as Server.
  KJ_ASSERT(maybeValid == kj::none);
  // The config "looks" correct, but the `server_max_window_bits` parameter has an invalid value.

  const auto invalidRange = "client_max_window_bits; server_max_window_bits=18;"_kj;
  // `server_max_window_bits` is out of range, decline.
  parts = _::splitParts(invalidRange, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  maybeValid = _::validateCompressionConfig(kj::mv(KJ_REQUIRE_NONNULL(maybeUnverified)), false);
  KJ_ASSERT(maybeValid == kj::none);

  const auto invalidRangeTwo = "client_max_window_bits=4"_kj;
  // `server_max_window_bits` is out of range, decline.
  parts = _::splitParts(invalidRangeTwo, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  maybeValid = _::validateCompressionConfig(kj::mv(KJ_REQUIRE_NONNULL(maybeUnverified)), false);
  KJ_ASSERT(maybeValid == kj::none);

  const auto invalidRequest = "server_max_window_bits"_kj;
  // `sever_max_window_bits` must have a value in a request AND a response.
  parts = _::splitParts(invalidRequest, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  maybeValid = _::validateCompressionConfig(kj::mv(KJ_REQUIRE_NONNULL(maybeUnverified)), false);
  KJ_ASSERT(maybeValid == kj::none);

  const auto invalidResponse = "client_max_window_bits"_kj;
  // `client_max_window_bits` must have a value in a response.
  parts = _::splitParts(invalidResponse, ';');
  keysMaybeValues = _::toKeysAndVals(parts.asPtr());
  maybeUnverified = _::populateUnverifiedConfig(keysMaybeValues);
  maybeValid = _::validateCompressionConfig(kj::mv(KJ_REQUIRE_NONNULL(maybeUnverified)), true);
  KJ_ASSERT(maybeValid == kj::none);
}

KJ_TEST("WebSocket Compression String Parsing (findValidExtensionOffers)") {
  // Test that we can extract only the valid extensions from a string of offers.
  constexpr auto extensions = "permessage-deflate; " // Valid offer.
                                "client_no_context_takeover; "
                                "client_max_window_bits; "
                                "server_max_window_bits=10, "
                              "permessage-deflate; " // Another valid offer.
                                "client_no_context_takeover; "
                                "client_max_window_bits, "
                              "permessage-invalid; " // Invalid ext name.
                                "client_no_context_takeover, "
                              "permessage-deflate; " // Invalid parameter.
                                "invalid_parameter; "
                                "client_max_window_bits; "
                                "server_max_window_bits=10, "
                              "permessage-deflate; " // Invalid parameter value.
                                "server_max_window_bits=should_be_a_number, "
                              "permessage-deflate; " // Unexpected parameter value.
                                "client_max_window_bits=true, "
                              "permessage-deflate; " // Missing expected parameter value.
                                "server_max_window_bits, "
                              "permessage-deflate; " // Invalid parameter value (too high).
                                "client_max_window_bits=99, "
                              "permessage-deflate; " // Invalid parameter value (too low).
                                "client_max_window_bits=4, "
                              "permessage-deflate; " // Invalid parameter (repeated).
                                "client_max_window_bits; "
                                "client_max_window_bits, "
                              "permessage-deflate"_kj; // Valid offer (no parameters).

  auto validOffers = _::findValidExtensionOffers(extensions);
  KJ_ASSERT(validOffers.size() == 3);
  KJ_ASSERT(validOffers[0].outboundNoContextTakeover == true);
  KJ_ASSERT(validOffers[0].inboundNoContextTakeover == false);
  KJ_ASSERT(validOffers[0].outboundMaxWindowBits == 15);
  KJ_ASSERT(validOffers[0].inboundMaxWindowBits == 10);

  KJ_ASSERT(validOffers[1].outboundNoContextTakeover == true);
  KJ_ASSERT(validOffers[1].inboundNoContextTakeover == false);
  KJ_ASSERT(validOffers[1].outboundMaxWindowBits == 15);
  KJ_ASSERT(validOffers[1].inboundMaxWindowBits == kj::none);

  KJ_ASSERT(validOffers[2].outboundNoContextTakeover == false);
  KJ_ASSERT(validOffers[2].inboundNoContextTakeover == false);
  KJ_ASSERT(validOffers[2].outboundMaxWindowBits == kj::none);
  KJ_ASSERT(validOffers[2].inboundMaxWindowBits == kj::none);

  validOffers = _::findValidExtensionOffers(
      ", permessage-deflate, , permessage-deflate; client_no_context_takeover,"_kj);
  KJ_ASSERT(validOffers.size() == 2);
  KJ_ASSERT(validOffers[0].outboundNoContextTakeover == false);
  KJ_ASSERT(validOffers[1].outboundNoContextTakeover == true);
}

KJ_TEST("WebSocket Compression String Parsing (generateExtensionRequest)") {
  // Test that we can extract only the valid extensions from a string of offers.
  constexpr auto extensions = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits=10; "
                                "client_max_window_bits, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "client_max_window_bits, "
                              "permessage-deflate"_kj;
  constexpr auto EXPECTED = "permessage-deflate; "
                              "client_no_context_takeover; "
                              "client_max_window_bits=15; "
                              "server_max_window_bits=10, "
                            "permessage-deflate; "
                              "client_no_context_takeover; "
                              "client_max_window_bits=15, "
                            "permessage-deflate"_kj;
  auto validOffers = _::findValidExtensionOffers(extensions);
  auto extensionRequest = _::generateExtensionRequest(validOffers);
  KJ_ASSERT(extensionRequest == EXPECTED);
}

KJ_TEST("WebSocket Compression String Parsing (tryParseExtensionOffers)") {
  // Test that we can accept a valid offer from string of offers.
  constexpr auto extensions = "permessage-invalid; " // Invalid ext name.
                                "client_no_context_takeover, "
                              "permessage-deflate; " // Invalid parameter.
                                "invalid_parameter; "
                                "client_max_window_bits; "
                                "server_max_window_bits=10, "
                              "permessage-deflate; " // Invalid parameter value.
                                "server_max_window_bits=should_be_a_number, "
                              "permessage-deflate; " // Unexpected parameter value.
                                "client_max_window_bits=true, "
                              "permessage-deflate; " // Missing expected parameter value.
                                "server_max_window_bits, "
                              "permessage-deflate; " // Invalid parameter value (too high).
                                "client_max_window_bits=99, "
                              "permessage-deflate; " // Invalid parameter value (too low).
                                "client_max_window_bits=4, "
                              "permessage-deflate; " // Invalid parameter (repeated).
                                "client_max_window_bits; "
                                "client_max_window_bits, "
                              "permessage-deflate; " // Valid offer.
                                "client_no_context_takeover; "
                                "client_max_window_bits; "
                                "server_max_window_bits=10, "
                              "permessage-deflate; " // Another valid offer.
                                "client_no_context_takeover; "
                                "client_max_window_bits, "
                              "permessage-deflate"_kj; // Valid offer (no parameters).

  auto maybeAccepted = _::tryParseExtensionOffers(extensions);
  auto accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == true);
  KJ_ASSERT(accepted.outboundMaxWindowBits == 10);
  KJ_ASSERT(accepted.inboundMaxWindowBits == 15);

  // Try the second valid offer from the big list above.
  auto offerTwo = "permessage-deflate; client_no_context_takeover; client_max_window_bits"_kj;
  maybeAccepted = _::tryParseExtensionOffers(offerTwo);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == true);
  KJ_ASSERT(accepted.outboundMaxWindowBits == kj::none);
  KJ_ASSERT(accepted.inboundMaxWindowBits == 15);

  auto offerThree = "permessage-deflate"_kj; // The third valid offer.
  maybeAccepted = _::tryParseExtensionOffers(offerThree);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);
  KJ_ASSERT(accepted.outboundMaxWindowBits == kj::none);
  KJ_ASSERT(accepted.inboundMaxWindowBits == kj::none);

  auto invalid = "invalid"_kj; // Any of the invalid offers we saw above would return NULL.
  maybeAccepted = _::tryParseExtensionOffers(invalid);
  KJ_ASSERT(maybeAccepted == kj::none);

  maybeAccepted = _::tryParseExtensionOffers(", permessage-deflate"_kj);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);

  maybeAccepted = _::tryParseExtensionOffers("permessage-deflate, ,"_kj);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);

  maybeAccepted = _::tryParseExtensionOffers(", ,"_kj);
  KJ_ASSERT(maybeAccepted == kj::none);
}

KJ_TEST("WebSocket Compression String Parsing (tryParseAllExtensionOffers)") {
  // We want to test the following:
  //  1. We reject all if we don't find an offer we can accept.
  //  2. We accept one after iterating over offers that we have to reject.
  //  3. We accept an offer with a `server_max_window_bits` parameter if the manual config allows
  //     it, and choose the smaller "number of bits" (from clients request).
  //  4. We accept an offer with a `server_no_context_takeover` parameter if the manual config
  //     allows it, and choose the smaller "number of bits" (from manual config) from
  //     `server_max_window_bits`.
  constexpr auto serverOnly = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits = 14; "
                                "server_no_context_takeover, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_no_context_takeover, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits = 14"_kj;

  constexpr auto acceptLast = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits = 14; "
                                "server_no_context_takeover, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_no_context_takeover, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits = 14, "
                              "permessage-deflate; " // accept this
                                "client_no_context_takeover"_kj;

  const auto defaultConfig = CompressionParameters();
  // Our default config is equivalent to `permessage-deflate` with no parameters.

  auto maybeAccepted = _::tryParseAllExtensionOffers(serverOnly, defaultConfig);
  KJ_ASSERT(maybeAccepted == kj::none);
  // Asserts that we rejected all the offers with `server_x` parameters.

  maybeAccepted = _::tryParseAllExtensionOffers(acceptLast, defaultConfig);
  auto accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);
  KJ_ASSERT(accepted.outboundMaxWindowBits == kj::none);
  KJ_ASSERT(accepted.inboundMaxWindowBits == kj::none);
  // Asserts that we accepted the only offer that did not have a `server_x` parameter.

  const auto allowServerBits = CompressionParameters {
      false,
      false,
      15, // server_max_window_bits = 15
      kj::none
  };
  maybeAccepted = _::tryParseAllExtensionOffers(serverOnly, allowServerBits);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);
  KJ_ASSERT(accepted.outboundMaxWindowBits == 14); // Note that we chose the lower of (14, 15).
  KJ_ASSERT(accepted.inboundMaxWindowBits == kj::none);
  // Asserts that we accepted an offer that allowed for `server_max_window_bits` AND we chose the
  // lower number of bits (in this case, the clients offer of 14).

  const auto allowServerTakeoverAndBits = CompressionParameters {
      true, // server_no_context_takeover = true
      false,
      13, // server_max_window_bits = 13
      kj::none
  };

  maybeAccepted = _::tryParseAllExtensionOffers(serverOnly, allowServerTakeoverAndBits);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == true);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);
  KJ_ASSERT(accepted.outboundMaxWindowBits == 13); // Note that we chose the lower of (14, 15).
  KJ_ASSERT(accepted.inboundMaxWindowBits == kj::none);
  // Asserts that we accepted an offer that allowed for `server_no_context_takeover` AND we chose
  // the lower number of bits (in this case, the manual config's choice of 13).

  maybeAccepted = _::tryParseAllExtensionOffers(", permessage-deflate"_kj, defaultConfig);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);

  maybeAccepted = _::tryParseAllExtensionOffers("permessage-deflate, ,"_kj, defaultConfig);
  accepted = KJ_ASSERT_NONNULL(maybeAccepted);
  KJ_ASSERT(accepted.outboundNoContextTakeover == false);
  KJ_ASSERT(accepted.inboundNoContextTakeover == false);

  maybeAccepted = _::tryParseAllExtensionOffers(", ,"_kj, defaultConfig);
  KJ_ASSERT(maybeAccepted == kj::none);
}

KJ_TEST("WebSocket Compression String Parsing (generateExtensionResponse)") {
  // Test that we can extract only the valid extensions from a string of offers.
  constexpr auto extensions = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "server_max_window_bits=10; "
                                "client_max_window_bits, "
                              "permessage-deflate; "
                                "client_no_context_takeover; "
                                "client_max_window_bits, "
                              "permessage-deflate"_kj;
  constexpr auto EXPECTED = "permessage-deflate; "
                              "client_no_context_takeover; "
                              "client_max_window_bits=15; "
                              "server_max_window_bits=10"_kj;
  auto accepted = _::tryParseExtensionOffers(extensions);
  auto extensionResponse = _::generateExtensionResponse(KJ_ASSERT_NONNULL(accepted));
  KJ_ASSERT(extensionResponse == EXPECTED);
}

KJ_TEST("WebSocket Compression String Parsing (tryParseExtensionAgreement)") {
  constexpr auto didNotOffer = "Server failed WebSocket handshake: "
      "added Sec-WebSocket-Extensions when client did not offer any."_kj;
  constexpr auto tooMany = "Server failed WebSocket handshake: "
      "expected exactly one extension (permessage-deflate) but received more than one."_kj;
  constexpr auto badExt = "Server failed WebSocket handshake: "
      "response included a Sec-WebSocket-Extensions value that was not permessage-deflate."_kj;
  constexpr auto badVal = "Server failed WebSocket handshake: "
      "the Sec-WebSocket-Extensions header in the Response included an invalid value."_kj;

  constexpr auto tooManyExtensions = "permessage-deflate; client_no_context_takeover; "
      "client_max_window_bits; server_max_window_bits=10, "
      "permessage-deflate; client_no_context_takeover; client_max_window_bits;"_kj;

  auto maybeAccepted = _::tryParseExtensionAgreement(kj::none, tooManyExtensions);
  KJ_ASSERT(
      KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == didNotOffer);

  Maybe<CompressionParameters> defaultConfig = CompressionParameters{};
  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, tooManyExtensions);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == tooMany);

  constexpr auto invalidExt = "permessage-invalid; "
                                "client_no_context_takeover; "
                                "client_max_window_bits; "
                                "server_max_window_bits=10;";
  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, invalidExt);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == badExt);

  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, ","_kj);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == badExt);

  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, " \t "_kj);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == badExt);

  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, ", permessage-deflate"_kj);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == tooMany);

  constexpr auto invalidVal = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "client_max_window_bits; "
                                "server_max_window_bits=100;";
  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, invalidVal);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == badVal);

  constexpr auto missingVal = "permessage-deflate; "
                                "client_no_context_takeover; "
                                "client_max_window_bits; " // This must have a value in a Response!
                                "server_max_window_bits=10;";
  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, missingVal);
  KJ_ASSERT(KJ_ASSERT_NONNULL(maybeAccepted.tryGet<kj::Exception>()).getDescription() == badVal);

  constexpr auto valid = "permessage-deflate; client_no_context_takeover; "
      "client_max_window_bits=15; server_max_window_bits=10"_kj;
  maybeAccepted = _::tryParseExtensionAgreement(defaultConfig, valid);
  auto config = KJ_ASSERT_NONNULL(maybeAccepted.tryGet<CompressionParameters>());
  KJ_ASSERT(config.outboundNoContextTakeover == true);
  KJ_ASSERT(config.inboundNoContextTakeover == false);
  KJ_ASSERT(config.outboundMaxWindowBits == 15);
  KJ_ASSERT(config.inboundMaxWindowBits == 10);

  auto client = CompressionParameters{ true, false, 15, 10 };
  // If the server ignores our `client_no_context_takeover` parameter, we (the client) still use it.
  constexpr auto serverIgnores = "permessage-deflate; client_max_window_bits=15; "
    "server_max_window_bits=10"_kj;
  maybeAccepted = _::tryParseExtensionAgreement(client, serverIgnores);
  config = KJ_ASSERT_NONNULL(maybeAccepted.tryGet<CompressionParameters>());
  KJ_ASSERT(config.outboundNoContextTakeover == true); // Note that this is missing in the response.
  KJ_ASSERT(config.inboundNoContextTakeover == false);
  KJ_ASSERT(config.outboundMaxWindowBits == 15);
  KJ_ASSERT(config.inboundMaxWindowBits == 10);
}

#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket Empty Message Compression") {
  // We'll try to send and receive "Hello", then "", followed by "Hello" again.
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_EMPTY_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_EMPTY_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE_REUSE_CTX); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions = "permessage-deflate; server_no_context_takeover"_kj;
  testWebSocketEmptyMessageCompression(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket Default Compression") {
  // We'll try to send and receive "Hello" twice. The second time we receive "Hello", the compressed
  // message will be smaller as a result of the client reusing the lookback window.
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE_REUSE_CTX); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions = "permessage-deflate; server_no_context_takeover"_kj;
  testWebSocketTwoMessageCompression(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket negotiate compression and interleave it") {
  // We will tell the server we
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      // Server sends uncompressed "Hi" -- client responds with compressed "Hi".
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_SEND_HI); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_COMPRESSED_HI); })
      // Back to compressed messages.
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_HELLO_REUSE_CTX); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions = "permessage-deflate; server_no_context_takeover"_kj;
  testWebSocketThreeMessageCompression(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB


#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket Extract Extensions") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_RESPONSE_HANDSHAKE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions = "permessage-deflate; server_no_context_takeover"_kj;
  testWebSocketOptimizePumpProxy(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket Compression (Client Discards Compression Context)") {
  // We'll try to send and receive "Hello" twice. The second time we receive "Hello", the compressed
  // message will be the same size as the first time, since the client discards the lookback window.
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_FIRST_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions =
      "permessage-deflate; client_no_context_takeover; server_no_context_takeover"_kj;
  testWebSocketTwoMessageCompression(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

#if KJ_HAS_ZLIB
KJ_TEST("HttpClient WebSocket Compression (Different DEFLATE blocks)") {
  // In this test, we'll try to use the following DEFLATE blocks:
  //  - Two DEFLATE blocks in 1 message.
  //  - A block with no compression.
  //  - A block with BFINAL set to 1.
  // Then, we'll try to send a normal compressed message following the BFINAL message to ensure we
  // can still process messages after receiving BFINAL.
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_COMPRESSION_CLIENT_DISCARDS_CTX_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_TWO_DEFLATE_BLOCKS_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_DEFLATE_NO_COMPRESSION_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_BFINAL_SET_MESSAGE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_SEND_COMPRESSED_MESSAGE); })
      .then([&]() { return expectRead(*pipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId extHeader = tableBuilder.add("Sec-WebSocket-Extensions");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.webSocketCompressionMode = HttpClientSettings::MANUAL_COMPRESSION;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  constexpr auto extensions =
      "permessage-deflate; client_no_context_takeover; server_no_context_takeover"_kj;
  testWebSocketFourMessageCompression(waitScope, *headerTable, extHeader, extensions, *client);

  serverTask.wait(waitScope);
}
#endif // KJ_HAS_ZLIB

KJ_TEST("HttpClient WebSocket error") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_REQUEST_HANDSHAKE);

  auto serverTask = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE_ERROR); })
      .then([&]() { return expectRead(*pipe.ends[1], request); })
      .then([&]() { return writeA(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE_ERROR); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;

  auto client = newHttpClient(*headerTable, *pipe.ends[0], clientSettings);

  kj::HttpHeaders headers(*headerTable);
  headers.setPtr(hMyHeader, "foo");

  {
    auto response = client->openWebSocket("/websocket", headers).wait(waitScope);

    KJ_EXPECT(response.statusCode == 404);
    KJ_EXPECT(response.statusText == "Not Found", response.statusText);
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(hMyHeader)) == "respond-foo");
    KJ_ASSERT(response.webSocketOrBody.is<kj::Own<AsyncInputStream>>());
  }

  {
    auto response = client->openWebSocket("/websocket", headers).wait(waitScope);

    KJ_EXPECT(response.statusCode == 404);
    KJ_EXPECT(response.statusText == "Not Found", response.statusText);
    KJ_EXPECT(KJ_ASSERT_NONNULL(response.headers->get(hMyHeader)) == "respond-foo");
    KJ_ASSERT(response.webSocketOrBody.is<kj::Own<AsyncInputStream>>());
  }

  serverTask.wait(waitScope);
}

KJ_TEST("HttpServer WebSocket handshake") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();
  TestWebSocketService service(*headerTable, hMyHeader);
  HttpServer server(timer, *headerTable, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto request = kj::str("GET /websocket", WEBSOCKET_REQUEST_HANDSHAKE);
  writeA(*pipe.ends[1], request.asBytes()).wait(waitScope);
  expectRead(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE).wait(waitScope);

  expectRead(*pipe.ends[1], WEBSOCKET_FIRST_MESSAGE_INLINE).wait(waitScope);
  writeA(*pipe.ends[1], WEBSOCKET_SEND_MESSAGE).wait(waitScope);
  expectRead(*pipe.ends[1], WEBSOCKET_REPLY_MESSAGE).wait(waitScope);
  writeA(*pipe.ends[1], WEBSOCKET_SEND_CLOSE).wait(waitScope);
  expectRead(*pipe.ends[1], WEBSOCKET_REPLY_CLOSE).wait(waitScope);

  listenTask.wait(waitScope);
}

KJ_TEST("HttpServer WebSocket handshake error") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();
  TestWebSocketService service(*headerTable, hMyHeader);
  HttpServer server(timer, *headerTable, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto request = kj::str("GET /return-error", WEBSOCKET_REQUEST_HANDSHAKE);
  writeA(*pipe.ends[1], request.asBytes()).wait(waitScope);
  expectRead(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE_ERROR).wait(waitScope);

  // Can send more requests!
  writeA(*pipe.ends[1], request.asBytes()).wait(waitScope);
  expectRead(*pipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE_ERROR).wait(waitScope);

  pipe.ends[1]->shutdownWrite();

  listenTask.wait(waitScope);
}

void testBadWebSocketHandshake(
    WaitScope& waitScope, Timer& timer, StringPtr request, StringPtr response, TwoWayPipe pipe) {
  // Write an invalid WebSocket GET request, and expect a particular error response.

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();
  TestWebSocketService service(*headerTable, hMyHeader);

  class ErrorHandler final: public HttpServerErrorHandler {
    Promise<void> handleApplicationError(
        Exception exception, Maybe<HttpService::Response&> response) override {
      // When I first wrote this, I expected this function to be called, because
      // `TestWebSocketService::request()` definitely throws. However, the exception it throws comes
      // from `HttpService::Response::acceptWebSocket()`, which stores the fact which it threw a
      // WebSocket error. This prevents the HttpServer's listen loop from propagating the exception
      // to our HttpServerErrorHandler (i.e., this function), because it assumes the exception is
      // related to the WebSocket error response. See `HttpServer::Connection::startLoop()` for
      // details.
      bool responseWasSent = response == kj::none;
      KJ_FAIL_EXPECT("Unexpected application error", responseWasSent, exception);
      return READY_NOW;
    }
  };

  ErrorHandler errorHandler;

  HttpServerSettings serverSettings;
  serverSettings.errorHandler = errorHandler;

  HttpServer server(timer, *headerTable, service, serverSettings);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  pipe.ends[1]->write(request.asBytes()).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1], response).wait(waitScope);

  listenTask.wait(waitScope);
}

KJ_TEST("HttpServer WebSocket handshake with unsupported Sec-WebSocket-Version") {
  static constexpr auto REQUEST =
    "GET /websocket HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Key: DCI4TgwiOE4MIjhODCI4Tg==\r\n"
    "Sec-WebSocket-Version: 1\r\n"
    "My-Header: foo\r\n"
    "\r\n"_kj;

  static constexpr auto RESPONSE =
    "HTTP/1.1 400 Bad Request\r\n"
    "Connection: close\r\n"
    "Content-Length: 56\r\n"
    "Content-Type: text/plain\r\n"
    "\r\n"
    "ERROR: The requested WebSocket version is not supported."_kj;

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  testBadWebSocketHandshake(waitScope, timer, REQUEST, RESPONSE, KJ_HTTP_TEST_CREATE_2PIPE);
}

KJ_TEST("HttpServer WebSocket handshake with missing Sec-WebSocket-Key") {
  static constexpr auto REQUEST =
    "GET /websocket HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Version: 13\r\n"
    "My-Header: foo\r\n"
    "\r\n"_kj;

  static constexpr auto RESPONSE =
    "HTTP/1.1 400 Bad Request\r\n"
    "Connection: close\r\n"
    "Content-Length: 32\r\n"
    "Content-Type: text/plain\r\n"
    "\r\n"
    "ERROR: Missing Sec-WebSocket-Key"_kj;

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  testBadWebSocketHandshake(waitScope, timer, REQUEST, RESPONSE, KJ_HTTP_TEST_CREATE_2PIPE);
}

KJ_TEST("HttpServer WebSocket with application error after accept") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  class WebSocketApplicationErrorService: public HttpService, public HttpServerErrorHandler {
    // Accepts a WebSocket, receives a message, and throws an exception (application error).

  public:
    Promise<void> request(
        HttpMethod method, kj::StringPtr, const HttpHeaders&,
        AsyncInputStream&, Response& response) override {
      KJ_ASSERT(method == HttpMethod::GET);
      HttpHeaderTable headerTable;
      HttpHeaders responseHeaders(headerTable);
      auto webSocket = response.acceptWebSocket(responseHeaders);
      return webSocket->receive().then([](WebSocket::Message) {
        throwRecoverableException(KJ_EXCEPTION(FAILED, "test exception"));
      }).attach(kj::mv(webSocket));
    }

    Promise<void> handleApplicationError(Exception exception, Maybe<Response&> response) override {
      // We accepted the WebSocket, so the response was already sent. At one time, we _did_ expose a
      // useless Response reference here, so this is a regression test.
      bool responseWasSent = response == kj::none;
      KJ_EXPECT(responseWasSent);
      KJ_EXPECT(exception.getDescription() == "test exception"_kj);
      return READY_NOW;
    }
  };

  // Set up the HTTP service.

  WebSocketApplicationErrorService service;

  HttpServerSettings serverSettings;
  serverSettings.errorHandler = service;

  HttpHeaderTable headerTable;
  HttpServer server(timer, headerTable, service, serverSettings);

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Make a client and open a WebSocket to the service.

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  auto client = newHttpClient(
      headerTable, *pipe.ends[1], clientSettings);

  HttpHeaders headers(headerTable);
  auto webSocketResponse = client->openWebSocket("/websocket"_kj, headers)
      .wait(waitScope);

  KJ_ASSERT(webSocketResponse.statusCode == 101);
  auto webSocket = kj::mv(KJ_ASSERT_NONNULL(webSocketResponse.webSocketOrBody.tryGet<Own<WebSocket>>()));

  webSocket->send("ignored"_kj).wait(waitScope);

  listenTask.wait(waitScope);
}

// -----------------------------------------------------------------------------

KJ_TEST("HttpServer request timeout") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  HttpServerSettings settings;
  settings.headerTimeout = 1 * kj::MILLISECONDS;
  HttpServer server(timer, table, service, settings);

  // Shouldn't hang! Should time out.
  auto promise = server.listenHttp(kj::mv(pipe.ends[0]));
  KJ_EXPECT(!promise.poll(waitScope));
  timer.advanceTo(timer.now() + settings.headerTimeout / 2);
  KJ_EXPECT(!promise.poll(waitScope));
  timer.advanceTo(timer.now() + settings.headerTimeout);
  promise.wait(waitScope);

  // Closes the connection without sending anything.
  KJ_EXPECT(pipe.ends[1]->readAllText().wait(waitScope) == "");
}

KJ_TEST("HttpServer pipeline timeout") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  HttpServerSettings settings;
  settings.pipelineTimeout = 1 * kj::MILLISECONDS;
  HttpServer server(timer, table, service, settings);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  expectRead(*pipe.ends[1], PIPELINE_TESTS[0].response.raw).wait(waitScope);

  // Listen task should time out even though we didn't shutdown the socket.
  KJ_EXPECT(!listenTask.poll(waitScope));
  timer.advanceTo(timer.now() + settings.pipelineTimeout / 2);
  KJ_EXPECT(!listenTask.poll(waitScope));
  timer.advanceTo(timer.now() + settings.pipelineTimeout);
  listenTask.wait(waitScope);

  // In this case, no data is sent back.
  KJ_EXPECT(pipe.ends[1]->readAllText().wait(waitScope) == "");
}

class BrokenHttpService final: public HttpService {
  // HttpService that doesn't send a response.
public:
  BrokenHttpService() = default;
  explicit BrokenHttpService(kj::Exception&& exception): exception(kj::mv(exception)) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& responseSender) override {
    return requestBody.readAllBytes().then([this](kj::Array<byte>&&) -> kj::Promise<void> {
      KJ_IF_SOME(e, exception) {
        return e.clone();
      } else {
        return kj::READY_NOW;
      }
    });
  }

private:
  kj::Maybe<kj::Exception> exception;
};

KJ_TEST("HttpServer no response") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service;
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 500 Internal Server Error\r\n"
      "Connection: close\r\n"
      "Content-Length: 51\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "ERROR: The HttpService did not generate a response.", text);
}

KJ_TEST("HttpServer disconnected") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service(KJ_EXCEPTION(DISCONNECTED, "disconnected"));
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text == "", text);
}

KJ_TEST("HttpServer overloaded") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service(KJ_EXCEPTION(OVERLOADED, "overloaded"));
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text.startsWith("HTTP/1.1 503 Service Unavailable"), text);
}

KJ_TEST("HttpServer unimplemented") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service(KJ_EXCEPTION(UNIMPLEMENTED, "unimplemented"));
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text.startsWith("HTTP/1.1 501 Not Implemented"), text);
}

KJ_TEST("HttpServer threw exception") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service(KJ_EXCEPTION(FAILED, "failed"));
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text.startsWith("HTTP/1.1 500 Internal Server Error"), text);
}

static constexpr size_t MAX_CHUNK_HEADER_SIZE = 32;
// Mirrors MAX_CHUNK_HEADER_SIZE in http.c++: the room a request head must leave in the header
// buffer for reading chunked body sizes after it.

KJ_TEST("HttpServer bad requests") {
  struct TestCase {
    kj::StringPtr request;
    kj::StringPtr expectedResponse;
    bool expectWriteError = false;
  };

  static auto hugeHeaderRequest = kj::str(
    "GET /foo/bar HTTP/1.1\r\n",
    "Host: ", kj::strArray(kj::repeat("0", 1024 * 1024), ""), "\r\n",
    "\r\n");

  // A head must end at least MAX_CHUNK_HEADER_SIZE bytes before the 150 KiB limit. The request
  // line, "Host: ", and the two line breaks take 26 bytes.
  static auto maxHeaderRequest = kj::str(
    "GET / HTTP/1.1\r\n",
    "Host: ", kj::strArray(kj::repeat("0", 150 * 1024 - MAX_CHUNK_HEADER_SIZE - 26), ""), "\r\n",
    "\r\n");
  static auto overMaxHeaderRequest = kj::str(
    "GET / HTTP/1.1\r\n",
    "Host: ", kj::strArray(kj::repeat("0", 150 * 1024 - MAX_CHUNK_HEADER_SIZE - 25), ""), "\r\n",
    "\r\n");

  static TestCase testCases[] {
    {
      // bad request
      .request = "GET / HTTP/1.1\r\nbad request\r\n\r\n"_kj,
      .expectedResponse =
          "HTTP/1.1 400 Bad Request\r\n"
          "Connection: close\r\n"
          "Content-Length: 53\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: The headers sent by your client are not valid."_kj
    },
    {
      // invalid method
      .request = "bad request\r\n\r\n"_kj,
      .expectedResponse =
          "HTTP/1.1 501 Not Implemented\r\n"
          "Connection: close\r\n"
          "Content-Length: 35\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: Unrecognized request method."_kj
    },
    {
      // broken service generates 5000
      .request =
          "GET /foo/bar HTTP/1.1\r\n"
          "Host: example.com\r\n"
          "\r\n"_kj,
      .expectedResponse =
          "HTTP/1.1 500 Internal Server Error\r\n"
          "Connection: close\r\n"
          "Content-Length: 51\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: The HttpService did not generate a response."_kj,
    },
    {
      // huge header shouldn't break the server
      .request = hugeHeaderRequest,
      .expectedResponse =
          "HTTP/1.1 431 Request Header Fields Too Large\r\n"
          "Connection: close\r\n"
          "Content-Length: 24\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: header too large."_kj,
      .expectWriteError = true,
    },
    {
      // a head ending MAX_CHUNK_HEADER_SIZE bytes before the limit is accepted
      .request = maxHeaderRequest,
      .expectedResponse =
          "HTTP/1.1 500 Internal Server Error\r\n"
          "Connection: close\r\n"
          "Content-Length: 51\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: The HttpService did not generate a response."_kj,
    },
    {
      // a head ending less than MAX_CHUNK_HEADER_SIZE bytes before the limit is rejected
      .request = overMaxHeaderRequest,
      .expectedResponse =
          "HTTP/1.1 431 Request Header Fields Too Large\r\n"
          "Connection: close\r\n"
          "Content-Length: 24\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "ERROR: header too large."_kj,
      .expectWriteError = true,
    },
  };

  KJ_HTTP_TEST_SETUP_IO;
  // we need a real timer to test http server grace behavior.
  auto& timer = io.provider->getTimer();

  for (auto testCase : testCases) {
    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

    HttpHeaderTable table;
    BrokenHttpService service;
    HttpServer server(timer, table, service, {
      .canceledUploadGraceBytes = 1024 * 1024,
      // A limit that isn't a power of two, to check that it is enforced exactly.
      .maxHeaderSize = 150 * 1024,
    });

    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    auto request = testCase.request;
    auto writePromise = pipe.ends[1]->write(request.asBytes());
    KJ_TRY {
      auto response = pipe.ends[1]->readAllText().wait(waitScope);
      auto expectedResponse = testCase.expectedResponse;
      KJ_EXPECT(expectedResponse == response, expectedResponse, response);
    } KJ_CATCH(ex) {
      KJ_FAIL_REQUIRE("not supposed to happen", ex);
    }

    // write promise should have been resolved already
    KJ_EXPECT(writePromise.poll(waitScope));
    try {
      writePromise.wait(waitScope);
    } catch (...) {
      KJ_EXPECT(testCase.expectWriteError, "write error wasn't expected");
    }
  }
}

KJ_TEST("HttpServer reads a chunked body after a head near the size limit") {
  static constexpr size_t MAX_HEADER_SIZE = 150 * 1024;

  class BodySizeService final: public HttpService {
  public:
    explicit BodySizeService(HttpHeaderTable& table): table(table) {}

    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& response) override {
      auto body = co_await requestBody.readAllText();
      auto text = kj::str(body.size());
      auto stream = response.send(200, "OK", HttpHeaders(table), text.size());
      co_await stream->write(text.asBytes());
    }

  private:
    HttpHeaderTable& table;
  };

  auto makeRequest = [](size_t headSize, size_t chunkSize) {
    auto prefix = "POST / HTTP/1.1\r\nHost: "_kj;
    auto suffix = "\r\nTransfer-Encoding: chunked\r\n\r\n"_kj;
    return kj::str(
        prefix, kj::strArray(kj::repeat("0", headSize - prefix.size() - suffix.size()), ""),
        suffix, kj::hex(chunkSize), "\r\n", kj::strArray(kj::repeat("x", chunkSize), ""),
        "\r\n0\r\n\r\n");
  };

  struct TestCase {
    size_t headSize;
    size_t chunkSize;
  };

  static TestCase testCases[] {
    // The head ends as close to the limit as it may, leaving exactly enough room for chunk sizes.
    { MAX_HEADER_SIZE - MAX_CHUNK_HEADER_SIZE, 5 },
    // The head is well under the limit, but body bytes sent with it fill the buffer up to the
    // limit.
    { 140 * 1024, 20000 },
  };

  KJ_HTTP_TEST_SETUP_IO;
  auto& timer = io.provider->getTimer();

  for (auto testCase : testCases) {
    auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

    HttpHeaderTable table;
    BodySizeService service(table);
    HttpServer server(timer, table, service, {
      .maxHeaderSize = MAX_HEADER_SIZE,
    });
    auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

    auto request = makeRequest(testCase.headSize, testCase.chunkSize);
    pipe.ends[1]->write(request.asBytes()).wait(waitScope);
    pipe.ends[1]->shutdownWrite();
    auto response = pipe.ends[1]->readAllText().wait(waitScope);
    KJ_EXPECT(response.startsWith("HTTP/1.1 200 OK\r\n"), testCase.headSize, response);
    KJ_EXPECT(response.endsWith(kj::str("\r\n\r\n", testCase.chunkSize)), testCase.headSize,
        response);
  }
}

KJ_TEST("HttpServer rejects negative Content-Length") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service;
  HttpServer server(timer, table, service, {
    .canceledUploadGraceBytes = 1024 * 1024,
  });

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg =
      "POST / HTTP/1.1\r\n"
      "Content-Length: -1\r\n"
      "\r\n"
      "foo"_kjb;

  auto writePromise = pipe.ends[1]->write(msg);
  auto response = pipe.ends[1]->readAllText().wait(waitScope);

  // The server should reject the negative Content-Length. The KJ_FAIL_REQUIRE in getEntityBody()
  // gets caught by the server loop and turned into a 500 error.
  KJ_EXPECT(response.startsWith("HTTP/1.1 500 Internal Server Error"), response);

  KJ_EXPECT(writePromise.poll(waitScope));
  try { writePromise.wait(waitScope); } catch (...) {}
}

KJ_TEST("HttpServer rejects chunked body with overflowing chunk size") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  BrokenHttpService service;
  HttpServer server(timer, table, service, {
    .canceledUploadGraceBytes = 1024 * 1024,
  });

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // 17 hex digits: 0x10000000000000000 = 2^64, which overflows uint64_t.
  auto msg =
      "POST / HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      "\r\n"
      "10000000000000000\r\n"
      "x\r\n"
      "0\r\n"
      "\r\n"_kjb;

  auto writePromise = pipe.ends[1]->write(msg);
  auto response = pipe.ends[1]->readAllText().wait(waitScope);

  // The chunk size overflow causes a KJ_REQUIRE failure during body reading, which the server
  // catches and turns into a 500 error.
  KJ_EXPECT(response.startsWith("HTTP/1.1 500 Internal Server Error"), response);

  KJ_EXPECT(writePromise.poll(waitScope));
  try { writePromise.wait(waitScope); } catch (...) {}
}

// Ensure that HttpServerSettings can continue to be constexpr.
KJ_UNUSED static constexpr HttpServerSettings STATIC_CONSTEXPR_SETTINGS {};

class TestErrorHandler: public HttpServerErrorHandler {
public:
  kj::Promise<void> handleClientProtocolError(
      HttpHeaders::ProtocolError protocolError, kj::HttpService::Response& response) override {
    // In a real error handler, you should redact `protocolError.rawContent`.
    auto message = kj::str("Saw protocol error: ", protocolError.description, "; rawContent = ",
        encodeCEscape(protocolError.rawContent));
    return sendError(400, "Bad Request", kj::mv(message), response);
  }

  kj::Promise<void> handleApplicationError(
      kj::Exception exception, kj::Maybe<kj::HttpService::Response&> response) override {
    return sendError(500, "Internal Server Error",
        kj::str("Saw application error: ", exception.getDescription()), response);
  }

  kj::Promise<void> handleNoResponse(kj::HttpService::Response& response) override {
    return sendError(500, "Internal Server Error", kj::str("Saw no response."), response);
  }

  static TestErrorHandler instance;

private:
  kj::Promise<void> sendError(uint statusCode, kj::StringPtr statusText, String message,
      Maybe<HttpService::Response&> response) {
    KJ_IF_SOME(r, response) {
      HttpHeaderTable headerTable;
      HttpHeaders headers(headerTable);
      auto body = r.send(statusCode, statusText, headers, message.size());
      return body->write(message.asBytes()).attach(kj::mv(body), kj::mv(message));
    } else {
      KJ_LOG(ERROR, "Saw an error but too late to report to client.");
      return kj::READY_NOW;
    }
  }
};

TestErrorHandler TestErrorHandler::instance {};

KJ_TEST("HttpServer no response, custom error handler") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpServerSettings settings {};
  settings.errorHandler = TestErrorHandler::instance;

  HttpHeaderTable table;
  BrokenHttpService service;
  HttpServer server(timer, table, service, settings);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 500 Internal Server Error\r\n"
      "Connection: close\r\n"
      "Content-Length: 16\r\n"
      "\r\n"
      "Saw no response.", text);
}

KJ_TEST("HttpServer threw exception, custom error handler") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpServerSettings settings {};
  settings.errorHandler = TestErrorHandler::instance;

  HttpHeaderTable table;
  BrokenHttpService service(KJ_EXCEPTION(FAILED, "failed"));
  HttpServer server(timer, table, service, settings);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 500 Internal Server Error\r\n"
      "Connection: close\r\n"
      "Content-Length: 29\r\n"
      "\r\n"
      "Saw application error: failed", text);
}

KJ_TEST("HttpServer bad request, custom error handler") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpServerSettings settings {};
  settings.errorHandler = TestErrorHandler::instance;

  HttpHeaderTable table;
  BrokenHttpService service;
  HttpServer server(timer, table, service, settings);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto writePromise = pipe.ends[1]->write("bad request\r\n\r\n"_kjb);
  auto response = pipe.ends[1]->readAllText().wait(waitScope);
  KJ_EXPECT(writePromise.poll(waitScope));
  writePromise.wait(waitScope);

  static constexpr auto expectedResponse =
      "HTTP/1.1 400 Bad Request\r\n"
      "Connection: close\r\n"
      "Content-Length: 80\r\n"
      "\r\n"
      "Saw protocol error: Unrecognized request method.; "
      "rawContent = bad request\\000\\n"_kj;

  KJ_EXPECT(expectedResponse == response, expectedResponse, response);
}

class PartialResponseService final: public HttpService {
  // HttpService that sends a partial response then throws.
public:
  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    return requestBody.readAllBytes()
        .then([this,&response](kj::Array<byte>&&) -> kj::Promise<void> {
      HttpHeaders headers(table);
      auto body = response.send(200, "OK", headers, 32);
      auto promise = body->write("foo"_kjb);
      return promise.attach(kj::mv(body)).then([]() -> kj::Promise<void> {
        return KJ_EXCEPTION(FAILED, "failed");
      });
    });
  }

private:
  kj::Maybe<kj::Exception> exception;
  HttpHeaderTable table;
};

KJ_TEST("HttpServer threw exception after starting response") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  PartialResponseService service;
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  KJ_EXPECT_LOG(ERROR, "HttpService threw exception after generating a partial response");

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 32\r\n"
      "\r\n"
      "foo", text);
}

class PartialResponseNoThrowService final: public HttpService {
  // HttpService that sends a partial response then returns without throwing.
public:
  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    return requestBody.readAllBytes()
        .then([this,&response](kj::Array<byte>&&) -> kj::Promise<void> {
      HttpHeaders headers(table);
      auto body = response.send(200, "OK", headers, 32);
      auto promise = body->write("foo"_kjb);
      return promise.attach(kj::mv(body));
    });
  }

private:
  kj::Maybe<kj::Exception> exception;
  HttpHeaderTable table;
};

KJ_TEST("HttpServer failed to write complete response but didn't throw") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  PartialResponseNoThrowService service;
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 32\r\n"
      "\r\n"
      "foo", text);
}

class SimpleInputStream final: public kj::AsyncInputStream {
  // An InputStream that returns bytes out of a static string.

public:
  SimpleInputStream(kj::StringPtr text)
      : unread(text.asBytes()) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    size_t amount = kj::min(maxBytes, unread.size());
    memcpy(buffer, unread.begin(), amount);
    unread = unread.slice(amount, unread.size());
    return amount;
  }

private:
  kj::ArrayPtr<const byte> unread;
};

class PumpResponseService final: public HttpService {
  // HttpService that uses pumpTo() to write a response, without carefully specifying how much to
  // pump, but the stream happens to be the right size.
public:
  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    return requestBody.readAllBytes()
        .then([this,&response](kj::Array<byte>&&) -> kj::Promise<void> {
      HttpHeaders headers(table);
      kj::StringPtr text = "Hello, World!";
      auto body = response.send(200, "OK", headers, text.size());

      auto stream = kj::heap<SimpleInputStream>(text);
      auto promise = stream->pumpTo(*body);
      return promise.attach(kj::mv(body), kj::mv(stream))
          .then([text](uint64_t amount) {
        KJ_EXPECT(amount == text.size());
      });
    });
  }

private:
  kj::Maybe<kj::Exception> exception;
  HttpHeaderTable table;
};

KJ_TEST("HttpFixedLengthEntityWriter correctly implements tryPumpFrom") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  PumpResponseService service;
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Do one request.
  pipe.ends[1]->write(PIPELINE_TESTS[0].request.raw.asBytes())
      .wait(waitScope);
  pipe.ends[1]->shutdownWrite();
  auto text = pipe.ends[1]->readAllText().wait(waitScope);

  KJ_EXPECT(text ==
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 13\r\n"
      "\r\n"
      "Hello, World!", text);
}

class HangingHttpService final: public HttpService {
  // HttpService that hangs forever.
public:
  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& responseSender) override {
    kj::Promise<void> result = kj::NEVER_DONE;
    ++inFlight;
    return result.attach(kj::defer([this]() {
      if (--inFlight == 0) {
        KJ_IF_SOME(f, onCancelFulfiller) {
          f->fulfill();
        }
      }
    }));
  }

  kj::Promise<void> onCancel() {
    auto paf = kj::newPromiseAndFulfiller<void>();
    onCancelFulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }

  uint inFlight = 0;

private:
  kj::Maybe<kj::Exception> exception;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> onCancelFulfiller;
};

KJ_TEST("HttpServer cancels request when client disconnects") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  HangingHttpService service;
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  KJ_EXPECT(service.inFlight == 0);

  static constexpr auto request = "GET / HTTP/1.1\r\n\r\n"_kj;
  pipe.ends[1]->write(request.asBytes()).wait(waitScope);

  auto cancelPromise = service.onCancel();
  KJ_EXPECT(!cancelPromise.poll(waitScope));
  KJ_EXPECT(service.inFlight == 1);

  // Disconnect client and verify server cancels.
  pipe.ends[1] = nullptr;
  KJ_ASSERT(cancelPromise.poll(waitScope));
  KJ_EXPECT(service.inFlight == 0);
  cancelPromise.wait(waitScope);
}

class SuspendAfter: private HttpService {
  // A SuspendableHttpServiceFactory which responds to the first `n` requests with 200 OK, then
  // suspends all subsequent requests until its counter is reset.

public:
  SuspendAfter(HttpHeaderTable::Builder builder = {})
      : fooHeaderId(builder.add("Foo")),
        barHeaderId(builder.add("Bar")),
        table(builder.build()) {}

  const HttpHeaderTable& getHeaderTable() { return *table; }

  void suspendAfter(uint countdownParam) { countdown = countdownParam; }

  kj::Maybe<kj::Own<HttpService>> operator()(HttpServer::SuspendableRequest& sr) {
    if (countdown == 0) {
      suspendedRequest = sr.suspend();
      return kj::none;
    }
    --countdown;
    return kj::Own<HttpService>(static_cast<HttpService*>(this), kj::NullDisposer::instance);
  }

  kj::Maybe<HttpServer::SuspendedRequest> getSuspended() {
    KJ_DEFER(suspendedRequest = kj::none);
    return kj::mv(suspendedRequest);
  }

private:
  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    // Check headers made it through the transfer.
    KJ_EXPECT(headers.get(fooHeaderId).orDefault("(nil)") == "foo");
    KJ_EXPECT(headers.get(barHeaderId).orDefault("(nil)") == "bar1, bar2");
    bool foundBaz = false;
    headers.forEach([&](kj::StringPtr name, kj::StringPtr value) {
      if (name == "Baz") {
        KJ_EXPECT(!foundBaz);
        KJ_EXPECT(value == "baz");
        foundBaz = true;
      }
    });
    KJ_EXPECT(foundBaz);

    // Send response.
    HttpHeaders responseHeaders(*table);
    response.send(200, "OK", responseHeaders);
    return requestBody.readAllBytes().ignoreResult();
  }

  HttpHeaderId fooHeaderId;
  HttpHeaderId barHeaderId;
  kj::Own<HttpHeaderTable> table;

  uint countdown = kj::maxValue;
  kj::Maybe<HttpServer::SuspendedRequest> suspendedRequest;
};

#define SUSPEND_AFTER_EXPECTED_HEADERS \
  "Foo: foo\r\n" \
  "Bar: bar1\r\n" \
  "Bar: bar2\r\n" \
  "Baz: baz\r\n"

KJ_TEST("HttpServer can suspend a request") {
  // This test sends a single request to an HttpServer three times. First it writes the request to
  // its pipe and arranges for the HttpServer to suspend the request. Then it resumes the suspended
  // request and arranges for this resumption to be suspended as well. Then it resumes once more and
  // arranges for the request to be completed.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // This HttpService will not actually be used, because we're passing a factory in to
  // listenHttpCleanDrain().
  HangingHttpService service;
  SuspendAfter factory;
  HttpServer server(timer, factory.getHeaderTable(), service);

  kj::Maybe<HttpServer::SuspendedRequest> suspendedRequest;

  {
    // Observe the HttpServer suspend.

    factory.suspendAfter(0);
    auto listenPromise = server.listenHttpCleanDrain(*pipe.ends[0], factory);

    static constexpr kj::StringPtr REQUEST =
        "POST / HTTP/1.1\r\n"
        SUSPEND_AFTER_EXPECTED_HEADERS
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "6\r\n"
        "foobar\r\n"
        "0\r\n"
        "\r\n"_kj;
    pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

    // The listen promise is fulfilled with false.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(!listenPromise.wait(waitScope));

    // And we have a SuspendedRequest.
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest != kj::none);
  }

  {
    // Observe the HttpServer suspend again without reading from the connection.

    factory.suspendAfter(0);
    auto listenPromise = server.listenHttpCleanDrain(
        *pipe.ends[0], factory, kj::mv(suspendedRequest));

    // The listen promise is again fulfilled with false.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(!listenPromise.wait(waitScope));

    // We again have a suspendedRequest.
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest != kj::none);
  }

  {
    // The SuspendedRequest is completed.

    factory.suspendAfter(1);
    auto listenPromise = server.listenHttpCleanDrain(
        *pipe.ends[0], factory, kj::mv(suspendedRequest));

    auto drainPromise = kj::evalLast([&]() {
      return server.drain();
    });

    // We need to read the response for the HttpServer to drain.
    auto readPromise = pipe.ends[1]->readAllText();

    // This time, the server drained cleanly.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(listenPromise.wait(waitScope));

    drainPromise.wait(waitScope);

    // Close the server side of the pipe so our read promise completes.
    pipe.ends[0] = nullptr;

    auto response = readPromise.wait(waitScope);
    static constexpr kj::StringPtr RESPONSE =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n"_kj;
    KJ_EXPECT(RESPONSE == response);
  }
}

KJ_TEST("HttpServer can suspend and resume pipelined requests") {
  // This test sends multiple requests with both Content-Length and Transfer-Encoding: chunked
  // bodies, and verifies that suspending both kinds does not corrupt the stream.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // This HttpService will not actually be used, because we're passing a factory in to
  // listenHttpCleanDrain().
  HangingHttpService service;
  SuspendAfter factory;
  HttpServer server(timer, factory.getHeaderTable(), service);

  // We'll suspend the second request.
  kj::Maybe<HttpServer::SuspendedRequest> suspendedRequest;

  static auto LENGTHFUL_REQUEST =
      "POST / HTTP/1.1\r\n"
      "Content-Length: 6\r\n"
      SUSPEND_AFTER_EXPECTED_HEADERS
      "\r\n"
      "foobar"_kjb;
  static auto CHUNKED_REQUEST =
      "POST / HTTP/1.1\r\n"
      "Transfer-Encoding: chunked\r\n"
      SUSPEND_AFTER_EXPECTED_HEADERS
      "\r\n"
      "6\r\n"
      "foobar\r\n"
      "0\r\n"
      "\r\n"_kjb;

  // Set up several requests; we'll suspend and transfer the second and third one.
  auto writePromise = pipe.ends[1]->write(LENGTHFUL_REQUEST)
      .then([&]() {
    return pipe.ends[1]->write(CHUNKED_REQUEST);
  }).then([&]() {
    return pipe.ends[1]->write(LENGTHFUL_REQUEST);
  }).then([&]() {
    return pipe.ends[1]->write(CHUNKED_REQUEST);
  });

  auto readPromise = pipe.ends[1]->readAllText();

  {
    // Observe the HttpServer suspend the second request.

    factory.suspendAfter(1);
    auto listenPromise = server.listenHttpCleanDrain(*pipe.ends[0], factory);

    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(!listenPromise.wait(waitScope));
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest != kj::none);
  }

  {
    // Let's resume one request and suspend the next pipelined request.

    factory.suspendAfter(1);
    auto listenPromise = server.listenHttpCleanDrain(
        *pipe.ends[0], factory, kj::mv(suspendedRequest));

    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(!listenPromise.wait(waitScope));
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest != kj::none);
  }

  {
    // Resume again and run to completion.

    factory.suspendAfter(kj::maxValue);
    auto listenPromise = server.listenHttpCleanDrain(
        *pipe.ends[0], factory, kj::mv(suspendedRequest));

    auto drainPromise = kj::evalLast([&]() {
      return server.drain();
    });

    // This time, the server drained cleanly.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(listenPromise.wait(waitScope));
    // No suspended request this time.
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest == kj::none);

    drainPromise.wait(waitScope);
  }

  writePromise.wait(waitScope);

  // Close the server side of the pipe so our read promise completes.
  pipe.ends[0] = nullptr;

  auto responses = readPromise.wait(waitScope);
  static constexpr kj::StringPtr RESPONSE =
      "HTTP/1.1 200 OK\r\n"
      "Transfer-Encoding: chunked\r\n"
      "\r\n"
      "0\r\n"
      "\r\n"_kj;
  KJ_EXPECT(kj::str(kj::delimited(kj::repeat(RESPONSE, 4), "")) == responses);
}

KJ_TEST("HttpServer can suspend a request with no leftover") {
  // This test verifies that if the request loop's read perfectly ends at the end of message
  // headers, leaving no leftover section, we can still successfully suspend and resume.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  // This HttpService will not actually be used, because we're passing a factory in to
  // listenHttpCleanDrain().
  HangingHttpService service;
  SuspendAfter factory;
  HttpServer server(timer, factory.getHeaderTable(), service);

  kj::Maybe<HttpServer::SuspendedRequest> suspendedRequest;

  {
    factory.suspendAfter(0);
    auto listenPromise = server.listenHttpCleanDrain(*pipe.ends[0], factory);

    static auto REQUEST_HEADERS =
        "POST / HTTP/1.1\r\n"
        SUSPEND_AFTER_EXPECTED_HEADERS
        "Transfer-Encoding: chunked\r\n"
        "\r\n"_kjb;
    pipe.ends[1]->write(REQUEST_HEADERS).wait(waitScope);

    // The listen promise is fulfilled with false.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(!listenPromise.wait(waitScope));

    // And we have a SuspendedRequest. We know that it has no leftover, because we only wrote
    // headers, no body yet.
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest != kj::none);
  }

  {
    factory.suspendAfter(1);
    auto listenPromise = server.listenHttpCleanDrain(
        *pipe.ends[0], factory, kj::mv(suspendedRequest));

    auto drainPromise = kj::evalLast([&]() {
      return server.drain();
    });

    // We need to read the response for the HttpServer to drain.
    auto readPromise = pipe.ends[1]->readAllText();

    static auto REQUEST_BODY =
        "6\r\n"
        "foobar\r\n"
        "0\r\n"
        "\r\n"_kjb;
    pipe.ends[1]->write(REQUEST_BODY).wait(waitScope);

    // Clean drain.
    KJ_EXPECT(listenPromise.poll(waitScope));
    KJ_EXPECT(listenPromise.wait(waitScope));

    drainPromise.wait(waitScope);

    // No SuspendedRequest.
    suspendedRequest = factory.getSuspended();
    KJ_EXPECT(suspendedRequest == kj::none);

    // Close the server side of the pipe so our read promise completes.
    pipe.ends[0] = nullptr;

    auto response = readPromise.wait(waitScope);
    static constexpr kj::StringPtr RESPONSE =
        "HTTP/1.1 200 OK\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n"
        "\r\n"_kj;
    KJ_EXPECT(RESPONSE == response);
  }
}

KJ_TEST("HttpServer::listenHttpCleanDrain() factory-created services outlive requests") {
  // Test that the lifetimes of factory-created Own<HttpService> objects are handled correctly.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  // This HttpService will not actually be used, because we're passing a factory in to
  // listenHttpCleanDrain().
  HangingHttpService service;
  HttpServer server(timer, table, service);

  uint serviceCount = 0;

  // A factory which returns a service whose request() function responds asynchronously.
  auto factory = [&](HttpServer::SuspendableRequest&) -> kj::Own<HttpService> {
    class ServiceImpl final: public HttpService {
    public:
      explicit ServiceImpl(uint& serviceCount): serviceCount(++serviceCount) {}
      ~ServiceImpl() noexcept(false) { --serviceCount; }
      KJ_DISALLOW_COPY_AND_MOVE(ServiceImpl);

      kj::Promise<void> request(
          HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
          kj::AsyncInputStream& requestBody, Response& response) override {
        return evalLater([&serviceCount = serviceCount, &table = table, &requestBody, &response]() {
          // This KJ_EXPECT here is the entire point of this test.
          KJ_EXPECT(serviceCount == 1)
          HttpHeaders responseHeaders(table);
          response.send(200, "OK", responseHeaders);
          return requestBody.readAllBytes().ignoreResult();
        });
      }

    private:
      HttpHeaderTable table;

      uint& serviceCount;
    };

    return kj::heap<ServiceImpl>(serviceCount);
  };

  auto listenPromise = server.listenHttpCleanDrain(*pipe.ends[0], factory);

  static constexpr kj::StringPtr REQUEST =
      "POST / HTTP/1.1\r\n"
      "Content-Length: 6\r\n"
      "\r\n"
      "foobar"_kj;
  pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

  // We need to read the response for the HttpServer to drain.
  auto readPromise = pipe.ends[1]->readAllText();

  // http-socketpair-test quirk: we must drive the request loop past the point of receiving request
  // headers so that our call to server.drain() doesn't prematurely cancel the request.
  KJ_EXPECT(!listenPromise.poll(waitScope));

  auto drainPromise = kj::evalLast([&]() {
    return server.drain();
  });

  // Clean drain.
  KJ_EXPECT(listenPromise.poll(waitScope));
  KJ_EXPECT(listenPromise.wait(waitScope));

  drainPromise.wait(waitScope);

  // Close the server side of the pipe so our read promise completes.
  pipe.ends[0] = nullptr;
  auto response = readPromise.wait(waitScope);

  static constexpr kj::StringPtr RESPONSE =
      "HTTP/1.1 200 OK\r\n"
      "Transfer-Encoding: chunked\r\n"
      "\r\n"
      "0\r\n"
      "\r\n"_kj;
  KJ_EXPECT(RESPONSE == response);
}

// -----------------------------------------------------------------------------

KJ_TEST("newHttpService from HttpClient") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
  auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::Promise<void> writeResponsesPromise = kj::READY_NOW;
  for (auto& testCase: PIPELINE_TESTS) {
    writeResponsesPromise = writeResponsesPromise
        .then([&]() {
      return expectRead(*backPipe.ends[1], testCase.request.raw);
    }).then([&]() {
      return backPipe.ends[1]->write(testCase.response.raw.asBytes());
    });
  }

  {
    HttpHeaderTable table;
    auto backClient = newHttpClient(table, *backPipe.ends[0]);
    auto frontService = newHttpService(*backClient);
    HttpServer frontServer(timer, table, *frontService);
    auto listenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[1]));

    for (auto& testCase: PIPELINE_TESTS) {
      KJ_CONTEXT(testCase.request.raw, testCase.response.raw);

      frontPipe.ends[0]->write(testCase.request.raw.asBytes())
               .wait(waitScope);

      expectRead(*frontPipe.ends[0], testCase.response.raw).wait(waitScope);
    }

    frontPipe.ends[0]->shutdownWrite();
    listenTask.wait(waitScope);
  }

  backPipe.ends[0]->shutdownWrite();
  writeResponsesPromise.wait(waitScope);
}

KJ_TEST("newHttpService from HttpClient WebSockets") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
  auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_REQUEST_HANDSHAKE);
  auto writeResponsesPromise = expectRead(*backPipe.ends[1], request)
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_FIRST_MESSAGE_INLINE); })
      .then([&]() { return expectRead(*backPipe.ends[1], WEBSOCKET_SEND_MESSAGE); })
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_REPLY_MESSAGE); })
      .then([&]() { return expectRead(*backPipe.ends[1], WEBSOCKET_SEND_CLOSE); })
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_REPLY_CLOSE); })
      .then([&]() { return expectEnd(*backPipe.ends[1]); })
      .then([&]() { backPipe.ends[1]->shutdownWrite(); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  {
    HttpHeaderTable table;
    FakeEntropySource entropySource;
    HttpClientSettings clientSettings;
    clientSettings.entropySource = entropySource;
    auto backClientStream = kj::mv(backPipe.ends[0]);
    auto backClient = newHttpClient(table, *backClientStream, clientSettings);
    auto frontService = newHttpService(*backClient);
    HttpServer frontServer(timer, table, *frontService);
    auto listenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[1]));

    writeA(*frontPipe.ends[0], request.asBytes()).wait(waitScope);
    expectRead(*frontPipe.ends[0], WEBSOCKET_RESPONSE_HANDSHAKE).wait(waitScope);

    expectRead(*frontPipe.ends[0], WEBSOCKET_FIRST_MESSAGE_INLINE).wait(waitScope);
    writeA(*frontPipe.ends[0], WEBSOCKET_SEND_MESSAGE).wait(waitScope);
    expectRead(*frontPipe.ends[0], WEBSOCKET_REPLY_MESSAGE).wait(waitScope);
    writeA(*frontPipe.ends[0], WEBSOCKET_SEND_CLOSE).wait(waitScope);
    expectRead(*frontPipe.ends[0], WEBSOCKET_REPLY_CLOSE).wait(waitScope);

    frontPipe.ends[0]->shutdownWrite();
    listenTask.wait(waitScope);
  }

  writeResponsesPromise.wait(waitScope);
}

KJ_TEST("HttpClient WebSocket: client can have a custom WebSocket error handler") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // These are WEBSOCKET_REQUEST_HANDSHAKE and WEBSOCKET_RESPONSE_HANDSHAKE but without the "My-Header" header.
  // This test isn't about the HTTP handshake, so the headers are just noise.
  const char wsRequestHandshake[] =
    " HTTP/1.1\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Key: DCI4TgwiOE4MIjhODCI4Tg==\r\n"
    "Sec-WebSocket-Version: 13\r\n"
    "\r\n";
  const auto wsResponseHandshake =
    "HTTP/1.1 101 Switching Protocols\r\n"
    "Connection: Upgrade\r\n"
    "Upgrade: websocket\r\n"
    "Sec-WebSocket-Accept: pShtIFKT0s8RYZvnWY/CrjQD8CM=\r\n"
    "\r\n"_kjb;

  const byte badFrame[] = {
    0xF0, 0x02, 'y', 'o'  // all RSV bits set, plus FIN
  };
  const byte closeFrame[] = {
    0x88, 0xa8, 12, 34, 56, 78, 0x3^12, 0xea^34, // FIN, opcode=Close, code=1009
    'R'^56, 'e'^78, 'c'^12, 'e'^34, 'i'^56, 'v'^78, 'e'^12, 'd'^34, ' '^56,
    'f'^78, 'r'^12, 'a'^34, 'm'^56, 'e'^78, ' '^12,
    'h'^34, 'a'^56, 'd'^78, ' '^12,
    'R'^34, 'S'^56, 'V'^78, ' '^12,
    'b'^34, 'i'^56, 't'^78, 's'^12, ' '^34,
    '2'^56, ' '^78,
    'o'^12, 'r'^34, ' '^56,
    '3'^78, ' '^12,
    's'^34, 'e'^56, 't'^78,
  };

  auto request = kj::str("GET /websocket", wsRequestHandshake);
  auto serverPromise = expectRead(*pipe.ends[1], request)
      .then([&]() { return writeA(*pipe.ends[1], wsResponseHandshake); })
      .then([&]() { return writeA(*pipe.ends[1], badFrame); })
      .then([&]() { return expectRead(*pipe.ends[1], closeFrame); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  {
    HttpHeaderTable table;
    FakeEntropySource entropySource;
    HttpClientSettings clientSettings;
    WebSocketErrorCatcher errorCatcher;
    clientSettings.entropySource = entropySource;
    clientSettings.webSocketErrorHandler = errorCatcher;

    auto clientStream = kj::mv(pipe.ends[0]);
    auto httpClient = newHttpClient(table, *clientStream, clientSettings);
    auto wsClientPromise = httpClient->openWebSocket("/websocket", HttpHeaders(table))
      .then([&](kj::HttpClient::WebSocketResponse resp) { return kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>()); })
      .then([](kj::Own<kj::WebSocket> webSocket) -> kj::Promise<kj::WebSocket::Message> { return webSocket->receive().attach(kj::mv(webSocket)); })
      .eagerlyEvaluate([](kj::Exception e) -> kj::WebSocket::Message { return kj::str("irrelevant value"); });

    wsClientPromise.wait(waitScope);
    KJ_EXPECT(errorCatcher.errors.size() == 1);
  }

  serverPromise.wait(waitScope);
}

KJ_TEST("newHttpService from HttpClient WebSockets disconnect") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
  auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;

  auto request = kj::str("GET /websocket", WEBSOCKET_REQUEST_HANDSHAKE);
  auto writeResponsesPromise = expectRead(*backPipe.ends[1], request)
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_RESPONSE_HANDSHAKE); })
      .then([&]() { return writeA(*backPipe.ends[1], WEBSOCKET_FIRST_MESSAGE_INLINE); })
      .then([&]() { return expectRead(*backPipe.ends[1], WEBSOCKET_SEND_MESSAGE); })
      .then([&]() { backPipe.ends[1]->shutdownWrite(); })
      .eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });

  {
    HttpHeaderTable table;
    FakeEntropySource entropySource;
    HttpClientSettings clientSettings;
    clientSettings.entropySource = entropySource;
    auto backClient = newHttpClient(table, *backPipe.ends[0], clientSettings);
    auto frontService = newHttpService(*backClient);
    HttpServer frontServer(timer, table, *frontService);
    auto listenTask = frontServer.listenHttp(kj::mv(frontPipe.ends[1]));

    writeA(*frontPipe.ends[0], request.asBytes()).wait(waitScope);
    expectRead(*frontPipe.ends[0], WEBSOCKET_RESPONSE_HANDSHAKE).wait(waitScope);

    expectRead(*frontPipe.ends[0], WEBSOCKET_FIRST_MESSAGE_INLINE).wait(waitScope);
    writeA(*frontPipe.ends[0], WEBSOCKET_SEND_MESSAGE).wait(waitScope);

    KJ_EXPECT(frontPipe.ends[0]->readAllText().wait(waitScope) == "");

    frontPipe.ends[0]->shutdownWrite();
    listenTask.wait(waitScope);
  }

  writeResponsesPromise.wait(waitScope);
}

// -----------------------------------------------------------------------------

KJ_TEST("newHttpClient from HttpService") {
  auto PIPELINE_TESTS = pipelineTestCases();

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  TestHttpService service(PIPELINE_TESTS, table);
  auto client = newHttpClient(service);

  for (auto& testCase: PIPELINE_TESTS) {
    testHttpClient(waitScope, table, *client, testCase);
  }
}

KJ_TEST("newHttpClient from HttpService WebSockets") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable::Builder tableBuilder;
  HttpHeaderId hMyHeader = tableBuilder.add("My-Header");
  auto headerTable = tableBuilder.build();
  TestWebSocketService service(*headerTable, hMyHeader);
  auto client = newHttpClient(service);

  testWebSocketClient(waitScope, *headerTable, hMyHeader, *client);
}

KJ_TEST("adapted client/server propagates request exceptions like non-adapted client") {
  KJ_HTTP_TEST_SETUP_IO;

  HttpHeaderTable table;
  HttpHeaders headers(table);

  class FailingHttpClient final: public HttpClient {
  public:
    Request request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
      KJ_FAIL_ASSERT("request_fail");
    }

    kj::Promise<WebSocketResponse> openWebSocket(
        kj::StringPtr url, const HttpHeaders& headers) override {
      KJ_FAIL_ASSERT("websocket_fail");
    }
  };

  auto rawClient = kj::heap<FailingHttpClient>();

  auto innerClient = kj::heap<FailingHttpClient>();
  auto adaptedService = kj::newHttpService(*innerClient).attach(kj::mv(innerClient));
  auto adaptedClient = kj::newHttpClient(*adaptedService).attach(kj::mv(adaptedService));

  KJ_EXPECT_THROW_MESSAGE("request_fail", rawClient->request(HttpMethod::POST, "/"_kj, headers));
  KJ_EXPECT_THROW_MESSAGE("request_fail", adaptedClient->request(HttpMethod::POST, "/"_kj, headers));

  KJ_EXPECT_THROW_MESSAGE("websocket_fail", rawClient->openWebSocket("/"_kj, headers));
  KJ_EXPECT_THROW_MESSAGE("websocket_fail", adaptedClient->openWebSocket("/"_kj, headers));
}

class DelayedCompletionHttpService final: public HttpService {
public:
  DelayedCompletionHttpService(HttpHeaderTable& table, kj::Maybe<uint64_t> expectedLength)
      : table(table), expectedLength(expectedLength) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    auto stream = response.send(200, "OK", HttpHeaders(table), expectedLength);
    auto promise = stream->write("foo"_kjb);
    return promise.attach(kj::mv(stream)).then([this]() {
      return kj::mv(paf.promise);
    });
  }

  kj::PromiseFulfiller<void>& getFulfiller() { return *paf.fulfiller; }

private:
  HttpHeaderTable& table;
  kj::Maybe<uint64_t> expectedLength;
  kj::PromiseFulfillerPair<void> paf = kj::newPromiseAndFulfiller<void>();
};

void doDelayedCompletionTest(bool exception, kj::Maybe<uint64_t> expectedLength) noexcept {
  KJ_HTTP_TEST_SETUP_IO;

  HttpHeaderTable table;

  DelayedCompletionHttpService service(table, expectedLength);
  auto client = newHttpClient(service);

  auto resp = client->request(HttpMethod::GET, "/", HttpHeaders(table), uint64_t(0))
      .response.wait(waitScope);
  KJ_EXPECT(resp.statusCode == 200);

  // Read "foo" from the response body: works
  char buffer[16]{};
  KJ_ASSERT(resp.body->tryRead(buffer, 1, sizeof(buffer)).wait(waitScope) == 3);
  buffer[3] = '\0';
  KJ_EXPECT(buffer == "foo"_kj);

  // But reading any more hangs.
  auto promise = resp.body->tryRead(buffer, 1, sizeof(buffer));

  KJ_EXPECT(!promise.poll(waitScope));

  // Until we cause the service to return.
  if (exception) {
    service.getFulfiller().reject(KJ_EXCEPTION(FAILED, "service-side failure"));
  } else {
    service.getFulfiller().fulfill();
  }

  KJ_ASSERT(promise.poll(waitScope));

  if (exception) {
    KJ_EXPECT_THROW_MESSAGE("service-side failure", promise.wait(waitScope));
  } else {
    promise.wait(waitScope);
  }
};

KJ_TEST("adapted client waits for service to complete before returning EOF on response stream") {
  doDelayedCompletionTest(false, uint64_t(3));
}

KJ_TEST("adapted client waits for service to complete before returning EOF on chunked response") {
  doDelayedCompletionTest(false, kj::none);
}

KJ_TEST("adapted client propagates throw from service after complete response body sent") {
  doDelayedCompletionTest(true, uint64_t(3));
}

KJ_TEST("adapted client propagates throw from service after incomplete response body sent") {
  doDelayedCompletionTest(true, uint64_t(6));
}

KJ_TEST("adapted client propagates throw from service after chunked response body sent") {
  doDelayedCompletionTest(true, kj::none);
}

class DelayedCompletionWebSocketHttpService final: public HttpService {
public:
  DelayedCompletionWebSocketHttpService(HttpHeaderTable& table, bool closeUpstreamFirst)
      : table(table), closeUpstreamFirst(closeUpstreamFirst) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_ASSERT(headers.isWebSocket());

    auto ws = response.acceptWebSocket(HttpHeaders(table));
    kj::Promise<void> promise = kj::READY_NOW;
    if (closeUpstreamFirst) {
      // Wait for a close message from the client before starting.
      promise = promise.then([&ws = *ws]() { return ws.receive(); }).ignoreResult();
    }
    promise = promise
        .then([&ws = *ws]() { return ws.send("foo"_kj); })
        .then([&ws = *ws]() { return ws.close(1234, "closed"_kj); });
    if (!closeUpstreamFirst) {
      // Wait for a close message from the client at the end.
      promise = promise.then([&ws = *ws]() { return ws.receive(); }).ignoreResult();
    }
    return promise.attach(kj::mv(ws)).then([this]() {
      return kj::mv(paf.promise);
    });
  }

  kj::PromiseFulfiller<void>& getFulfiller() { return *paf.fulfiller; }

private:
  HttpHeaderTable& table;
  bool closeUpstreamFirst;
  kj::PromiseFulfillerPair<void> paf = kj::newPromiseAndFulfiller<void>();
};

void doDelayedCompletionWebSocketTest(bool exception, bool closeUpstreamFirst) noexcept {
  KJ_HTTP_TEST_SETUP_IO;

  HttpHeaderTable table;

  DelayedCompletionWebSocketHttpService service(table, closeUpstreamFirst);
  auto client = newHttpClient(service);

  auto resp = client->openWebSocket("/", HttpHeaders(table)).wait(waitScope);
  auto ws = kj::mv(KJ_ASSERT_NONNULL(resp.webSocketOrBody.tryGet<kj::Own<WebSocket>>()));

  if (closeUpstreamFirst) {
    // Send "close" immediately.
    ws->close(1234, "whatever"_kj).wait(waitScope);
  }

  // Read "foo" from the WebSocket: works
  {
    auto msg = ws->receive().wait(waitScope);
    KJ_ASSERT(msg.is<kj::String>());
    KJ_ASSERT(msg.get<kj::String>() == "foo");
  }

  kj::Promise<void> promise = nullptr;
  if (closeUpstreamFirst) {
    // Receiving the close hangs.
    promise = ws->receive()
        .then([](WebSocket::Message&& msg) { KJ_EXPECT(msg.is<WebSocket::Close>()); });
  } else {
    auto msg = ws->receive().wait(waitScope);
    KJ_ASSERT(msg.is<WebSocket::Close>());

    // Sending a close hangs.
    promise = ws->close(1234, "whatever"_kj);
  }
  KJ_EXPECT(!promise.poll(waitScope));

  // Until we cause the service to return.
  if (exception) {
    service.getFulfiller().reject(KJ_EXCEPTION(FAILED, "service-side failure"));
  } else {
    service.getFulfiller().fulfill();
  }

  KJ_ASSERT(promise.poll(waitScope));

  if (exception) {
    KJ_EXPECT_THROW_MESSAGE("service-side failure", promise.wait(waitScope));
  } else {
    promise.wait(waitScope);
  }
};

KJ_TEST("adapted client waits for service to complete before completing upstream close on WebSocket") {
  doDelayedCompletionWebSocketTest(false, false);
}

KJ_TEST("adapted client waits for service to complete before returning downstream close on WebSocket") {
  doDelayedCompletionWebSocketTest(false, true);
}

KJ_TEST("adapted client propagates throw from service after WebSocket upstream close sent") {
  doDelayedCompletionWebSocketTest(true, false);
}

KJ_TEST("adapted client propagates throw from service after WebSocket downstream close sent") {
  doDelayedCompletionWebSocketTest(true, true);
}

// -----------------------------------------------------------------------------

class CountingIoStream final: public kj::AsyncIoStream {
  // An AsyncIoStream wrapper which decrements a counter when destroyed (allowing us to count how
  // many connections are open).

public:
  CountingIoStream(kj::Own<kj::AsyncIoStream> inner, uint& count)
      : inner(kj::mv(inner)), count(count) {}
  ~CountingIoStream() noexcept(false) {
    --count;
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner->tryRead(buffer, minBytes, maxBytes);
  }
  kj::Maybe<uint64_t> tryGetLength() override {
    return inner->tryGetLength();;
  }
  kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
    return inner->pumpTo(output, amount);
  }
  kj::Promise<void> write(ArrayPtr<const byte> buffer) override {
    return inner->write(buffer);
  }
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    return inner->write(pieces);
  }
  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
      kj::AsyncInputStream& input, uint64_t amount = kj::maxValue) override {
    return inner->tryPumpFrom(input, amount);
  }
  Promise<void> whenWriteDisconnected() override {
    return inner->whenWriteDisconnected();
  }
  void shutdownWrite() override {
    return inner->shutdownWrite();
  }
  void abortRead() override {
    return inner->abortRead();
  }

public:
  kj::Own<AsyncIoStream> inner;
  uint& count;
};

class CountingNetworkAddress final: public kj::NetworkAddress {
public:
  CountingNetworkAddress(kj::NetworkAddress& inner, uint& count, uint& cumulative)
      : inner(inner), count(count), addrCount(ownAddrCount), cumulative(cumulative) {}
  CountingNetworkAddress(kj::Own<kj::NetworkAddress> inner, uint& count, uint& addrCount)
      : inner(*inner), ownInner(kj::mv(inner)), count(count), addrCount(addrCount),
        cumulative(ownCumulative) {}
  ~CountingNetworkAddress() noexcept(false) {
    --addrCount;
  }

  kj::Promise<kj::Own<kj::AsyncIoStream>> connect() override {
    ++count;
    ++cumulative;
    return inner.connect()
        .then([this](kj::Own<kj::AsyncIoStream> stream) -> kj::Own<kj::AsyncIoStream> {
      return kj::heap<CountingIoStream>(kj::mv(stream), count);
    });
  }

  kj::Own<kj::ConnectionReceiver> listen() override { KJ_UNIMPLEMENTED("test"); }
  kj::Own<kj::NetworkAddress> clone() override { KJ_UNIMPLEMENTED("test"); }
  kj::String toString() override { KJ_UNIMPLEMENTED("test"); }

private:
  kj::NetworkAddress& inner;
  kj::Own<kj::NetworkAddress> ownInner;
  uint& count;
  uint ownAddrCount = 1;
  uint& addrCount;
  uint ownCumulative = 0;
  uint& cumulative;
};

class ConnectionCountingNetwork final: public kj::Network {
public:
  // Only the tests that use OS pipes (KJ_HTTP_TEST_USE_OS_PIPE) construct one.
  [[maybe_unused]] ConnectionCountingNetwork(kj::Network& inner, uint& count, uint& addrCount)
      : inner(inner), count(count), addrCount(addrCount) {}

  Promise<Own<NetworkAddress>> parseAddress(StringPtr addr, uint portHint = 0) override {
    ++addrCount;
    return inner.parseAddress(addr, portHint)
        .then([this](Own<NetworkAddress>&& addr) -> Own<NetworkAddress> {
      return kj::heap<CountingNetworkAddress>(kj::mv(addr), count, addrCount);
    });
  }
  Own<NetworkAddress> getSockaddr(const void* sockaddr, uint len) override {
    KJ_UNIMPLEMENTED("test");
  }
  Own<Network> restrictPeers(
      kj::ArrayPtr<const kj::StringPtr> allow,
      kj::ArrayPtr<const kj::StringPtr> deny = nullptr) override {
    KJ_UNIMPLEMENTED("test");
  }

private:
  kj::Network& inner;
  uint& count;
  uint& addrCount;
};

class DummyService final: public HttpService {
public:
  DummyService(HttpHeaderTable& headerTable): headerTable(headerTable) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    if (!headers.isWebSocket()) {
      if (url == "/throw") {
        return KJ_EXCEPTION(FAILED, "client requested failure");
      }

      auto body = kj::str(headers.get(HttpHeaderId::HOST).orDefault("null"), ":", url);
      auto stream = response.send(200, "OK", HttpHeaders(headerTable), body.size());
      auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
      promises.add(stream->write(body.asBytes()));
      promises.add(requestBody.readAllBytes().ignoreResult());
      return kj::joinPromises(promises.finish()).attach(kj::mv(stream), kj::mv(body));
    } else {
      auto ws = response.acceptWebSocket(HttpHeaders(headerTable));
      auto body = kj::str(headers.get(HttpHeaderId::HOST).orDefault("null"), ":", url);
      auto sendPromise = ws->send(body);

      auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
      promises.add(sendPromise.attach(kj::mv(body)));
      promises.add(ws->receive().ignoreResult());
      return kj::joinPromises(promises.finish()).attach(kj::mv(ws));
    }
  }

private:
  HttpHeaderTable& headerTable;
};

KJ_TEST("HttpClient connection management") {
  KJ_HTTP_TEST_SETUP_IO;
  KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR;

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  DummyService service(headerTable);
  HttpServerSettings serverSettings;
  HttpServer server(serverTimer, headerTable, service, serverSettings);
  auto listenTask = server.listenHttp(*listener);

  uint count = 0;
  uint cumulative = 0;
  CountingNetworkAddress countingAddr(*addr, count, cumulative);

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  auto client = newHttpClient(clientTimer, headerTable, countingAddr, clientSettings);

  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 0);

  uint i = 0;
  auto doRequest = [&]() {
    uint n = i++;
    return client->request(HttpMethod::GET, kj::str("/", n), HttpHeaders(headerTable)).response
        .then([](HttpClient::Response&& response) {
      auto promise = response.body->readAllText();
      return promise.attach(kj::mv(response.body));
    }).then([n](kj::String body) {
      KJ_EXPECT(body == kj::str("null:/", n));
    });
  };

  // We can do several requests in a row and only have one connection.
  doRequest().wait(waitScope);
  doRequest().wait(waitScope);
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 1);

  // But if we do two in parallel, we'll end up with two connections.
  auto req1 = doRequest();
  auto req2 = doRequest();
  req1.wait(waitScope);
  req2.wait(waitScope);
  KJ_EXPECT(count == 2);
  KJ_EXPECT(cumulative == 2);

  // We can reuse after a POST, provided we write the whole POST body properly.
  {
    auto req = client->request(
        HttpMethod::POST, kj::str("/foo"), HttpHeaders(headerTable), size_t(6));
    req.body->write("foobar"_kjb).wait(waitScope);
    req.response.wait(waitScope).body->readAllBytes().wait(waitScope);
  }
  KJ_EXPECT(count == 2);
  KJ_EXPECT(cumulative == 2);
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 2);
  KJ_EXPECT(cumulative == 2);

  // Advance time for half the timeout, then exercise one of the connections.
  clientTimer.advanceTo(clientTimer.now() + clientSettings.idleTimeout / 2);
  doRequest().wait(waitScope);
  doRequest().wait(waitScope);
  waitScope.poll();
  KJ_EXPECT(count == 2);
  KJ_EXPECT(cumulative == 2);

  // Advance time past when the other connection should time out. It should be dropped.
  clientTimer.advanceTo(clientTimer.now() + clientSettings.idleTimeout * 3 / 4);
  waitScope.poll();
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 2);

  // Wait for the other to drop.
  clientTimer.advanceTo(clientTimer.now() + clientSettings.idleTimeout / 2);
  waitScope.poll();
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 2);

  // New request creates a new connection again.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 3);

  // WebSocket connections are not reused.
  client->openWebSocket(kj::str("/websocket"), HttpHeaders(headerTable))
      .wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 3);

  // Errored connections are not reused.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 4);
  client->request(HttpMethod::GET, kj::str("/throw"), HttpHeaders(headerTable)).response
      .wait(waitScope).body->readAllBytes().wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 4);

  // Connections where we failed to read the full response body are not reused.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 5);
  client->request(HttpMethod::GET, kj::str("/foo"), HttpHeaders(headerTable)).response
      .wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 5);

  // Connections where we didn't even wait for the response headers are not reused.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 6);
  client->request(HttpMethod::GET, kj::str("/foo"), HttpHeaders(headerTable));
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 6);

  // Connections where we failed to write the full request body are not reused.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 7);
  client->request(HttpMethod::POST, kj::str("/foo"), HttpHeaders(headerTable), size_t(6)).response
      .wait(waitScope).body->readAllBytes().wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 7);

  // If the server times out the connection, we figure it out on the client.
  doRequest().wait(waitScope);

  // TODO(someday): Figure out why the following poll is necessary for the test to pass on Windows
  //   and Mac.  Without it, it seems that the request's connection never starts, so the
  //   subsequent advanceTo() does not actually time out the connection.
  waitScope.poll();

  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 8);
  serverTimer.advanceTo(serverTimer.now() + serverSettings.pipelineTimeout * 2);
  waitScope.poll();
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 8);

  // Can still make requests.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 9);

  // A request refused before anything is sent (here, for an invalid URL) leaves its connection in
  // the pool, and we must still notice when the server times that connection out.
  waitScope.poll();
  KJ_EXPECT_THROW_MESSAGE("invalid request URL",
      client->request(HttpMethod::GET, "/foo bar", HttpHeaders(headerTable)));
  serverTimer.advanceTo(serverTimer.now() + serverSettings.pipelineTimeout * 2);
  waitScope.poll();
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 9);

  // So the next request gets a new connection.
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 10);
}

KJ_TEST("HttpClient disable connection reuse") {
  KJ_HTTP_TEST_SETUP_IO;
  KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR;

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  DummyService service(headerTable);
  HttpServerSettings serverSettings;
  HttpServer server(serverTimer, headerTable, service, serverSettings);
  auto listenTask = server.listenHttp(*listener);

  uint count = 0;
  uint cumulative = 0;
  CountingNetworkAddress countingAddr(*addr, count, cumulative);

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.idleTimeout = 0 * kj::SECONDS;
  auto client = newHttpClient(clientTimer, headerTable, countingAddr, clientSettings);

  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 0);

  uint i = 0;
  auto doRequest = [&]() {
    uint n = i++;
    return client->request(HttpMethod::GET, kj::str("/", n), HttpHeaders(headerTable)).response
        .then([](HttpClient::Response&& response) {
      auto promise = response.body->readAllText();
      return promise.attach(kj::mv(response.body));
    }).then([n](kj::String body) {
      KJ_EXPECT(body == kj::str("null:/", n));
    });
  };

  // Each serial request gets its own connection.
  doRequest().wait(waitScope);
  doRequest().wait(waitScope);
  doRequest().wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 3);

  // Each parallel request gets its own connection.
  auto req1 = doRequest();
  auto req2 = doRequest();
  req1.wait(waitScope);
  req2.wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 5);
}

KJ_TEST("HttpClient concurrency limiting") {
#if KJ_HTTP_TEST_USE_OS_PIPE && !__linux__
  // On Windows and Mac, OS event delivery is not always immediate, and that seems to make this
  // test flakey. On Linux, events are always immediately delivered. For now, we compile the test
  // but we don't run it outside of Linux. We do run the in-memory-pipes version on all OSs since
  // that mode shouldn't depend on kernel behavior at all.
  return;
#endif

  KJ_HTTP_TEST_SETUP_IO;
  KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR;

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  DummyService service(headerTable);
  HttpServerSettings serverSettings;
  HttpServer server(serverTimer, headerTable, service, serverSettings);
  auto listenTask = server.listenHttp(*listener);

  uint count = 0;
  uint cumulative = 0;
  CountingNetworkAddress countingAddr(*addr, count, cumulative);

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.idleTimeout = 0 * kj::SECONDS;
  auto innerClient = newHttpClient(clientTimer, headerTable, countingAddr, clientSettings);

  struct CallbackEvent {
    uint runningCount;
    uint pendingCount;

    bool operator==(const CallbackEvent& other) const {
      return runningCount == other.runningCount && pendingCount == other.pendingCount;
    }
    // TODO(someday): Can use default spaceship operator in C++20:
    //auto operator<=>(const CallbackEvent&) const = default;
  };

  kj::Vector<CallbackEvent> callbackEvents;
  auto callback = [&](uint runningCount, uint pendingCount) {
    callbackEvents.add(CallbackEvent{runningCount, pendingCount});
  };
  auto client = newConcurrencyLimitingHttpClient(*innerClient, 1, kj::mv(callback));

  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 0);

  uint i = 0;
  auto doRequest = [&]() {
    uint n = i++;
    return client->request(HttpMethod::GET, kj::str("/", n), HttpHeaders(headerTable)).response
        .then([](HttpClient::Response&& response) {
      auto promise = response.body->readAllText();
      return promise.attach(kj::mv(response.body));
    }).then([n](kj::String body) {
      KJ_EXPECT(body == kj::str("null:/", n));
    });
  };

  // Second connection blocked by first.
  auto req1 = doRequest();

  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 0} }));
  callbackEvents.clear();

  auto req2 = doRequest();

  // TODO(someday): Figure out why this poll() is necessary on Windows and macOS.
  waitScope.poll();

  KJ_EXPECT(req1.poll(waitScope));
  KJ_EXPECT(!req2.poll(waitScope));
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 1);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 1} }));
  callbackEvents.clear();

  // Releasing first connection allows second to start.
  req1.wait(waitScope);
  KJ_EXPECT(req2.poll(waitScope));
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 2);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 0} }));
  callbackEvents.clear();

  req2.wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 2);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {0, 0} }));
  callbackEvents.clear();

  // Using body stream after releasing blocked response promise throws no exception
  auto req3 = doRequest();
  {
    kj::Own<kj::AsyncOutputStream> req4Body;
    {
      auto req4 = client->request(HttpMethod::GET, kj::str("/", ++i), HttpHeaders(headerTable));
      waitScope.poll();
      req4Body = kj::mv(req4.body);
    }
    auto writePromise = req4Body->write("a"_kjb);
    KJ_EXPECT(!writePromise.poll(waitScope));
  }
  req3.wait(waitScope);
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 3);

  // Similar connection limiting for web sockets
  // TODO(someday): Figure out why the sequencing of websockets events does
  // not work correctly on Windows (and maybe macOS?).  The solution is not as
  // simple as inserting poll()s as above, since doing so puts the websocket in
  // a state that trips a "previous HTTP message body incomplete" assertion,
  // while trying to write 500 network response.
  callbackEvents.clear();
  auto ws1 = kj::heap(client->openWebSocket(kj::str("/websocket"), HttpHeaders(headerTable)));
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 0} }));
  callbackEvents.clear();
  auto ws2 = kj::heap(client->openWebSocket(kj::str("/websocket"), HttpHeaders(headerTable)));
  KJ_EXPECT(ws1->poll(waitScope));
  KJ_EXPECT(!ws2->poll(waitScope));
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 4);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 1} }));
  callbackEvents.clear();

  {
    auto response1 = ws1->wait(waitScope);
    KJ_EXPECT(!ws2->poll(waitScope));
    KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({}));
  }
  KJ_EXPECT(ws2->poll(waitScope));
  KJ_EXPECT(count == 1);
  KJ_EXPECT(cumulative == 5);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {1, 0} }));
  callbackEvents.clear();
  {
    auto response2 = ws2->wait(waitScope);
    KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({}));
  }
  KJ_EXPECT(count == 0);
  KJ_EXPECT(cumulative == 5);
  KJ_EXPECT(callbackEvents == kj::ArrayPtr<const CallbackEvent>({ {0, 0} }));
}

KJ_TEST("HttpClient releaseSlotOnHeadersReceived") {
#if KJ_HTTP_TEST_USE_OS_PIPE && !__linux__
  return;
#endif

  // Comprehensive test for releaseSlotOnHeadersReceived. With maxConcurrentRequests=1, we
  // interleave regular HTTP, WebSocket, and CONNECT requests, tightly controlling when the server
  // sends response headers and when the client reads response bodies. We verify concurrent and
  // cumulative connection counts at every step.

  KJ_HTTP_TEST_SETUP_IO;
  KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR;

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  // A service where the test controls exactly when each request's response headers are sent.
  // Each incoming request (HTTP, WS, or CONNECT) co_awaits a gate promise before responding.
  struct GatedService final: public HttpService {
    HttpHeaderTable& headerTable;
    uint nextGate = 0;
    kj::Vector<kj::Promise<void>> gates;

    GatedService(HttpHeaderTable& headerTable): headerTable(headerTable) {}

    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& response) override {
      KJ_ASSERT(nextGate < gates.size(), "no gate available for incoming request");
      co_await gates[nextGate++];
      if (headers.isWebSocket()) {
        auto ws = response.acceptWebSocket(HttpHeaders(headerTable));
        // Send a message, then wait for the client to close.
        co_await ws->send("hello from server"_kj);
        co_await ws->receive();
      } else {
        auto body = kj::str("body:", url);
        auto stream = response.send(200, "OK", HttpHeaders(headerTable), body.size());
        co_await stream->write(body.asBytes());
        co_await requestBody.readAllBytes();
      }
    }

    kj::Promise<void> connect(kj::StringPtr host,
                              const HttpHeaders& headers,
                              kj::AsyncIoStream& connection,
                              ConnectResponse& response,
                              kj::HttpConnectSettings settings) override {
      KJ_ASSERT(nextGate < gates.size(), "no gate available for incoming CONNECT");
      co_await gates[nextGate++];
      response.accept(200, "OK", HttpHeaders(headerTable));
      co_await connection.pumpTo(connection);
    }
  };

  GatedService service(headerTable);

  // Create gate fulfillers. We'll need gates for: http1, http2, ws, connect1, connect2.
  kj::Vector<kj::Own<kj::PromiseFulfiller<void>>> gateFulfillers;
  for (auto i KJ_UNUSED: kj::zeroTo(5)) {
    auto paf = kj::newPromiseAndFulfiller<void>();
    service.gates.add(kj::mv(paf.promise));
    gateFulfillers.add(kj::mv(paf.fulfiller));
  }
  auto& httpGate1 = *gateFulfillers[0];
  auto& httpGate2 = *gateFulfillers[1];
  auto& wsGate = *gateFulfillers[2];
  auto& connectGate1 = *gateFulfillers[3];
  auto& connectGate2 = *gateFulfillers[4];

  HttpServerSettings serverSettings;
  HttpServer server(serverTimer, headerTable, service, serverSettings);
  auto listenTask = server.listenHttp(*listener);

  uint count = 0;
  uint cumulative = 0;
  CountingNetworkAddress countingAddr(*addr, count, cumulative);

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.idleTimeout = 0 * kj::SECONDS;
  auto innerClient = newHttpClient(clientTimer, headerTable, countingAddr, clientSettings);

  uint concurrent = 0;
  ConcurrencyLimitingHttpClientSettings settings;
  settings.maxConcurrentRequests = 1;
  settings.countChangedCallback = [&](uint runningCount, uint pendingCount) {
    concurrent = runningCount;
  };
  settings.releaseSlotOnHeadersReceived = true;
  auto client = newConcurrencyLimitingHttpClient(*innerClient, kj::mv(settings));

  KJ_EXPECT(concurrent == 0);
  KJ_EXPECT(cumulative == 0);

  // ---------------------------------------------------------------------------
  // Regular HTTP requests
  // ---------------------------------------------------------------------------

  // Issue HTTP request 1. It takes the only slot.
  auto http1 = client->request(HttpMethod::GET, kj::str("/1"), HttpHeaders(headerTable));
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 1);

  // Issue HTTP request 2. It's queued behind http1 in the concurrency limiter.
  auto http2 = client->request(HttpMethod::GET, kj::str("/2"), HttpHeaders(headerTable));
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 1);  // Still 1: http2 hasn't opened a connection yet.

  // Neither response is ready (server hasn't sent headers).
  KJ_EXPECT(!http1.response.poll(waitScope));
  KJ_EXPECT(!http2.response.poll(waitScope));

  // Signal server to respond to http1. Its headers arrive, releasing the slot.
  httpGate1.fulfill();
  KJ_ASSERT(http1.response.poll(waitScope));
  auto httpResp1 = http1.response.wait(waitScope);
  KJ_EXPECT(httpResp1.statusCode == 200);

  // http2 should now be unblocked and have opened a connection. The slot transferred from http1
  // to http2 (released on headers, immediately acquired by queued http2).
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 2);

  // But http2's response is not ready yet (server hasn't responded to it).
  KJ_EXPECT(!http2.response.poll(waitScope));

  // ---------------------------------------------------------------------------
  // WebSocket request (while http2 is still waiting for headers)
  // ---------------------------------------------------------------------------

  // Issue a WebSocket request. It's queued because http2 holds the slot.
  auto wsReq = client->openWebSocket(kj::str("/websocket"), HttpHeaders(headerTable));
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 2);  // WS hasn't opened a connection yet.

  // Signal server to respond to http2. Its headers arrive, releasing the slot.
  httpGate2.fulfill();
  KJ_ASSERT(http2.response.poll(waitScope));
  auto httpResp2 = http2.response.wait(waitScope);
  KJ_EXPECT(httpResp2.statusCode == 200);

  // WS should now be unblocked. The slot transferred from http2 to ws.
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 3);

  // Read http2's body before http1's body, proving the slot was already released.
  auto body2 = httpResp2.body->readAllText().wait(waitScope);
  KJ_EXPECT(body2 == "body:/2");
  auto body1 = httpResp1.body->readAllText().wait(waitScope);
  KJ_EXPECT(body1 == "body:/1");

  // ---------------------------------------------------------------------------
  // CONNECT requests (while WS is still waiting for headers)
  // ---------------------------------------------------------------------------

  // Issue CONNECT request 1. It's queued because WS holds the slot.
  auto connect1 = client->connect("host1:443"_kj, HttpHeaders(headerTable), {});
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 3);  // connect1 hasn't opened a connection yet.

  // Signal server to accept WS. The WS upgrade response releases the slot.
  wsGate.fulfill();
  KJ_ASSERT(wsReq.poll(waitScope));
  auto wsResp = wsReq.wait(waitScope);
  KJ_EXPECT(wsResp.statusCode == 101);
  auto& ws = KJ_ASSERT_NONNULL(wsResp.webSocketOrBody.tryGet<kj::Own<WebSocket>>());

  // CONNECT 1 should now be unblocked. The slot transferred from ws to connect1.
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 4);

  // Issue CONNECT request 2. It's queued because connect1 holds the slot.
  auto connect2 = client->connect("host2:443"_kj, HttpHeaders(headerTable), {});
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 4);  // connect2 hasn't opened a connection yet.

  // Read the WS message and close the WebSocket.
  auto wsMsg = ws->receive().wait(waitScope);
  KJ_ASSERT(wsMsg.is<kj::String>());
  KJ_EXPECT(wsMsg.get<kj::String>() == "hello from server");
  ws->close(1000, "done"_kj).wait(waitScope);

  // Signal server to accept CONNECT 1. The 200 status releases the slot.
  connectGate1.fulfill();
  KJ_ASSERT(connect1.status.poll(waitScope));
  auto status1 = connect1.status.wait(waitScope);
  KJ_EXPECT(status1.statusCode == 200);

  // CONNECT 2 should now be unblocked. The slot transferred from connect1 to connect2.
  waitScope.poll();
  KJ_EXPECT(concurrent == 1);
  KJ_EXPECT(cumulative == 5);

  // Signal server to accept CONNECT 2. No more queued requests, so the slot is freed.
  connectGate2.fulfill();
  KJ_ASSERT(connect2.status.poll(waitScope));
  auto status2 = connect2.status.wait(waitScope);
  KJ_EXPECT(status2.statusCode == 200);
  KJ_EXPECT(concurrent == 0);
  KJ_EXPECT(cumulative == 5);

  // ---------------------------------------------------------------------------
  // Verify CONNECT tunnels are usable
  // ---------------------------------------------------------------------------

  // Write and read through both CONNECT tunnels. We must start the read before waiting on the
  // write, because the in-memory pipe has no buffering: the server's pumpTo forwards data
  // synchronously, and the write won't complete until the echoed data is read.
  {
    auto writePromise = connect1.connection->write("tunnel1"_kjb);
    expectRead(*connect1.connection, "tunnel1"_kj).wait(waitScope);
    writePromise.wait(waitScope);
  }
  {
    auto writePromise = connect2.connection->write("tunnel2"_kjb);
    expectRead(*connect2.connection, "tunnel2"_kj).wait(waitScope);
    writePromise.wait(waitScope);
  }

  connect1.connection->shutdownWrite();
  connect2.connection->shutdownWrite();

  KJ_EXPECT(cumulative == 5);
}

KJ_TEST("HttpClient releaseSlotOnHeadersReceived immediate path") {
#if KJ_HTTP_TEST_USE_OS_PIPE && !__linux__
  return;
#endif

  // The previous test exercises the queued path for openWebSocket() and connect(). This test
  // ensures the immediate path (concurrentRequests < maxConcurrentRequests) is also covered for
  // all three request types by issuing each when the slot is free.

  KJ_HTTP_TEST_SETUP_IO;
  KJ_HTTP_TEST_SETUP_LOOPBACK_LISTENER_AND_ADDR;

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  struct Service final: public HttpService {
    HttpHeaderTable& headerTable;
    Service(HttpHeaderTable& headerTable): headerTable(headerTable) {}

    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& response) override {
      if (headers.isWebSocket()) {
        auto ws = response.acceptWebSocket(HttpHeaders(headerTable));
        co_await ws->receive();
      } else {
        auto body = "ok"_kjb;
        auto stream = response.send(200, "OK", HttpHeaders(headerTable), body.size());
        co_await stream->write(body);
        co_await requestBody.readAllBytes();
      }
    }

    kj::Promise<void> connect(kj::StringPtr host,
                              const HttpHeaders& headers,
                              kj::AsyncIoStream& connection,
                              ConnectResponse& response,
                              kj::HttpConnectSettings settings) override {
      response.accept(200, "OK", HttpHeaders(headerTable));
      co_await connection.pumpTo(connection);
    }
  };

  Service service(headerTable);
  HttpServerSettings serverSettings;
  HttpServer server(serverTimer, headerTable, service, serverSettings);
  auto listenTask = server.listenHttp(*listener);

  uint count = 0;
  uint cumulative = 0;
  CountingNetworkAddress countingAddr(*addr, count, cumulative);

  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;
  clientSettings.idleTimeout = 0 * kj::SECONDS;
  auto innerClient = newHttpClient(clientTimer, headerTable, countingAddr, clientSettings);

  uint concurrent = 0;
  ConcurrencyLimitingHttpClientSettings settings;
  settings.maxConcurrentRequests = 1;
  settings.countChangedCallback = [&](uint runningCount, uint pendingCount) {
    concurrent = runningCount;
  };
  settings.releaseSlotOnHeadersReceived = true;
  auto client = newConcurrencyLimitingHttpClient(*innerClient, kj::mv(settings));

  // HTTP request — immediate path.
  KJ_EXPECT(concurrent == 0);
  auto http = client->request(HttpMethod::GET, kj::str("/"), HttpHeaders(headerTable));
  KJ_EXPECT(concurrent == 1);
  auto httpResp = http.response.wait(waitScope);
  KJ_EXPECT(httpResp.statusCode == 200);
  KJ_EXPECT(concurrent == 0);
  httpResp.body->readAllText().wait(waitScope);
  KJ_EXPECT(cumulative == 1);

  // WebSocket — immediate path.
  KJ_EXPECT(concurrent == 0);
  auto wsResp = client->openWebSocket(kj::str("/websocket"), HttpHeaders(headerTable))
      .wait(waitScope);
  KJ_EXPECT(wsResp.statusCode == 101);
  KJ_EXPECT(concurrent == 0);
  auto& ws = KJ_ASSERT_NONNULL(wsResp.webSocketOrBody.tryGet<kj::Own<WebSocket>>());
  ws->close(1000, "done"_kj).wait(waitScope);
  KJ_EXPECT(cumulative == 2);

  // CONNECT — immediate path.
  KJ_EXPECT(concurrent == 0);
  auto conn = client->connect("host:443"_kj, HttpHeaders(headerTable), {});
  KJ_EXPECT(concurrent == 1);
  auto status = conn.status.wait(waitScope);
  KJ_EXPECT(status.statusCode == 200);
  KJ_EXPECT(concurrent == 0);
  conn.connection->shutdownWrite();
  KJ_EXPECT(cumulative == 3);
}

KJ_TEST("HttpClient concurrency slots share the HTTP queue and metrics") {
  EventLoop loop;
  WaitScope waitScope(loop);
  HttpHeaderTable table;
  DummyService service(table);
  auto inner = newHttpClient(service);
  uint running = 0;
  uint pending = 0;
  auto client = newConcurrencyLimitingHttpClient(*inner, {
    .maxConcurrentRequests = 1,
    .countChangedCallback = [&](uint r, uint p) { running = r; pending = p; },
    .releaseSlotOnHeadersReceived = true,
  });
  auto first = client->acquireSlot().wait(waitScope);
  KJ_EXPECT(running == 1 && pending == 0);
  auto request = client->request(HttpMethod::GET, "/mixed", HttpHeaders(table), uint64_t(0));
  KJ_EXPECT(running == 1 && pending == 1);
  auto second = client->acquireSlot().eagerlyEvaluate(nullptr);
  KJ_EXPECT(!second.poll(waitScope));
  KJ_EXPECT(running == 1 && pending == 2);
  first = nullptr;
  auto response = request.response.wait(waitScope);
  // The HTTP body is still unread. Receiving its headers must release the setup slot.
  auto token = second.wait(waitScope);
  KJ_EXPECT(running == 1 && pending == 0);
  KJ_EXPECT(response.body->readAllText().wait(waitScope) == "null:/mixed");
  token = nullptr;
  KJ_EXPECT(running == 0 && pending == 0);

  // Canceling a queued slot must not consume capacity when the current holder releases it.
  first = client->acquireSlot().wait(waitScope);
  auto canceled = client->acquireSlot();
  auto next = client->acquireSlot().eagerlyEvaluate(nullptr);
  canceled = nullptr;
  first = nullptr;
  token = next.wait(waitScope);
  KJ_EXPECT(running == 1 && pending == 0);
  token = nullptr;
  KJ_EXPECT(running == 0 && pending == 0);
}

KJ_TEST("HttpClientImpl connect()") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable headerTable;
  auto client = newHttpClient(headerTable, *pipe.ends[0]);

  auto req = client->connect("foo:123", HttpHeaders(headerTable), {});

  char buffer[16]{};
  auto readPromise = req.connection->tryRead(buffer, 16, 16);

  expectRead(*pipe.ends[1], "CONNECT foo:123 HTTP/1.1\r\n\r\n").wait(waitScope);

  pipe.ends[1]->write("HTTP/1.1 200 OK\r\n\r\nthis is the"_kjb).wait(waitScope);

  KJ_EXPECT(!readPromise.poll(waitScope));

  kj::Promise<void> writePromise = nullptr;
  writePromise = pipe.ends[1]->write(" connection content!!"_kjb);

  KJ_ASSERT(readPromise.poll(waitScope));
  KJ_ASSERT(readPromise.wait(waitScope) == 16);
  KJ_EXPECT(kj::str(kj::ArrayPtr<char>(buffer)) == "this is the conn"_kj);

  KJ_EXPECT(req.connection->tryRead(buffer, 16, 16).wait(waitScope) == 16);
  KJ_EXPECT(kj::str(kj::ArrayPtr<char>(buffer)) == "ection content!!"_kj);

  KJ_ASSERT(writePromise.poll(waitScope));
  writePromise.wait(waitScope);
}

#if KJ_HTTP_TEST_USE_OS_PIPE
// This test relies on access to the network.
KJ_TEST("NetworkHttpClient connect impl") {
  KJ_HTTP_TEST_SETUP_IO;
  auto listener1 = io.provider->getNetwork().parseAddress("localhost", 0)
      .wait(io.waitScope)->listen();

  auto ignored KJ_UNUSED = listener1->accept().then([](Own<kj::AsyncIoStream> stream) {
    auto buffer = kj::str("test");
    return stream->write(buffer.asBytes()).attach(kj::mv(stream), kj::mv(buffer));
  }).eagerlyEvaluate(nullptr);

  HttpClientSettings clientSettings;
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;
  auto client = newHttpClient(clientTimer, headerTable,
      io.provider->getNetwork(), kj::none, clientSettings);
  auto request = client->connect(
      kj::str("localhost:", listener1->getPort()), HttpHeaders(headerTable), {});

  auto buf = kj::heapArray<char>(4);
  return request.connection->tryRead(buf.begin(), 1, buf.size())
      .then([buf = kj::mv(buf)](size_t count) {
    KJ_ASSERT(count == 4);
    KJ_ASSERT(kj::str(buf.asChars()) == "test");
  }).attach(kj::mv(request.connection)).wait(io.waitScope);
}
#endif

#if KJ_HTTP_TEST_USE_OS_PIPE
// TODO(someday): Implement mock kj::Network for userspace version of this test?
KJ_TEST("HttpClient multi host") {
  auto io = kj::setupAsyncIo();

  kj::TimerImpl serverTimer(kj::origin<kj::TimePoint>());
  kj::TimerImpl clientTimer(kj::origin<kj::TimePoint>());
  HttpHeaderTable headerTable;

  auto listener1 = io.provider->getNetwork().parseAddress("localhost", 0)
      .wait(io.waitScope)->listen();
  auto listener2 = io.provider->getNetwork().parseAddress("localhost", 0)
      .wait(io.waitScope)->listen();
  DummyService service(headerTable);
  HttpServer server(serverTimer, headerTable, service);
  auto listenTask1 = server.listenHttp(*listener1);
  auto listenTask2 = server.listenHttp(*listener2);

  uint count = 0, addrCount = 0;
  uint tlsCount = 0, tlsAddrCount = 0;
  ConnectionCountingNetwork countingNetwork(io.provider->getNetwork(), count, addrCount);
  ConnectionCountingNetwork countingTlsNetwork(io.provider->getNetwork(), tlsCount, tlsAddrCount);

  HttpClientSettings clientSettings;
  auto client = newHttpClient(clientTimer, headerTable,
      countingNetwork, countingTlsNetwork, clientSettings);

  KJ_EXPECT(count == 0);

  uint i = 0;
  auto doRequest = [&](bool tls, uint port) {
    uint n = i++;
    // We stick a double-slash in the URL to test that it doesn't get coalesced into one slash,
    // which was a bug in the past.
    return client->request(HttpMethod::GET,
        kj::str((tls ? "https://localhost:" : "http://localhost:"), port, "//", n),
                HttpHeaders(headerTable)).response
        .then([](HttpClient::Response&& response) {
      auto promise = response.body->readAllText();
      return promise.attach(kj::mv(response.body));
    }).then([n, port](kj::String body) {
      KJ_EXPECT(body == kj::str("localhost:", port, "://", n), body, port, n);
    });
  };

  uint port1 = listener1->getPort();
  uint port2 = listener2->getPort();

  // We can do several requests in a row to the same host and only have one connection.
  doRequest(false, port1).wait(io.waitScope);
  doRequest(false, port1).wait(io.waitScope);
  doRequest(false, port1).wait(io.waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(tlsCount == 0);
  KJ_EXPECT(addrCount == 1);
  KJ_EXPECT(tlsAddrCount == 0);

  // Request a different host, and now we have two connections.
  doRequest(false, port2).wait(io.waitScope);
  KJ_EXPECT(count == 2);
  KJ_EXPECT(tlsCount == 0);
  KJ_EXPECT(addrCount == 2);
  KJ_EXPECT(tlsAddrCount == 0);

  // Try TLS.
  doRequest(true, port1).wait(io.waitScope);
  KJ_EXPECT(count == 2);
  KJ_EXPECT(tlsCount == 1);
  KJ_EXPECT(addrCount == 2);
  KJ_EXPECT(tlsAddrCount == 1);

  // Try first host again, no change in connection count.
  doRequest(false, port1).wait(io.waitScope);
  KJ_EXPECT(count == 2);
  KJ_EXPECT(tlsCount == 1);
  KJ_EXPECT(addrCount == 2);
  KJ_EXPECT(tlsAddrCount == 1);

  // Multiple requests in parallel forces more connections to that host.
  auto promise1 = doRequest(false, port1);
  auto promise2 = doRequest(false, port1);
  promise1.wait(io.waitScope);
  promise2.wait(io.waitScope);
  KJ_EXPECT(count == 3);
  KJ_EXPECT(tlsCount == 1);
  KJ_EXPECT(addrCount == 2);
  KJ_EXPECT(tlsAddrCount == 1);

  // Let everything expire.
  clientTimer.advanceTo(clientTimer.now() + clientSettings.idleTimeout * 2);
  io.waitScope.poll();
  KJ_EXPECT(count == 0);
  KJ_EXPECT(tlsCount == 0);
  KJ_EXPECT(addrCount == 0);
  KJ_EXPECT(tlsAddrCount == 0);

  // We can still request those hosts again.
  doRequest(false, port1).wait(io.waitScope);
  KJ_EXPECT(count == 1);
  KJ_EXPECT(tlsCount == 0);
  KJ_EXPECT(addrCount == 1);
  KJ_EXPECT(tlsAddrCount == 0);
}
#endif

// -----------------------------------------------------------------------------

#if KJ_HTTP_TEST_USE_OS_PIPE
// This test only makes sense using the real network.
KJ_TEST("HttpClient to capnproto.org") {
  auto io = kj::setupAsyncIo();

  auto maybeConn = io.provider->getNetwork().parseAddress("capnproto.org", 80)
      .then([](kj::Own<kj::NetworkAddress> addr) {
    auto promise = addr->connect();
    return promise.attach(kj::mv(addr));
  }).then([](kj::Own<kj::AsyncIoStream>&& connection) -> kj::Maybe<kj::Own<kj::AsyncIoStream>> {
    return kj::mv(connection);
  }, [](kj::Exception&& e) -> kj::Maybe<kj::Own<kj::AsyncIoStream>> {
    KJ_LOG(WARNING, "skipping test because couldn't connect to capnproto.org");
    return kj::none;
  }).wait(io.waitScope);

  KJ_IF_SOME(conn, maybeConn) {
    // Successfully connected to capnproto.org. Try doing GET /. We expect to get a redirect to
    // HTTPS, because what kind of horrible web site would serve in plaintext, really?

    HttpHeaderTable table;
    auto client = newHttpClient(table, *conn);

    HttpHeaders headers(table);
    headers.setPtr(HttpHeaderId::HOST, "capnproto.org");

    auto response = client->request(HttpMethod::GET, "/", headers).response.wait(io.waitScope);
    KJ_EXPECT(response.statusCode / 100 == 3);
    auto location = KJ_ASSERT_NONNULL(response.headers->get(HttpHeaderId::LOCATION));
    KJ_EXPECT(location == "https://capnproto.org/");

    auto body = response.body->readAllText().wait(io.waitScope);
  }
}
#endif

// =======================================================================================
// Misc bugfix tests

class ReadCancelHttpService final: public HttpService {
  // HttpService that tries to read all request data but cancels after 1ms and sends a response.
public:
  ReadCancelHttpService(kj::Timer& timer, HttpHeaderTable& headerTable)
      : timer(timer), headerTable(headerTable) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& responseSender) override {
    if (method == HttpMethod::POST) {
      // Try to read all content, but cancel after 1ms.

      // Actually, we can't literally cancel mid-read, because this leaves the stream in an
      // unknown state which requires closing the connection. Instead, we know that the sender
      // will send 5 bytes, so we read that, then pause.
      static byte junk[5];
      return requestBody.read(junk)
          .then([]() -> kj::Promise<void> { return kj::NEVER_DONE; })
          .exclusiveJoin(timer.afterDelay(1 * kj::MILLISECONDS))
          .then([this, &responseSender]() {
        responseSender.send(408, "Request Timeout", kj::HttpHeaders(headerTable), uint64_t(0));
      });
    } else {
      responseSender.send(200, "OK", kj::HttpHeaders(headerTable), uint64_t(0));
      return kj::READY_NOW;
    }
  }

private:
  kj::Timer& timer;
  HttpHeaderTable& headerTable;
};

KJ_TEST("canceling a length stream mid-read correctly discards rest of request") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  ReadCancelHttpService service(timer, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  {
    static constexpr kj::StringPtr REQUEST =
        "POST / HTTP/1.1\r\n"
        "Content-Length: 6\r\n"
        "\r\n"
        "fooba"_kj;  // incomplete
    pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

    auto promise = expectRead(*pipe.ends[1],
        "HTTP/1.1 408 Request Timeout\r\n"
        "Content-Length: 0\r\n"
        "\r\n"_kj);

    KJ_EXPECT(!promise.poll(waitScope));

    // Trigger timeout, then response should be sent.
    timer.advanceTo(timer.now() + 1 * kj::MILLISECONDS);
    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);
  }

  // We left our request stream hanging. The server will try to read and discard the request body.
  // Let's give it the rest of the data, followed by a second request.
  {
    static constexpr kj::StringPtr REQUEST =
        "r"
        "GET / HTTP/1.1\r\n"
        "\r\n"_kj;
    pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

    auto promise = expectRead(*pipe.ends[1],
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 0\r\n"
        "\r\n"_kj);
    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);
  }
}

KJ_TEST("canceling a chunked stream mid-read correctly discards rest of request") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  ReadCancelHttpService service(timer, table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  {
    static constexpr kj::StringPtr REQUEST =
        "POST / HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "6\r\n"
        "fooba"_kj;  // incomplete chunk
    pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

    auto promise = expectRead(*pipe.ends[1],
        "HTTP/1.1 408 Request Timeout\r\n"
        "Content-Length: 0\r\n"
        "\r\n"_kj);

    KJ_EXPECT(!promise.poll(waitScope));

    // Trigger timeout, then response should be sent.
    timer.advanceTo(timer.now() + 1 * kj::MILLISECONDS);
    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);
  }

  // We left our request stream hanging. The server will try to read and discard the request body.
  // Let's give it the rest of the data, followed by a second request.
  {
    static constexpr kj::StringPtr REQUEST =
        "r\r\n"
        "4a\r\n"
        "this is some text that is the body of a chunk and not a valid chunk header\r\n"
        "0\r\n"
        "\r\n"
        "GET / HTTP/1.1\r\n"
        "\r\n"_kj;
    pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);

    auto promise = expectRead(*pipe.ends[1],
        "HTTP/1.1 200 OK\r\n"
        "Content-Length: 0\r\n"
        "\r\n"_kj);
    KJ_ASSERT(promise.poll(waitScope));
    promise.wait(waitScope);
  }
}

KJ_TEST("drain() doesn't lose bytes when called at the wrong moment") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  DummyService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttpCleanDrain(*pipe.ends[0]);

  // Do a regular request.
  static constexpr kj::StringPtr REQUEST =
      "GET / HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n"_kj;
  pipe.ends[1]->write(REQUEST.asBytes()).wait(waitScope);
  expectRead(*pipe.ends[1],
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 13\r\n"
      "\r\n"
      "example.com:/"_kj).wait(waitScope);

  // Make sure the server is blocked on the next read from the socket.
  kj::Promise<void>(kj::NEVER_DONE).poll(waitScope);

  // Now simultaneously deliver a new request AND drain the socket.
  auto drainPromise = server.drain();
  static constexpr kj::StringPtr REQUEST2 =
      "GET /foo HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n"_kj;
  pipe.ends[1]->write(REQUEST2.asBytes()).wait(waitScope);

#if KJ_HTTP_TEST_USE_OS_PIPE
  // In the case of an OS pipe, the drain will complete before any data is read from the socket.
  drainPromise.wait(waitScope);

  // The HTTP server should indicate the connection was released but still valid.
  KJ_ASSERT(listenTask.wait(waitScope));

  // The request will not have been read off the socket. We can read it now.
  pipe.ends[1]->shutdownWrite();
  KJ_EXPECT(pipe.ends[0]->readAllText().wait(waitScope) == REQUEST2);

#else
  // In the case of an in-memory pipe, the write() will have delivered bytes directly to the
  // destination buffer synchronously, which means that the server must handle the request
  // before draining.
  KJ_EXPECT(!drainPromise.poll(waitScope));

  // The HTTP request should get a response.
  expectRead(*pipe.ends[1],
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 16\r\n"
      "\r\n"
      "example.com:/foo"_kj).wait(waitScope);

  // Now the drain completes.
  drainPromise.wait(waitScope);

  // The HTTP server should indicate the connection was released but still valid.
  KJ_ASSERT(listenTask.wait(waitScope));
#endif
}

KJ_TEST("drain() does not cancel the first request on a new connection") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  DummyService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttpCleanDrain(*pipe.ends[0]);

  // Request a drain(). It won't complete, because the newly-connected socket is considered to have
  // an in-flight request.
  auto drainPromise = server.drain();
  KJ_EXPECT(!drainPromise.poll(waitScope));

  // Deliver the request.
  static auto REQUEST2 =
      "GET /foo HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n"_kjb;
  pipe.ends[1]->write(REQUEST2).wait(waitScope);

  // It should get a response.
  expectRead(*pipe.ends[1],
      "HTTP/1.1 200 OK\r\n"
      "Content-Length: 16\r\n"
      "\r\n"
      "example.com:/foo"_kj).wait(waitScope);

  // Now the drain completes.
  drainPromise.wait(waitScope);

  // The HTTP server should indicate the connection was released but still valid.
  KJ_ASSERT(listenTask.wait(waitScope));
}

KJ_TEST("drain() when NOT using listenHttpCleanDrain() sends Connection: close header") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  DummyService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  // Request a drain(). It won't complete, because the newly-connected socket is considered to have
  // an in-flight request.
  auto drainPromise = server.drain();
  KJ_EXPECT(!drainPromise.poll(waitScope));

  // Deliver the request.
  static auto REQUEST2 =
      "GET /foo HTTP/1.1\r\n"
      "Host: example.com\r\n"
      "\r\n"_kjb;
  pipe.ends[1]->write(REQUEST2).wait(waitScope);

  // It should get a response.
  expectRead(*pipe.ends[1],
      "HTTP/1.1 200 OK\r\n"
      "Connection: close\r\n"
      "Content-Length: 16\r\n"
      "\r\n"
      "example.com:/foo"_kj).wait(waitScope);

  // And then EOF.
  auto rest = pipe.ends[1]->readAllText();
  KJ_ASSERT(rest.poll(waitScope));
  KJ_EXPECT(rest.wait(waitScope) == nullptr);

  // The drain task and listen task are done.
  drainPromise.wait(waitScope);
  listenTask.wait(waitScope);
}

class BrokenConnectionListener final: public kj::ConnectionReceiver {
public:
  void fulfillOne(kj::Own<kj::AsyncIoStream> stream) {
    fulfiller->fulfill(kj::mv(stream));
  }

  kj::Promise<kj::Own<kj::AsyncIoStream>> accept() override {
    auto paf = kj::newPromiseAndFulfiller<kj::Own<kj::AsyncIoStream>>();
    fulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }

  uint getPort() override {
    KJ_UNIMPLEMENTED("not used");
  }

private:
  kj::Own<kj::PromiseFulfiller<kj::Own<kj::AsyncIoStream>>> fulfiller;
};

class BrokenConnection final: public kj::AsyncIoStream {
public:
  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return KJ_EXCEPTION(FAILED, "broken");
  }
  Promise<void> write(ArrayPtr<const byte> buffer) override {
    return KJ_EXCEPTION(FAILED, "broken");
  }
  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return KJ_EXCEPTION(FAILED, "broken");
  }
  Promise<void> whenWriteDisconnected() override {
    return kj::NEVER_DONE;
  }

  void shutdownWrite() override {}
};

KJ_TEST("HttpServer.listenHttp() doesn't prematurely terminate if an accepted connection is broken") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  DummyService service(table);
  HttpServer server(timer, table, service);

  BrokenConnectionListener listener;
  auto promise = server.listenHttp(listener).eagerlyEvaluate(nullptr);

  // Loop is waiting for a connection.
  KJ_ASSERT(!promise.poll(waitScope));

  KJ_EXPECT_LOG(ERROR, "failed: broken");
  listener.fulfillOne(kj::heap<BrokenConnection>());

  // The loop should not have stopped, even though the connection was broken.
  KJ_ASSERT(!promise.poll(waitScope));
}

KJ_TEST("HttpServer handles disconnected exception for clients disconnecting after headers") {
  // This test case reproduces a race condition where a client could disconnect after the server
  // sent response headers but before it sent the response body, resulting in a broken pipe
  // "disconnected" exception when writing the body.  The default handler for application errors
  // tells the server to ignore "disconnected" exceptions and close the connection, but code
  // after the handler exercised the broken connection, causing the server loop to instead fail
  // with a "failed" exception.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  class SendErrorHttpService final: public HttpService {
    // HttpService that serves an error page via sendError().
  public:
    SendErrorHttpService(HttpHeaderTable& headerTable): headerTable(headerTable) {}
    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& responseSender) override {
      return responseSender.sendError(404, "Not Found", headerTable);
    }

  private:
    HttpHeaderTable& headerTable;
  };

  class DisconnectingAsyncIoStream final: public kj::AsyncIoStream {
  public:
    DisconnectingAsyncIoStream(AsyncIoStream& inner): inner(inner) {}

    Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      return inner.tryRead(buffer, minBytes, maxBytes);
    }

    Maybe<uint64_t> tryGetLength() override { return inner.tryGetLength(); }

    Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) override {
      return inner.pumpTo(output, amount);
    }

    Promise<void> write(ArrayPtr<const byte> buffer) override {
      int writeId = writeCount++;
      if (writeId == 0) {
        // Allow first write (headers) to succeed.
        auto promise = inner.write(buffer)
            .then([this]() { inner.shutdownWrite(); });
        return promise;
      } else if (writeId == 1) {
        // Fail subsequent write (body) with a disconnected exception.
        return KJ_EXCEPTION(DISCONNECTED, "a_disconnected_exception");
      } else {
        KJ_FAIL_ASSERT("Unexpected write");
      }
    }
    Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
      return inner.write(pieces);
    }

    Maybe<Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input, uint64_t amount) override {
      return inner.tryPumpFrom(input, amount);
    }

    Promise<void> whenWriteDisconnected() override {
      return inner.whenWriteDisconnected();
    }

    void shutdownWrite() override {
      return inner.shutdownWrite();
    }

    void abortRead() override {
      return inner.abortRead();
    }

    void getsockopt(int level, int option, void* value, uint* length) override {
      return inner.getsockopt(level, option, value, length);
    }
    void setsockopt(int level, int option, const void* value, uint length) override {
      return inner.setsockopt(level, option, value, length);
    }

    void getsockname(struct sockaddr* addr, uint* length) override {
      return inner.getsockname(addr, length);
    }
    void getpeername(struct sockaddr* addr, uint* length) override {
      return inner.getsockname(addr, length);
    }

    int writeCount = 0;

  private:
    kj::AsyncIoStream& inner;
  };

  class TestErrorHandler: public HttpServerErrorHandler {
  public:
    kj::Promise<void> handleApplicationError(
        kj::Exception exception, kj::Maybe<kj::HttpService::Response&> response) override {
      applicationErrorCount++;
      if (exception.getType() == kj::Exception::Type::DISCONNECTED) {
        // Tell HttpServer to ignore disconnected exceptions (the default behavior).
        return kj::READY_NOW;
      }
      KJ_FAIL_ASSERT("Unexpected application error type", exception.getType());
    }

    int applicationErrorCount = 0;
  };

  TestErrorHandler testErrorHandler;
  HttpServerSettings settings {};
  settings.errorHandler = testErrorHandler;

  HttpHeaderTable table;
  SendErrorHttpService service(table);
  HttpServer server(timer, table, service, settings);

  auto stream = kj::heap<DisconnectingAsyncIoStream>(*pipe.ends[0]);
  auto listenPromise = server.listenHttpCleanDrain(*stream);

  static constexpr auto request = "GET / HTTP/1.1\r\n\r\n"_kj;
  pipe.ends[1]->write(request.asBytes()).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  // Client races to read headers but not body, then disconnects.  (Note that the following code
  // doesn't reliably reproduce the race condition by itself -- DisconnectingAsyncIoStream is
  // needed to ensure the disconnected exception throws on the correct write promise.)
  expectRead(*pipe.ends[1],
    "HTTP/1.1 404 Not Found\r\n"
    "Content-Length: 9\r\n"
    "\r\n"_kj).wait(waitScope);
  pipe.ends[1] = nullptr;

  // The race condition failure would manifest as a "previous HTTP message body incomplete"
  // "FAILED" exception here:
  bool canReuse = listenPromise.wait(waitScope);

  KJ_ASSERT(!canReuse);
  KJ_ASSERT(stream->writeCount == 2);
  KJ_ASSERT(testErrorHandler.applicationErrorCount == 1);
}

KJ_TEST("HttpServer handles disconnected exception for clients disconnecting before a flush") {
  // A response with no body leaves its headers queued until the server flushes after the request
  // handler returns. If the client has disconnected by then, that flush fails with DISCONNECTED.
  // The default error handler ignores the exception, but finishSendingError() used to flush the
  // failed queue again and rethrow it, so the listen loop failed and HttpServer logged it as an
  // unhandled exception.

  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  class EmptyResponseHttpService final: public HttpService {
  public:
    EmptyResponseHttpService(HttpHeaderTable& headerTable): headerTable(headerTable) {}
    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& responseSender) override {
      responseSender.send(200, "OK", HttpHeaders(headerTable), uint64_t(0));
      return kj::READY_NOW;
    }

  private:
    HttpHeaderTable& headerTable;
  };

  class WriteDisconnectedAsyncIoStream final: public kj::AsyncIoStream {
    // Reads from `inner`, but fails every write as if the client had gone away.
  public:
    WriteDisconnectedAsyncIoStream(AsyncIoStream& inner): inner(inner) {}

    Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      return inner.tryRead(buffer, minBytes, maxBytes);
    }
    Promise<void> write(ArrayPtr<const byte> buffer) override {
      ++writeCount;
      return KJ_EXCEPTION(DISCONNECTED, "a_disconnected_exception");
    }
    Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
      ++writeCount;
      return KJ_EXCEPTION(DISCONNECTED, "a_disconnected_exception");
    }
    Promise<void> whenWriteDisconnected() override {
      // Never report the disconnect here, so that only the failed write can end the listen loop.
      return kj::NEVER_DONE;
    }
    void shutdownWrite() override {}

    int writeCount = 0;

  private:
    kj::AsyncIoStream& inner;
  };

  HttpHeaderTable table;
  EmptyResponseHttpService service(table);
  HttpServer server(timer, table, service);

  WriteDisconnectedAsyncIoStream stream(*pipe.ends[0]);
  auto listenPromise = server.listenHttpCleanDrain(stream);

  static constexpr auto request = "GET / HTTP/1.1\r\n\r\n"_kj;
  pipe.ends[1]->write(request.asBytes()).wait(waitScope);

  // The failure would manifest as the DISCONNECTED exception being rethrown here.
  bool canReuse = listenPromise.wait(waitScope);

  KJ_ASSERT(!canReuse);
  KJ_ASSERT(stream.writeCount == 1);
}

// =======================================================================================
// CONNECT tests

class ConnectEchoService final: public HttpService {
    // A simple CONNECT echo. It will always accept, and whatever data it
    // receives will be echoed back.
public:
  ConnectEchoService(HttpHeaderTable& headerTable, uint statusCodeToSend = 200)
      : headerTable(headerTable),
        statusCodeToSend(statusCodeToSend) {
    KJ_ASSERT(statusCodeToSend >= 200 && statusCodeToSend < 300);
  }

  uint connectCount = 0;

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            kj::HttpConnectSettings settings) override {
    connectCount++;
    response.accept(statusCodeToSend, "OK", HttpHeaders(headerTable));
    return connection.pumpTo(connection).ignoreResult();
  }

private:
  HttpHeaderTable& headerTable;
  uint statusCodeToSend;
};

class ConnectRejectService final: public HttpService {
  // A simple CONNECT implementation that always rejects.
public:
  ConnectRejectService(HttpHeaderTable& headerTable, uint statusCodeToSend = 400)
      : headerTable(headerTable),
        statusCodeToSend(statusCodeToSend) {
    KJ_ASSERT(statusCodeToSend >= 300);
  }

  uint connectCount = 0;

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            kj::HttpConnectSettings settings) override {
    connectCount++;
    auto out = response.reject(statusCodeToSend, "Failed"_kj, HttpHeaders(headerTable), 4);
    return out->write("boom"_kjb).attach(kj::mv(out));
  }

private:
  HttpHeaderTable& headerTable;
  uint statusCodeToSend;
};

class ConnectCancelReadService final: public HttpService {
    // A simple CONNECT server that will accept a connection then immediately
    // cancel reading from it to test handling of abrupt termination.
public:
  ConnectCancelReadService(HttpHeaderTable& headerTable)
      : headerTable(headerTable) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            kj::HttpConnectSettings settings) override {
    response.accept(200, "OK", HttpHeaders(headerTable));
    // Return an immediately resolved promise and drop the connection
    return kj::READY_NOW;
  }

private:
  HttpHeaderTable& headerTable;
};

class ConnectCancelWriteService final: public HttpService {
    // A simple CONNECT server that will accept a connection then immediately
    // cancel writing to it to test handling of abrupt termination.
public:
  ConnectCancelWriteService(HttpHeaderTable& headerTable)
      : headerTable(headerTable) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            kj::HttpConnectSettings settings) override {
    response.accept(200, "OK", HttpHeaders(headerTable));
    auto promise KJ_UNUSED = connection.write("hello"_kjb);
    // Return an immediately resolved promise and drop the io
    return kj::READY_NOW;
  }

private:
  HttpHeaderTable& headerTable;
};

class ConnectHttpService final: public HttpService {
  // A CONNECT service that tunnels HTTP requests just to verify that, yes, the CONNECT
  // impl can actually tunnel actual protocols.
public:
  ConnectHttpService(HttpHeaderTable& table)
      : timer(kj::origin<kj::TimePoint>()),
        tunneledService(table),
        server(timer, table, tunneledService) {}
private:

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    KJ_UNIMPLEMENTED("Regular HTTP requests are not implemented here.");
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            kj::HttpConnectSettings settings) override {
    response.accept(200, "OK", HttpHeaders(tunneledService.table));
    return server.listenHttp(kj::Own<kj::AsyncIoStream>(&connection, kj::NullDisposer::instance));
  }

  class SimpleHttpService final: public HttpService {
  public:
    SimpleHttpService(HttpHeaderTable& table) : table(table) {}
    kj::Promise<void> request(
        HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
        kj::AsyncInputStream& requestBody, Response& response) override {
      auto out = response.send(200, "OK"_kj, HttpHeaders(table));
      return out->write("hello there"_kjb).attach(kj::mv(out));
    }

    HttpHeaderTable& table;
  };

  kj::TimerImpl timer;
  SimpleHttpService tunneledService;
  HttpServer server;
};

KJ_TEST("Simple CONNECT Server works") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 200 OK\r\n"
             "\r\n"
             "hello"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}

KJ_TEST("Simple CONNECT Client/Server works") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable clientHeaders;
  // Initiates a CONNECT with the echo server. Once established, sends a bit of data
  // and waits for it to be echoed back.
  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(clientHeaders), {});

  request.status.then([io=kj::mv(request.connection)](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);

    auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
    promises.add(io->write("hello"_kjb));
    promises.add(expectRead(*io, "hello"_kj));
    return kj::joinPromises(promises.finish())
        .then([io=kj::mv(io)]() mutable {
      io->shutdownWrite();
      return expectEnd(*io).attach(kj::mv(io));
    });
  }).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}

KJ_TEST("CONNECT Server (201 status)") {
  KJ_HTTP_TEST_SETUP_IO;

  // Test that CONNECT works with 2xx status codes that typically do
  // not carry a response payload.

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table, 201);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 201 OK\r\n"
             "\r\n"
             "hello"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}

KJ_TEST("CONNECT Client (204 status)") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  // Test that CONNECT works with 2xx status codes that typically do
  // not carry a response payload.

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table, 204);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable clientHeaders;
  // Initiates a CONNECT with the echo server. Once established, sends a bit of data
  // and waits for it to be echoed back.
  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(clientHeaders), {});

  request.status.then([io=kj::mv(request.connection)](auto status) mutable {
    KJ_ASSERT(status.statusCode == 204);
    KJ_ASSERT(status.statusText == "OK"_kj);

    auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
    promises.add(io->write("hello"_kjb));
    promises.add(expectRead(*io, "hello"_kj));

    return kj::joinPromises(promises.finish())
        .then([io=kj::mv(io)]() mutable {
      io->shutdownWrite();
      return expectEnd(*io).attach(kj::mv(io));
    });
  }).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}

KJ_TEST("CONNECT Server rejected") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectRejectService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 400 Failed\r\n"
             "Connection: close\r\n"
             "Content-Length: 4\r\n"
             "\r\n"
             "boom"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}

#ifndef KJ_HTTP_TEST_USE_OS_PIPE
KJ_TEST("CONNECT Client rejected") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectRejectService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable clientHeaders;
  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(clientHeaders), {});

  request.status.then([](auto status) mutable {
    KJ_ASSERT(status.statusCode == 400);
    KJ_ASSERT(status.statusText == "Failed"_kj);

    auto& errorBody = KJ_ASSERT_NONNULL(status.errorBody);

    return expectRead(*errorBody, "boom"_kj).then([&errorBody=*errorBody]() {
      return expectEnd(errorBody);
    }).attach(kj::mv(errorBody));
  }).wait(waitScope);

  listenTask.wait(waitScope);

  KJ_ASSERT(service.connectCount == 1);
}
#endif

KJ_TEST("CONNECT Server cancels read") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectCancelReadService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 200 OK\r\n"
             "\r\n"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);
}

#ifndef KJ_HTTP_TEST_USE_OS_PIPE
KJ_TEST("CONNECT Server cancels read w/client") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectCancelReadService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);
  bool failed = false;

  HttpHeaderTable clientHeaders;
  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(clientHeaders), {});

  request.status.then([&failed, io=kj::mv(request.connection)](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);

    return io->write("hello"_kjb).catch_([&](kj::Exception&& ex) {
      KJ_ASSERT(ex.getType() == kj::Exception::Type::DISCONNECTED);
      failed = true;
    }).attach(kj::mv(io));
  }).wait(waitScope);

  KJ_ASSERT(failed, "the write promise should have failed");

  listenTask.wait(waitScope);
}
#endif

KJ_TEST("CONNECT Server cancels write") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectCancelWriteService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 200 OK\r\n"
             "\r\n"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);
}

#ifndef KJ_HTTP_TEST_USE_OS_PIPE
KJ_TEST("CONNECT Server cancels write w/client") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectCancelWriteService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable clientHeaders;
  bool failed = false;
  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(clientHeaders), {});

  request.status.then([&failed, io=kj::mv(request.connection)](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);

    return io->write("hello"_kjb).catch_([&failed](kj::Exception&& ex) mutable {
      KJ_ASSERT(ex.getType() == kj::Exception::Type::DISCONNECTED);
      failed = true;
    }).attach(kj::mv(io));
  }).wait(waitScope);

  KJ_ASSERT(failed, "the write promise should have failed");

  listenTask.wait(waitScope);
}
#endif

KJ_TEST("CONNECT rejects Transfer-Encoding") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "Transfer-Encoding: chunked\r\n"
             "\r\n"
             "5\r\n"
             "hello"
             "0\r\n"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 400 Bad Request\r\n"
             "Connection: close\r\n"
             "Content-Length: 18\r\n"
             "Content-Type: text/plain\r\n"
             "\r\n"
             "ERROR: Bad Request"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);
}

KJ_TEST("CONNECT rejects Content-Length") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());

  HttpHeaderTable table;
  ConnectEchoService service(table);
  HttpServer server(timer, table, service);

  auto listenTask = server.listenHttp(kj::mv(pipe.ends[0]));

  auto msg = "CONNECT https://example.org HTTP/1.1\r\n"
             "Content-Length: 5\r\n"
             "\r\n"
             "hello"_kjb;

  pipe.ends[1]->write(msg).wait(waitScope);
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 400 Bad Request\r\n"
             "Connection: close\r\n"
             "Content-Length: 18\r\n"
             "Content-Type: text/plain\r\n"
             "\r\n"
             "ERROR: Bad Request"_kj).wait(waitScope);

  expectEnd(*pipe.ends[1]).wait(waitScope);

  listenTask.wait(waitScope);
}

KJ_TEST("CONNECT HTTP-tunneled-over-CONNECT") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  HttpHeaderTable table;
  ConnectHttpService service(table);
  HttpServer server(timer, table, service);

  auto listenTask KJ_UNUSED = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable connectHeaderTable;
  HttpHeaderTable tunneledHeaderTable;
  HttpClientSettings settings;

  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(connectHeaderTable), {});

  auto text = request.status.then([
      &tunneledHeaderTable,
      &settings,
      io=kj::mv(request.connection)](auto status) mutable {
    KJ_ASSERT(status.statusCode == 200);
    KJ_ASSERT(status.statusText == "OK"_kj);
    auto client = newHttpClient(tunneledHeaderTable, *io, settings)
        .attach(kj::mv(io));

    return client->request(HttpMethod::GET, "http://example.org"_kj,
                           HttpHeaders(tunneledHeaderTable))
        .response.then([](HttpClient::Response&& response) {
      return response.body->readAllText().attach(kj::mv(response));
    }).attach(kj::mv(client));
  }).wait(waitScope);

  KJ_ASSERT(text == "hello there");
}

KJ_TEST("CONNECT HTTP-tunneled-over-pipelined-CONNECT") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  HttpHeaderTable table;
  ConnectHttpService service(table);
  HttpServer server(timer, table, service);

  auto listenTask KJ_UNUSED = server.listenHttp(kj::mv(pipe.ends[0]));

  auto client = newHttpClient(table, *pipe.ends[1]);

  HttpHeaderTable connectHeaderTable;
  HttpHeaderTable tunneledHeaderTable;
  HttpClientSettings settings;

  auto request = client->connect(
      "https://example.org"_kj, HttpHeaders(connectHeaderTable), {});
  auto conn = kj::mv(request.connection);
  auto proxyClient = newHttpClient(tunneledHeaderTable, *conn, settings).attach(kj::mv(conn));

  auto get = proxyClient->request(HttpMethod::GET,
                                  "http://example.org"_kj,
                                  HttpHeaders(tunneledHeaderTable));
  auto text = get.response.then([](HttpClient::Response&& response) mutable {
    return response.body->readAllText().attach(kj::mv(response));
  }).attach(kj::mv(proxyClient)).wait(waitScope);

  KJ_ASSERT(text == "hello there");
}

KJ_TEST("CONNECT pipelined via an adapter") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  HttpHeaderTable table;
  ConnectHttpService service(table);
  HttpServer server(timer, table, service);

  auto listenTask KJ_UNUSED = server.listenHttp(kj::mv(pipe.ends[0]));

  bool acceptCalled = false;

  auto client = newHttpClient(table, *pipe.ends[1]);
  auto adaptedService = kj::newHttpService(*client).attach(kj::mv(client));

  // adaptedService is an HttpService that wraps an HttpClient that sends
  // a request to server.

  auto clientPipe = newTwoWayPipe();

  struct ResponseImpl final: public HttpService::ConnectResponse {
    bool& acceptCalled;
    ResponseImpl(bool& acceptCalled) : acceptCalled(acceptCalled) {}
    void accept(uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers) override {
      acceptCalled = true;
    }

    kj::Own<kj::AsyncOutputStream> reject(
        uint statusCode,
        kj::StringPtr statusText,
        const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize) override {
      KJ_UNREACHABLE;
    }
  };

  ResponseImpl response(acceptCalled);

  HttpHeaderTable connectHeaderTable;
  HttpHeaderTable tunneledHeaderTable;
  HttpClientSettings settings;

  auto promise = adaptedService->connect("https://example.org"_kj,
                                         HttpHeaders(connectHeaderTable),
                                         *clientPipe.ends[0],
                                         response,
                                         {}).attach(kj::mv(clientPipe.ends[0]));

  auto proxyClient = newHttpClient(tunneledHeaderTable, *clientPipe.ends[1], settings)
      .attach(kj::mv(clientPipe.ends[1]));

  auto text = proxyClient->request(HttpMethod::GET,
                          "http://example.org"_kj,
                          HttpHeaders(tunneledHeaderTable))
      .response.then([](HttpClient::Response&& response) mutable {
    return response.body->readAllText().attach(kj::mv(response));
  }).wait(waitScope);

  KJ_ASSERT(acceptCalled);
  KJ_ASSERT(text == "hello there");
}

KJ_TEST("CONNECT pipelined via an adapter (reject)") {
  KJ_HTTP_TEST_SETUP_IO;

  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  HttpHeaderTable table;
  ConnectRejectService service(table);
  HttpServer server(timer, table, service);

  auto listenTask KJ_UNUSED = server.listenHttp(kj::mv(pipe.ends[0]));

  bool rejectCalled = false;
  bool failedAsExpected = false;

  auto client = newHttpClient(table, *pipe.ends[1]);
  auto adaptedService = kj::newHttpService(*client).attach(kj::mv(client));

  // adaptedService is an HttpService that wraps an HttpClient that sends
  // a request to server.

  auto clientPipe = newTwoWayPipe();

  struct ResponseImpl final: public HttpService::ConnectResponse {
    bool& rejectCalled;
    kj::OneWayPipe pipe;
    ResponseImpl(bool& rejectCalled)
        : rejectCalled(rejectCalled),
          pipe(kj::newOneWayPipe()) {}
    void accept(uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers) override {
      KJ_UNREACHABLE;
    }

    kj::Own<kj::AsyncOutputStream> reject(
        uint statusCode,
        kj::StringPtr statusText,
        const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize) override {
      rejectCalled = true;
      return kj::mv(pipe.out);
    }

    kj::Own<kj::AsyncInputStream> getRejectStream() {
      return kj::mv(pipe.in);
    }
  };

  ResponseImpl response(rejectCalled);

  HttpHeaderTable connectHeaderTable;
  HttpHeaderTable tunneledHeaderTable;
  HttpClientSettings settings;

  auto promise = adaptedService->connect("https://example.org"_kj,
                                         HttpHeaders(connectHeaderTable),
                                         *clientPipe.ends[0],
                                         response,
                                         {}).attach(kj::mv(clientPipe.ends[0]));

  auto proxyClient = newHttpClient(tunneledHeaderTable, *clientPipe.ends[1], settings)
      .attach(kj::mv(clientPipe.ends[1]));

  auto text = proxyClient->request(HttpMethod::GET,
                       "http://example.org"_kj,
                       HttpHeaders(tunneledHeaderTable))
      .response.then([](HttpClient::Response&& response) mutable {
    return response.body->readAllText().attach(kj::mv(response));
  }, [&](kj::Exception&& ex) -> kj::Promise<kj::String> {
    // We fully expect the stream to fail here.
    if (ex.getDescription() == "stream disconnected prematurely") {
      failedAsExpected = true;
    }
    return kj::str("ok");
  }).wait(waitScope);

  auto rejectStream = response.getRejectStream();

#ifndef KJ_HTTP_TEST_USE_OS_PIPE
  expectRead(*rejectStream, "boom"_kj).wait(waitScope);
#endif

  KJ_ASSERT(rejectCalled);
  KJ_ASSERT(failedAsExpected);
  KJ_ASSERT(text == "ok");
}

KJ_TEST("HttpServer can suspend and resume a CONNECT request") {
  KJ_HTTP_TEST_SETUP_IO;
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  // This HttpService will not actually be used, because we're passing a factory in to
  // listenHttpCleanDrain().
  HangingHttpService service;
  ConnectEchoService echoService(table);
  HttpServer server(timer, table, service);

  bool suspend = true;
  kj::Maybe<HttpServer::SuspendedRequest> suspendedRequest;
  auto factory = [&](HttpServer::SuspendableRequest& sr) -> kj::Maybe<kj::Own<HttpService>> {
    KJ_EXPECT(sr.method == HttpMethod::CONNECT);
    KJ_EXPECT(sr.url == "example.org:443");
    if (suspend) {
      suspendedRequest = sr.suspend();
      return kj::none;
    }
    return kj::Own<HttpService>(&echoService, kj::NullDisposer::instance);
  };

  auto suspendPromise = server.listenHttpCleanDrain(*pipe.ends[0], factory);
  pipe.ends[1]->write("CONNECT example.org:443 HTTP/1.1\r\n\r\nhello"_kjb).wait(waitScope);
  KJ_EXPECT(!suspendPromise.wait(waitScope));
  KJ_ASSERT(suspendedRequest != kj::none);

  // The resumed request reaches connect().
  suspend = false;
  auto listenPromise = server.listenHttpCleanDrain(
      *pipe.ends[0], factory, kj::mv(suspendedRequest));
  pipe.ends[1]->shutdownWrite();

  expectRead(*pipe.ends[1],
             "HTTP/1.1 200 OK\r\n"
             "\r\n"
             "hello"_kj).wait(waitScope);

  KJ_EXPECT(!listenPromise.wait(waitScope));
  KJ_EXPECT(echoService.connectCount == 1);
}

KJ_TEST("HttpClient refuses CONNECT in request()") {
  KJ_HTTP_TEST_SETUP_IO;
  auto pipe = KJ_HTTP_TEST_CREATE_2PIPE;

  HttpHeaderTable table;
  auto client = newHttpClient(table, *pipe.ends[0]);

  KJ_EXPECT_THROW_MESSAGE("use connect() for CONNECT requests",
      client->request(HttpMethod::CONNECT, "example.org:443", HttpHeaders(table)));
}

struct HttpRangeTestCase {
  kj::StringPtr value;
  uint64_t contentLength;
  kj::OneOf<InitializeableArray<HttpByteRange>, HttpEverythingRange, HttpUnsatisfiableRange> expected;

  HttpRangeTestCase(kj::StringPtr value, uint64_t contentLength) :
    value(value), contentLength(contentLength), expected(HttpUnsatisfiableRange {}) {}
  HttpRangeTestCase(kj::StringPtr value, uint64_t contentLength, HttpEverythingRange expected) :
    value(value), contentLength(contentLength), expected(expected) {}
  HttpRangeTestCase(kj::StringPtr value, uint64_t contentLength, InitializeableArray<HttpByteRange> expected) :
    value(value), contentLength(contentLength), expected(kj::mv(expected)) {}
};

KJ_TEST("Range header parsing") {
  static const HttpRangeTestCase RANGE_TEST_CASES[] {
    // ===== Unit =====
    // Check case-insensitive unit must be "bytes" and ignores whitespace
    {"bytes=0-1"_kjc,                 2, HttpEverythingRange {}},
    {"BYTES    =0-1"_kjc,             2, HttpEverythingRange {}},
    {"     bYtEs=0-1"_kjc,            4, {{0,1}}},
    {"    Bytes        =0-1"_kjc,     2, HttpEverythingRange {}},
    // Check fails with other units
    {"nibbles=0-1"_kjc,               2},

    // ===== Interval =====
    // Check valid ranges accepted
    {"bytes=0-1"_kjc,                 8, {{0,1}}},
    {"bytes=  2 -   7   "_kjc,        8, {{2,7}}},
    {"bytes=5-5"_kjc,                 8, {{5,5}}},
    // Check start after end rejected
    {"bytes=1-0"_kjc,                 2},
    // Check start after content rejected
    {"bytes=2-3"_kjc,                 2},
    {"bytes=5-7"_kjc,                 2},
    // Check end after content clamped
    {"bytes=0-2"_kjc,                 2, HttpEverythingRange {}},
    {"bytes=1-5"_kjc,                 3, {{1,2}}},
    // Check multiple valid ranges accepted
    {"bytes=  1-3  , 6-7,10-11"_kjc, 12, {{1,3},{6,7},{10,11}}},
    // Check overlapping ranges accepted
    {"bytes=0-2,1-3"_kjc,             5, {{0,2},{1,3}}},
    // Check unsatisfiable ranges ignored
    {"bytes=1-2,7-8"_kjc,             5, {{1,2}}},

    // ===== Prefix =====
    // Check valid ranges accepted
    {"bytes=2-"_kjc,                  8, {{2,7}}},
    {"bytes=5-"_kjc,                  6, {{5,5}}},
    // Check start after content rejected
    {"bytes=2-"_kjc,                  2},
    {"bytes=5-"_kjc,                  2},
    // Check multiple valid ranges accepted
    {"bytes=  1-  ,6-, 10-11 "_kjc,  12, {{1,11},{6,11},{10,11}}},
    // Check positions past 2^32 are not truncated against a 64-bit content length
    {"bytes=5000000000-5000000001"_kjc, 8000000000, {{5000000000, 5000000001}}},
    {"bytes=5000000000-"_kjc,           8000000000, {{5000000000, 7999999999}}},
    {"bytes=-5000000000"_kjc,           8000000000, {{3000000000, 7999999999}}},
    // Check a start position past the content is rejected rather than wrapping into range
    {"bytes=4294967298-"_kjc,                    8},

    // ===== Suffix =====
    // Check valid ranges accepted
    {"bytes=-2"_kjc,                  8, {{6,7}}},
    {"bytes=-6"_kjc,                  7, {{1,6}}},
    // Check start after content truncated and entire response response
    {"bytes=-7"_kjc,                  7, HttpEverythingRange {}},
    {"bytes=-10"_kjc,                 5, HttpEverythingRange {}},
    // Check the top of the uint64 range parses without overflow, and values past uint64 max are
    // rejected rather than wrapping. A suffix length >= content resolves to the whole resource, so
    // each value that parses yields everything while a rejected one falls through to unsatisfiable.
    {"bytes=-18446744073709551615"_kjc, 4, HttpEverythingRange {}},  // 2^64 - 1
    {"bytes=-18446744073709551614"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551613"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551612"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551611"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551610"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551609"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551608"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551607"_kjc, 4, HttpEverythingRange {}},
    {"bytes=-18446744073709551606"_kjc, 4, HttpEverythingRange {}},
    // 2^64 and beyond must be rejected, not wrapped down into a satisfiable length
    {"bytes=-18446744073709551616"_kjc, 4},
    {"bytes=-18446744073709551617"_kjc, 4},
    {"bytes=-18446744073709551620"_kjc, 4},
    {"bytes=-99999999999999999999"_kjc, 4},
    // Check if any range returns entire response, other ranges ignored
    {"bytes=0-1,-5,2-3"_kjc,          5, HttpEverythingRange {}},
    // Check unsatisfiable empty range ignored
    {"bytes=-0"_kjc,                  2},
    {"bytes=0-1,-0,2-3"_kjc,          4, {{0,1},{2,3}}},

    // ===== Invalid =====
    // Check range with no start or end rejected
    {"bytes=-"_kjc,                   2},
    // Check range with no dash rejected
    {"bytes=0"_kjc,                   2},
    // Check empty range rejected
    {"bytes=0-1,"_kjc,                2},
    // Check no ranges rejected
    {"bytes="_kjc,                    2},
    {"bytes"_kjc,                     2},
  };

  for (auto& testCase : RANGE_TEST_CASES) {
    auto ranges = tryParseHttpRangeHeader(testCase.value, testCase.contentLength);
    KJ_SWITCH_ONEOF(testCase.expected) {
      KJ_CASE_ONEOF(expectedArray, InitializeableArray<HttpByteRange>) {
        KJ_SWITCH_ONEOF(ranges) {
          KJ_CASE_ONEOF(array, kj::Array<HttpByteRange>) {
            KJ_ASSERT(array == expectedArray);
          }
          KJ_CASE_ONEOF_DEFAULT {
            KJ_FAIL_ASSERT("Expected ", testCase.value, testCase.contentLength, "to return ranges");
          }
        }
      }
      KJ_CASE_ONEOF(_, HttpEverythingRange) {
        KJ_SWITCH_ONEOF(ranges) {
          KJ_CASE_ONEOF(_, HttpEverythingRange) {}
          KJ_CASE_ONEOF_DEFAULT {
            KJ_FAIL_ASSERT("Expected ", testCase.value, testCase.contentLength, "to return everything");
          }
        }
      }
      KJ_CASE_ONEOF(_, HttpUnsatisfiableRange) {
        KJ_SWITCH_ONEOF(ranges) {
          KJ_CASE_ONEOF(_, HttpUnsatisfiableRange) {}
          KJ_CASE_ONEOF_DEFAULT {
            KJ_FAIL_ASSERT("Expected ", testCase.value, testCase.contentLength, "to be unsatisfiable");
          }
        }
      }
    }
  }
}

class EagerHupIoStream final: public kj::AsyncIoStream {
  // Wraps an AsyncIoStream and resolves whenWriteDisconnected() as soon as the server calls
  // shutdownWrite() (simulating Linux raising EPOLLHUP on a socket whose peer has already
  // half-closed), or when explicitly triggered via triggerWriteDisconnect().
public:
  EagerHupIoStream(kj::Own<kj::AsyncIoStream> inner, bool& shutdownWriteCalled)
      : inner(kj::mv(inner)), shutdownWriteCalled(shutdownWriteCalled) {
    auto paf = kj::newPromiseAndFulfiller<void>();
    disconnectPromise = paf.promise.fork();
    disconnectFulfiller = kj::mv(paf.fulfiller);
  }

  void triggerWriteDisconnect() {
    disconnectFulfiller->fulfill();
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner->tryRead(buffer, minBytes, maxBytes);
  }
  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    return inner->write(buffer);
  }
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    return inner->write(pieces);
  }
  kj::Promise<void> whenWriteDisconnected() override {
    return disconnectPromise.addBranch().exclusiveJoin(inner->whenWriteDisconnected());
  }
  void shutdownWrite() override {
    shutdownWriteCalled = true;
    inner->shutdownWrite();
    disconnectFulfiller->fulfill();
  }

private:
  kj::Own<kj::AsyncIoStream> inner;
  kj::ForkedPromise<void> disconnectPromise = nullptr;
  kj::Own<kj::PromiseFulfiller<void>> disconnectFulfiller;
  bool& shutdownWriteCalled;
};

class PumpingWebSocketService final: public kj::HttpService {
public:
  PumpingWebSocketService(kj::HttpClient& upstream, bool& completedNormally)
      : upstream(upstream), completedNormally(completedNormally) {}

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

    // Yield after optimizedPumpTo() has called shutdownWrite() on the upgraded stream.
    // On Linux, EPOLLHUP fires when both halves are shut down; HttpServer must not cancel us here.
    co_await kj::yield();
    completedNormally = true;
  }

private:
  kj::HttpClient& upstream;
  bool& completedNormally;
};

KJ_TEST("HttpServer WebSocket shutdownWrite does not cancel handler on EPOLLHUP") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  kj::HttpHeaderTable headerTable;
  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;

  auto originDonePaf = kj::newPromiseAndFulfiller<void>();
  class OriginService final: public kj::HttpService {
  public:
    OriginService(const kj::HttpHeaderTable& table, kj::Promise<void> donePromise)
        : table(table), donePromise(kj::mv(donePromise)) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&,
                              kj::AsyncInputStream&, Response& response) override {
      auto ws = response.acceptWebSocket(kj::HttpHeaders(table));
      auto msg = co_await ws->receive();
      KJ_ASSERT(msg.is<kj::WebSocket::Close>());
      co_await ws->close(1000, "bye"_kj);
      ws->disconnect();
      // Drain until client EOF so TwoWayPipe's lazy BlockedPumpFrom observes clientWs->disconnect().
      co_await ws->receive().ignoreResult().catch_([](kj::Exception&&) {});
      co_await donePromise;
    }
  private:
    const kj::HttpHeaderTable& table;
    kj::Promise<void> donePromise;
  };

  OriginService originService(headerTable, kj::mv(originDonePaf.promise));
  kj::HttpServer originServer(timer, headerTable, originService);
  auto originPipe = kj::newTwoWayPipe();
  auto originListen = originServer.listenHttp(kj::mv(originPipe.ends[0]));
  auto originClient = kj::newHttpClient(headerTable, *originPipe.ends[1], clientSettings);

  bool completedNormally = false;
  bool shutdownWriteCalled = false;
  PumpingWebSocketService proxyService(*originClient, completedNormally);
  kj::HttpServer frontServer(timer, headerTable, proxyService);
  auto frontPipe = kj::newTwoWayPipe();
  auto hupStream = kj::heap<EagerHupIoStream>(kj::mv(frontPipe.ends[0]), shutdownWriteCalled);
  auto frontListen = frontServer.listenHttp(kj::mv(hupStream));
  auto frontClient = kj::newHttpClient(headerTable, *frontPipe.ends[1], clientSettings);

  auto resp = frontClient->openWebSocket("/ws", kj::HttpHeaders(headerTable)).wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  clientWs->close(1000, "done"_kj).wait(waitScope);
  auto reply = clientWs->receive().wait(waitScope);
  KJ_ASSERT(reply.is<kj::WebSocket::Close>());
  KJ_EXPECT(reply.get<kj::WebSocket::Close>().code == 1000);

  clientWs->disconnect();
  frontListen.wait(waitScope);
  clientWs = nullptr;
  frontClient = nullptr;
  originDonePaf.fulfiller->fulfill();
  originClient = nullptr;
  originListen.wait(waitScope);
  KJ_EXPECT(shutdownWriteCalled);
  KJ_EXPECT(completedNormally);
}

KJ_TEST("HttpServer WebSocket cancels handler on write disconnect before server shutdownWrite") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  kj::TimerImpl timer(kj::origin<kj::TimePoint>());
  kj::HttpHeaderTable headerTable;
  FakeEntropySource entropySource;
  HttpClientSettings clientSettings;
  clientSettings.entropySource = entropySource;

  bool canceled = false;
  bool shutdownWriteCalled = false;
  class WaitingService final: public kj::HttpService {
  public:
    WaitingService(const kj::HttpHeaderTable& table, bool& canceled)
        : table(table), canceled(canceled) {}
    kj::Promise<void> request(kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&,
                              kj::AsyncInputStream&, Response& response) override {
      auto ws = response.acceptWebSocket(kj::HttpHeaders(table));
      KJ_DEFER(canceled = true);
      co_await kj::Promise<void>(kj::NEVER_DONE);
    }
  private:
    const kj::HttpHeaderTable& table;
    bool& canceled;
  };

  WaitingService service(headerTable, canceled);
  kj::HttpServer server(timer, headerTable, service);
  auto pipe = kj::newTwoWayPipe();
  auto hupStream = kj::heap<EagerHupIoStream>(kj::mv(pipe.ends[0]), shutdownWriteCalled);
  auto& hupRef = *hupStream;
  auto listen = server.listenHttp(kj::mv(hupStream));
  auto client = kj::newHttpClient(headerTable, *pipe.ends[1], clientSettings);

  auto resp = client->openWebSocket("/ws", kj::HttpHeaders(headerTable)).wait(waitScope);
  KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
  auto clientWs = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());

  KJ_EXPECT(!canceled);
  hupRef.triggerWriteDisconnect();
  listen.wait(waitScope);
  KJ_EXPECT(!shutdownWriteCalled);
  KJ_EXPECT(canceled);
}

class DelegatingWebSocketWrapper final: public WebSocket {
  // Matches forwarding wrappers (e.g. DelayedCloseWebSocket, metrics/abortable wrappers) whose
  // `tryPumpFrom()` bounces back to `other.pumpTo(*inner)`.
public:
  explicit DelegatingWebSocketWrapper(kj::Own<WebSocket> inner) : inner(kj::mv(inner)) {}

  kj::Promise<void> send(kj::ArrayPtr<const byte> message) override { return inner->send(message); }
  kj::Promise<void> send(kj::ArrayPtr<const char> message) override { return inner->send(message); }
  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    return inner->close(code, reason);
  }
  void disconnect() override { inner->disconnect(); }
  void abort() override { inner->abort(); }
  kj::Promise<void> whenAborted() override { return inner->whenAborted(); }
  kj::Promise<Message> receive(size_t maxSize) override { return inner->receive(maxSize); }
  kj::Promise<void> pumpTo(WebSocket& other) override { return inner->pumpTo(other); }
  kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
    return other.pumpTo(*inner);
  }
  uint64_t sentByteCount() override { return inner->sentByteCount(); }
  uint64_t receivedByteCount() override { return inner->receivedByteCount(); }
  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    return inner->getPreferredExtensions(ctx);
  }

private:
  kj::Own<WebSocket> inner;
};

#if KJ_HAS_ZLIB
KJ_TEST("WebSocketSettings maxFallbackPumpMessageSize applies through delegating wrappers") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  FakeEntropySource entropy;

  // Mismatched compression forces message-level fallback pumping in both directions; a 2-layer
  // delegating wrapper chain must still enforce the configured 64 KiB budget instead of 32 MiB.
  constexpr size_t LIMIT = 64 * 1024;
  auto okPayload = kj::heapArray<byte>(LIMIT / 2);
  okPayload.asPtr().fill(byte(0x21));
  auto bigPayload = kj::heapArray<byte>(LIMIT * 2);
  bigPayload.asPtr().fill(byte(0x42));

  // Part 1: Budget enforced in both directions through 2-layer delegating wrapper chain.
  for (bool clientToServer: {true, false}) {
    KJ_CONTEXT(clientToServer);
    auto leftPipe = kj::newTwoWayPipe();
    auto rightPipe = kj::newTwoWayPipe();

    auto leftClient = kj::newWebSocket(kj::mv(leftPipe.ends[0]), entropy, CompressionParameters{});
    auto leftServerRaw = kj::newWebSocket(kj::mv(leftPipe.ends[1]), kj::none, CompressionParameters{});
    auto leftServer = kj::heap<DelegatingWebSocketWrapper>(
        kj::heap<DelegatingWebSocketWrapper>(kj::mv(leftServerRaw)));

    auto rightClient = kj::newWebSocket(kj::mv(rightPipe.ends[0]), WebSocketSettings {
      .maskEntropySource = entropy,
      .maxFallbackPumpMessageSize = LIMIT,
    });
    auto rightServer = kj::newWebSocket(kj::mv(rightPipe.ends[1]), kj::none);

    auto up = leftServer->pumpTo(*rightClient).eagerlyEvaluate(nullptr);
    auto down = rightClient->pumpTo(*leftServer).eagerlyEvaluate(nullptr);

    if (clientToServer) {
      auto sendOk = leftClient->send(okPayload).eagerlyEvaluate(nullptr);
      auto recvOk = rightServer->receive(LIMIT * 4).wait(waitScope);
      sendOk.wait(waitScope);
      KJ_ASSERT(recvOk.is<kj::Array<byte>>());
      KJ_EXPECT(recvOk.get<kj::Array<byte>>().size() == okPayload.size());

      auto closeTask = leftClient->receive();
      auto sendBig = leftClient->send(bigPayload).eagerlyEvaluate(nullptr);
      auto closeMsg = closeTask.wait(waitScope);
      KJ_ASSERT(closeMsg.is<WebSocket::Close>());
      KJ_EXPECT(closeMsg.get<WebSocket::Close>().code == 1009);
      sendBig.catch_([](kj::Exception&&) {}).wait(waitScope);
      KJ_EXPECT_THROW(DISCONNECTED, rightServer->receive(LIMIT * 4).wait(waitScope));
    } else {
      auto sendOk = rightServer->send(okPayload).eagerlyEvaluate(nullptr);
      auto recvOk = leftClient->receive(LIMIT * 4).wait(waitScope);
      sendOk.wait(waitScope);
      KJ_ASSERT(recvOk.is<kj::Array<byte>>());
      KJ_EXPECT(recvOk.get<kj::Array<byte>>().size() == okPayload.size());

      auto closeTask = rightServer->receive();
      auto sendBig = rightServer->send(bigPayload).eagerlyEvaluate(nullptr);
      auto closeMsg = closeTask.wait(waitScope);
      KJ_ASSERT(closeMsg.is<WebSocket::Close>());
      KJ_EXPECT(closeMsg.get<WebSocket::Close>().code == 1009);
      KJ_EXPECT_THROW(DISCONNECTED, leftClient->receive(LIMIT * 4).wait(waitScope));
      // rightClient rejected bigPayload on header inspection without draining its 128 KiB body.
      sendBig = nullptr;
    }

    leftClient->abort();
    rightServer->abort();
    up.catch_([](kj::Exception&&) {}).wait(waitScope);
    down.catch_([](kj::Exception&&) {}).wait(waitScope);
  }

  // Part 2: Matched compression still takes raw byte-stream optimization through the wrapper chain
  // and passes messages larger than `maxFallbackPumpMessageSize`.
  {
    auto leftPipe = kj::newTwoWayPipe();
    auto rightPipe = kj::newTwoWayPipe();

    auto leftClient = kj::newWebSocket(kj::mv(leftPipe.ends[0]), entropy, CompressionParameters{});
    auto leftServerRaw = kj::newWebSocket(kj::mv(leftPipe.ends[1]), kj::none, CompressionParameters{});
    auto leftServer = kj::heap<DelegatingWebSocketWrapper>(
        kj::heap<DelegatingWebSocketWrapper>(kj::mv(leftServerRaw)));

    auto rightClient = kj::newWebSocket(kj::mv(rightPipe.ends[0]), WebSocketSettings {
      .maskEntropySource = entropy,
      .compressionConfig = CompressionParameters{},
      .maxFallbackPumpMessageSize = LIMIT,
    });
    auto rightServer = kj::newWebSocket(kj::mv(rightPipe.ends[1]), kj::none, CompressionParameters{});

    auto up = leftServer->pumpTo(*rightClient).eagerlyEvaluate(nullptr);
    auto down = rightClient->pumpTo(*leftServer).eagerlyEvaluate(nullptr);

    // Both directions exceed LIMIT (128 KiB > 64 KiB) without triggering Close(1009).
    {
      auto sendUp = leftClient->send(bigPayload).eagerlyEvaluate(nullptr);
      auto recvUp = rightServer->receive(LIMIT * 4).wait(waitScope);
      sendUp.wait(waitScope);
      KJ_ASSERT(recvUp.is<kj::Array<byte>>());
      KJ_EXPECT(recvUp.get<kj::Array<byte>>().size() == bigPayload.size());

      auto sendDown = rightServer->send(bigPayload).eagerlyEvaluate(nullptr);
      auto recvDown = leftClient->receive(LIMIT * 4).wait(waitScope);
      sendDown.wait(waitScope);
      KJ_ASSERT(recvDown.is<kj::Array<byte>>());
      KJ_EXPECT(recvDown.get<kj::Array<byte>>().size() == bigPayload.size());
    }

    leftClient->disconnect();
    rightServer->disconnect();
    up.wait(waitScope);
    down.wait(waitScope);
  }
}
#endif  // KJ_HAS_ZLIB

KJ_TEST("combineFallbackWebSocketMessageSize distinguishes explicit limits from unset") {
  constexpr size_t DEFAULT_CAP = WebSocket::SUGGESTED_MAX_MESSAGE_SIZE;  // 32 MiB
  constexpr size_t LARGE_CAP = 64 * 1024 * 1024;
  constexpr size_t SMALL_CAP = 64 * 1024;

  // Explicit 32 MiB vs explicit 64 MiB: smaller explicit cap wins in both argument orders.
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(DEFAULT_CAP, LARGE_CAP) == DEFAULT_CAP);
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(LARGE_CAP, DEFAULT_CAP) == DEFAULT_CAP);

  // Unset vs explicit 64 MiB: explicit budget wins in both argument orders.
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(kj::none, LARGE_CAP) == LARGE_CAP);
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(LARGE_CAP, kj::none) == LARGE_CAP);

  // Explicit smaller cap vs explicit larger cap, and both unset.
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(SMALL_CAP, DEFAULT_CAP) == SMALL_CAP);
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(DEFAULT_CAP, SMALL_CAP) == SMALL_CAP);
  KJ_EXPECT(_::combineFallbackWebSocketMessageSize(kj::none, kj::none) == kj::none);

  // Integration with small payloads: an explicit smaller budget beats a peer's larger explicit
  // budget, whereas an ordinary newWebSocket() (unset) yields to the peer's explicit budget.
  // Two server-side sockets cannot raw-pump (same masking role), exercising fallback without zlib.
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  FakeEntropySource entropy;

  auto payload = kj::heapArray<byte>(32 * 1024);
  payload.asPtr().fill(byte(0x55));

  // Case 1: explicit 16 KiB on one side vs explicit 64 KiB on the other -> 16 KiB wins.
  for (bool smallOnSource: {true, false}) {
    KJ_CONTEXT(smallOnSource);
    auto leftPipe = kj::newTwoWayPipe();
    auto rightPipe = kj::newTwoWayPipe();
    auto leftClient = kj::newWebSocket(kj::mv(leftPipe.ends[0]), entropy);
    auto leftServer = kj::newWebSocket(kj::mv(leftPipe.ends[1]), WebSocketSettings {
      .maxFallbackPumpMessageSize = size_t(smallOnSource ? 16 * 1024 : 64 * 1024),
    });
    auto rightServer = kj::newWebSocket(kj::mv(rightPipe.ends[0]), WebSocketSettings {
      .maxFallbackPumpMessageSize = size_t(smallOnSource ? 64 * 1024 : 16 * 1024),
    });
    auto rightClient = kj::newWebSocket(kj::mv(rightPipe.ends[1]), entropy);

    auto pump = leftServer->pumpTo(*rightServer).eagerlyEvaluate(nullptr);
    auto sendTask = leftClient->send(payload).eagerlyEvaluate(nullptr);
    auto closeMsg = leftClient->receive().wait(waitScope);
    KJ_ASSERT(closeMsg.is<WebSocket::Close>());
    KJ_EXPECT(closeMsg.get<WebSocket::Close>().code == 1009);
    KJ_EXPECT_THROW(FAILED, pump.wait(waitScope));
    kj::runCatchingExceptions([&]() { sendTask.wait(waitScope); });
  }

  // Case 2: ordinary newWebSocket() leaves budget unset, so a peer's explicit cap takes effect;
  // raw fast path (compatible roles & compression) ignores the fallback budget completely.
  {
    auto leftPipe = kj::newTwoWayPipe();
    auto rightPipe = kj::newTwoWayPipe();
    auto leftClient = kj::newWebSocket(kj::mv(leftPipe.ends[0]), entropy);
    auto leftServer = kj::newWebSocket(kj::mv(leftPipe.ends[1]), kj::none);  // unset
    auto rightClient = kj::newWebSocket(kj::mv(rightPipe.ends[0]), WebSocketSettings {
      .maskEntropySource = entropy,
      .maxFallbackPumpMessageSize = size_t(16 * 1024),  // ignored on raw fast path
    });
    auto rightServer = kj::newWebSocket(kj::mv(rightPipe.ends[1]), kj::none);

    auto up = leftServer->pumpTo(*rightClient).eagerlyEvaluate(nullptr);
    auto sendTask = leftClient->send(payload).eagerlyEvaluate(nullptr);
    auto msg = rightServer->receive(64 * 1024).wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::Array<byte>>());
    KJ_EXPECT(msg.get<kj::Array<byte>>().size() == payload.size());
    leftClient->disconnect();
    up.wait(waitScope);
  }
}

KJ_TEST("kj::_::newWebSocketWithIncomingPumpComplete completes WebSocketPipe pump cleanly without EOF") {
  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  FakeEntropySource entropy;

  // Part 1: Signaling completion resolves both outer (caller -> pipe) and inner (pipe -> dest)
  // pumps cleanly without client EOF, while delivering prior frames.
  {
    auto clientPipe = kj::newTwoWayPipe();
    auto destPipe = kj::newTwoWayPipe();
    auto wsPipe = kj::newWebSocketPipe();

    auto clientWs = kj::newWebSocket(kj::mv(clientPipe.ends[0]), entropy);
    auto outerServerWs = kj::newWebSocket(kj::mv(clientPipe.ends[1]), kj::none);

    bool attached = false;
    auto completePaf = kj::newPromiseAndFulfiller<void>();
    auto destClientWs = kj::_::newWebSocketWithIncomingPumpComplete(
        kj::mv(destPipe.ends[0]),
        WebSocketSettings { .maskEntropySource = entropy },
        [&attached, p = kj::mv(completePaf.promise)]() mutable {
      attached = true;
      return kj::mv(p);
    });
    auto destServerWs = kj::newWebSocket(kj::mv(destPipe.ends[1]), kj::none);

    auto innerUp = wsPipe.ends[1]->pumpTo(*destClientWs).eagerlyEvaluate(nullptr);
    auto outerUp = outerServerWs->pumpTo(*wsPipe.ends[0]).eagerlyEvaluate(nullptr);
    KJ_EXPECT(attached);

    auto sendTask = clientWs->send("hello"_kj).eagerlyEvaluate(nullptr);
    auto msg = destServerWs->receive().wait(waitScope);
    sendTask.wait(waitScope);
    KJ_ASSERT(msg.is<kj::String>());
    KJ_EXPECT(msg.get<kj::String>() == "hello");

    // Client holds its write half open; fulfilling completion resolves both pumps cleanly.
    completePaf.fulfiller->fulfill();
    innerUp.wait(waitScope);
    outerUp.wait(waitScope);
    KJ_EXPECT_THROW(DISCONNECTED, destServerWs->receive().wait(waitScope));
  }

  // Part 2: Pending buffered recvData write completes before completion can settle the pump.
  {
    auto clientPipe = kj::newTwoWayPipe();
    auto destPipe = kj::newTwoWayPipe();

    auto outerServerWs = kj::newWebSocket(kj::mv(clientPipe.ends[1]), kj::none);

    // Coalesce two masked client text frames ("ok" and "hi", mask = 0) into a single write so
    // outerServerWs->receive() reads both into its recvBuffer and leaves "hi" in recvData.
    static constexpr byte twoFrames[] = {
      0x81, 0x82, 0x00, 0x00, 0x00, 0x00, 'o', 'k',
      0x81, 0x82, 0x00, 0x00, 0x00, 0x00, 'h', 'i',
    };
    auto writeBoth = clientPipe.ends[0]->write(kj::arrayPtr(twoFrames, sizeof(twoFrames)))
        .eagerlyEvaluate(nullptr);
    auto m1 = outerServerWs->receive().wait(waitScope);
    writeBoth.wait(waitScope);
    KJ_ASSERT(m1.is<kj::String>());
    KJ_EXPECT(m1.get<kj::String>() == "ok");

    auto completePaf = kj::newPromiseAndFulfiller<void>();
    auto destClientWs = kj::_::newWebSocketWithIncomingPumpComplete(
        kj::mv(destPipe.ends[0]),
        WebSocketSettings { .maskEntropySource = entropy },
        [p = kj::mv(completePaf.promise)]() mutable { return kj::mv(p); });
    auto destServerWs = kj::newWebSocket(kj::mv(destPipe.ends[1]), kj::none);

    auto up = outerServerWs->pumpTo(*destClientWs).eagerlyEvaluate(nullptr);
    // Signal completion BEFORE destServerWs reads the buffered second frame.
    completePaf.fulfiller->fulfill();
    waitScope.poll();

    // The buffered frame must still be delivered to destServerWs before `up` completes.
    auto m2 = destServerWs->receive().wait(waitScope);
    KJ_ASSERT(m2.is<kj::String>());
    KJ_EXPECT(m2.get<kj::String>() == "hi");
    up.wait(waitScope);
  }

  // Part 3: A real abort on the destination propagates DISCONNECTED rather than fulfilling.
  {
    auto clientPipe = kj::newTwoWayPipe();
    auto destPipe = kj::newTwoWayPipe();
    auto wsPipe = kj::newWebSocketPipe();

    auto clientWs = kj::newWebSocket(kj::mv(clientPipe.ends[0]), entropy);
    auto outerServerWs = kj::newWebSocket(kj::mv(clientPipe.ends[1]), kj::none);

    auto completePaf = kj::newPromiseAndFulfiller<void>();
    auto destClientWs = kj::_::newWebSocketWithIncomingPumpComplete(
        kj::mv(destPipe.ends[0]),
        WebSocketSettings { .maskEntropySource = entropy },
        [p = kj::mv(completePaf.promise)]() mutable { return kj::mv(p); });
    auto destServerWs = kj::newWebSocket(kj::mv(destPipe.ends[1]), kj::none);

    auto innerUp = wsPipe.ends[1]->pumpTo(*destClientWs).eagerlyEvaluate(nullptr);
    auto outerUp = outerServerWs->pumpTo(*wsPipe.ends[0]).eagerlyEvaluate(nullptr);

    destServerWs->abort();
    KJ_EXPECT_THROW(DISCONNECTED, outerUp.wait(waitScope));
    KJ_EXPECT_THROW(DISCONNECTED, innerUp.wait(waitScope));
  }
}

class ControlledWebSocketStream final: public AsyncIoStream {
  // Wraps an AsyncIoStream so tests can hold writes behind a gate, trigger whenWriteDisconnected()
  // on demand, and observe shutdownWrite() / abortRead() / abortWrite() calls directly.
public:
  struct Control {
    kj::Maybe<kj::ForkedPromise<void>> writeGate;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> disconnect;
    bool shutdownWriteCalled = false;
    bool abortReadCalled = false;
    bool abortWriteCalled = false;
  };

  ControlledWebSocketStream(kj::Own<AsyncIoStream> inner, Control& control)
      : inner(kj::mv(inner)), control(control) {
    auto paf = kj::newPromiseAndFulfiller<void>();
    control.disconnect = kj::mv(paf.fulfiller);
    disconnected = paf.promise.fork();
  }

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner->tryRead(buffer, minBytes, maxBytes);
  }
  kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
    KJ_IF_SOME(g, control.writeGate) {
      return g.addBranch().then([this, buffer]() { return inner->write(buffer); });
    }
    return inner->write(buffer);
  }
  kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    KJ_IF_SOME(g, control.writeGate) {
      return g.addBranch().then([this, pieces]() { return inner->write(pieces); });
    }
    return inner->write(pieces);
  }
  kj::Promise<void> whenWriteDisconnected() override {
    return KJ_ASSERT_NONNULL(disconnected).addBranch();
  }
  void shutdownWrite() override {
    control.shutdownWriteCalled = true;
    inner->shutdownWrite();
  }
  void abortRead() override {
    control.abortReadCalled = true;
    inner->abortRead();
  }
  void abortWrite(kj::Exception&& e) override {
    control.abortWriteCalled = true;
    inner->abortWrite(kj::mv(e));
  }

private:
  kj::Own<AsyncIoStream> inner;
  Control& control;
  kj::Maybe<kj::ForkedPromise<void>> disconnected;
};

KJ_TEST("WebSocket optimizedPumpTo preserves active reverse raw pump on destination disconnect") {
  // Part 1: Active reverse raw pump holds a Close frame in flight when the forward destination
  // reports write-disconnect. The source must abortRead() without shutting down its write half,
  // deliver Close cleanly once writes unblock, and shut down the write half once the reverse pump
  // sees EOF.
  {
    KJ_HTTP_TEST_SETUP_IO;
    FakeEntropySource entropy;

    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    ControlledWebSocketStream::Control front, back;
    auto gate = kj::newPromiseAndFulfiller<void>();

    auto clientWs = newWebSocket(kj::mv(frontPipe.ends[0]), entropy);
    auto proxyFront = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(frontPipe.ends[1]), front), kj::none);
    auto proxyBack = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(backPipe.ends[0]), back), entropy);
    auto originWs = newWebSocket(kj::mv(backPipe.ends[1]), kj::none);

    kj::Maybe<kj::Exception> upError;
    auto upPump = proxyFront->pumpTo(*proxyBack)
        .catch_([&](kj::Exception&& e) { upError = kj::mv(e); }).eagerlyEvaluate(nullptr);
    auto downPump = proxyBack->pumpTo(*proxyFront).eagerlyEvaluate(nullptr);

    auto clientClose = clientWs->close(1000, "bye"_kj);
    auto originMsg = originWs->receive().wait(waitScope);
    KJ_ASSERT(originMsg.is<WebSocket::Close>());
    clientClose.wait(waitScope);

    // Hold the origin's Close frame on its way back to the client.
    front.writeGate = gate.promise.fork();
    auto originClose = originWs->close(1000, "bye"_kj).eagerlyEvaluate(nullptr);
    waitScope.poll();

    // Forward destination reports write-disconnect while the reverse Close is still in flight.
    KJ_ASSERT_NONNULL(back.disconnect)->fulfill();
    upPump.wait(waitScope);
    KJ_EXPECT(upError != kj::none);
    KJ_EXPECT(front.abortReadCalled);
    KJ_EXPECT(!front.shutdownWriteCalled);
    KJ_EXPECT(!front.abortWriteCalled);

    // Release the held write: the client receives Close(1000, "bye").
    gate.fulfiller->fulfill();
    originClose.wait(waitScope);
    auto clientReply = clientWs->receive().wait(waitScope);
    KJ_ASSERT(clientReply.is<WebSocket::Close>());
    KJ_EXPECT(clientReply.get<WebSocket::Close>().code == 1000);
    KJ_EXPECT(clientReply.get<WebSocket::Close>().reason == "bye");

    // Once the origin closes its write half (EOF), the reverse pump finishes and shuts down the
    // proxy's write half toward the client.
    originWs->disconnect();
    downPump.wait(waitScope);
    KJ_EXPECT(front.shutdownWriteCalled);
  }

  // Part 2 (control): An ordinary pending send() on the pump source does NOT suppress abort().
  {
    KJ_HTTP_TEST_SETUP_IO;
    FakeEntropySource entropy;

    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    ControlledWebSocketStream::Control front, back;
    auto gate = kj::newPromiseAndFulfiller<void>();

    auto clientWs = newWebSocket(kj::mv(frontPipe.ends[0]), entropy);
    auto proxyFront = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(frontPipe.ends[1]), front), kj::none);
    auto proxyBack = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(backPipe.ends[0]), back), entropy);
    auto originWs = newWebSocket(kj::mv(backPipe.ends[1]), kj::none);

    auto upPump = proxyFront->pumpTo(*proxyBack)
        .catch_([](kj::Exception&&) {}).eagerlyEvaluate(nullptr);
    front.writeGate = gate.promise.fork();
    auto pendingSend = proxyFront->send("pending"_kj)
        .catch_([](kj::Exception&&) {}).eagerlyEvaluate(nullptr);
    waitScope.poll();

    KJ_ASSERT_NONNULL(back.disconnect)->fulfill();
    upPump.wait(waitScope);
    KJ_EXPECT(front.abortReadCalled);
    KJ_EXPECT(front.shutdownWriteCalled);

    gate.fulfiller->fulfill();
    pendingSend.wait(waitScope);
  }

  // Part 3 (control): Once a reverse raw pump has been canceled, destination disconnect still
  // aborts the source's write half rather than leaving it open.
  {
    KJ_HTTP_TEST_SETUP_IO;
    FakeEntropySource entropy;

    auto frontPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    auto backPipe = KJ_HTTP_TEST_CREATE_2PIPE;
    ControlledWebSocketStream::Control front, back;

    auto clientWs = newWebSocket(kj::mv(frontPipe.ends[0]), entropy);
    auto proxyFront = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(frontPipe.ends[1]), front), kj::none);
    auto proxyBack = newWebSocket(
        kj::heap<ControlledWebSocketStream>(kj::mv(backPipe.ends[0]), back), entropy);
    auto originWs = newWebSocket(kj::mv(backPipe.ends[1]), kj::none);

    auto upPump = proxyFront->pumpTo(*proxyBack)
        .catch_([](kj::Exception&&) {}).eagerlyEvaluate(nullptr);
    kj::Maybe<kj::Promise<void>> downPump = proxyBack->pumpTo(*proxyFront)
        .catch_([](kj::Exception&&) {}).eagerlyEvaluate(nullptr);
    waitScope.poll();

    // Cancel the reverse raw pump before the forward destination disconnects.
    downPump = kj::none;
    waitScope.poll();

    KJ_ASSERT_NONNULL(back.disconnect)->fulfill();
    upPump.wait(waitScope);
    KJ_EXPECT(front.abortReadCalled);
    KJ_EXPECT(front.shutdownWriteCalled);
  }
}

KJ_TEST("WebSocket abort and pump failure signal abortWrite on underlying stream") {
  class AbortTrackingStream final: public kj::AsyncIoStream {
  public:
    AbortTrackingStream(kj::Own<kj::AsyncIoStream> inner, bool& sawAbortWrite, bool failRead = false)
        : inner(kj::mv(inner)), sawAbortWrite(sawAbortWrite), failRead(failRead) {}

    kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      if (failRead) {
        return KJ_EXCEPTION(DISCONNECTED, "injected read failure");
      }
      return inner->tryRead(buffer, minBytes, maxBytes);
    }
    kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
      if (failRead) {
        return KJ_EXCEPTION(DISCONNECTED, "injected pump failure");
      }
      return inner->pumpTo(output, amount);
    }
    kj::Promise<void> write(kj::ArrayPtr<const byte> buffer) override {
      return inner->write(buffer);
    }
    kj::Promise<void> write(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
      return inner->write(pieces);
    }
    kj::Promise<void> whenWriteDisconnected() override { return inner->whenWriteDisconnected(); }
    void shutdownWrite() override { inner->shutdownWrite(); }
    void abortWrite(kj::Exception&& exception) override {
      sawAbortWrite = true;
      inner->abortWrite(kj::mv(exception));
    }
    void abortRead() override { inner->abortRead(); }

  private:
    kj::Own<kj::AsyncIoStream> inner;
    bool& sawAbortWrite;
    bool failRead;
  };

  kj::EventLoop eventLoop;
  kj::WaitScope waitScope(eventLoop);
  FakeEntropySource entropy;

  // 1) WebSocketImpl::abort() calls stream->abortWrite() before shutdownWrite().
  {
    auto pipe = kj::newTwoWayPipe();
    bool sawAbortWrite = false;
    auto ws = kj::newWebSocket(
        kj::heap<AbortTrackingStream>(kj::mv(pipe.ends[0]), sawAbortWrite), entropy);
    ws->abort();
    KJ_EXPECT(sawAbortWrite);
  }

  // 2) optimizedPumpTo() error handler calls other.stream->abortWrite() before shutdownWrite().
  {
    auto leftPipe = kj::newTwoWayPipe();
    auto rightPipe = kj::newTwoWayPipe();
    bool srcAbort = false;
    bool dstAbort = false;
    auto srcWs = kj::newWebSocket(
        kj::heap<AbortTrackingStream>(kj::mv(leftPipe.ends[1]), srcAbort, /*failRead=*/true),
        kj::none);
    auto dstWs = kj::newWebSocket(
        kj::heap<AbortTrackingStream>(kj::mv(rightPipe.ends[0]), dstAbort), entropy);
    KJ_EXPECT_THROW(DISCONNECTED, srcWs->pumpTo(*dstWs).wait(waitScope));
    KJ_EXPECT(dstAbort);
  }

  // 3) HttpServer's WebSocketStreamWrapper forwards abortWrite() to the underlying stream.
  {
    kj::TimerImpl timer(kj::origin<kj::TimePoint>());
    kj::HttpHeaderTable table;
    bool sawAbortWrite = false;
    auto wsPaf = kj::newPromiseAndFulfiller<kj::Own<kj::WebSocket>>();
    auto donePaf = kj::newPromiseAndFulfiller<void>();

    class CapturingWsService final: public kj::HttpService {
    public:
      CapturingWsService(kj::HttpHeaderTable& table,
                         kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> wsFulfiller,
                         kj::Promise<void> donePromise)
          : table(table), wsFulfiller(kj::mv(wsFulfiller)), donePromise(kj::mv(donePromise)) {}
      kj::Promise<void> request(
          kj::HttpMethod, kj::StringPtr, const kj::HttpHeaders&, kj::AsyncInputStream&,
          Response& response) override {
        wsFulfiller->fulfill(response.acceptWebSocket(kj::HttpHeaders(table)));
        return kj::mv(donePromise);
      }
      kj::HttpHeaderTable& table;
      kj::Own<kj::PromiseFulfiller<kj::Own<kj::WebSocket>>> wsFulfiller;
      kj::Promise<void> donePromise;
    };

    CapturingWsService service(table, kj::mv(wsPaf.fulfiller), kj::mv(donePaf.promise));
    kj::HttpServer server(timer, table, service);
    auto pipe = kj::newTwoWayPipe();
    auto listenTask = server.listenHttp(
        kj::heap<AbortTrackingStream>(kj::mv(pipe.ends[1]), sawAbortWrite));

    kj::HttpClientSettings settings;
    settings.entropySource = entropy;
    auto client = kj::newHttpClient(table, *pipe.ends[0], settings);
    auto resp = client->openWebSocket("/abort", kj::HttpHeaders(table)).wait(waitScope);
    KJ_ASSERT(resp.webSocketOrBody.is<kj::Own<kj::WebSocket>>());
    auto ws = kj::mv(resp.webSocketOrBody.get<kj::Own<kj::WebSocket>>());
    auto serverWs = wsPaf.promise.wait(waitScope);

    serverWs->abort();
    KJ_EXPECT(sawAbortWrite);
    KJ_EXPECT_THROW(DISCONNECTED, ws->receive().wait(waitScope));
    serverWs = nullptr;
    donePaf.fulfiller->fulfill();
    ws = nullptr;
    client = nullptr;
    pipe.ends[0] = nullptr;
    listenTask.wait(waitScope);
  }
}

}  // namespace
}  // namespace kj
