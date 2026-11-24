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

#include "http.h"
#include "kj/exception.h"
#include "url.h"
#include <kj/debug.h>
#include <kj/hash.h>
#include <kj/parse/char.h>
#include <kj/string.h>
#include <stdlib.h>
#include <kj/encoding.h>
#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <queue>
#include <map>
#if KJ_HAS_ZLIB
#include <zlib.h>
#endif // KJ_HAS_ZLIB

namespace kj {

// =======================================================================================
// SHA-1 implementation from https://github.com/clibs/sha1
//
// The WebSocket standard depends on SHA-1. ARRRGGGHHHHH.
//
// Any old checksum would have served the purpose, or hell, even just returning the header
// verbatim. But NO, they decided to throw a whole complicated hash algorithm in there, AND
// THEY CHOSE A BROKEN ONE THAT WE OTHERWISE WOULDN'T NEED ANYMORE.
//
// TODO(cleanup): Move this to a shared hashing library. Maybe. Or maybe don't, because no one
//   should be using SHA-1 anymore.
//
// THIS USAGE IS NOT SECURITY SENSITIVE. IF YOU REPORT A SECURITY ISSUE BECAUSE YOU SAW SHA1 IN THE
// SOURCE CODE I WILL MAKE FUN OF YOU.

/*
SHA-1 in C
By Steve Reid <steve@edmweb.com>
100% Public Domain
Test Vectors (from FIPS PUB 180-1)
"abc"
  A9993E36 4706816A BA3E2571 7850C26C 9CD0D89D
"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
  84983E44 1C3BD26E BAAE4AA1 F95129E5 E54670F1
A million repetitions of "a"
  34AA973C D4C4DAA4 F61EEB2B DBAD2731 6534016F
*/

/* #define LITTLE_ENDIAN * This should be #define'd already, if true. */
/* #define SHA1HANDSOFF * Copies data before messing with it. */

#define SHA1HANDSOFF

typedef struct
{
    uint32_t state[5];
    uint32_t count[2];
    unsigned char buffer[64];
} SHA1_CTX;

#define rol(value, bits) (((value) << (bits)) | ((value) >> (32 - (bits))))

/* blk0() and blk() perform the initial expand. */
/* I got the idea of expanding during the round function from SSLeay */
#if BYTE_ORDER == LITTLE_ENDIAN
#define blk0(i) (block->l[i] = (rol(block->l[i],24)&0xFF00FF00) \
    |(rol(block->l[i],8)&0x00FF00FF))
#elif BYTE_ORDER == BIG_ENDIAN
#define blk0(i) block->l[i]
#else
#error "Endianness not defined!"
#endif
#define blk(i) (block->l[i&15] = rol(block->l[(i+13)&15]^block->l[(i+8)&15] \
    ^block->l[(i+2)&15]^block->l[i&15],1))

/* (R0+R1), R2, R3, R4 are the different operations used in SHA1 */
#define R0(v,w,x,y,z,i) z+=((w&(x^y))^y)+blk0(i)+0x5A827999+rol(v,5);w=rol(w,30);
#define R1(v,w,x,y,z,i) z+=((w&(x^y))^y)+blk(i)+0x5A827999+rol(v,5);w=rol(w,30);
#define R2(v,w,x,y,z,i) z+=(w^x^y)+blk(i)+0x6ED9EBA1+rol(v,5);w=rol(w,30);
#define R3(v,w,x,y,z,i) z+=(((w|x)&y)|(w&x))+blk(i)+0x8F1BBCDC+rol(v,5);w=rol(w,30);
#define R4(v,w,x,y,z,i) z+=(w^x^y)+blk(i)+0xCA62C1D6+rol(v,5);w=rol(w,30);


/* Hash a single 512-bit block. This is the core of the algorithm. */

void SHA1Transform(
    uint32_t state[5],
    const unsigned char buffer[64]
)
{
    uint32_t a, b, c, d, e;

    typedef union
    {
        unsigned char c[64];
        uint32_t l[16];
    } CHAR64LONG16;

#ifdef SHA1HANDSOFF
    CHAR64LONG16 block[1];      /* use array to appear as a pointer */

    memcpy(block, buffer, 64);
#else
    /* The following had better never be used because it causes the
     * pointer-to-const buffer to be cast into a pointer to non-const.
     * And the result is written through.  I threw a "const" in, hoping
     * this will cause a diagnostic.
     */
    CHAR64LONG16 *block = (const CHAR64LONG16 *) buffer;
#endif
    /* Copy context->state[] to working vars */
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    /* 4 rounds of 20 operations each. Loop unrolled. */
    R0(a, b, c, d, e, 0);
    R0(e, a, b, c, d, 1);
    R0(d, e, a, b, c, 2);
    R0(c, d, e, a, b, 3);
    R0(b, c, d, e, a, 4);
    R0(a, b, c, d, e, 5);
    R0(e, a, b, c, d, 6);
    R0(d, e, a, b, c, 7);
    R0(c, d, e, a, b, 8);
    R0(b, c, d, e, a, 9);
    R0(a, b, c, d, e, 10);
    R0(e, a, b, c, d, 11);
    R0(d, e, a, b, c, 12);
    R0(c, d, e, a, b, 13);
    R0(b, c, d, e, a, 14);
    R0(a, b, c, d, e, 15);
    R1(e, a, b, c, d, 16);
    R1(d, e, a, b, c, 17);
    R1(c, d, e, a, b, 18);
    R1(b, c, d, e, a, 19);
    R2(a, b, c, d, e, 20);
    R2(e, a, b, c, d, 21);
    R2(d, e, a, b, c, 22);
    R2(c, d, e, a, b, 23);
    R2(b, c, d, e, a, 24);
    R2(a, b, c, d, e, 25);
    R2(e, a, b, c, d, 26);
    R2(d, e, a, b, c, 27);
    R2(c, d, e, a, b, 28);
    R2(b, c, d, e, a, 29);
    R2(a, b, c, d, e, 30);
    R2(e, a, b, c, d, 31);
    R2(d, e, a, b, c, 32);
    R2(c, d, e, a, b, 33);
    R2(b, c, d, e, a, 34);
    R2(a, b, c, d, e, 35);
    R2(e, a, b, c, d, 36);
    R2(d, e, a, b, c, 37);
    R2(c, d, e, a, b, 38);
    R2(b, c, d, e, a, 39);
    R3(a, b, c, d, e, 40);
    R3(e, a, b, c, d, 41);
    R3(d, e, a, b, c, 42);
    R3(c, d, e, a, b, 43);
    R3(b, c, d, e, a, 44);
    R3(a, b, c, d, e, 45);
    R3(e, a, b, c, d, 46);
    R3(d, e, a, b, c, 47);
    R3(c, d, e, a, b, 48);
    R3(b, c, d, e, a, 49);
    R3(a, b, c, d, e, 50);
    R3(e, a, b, c, d, 51);
    R3(d, e, a, b, c, 52);
    R3(c, d, e, a, b, 53);
    R3(b, c, d, e, a, 54);
    R3(a, b, c, d, e, 55);
    R3(e, a, b, c, d, 56);
    R3(d, e, a, b, c, 57);
    R3(c, d, e, a, b, 58);
    R3(b, c, d, e, a, 59);
    R4(a, b, c, d, e, 60);
    R4(e, a, b, c, d, 61);
    R4(d, e, a, b, c, 62);
    R4(c, d, e, a, b, 63);
    R4(b, c, d, e, a, 64);
    R4(a, b, c, d, e, 65);
    R4(e, a, b, c, d, 66);
    R4(d, e, a, b, c, 67);
    R4(c, d, e, a, b, 68);
    R4(b, c, d, e, a, 69);
    R4(a, b, c, d, e, 70);
    R4(e, a, b, c, d, 71);
    R4(d, e, a, b, c, 72);
    R4(c, d, e, a, b, 73);
    R4(b, c, d, e, a, 74);
    R4(a, b, c, d, e, 75);
    R4(e, a, b, c, d, 76);
    R4(d, e, a, b, c, 77);
    R4(c, d, e, a, b, 78);
    R4(b, c, d, e, a, 79);
    /* Add the working vars back into context.state[] */
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    /* Wipe variables */
    a = b = c = d = e = 0;
#ifdef SHA1HANDSOFF
    block[0] = {};
#endif
}


/* SHA1Init - Initialize new context */

void SHA1Init(
    SHA1_CTX * context
)
{
    /* SHA1 initialization constants */
    context->state[0] = 0x67452301;
    context->state[1] = 0xEFCDAB89;
    context->state[2] = 0x98BADCFE;
    context->state[3] = 0x10325476;
    context->state[4] = 0xC3D2E1F0;
    context->count[0] = context->count[1] = 0;
}


/* Run your data through this. */

void SHA1Update(
    SHA1_CTX * context,
    const unsigned char *data,
    uint32_t len
)
{
    uint32_t i;

    uint32_t j;

    j = context->count[0];
    if ((context->count[0] += len << 3) < j)
        context->count[1]++;
    context->count[1] += (len >> 29);
    j = (j >> 3) & 63;
    if ((j + len) > 63)
    {
        memcpy(&context->buffer[j], data, (i = 64 - j));
        SHA1Transform(context->state, context->buffer);
        for (; i + 63 < len; i += 64)
        {
            SHA1Transform(context->state, &data[i]);
        }
        j = 0;
    }
    else
    {
        i = 0;
    }
    memcpy(&context->buffer[j], &data[i], len - i);
}


/* Add padding and return the message digest. */

void SHA1Final(
    unsigned char digest[20],
    SHA1_CTX * context
)
{
    unsigned i;

    unsigned char finalcount[8]{};

    unsigned char c;

#if 0    /* untested "improvement" by DHR */
    /* Convert context->count to a sequence of bytes
     * in finalcount.  Second element first, but
     * big-endian order within element.
     * But we do it all backwards.
     */
    unsigned char *fcp = &finalcount[8];
    for (i = 0; i < 2; i++)
    {
        uint32_t t = context->count[i];
        int j;
        for (j = 0; j < 4; t >>= 8, j++)
            *--fcp = (unsigned char) t}
#else
    for (i = 0; i < 8; i++)
    {
        finalcount[i] = (unsigned char) ((context->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8)) & 255);      /* Endian independent */
    }
#endif
    c = 0200;
    SHA1Update(context, &c, 1);
    while ((context->count[0] & 504) != 448)
    {
        c = 0000;
        SHA1Update(context, &c, 1);
    }
    SHA1Update(context, finalcount, 8); /* Should cause a SHA1Transform() */
    for (i = 0; i < 20; i++)
    {
        digest[i] = (unsigned char)
            ((context->state[i >> 2] >> ((3 - (i & 3)) * 8)) & 255);
    }
    /* Wipe variables */
    *context = {};
    kj::arrayPtr(finalcount).fill('\0');
}

// End SHA-1 implementation.
// =======================================================================================

static constexpr kj::LiteralStringConst METHOD_NAMES[] = {
#define METHOD_NAME(id) #id ""_kjc,
KJ_HTTP_FOR_EACH_METHOD(METHOD_NAME)
#undef METHOD_NAME
};

// Listed names are within the limit, so no method's name() is longer than MAX_NAME_SIZE.
#define CHECK_NAME_SIZE(id) static_assert(sizeof(#id) - 1 <= HttpMethod::MAX_NAME_SIZE);
KJ_HTTP_FOR_EACH_METHOD(CHECK_NAME_SIZE)
#undef CHECK_NAME_SIZE

constexpr auto HTTP_METHOD_CHARS =
    kj::parse::charRange('A', 'Z').orGroup(kj::parse::digit).orAny("!#$%&'*+-.^_`|~");
// The characters allowed in a method name: RFC 9110 section 5.6.2 `tchar`, without the lowercase
// letters.

kj::ArrayPtr<const char> HttpMethod::name() const {
  if (id == Known::OTHER) {
    return nameText.asPtr();
  }
  return METHOD_NAMES[static_cast<uint>(id)].asArray();
}

uint HttpMethod::hashCode() const {
  if (id == Known::OTHER) {
    return kj::hashCode(name());
  }
  return static_cast<uint>(id);
}

HttpMethod::HttpMethod(kj::ArrayPtr<const char> otherName)
    : id(Known::OTHER) {
  KJ_ASSERT(otherName.size() <= MAX_NAME_SIZE);
  nameText.setSize(otherName.size());
  nameText.asPtr().copyFrom(otherName);
}

void HttpMethod::throwInvalidKnown() {
  KJ_FAIL_REQUIRE("HttpMethod must be constructed from a method listed in "
      "KJ_HTTP_FOR_EACH_METHOD; use HttpMethod::tryParse() for other methods");
}

kj::ArrayPtr<const char> KJ_STRINGIFY(const HttpMethod& method) {
  return method.name();
}

static kj::Maybe<HttpMethod> consumeKnownHttpMethod(kj::ArrayPtr<const char>& text) {
  // Matches a method listed in KJ_HTTP_FOR_EACH_METHOD at the start of `text`, and on success
  // removes its name from the front of `text`. Only checks that the text begins with the method
  // name; the caller must check what follows.

  size_t i = 0;
  auto next = [&]() -> char { return i < text.size() ? text[i++] : '\0'; };

#define EXPECT_REST(prefix, suffix) \
  if (text.slice(i).startsWith(#suffix ""_kj)) { \
    text = text.slice(i + sizeof(#suffix) - 1); \
    return HttpMethod::prefix##suffix; \
  } else { \
    return kj::none; \
  }

  switch (next()) {
    case 'A': EXPECT_REST(A,CL)
    case 'B': EXPECT_REST(B,AN)
    case 'C':
      switch (next()) {
        case 'H': EXPECT_REST(CH,ECKOUT)
        case 'O':
          switch (next()) {
            case 'P': EXPECT_REST(COP,Y)
            case 'N': EXPECT_REST(CON,NECT)
            default: return kj::none;
          }
        default: return kj::none;
      }
    case 'D': EXPECT_REST(D,ELETE)
    case 'G': EXPECT_REST(G,ET)
    case 'H': EXPECT_REST(H,EAD)
    case 'L': EXPECT_REST(L,OCK)
    case 'M':
      switch (next()) {
        case 'E': EXPECT_REST(ME,RGE)
        case 'K':
          switch (next()) {
            case 'A': EXPECT_REST(MKA,CTIVITY)
            case 'C': EXPECT_REST(MKC,OL)
            default: return kj::none;
          }
        case 'O': EXPECT_REST(MO,VE)
        case 'S': EXPECT_REST(MS,EARCH)
        default: return kj::none;
      }
    case 'N': EXPECT_REST(N,OTIFY)
    case 'O': EXPECT_REST(O,PTIONS)
    case 'P':
      switch (next()) {
        case 'A': EXPECT_REST(PA,TCH)
        case 'O': EXPECT_REST(PO,ST)
        case 'R':
          if (next() != 'O' || next() != 'P') return kj::none;
          switch (next()) {
            case 'F': EXPECT_REST(PROPF,IND)
            case 'P': EXPECT_REST(PROPP,ATCH)
            default: return kj::none;
          }
        case 'U':
          switch (next()) {
            case 'R': EXPECT_REST(PUR,GE)
            case 'T': EXPECT_REST(PUT,)
            default: return kj::none;
          }
        default: return kj::none;
      }
    case 'Q': EXPECT_REST(Q,UERY)
    case 'R': EXPECT_REST(R,EPORT)
    case 'S':
      switch (next()) {
        case 'E': EXPECT_REST(SE,ARCH)
        case 'U': EXPECT_REST(SU,BSCRIBE)
        default: return kj::none;
      }
    case 'T': EXPECT_REST(T,RACE)
    case 'U':
      if (next() != 'N') return kj::none;
      switch (next()) {
        case 'L': EXPECT_REST(UNL,OCK)
        case 'S': EXPECT_REST(UNS,UBSCRIBE)
        default: return kj::none;
      }

    default: return kj::none;
  }
#undef EXPECT_REST
}

kj::Maybe<HttpMethod> HttpMethod::consumeOther(kj::ArrayPtr<const char>& text) {
  // Like consumeKnownHttpMethod(), the caller must check what follows the name.

  size_t size = 0;
  while (size < text.size() && HTTP_METHOD_CHARS.contains(text[size])) {
    if (size == MAX_NAME_SIZE) return kj::none;  // Too long; don't scan the rest.
    ++size;
  }
  if (size == 0) return kj::none;

  HttpMethod result(text.first(size));
  text = text.slice(size);
  return result;
}

kj::Maybe<HttpMethod> HttpMethod::tryParse(kj::ArrayPtr<const char> name) {
  auto rest = name;
  KJ_IF_SOME(known, consumeKnownHttpMethod(rest)) {
    if (rest.size() == 0) return known;
  }

  rest = name;
  KJ_IF_SOME(other, consumeOther(rest)) {
    if (rest.size() == 0) return other;
  }

  return kj::none;
}

HttpMethod HttpMethod::parse(kj::ArrayPtr<const char> name) {
  KJ_IF_SOME(method, tryParse(name)) {
    return method;
  }
  // The name may come from a peer, so only include enough of it to show what's wrong.
  auto prefix = name.first(kj::min(name.size(), MAX_NAME_SIZE + 1));
  KJ_FAIL_REQUIRE("invalid HTTP method", kj::encodeCEscape(prefix.asBytes()));
}

kj::Maybe<HttpMethod> consumeHttpMethod(kj::ArrayPtr<const char>& text, bool allowOtherMethods) {
  // Consumes the method at the start of a request line. On success, `text` is left starting at the
  // first character after the method name, which the caller must check.

  auto rest = text;
  KJ_IF_SOME(known, consumeKnownHttpMethod(rest)) {
    // Not a prefix of a longer name, such as "GETX".
    if (rest.size() == 0 || !HTTP_METHOD_CHARS.contains(rest[0])) {
      text = rest;
      return known;
    }
  }

  if (allowOtherMethods) return HttpMethod::consumeOther(text);

  return kj::none;
}

kj::Maybe<HttpMethod> tryParseHttpMethod(kj::StringPtr name) {
  kj::ArrayPtr<const char> rest = name;
  KJ_IF_SOME(method, consumeKnownHttpMethod(rest)) {
    if (rest.size() == 0) return method;
  }
  return kj::none;
}

// =======================================================================================

namespace {

constexpr char WEBSOCKET_GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
// From RFC6455.

static kj::String generateWebSocketAccept(kj::StringPtr key) {
  // WebSocket demands we do a SHA-1 here. ARRGHH WHY SHA-1 WHYYYYYY?
  SHA1_CTX ctx;
  byte digest[20]{};
  SHA1Init(&ctx);
  SHA1Update(&ctx, key.asBytes().begin(), key.size());
  SHA1Update(&ctx, reinterpret_cast<const byte*>(WEBSOCKET_GUID), strlen(WEBSOCKET_GUID));
  SHA1Final(digest, &ctx);
  return kj::encodeBase64(digest);
}

constexpr auto HTTP_SEPARATOR_CHARS = kj::parse::anyOfChars("()<>@,;:\\\"/[]?={} \t");
// RFC2616 section 2.2: https://www.w3.org/Protocols/rfc2616/rfc2616-sec2.html#sec2.2

constexpr auto HTTP_TOKEN_CHARS =
    kj::parse::controlChar.orChar('\x7f')
    .orGroup(kj::parse::whitespaceChar)
    .orGroup(HTTP_SEPARATOR_CHARS)
    .invert();
// RFC2616 section 2.2: https://www.w3.org/Protocols/rfc2616/rfc2616-sec2.html#sec2.2

constexpr auto HTTP_HEADER_NAME_CHARS = HTTP_TOKEN_CHARS;
// RFC2616 section 4.2: https://www.w3.org/Protocols/rfc2616/rfc2616-sec4.html#sec4.2

static void requireValidHeaderName(kj::StringPtr name) {
  for (char c: name) {
    KJ_REQUIRE(HTTP_HEADER_NAME_CHARS.contains(c), "invalid header name", name);
  }
}

static void requireValidHeaderValue(kj::StringPtr value, auto name) {
  KJ_REQUIRE(HttpHeaders::isValidHeaderValue(value), name, "invalid header value",
      kj::encodeCEscape(value));
}

static bool isValidRequestUrl(kj::StringPtr url) {
  // The request-target (URL) appears in the request line as `METHOD SP request-target SP version`.
  // It must not contain whitespace (which would introduce extra tokens into the request line) nor
  // any control characters (in particular CR or LF, which would allow injecting additional headers
  // or entire requests). We reject any byte <= 0x20 (this covers space, tab, CR, LF, and NUL) as
  // well as 0x7f (DEL). Bytes >= 0x80 are permitted since some callers pass pre-encoded or
  // non-ASCII targets; these cannot cause desync.
  for (char c: url) {
    if (static_cast<byte>(c) <= 0x20 || static_cast<byte>(c) == 0x7f) {
      return false;
    }
  }
  return true;
}

static void requireValidRequestUrl(kj::StringPtr url) {
  KJ_REQUIRE(isValidRequestUrl(url), "invalid request URL", kj::encodeCEscape(url));
}

static bool isValidStatusText(kj::StringPtr text) {
  // The status text (reason-phrase) appears at the end of the response status line. It must not
  // contain CR, LF, or NUL, which would allow injecting additional headers or corrupt the framing.
  for (char c: text) {
    if (c == '\0' || c == '\r' || c == '\n') {
      return false;
    }
  }
  return true;
}

static void requireValidStatusText(kj::StringPtr text) {
  KJ_REQUIRE(isValidStatusText(text), "invalid status text", kj::encodeCEscape(text));
}

static const char* BUILTIN_HEADER_NAMES[] = {
  // Indexed by header ID, which includes connection headers, so we include those names too.
#define HEADER_NAME(id, name) name,
  KJ_HTTP_FOR_EACH_BUILTIN_HEADER(HEADER_NAME)
#undef HEADER_NAME
};

}  // namespace

#define HEADER_ID(id, name) constexpr uint HttpHeaders::BuiltinIndices::id;
  KJ_HTTP_FOR_EACH_BUILTIN_HEADER(HEADER_ID)
#undef HEADER_ID

#define DEFINE_HEADER(id, name) \
const HttpHeaderId HttpHeaderId::id(nullptr, HttpHeaders::BuiltinIndices::id);
KJ_HTTP_FOR_EACH_BUILTIN_HEADER(DEFINE_HEADER)
#undef DEFINE_HEADER

kj::StringPtr HttpHeaderId::toString() const {
  if (table == nullptr) {
    KJ_ASSERT(id < kj::size(BUILTIN_HEADER_NAMES));
    return BUILTIN_HEADER_NAMES[id];
  } else {
    return table->idToString(*this);
  }
}

namespace {

// Header names are matched case-insensitively, a word of eight bytes at a time. All loads are of
// a fixed size so that they compile to plain loads; the last word of a name overlaps the one
// before it rather than reading past the name.

inline uint64_t asciiToLower(uint64_t word) {
  // Lowercases each byte of `word` that is an ASCII capital letter, leaving the others as they
  // are. Adding 0x3f to a byte's low seven bits sets its top bit if it is at least 'A', and adding
  // 0x25 sets it if it is above 'Z'. Neither sum can carry into the next byte. Bytes with the top
  // bit set are not letters and are left alone.
  constexpr uint64_t LOW7 = 0x7f7f7f7f7f7f7f7full;
  constexpr uint64_t HIGH = 0x8080808080808080ull;
  uint64_t low = word & LOW7;
  uint64_t atLeastA = low + 0x3f3f3f3f3f3f3f3full;
  uint64_t aboveZ = low + 0x2525252525252525ull;
  uint64_t upper = atLeastA & ~aboveZ & ~word & HIGH;
  return word | (upper >> 2);
}

inline uint64_t loadWord(const char* p) {
  uint64_t word;
  memcpy(&word, p, sizeof(word));
  return word;
}

inline uint64_t loadShortName(const char* p, size_t size) {
  // Packs a name of 1 to 7 bytes into a word that depends on every byte. Two names of the same
  // size give equal words exactly when their bytes are equal.
  if (size >= 4) {
    uint32_t first, last;
    memcpy(&first, p, sizeof(first));
    memcpy(&last, p + size - 4, sizeof(last));
    return uint64_t(first) | (uint64_t(last) << 32);
  }
  return uint64_t(static_cast<byte>(p[0])) |
         (uint64_t(static_cast<byte>(p[size / 2])) << 8) |
         (uint64_t(static_cast<byte>(p[size - 1])) << 16);
}

template <typename Func>
inline void forEachNameWord(kj::StringPtr name, Func&& func) {
  // Calls `func(word)` with words that together cover every byte of `name`, the same ones for
  // any name of the same size.
  const char* p = name.begin();
  size_t size = name.size();
  if (size < 8) {
    if (size > 0) func(loadShortName(p, size));
    return;
  }
  const char* last = p + size - 8;
  for (; p < last; p += 8) {
    func(loadWord(p));
  }
  func(loadWord(last));
}

uint32_t hashHeaderName(kj::StringPtr name) {
  uint64_t hash = name.size() * 0x9e3779b97f4a7c15ull;
  forEachNameWord(name, [&](uint64_t word) {
    hash = (hash ^ asciiToLower(word)) * 0xbf58476d1ce4e5b9ull;
  });
  hash ^= hash >> 31;
  return static_cast<uint32_t>(hash) ^ static_cast<uint32_t>(hash >> 32);
}

bool headerNamesEqual(kj::StringPtr a, kj::StringPtr b) {
  size_t size = a.size();
  if (size != b.size()) return false;
  if (size < 8) {
    return size == 0 ||
        asciiToLower(loadShortName(a.begin(), size)) ==
        asciiToLower(loadShortName(b.begin(), size));
  }
  const char* p = a.begin();
  const char* q = b.begin();
  const char* last = p + size - 8;
  for (; p < last; p += 8, q += 8) {
    if (asciiToLower(loadWord(p)) != asciiToLower(loadWord(q))) return false;
  }
  return asciiToLower(loadWord(last)) == asciiToLower(loadWord(b.begin() + size - 8));
}

}  // namespace

HttpHeaderTable::Builder::Builder()
    : table(kj::heap<HttpHeaderTable>()) {
  table->buildStatus = BuildStatus::BUILDING;
}

HttpHeaderId HttpHeaderTable::Builder::add(kj::StringPtr name) {
  requireValidHeaderName(name);

  KJ_IF_SOME(id, table->stringToId(name)) {
    return id;
  }
  uint id = table->namesById.size();
  table->namesById.add(name);
  table->addName(name, id);
  return HttpHeaderId(table, id);
}

void HttpHeaderTable::addName(kj::StringPtr name, uint id) {
  if ((id + 1) * 2 > nameSlots.size()) {
    // Keep the table at most half full, so that probes stay short. Re-adding every name puts
    // them back in id order, as they were.
    auto newSlots = kj::heapArray<NameSlot>(kj::max(nameSlots.size() * 2, size_t(64)));
    for (auto& slot: newSlots) slot = { 0, 0 };
    nameSlots = kj::mv(newSlots);
    for (uint i = 0; i < id; i++) {
      addName(namesById[i], i);
    }
  }

  uint32_t hash = hashHeaderName(name);
  size_t mask = nameSlots.size() - 1;
  for (size_t i = hash & mask;; i = (i + 1) & mask) {
    if (nameSlots[i].idPlusOne == 0) {
      nameSlots[i] = { hash, id + 1 };
      return;
    }
  }
}

HttpHeaderTable::HttpHeaderTable() {
#define ADD_HEADER(id, name) \
  namesById.add(name); \
  addName(name, HttpHeaders::BuiltinIndices::id);
  KJ_HTTP_FOR_EACH_BUILTIN_HEADER(ADD_HEADER);
#undef ADD_HEADER
}
HttpHeaderTable::~HttpHeaderTable() noexcept(false) {}

kj::Maybe<HttpHeaderId> HttpHeaderTable::stringToId(kj::StringPtr name) const {
  uint32_t hash = hashHeaderName(name);
  size_t mask = nameSlots.size() - 1;
  for (size_t i = hash & mask;; i = (i + 1) & mask) {
    auto& slot = nameSlots[i];
    if (slot.idPlusOne == 0) return kj::none;
    if (slot.hash == hash && headerNamesEqual(namesById[slot.idPlusOne - 1], name)) {
      return HttpHeaderId(this, slot.idPlusOne - 1);
    }
  }
}

// =======================================================================================

bool HttpHeaders::isValidHeaderValue(kj::StringPtr value) {
  for (char c: value) {
    // While the HTTP spec suggests that only printable ASCII characters are allowed in header
    // values, reality has a different opinion. See: https://github.com/httpwg/http11bis/issues/19
    // We follow the browsers' lead.
    if (c == '\0' || c == '\r' || c == '\n') {
      return false;
    }
  }

  return true;
}

HttpHeaders::HttpHeaders(const HttpHeaderTable& table)
    : table(&table) {
  KJ_ASSERT(
      table.isReady(), "HttpHeaders object was constructed from "
      "HttpHeaderTable that wasn't fully built yet at the time of construction");
}

namespace {

// The lists of sets made by derive() change under one of these locks, chosen by the base's
// address. They're global rather than in the base so that they outlive it: a derived set being
// destroyed on one thread must lock its base's list without knowing whether another thread is
// destroying the base at the same time. Each is held only for a few pointer updates, or for
// detaching the sets derived from one base, so a spinlock does.
struct alignas(64) DerivedLock {
  bool held = false;
};
DerivedLock derivedLocks[64];

DerivedLock& derivedLockFor(const void* base) {
  uint64_t bits = reinterpret_cast<uintptr_t>(base);
  return derivedLocks[(bits * 0x9e3779b97f4a7c15ull) >> 58];
}

void acquire(DerivedLock& lock) {
  while (kj::atomicExchange(&lock.held, true, kj::AtomicMemoryOrder::ACQUIRE)) {
    while (kj::atomicLoad(&lock.held, kj::AtomicMemoryOrder::RELAXED)) {}
  }
}

void release(DerivedLock& lock) {
  kj::atomicStore(&lock.held, false, kj::AtomicMemoryOrder::RELEASE);
}

class DerivedLockGuard {
public:
  explicit DerivedLockGuard(const void* base): first(derivedLockFor(base)), second(nullptr) {
    acquire(first);
  }
  DerivedLockGuard(const void* a, const void* b)
      : first(derivedLockFor(a)), second(&derivedLockFor(b)) {
    // Both, in address order so that two threads never wait on each other.
    if (second == &first) {
      second = nullptr;
      acquire(first);
    } else if (second < &first) {
      acquire(*second);
      acquire(first);
    } else {
      acquire(first);
      acquire(*second);
    }
  }
  ~DerivedLockGuard() noexcept {
    release(first);
    if (second != nullptr) release(*second);
  }
  KJ_DISALLOW_COPY_AND_MOVE(DerivedLockGuard);

private:
  DerivedLock& first;
  DerivedLock* second;
};

template <typename T>
void releaseStore(T*& field, T* value) {
  kj::atomicStore(&field, value, kj::AtomicMemoryOrder::RELEASE);
}

}  // namespace

struct HttpHeaders::SharedStrings {
  // Strings owned jointly by several sets, which all may refer to them: those a set owned when it
  // was detached from the sets derived from it. Never changed once made, and kept alive by
  // reference counts. A node may also keep up to two earlier nodes alive, so that a set detached
  // many times holds one node rather than one per detach. Such a chain is freed in a loop rather
  // than recursively, however long it is.

  uint refcount = 1;
  SharedStrings* earlier[2] = {nullptr, nullptr};
  SharedStrings* nextToFree = nullptr;
  kj::Vector<kj::Array<char>> strings;

  static SharedStrings* addRef(SharedStrings* node) {
    kj::atomicAddFetch(&node->refcount, 1u, kj::AtomicMemoryOrder::RELAXED);
    return node;
  }

  static void release(SharedStrings* node) {
    if (node == nullptr) return;
    if (kj::atomicSubFetch(&node->refcount, 1u, kj::AtomicMemoryOrder::ACQUIRE_RELEASE) != 0) {
      return;
    }
    // Freeing a node releases the nodes it keeps alive, and its strings may own sets that release
    // more. Each is queued here and freed by the outermost call on this thread.
    static thread_local SharedStrings* toFree = nullptr;
    static thread_local bool freeing = false;
    node->nextToFree = toFree;
    toFree = node;
    if (freeing) return;
    freeing = true;
    KJ_DEFER(freeing = false);
    while (toFree != nullptr) {
      auto next = toFree;
      toFree = next->nextToFree;
      release(next->earlier[0]);
      release(next->earlier[1]);
      delete next;
    }
  }

  class Holder final: public kj::ArrayDisposer {
    // Disposes of an entry of `ownedStrings` made by hold().
    void disposeImpl(void* firstElement, size_t, size_t, size_t, void (*)(void*)) const override {
      release(reinterpret_cast<SharedStrings*>(firstElement));
    }
  };
  static const Holder holder;

  static kj::Array<char> hold(SharedStrings* node) {
    // An entry for `ownedStrings` that owns one reference to `node`. It's empty, and points at
    // `node` only so that of() can find it again.
    return kj::Array<char>(reinterpret_cast<char*>(node), 0, holder);
  }

  static SharedStrings* of(const kj::Array<char>& entry) {
    return reinterpret_cast<SharedStrings*>(const_cast<char*>(entry.begin()));
  }
};

const HttpHeaders::SharedStrings::Holder HttpHeaders::SharedStrings::holder =
    HttpHeaders::SharedStrings::Holder();

HttpHeaders::SharedStrings* HttpHeaders::shareStrings() {
  size_t first = sharesStrings ? 1 : 0;
  SharedStrings* previous = sharesStrings ? SharedStrings::of(ownedStrings[0]) : nullptr;
  if (ownedStrings.size() == first) {
    // Nothing owned since the last time: the strings already shared are all there is.
    return previous;
  }

  auto node = new SharedStrings;
  if (previous != nullptr) node->earlier[0] = SharedStrings::addRef(previous);
  node->strings.reserve(ownedStrings.size() - first);
  for (size_t i = first; i < ownedStrings.size(); i++) {
    node->strings.add(kj::mv(ownedStrings[i]));
  }
  // Releases this set's reference to `previous`, which `node` now holds instead.
  ownedStrings.clear();
  ownedStrings.add(SharedStrings::hold(node));
  sharesStrings = true;
  return node;
}

void HttpHeaders::holdStrings(SharedStrings* shared) {
  if (!sharesStrings) {
    ownedStrings.add(SharedStrings::hold(SharedStrings::addRef(shared)));
    if (ownedStrings.size() > 1) {
      // To the front. Each slot it moves into was emptied first, so nothing is freed.
      auto entry = kj::mv(ownedStrings.back());
      ownedStrings.back() = kj::mv(ownedStrings[0]);
      ownedStrings[0] = kj::mv(entry);
    }
    sharesStrings = true;
    return;
  }

  // One node holds both what this set already shared and `shared`. Replacing the old entry
  // releases a reference that `merged` holds too, so nothing is freed.
  auto& entry = ownedStrings[0];
  auto merged = new SharedStrings;
  merged->earlier[0] = SharedStrings::addRef(SharedStrings::of(entry));
  merged->earlier[1] = SharedStrings::addRef(shared);
  entry = SharedStrings::hold(merged);
}

HttpHeaders::HttpHeaders(HttpHeaders&& other) noexcept
    : table(other.table) {
  takeFrom(other);
}

HttpHeaders& HttpHeaders::operator=(HttpHeaders&& other) noexcept {
  if (this != &other) {
    prepareToChange();
    releaseBase();
    table = other.table;
    // The strings this set owned are freed once the move is done, not during it: takeFrom() may
    // hold a lock, and an array given to takeOwnership() may own a set that takes the same one.
    auto oldStrings = kj::mv(ownedStrings);
    sharesStrings = false;
    takeFrom(other);
  }
  return *this;
}

void HttpHeaders::takeFrom(HttpHeaders& other) {
  auto move = [&]() {
    ownedStrings = kj::mv(other.ownedStrings);
    sharesStrings = other.sharesStrings;
    other.sharesStrings = false;
    unindexedHeaders = kj::mv(other.unindexedHeaders);
    takeIndexed(other);
  };

  for (;;) {
    auto otherBase = acquireLoad(other.base);
    if (otherBase == nullptr) break;
    // `other` is derived: take its place in its base's list. Under the lock, since its base may
    // be detaching it on another thread.
    DerivedLockGuard guard(otherBase);
    // Detached, or its base moved, meanwhile. Read atomically: if the base moved again since,
    // `other.base` may be changing under a different lock.
    if (acquireLoad(other.base) != otherBase) continue;
    move();
    releaseStore(base, otherBase);
    releaseStore(other.base, static_cast<const HttpHeaders*>(nullptr));
    nextDerived = other.nextDerived;
    prevDerived = other.prevDerived;
    other.nextDerived = nullptr;
    other.prevDerived = nullptr;
    if (nextDerived != nullptr) nextDerived->prevDerived = &nextDerived;
    releaseStore(*prevDerived, this);
    return;
  }

  if (acquireLoad(other.firstDerived) != nullptr) {
    // `other` has derived sets: they follow it here.
    DerivedLockGuard guard(&other, this);
    move();
    firstDerived = other.firstDerived;
    other.firstDerived = nullptr;
    if (firstDerived != nullptr) {
      firstDerived->prevDerived = &firstDerived;
      for (auto derived = firstDerived; derived != nullptr; derived = derived->nextDerived) {
        releaseStore(derived->base, static_cast<const HttpHeaders*>(this));
      }
    }
    return;
  }

  move();
}

void HttpHeaders::detachDerived() {
  // Each derived set gets a copy of what it sees through this one, and a share of the strings
  // this one owns, since those copies may refer to them. The strings this one adds later are its
  // own again. Sharing them comes first, since it may free something, which mustn't happen under
  // the lock.
  auto shared = shareStrings();

  DerivedLockGuard guard(this);
  auto derived = firstDerived;
  if (derived == nullptr) return;

  while (derived != nullptr) {
    auto next = derived->nextDerived;
    derived->absorbBase();
    if (shared != nullptr) derived->holdStrings(shared);
    derived->nextDerived = nullptr;
    derived->prevDerived = nullptr;
    // Last: once a derived set's thread sees this, it may go ahead and destroy it.
    releaseStore(derived->base, static_cast<const HttpHeaders*>(nullptr));
    derived = next;
  }
  releaseStore(firstDerived, static_cast<HttpHeaders*>(nullptr));
}

void HttpHeaders::absorbBase() {
  if (indexed().size() == 0) {
    // Nothing of its own: the base's entries, which are all values since it has no base, are
    // exactly what it sees.
    spilled = false;
    spilledIndexed.clear();
    copyOwnFrom(*base);
  } else {
    kj::Vector<IndexedHeader> merged(base->indexed().size() + indexed().size());
    forEachIndexed([&](uint id, kj::StringPtr value) {
      merged.add(IndexedHeader { id, static_cast<uint32_t>(value.size()), value.begin() });
    });
    inlineCount = 0;
    spilled = false;
    spilledIndexed.clear();
    kj::memzero(setBits);
    for (auto& header: merged) {
      putOwn(header.id, header.value, header.size);
    }
  }
  materializeUnindexed();
}

void HttpHeaders::destroyShared() {
  // The rest of the destructor, for sets that are, or are derived from, a base.
  if (acquireLoad(firstDerived) != nullptr) detachDerived();
  releaseBase();
}

const HttpHeaders::IndexedHeader* HttpHeaders::findIndexed(uint id) const {
  auto header = findOwn(id);
  if (header != nullptr) {
    return header->value == nullptr ? nullptr : header;
  }
  return base == nullptr ? nullptr : base->findOwn(id);
}

void HttpHeaders::releaseBase() {
  for (;;) {
    auto current = acquireLoad(base);
    if (current == nullptr) break;
    DerivedLockGuard guard(current);
    // Detached, or its base moved, meanwhile. Atomically, as in takeFrom().
    if (acquireLoad(base) != current) continue;
    if (nextDerived != nullptr) nextDerived->prevDerived = prevDerived;
    releaseStore(*prevDerived, nextDerived);
    nextDerived = nullptr;
    prevDerived = nullptr;
    releaseStore(base, static_cast<const HttpHeaders*>(nullptr));
    break;
  }
  unindexedFromBase = false;
}

void HttpHeaders::takeIndexed(HttpHeaders& other) {
  // Copies only the inline entries in use, so neither the copy nor the uninitialized rest of the
  // room is ever read.
  inlineCount = other.inlineCount;
  spilled = other.spilled;
  for (uint i = 0; i < inlineCount; i++) {
    inlineIndexed[i] = other.inlineIndexed[i];
  }
  spilledIndexed = kj::mv(other.spilledIndexed);
  for (auto i: kj::indices(setBits)) {
    setBits[i] = other.setBits[i];
  }
  unindexedFromBase = other.unindexedFromBase;

  other.inlineCount = 0;
  other.spilled = false;
  kj::memzero(other.setBits);
  other.unindexedFromBase = false;
}

void HttpHeaders::copyOwnFrom(const HttpHeaders& other) {
  // Copies `other`'s own entries over this set's, which must have none.
  auto entries = other.indexed();
  if (entries.size() <= INLINE_INDEXED) {
    if (entries.size() > 0) {
      memcpy(inlineIndexed, entries.begin(), entries.size() * sizeof(IndexedHeader));
    }
    inlineCount = entries.size();
  } else {
    spilledIndexed.clear();
    spilledIndexed.reserve(entries.size());
    spilledIndexed.addAll(entries);
    spilled = true;
  }
  for (auto i: kj::indices(setBits)) {
    setBits[i] = other.setBits[i];
  }
}

void HttpHeaders::putOwn(uint id, const char* value, uint32_t size) {
  // Sets this set's own entry for `id`, keeping the entries in id order.
  IndexedHeader header { id, size, value };
  size_t at;
  if (id < SET_BITS) {
    at = countBelow(id);
    uint64_t& word = setBits[id / 64];
    uint64_t bit = uint64_t(1) << (id % 64);
    if (word & bit) {
      indexedMut()[at] = header;
      return;
    }
    word |= bit;
  } else {
    auto all = indexed();
    at = countBelow(SET_BITS);
    while (at < all.size() && all[at].id < id) ++at;
    if (at < all.size() && all[at].id == id) {
      indexedMut()[at] = header;
      return;
    }
  }

  if (!spilled) {
    if (inlineCount < INLINE_INDEXED) {
      // Shift the later entries up one. There are few, so a loop beats a call to memmove().
      for (size_t i = inlineCount; i > at; i--) {
        inlineIndexed[i] = inlineIndexed[i - 1];
      }
      inlineIndexed[at] = header;
      ++inlineCount;
      return;
    }
    // Too many for the inline room: all of them move to the vector, kept from now on. Room for
    // twice as many makes the move a single allocation.
    spilledIndexed.reserve(INLINE_INDEXED * 2);
    spilledIndexed.addAll(inlineIndexed, inlineIndexed + inlineCount);
    inlineCount = 0;
    spilled = true;
  }

  spilledIndexed.add(header);
  auto moved = spilledIndexed.begin() + at;
  memmove(moved + 1, moved, (spilledIndexed.size() - 1 - at) * sizeof(IndexedHeader));
  *moved = header;
}

void HttpHeaders::appendOwn(uint id, kj::StringPtr value) {
  // Callers add in id order, so this always lands at the end.
  putOwn(id, value.begin(), static_cast<uint32_t>(value.size()));
}

void HttpHeaders::eraseOwn(size_t index) {
  auto all = indexedMut();
  uint id = all[index].id;
  if (id < SET_BITS) {
    setBits[id / 64] &= ~(uint64_t(1) << (id % 64));
  }
  memmove(all.begin() + index, all.begin() + index + 1,
      (all.size() - index - 1) * sizeof(IndexedHeader));
  if (spilled) {
    spilledIndexed.removeLast();
  } else {
    --inlineCount;
  }
}

void HttpHeaders::setIndexed(uint id, kj::StringPtr value) {
  if (value == nullptr) {
    // As a slot per id held: an empty value is no value.
    unsetIndexed(id);
    return;
  }
  KJ_REQUIRE(static_cast<uint32_t>(value.size()) == value.size(), "HTTP header value too long",
      value.size());
  putOwn(id, value.begin(), static_cast<uint32_t>(value.size()));
}

void HttpHeaders::unsetIndexed(uint id) {
  if (base != nullptr && base->findOwn(id) != nullptr) {
    // Hide `base`'s value.
    putOwn(id, nullptr, 0);
    return;
  }
  auto header = findOwn(id);
  if (header != nullptr) {
    eraseOwn(header - indexed().begin());
  }
}

void HttpHeaders::materializeUnindexed() {
  // Takes a copy of `base`'s unindexed headers, so that they can be changed.
  if (!unindexedFromBase) return;
  kj::Vector<Header> all(base->unindexedHeaders.size() + unindexedHeaders.size());
  all.addAll(base->unindexedHeaders);
  all.addAll(unindexedHeaders);
  unindexedHeaders = kj::mv(all);
  unindexedFromBase = false;
}

void HttpHeaders::clear() {
  prepareToChange();
  releaseBase();
  inlineCount = 0;
  spilled = false;
  spilledIndexed.clear();
  kj::memzero(setBits);

  unindexedHeaders.clear();
}

size_t HttpHeaders::size() const {
  size_t result = unindexedHeaders.size();
  if (unindexedFromBase) {
    result += base->unindexedHeaders.size();
  }
  if (base == nullptr) {
    return result + indexed().size();
  }

  result += base->indexed().size();
  for (auto& header: indexed()) {
    bool inBase = base->findOwn(header.id) != nullptr;
    if (header.value == nullptr) {
      // A tombstone always hides one of base's.
      --result;
    } else if (!inBase) {
      ++result;
    }
  }
  return result;
}

HttpHeaders HttpHeaders::clone() const {
  HttpHeaders result(*table);

  // Copy every string into one allocation.
  size_t total = 0;
  size_t unindexedCount = 0;
  forEachIndexed([&](uint, kj::StringPtr value) {
    total += value.size() + 1;
  });
  forEachUnindexed([&](const Header& header) {
    total += header.name.size() + header.value.size() + 2;
    ++unindexedCount;
  });
  if (total == 0) return result;

  auto storage = kj::heapArray<char>(total);
  char* pos = storage.begin();
  auto copy = [&](kj::StringPtr str) {
    memcpy(pos, str.begin(), str.size());
    pos[str.size()] = '\0';
    kj::StringPtr copied(pos, str.size());
    pos += str.size() + 1;
    return copied;
  };

  forEachIndexed([&](uint id, kj::StringPtr value) {
    result.appendOwn(id, copy(value));
  });
  result.unindexedHeaders.reserve(unindexedCount);
  forEachUnindexed([&](const Header& header) {
    auto name = copy(header.name);
    result.unindexedHeaders.add(Header { name, copy(header.value) });
  });
  KJ_ASSERT(pos == storage.end());
  result.ownedStrings.add(kj::mv(storage));

  return result;
}

HttpHeaders HttpHeaders::cloneShallow() const {
  HttpHeaders result(*table);

  if (base == nullptr) {
    result.copyOwnFrom(*this);
  } else {
    forEachIndexed([&](uint id, kj::StringPtr value) {
      result.appendOwn(id, value);
    });
  }

  size_t unindexedCount = unindexedHeaders.size() +
      (unindexedFromBase ? base->unindexedHeaders.size() : 0);
  if (unindexedCount > 0) {
    result.unindexedHeaders.reserve(unindexedCount);
    forEachUnindexed([&](const Header& header) {
      result.unindexedHeaders.add(header);
    });
  }

  return result;
}

HttpHeaders HttpHeaders::derive() const {
  HttpHeaders result(*table);

  const HttpHeaders* root = this;
  if (base == nullptr) {
    result.unindexedFromBase = true;
  } else {
    // Refer to the same set this one does, with a copy of the changes made to this one.
    root = base;
    result.copyOwnFrom(*this);
    result.unindexedFromBase = unindexedFromBase;
    if (unindexedHeaders.size() > 0) {
      result.unindexedHeaders.reserve(unindexedHeaders.size());
      result.unindexedHeaders.addAll(unindexedHeaders);
    }
    // This set may own some of the strings its changes refer to, and may go away first.
    result.copyChangedStrings();
  }

  {
    // Link the result into `root`'s list. derive() is const, so other threads may be doing the
    // same. The lock is released before returning, since moving the result takes it too.
    DerivedLockGuard guard(root);
    releaseStore(result.base, root);
    result.prevDerived = &root->firstDerived;
    result.nextDerived = root->firstDerived;
    if (result.nextDerived != nullptr) result.nextDerived->prevDerived = &result.nextDerived;
    releaseStore(root->firstDerived, &result);
  }
  return result;
}

void HttpHeaders::copyChangedStrings() {
  // Points this set's own entries at copies of their strings, in one allocation that it owns.
  size_t total = 0;
  for (auto& header: indexed()) {
    if (header.value != nullptr) total += header.size + 1;
  }
  for (auto& header: unindexedHeaders) {
    total += header.name.size() + header.value.size() + 2;
  }
  if (total == 0) return;

  auto storage = kj::heapArray<char>(total);
  char* pos = storage.begin();
  auto copy = [&](const char* str, size_t size) {
    memcpy(pos, str, size);
    pos[size] = '\0';
    const char* copied = pos;
    pos += size + 1;
    return copied;
  };
  for (auto& header: indexedMut()) {
    if (header.value != nullptr) header.value = copy(header.value, header.size);
  }
  for (auto& header: unindexedHeaders) {
    header.name = kj::StringPtr(copy(header.name.begin(), header.name.size()), header.name.size());
    header.value =
        kj::StringPtr(copy(header.value.begin(), header.value.size()), header.value.size());
  }
  KJ_ASSERT(pos == storage.end());
  ownedStrings.add(kj::mv(storage));
}

kj::StringPtr HttpHeaders::cloneToOwn(kj::StringPtr str) {
  auto copy = kj::heapString(str);
  kj::StringPtr result = copy;
  ownedStrings.add(copy.releaseArray());
  return result;
}


namespace {

template <char... chars>
constexpr bool fastCaseCmp(const char* actual);

}  // namespace

bool HttpHeaders::isWebSocket() const {
  return fastCaseCmp<'w', 'e', 'b', 's', 'o', 'c', 'k', 'e', 't'>(
      get(HttpHeaderId::UPGRADE).orDefault(nullptr).cStr());
}

void HttpHeaders::set(HttpHeaderId id, kj::StringPtr value) {
  // TODO(cleanup): Remove this soon.
  setPtr(id, value);
}

void HttpHeaders::setPtr(HttpHeaderId id, kj::StringPtr value) {
  id.requireFrom(*table);
  requireValidHeaderValue(value, id);
  prepareToChange();

  setIndexed(id.id, value);
}

void HttpHeaders::set(HttpHeaderId id, kj::String&& value) {
  setPtr(id, kj::StringPtr(value));
  takeOwnership(kj::mv(value));
}

void HttpHeaders::addPtrPtr(kj::StringPtr name, kj::StringPtr value) {
  requireValidHeaderName(name);
  requireValidHeaderValue(value, name);

  addNoCheck(name, value);
}

void HttpHeaders::add(kj::StringPtr name, kj::StringPtr value) {
  addPtrPtr(name, value);
}

void HttpHeaders::addPtr(kj::StringPtr name, kj::String&& value) {
  addPtrPtr(name, kj::StringPtr(value));
  takeOwnership(kj::mv(value));
}

void HttpHeaders::add(kj::StringPtr name, kj::String&& value) {
  addPtr(name, kj::mv(value));
}

void HttpHeaders::add(kj::String&& name, kj::String&& value) {
  addPtrPtr(kj::StringPtr(name), kj::StringPtr(value));
  takeOwnership(kj::mv(name));
  takeOwnership(kj::mv(value));
}

void HttpHeaders::addNoCheck(kj::StringPtr name, kj::StringPtr value) {
  prepareToChange();
  KJ_IF_SOME(id, table->stringToId(name)) {
    auto existing = findIndexed(id.id);
    if (existing == nullptr) {
      setIndexed(id.id, value);
    } else {
      // Duplicate HTTP headers are equivalent to the values being separated by a comma.

#if _MSC_VER
      if (_stricmp(name.cStr(), "set-cookie") == 0) {
#else
      if (strcasecmp(name.cStr(), "set-cookie") == 0) {
#endif
        // Uh-oh, Set-Cookie will be corrupted if we try to concatenate it. We'll make it an
        // unindexed header, which is weird, but the alternative is guaranteed corruption, so...
        // TODO(cleanup): Maybe HttpHeaders should just special-case set-cookie in general?
        unindexedHeaders.add(Header {name, value});
      } else {
        auto concat = kj::str(existing->get(), ", ", value);
        setIndexed(id.id, concat);
        ownedStrings.add(concat.releaseArray());
      }
    }
  } else {
    unindexedHeaders.add(Header {name, value});
  }
}

void HttpHeaders::unset(kj::StringPtr name) {
  prepareToChange();
  KJ_IF_SOME(id, table->stringToId(name)) {
    unsetIndexed(id.id);
  }

  // Duplicate Set-Cookie headers are kept unindexed even though the name may be indexed, so look
  // there too.
  bool found = false;
  forEachUnindexed([&](const Header& header) {
    if (headerNamesEqual(header.name, name)) found = true;
  });
  if (!found) return;

  materializeUnindexed();
  size_t kept = 0;
  for (auto& header: unindexedHeaders) {
    if (!headerNamesEqual(header.name, name)) {
      unindexedHeaders[kept++] = header;
    }
  }
  unindexedHeaders.truncate(kept);
}

void HttpHeaders::takeOwnership(kj::String&& string) {
  ownedStrings.add(string.releaseArray());
}
void HttpHeaders::takeOwnership(kj::Array<char>&& chars) {
  ownedStrings.add(kj::mv(chars));
}
void HttpHeaders::takeOwnership(HttpHeaders&& otherHeaders) {
  // Sets derived from `otherHeaders` may refer to its strings, and this one could go away first.
  otherHeaders.prepareToChange();
  size_t first = 0;
  if (otherHeaders.sharesStrings) {
    holdStrings(SharedStrings::of(otherHeaders.ownedStrings[0]));
    first = 1;
  }
  for (size_t i = first; i < otherHeaders.ownedStrings.size(); i++) {
    ownedStrings.add(kj::mv(otherHeaders.ownedStrings[i]));
  }
  otherHeaders.ownedStrings.clear();
  otherHeaders.sharesStrings = false;
}

// -----------------------------------------------------------------------------

static inline const char* skipSpace(const char* p) {
  for (;;) {
    switch (*p) {
      case '\t':
      case ' ':
        ++p;
        break;
      default:
        return p;
    }
  }
}
static inline char* skipSpace(char* p) {
  return const_cast<char*>(skipSpace(const_cast<const char*>(p)));
}

static kj::Maybe<kj::StringPtr> consumeWord(char*& ptr) {
  char* start = skipSpace(ptr);
  char* p = start;

  for (;;) {
    switch (*p) {
      case '\0':
        ptr = p;
        return kj::StringPtr(start, p);

      case '\t':
      case ' ': {
        char* end = p++;
        ptr = p;
        *end = '\0';
        return kj::StringPtr(start, end);
      }

      case '\n':
      case '\r':
        // Not expecting EOL!
        return kj::none;

      default:
        ++p;
        break;
    }
  }
}

static kj::Maybe<uint> consumeNumber(const char*& ptr) {
  const char* start = skipSpace(ptr);
  const char* p = start;

  uint result = 0;

  for (;;) {
    const char c = *p;
    if ('0' <= c && c <= '9') {
      result = result * 10 + (c - '0');
      ++p;
    } else {
      if (p == start) return kj::none;
      ptr = p;
      return result;
    }
  }
}
static kj::Maybe<uint> consumeNumber(char*& ptr) {
  const char* constPtr = ptr;
  auto result = consumeNumber(constPtr);
  ptr = const_cast<char*>(constPtr);
  return result;
}

static kj::Maybe<uint64_t> consumeNumber64(const char*& ptr) {
  // Like consumeNumber(), but accumulates into a 64-bit value and rejects (rather than silently
  // wrapping) numbers that don't fit. Used for byte-range positions, which are compared against a
  // 64-bit content length.
  const char* start = skipSpace(ptr);
  const char* p = start;

  constexpr uint64_t MAX = kj::maxValue;

  uint64_t result = 0;

  for (;;) {
    const char c = *p;
    if ('0' <= c && c <= '9') {
      uint digit = c - '0';
      // Reject before `result * 10 + digit` would exceed a uint64. MAX / 10 and MAX % 10 are
      // compile-time constants, so this is a couple of comparisons per digit rather than a
      // division.
      if (result > MAX / 10 || (result == MAX / 10 && digit > MAX % 10)) return kj::none;
      result = result * 10 + digit;
      ++p;
    } else {
      if (p == start) return kj::none;
      ptr = p;
      return result;
    }
  }
}

static inline bool wordHasLineEnd(uint64_t word) {
  // Whether any byte of `word` is '\0', '\r' or '\n'. A byte of `x` is zero exactly when the
  // classic test below sets its top bit; it can set the top bit of a higher byte too, but only
  // when a lower one is zero, so the result is still exact for "any".
  constexpr uint64_t ONES = 0x0101010101010101ull;
  constexpr uint64_t HIGH = 0x8080808080808080ull;
  auto hasZero = [](uint64_t x) { return (x - ONES) & ~x & HIGH; };
  return (hasZero(word) | hasZero(word ^ (ONES * '\r')) | hasZero(word ^ (ONES * '\n'))) != 0;
}

static kj::StringPtr consumeLine(char*& ptr, bool* sawFolding = nullptr,
                                 const char* end = nullptr) {
  // If `sawFolding` is non-null, it is set to true if an obsolete "line folding" continuation was
  // encountered. Callers that parse header fields use this to reject the message (see
  // parseHeaders()).
  //
  // If `end` is non-null, it points to the '\0' that terminates the text, and the scan skips
  // eight bytes at a time while none of them can end the line. It never reads past `end`.
  char* start = skipSpace(ptr);
  char* p = start;

  for (;;) {
    if (end != nullptr) {
      while (end - p >= 8) {
        uint64_t word;
        memcpy(&word, p, sizeof(word));
        if (wordHasLineEnd(word)) break;
        p += 8;
      }
    }

    switch (*p) {
      case '\0':
        ptr = p;
        return kj::StringPtr(start, p);

      case '\r': {
        char* end = p++;
        if (*p == '\n') ++p;

        if (*p == ' ' || *p == '\t') {
          // Whoa, continuation line. These are deprecated, but historically a line starting with
          // a space was treated as a continuation of the previous line. The behavior should be
          // the same as if the \r\n were replaced with spaces, so let's do that here to prevent
          // confusion later.
          if (sawFolding != nullptr) *sawFolding = true;
          *end = ' ';
          p[-1] = ' ';
          break;
        }

        ptr = p;
        *end = '\0';
        return kj::StringPtr(start, end);
      }

      case '\n': {
        char* end = p++;

        if (*p == ' ' || *p == '\t') {
          // Whoa, continuation line. These are deprecated, but historically a line starting with
          // a space was treated as a continuation of the previous line. The behavior should be
          // the same as if the \n were replaced with spaces, so let's do that here to prevent
          // confusion later.
          if (sawFolding != nullptr) *sawFolding = true;
          *end = ' ';
          break;
        }

        ptr = p;
        *end = '\0';
        return kj::StringPtr(start, end);
      }

      default:
        ++p;
        break;
    }
  }
}

static kj::Maybe<kj::StringPtr> consumeHeaderName(char*& ptr) {
  // Do NOT skip spaces before the header name. Leading spaces indicate a continuation line; they
  // should have been handled in consumeLine().
  char* p = ptr;

  char* start = p;
  while (HTTP_HEADER_NAME_CHARS.contains(*p)) ++p;
  char* end = p;

  // Note: We intentionally do NOT skip whitespace between the header name and the colon. RFC 9112
  // section 5.1 requires that no whitespace appear there, and that a message with such whitespace
  // be rejected with 400 (Bad Request). Historically some HTTP implementations treated the
  // trailing whitespace as part of the header name, which -- if a message passed through both such
  // an implementation and a lenient one -- could lead to HTTP desync / request smuggling.

  if (end == start || *p != ':') return kj::none;
  ++p;

  p = skipSpace(p);

  *end = '\0';
  ptr = p;
  return kj::StringPtr(start, end);
}

static char* trimHeaderEnding(kj::ArrayPtr<char> content) {
  // Trim off the trailing \r\n from a header blob.

  if (content.size() < 2) return nullptr;

  // Remove trailing \r\n\r\n and replace with \0 sentinel char.
  char* end = content.end();

  if (end[-1] != '\n') return nullptr;
  --end;
  if (end[-1] == '\r') --end;
  *end = '\0';

  return end;
}

HttpHeaders::RequestOrProtocolError HttpHeaders::tryParseRequest(
    kj::ArrayPtr<char> content, bool allowOtherMethods) {
  KJ_SWITCH_ONEOF(tryParseRequestOrConnect(content, allowOtherMethods)) {
    KJ_CASE_ONEOF(request, Request) {
      return kj::mv(request);
    }
    KJ_CASE_ONEOF(error, ProtocolError) {
      return kj::mv(error);
    }
    KJ_CASE_ONEOF(connect, ConnectRequest) {
      return ProtocolError { 501, "Not Implemented",
          "Unrecognized request method.", content };
    }
  }
  KJ_UNREACHABLE;
}

static kj::OneOf<HttpHeaders::Request, HttpHeaders::ConnectRequest> requestOrConnect(
    HttpMethod method, kj::StringPtr target) {
  if (method == HttpMethod::CONNECT) {
    return HttpHeaders::ConnectRequest { target };
  } else {
    return HttpHeaders::Request { method, target };
  }
}

HttpHeaders::RequestConnectOrProtocolError HttpHeaders::tryParseRequestOrConnect(
    kj::ArrayPtr<char> content, bool allowOtherMethods) {
  char* end = trimHeaderEnding(content);
  if (end == nullptr) {
    return ProtocolError { 400, "Bad Request",
        "Request headers have no terminal newline.", content };
  }

  char* ptr = content.begin();

  HttpHeaders::RequestConnectOrProtocolError result;

  kj::ArrayPtr<const char> rest(ptr, end);
  KJ_IF_SOME(method, consumeHttpMethod(rest, allowOtherMethods)) {
    ptr += rest.begin() - ptr;
    if (*ptr != ' ' && *ptr != '\t') {
      return ProtocolError { 501, "Not Implemented",
          "Unrecognized request method.", content };
    }
    ++ptr;

    kj::Maybe<StringPtr> path;
    KJ_IF_SOME(p, consumeWord(ptr)) {
      path = p;
    } else {
      return ProtocolError { 400, "Bad Request",
          "Invalid request line.", content };
    }

    result = requestOrConnect(method, KJ_ASSERT_NONNULL(path));
  } else {
    return ProtocolError { 501, "Not Implemented",
        "Unrecognized request method.", content };
  }

  // Ignore rest of line. Don't care about "HTTP/1.1" or whatever.
  consumeLine(ptr, nullptr, end);

  if (!parseHeaders(ptr, end)) {
    return ProtocolError { 400, "Bad Request",
        "The headers sent by your client are not valid.", content };
  }

  return result;
}

HttpHeaders::ResponseOrProtocolError HttpHeaders::tryParseResponse(kj::ArrayPtr<char> content) {
  char* end = trimHeaderEnding(content);
  if (end == nullptr) {
    return ProtocolError { 502, "Bad Gateway",
        "Response headers have no terminal newline.", content };
  }

  char* ptr = content.begin();

  HttpHeaders::Response response;

  KJ_IF_SOME(version, consumeWord(ptr)) {
    if (!version.startsWith("HTTP/")) {
      return ProtocolError { 502, "Bad Gateway",
          "Invalid response status line (invalid protocol).", content };
    }
  } else {
    return ProtocolError { 502, "Bad Gateway",
        "Invalid response status line (no spaces).", content };
  }

  KJ_IF_SOME(code, consumeNumber(ptr)) {
    response.statusCode = code;
  } else {
    return ProtocolError { 502, "Bad Gateway",
        "Invalid response status line (invalid status code).", content };
  }

  response.statusText = consumeLine(ptr);

  if (!parseHeaders(ptr, end)) {
    return ProtocolError { 502, "Bad Gateway",
        "The headers sent by the server are not valid.", content };
  }

  return response;
}

bool HttpHeaders::tryParse(kj::ArrayPtr<char> content) {
  char* end = trimHeaderEnding(content);
  if (end == nullptr) return false;

  char* ptr = content.begin();
  return parseHeaders(ptr, end);
}

bool HttpHeaders::parseHeaders(char* ptr, char* end) {
  while (*ptr != '\0') {
    KJ_IF_SOME(name, consumeHeaderName(ptr)) {
      bool sawFolding = false;
      kj::StringPtr line = consumeLine(ptr, &sawFolding, end);
      if (sawFolding) {
        // Obsolete line folding (a continuation line beginning with whitespace). RFC 9112 section
        // 7.1.4 says a server MUST either reject such a message with 400 (Bad Request) or replace
        // the folding with spaces. Folding is never used legitimately and has historically been a
        // source of HTTP desync, so we reject.
        return false;
      }
      addNoCheck(name, line);
    } else {
      return false;
    }
  }

  return ptr == end;
}

// -----------------------------------------------------------------------------

kj::String HttpHeaders::serializeRequest(
    HttpMethod method, kj::StringPtr url,
    kj::ArrayPtr<const kj::StringPtr> connectionHeaders) const {
  requireValidRequestUrl(url);
  return serialize(kj::toCharSequence(method), url, "HTTP/1.1"_kj, connectionHeaders);
}

kj::String HttpHeaders::serializeConnectRequest(
    kj::StringPtr authority,
    kj::ArrayPtr<const kj::StringPtr> connectionHeaders) const {
  return serializeRequest(HttpMethod::CONNECT, authority, connectionHeaders);
}

kj::String HttpHeaders::serializeResponse(
    uint statusCode, kj::StringPtr statusText,
    kj::ArrayPtr<const kj::StringPtr> connectionHeaders) const {
  requireValidStatusText(statusText);

  auto statusCodeStr = kj::toCharSequence(statusCode);

  return serialize("HTTP/1.1"_kj, statusCodeStr, statusText, connectionHeaders);
}

kj::String HttpHeaders::serialize(kj::ArrayPtr<const char> word1,
                                  kj::ArrayPtr<const char> word2,
                                  kj::ArrayPtr<const char> word3,
                                  kj::ArrayPtr<const kj::StringPtr> connectionHeaders) const {
  const kj::StringPtr space = " ";
  const kj::StringPtr newline = "\r\n";
  const kj::StringPtr colon = ": ";

  size_t size = 2;  // final \r\n
  if (word1 != nullptr) {
    size += word1.size() + word2.size() + word3.size() + 4;
  }
  KJ_ASSERT(connectionHeaders.size() <= table->idCount());
  // The connection headers stand in for the first ids' values; the set ones follow.
  auto forEachValue = [&](auto&& func) {
    for (auto i: kj::indices(connectionHeaders)) {
      if (connectionHeaders[i] != nullptr) {
        func(static_cast<uint>(i), connectionHeaders[i]);
      }
    }
    forEachIndexed([&](uint id, kj::StringPtr value) {
      if (id >= connectionHeaders.size()) {
        func(id, value);
      }
    });
  };
  forEachValue([&](uint i, kj::StringPtr value) {
    size += table->idToString(HttpHeaderId(table, i)).size() + value.size() + 4;
  });
  forEachUnindexed([&](const Header& header) {
    size += header.name.size() + header.value.size() + 4;
  });

  String result = heapString(size);
  char* ptr = result.begin();

  if (word1 != nullptr) {
    ptr = kj::_::fill(ptr, word1, space, word2, space, word3, newline);
  }
  forEachValue([&](uint i, kj::StringPtr value) {
    ptr = kj::_::fill(ptr, table->idToString(HttpHeaderId(table, i)), colon, value, newline);
  });
  forEachUnindexed([&](const Header& header) {
    ptr = kj::_::fill(ptr, header.name, colon, header.value, newline);
  });
  ptr = kj::_::fill(ptr, newline);

  KJ_ASSERT(ptr == result.end());
  return result;
}

kj::String HttpHeaders::toString() const {
  return serialize(nullptr, nullptr, nullptr, nullptr);
}

// -----------------------------------------------------------------------------


namespace {

// The functions below parse HTTP "ranges specifiers" set in `Range` headers and defined by
// RFC9110 section 14.1: https://www.rfc-editor.org/rfc/rfc9110#section-14.1.
//
// Ranges specifiers consist of a case-insensitive "range unit", followed by an '=', followed by a
// comma separated list of "range specs". We currently only support byte ranges, with a range unit
// of "bytes". A byte range spec can either be:
//
// - An "int range" consisting of an inclusive start index, followed by a '-', and optionally an
//   inclusive end index (e.g. "2-5", "7-7", "9-"). Satisfiable if the start index is less than
//   the content length. Note the end index defaults to, and is clamped to the content length.
// - A "suffix range" consisting of a '-', followed by a suffix length (e.g. "-5"). Satisfiable
//   if the suffix length is not 0. Note the suffix length is clamped to the content length.
//
// A full ranges specifier might look something like "bytes=2-4,-1", which requests bytes 2 through
// 4, and the last byte.
//
// A range spec is invalid if it doesn't match the above structure, or if it is an int range
// with an end index > start index. A ranges specifier is invalid if any of its range specs are.
// A byte ranges specifier is satisfiable if at least one of its range specs are.
//
// `tryParseHttpRangeHeader()` will return an array of satisfiable ranges, unless the ranges
// specifier is invalid.

static bool consumeByteRangeUnit(const char*& ptr) {
  const char* p = ptr;
  p = skipSpace(p);

  // Match case-insensitive "bytes"
  if (*p != 'b' && *p != 'B') return false;
  if (*(++p) != 'y' && *p != 'Y') return false;
  if (*(++p) != 't' && *p != 'T') return false;
  if (*(++p) != 'e' && *p != 'E') return false;
  if (*(++p) != 's' && *p != 'S') return false;
  ++p;

  p = skipSpace(p);
  ptr = p;
  return true;
}

static kj::Maybe<HttpByteRange> consumeIntRange(const char*& ptr, uint64_t contentLength) {
  const char* p = ptr;
  p = skipSpace(p);
  uint64_t firstPos;
  KJ_IF_SOME(n, consumeNumber64(p)) {
    firstPos = n;
  } else {
    return kj::none;
  }
  p = skipSpace(p);
  if (*(p++) != '-') return kj::none;
  p = skipSpace(p);
  auto maybeLastPos = consumeNumber64(p);
  p = skipSpace(p);

  KJ_IF_SOME(lastPos, maybeLastPos) {
    // "An int-range is invalid if the last-pos value is present and less than the first-pos"
    if (firstPos > lastPos) return kj::none;
    // "if the value is greater than or equal to the current length of the representation data
    // ... interpreted as the remainder of the representation"
    if (lastPos >= contentLength) lastPos = contentLength - 1;
    ptr = p;
    return HttpByteRange { firstPos, lastPos };
  } else {
    // "if the last-pos value is absent ... interpreted as the remainder of the representation"
    ptr = p;
    return HttpByteRange { firstPos, contentLength - 1 };
  }
}

static kj::Maybe<HttpByteRange> consumeSuffixRange(const char*& ptr, uint64_t contentLength) {
  const char* p = ptr;
  p = skipSpace(p);
  if (*(p++) != '-') return kj::none;
  p = skipSpace(p);
  uint64_t suffixLength;
  KJ_IF_SOME(n, consumeNumber64(p)) {
    suffixLength = n;
  } else {
    return kj::none;
  }
  p = skipSpace(p);

  ptr = p;
  if (suffixLength >= contentLength) {
    // "if the selected representation is shorter than the specified suffix-length, the entire
    // representation is used"
    return HttpByteRange { 0, contentLength - 1 };
  } else {
    return HttpByteRange { contentLength - suffixLength, contentLength - 1 };
  }
}

static kj::Maybe<HttpByteRange> consumeRangeSpec(const char*& ptr, uint64_t contentLength) {
  KJ_IF_SOME(range, consumeIntRange(ptr, contentLength)) {
    return range;
  } else {
    // If we failed to consume an int range, try consume a suffix range instead
    return consumeSuffixRange(ptr, contentLength);
  }
}

}  // namespace

kj::String KJ_STRINGIFY(HttpByteRange range) {
  return kj::str(range.start, "-", range.end);
}

HttpRanges tryParseHttpRangeHeader(kj::ArrayPtr<const char> value, uint64_t contentLength) {
  const char* p = value.begin();
  if (!consumeByteRangeUnit(p)) return HttpUnsatisfiableRange {};
  if (*(p++) != '=') return HttpUnsatisfiableRange {};

  auto fullRange = false;
  kj::Vector<HttpByteRange> satisfiableRanges;
  do {
    KJ_IF_SOME(range, consumeRangeSpec(p, contentLength)) {
      // Don't record more ranges if we've already recorded a full range
      if (!fullRange && range.start <= range.end) {
        if (range.start == 0 && range.end == contentLength - 1) {
          // A range evaluated to the full range, but still need to check rest are valid
          fullRange = true;
        } else {
          // "a valid bytes range-spec is satisfiable if it is either:
          // - an int-range with a first-pos that is less than the current length of the selected
          //   representation or
          // - a suffix-range with a non-zero suffix-length"
          satisfiableRanges.add(range);
        }
      }
    } else {
      // If we failed to parse a range, the whole range specification is invalid
      return HttpUnsatisfiableRange {};
    }
  } while (*(p++) == ',');

  if ((--p) != value.end()) return HttpUnsatisfiableRange {};
  if (fullRange) return HttpEverythingRange {};
  // "A valid ranges-specifier is "satisfiable" if it contains at least one range-spec that is
  // satisfiable"
  if (satisfiableRanges.size() == 0) return HttpUnsatisfiableRange {};
  return satisfiableRanges.releaseAsArray();
}

// =======================================================================================

namespace {

template <typename Subclass>
class WrappableStreamMixin {
  // Both HttpInputStreamImpl and HttpOutputStream are commonly wrapped by a class that implements
  // a particular type of body stream, such as a chunked body or a fixed-length body. That wrapper
  // stream is passed back to the application to represent the specific request/response body, but
  // the inner stream is associated with the connection and can be reused several times.
  //
  // It's easy for applications to screw up and hold on to a body stream beyond the lifetime of the
  // underlying connection stream. This used to lead to UAF. This mixin class implements behavior
  // that detached the wrapper if it outlives the wrapped stream, so that we log errors and

public:
  WrappableStreamMixin() = default;
  WrappableStreamMixin(WrappableStreamMixin&& other) {
    // This constructor is only needed by HttpServer::Connection::makeHttpInput() which constructs
    // a new stream and returns it. Technically the constructor will always be elided anyway.
    KJ_REQUIRE(other.currentWrapper == nullptr, "can't move a wrappable object that has wrappers!");
  }
  KJ_DISALLOW_COPY(WrappableStreamMixin);

  ~WrappableStreamMixin() noexcept(false) {
    KJ_IF_SOME(w, currentWrapper) {
      KJ_LOG(ERROR, "HTTP connection destroyed while HTTP body streams still exist",
          kj::getStackTrace());
      w = kj::none;
    }
  }

  void setCurrentWrapper(kj::Maybe<Subclass&>& weakRef) {
    // Tracks the current `HttpEntityBodyReader` instance which is wrapping this stream. There can
    // be only one wrapper at a time, and the wrapper must be destroyed before the underlying HTTP
    // connection is torn down. The purpose of tracking the wrapper here is to detect when these
    // rules are violated by apps, and log an error instead of going UB.
    //
    // `weakRef` is the wrapper's pointer to this object. If the underlying stream is destroyed
    // before the wrapper, then `weakRef` will be nulled out.

    // The API should prevent an app from obtaining multiple wrappers with the same backing stream.
    KJ_ASSERT(currentWrapper == kj::none,
        "bug in KJ HTTP: only one HTTP stream wrapper can exist at a time");

    currentWrapper = weakRef;
    weakRef = static_cast<Subclass&>(*this);
  }

  void unsetCurrentWrapper(kj::Maybe<Subclass&>& weakRef) {
    auto& current = KJ_ASSERT_NONNULL(currentWrapper);
    KJ_ASSERT(&current == &weakRef,
        "bug in KJ HTTP: unsetCurrentWrapper() passed the wrong wrapper");
    weakRef = kj::none;
    currentWrapper = kj::none;
  }

private:
  kj::Maybe<kj::Maybe<Subclass&>&> currentWrapper;
};

// =======================================================================================

static constexpr size_t MIN_BUFFER = 4096;
static constexpr size_t MAX_BUFFER = 128 * 1024;
static constexpr size_t MAX_CHUNK_HEADER_SIZE = 32;

class HttpInputStreamImpl final: public HttpInputStream,
                                 public WrappableStreamMixin<HttpInputStreamImpl> {
public:
  explicit HttpInputStreamImpl(AsyncInputStream& inner, const HttpHeaderTable& table,
      size_t maxBuffer = MAX_BUFFER)
      : inner(inner), headerBuffer(kj::heapArray<char>(MIN_BUFFER)), maxBuffer(maxBuffer),
        headers(table) {
  }

  explicit HttpInputStreamImpl(AsyncInputStream& inner,
      kj::Array<char> headerBufferParam,
      kj::ArrayPtr<char> leftoverParam,
      HttpMethod method,
      kj::StringPtr url,
      HttpHeaders headers,
      size_t maxBuffer)
      : inner(inner),
        headerBuffer(kj::mv(headerBufferParam)),
        maxBuffer(maxBuffer),
        // Initialize `messageHeaderEnd` to a safe value, we'll adjust it below.
        messageHeaderEnd(leftoverParam.begin() - headerBuffer.begin()),
        leftover(leftoverParam),
        headers(kj::mv(headers)),
        resumingRequest(requestOrConnect(method, url)) {
    // Constructor used for resuming a SuspendedRequest.

    // We expect headerBuffer to look like this:
    //   <method> <url> <headers> [CR] LF <leftover>
    // We initialized `messageHeaderEnd` to the beginning of `leftover`, but we want to point it at
    // the CR (or LF if there's no CR).
    KJ_REQUIRE(messageHeaderEnd >= 2 && leftover.end() <= headerBuffer.end(),
        "invalid SuspendedRequest - leftover buffer not where it should be");
    KJ_REQUIRE(leftover.begin()[-1] == '\n', "invalid SuspendedRequest - missing LF");
    messageHeaderEnd -= 1 + (leftover.begin()[-2] == '\r');

    // We're in the middle of a message, so set up our state as such. Note that the only way to
    // resume a SuspendedRequest is via an HttpServer, but HttpServers never call
    // `awaitNextMessage()` before fully reading request bodies, meaning we expect that
    // `messageReadQueue` will never be used.
    ++pendingMessageCount;
    auto paf = kj::newPromiseAndFulfiller<void>();
    onMessageDone = kj::mv(paf.fulfiller);
    messageReadQueue = kj::mv(paf.promise);
  }

  bool canReuse() {
    return !broken && pendingMessageCount == 0;
  }

  void setAllowOtherMethods(bool allow) {
    allowOtherMethods = allow;
  }

  bool canSuspend() {
    // We are at a suspendable point if we've parsed the headers, but haven't consumed anything
    // beyond that.
    //
    // TODO(cleanup): This is a silly check; we need a more defined way to track the state of the
    //   stream.
    bool messageHeaderEndLooksRight =
        (leftover.begin() - (headerBuffer.begin() + messageHeaderEnd) == 2 &&
            leftover.begin()[-1] == '\n' && leftover.begin()[-2] == '\r')
        || (leftover.begin() - (headerBuffer.begin() + messageHeaderEnd) == 1 &&
            leftover.begin()[-1] == '\n');

    return !broken && headerBuffer.size() > 0 && messageHeaderEndLooksRight;
  }

  // ---------------------------------------------------------------------------
  // public interface

  kj::Promise<Request> readRequest() override {
    auto requestOrProtocolError = co_await readRequestHeaders();
    auto request = KJ_REQUIRE_NONNULL(
        requestOrProtocolError.tryGet<HttpHeaders::Request>(), "bad request");
    auto body = getEntityBody(HttpInputStreamImpl::REQUEST, request.method, 0, headers);

    co_return { request.method, request.url, headers, kj::mv(body) };
  }

  kj::Promise<kj::OneOf<Request, Connect>> readRequestAllowingConnect() override {
    auto requestOrProtocolError = co_await readRequestHeaders();
    KJ_SWITCH_ONEOF(requestOrProtocolError) {
      KJ_CASE_ONEOF(request, HttpHeaders::Request) {
        auto body = getEntityBody(HttpInputStreamImpl::REQUEST, request.method, 0, headers);
        co_return HttpInputStream::Request { request.method, request.url, headers, kj::mv(body) };
      }
      KJ_CASE_ONEOF(request, HttpHeaders::ConnectRequest) {
        auto body = getEntityBody(HttpInputStreamImpl::REQUEST, HttpMethod::CONNECT, 0, headers);
        co_return HttpInputStream::Connect { request.authority, headers, kj::mv(body) };
      }
      KJ_CASE_ONEOF(error, HttpHeaders::ProtocolError) {
        KJ_FAIL_REQUIRE("bad request");
      }
    }
    KJ_UNREACHABLE;
  }

  kj::Promise<Response> readResponse(HttpMethod requestMethod) override {
    auto responseOrProtocolError = co_await readResponseHeaders();
    auto response = KJ_REQUIRE_NONNULL(
        responseOrProtocolError.tryGet<HttpHeaders::Response>(), "bad response");
    auto body = getEntityBody(HttpInputStreamImpl::RESPONSE, requestMethod,
                              response.statusCode, headers);

    co_return { response.statusCode, response.statusText, headers, kj::mv(body) };
  }

  kj::Promise<Message> readMessage() override {
    auto textOrError = co_await readMessageHeaders();
    KJ_REQUIRE(textOrError.is<kj::ArrayPtr<char>>(), "bad message");
    auto text = textOrError.get<kj::ArrayPtr<char>>();
    headers.clear();
    KJ_REQUIRE(headers.tryParse(text), "bad message");
    auto body = getEntityBody(HttpInputStreamImpl::RESPONSE, HttpMethod::GET, 0, headers);

    co_return { headers, kj::mv(body) };
  }

  // ---------------------------------------------------------------------------
  // Stream locking: While an entity-body is being read, the body stream "locks" the underlying
  // HTTP stream. Once the entity-body is complete, we can read the next pipelined message.

  void finishRead() {
    // Called when entire request has been read.

    KJ_REQUIRE_NONNULL(onMessageDone)->fulfill();
    onMessageDone = kj::none;
    --pendingMessageCount;
  }

  void abortRead() {
    // Called when a body input stream was destroyed without reading to the end.

    KJ_REQUIRE_NONNULL(onMessageDone)->reject(KJ_EXCEPTION(FAILED,
        "application did not finish reading previous HTTP response body",
        "can't read next pipelined request/response"));
    onMessageDone = kj::none;
    broken = true;
  }

  // ---------------------------------------------------------------------------

  kj::Promise<bool> awaitNextMessage() override {
    // Waits until more data is available, but doesn't consume it. Returns false on EOF.
    //
    // Used on the server after a request is handled, to check for pipelined requests.
    //
    // Used on the client to detect when idle connections are closed from the server end. (In this
    // case, the promise always returns false or is canceled.)

    if (resumingRequest != kj::none) {
      // We're resuming a request, so report that we have a message.
      co_return true;
    }

    if (onMessageDone != kj::none) {
      // We're still working on reading the previous body.
      auto fork = messageReadQueue.fork();
      messageReadQueue = fork.addBranch();
      co_await fork;
    }

    for (;;) {
      snarfBufferedLineBreak();

      if (!lineBreakBeforeNextHeader && leftover != nullptr) {
        co_return true;
      }

      auto amount = co_await inner.tryRead(headerBuffer.begin(), 1, headerBuffer.size());
      if (amount == 0) {
        co_return false;
      }

      leftover = headerBuffer.first(amount);
    }
  }

  bool isCleanDrain() {
    // Returns whether we can cleanly drain the stream at this point.
    if (onMessageDone != kj::none) return false;
    snarfBufferedLineBreak();
    return !lineBreakBeforeNextHeader && leftover == nullptr;
  }

  kj::Promise<kj::OneOf<kj::ArrayPtr<char>, HttpHeaders::ProtocolError>> readMessageHeaders() {
    ++pendingMessageCount;
    auto paf = kj::newPromiseAndFulfiller<void>();

    auto nextMessageReady = kj::mv(messageReadQueue);
    messageReadQueue = kj::mv(paf.promise);

    co_await nextMessageReady;
    onMessageDone = kj::mv(paf.fulfiller);

    co_return co_await readHeader(HeaderType::MESSAGE, 0, 0);
  }

  kj::Promise<kj::OneOf<uint64_t, HttpHeaders::ProtocolError>> readChunkHeader() {
    KJ_REQUIRE(onMessageDone != kj::none);

    // We use the portion of the header after the end of message headers.
    auto textOrError = co_await readHeader(HeaderType::CHUNK, messageHeaderEnd, messageHeaderEnd);

    KJ_SWITCH_ONEOF(textOrError) {
      KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
        co_return protocolError;
      }
      KJ_CASE_ONEOF(text, kj::ArrayPtr<char>) {
        KJ_REQUIRE(text.size() > 0);

        uint64_t value = 0;
        for (char c: text) {
          uint64_t digit;
          if ('0' <= c && c <= '9') {
            digit = c - '0';
          } else if ('a' <= c && c <= 'f') {
            digit = c - 'a' + 10;
          } else if ('A' <= c && c <= 'F') {
            digit = c - 'A' + 10;
          } else {
            KJ_FAIL_REQUIRE("invalid HTTP chunk size", text, text.asBytes());
          }
          KJ_REQUIRE(value <= (uint64_t(kj::maxValue) >> 4),
              "HTTP chunk size overflow", text, text.asBytes());
          value = value * 16 + digit;
        }

        co_return value;
      }
    }

    KJ_UNREACHABLE;
  }

  inline kj::Promise<HttpHeaders::RequestConnectOrProtocolError> readRequestHeaders() {
    KJ_IF_SOME(resuming, resumingRequest) {
      KJ_DEFER(resumingRequest = kj::none);
      co_return HttpHeaders::RequestConnectOrProtocolError(resuming);
    }

    auto textOrError = co_await readMessageHeaders();
    KJ_SWITCH_ONEOF(textOrError) {
      KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
        co_return protocolError;
      }
      KJ_CASE_ONEOF(text, kj::ArrayPtr<char>) {
        headers.clear();
        co_return headers.tryParseRequestOrConnect(text, allowOtherMethods);
      }
    }

    KJ_UNREACHABLE;
  }

  inline kj::Promise<HttpHeaders::ResponseOrProtocolError> readResponseHeaders() {
    // Note: readResponseHeaders() could be called multiple times concurrently when pipelining
    //   requests. readMessageHeaders() will serialize these, but it's important not to mess with
    //   state (like calling headers.clear()) before said serialization has taken place.
    auto headersOrError = co_await readMessageHeaders();
    KJ_SWITCH_ONEOF(headersOrError) {
      KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
        co_return protocolError;
      }
      KJ_CASE_ONEOF(text, kj::ArrayPtr<char>) {
        headers.clear();
        co_return headers.tryParseResponse(text);
      }
    }

    KJ_UNREACHABLE;
  }

  inline const HttpHeaders& getHeaders() const { return headers; }

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) {
    // Read message body data.

    KJ_REQUIRE(onMessageDone != kj::none);

    if (leftover == nullptr) {
      // No leftovers. Forward directly to inner stream.
      co_return co_await inner.tryRead(buffer, minBytes, maxBytes);
    } else if (leftover.size() >= maxBytes) {
      // Didn't even read the entire leftover buffer.
      memcpy(buffer, leftover.begin(), maxBytes);
      leftover = leftover.slice(maxBytes, leftover.size());
      co_return maxBytes;
    } else {
      // Read the entire leftover buffer, plus some.
      memcpy(buffer, leftover.begin(), leftover.size());
      size_t copied = leftover.size();
      leftover = nullptr;
      if (copied >= minBytes) {
        // Got enough to stop here.
        co_return copied;
      } else {
        // Read the rest from the underlying stream.
        auto n = co_await inner.tryRead(reinterpret_cast<byte*>(buffer) + copied,
                             minBytes - copied, maxBytes - copied);
        co_return n + copied;
      }
    }
  }

  Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) {
    KJ_REQUIRE(onMessageDone != kj::none);

    if (leftover == nullptr) {
      // No leftovers. Forward directly to inner stream.
      co_return co_await inner.pumpTo(output, amount);
    } else if (leftover.size() >= amount) {
      // Didn't even read the entire leftover buffer.
      co_await output.write(leftover.first(amount).asBytes());
      leftover = leftover.slice(amount, leftover.size());
      co_return amount;
    } else {
      // Read the entire leftover buffer, plus some.
      co_await output.write(leftover.asBytes());
      size_t firstWrite = leftover.size();
      leftover = nullptr;

      auto rest = co_await inner.pumpTo(output, amount - firstWrite);
      co_return firstWrite + rest;
    }
  }

  enum RequestOrResponse {
    REQUEST,
    RESPONSE
  };

  kj::Own<kj::AsyncInputStream> getEntityBody(
      RequestOrResponse type,
      HttpMethod method,
      uint statusCode,
      const kj::HttpHeaders& headers);

  struct ReleasedBuffer {
    kj::Array<byte> buffer;
    kj::ArrayPtr<byte> leftover;
  };

  // Used when suspending a request, or when switching protocols (e.g. WebSocket, CONNENCT).
  // HttpinputStream can no longer be used after this.
  ReleasedBuffer releaseBuffer() {
    kj::ArrayPtr<char> releasedLeftover(kj::mv(leftover));
    return ReleasedBuffer { headerBuffer.releaseAsBytes(), releasedLeftover.asBytes() };
  }

  // Used when suspending a request. HttpinputStream can no longer be used after this.
  kj::HttpHeaders releaseHeaders() {
    return kj::mv(headers);
  }

  kj::Promise<void> discard(AsyncOutputStream &output, size_t maxBytes) {
    // Used to read and discard the input during error handling.
    return inner.pumpTo(output, maxBytes).ignoreResult();
  }

private:
  AsyncInputStream& inner;
  kj::Array<char> headerBuffer;
  size_t maxBuffer;

  size_t messageHeaderEnd = 0;
  // Position in headerBuffer where the message headers end -- further buffer space can
  // be used for chunk headers.

  kj::ArrayPtr<char> leftover;
  // Data in headerBuffer that comes immediately after the header content, if any.

  HttpHeaders headers;
  // Parsed headers, after a call to parseAwaited*().

  kj::Maybe<kj::OneOf<HttpHeaders::Request, HttpHeaders::ConnectRequest>> resumingRequest;
  // Non-null if we're resuming a SuspendedRequest.

  bool allowOtherMethods = false;
  // Whether request methods not listed in KJ_HTTP_FOR_EACH_METHOD are accepted.

  bool lineBreakBeforeNextHeader = false;
  // If true, the next await should expect to start with a spurious '\n' or '\r\n'. This happens
  // as a side-effect of HTTP chunked encoding, where such a newline is added to the end of each
  // chunk, for no good reason.

  bool broken = false;
  // Becomes true if the caller failed to read the whole entity-body before closing the stream.

  uint pendingMessageCount = 0;
  // Number of reads we have queued up.

  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> onMessageDone;
  // Fulfill once the current message has been completely read. Unblocks reading of the next
  // message headers.
  //
  // Note this should be declared before `messageReadQueue`, because the promise in
  // `messageReadQueue` may be waiting for `onMessageDone` to be fulfilled. If the whole object
  // is torn down early, then the fulfiller ends up being deleted while a listener still exists,
  // which causes various stack tracing for exception-handling purposes to be performed, only to
  // be thrown away as the listener is immediately canceled thereafter. To avoid this wasted work,
  // we want the listener to be canceled first.

  kj::Promise<void> messageReadQueue = kj::READY_NOW;
  // Resolves when all previous HTTP messages have completed, allowing the next pipelined message
  // to be read.

  enum class HeaderType {
    MESSAGE,
    CHUNK
  };

  void growHeaderBuffer() {
    // Double the buffer, but stop at maxBuffer.
    auto newBuffer = kj::heapArray<char>(kj::min(headerBuffer.size() * 2, maxBuffer));
    memcpy(newBuffer.begin(), headerBuffer.begin(), headerBuffer.size());

    // A non-empty leftover is consumed and cleared before we get here. An empty leftover may still
    // retain headerBuffer's debug pointer counter, but its position is obsolete now that we're
    // reading the next header.
    leftover = nullptr;
    headerBuffer = kj::mv(newBuffer);
  }

  static HttpHeaders::ProtocolError headerTooLargeError() {
    return HttpHeaders::ProtocolError {
        .statusCode = 431,
        .statusMessage = "Request Header Fields Too Large",
        .description = "header too large.",
        .rawContent = nullptr };
  }

  kj::Promise<kj::OneOf<kj::ArrayPtr<char>, HttpHeaders::ProtocolError>> readHeader(
      HeaderType type, size_t bufferStart, size_t bufferEnd) {
    // Reads the HTTP message header or a chunk header (as in transfer-encoding chunked) and
    // returns the buffer slice containing it.
    //
    // The main source of complication here is that we want to end up with one continuous buffer
    // containing the result, and that the input is delimited by newlines rather than by an upfront
    // length.

    for (;;) {
      kj::Promise<size_t> readPromise = nullptr;

      // Figure out where we're reading from.
      if (leftover != nullptr) {
        // Some data is still left over from the previous message, so start with that.

        // This can only happen if this is the initial run through the loop.
        KJ_ASSERT(bufferStart == bufferEnd);

        // OK, set bufferStart and bufferEnd to both point to the start of the leftover, and then
        // fake a read promise as if we read the bytes from the leftover.
        bufferStart = leftover.begin() - headerBuffer.begin();
        bufferEnd = bufferStart;
        readPromise = leftover.size();
        leftover = nullptr;
      } else {
        // Need to read more data from the underlying stream.

        if (bufferEnd == headerBuffer.size()) {
          // Out of buffer space.

          // Maybe we can move bufferStart backwards to make more space at the end?
          size_t minStart = type == HeaderType::MESSAGE ? 0 : messageHeaderEnd;

          if (bufferStart > minStart) {
            // Move to make space.
            memmove(headerBuffer.begin() + minStart, headerBuffer.begin() + bufferStart,
                    bufferEnd - bufferStart);
            bufferEnd = bufferEnd - bufferStart + minStart;
            bufferStart = minStart;
          } else {
            // Really out of buffer space. Grow the buffer.
            if (type != HeaderType::MESSAGE) {
              // Can't grow because we'd invalidate the HTTP headers.
              kj::throwException(KJ_EXCEPTION(FAILED, "invalid HTTP chunk size"));
            }
            if (headerBuffer.size() >= maxBuffer) {
              co_return headerTooLargeError();
            }
            growHeaderBuffer();
          }
        }

        // How many bytes will we read?
        size_t maxBytes = headerBuffer.size() - bufferEnd;

        if (type == HeaderType::CHUNK) {
          // Roughly limit the amount of data we read to MAX_CHUNK_HEADER_SIZE.
          // TODO(perf): This is mainly to avoid copying a lot of body data into our buffer just to
          //   copy it again when it is read. But maybe the copy would be cheaper than overhead of
          //   extra event loop turns?
          KJ_REQUIRE(bufferEnd - bufferStart <= MAX_CHUNK_HEADER_SIZE, "invalid HTTP chunk size");
          maxBytes = kj::min(maxBytes, MAX_CHUNK_HEADER_SIZE);
        }

        readPromise = inner.read(headerBuffer.slice(bufferEnd).first(maxBytes).asBytes(), 1);
      }

      auto amount = co_await readPromise;

      if (lineBreakBeforeNextHeader) {
        // Hackily deal with expected leading line break.
        if (bufferEnd == bufferStart && headerBuffer[bufferEnd] == '\r') {
          ++bufferEnd;
          --amount;
        }

        if (amount > 0 && headerBuffer[bufferEnd] == '\n') {
          lineBreakBeforeNextHeader = false;
          ++bufferEnd;
          --amount;

          // Cut the leading line break out of the buffer entirely.
          bufferStart = bufferEnd;
        }

        if (amount == 0) {
          continue;
        }
      }

      size_t pos = bufferEnd;
      size_t newEnd = pos + amount;

      for (;;) {
        // Search for next newline.
        char* nl = reinterpret_cast<char*>(
            memchr(headerBuffer.begin() + pos, '\n', newEnd - pos));
        if (nl == nullptr) {
          // No newline found. Wait for more data.
          bufferEnd = newEnd;
          break;
        }

        // Is this newline which we found the last of the header? For a chunk header, always. For
        // a message header, we search for two newlines in a row. We accept either "\r\n" or just
        // "\n" as a newline sequence (though the standard requires "\r\n").
        if (type == HeaderType::CHUNK ||
            (nl - headerBuffer.begin() >= 4 &&
             ((nl[-1] == '\r' && nl[-2] == '\n') || (nl[-1] == '\n')))) {
          // OK, we've got all the data!

          size_t endIndex = nl + 1 - headerBuffer.begin();
          size_t leftoverStart = endIndex;

          // Strip off the last newline from end.
          endIndex -= 1 + (nl[-1] == '\r');

          if (type == HeaderType::MESSAGE) {
            if (headerBuffer.size() - leftoverStart < MAX_CHUNK_HEADER_SIZE) {
              // Make room after the head for reading chunk sizes, but don't grow past the limit.
              if (headerBuffer.size() < maxBuffer) {
                growHeaderBuffer();
              }
              if (headerBuffer.size() - leftoverStart < MAX_CHUNK_HEADER_SIZE) {
                co_return headerTooLargeError();
              }
            }
            messageHeaderEnd = endIndex;
          } else {
            // For some reason, HTTP specifies that there will be a line break after each chunk.
            lineBreakBeforeNextHeader = true;
          }

          auto result = headerBuffer.slice(bufferStart, endIndex);
          leftover = headerBuffer.slice(leftoverStart, newEnd);
          co_return result;
        } else {
          pos = nl - headerBuffer.begin() + 1;
        }
      }

      // If we're here, we broke out of the inner loop because we need to read more data.
    }
  }

  void snarfBufferedLineBreak() {
    // Slightly-crappy code to snarf the expected line break. This will actually eat the leading
    // regex /\r*\n?/.
    while (lineBreakBeforeNextHeader && leftover.size() > 0) {
      if (leftover[0] == '\r') {
        leftover = leftover.slice(1, leftover.size());
      } else if (leftover[0] == '\n') {
        leftover = leftover.slice(1, leftover.size());
        lineBreakBeforeNextHeader = false;
      } else {
        // Err, missing line break, whatever.
        lineBreakBeforeNextHeader = false;
      }
    }
  }
};

// -----------------------------------------------------------------------------

class HttpEntityBodyReader: public kj::AsyncInputStream {
public:
  HttpEntityBodyReader(HttpInputStreamImpl& inner) {
    inner.setCurrentWrapper(weakInner);
  }
  ~HttpEntityBodyReader() noexcept(false) {
    if (!finished) {
      KJ_IF_SOME(inner, weakInner) {
        inner.unsetCurrentWrapper(weakInner);
        inner.abortRead();
      } else {
        // Since we're in a destructor, log an error instead of throwing.
        KJ_LOG(ERROR, "HTTP body input stream outlived underlying connection", kj::getStackTrace());
      }
    }
  }

  Maybe<size_t> tryReadSync(ArrayPtr<byte> buffer, size_t minBytes) override {
    if (finished) {
      // Already reached the end of the entity body; EOF is a valid synchronous answer.
      //
      // Note that if the underlying connection went away (`weakInner` is none but `finished` is
      // false), we return kj::none instead, so that the async path can surface the error.
      return size_t(0);
    }
    return kj::none;
  }

protected:
  HttpInputStreamImpl& getInner() {
    KJ_IF_SOME(i, weakInner) {
      return i;
    } else if (finished) {
      // This is a bug in the implementations in this file, not the app.
      KJ_FAIL_ASSERT("bug in KJ HTTP: tried to access inner stream after it had been released");
    } else {
      KJ_FAIL_REQUIRE("HTTP body input stream outlived underlying connection");
    }
  }

  void doneReading() {
    auto& inner = getInner();
    inner.unsetCurrentWrapper(weakInner);
    finished = true;
    inner.finishRead();
  }

  inline bool alreadyDone() { return weakInner == kj::none; }

private:
  kj::Maybe<HttpInputStreamImpl&> weakInner;
  bool finished = false;
};

class HttpNullEntityReader final: public HttpEntityBodyReader {
  // Stream for an entity-body which is not present. Always returns EOF on read, but tryGetLength()
  // may indicate non-zero in the special case of a response to a HEAD request.

public:
  HttpNullEntityReader(HttpInputStreamImpl& inner, kj::Maybe<uint64_t> length)
      : HttpEntityBodyReader(inner), length(length) {
    // `length` is what to return from tryGetLength(). For a response to a HEAD request, this may
    // be non-zero.
    doneReading();
  }

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return constPromise<size_t, 0>();
  }

  Maybe<uint64_t> tryGetLength() override {
    return length;
  }

private:
  kj::Maybe<uint64_t> length;
};

class HttpConnectionCloseEntityReader final: public HttpEntityBodyReader {
  // Stream which reads until EOF.

public:
  HttpConnectionCloseEntityReader(HttpInputStreamImpl& inner)
      : HttpEntityBodyReader(inner) {}

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    if (alreadyDone()) co_return 0;

    auto amount = co_await getInner().tryRead(buffer, minBytes, maxBytes);
    if (amount < minBytes) {
      doneReading();
    }
    co_return amount;
  }
};

class HttpFixedLengthEntityReader final: public HttpEntityBodyReader {
  // Stream which reads only up to a fixed length from the underlying stream, then emulates EOF.

public:
  HttpFixedLengthEntityReader(HttpInputStreamImpl& inner, size_t length)
      : HttpEntityBodyReader(inner), length(length) {
    if (length == 0) doneReading();
  }

  Maybe<uint64_t> tryGetLength() override {
    return length;
  }

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    KJ_REQUIRE(clean, "can't read more data after a previous read didn't complete");
    clean = false;

    size_t alreadyRead = 0;

    for (;;) {
      if (length == 0) {
        clean = true;
        co_return 0;
      }

      // We have to set minBytes to 1 here so that if we read any data at all, we update our
      // counter immediately, so that we still know where we are in case of cancellation.
      auto amount = co_await getInner().tryRead(buffer, 1, kj::min(maxBytes, length));

      length -= amount;
      if (length > 0) {
        // We haven't reached the end of the entity body yet.
        if (amount == 0) {
          size_t expectedLength = length + alreadyRead;
          kj::throwRecoverableException(KJ_EXCEPTION(
            DISCONNECTED,
            "premature EOF in HTTP entity body; did not reach Content-Length",
            expectedLength,
            alreadyRead
          ));
        } else if (amount < minBytes) {
          // We requested a minimum 1 byte above, but our own caller actually set a larger minimum
          // which has not yet been reached. Keep trying until we reach it.
          buffer = reinterpret_cast<byte*>(buffer) + amount;
          minBytes -= amount;
          maxBytes -= amount;
          alreadyRead += amount;
          continue;
        }
      } else if (length == 0) {
        doneReading();
      }
      clean = true;
      co_return amount + alreadyRead;
    }
  }

  Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) override {
    // SUBTLE: Before we go and implement pumpTo() ourselves, let's try to call
    //   output.tryPumpFrom(). This is not because we think `output` might have some sort of
    //   optimization that recognizes `HttpFixedLengthEntityReader` specifically, but rather
    //   because if `output` never actually gets hooked up to anything, we'd like to avoid marking
    //   ourselves dirty. In particular, if `output` is a PromisedOutputStream or one end of an
    //   `AsyncPipe`, then its `tryPumpFrom()` will return a promise that first waits to find out
    //   where the output will eventually flow to, then calls `input.pumpTo()` to pump directly to
    //   that destination. That call to `pumpTo()` comes right back to *this* object, but with
    //   a new `output`. Eventually, when we get hooked up to a stream whose `tryPumpFrom()`
    //   returns null, THEN we have found our final destination, and we can mark ourselves dirty.
    //
    //   If we don't do this, there are cases where we'll set `clean = false` too soon, even though
    //   the pump ends up being canceled before it actually connects to anything. This in turn
    //   breaks the logic which tries to discard the request body if the app never read it -- we
    //   can't discard the request body if we don't know how much there is to discard, and if
    //   `clean = false` then we must assume we don't know.
    KJ_IF_SOME(promise, output.tryPumpFrom(*this, amount)) {
      return kj::mv(promise);
    } else {
      return pumpToImpl(output, amount);
    }
  }

private:
  size_t length;
  bool clean = true;

  Promise<uint64_t> pumpToImpl(AsyncOutputStream& output, uint64_t amount) {
    KJ_REQUIRE(clean, "can't read more data after a previous read didn't complete");
    clean = false;

    // Clamp to the expected length.
    if (amount > length) amount = length;

    if (amount == 0) {
      clean = true;
      co_return 0;
    }

    auto actual = co_await getInner().pumpTo(output, amount);
    length -= actual;

    if (length == 0) {
      doneReading();
    } else if (actual < amount) {
      // We hit EOF before pumping what was expected, but this means the stream ended prematurely
      // without reaching the expected content-length, so throw an exception instead.
      size_t expectedLength = length + actual;
      kj::throwRecoverableException(KJ_EXCEPTION(
        DISCONNECTED,
        "premature EOF in HTTP entity body; did not reach Content-Length",
        expectedLength,
        actual
      ));
    }

    clean = true;
    co_return actual;
  }
};

class HttpChunkedEntityReader final: public HttpEntityBodyReader {
  // Stream which reads a Transfer-Encoding: Chunked stream.

public:
  HttpChunkedEntityReader(HttpInputStreamImpl& inner)
      : HttpEntityBodyReader(inner) {}

  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    KJ_REQUIRE(clean, "can't read more data after a previous read didn't complete");
    clean = false;

    size_t alreadyRead = 0;

    for (;;) {
      if (alreadyDone()) {
        clean = true;
        co_return alreadyRead;
      } else if (chunkSize == 0) {
        // Read next chunk header.
        auto nextChunkSizeOrError = co_await getInner().readChunkHeader();
        KJ_REQUIRE(nextChunkSizeOrError.is<uint64_t>(), "bad header");
        auto nextChunkSize = nextChunkSizeOrError.get<uint64_t>();
        if (nextChunkSize == 0) {
          doneReading();
        }

        chunkSize = nextChunkSize;
        continue;
      } else {
        // Read current chunk.
        // We have to set minBytes to 1 here so that if we read any data at all, we update our
        // counter immediately, so that we still know where we are in case of cancellation.
        auto amount = co_await getInner().tryRead(buffer, 1, kj::min(maxBytes, chunkSize));

        chunkSize -= amount;
        if (amount == 0) {
          kj::throwRecoverableException(KJ_EXCEPTION(DISCONNECTED, "premature EOF in HTTP chunk"));
        } else if (amount < minBytes) {
          // We requested a minimum 1 byte above, but our own caller actually set a larger minimum
          // which has not yet been reached. Keep trying until we reach it.
          buffer = reinterpret_cast<byte*>(buffer) + amount;
          minBytes -= amount;
          maxBytes -= amount;
          alreadyRead += amount;
          continue;
        }
        clean = true;
        co_return alreadyRead + amount;
      }
    }
  }

private:
  size_t chunkSize = 0;
  bool clean = true;
};

template <char...>
struct FastCaseCmp;

template <char first, char... rest>
struct FastCaseCmp<first, rest...> {
  static constexpr bool apply(const char* actual) {
    return
      ('a' <= first && first <= 'z') || ('A' <= first && first <= 'Z')
        ? (*actual | 0x20) == (first | 0x20) && FastCaseCmp<rest...>::apply(actual + 1)
        : *actual == first && FastCaseCmp<rest...>::apply(actual + 1);
  }
};

template <>
struct FastCaseCmp<> {
  static constexpr bool apply(const char* actual) {
    return *actual == '\0';
  }
};

template <char... chars>
constexpr bool fastCaseCmp(const char* actual) {
  return FastCaseCmp<chars...>::apply(actual);
}

// Tests
static_assert(fastCaseCmp<'f','O','o','B','1'>("FooB1"), "");
static_assert(!fastCaseCmp<'f','O','o','B','2'>("FooB1"), "");
static_assert(!fastCaseCmp<'n','O','o','B','1'>("FooB1"), "");
static_assert(!fastCaseCmp<'f','O','o','B'>("FooB1"), "");
static_assert(!fastCaseCmp<'f','O','o','B','1','a'>("FooB1"), "");

kj::Own<kj::AsyncInputStream> HttpInputStreamImpl::getEntityBody(
    RequestOrResponse type,
    HttpMethod method,
    uint statusCode,
    const kj::HttpHeaders& headers) {
  KJ_REQUIRE(headerBuffer.size() > 0, "Cannot get entity body after header buffer release.");

  auto isHeadRequest = method == HttpMethod::HEAD;
  auto isConnectRequest = method == HttpMethod::CONNECT;

  // Rules to determine how HTTP entity-body is delimited:
  //   https://tools.ietf.org/html/rfc7230#section-3.3.3
  // #1
  if (type == RESPONSE) {
    if (isHeadRequest) {
      // Body elided.
      kj::Maybe<uint64_t> length;
      KJ_IF_SOME(cl, headers.get(HttpHeaderId::CONTENT_LENGTH)) {
        // Validate that the Content-Length is a non-negative integer. Note that strtoull() accepts
        // leading '-' signs and silently converts negative values to large unsigned values, so we
        // must explicitly check for a leading digit.
        char* end;
        uint64_t parsedValue = strtoull(cl.cStr(), &end, 10);
        if (cl[0] >= '0' && cl[0] <= '9' && end > cl.begin() && *end == '\0') {
          length = parsedValue;
        }
        // If invalid, we just leave `length` as kj::none, since the body is elided anyway.
      } else if (headers.get(HttpHeaderId::TRANSFER_ENCODING) == kj::none) {
        // HACK: Neither Content-Length nor Transfer-Encoding header in response to HEAD
        //   request. Propagate this fact with a 0 expected body length.
        length = uint64_t(0);
      }
      return kj::heap<HttpNullEntityReader>(*this, length);
    } else if (isConnectRequest && statusCode >= 200 && statusCode < 300) {
      KJ_FAIL_ASSERT("a CONNECT response with a 2xx status does not have an entity body to get");
    } else if (statusCode == 204 || statusCode == 304) {
      // No body.
      return kj::heap<HttpNullEntityReader>(*this, uint64_t(0));
    }
  }

  // For CONNECT requests messages, we let the rest of the logic play out.
  // We already check before here to ensure that Transfer-Encoding and
  // Content-Length headers are not present in which case the code below
  // does the right thing.

  // #3
  KJ_IF_SOME(te, headers.get(HttpHeaderId::TRANSFER_ENCODING)) {
    // TODO(someday): Support pluggable transfer encodings? Or at least gzip?
    // TODO(someday): Support stacked transfer encodings, e.g. "gzip, chunked".

    // NOTE: #3¶3 is ambiguous about what should happen if Transfer-Encoding and Content-Length are
    //   both present. It says that Transfer-Encoding takes precedence, but also that the request
    //   "ought to be handled as an error", and that proxies "MUST" drop the Content-Length before
    //   forwarding. We ignore the vague "ought to" part and implement the other two. (The
    //   dropping of Content-Length will happen naturally if/when the message is sent back out to
    //   the network.)
    if (fastCaseCmp<'c','h','u','n','k','e','d'>(te.cStr())) {
      // #3¶1
      return kj::heap<HttpChunkedEntityReader>(*this);
    } else if (fastCaseCmp<'c','h','u','n','k','e','d',',',
                      ' ','c','h','u','n','k','e','d'>(te.cStr()) ||
               fastCaseCmp<'c','h','u','n','k','e','d',',',
                      'c','h','u','n','k','e','d'>(te.cStr())) {
      // Handle "chunked, chunked" (with or without space) as equivalent to "chunked"
      // This is technically invalid per HTTP spec, but we treat it as single chunked encoding
      // to avoid breaking compatibility with misconfigured clients/proxies
      // Note that this does not create a risk for request smuggling because, in the worst case,
      // if the sender actually did double-chunk the stream, we'll merely end up delivering a
      // corrupted stream (the body will contain chunk framing).
      // We would not end up misinterpreting the outer framing, so we won't desync.
      return kj::heap<HttpChunkedEntityReader>(*this);
    } else if (fastCaseCmp<'i','d','e','n','t','i','t','y'>(te.cStr())) {
      // #3¶2
      KJ_REQUIRE(type != REQUEST, "request body cannot have Transfer-Encoding other than chunked");
      return kj::heap<HttpConnectionCloseEntityReader>(*this);
    }

    KJ_FAIL_REQUIRE("unknown transfer encoding", te);
  }

  // #4 and #5
  KJ_IF_SOME(cl, headers.get(HttpHeaderId::CONTENT_LENGTH)) {
    // NOTE: By spec, multiple Content-Length values are allowed as long as they are the same, e.g.
    //   "Content-Length: 5, 5, 5". Hopefully no one actually does that...
    char* end;
    uint64_t length = strtoull(cl.cStr(), &end, 10);
    // Note that strtoull() accepts leading '-' signs and silently converts negative values to
    // large unsigned values, so we must explicitly check for a leading digit.
    if (cl[0] >= '0' && cl[0] <= '9' && end > cl.begin() && *end == '\0') {
      // #5
      return kj::heap<HttpFixedLengthEntityReader>(*this, length);
    } else {
      // #4 (bad content-length)
      KJ_FAIL_REQUIRE("invalid Content-Length header value", cl);
    }
  }

  // #6
  if (type == REQUEST) {
    // Lack of a Content-Length or Transfer-Encoding means no body for requests.
    return kj::heap<HttpNullEntityReader>(*this, uint64_t(0));
  }

  // RFC 2616 permitted "multipart/byteranges" responses to be self-delimiting, but this was
  // mercifully removed in RFC 7230, and new exceptions of this type are disallowed:
  //   https://www.w3.org/Protocols/rfc2616/rfc2616-sec4.html#sec4.4
  //   https://tools.ietf.org/html/rfc7230#page-81
  // To be extra-safe, we'll reject a multipart/byteranges response that lacks transfer-encoding
  // and content-length.
  KJ_IF_SOME(type, headers.get(HttpHeaderId::CONTENT_TYPE)) {
    if (type.startsWith("multipart/byteranges")) {
      KJ_FAIL_REQUIRE(
          "refusing to handle multipart/byteranges response without transfer-encoding nor "
          "content-length due to ambiguity between RFC 2616 vs RFC 7230.");
    }
  }

  // #7
  return kj::heap<HttpConnectionCloseEntityReader>(*this);
}

}  // namespace

kj::Own<HttpInputStream> newHttpInputStream(
    kj::AsyncInputStream& input, const HttpHeaderTable& table) {
  return kj::heap<HttpInputStreamImpl>(input, table);
}

// =======================================================================================

namespace {

class HttpOutputStream: public WrappableStreamMixin<HttpOutputStream> {
public:
  HttpOutputStream(AsyncOutputStream& inner): inner(inner) {}

  bool isInBody() {
    return inBody;
  }

  bool canReuse() {
    return !inBody && !broken && !writeInProgress;
  }

  bool canWriteBodyData() {
    return !writeInProgress && inBody;
  }

  bool isBroken() {
    return broken;
  }

  void writeHeaders(String content) {
    // Writes some header content and begins a new entity body.

    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(!inBody, "previous HTTP message body incomplete; can't write more messages");
    inBody = true;

    queueWrite(kj::mv(content));
  }

  void writeBodyData(kj::String content) {
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);

    queueWrite(kj::mv(content));
  }

  kj::Promise<void> writeBodyData(ArrayPtr<const byte> buffer) {
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);

    writeInProgress = true;
    auto fork = writeQueue.fork();
    writeQueue = fork.addBranch();

    co_await fork;
    writeQueueDrained = true;
    co_await inner.write(buffer);

    // We intentionally don't use KJ_DEFER to clean this up because if an exception is thrown, we
    // want to block further writes.
    writeInProgress = false;
  }

  kj::Promise<void> writeBodyData(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) {
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);

    writeInProgress = true;
    auto fork = writeQueue.fork();
    writeQueue = fork.addBranch();

    co_await fork;
    writeQueueDrained = true;
    co_await inner.write(pieces);

    // We intentionally don't use KJ_DEFER to clean this up because if an exception is thrown, we
    // want to block further writes.
    writeInProgress = false;
  }

  bool tryWriteBodyDataSync(ArrayPtr<const byte> buffer) {
    // Synchronous counterpart to writeBodyData(): attempt to write the data via the inner
    // stream's tryWriteSync(). Returns false if queued writes (e.g. headers or chunk boundaries)
    // have not been observed to drain yet, or if the inner stream cannot accept the data
    // synchronously. Concurrent writes or writing outside a body are programming errors.
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);
    if (!writeQueueDrained) return false;
    return inner.tryWriteSync(buffer);
  }

  bool tryWriteBodyDataSync(ArrayPtr<const ArrayPtr<const byte>> pieces) {
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);
    if (!writeQueueDrained) return false;
    return inner.tryWriteSync(pieces);
  }

  Promise<uint64_t> pumpBodyFrom(AsyncInputStream& input, uint64_t amount) {
    KJ_REQUIRE(!writeInProgress, "concurrent write()s not allowed");
    KJ_REQUIRE(inBody);

    writeInProgress = true;
    auto fork = writeQueue.fork();
    writeQueue = fork.addBranch();

    co_await fork;
    writeQueueDrained = true;
    auto actual = co_await input.pumpTo(inner, amount);

    // We intentionally don't use KJ_DEFER to clean this up because if an exception is thrown, we
    // want to block further writes.
    writeInProgress = false;
    co_return actual;
  }

  void finishBody() {
    // Called when entire body was written.

    KJ_REQUIRE(inBody);
    inBody = false;

    if (writeInProgress) {
      // It looks like the last write never completed -- possibly because it was canceled or threw
      // an exception. We must treat this equivalent to abortBody().
      broken = true;

      // Cancel any writes that are still queued.
      writeQueue = KJ_EXCEPTION(FAILED,
          "previous HTTP message body incomplete; can't write more messages");
      writeQueueDrained = false;
    }
  }

  void abortBody() {
    // Called if the application failed to write all expected body bytes. Called from
    // ~HttpEntityBodyWriter(), so don't throw during unwind.
    if (!inBody) {
      KJ_DTOR_FAIL_REQUIRE("abortBody() called outside of a message body");
      return;
    }
    inBody = false;
    broken = true;

    // Cancel any writes that are still queued.
    writeQueue = KJ_EXCEPTION(FAILED,
        "previous HTTP message body incomplete; can't write more messages");
    writeQueueDrained = false;
  }

  kj::Promise<void> flush() {
    auto fork = writeQueue.fork();
    writeQueue = fork.addBranch();
    return fork.addBranch();
  }

  Promise<void> whenWriteDisconnected() {
    return inner.whenWriteDisconnected();
  }

private:
  AsyncOutputStream& inner;
  kj::Promise<void> writeQueue = kj::READY_NOW;
  bool inBody = false;
  bool broken = false;

  bool writeInProgress = false;
  // True if a write method has been called and has not completed successfully. In the case that
  // a write throws an exception or is canceled, this remains true forever. In these cases, the
  // underlying stream is in an inconsistent state and cannot be reused.

  bool writeQueueDrained = true;
  // True if `writeQueue` is known to have fully drained (i.e. it is safe to write body data
  // directly to `inner` synchronously). We cannot inspect a promise's readiness synchronously,
  // so this is tracked explicitly: queueWrite() clears it, and the body-write methods set it
  // after their `co_await` of the queue completes.

  void queueWrite(kj::String content) {
    // We only use queueWrite() in cases where we can take ownership of the write buffer, and where
    // it is convenient if we can return `void` rather than a promise.  In particular, this is used
    // to write headers and chunk boundaries. Writes of application data do not go into
    // `writeQueue` because this would prevent cancellation. Instead, they wait until `writeQueue`
    // is empty, then they make the write directly, using `writeInProgress` to detect and block
    // concurrent writes.

    writeQueue = writeQueue.then([this,content=kj::mv(content)]() mutable {
      auto promise = inner.write(content.asBytes());
      return promise.attach(kj::mv(content));
    });
    writeQueueDrained = false;
  }
};

class HttpEntityBodyWriter: public kj::AsyncOutputStream {
public:
  HttpEntityBodyWriter(HttpOutputStream& inner) {
    inner.setCurrentWrapper(weakInner);
  }
  ~HttpEntityBodyWriter() noexcept(false) {
    if (!finished) {
      KJ_IF_SOME(inner, weakInner) {
        inner.unsetCurrentWrapper(weakInner);
        inner.abortBody();
      } else {
        // Since we're in a destructor, log an error instead of throwing.
        KJ_LOG(ERROR, "HTTP body output stream outlived underlying connection",
            kj::getStackTrace());
      }
    }
  }

protected:
  HttpOutputStream& getInner() {
    KJ_IF_SOME(i, weakInner) {
      return i;
    } else if (finished) {
      // This is a bug in the implementations in this file, not the app.
      KJ_FAIL_ASSERT("bug in KJ HTTP: tried to access inner stream after it had been released");
    } else {
      KJ_FAIL_REQUIRE("HTTP body output stream outlived underlying connection");
    }
  }

  void doneWriting() {
    auto& inner = getInner();
    inner.unsetCurrentWrapper(weakInner);
    finished = true;
    inner.finishBody();
  }

  inline bool alreadyDone() { return weakInner == kj::none; }

private:
  kj::Maybe<HttpOutputStream&> weakInner;
  bool finished = false;
};

class HttpNullEntityWriter final: public kj::AsyncOutputStream {
  // Does not inherit HttpEntityBodyWriter because it doesn't actually write anything.
public:
  Promise<void> write(ArrayPtr<const byte> buffer) override {
    return KJ_EXCEPTION(FAILED, "HTTP message has no entity-body; can't write()");
  }
  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return KJ_EXCEPTION(FAILED, "HTTP message has no entity-body; can't write()");
  }
  Promise<void> whenWriteDisconnected() override {
    return kj::NEVER_DONE;
  }
};

class HttpDiscardingEntityWriter final: public kj::AsyncOutputStream {
  // Does not inherit HttpEntityBodyWriter because it doesn't actually write anything.
public:
  Promise<void> write(ArrayPtr<const byte> buffer) override {
    return kj::READY_NOW;
  }
  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return kj::READY_NOW;
  }
  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    return true;
  }
  bool tryWriteSync(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return true;
  }
  Promise<void> whenWriteDisconnected() override {
    return kj::NEVER_DONE;
  }
};

class HttpFixedLengthEntityWriter final: public HttpEntityBodyWriter {
public:
  HttpFixedLengthEntityWriter(HttpOutputStream& inner, uint64_t length)
      : HttpEntityBodyWriter(inner), length(length) {
    if (length == 0) doneWriting();
  }

  Promise<void> write(ArrayPtr<const byte> buffer) override {
    if (buffer == nullptr) co_return;
    KJ_REQUIRE(buffer.size() <= length, "overwrote Content-Length");
    length -= buffer.size();

    co_await getInner().writeBodyData(buffer);
    if (length == 0) doneWriting();
  }

  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    uint64_t size = 0;
    for (auto& piece: pieces) size += piece.size();

    if (size == 0) co_return;
    KJ_REQUIRE(size <= length, "overwrote Content-Length");
    length -= size;

    co_await getInner().writeBodyData(pieces);
    if (length == 0) doneWriting();
  }

  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    if (buffer == nullptr) return true;  // mirrors write()
    if (alreadyDone()) return false;     // let the async path surface the error
    if (buffer.size() > length) return false;  // async path will throw "overwrote Content-Length"

    if (!getInner().tryWriteBodyDataSync(buffer)) return false;

    length -= buffer.size();
    if (length == 0) doneWriting();
    return true;
  }

  bool tryWriteSync(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    uint64_t size = 0;
    for (auto& piece: pieces) size += piece.size();

    if (size == 0) return true;  // mirrors write()
    if (alreadyDone()) return false;
    if (size > length) return false;

    if (!getInner().tryWriteBodyDataSync(pieces)) return false;

    length -= size;
    if (length == 0) doneWriting();
    return true;
  }

  Maybe<Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input, uint64_t amount) override {
    return pumpFrom(input, amount);
  }

  Promise<uint64_t> pumpFrom(AsyncInputStream& input, uint64_t amount) {
    if (amount == 0) co_return 0;

    bool overshot = amount > length;
    if (overshot) {
      // Hmm, the requested amount was too large, but it's common to specify kj::max as the amount
      // to pump, in which case we pump to EOF. Let's try to verify whether EOF is where we
      // expect it to be.
      KJ_IF_SOME(available, input.tryGetLength()) {
        // Great, the stream knows how large it is. If it's indeed larger than the space available
        // then let's abort.
        KJ_REQUIRE(available <= length, "overwrote Content-Length");
      } else {
        // OK, we have no idea how large the input is, so we'll have to check later.
      }
    }

    amount = kj::min(amount, length);
    length -= amount;
    uint64_t actual = amount;

    if (amount != 0) {
      actual = co_await getInner().pumpBodyFrom(input, amount);
      length += amount - actual;
      if (length == 0) doneWriting();
    }

    if (overshot) {
        if (actual == amount) {
          // We read exactly the amount expected. In order to detect an overshoot, we have to
          // try reading one more byte. Ugh.
          static byte junk;
          auto extra = co_await input.tryRead(&junk, 1, 1);
          KJ_REQUIRE(extra == 0, "overwrote Content-Length");
        } else {
          // We actually read less data than requested so we couldn't have overshot. In fact, we
          // undershot.
        }
    }

    co_return actual;
  }

  Promise<void> whenWriteDisconnected() override {
    return getInner().whenWriteDisconnected();
  }

private:
  uint64_t length;
};

class HttpChunkedEntityWriter final: public HttpEntityBodyWriter {
public:
  HttpChunkedEntityWriter(HttpOutputStream& inner)
      : HttpEntityBodyWriter(inner) {}
  ~HttpChunkedEntityWriter() noexcept(false) {
    if (!alreadyDone()) {
      auto& inner = getInner();
      if (inner.canWriteBodyData()) {
        inner.writeBodyData(kj::str("0\r\n\r\n"));
        doneWriting();
      }
    }
  }

  Promise<void> write(ArrayPtr<const byte> buffer) override {
    if (buffer == nullptr) return kj::READY_NOW;  // can't encode zero-size chunk since it indicates EOF.

    auto header = kj::str(kj::hex(buffer.size()), "\r\n");
    auto parts = kj::heapArray<ArrayPtr<const byte>>(3);
    parts[0] = header.asBytes();
    parts[1] = buffer;
    parts[2] = "\r\n"_kjb;

    auto promise = getInner().writeBodyData(parts.asPtr());
    return promise.attach(kj::mv(header), kj::mv(parts));
  }

  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    uint64_t size = 0;
    for (auto& piece: pieces) size += piece.size();

    if (size == 0) return kj::READY_NOW;  // can't encode zero-size chunk since it indicates EOF.

    auto header = kj::str(kj::hex(size), "\r\n");
    auto partsBuilder = kj::heapArrayBuilder<ArrayPtr<const byte>>(pieces.size() + 2);
    partsBuilder.add(header.asBytes());
    for (auto& piece: pieces) {
      partsBuilder.add(piece);
    }
    partsBuilder.add("\r\n"_kjb);

    auto parts = partsBuilder.finish();
    auto promise = getInner().writeBodyData(parts.asPtr());
    return promise.attach(kj::mv(header), kj::mv(parts));
  }

  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    if (buffer == nullptr) return true;  // mirrors write(): can't encode a zero-size chunk
    if (alreadyDone()) return false;     // let the async path surface the error

    auto header = kj::str(kj::hex(buffer.size()), "\r\n");
    ArrayPtr<const byte> parts[3] = {header.asBytes(), buffer, "\r\n"_kjb};

    // A synchronous write either completes in full immediately or does nothing, so the
    // stack-allocated header and parts need not outlive this call.
    return getInner().tryWriteBodyDataSync(parts);
  }

  bool tryWriteSync(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    uint64_t size = 0;
    for (auto& piece: pieces) size += piece.size();

    if (size == 0) return true;  // mirrors write(): can't encode a zero-size chunk
    if (alreadyDone()) return false;

    auto header = kj::str(kj::hex(size), "\r\n");
    auto partsBuilder = kj::heapArrayBuilder<ArrayPtr<const byte>>(pieces.size() + 2);
    partsBuilder.add(header.asBytes());
    for (auto& piece: pieces) {
      partsBuilder.add(piece);
    }
    partsBuilder.add("\r\n"_kjb);

    auto parts = partsBuilder.finish();
    return getInner().tryWriteBodyDataSync(parts.asPtr());
  }

  Maybe<Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input, uint64_t amount) override {
    KJ_IF_SOME(l, input.tryGetLength()) {
      return pumpImpl(input, kj::min(amount, l));
    } else {
      // Need to use naive read/write loop.
      return kj::none;
    }
  }

  Promise<uint64_t> pumpImpl(AsyncInputStream& input, uint64_t length) {
    // Hey, we know exactly how large the input is, so we can write just one chunk.
    getInner().writeBodyData(kj::str(kj::hex(length), "\r\n"));
    auto actual = co_await getInner().pumpBodyFrom(input, length);

    if (actual < length) {
      getInner().abortBody();
      KJ_FAIL_REQUIRE(
          "value returned by input.tryGetLength() was greater than actual bytes transferred");
    }

    getInner().writeBodyData(kj::str("\r\n"));
    co_return actual;
  }

  Promise<void> whenWriteDisconnected() override {
    return getInner().whenWriteDisconnected();
  }
};

// =======================================================================================

class WebSocketImpl final: public WebSocket, private WebSocketErrorHandler {
public:
  WebSocketImpl(kj::Own<kj::AsyncIoStream> stream,
                kj::Maybe<EntropySource&> maskKeyGenerator,
                kj::Maybe<CompressionParameters> compressionConfigParam = kj::none,
                kj::Maybe<WebSocketErrorHandler&> errorHandler = kj::none,
                kj::Array<byte> buffer = kj::heapArray<byte>(4096),
                kj::ArrayPtr<byte> leftover = nullptr,
                kj::Maybe<kj::Promise<void>> waitBeforeSend = kj::none)
      : stream(kj::mv(stream)), maskKeyGenerator(maskKeyGenerator),
        compressionConfig(kj::mv(compressionConfigParam)),
        errorHandler(errorHandler.orDefault(*this)),
        sendingControlMessage(kj::mv(waitBeforeSend)),
        recvBuffer(kj::mv(buffer)), recvData(leftover) {
#if !KJ_HAS_ZLIB
    KJ_REQUIRE(compressionConfig == kj::none,
        "WebSocket compression is only supported if KJ is compiled with Zlib.");
#endif // KJ_HAS_ZLIB
  }

  kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
    return sendImpl(OPCODE_BINARY, message);
  }

  kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
    return sendImpl(OPCODE_TEXT, message.asBytes());
  }

  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    kj::Array<byte> payload = serializeClose(code, reason);
    auto promise = sendImpl(OPCODE_CLOSE, payload);
    return promise.attach(kj::mv(payload));
  }

  void disconnect() override {
    // NOTE: While it's true that disconnect() is UB if called while a send is still in progress,
    // it would be inappropriate for us to assert !currentlySending here because currentlySending
    // remains true after a send is canceled, and it is OK to call disconnect() after canceling
    // a send.

    // If we're sending a control message (e.g. a PONG), cancel it.
    sendingControlMessage = kj::none;

    disconnected = true;
    stream->shutdownWrite();
  }

  void abort() override {
    queuedControlMessage = kj::none;
    sendingControlMessage = kj::none;
    disconnected = true;
    stream->abortRead();
    stream->shutdownWrite();
  }

  kj::Promise<void> whenAborted() override {
    return stream->whenWriteDisconnected();
  }

  kj::Promise<Message> receive(size_t maxSize) override {
    for (;;) {  // To handle ping/pong packets without recursion.
      KJ_IF_SOME(ex, receiveException) {
        return ex.clone();
      }

      size_t headerSize = Header::headerSize(recvData.begin(), recvData.size());

      if (headerSize > recvData.size()) {
        if (recvData.begin() != recvBuffer.begin()) {
          // Move existing data to front of buffer.
          if (recvData.size() > 0) {
            memmove(recvBuffer.begin(), recvData.begin(), recvData.size());
          }
          recvData = recvBuffer.first(recvData.size());
        }

        return stream->tryRead(recvData.end(), 1, recvBuffer.end() - recvData.end())
            .then([this,maxSize](size_t actual) -> kj::Promise<Message> {
          receivedBytes += actual;
          if (actual == 0) {
            if (recvData.size() > 0) {
              return KJ_EXCEPTION(DISCONNECTED, "WebSocket EOF in frame header");
            } else {
              // It's incorrect for the WebSocket to disconnect without sending `Close`.
              return KJ_EXCEPTION(DISCONNECTED,
                  "WebSocket disconnected between frames without sending `Close`.");
            }
          }

          recvData = recvBuffer.first(recvData.size() + actual);
          return receive(maxSize);
        });
      }

      auto& recvHeader = *reinterpret_cast<Header*>(recvData.begin());
      if (recvHeader.hasRsv2or3()) {
        return sendCloseDueToError(1002, "Received frame had RSV bits 2 or 3 set");
      }
      // RFC 7692 section 6: RSV1 (Per-Message Compressed bit) MUST only appear on the first
      // frame of a data message. Reject it on control frames and continuation frames to prevent
      // over-allocating the payload buffer without initializing the trailing bytes.
      if (recvHeader.isCompressed() &&
          (recvHeader.getOpcode() >= OPCODE_FIRST_CONTROL ||
           recvHeader.getOpcode() == OPCODE_CONTINUATION)) {
        return sendCloseDueToError(
            1002, "Received frame had RSV1 set on a control or continuation frame");
      }

      recvData = recvData.slice(headerSize, recvData.size());

      size_t payloadLen = recvHeader.getPayloadLen();
      auto opcode = recvHeader.getOpcode();
      bool isData = opcode < OPCODE_FIRST_CONTROL;
      if (!isData) {
        if (payloadLen > 125) {
          return sendCloseDueToError(
              1002, "Received control frame with payload larger than 125 bytes");
        }
      }
      if (payloadLen > maxSize) {
        auto description = kj::str("Message is too large: ", payloadLen, " > ", maxSize);
        return sendCloseDueToError(1009, description.asPtr()).attach(kj::mv(description));
      }

      if (opcode == OPCODE_CONTINUATION) {
        if (fragments.empty()) {
          return sendCloseDueToError(1002, "Unexpected continuation frame");
        }

        opcode = fragmentOpcode;
      } else if (isData) {
        if (!fragments.empty()) {
          return sendCloseDueToError(1002, "Missing continuation frame");
        }
      }

      bool isFin = recvHeader.isFin();
      bool isCompressed = false;

      kj::Array<byte> message;           // space to allocate
      byte* payloadTarget;               // location into which to read payload (size is payloadLen)
      kj::Maybe<size_t> originalMaxSize; // maxSize from first `receive()` call
      if (isFin) {
        size_t amountToAllocate;
        if (isData && (recvHeader.isCompressed() || fragmentCompressed)) {
          // Add 4 since we append 0x00 0x00 0xFF 0xFF to the tail of the payload.
          // See: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.2
          amountToAllocate = payloadLen + 4;
          isCompressed = true;
        } else {
          // Add space for NUL terminator when allocating text message.
          amountToAllocate = payloadLen + (opcode == OPCODE_TEXT && isFin);
        }

        if (isData && !fragments.empty()) {
          // Final frame of a fragmented message. Gather the fragments.
          size_t offset = 0;
          for (auto& fragment: fragments) offset += fragment.size();
          message = kj::heapArray<byte>(offset + amountToAllocate);
          originalMaxSize = offset + maxSize; // gives us back the original maximum message size.

          offset = 0;
          for (auto& fragment: fragments) {
            memcpy(message.begin() + offset, fragment.begin(), fragment.size());
            offset += fragment.size();
          }
          payloadTarget = message.begin() + offset;

          fragments.clear();
          fragmentOpcode = 0;
          fragmentCompressed = false;
        } else {
          // Single-frame message.
          message = kj::heapArray<byte>(amountToAllocate);
          originalMaxSize = maxSize; // gives us back the original maximum message size.
          payloadTarget = message.begin();
        }
      } else {
        // Fragmented message, and this isn't the final fragment.
        if (!isData) {
          return sendCloseDueToError(1002, "Received fragmented control frame");
        }

        message = kj::heapArray<byte>(payloadLen);
        payloadTarget = message.begin();
        if (fragments.empty()) {
          // This is the first fragment, so set the opcode.
          fragmentOpcode = opcode;
          fragmentCompressed = recvHeader.isCompressed();
        }
      }

      Mask mask = recvHeader.getMask();

      // When the entire payload is already buffered, handle control frames and
      // fragment accumulation iteratively to avoid stack overflow from many
      // buffered frames (e.g. thousands of PING/PONG frames injected in the
      // HTTP upgrade leftover data).
      bool payloadAlreadyCopied = false;
      if (payloadLen <= recvData.size()) {
        memcpy(payloadTarget, recvData.begin(), payloadLen);
        recvData = recvData.slice(payloadLen, recvData.size());

        if (!mask.isZero()) {
          mask.apply(kj::arrayPtr(payloadTarget, payloadLen));
        }

        if (!isFin) {
          // Non-final fragment: accumulate and continue to next frame.
          maxSize -= message.size();
          fragments.add(kj::mv(message));
          continue;
        }

        if (opcode == OPCODE_PING) {
          queuePong(kj::mv(message));
          continue;
        }
        if (opcode == OPCODE_PONG) {
          continue;
        }

        // Data frame or close with payload already buffered and mask already
        // applied. Zero the mask so handleMessage() won't apply it again.
        mask = Mask();
        payloadAlreadyCopied = true;
      }

      auto handleMessage =
          [this,opcode,payloadTarget,payloadLen,mask,isFin,maxSize,originalMaxSize,
           isCompressed,message=kj::mv(message)]() mutable
          -> kj::Promise<Message> {
        if (!mask.isZero()) {
          mask.apply(kj::arrayPtr(payloadTarget, payloadLen));
        }

        if (!isFin) {
          // Add fragment to the list and loop.
          auto newMax = maxSize - message.size();
          fragments.add(kj::mv(message));
          return receive(newMax);
        }

        // Provide a reasonable error if a compressed frame is received without compression enabled.
        if (isCompressed && compressionConfig == kj::none) {
          return sendCloseDueToError(
              1002,
              "Received a WebSocket frame whose compression bit was set, but the compression "
              "extension was not negotiated for this connection.");
        }

        switch (opcode) {
          case OPCODE_CONTINUATION:
            // Shouldn't get here; handled above.
            KJ_UNREACHABLE;
          case OPCODE_TEXT:
#if KJ_HAS_ZLIB
            if (isCompressed) {
              auto& config = KJ_ASSERT_NONNULL(compressionConfig);
              auto& decompressor = getZlibContext(ZlibContext::Mode::DECOMPRESS);
              KJ_ASSERT(message.size() >= 4);
              auto tail = message.slice(message.size() - 4, message.size());
              // Note that we added an additional 4 bytes to `message`s capacity to account for these
              // extra bytes. See `amountToAllocate` in the if(recvHeader.isCompressed()) block above.
              const byte tailBytes[] = {0x00, 0x00, 0xFF, 0xFF};
              memcpy(tail.begin(), tailBytes, sizeof(tailBytes));
              // We have to append 0x00 0x00 0xFF 0xFF to the message before inflating.
              // See: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.2
              if (config.inboundNoContextTakeover) {
                // We must reset context on each message.
                decompressor.reset();
              }
              bool addNullTerminator = true;
              // We want to add the null terminator when receiving a TEXT message.
              auto decompressedOrError = decompressor.processMessage(message, originalMaxSize,
                  addNullTerminator);
              KJ_SWITCH_ONEOF(decompressedOrError) {
                KJ_CASE_ONEOF(protocolError, ProtocolError) {
                  return sendCloseDueToError(protocolError.statusCode, protocolError.description)
                      .attach(kj::mv(decompressedOrError));
                }
                KJ_CASE_ONEOF(decompressed, kj::Array<byte>) {
                  return Message(kj::String(decompressed.releaseAsChars()));
                }
              }
            }
#endif // KJ_HAS_ZLIB
            message.back() = '\0';
            return Message(kj::String(message.releaseAsChars()));
          case OPCODE_BINARY:
#if KJ_HAS_ZLIB
            if (isCompressed) {
              auto& config = KJ_ASSERT_NONNULL(compressionConfig);
              auto& decompressor = getZlibContext(ZlibContext::Mode::DECOMPRESS);
              KJ_ASSERT(message.size() >= 4);
              auto tail = message.slice(message.size() - 4, message.size());
              // Note that we added an additional 4 bytes to `message`s capacity to account for these
              // extra bytes. See `amountToAllocate` in the if(recvHeader.isCompressed()) block above.
              const byte tailBytes[] = {0x00, 0x00, 0xFF, 0xFF};
              memcpy(tail.begin(), tailBytes, sizeof(tailBytes));
              // We have to append 0x00 0x00 0xFF 0xFF to the message before inflating.
              // See: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.2
              if (config.inboundNoContextTakeover) {
                // We must reset context on each message.
                decompressor.reset();
              }

              auto decompressedOrError = decompressor.processMessage(message, originalMaxSize);
              KJ_SWITCH_ONEOF(decompressedOrError) {
                KJ_CASE_ONEOF(protocolError, ProtocolError) {
                  return sendCloseDueToError(protocolError.statusCode, protocolError.description)
                      .attach(kj::mv(decompressedOrError));
                }
                KJ_CASE_ONEOF(decompressed, kj::Array<byte>) {
                  return Message(decompressed.releaseAsBytes());
                }
              }
            }
#endif // KJ_HAS_ZLIB
            return Message(message.releaseAsBytes());
          case OPCODE_CLOSE:
            if (message.size() < 2) {
              return Message(Close { 1005, nullptr });
            } else {
              uint16_t status = (static_cast<uint16_t>(message[0]) << 8)
                              | (static_cast<uint16_t>(message[1])     );
              return Message(Close {
                status, kj::heapString(message.slice(2, message.size()).asChars())
              });
            }
          case OPCODE_PING:
            // Send back a pong.
            queuePong(kj::mv(message));
            return receive(maxSize);
          case OPCODE_PONG:
            // Unsolicited pong. Ignore.
            return receive(maxSize);
          default:
            {
              auto description = kj::str("Unknown opcode ", opcode);
              return sendCloseDueToError(1002, description.asPtr()).attach(kj::mv(description));
            }
        }
      };

      if (payloadAlreadyCopied) {
        // Synchronous data/close frame — payload already copied and unmasked
        // above. handleMessage won't recurse for these opcodes.
        return handleMessage();
      } else if (payloadLen <= recvData.size()) {
        // All data already received.
        memcpy(payloadTarget, recvData.begin(), payloadLen);
        recvData = recvData.slice(payloadLen, recvData.size());
        return handleMessage();
      } else {
        // Need to read more data.
        memcpy(payloadTarget, recvData.begin(), recvData.size());
        size_t remaining = payloadLen - recvData.size();
        auto promise = stream->tryRead(payloadTarget + recvData.size(), remaining, remaining)
            .then([this, remaining](size_t amount) {
          receivedBytes += amount;
          if (amount < remaining) {
            kj::throwRecoverableException(KJ_EXCEPTION(DISCONNECTED, "WebSocket EOF in message"));
          }
        });
        recvData = nullptr;
        return promise.then(kj::mv(handleMessage));
      }
    } // for(;;) to handle ping/pong packets without recursion.
  }

  kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
    KJ_IF_SOME(optOther, kj::dynamicDowncastIfAvailable<WebSocketImpl>(other)) {
      // Both WebSockets are raw WebSockets, so we can pump the streams directly rather than read
      // whole messages.

      if ((maskKeyGenerator == kj::none) == (optOther.maskKeyGenerator == kj::none)) {
        // Oops, it appears that we either believe we are the client side of both sockets, or we
        // are the server side of both sockets. Since clients must "mask" their outgoing frames but
        // servers must *not* do so, we can't direct-pump. Sad.
        return kj::none;
      }

      KJ_IF_SOME(config, compressionConfig) {
        KJ_IF_SOME(otherConfig, optOther.compressionConfig) {
          if (config.outboundMaxWindowBits != otherConfig.inboundMaxWindowBits ||
              config.inboundMaxWindowBits != otherConfig.outboundMaxWindowBits ||
              config.inboundNoContextTakeover!= otherConfig.outboundNoContextTakeover ||
              config.outboundNoContextTakeover!= otherConfig.inboundNoContextTakeover) {
            // Compression configurations differ.
            return kj::none;
          }
        } else {
          // Only one websocket uses compression.
          return kj::none;
        }
      } else {
        if (optOther.compressionConfig != kj::none) {
          // Only one websocket uses compression.
          return kj::none;
        }
      }
      // Both websockets use compatible compression configurations so we can pump directly.

      // Check same error conditions as with sendImpl().
      KJ_REQUIRE(!disconnected, "WebSocket can't send after disconnect()");
      KJ_REQUIRE(!currentlySending, "another message send is already in progress");
      currentlySending = true;

      // If the application chooses to pump messages out, but receives incoming messages normally
      // with `receive()`, then we will receive pings and attempt to send pongs. But we can't
      // safely insert a pong in the middle of a pumped stream. We kind of don't have a choice
      // except to drop them on the floor, which is what will happen if we set `hasSentClose` true.
      // Hopefully most apps that set up a pump do so in both directions at once, and so pings will
      // flow through and pongs will flow back.
      hasSentClose = true;

      return optOther.optimizedPumpTo(*this);
    }

    return kj::none;
  }

  uint64_t sentByteCount() override { return sentBytes; }

  uint64_t receivedByteCount() override { return receivedBytes; }

  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    if (maskKeyGenerator == kj::none) {
      // `this` is the server side of a websocket.
      if (ctx == ExtensionsContext::REQUEST) {
        // The other WebSocket is (going to be) the client side of a WebSocket, i.e. this is a
        // proxying pass-through scenario. Optimization is possible. Confusingly, we have to use
        // generateExtensionResponse() (even though we're generating headers to be passed in a
        // request) because this is the function that correctly maps our config's inbound/outbound
        // to client/server.
        KJ_IF_SOME(c, compressionConfig) {
          return _::generateExtensionResponse(c);
        } else {
          return kj::String(nullptr);  // recommend no compression
        }
      } else {
        // We're apparently arranging to pump from the server side of one WebSocket to the server
        // side of another; i.e., we are a server, we have two clients, and we're trying to pump
        // between them. We cannot optimize this case, because the masking requirements are
        // different for client->server vs. server->client messages. Since we have to parse out
        // the messages anyway there's no point in trying to match extensions, so return null.
        return kj::none;
      }
    } else {
      // `this` is the client side of a websocket.
      if (ctx == ExtensionsContext::RESPONSE) {
        // The other WebSocket is (going to be) the server side of a WebSocket, i.e. this is a
        // proxying pass-through scenario. Optimization is possible. Confusingly, we have to use
        // generateExtensionRequest() (even though we're generating headers to be passed in a
        // response) because this is the function that correctly maps our config's inbound/outbound
        // to server/client.
        KJ_IF_SOME(c, compressionConfig) {
          CompressionParameters arr[1]{c};
          return _::generateExtensionRequest(arr);
        } else {
          return kj::String(nullptr);  // recommend no compression
        }
      } else {
        // We're apparently arranging to pump from the client side of one WebSocket to the client
        // side of another; i.e., we are a client, we are connected to two servers, and we're
        // trying to pump between them. We cannot optimize this case, because the masking
        // requirements are different for client->server vs. server->client messages. Since we have
        // to parse out the messages anyway there's no point in trying to match extensions, so
        // return null.
        return kj::none;
      }
    }
  }

private:
  class Mask {
  public:
    Mask(): maskBytes { 0, 0, 0, 0 } {}
    Mask(const byte* ptr) { memcpy(maskBytes, ptr, 4); }

    Mask(kj::Maybe<EntropySource&> generator) {
      KJ_IF_SOME(g, generator) {
        g.generate(maskBytes);
      } else {
        kj::arrayPtr(maskBytes).fill(0);
      }
    }

    void apply(kj::ArrayPtr<byte> bytes) const {
      apply(bytes.begin(), bytes.size());
    }

    void copyTo(byte* output) const {
      memcpy(output, maskBytes, 4);
    }

    bool isZero() const {
      return (maskBytes[0] | maskBytes[1] | maskBytes[2] | maskBytes[3]) == 0;
    }

  private:
    byte maskBytes[4];

    void apply(byte* __restrict__ bytes, size_t size) const {
      // XOR 4-byte chunks via std::copy_n + std::bit_cast (endian-neutral, no alignment
      // assumptions, no aliasing UB, and lowers to __builtin_memmove so _FORTIFY_SOURCE
      // doesn't defeat auto-vectorization). Looping over `size / 4` gives a non-wrapping
      // trip count that Clang auto-vectorizes to AVX2/NEON.
      const uint32_t mask32 = std::bit_cast<uint32_t>(maskBytes);
      const size_t chunks = size / 4;
      for (size_t c = 0; c < chunks; c++) {
        std::array<byte, 4> buf;
        std::copy_n(bytes + c * 4, 4, buf.data());
        buf = std::bit_cast<std::array<byte, 4>>(std::bit_cast<uint32_t>(buf) ^ mask32);
        std::copy_n(buf.data(), 4, bytes + c * 4);
      }
      // Bounding the tail explicitly with `size & 3` tells the optimizer not to emit a dead
      // vectorized tail loop.
      const size_t tail = size & 3;
      byte* __restrict__ tailBytes = bytes + chunks * 4;
      for (size_t i = 0; i < tail; i++) {
        tailBytes[i] ^= maskBytes[i];
      }
    }
  };

  class Header {
  public:
    kj::ArrayPtr<const byte> compose(bool fin, bool compressed, byte opcode, uint64_t payloadLen,
        Mask mask) {
      bytes[0] = (fin ? FIN_MASK : 0) | (compressed ? RSV1_MASK : 0) | opcode;
      // Note that we can only set the compressed bit on DATA frames.
      bool hasMask = !mask.isZero();

      size_t fill;

      if (payloadLen < 126) {
        bytes[1] = (hasMask ? USE_MASK_MASK : 0) | payloadLen;
        if (hasMask) {
          mask.copyTo(bytes + 2);
          fill = 6;
        } else {
          fill = 2;
        }
      } else if (payloadLen < 65536) {
        bytes[1] = (hasMask ? USE_MASK_MASK : 0) | 126;
        bytes[2] = static_cast<byte>(payloadLen >> 8);
        bytes[3] = static_cast<byte>(payloadLen     );
        if (hasMask) {
          mask.copyTo(bytes + 4);
          fill = 8;
        } else {
          fill = 4;
        }
      } else {
        bytes[1] = (hasMask ? USE_MASK_MASK : 0) | 127;
        bytes[2] = static_cast<byte>(payloadLen >> 56);
        bytes[3] = static_cast<byte>(payloadLen >> 48);
        bytes[4] = static_cast<byte>(payloadLen >> 40);
        bytes[5] = static_cast<byte>(payloadLen >> 32);
        bytes[6] = static_cast<byte>(payloadLen >> 24);
        bytes[7] = static_cast<byte>(payloadLen >> 16);
        bytes[8] = static_cast<byte>(payloadLen >>  8);
        bytes[9] = static_cast<byte>(payloadLen      );
        if (hasMask) {
          mask.copyTo(bytes + 10);
          fill = 14;
        } else {
          fill = 10;
        }
      }

      return arrayPtr(bytes, fill);
    }

    bool isFin() const {
      return bytes[0] & FIN_MASK;
    }

    bool isCompressed() const {
      return bytes[0] & RSV1_MASK;
    }

    bool hasRsv2or3() const {
      return bytes[0] & RSV2_3_MASK;
    }

    byte getOpcode() const {
      return bytes[0] & OPCODE_MASK;
    }

    uint64_t getPayloadLen() const {
      byte payloadLen = bytes[1] & PAYLOAD_LEN_MASK;
      if (payloadLen == 127) {
        return (static_cast<uint64_t>(bytes[2]) << 56)
             | (static_cast<uint64_t>(bytes[3]) << 48)
             | (static_cast<uint64_t>(bytes[4]) << 40)
             | (static_cast<uint64_t>(bytes[5]) << 32)
             | (static_cast<uint64_t>(bytes[6]) << 24)
             | (static_cast<uint64_t>(bytes[7]) << 16)
             | (static_cast<uint64_t>(bytes[8]) <<  8)
             | (static_cast<uint64_t>(bytes[9])      );
      } else if (payloadLen == 126) {
        return (static_cast<uint64_t>(bytes[2]) <<  8)
             | (static_cast<uint64_t>(bytes[3])      );
      } else {
        return payloadLen;
      }
    }

    Mask getMask() const {
      if (bytes[1] & USE_MASK_MASK) {
        byte payloadLen = bytes[1] & PAYLOAD_LEN_MASK;
        if (payloadLen == 127) {
          return Mask(bytes + 10);
        } else if (payloadLen == 126) {
          return Mask(bytes + 4);
        } else {
          return Mask(bytes + 2);
        }
      } else {
        return Mask();
      }
    }

    static size_t headerSize(byte const* bytes, size_t sizeSoFar) {
      if (sizeSoFar < 2) return 2;

      size_t required = 2;

      if (bytes[1] & USE_MASK_MASK) {
        required += 4;
      }

      byte payloadLen = bytes[1] & PAYLOAD_LEN_MASK;
      if (payloadLen == 127) {
        required += 8;
      } else if (payloadLen == 126) {
        required += 2;
      }

      return required;
    }

  private:
    byte bytes[14];

    static constexpr byte FIN_MASK = 0x80;
    static constexpr byte RSV2_3_MASK = 0x30;
    static constexpr byte RSV1_MASK = 0x40;
    static constexpr byte OPCODE_MASK = 0x0f;

    static constexpr byte USE_MASK_MASK = 0x80;
    static constexpr byte PAYLOAD_LEN_MASK = 0x7f;
  };

#if KJ_HAS_ZLIB
  class ZlibContext {
    // `ZlibContext` is the WebSocket's interface to Zlib's compression/decompression functions.
    // Depending on the `mode`, `ZlibContext` will act as a compressor or a decompressor.
  public:
    enum class Mode {
      COMPRESS,
      DECOMPRESS,
    };

    struct Result {
      int processResult = 0;
      kj::Array<const byte> buffer;
      size_t size = 0; // Number of bytes used; size <= buffer.size().
    };

    ZlibContext(Mode mode, const CompressionParameters& config) : mode(mode) {
      switch (mode) {
        case Mode::COMPRESS: {
          int windowBits = -config.outboundMaxWindowBits.orDefault(15);
          // We use negative values because we want to use raw deflate.
          if(windowBits == -8) {
            // Zlib cannot accept `windowBits` of 8 for the deflater. However, due to an
            // implementation quirk, `windowBits` of 8 and 9 would both use 250 bytes.
            // Therefore, a decompressor using `windowBits` of 8 could safely inflate a message
            // that a zlib client compressed using `windowBits` = 9.
            // https://bugs.chromium.org/p/chromium/issues/detail?id=691074
            windowBits = -9;
          }
          int result = deflateInit2(
              &ctx,
              Z_DEFAULT_COMPRESSION,
              Z_DEFLATED,
              windowBits,
              8,  // memLevel = 8 is the default
              Z_DEFAULT_STRATEGY);
          KJ_REQUIRE(result == Z_OK, "Failed to initialize compression context (deflate).");
          break;
        }
        case Mode::DECOMPRESS: {
          int windowBits = -config.inboundMaxWindowBits.orDefault(15);
          // We use negative values because we want to use raw inflate.
          int result = inflateInit2(&ctx, windowBits);
          KJ_REQUIRE(result == Z_OK, "Failed to initialize decompression context (inflate).");
          break;
        }
      }
    }

    ~ZlibContext() noexcept(false) {
      switch (mode) {
        case Mode::COMPRESS:
          deflateEnd(&ctx);
          break;
        case Mode::DECOMPRESS:
          inflateEnd(&ctx);
          break;
      }
    }

    KJ_DISALLOW_COPY_AND_MOVE(ZlibContext);

    kj::OneOf<kj::Array<kj::byte>, ProtocolError> processMessage(kj::ArrayPtr<const byte> message,
        kj::Maybe<size_t> maxSize = kj::none,
        bool addNullTerminator = false) {
      // If `this` is the compressor, calling `processMessage()` will compress the `message`.
      // Likewise, if `this` is the decompressor, `processMessage()` will decompress the `message`.
      //
      // `maxSize` is only passed in when decompressing, since we want to ensure the decompressed
      // message is smaller than the `maxSize` passed to `receive()`.
      //
      // If (de)compression is successful, the result is returned as a Vector, otherwise,
      // an Exception is thrown.

      kj::Vector<Result> parts;
      do {
        // Intermediate Z_SYNC_FLUSH boundaries are valid within a single compressed message.
        size_t size = kj::min(message.size(), uInt(kj::maxValue));
        ctx.next_in = const_cast<byte*>(message.begin());
        ctx.avail_in = static_cast<uInt>(size);
        KJ_SWITCH_ONEOF(processLoop(maxSize)) {
          KJ_CASE_ONEOF(protocolError, ProtocolError) {
            return kj::mv(protocolError);
          }
          KJ_CASE_ONEOF(dataParts, kj::Vector<Result>) {
            KJ_IF_SOME(limit, maxSize) {
              if (size < message.size()) {
                // The output limit applies to the whole message, not independently to each chunk.
                for (auto& part: dataParts) limit -= part.size;
              }
            }
            if (parts.empty()) {
              parts = kj::mv(dataParts);
            } else {
              for (auto& part: dataParts) parts.add(kj::mv(part));
            }
          }
        }
        message = message.slice(size);
      } while (message.size() > 0);

      size_t amountToAllocate = 0;
      for (const auto& part : parts) {
        amountToAllocate += part.size;
      }

      if (addNullTerminator) {
        // Add space for the null-terminator.
        amountToAllocate += 1;
      }

      kj::Array<kj::byte> processedMessage = kj::heapArray<kj::byte>(amountToAllocate);
      size_t currentIndex = 0; // Current index into processedMessage.
      for (const auto& part : parts) {
        memcpy(&processedMessage[currentIndex], part.buffer.begin(), part.size);
        // We need to use `part.size` to determine the number of useful bytes, since data after
        // `part.size` is unused (and probably junk).
        currentIndex += part.size;
      }

      if (addNullTerminator) {
        processedMessage[currentIndex++] = '\0';
      }

      KJ_ASSERT(currentIndex == processedMessage.size());

      return kj::mv(processedMessage);
    }

    void reset() {
      // Resets the (de)compression context. This should only be called when the (de)compressor uses
      // client/server_no_context_takeover.
      switch (mode) {
        case Mode::COMPRESS: {
          KJ_ASSERT(deflateReset(&ctx) == Z_OK, "deflateReset() failed.");
          break;
        }
        case Mode::DECOMPRESS: {
          KJ_ASSERT(inflateReset(&ctx) == Z_OK, "inflateReset failed.");
          break;
        }
      }

    }

  private:
    kj::OneOf<Result, ProtocolError> pumpOnce() {
      // Prepares Zlib's internal state for a call to deflate/inflate, then calls the relevant
      // function to process the input buffer. It is assumed that the caller has already set up
      // Zlib's input buffer.
      //
      // Since calls to deflate/inflate will process data until the input is empty, or until the
      // output is full, multiple calls to `pumpOnce()` may be required to process the entire
      // message. We're done processing once either `result` is `Z_STREAM_END`, or we get
      // `Z_BUF_ERROR` and did not write any more output.
      size_t bufSize = 4096;
      Array<kj::byte> buffer = kj::heapArray<kj::byte>(bufSize);
      ctx.next_out = buffer.begin();
      ctx.avail_out = bufSize;

      int result = Z_OK;

      switch (mode) {
        case Mode::COMPRESS:
          result = deflate(&ctx, Z_SYNC_FLUSH);
          KJ_REQUIRE(result == Z_OK || result == Z_BUF_ERROR || result == Z_STREAM_END,
                      "Compression failed", result);
          break;
        case Mode::DECOMPRESS:
          result = inflate(&ctx, Z_SYNC_FLUSH);
          // inflate() returns Z_DATA_ERROR if the provided input is not valid compressed data.
          // Return a protocol error in that case.
          if (result == Z_DATA_ERROR) {
              return ProtocolError {
                  .statusCode = 1002,
                  .description = "Invalid compressed data"};
          }
          KJ_REQUIRE(result == Z_OK || result == Z_BUF_ERROR || result == Z_STREAM_END,
                      "Decompression failed", result, " with reason", ctx.msg);
          break;
      }

      return Result {
        result,
        kj::mv(buffer),
        bufSize - ctx.avail_out,
      };
    }

    kj::OneOf<kj::Vector<Result>, ProtocolError> processLoop(kj::Maybe<size_t> maxSize) {
      // Since Zlib buffers the writes, we want to continue processing until there's nothing left.
      kj::Vector<Result> output;
      size_t totalBytesProcessed = 0;
      for (;;) {
        KJ_SWITCH_ONEOF(pumpOnce()) {
          KJ_CASE_ONEOF(protocolError, ProtocolError) {
            return kj::mv(protocolError);
          }
          KJ_CASE_ONEOF(result, Result) {
            auto status = result.processResult;
            auto bytesProcessed = result.size;
            if (bytesProcessed > 0) {
              output.add(kj::mv(result));
              totalBytesProcessed += bytesProcessed;
              KJ_IF_SOME(m, maxSize) {
                // This is only non-null for `receive` calls, so we must be decompressing. We don't want
                // the decompressed message to OOM us, so let's make sure it's not too big.
                if (totalBytesProcessed > m) {
                  return ProtocolError {
                      .statusCode = 1009,
                      .description = "Message is too large"};
                }
              }
            }

            if ((ctx.avail_in == 0 && ctx.avail_out != 0) || status == Z_STREAM_END) {
              // If we're out of input to consume, and we have space in the output buffer, then we must
              // have flushed the remaining message, so we're done pumping. Alternatively, if we found a
              // BFINAL deflate block, then we know the stream is completely finished.
              if (status == Z_STREAM_END) {
                reset();
              }
              return kj::mv(output);
            }
          }
        }
      }
    }

    Mode mode;
    z_stream ctx = {};
  };

  ZlibContext& getZlibContext(ZlibContext::Mode mode) {
    // Initialize each direction independently, only when processing a compressed data message.
    auto& context = mode == ZlibContext::Mode::COMPRESS ? compressionContext : decompressionContext;
    KJ_IF_SOME(c, context) {
      return c;
    }
    return context.emplace(mode, KJ_ASSERT_NONNULL(compressionConfig));
  }
#endif // KJ_HAS_ZLIB

  static constexpr byte OPCODE_CONTINUATION = 0;
  static constexpr byte OPCODE_TEXT         = 1;
  static constexpr byte OPCODE_BINARY       = 2;
  static constexpr byte OPCODE_CLOSE        = 8;
  static constexpr byte OPCODE_PING         = 9;
  static constexpr byte OPCODE_PONG         = 10;

  static constexpr byte OPCODE_FIRST_CONTROL = 8;
  static constexpr byte OPCODE_MAX = 15;

  // ---------------------------------------------------------------------------

  kj::Own<kj::AsyncIoStream> stream;
  kj::Maybe<EntropySource&> maskKeyGenerator;
  kj::Maybe<CompressionParameters> compressionConfig;
  WebSocketErrorHandler& errorHandler;
#if KJ_HAS_ZLIB
  kj::Maybe<ZlibContext> compressionContext;
  kj::Maybe<ZlibContext> decompressionContext;
#endif // KJ_HAS_ZLIB

  bool hasSentClose = false;
  bool disconnected = false;
  bool currentlySending = false;
  Header sendHeader;

  struct ControlMessage {
    byte opcode;
    kj::Array<byte> payload;
    kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> fulfiller;

    ControlMessage(
        byte opcodeParam,
        kj::Array<byte> payloadParam,
        kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> fulfillerParam)
        : opcode(opcodeParam), payload(kj::mv(payloadParam)), fulfiller(kj::mv(fulfillerParam)) {
      KJ_REQUIRE(opcode <= OPCODE_MAX);
    }
  };

  kj::Maybe<kj::Exception> receiveException;
  // If set, all future calls to receive() will throw this exception.

  kj::Maybe<ControlMessage> queuedControlMessage;
  // queuedControlMessage holds the body of the next control message to write; it is cleared when the message is
  // written.
  //
  // It may be overwritten; for example, if a more recent ping arrives before the pong is actually written, we can
  // update this value to instead respond to the more recent ping. If a bad frame shows up, we can overwrite any
  // queued pong with a Close message.
  //
  // Currently, this holds either a Close or a Pong.

  kj::Maybe<kj::Promise<void>> sendingControlMessage;
  // If a control message is being sent asynchronously (e.g., a Pong in response to a Ping), this is a
  // promise for the completion of that send.
  //
  // Additionally, this member is used if we need to block our first send on WebSocket startup,
  // e.g. because we need to wait for HTTP handshake writes to flush before we can start sending
  // WebSocket data. `sendingControlMessage` was overloaded for this use case because the logic is the same.
  // Perhaps it should be renamed to `blockSend` or `writeQueue`.

  uint fragmentOpcode = 0;
  bool fragmentCompressed = false;
  // For fragmented messages, was the first frame compressed?
  // Note that subsequent frames of a compressed message will not set the RSV1 bit.
  kj::Vector<kj::Array<byte>> fragments;
  // If `fragments` is non-empty, we've already received some fragments of a message.
  // `fragmentOpcode` is the original opcode.

  kj::Array<byte> recvBuffer;
  kj::ArrayPtr<byte> recvData;

  uint64_t sentBytes = 0;
  uint64_t receivedBytes = 0;

  kj::Promise<void> sendImpl(byte opcode, kj::ArrayPtr<const byte> message) {
    KJ_REQUIRE(!disconnected, "WebSocket can't send after disconnect()");
    KJ_REQUIRE(!currentlySending, "another message send is already in progress");

    currentlySending = true;

    for (;;) {
      KJ_IF_SOME(p, sendingControlMessage) {
        // Re-check in case of disconnect on a previous loop iteration.
        KJ_REQUIRE(!disconnected, "WebSocket can't send after disconnect()");

        // We recently sent a control message; make sure it's finished before proceeding.
        auto localPromise = kj::mv(p);
        sendingControlMessage = kj::none;
        co_await localPromise;
      } else {
        break;
      }
    }

    // We don't stop the application from sending further messages after close() -- this is the
    // application's error to make. But, we do want to make sure we don't send any PONGs after a
    // close, since that would be our error. So we stack whether we closed for that reason.
    hasSentClose = hasSentClose || opcode == OPCODE_CLOSE;

    Mask mask(maskKeyGenerator);

    bool useCompression = false;
    kj::Maybe<kj::Array<byte>> compressedMessage;
    kj::Array<byte> ownMessage;
    // `message` may be redirected into either owned buffer below. Since coroutine parameters are
    // destroyed after locals, clear the view first, including when an awaited write throws.
    KJ_DEFER(message = nullptr);
    if (opcode == OPCODE_BINARY || opcode == OPCODE_TEXT) {
      // We can only compress data frames.
#if KJ_HAS_ZLIB
      KJ_IF_SOME(config, compressionConfig) {
        useCompression = true;
        // Compress `message` according to `compressionConfig`s outbound parameters.
        auto& compressor = getZlibContext(ZlibContext::Mode::COMPRESS);
        if (config.outboundNoContextTakeover) {
          // We must reset context on each message.
          compressor.reset();
        }

        KJ_SWITCH_ONEOF(compressor.processMessage(message)) {
          KJ_CASE_ONEOF(error, ProtocolError) {
            KJ_FAIL_REQUIRE("Error compressing websocket message: ", error.description);
          }
          KJ_CASE_ONEOF(compressed, kj::Array<byte>) {
            auto& innerMessage = compressedMessage.emplace(kj::mv(compressed));
            if (message.size() > 0) {
              KJ_ASSERT(innerMessage.asPtr().endsWith({0x00, 0x00, 0xFF, 0xFF}));
              message = innerMessage.first(innerMessage.size() - 4);
              // Strip 0x00 0x00 0xFF 0xFF off the tail.
              // See: https://datatracker.ietf.org/doc/html/rfc7692#section-7.2.1
            } else {
              // RFC 7692 (7.2.3.6) specifies that an empty uncompressed DEFLATE block (0x00) should
              // be built if the compression library doesn't generate data when the input is empty.
              message = compressedMessage.emplace(kj::heapArray<byte>({0x00}));
            }
          }
        }
      }
#endif // KJ_HAS_ZLIB
    }

    if (!mask.isZero()) {
      // Sadness, we have to make a copy to apply the mask.
      ownMessage = kj::heapArray(message);
      mask.apply(ownMessage);
      message = ownMessage;
    }

    kj::ArrayPtr<const byte> sendParts[2];
    sendParts[0] = sendHeader.compose(true, useCompression, opcode, message.size(), mask);
    sendParts[1] = message;
    KJ_ASSERT(!sendHeader.hasRsv2or3(), "RSV bits 2 and 3 must be 0, as we do not currently "
              "support an extension that would set these bits");

    co_await stream->write(sendParts);
    currentlySending = false;

    // Send queued control message if needed.
    if (queuedControlMessage != kj::none) {
      setUpSendingControlMessage();
    };
    sentBytes += sendParts[0].size() + sendParts[1].size();;
  }

  void queueClose(uint16_t code, kj::StringPtr reason, kj::Own<kj::PromiseFulfiller<void>> fulfiller) {
    bool alreadyWaiting = (queuedControlMessage != kj::none);

    // Overwrite any previously-queued message. If there is one, it's just a Pong, and this Close supersedes it.
    auto payload = serializeClose(code, reason);
    queuedControlMessage = ControlMessage(OPCODE_CLOSE, kj::mv(payload), kj::mv(fulfiller));

    if (!alreadyWaiting) {
      setUpSendingControlMessage();
    }
  }

  kj::Array<byte> serializeClose(uint16_t code, kj::StringPtr reason) {
    kj::Array<byte> payload;
    if (code == 1005) {
      KJ_REQUIRE(reason.size() == 0, "WebSocket close code 1005 cannot have a reason");

      // code 1005 -- leave payload empty
    } else {
      payload = heapArray<byte>(reason.size() + 2);
      payload[0] = code >> 8;
      payload[1] = code;
      memcpy(payload.begin() + 2, reason.begin(), reason.size());
    }
    return kj::mv(payload);
  }

  kj::Promise<Message> sendCloseDueToError(uint16_t code, kj::StringPtr reason){
    auto paf = newPromiseAndFulfiller<void>();
    queueClose(code, reason, kj::mv(paf.fulfiller));

    return paf.promise.then([this, code, reason]() -> kj::Promise<Message> {
        return errorHandler.handleWebSocketProtocolError({
            code, reason
          });
      });
  }

  void queuePong(kj::Array<byte> payload) {
    bool alreadyWaitingForPongWrite = false;

    KJ_IF_SOME(controlMessage, queuedControlMessage) {
      if (controlMessage.opcode == OPCODE_CLOSE) {
        // We're currently sending a Close message, which we only do (at least via queuedControlMessage) when we're
        // closing the connection due to error. There's no point queueing a Pong that'll never be sent.
        return;
      } else {
        KJ_ASSERT(controlMessage.opcode == OPCODE_PONG);
        alreadyWaitingForPongWrite = true;
      }
    }

    // Note: According to spec, if the server receives a second ping before responding to the
    //   previous one, it can opt to respond only to the last ping. So we don't have to check if
    //   queuedControlMessage is already non-null.
    queuedControlMessage = ControlMessage(OPCODE_PONG, kj::mv(payload), kj::none);

    if (currentlySending) {
      // There is a message-send in progress, so we cannot write to the stream now.  We will set
      // up the control message write at the end of the message-send.
      return;
    }
    if (alreadyWaitingForPongWrite) {
      // We were already waiting for a pong to be written; don't need to queue another write.
      return;
    }
    setUpSendingControlMessage();
  }

  void setUpSendingControlMessage() {
    KJ_IF_SOME(promise, sendingControlMessage) {
      sendingControlMessage = promise.then([this]() mutable {
        return writeQueuedControlMessage();
      });
    } else {
      sendingControlMessage = writeQueuedControlMessage();
    }
  }

  kj::Promise<void> writeQueuedControlMessage() {
    KJ_IF_SOME(q, queuedControlMessage) {
      byte opcode = q.opcode;
      kj::Array<byte> payload = kj::mv(q.payload);
      auto maybeFulfiller = kj::mv(q.fulfiller);
      queuedControlMessage = kj::none;

      if (hasSentClose || disconnected) {
        KJ_IF_SOME(fulfiller, maybeFulfiller) {
          fulfiller->fulfill();
        }
        co_return;
      }

      Mask mask(maskKeyGenerator);
      if (!mask.isZero()) {
        mask.apply(payload);
      }

      kj::ArrayPtr<const byte> sendParts[2];
      sendParts[0] = sendHeader.compose(true, false, opcode, payload.size(), mask);
      sendParts[1] = payload;
      co_await stream->write(sendParts);
      KJ_IF_SOME(fulfiller, maybeFulfiller) {
        fulfiller->fulfill();
      }
    }
  }

  kj::Promise<void> optimizedPumpTo(WebSocketImpl& other) {
    KJ_IF_SOME(p, other.sendingControlMessage) {
      // We recently sent a control message; make sure it's finished before proceeding.
      auto promise = p.then([this, &other]() {
        return optimizedPumpTo(other);
      });
      other.sendingControlMessage = kj::none;
      return promise;
    }

    if (recvData.size() > 0) {
      // We have some data buffered. Write it first.
      return other.stream->write(recvData)
          .then([this, &other, size = recvData.size()]() {
        recvData = nullptr;
        other.sentBytes += size;
        return optimizedPumpTo(other);
      });
    }

    auto cancelPromise = other.stream->whenWriteDisconnected()
        .then([this]() -> kj::Promise<void> {
      this->abort();
      return KJ_EXCEPTION(DISCONNECTED,
          "destination of WebSocket pump disconnected prematurely");
    });

    // There's no buffered incoming data, so start pumping stream now.
    return stream->pumpTo(*other.stream).then([this, &other](size_t s) -> kj::Promise<void> {
      // WebSocket pumps are expected to include end-of-stream.
      other.disconnected = true;
      other.stream->shutdownWrite();
      receivedBytes += s;
      other.sentBytes += s;
      return kj::READY_NOW;
    }, [&other](kj::Exception&& e) -> kj::Promise<void> {
      // We don't know if it was a read or a write that threw. If it was a read that threw, we need
      // to send a disconnect on the destination. If it was the destination that threw, it
      // shouldn't hurt to disconnect() it again, but we'll catch and squelch any exceptions.
      other.disconnected = true;
      kj::runCatchingExceptions([&other]() { other.stream->shutdownWrite(); });
      return kj::mv(e);
    }).exclusiveJoin(kj::mv(cancelPromise));
  }
};

kj::Own<WebSocket> upgradeToWebSocket(
    kj::Own<kj::AsyncIoStream> stream, HttpInputStreamImpl& httpInput, HttpOutputStream& httpOutput,
    kj::Maybe<EntropySource&> maskKeyGenerator,
    kj::Maybe<CompressionParameters> compressionConfig = kj::none,
    kj::Maybe<WebSocketErrorHandler&> errorHandler = kj::none) {
  // Create a WebSocket upgraded from an HTTP stream.
  auto releasedBuffer = httpInput.releaseBuffer();
  return kj::heap<WebSocketImpl>(kj::mv(stream), maskKeyGenerator,
                                 kj::mv(compressionConfig), errorHandler,
                                 kj::mv(releasedBuffer.buffer),
                                 releasedBuffer.leftover, httpOutput.flush());
}

}  // namespace

kj::Own<WebSocket> newWebSocket(kj::Own<kj::AsyncIoStream> stream,
                                kj::Maybe<EntropySource&> maskKeyGenerator,
                                kj::Maybe<CompressionParameters> compressionConfig,
                                kj::Maybe<WebSocketErrorHandler&> errorHandler) {
  return kj::heap<WebSocketImpl>(kj::mv(stream), maskKeyGenerator, kj::mv(compressionConfig), errorHandler);
}

static kj::Promise<void> pumpWebSocketLoop(WebSocket& from, WebSocket& to) {
  try {
    while (true) {
      auto message = co_await from.receive();
      KJ_SWITCH_ONEOF(message) {
        KJ_CASE_ONEOF(text, kj::String) {
          co_await to.send(text);
        }
        KJ_CASE_ONEOF(data, kj::Array<byte>) {
          co_await to.send(data);
        }
        KJ_CASE_ONEOF(close, WebSocket::Close) {
          // Once a close has passed through, the pump is complete.
          co_await to.close(close.code, close.reason);
          co_return;
        }
      }
      // continue the loop
    }
  } catch (...) {
    // We don't know if it was a read or a write that threw. If it was a read that threw, we need
    // to send a disconnect on the destination. If it was the destination that threw, it
    // shouldn't hurt to disconnect() it again, but we'll catch and squelch any exceptions.
    kj::runCatchingExceptions([&to]() { to.disconnect(); });

    // In any case, this error broke the pump. We should propagate it out as the pump result.
    throw;
  }
}

kj::Promise<void> WebSocket::pumpTo(WebSocket& other) {
  KJ_IF_SOME(p, other.tryPumpFrom(*this)) {
    // Yay, optimized pump!
    return kj::mv(p);
  } else {
    // Fall back to default implementation.
    return kj::evalNow([&]() {
      auto cancelPromise = other.whenAborted().then([this]() -> kj::Promise<void> {
        this->abort();
        return KJ_EXCEPTION(DISCONNECTED,
            "destination of WebSocket pump disconnected prematurely");
      });
      return pumpWebSocketLoop(*this, other).exclusiveJoin(kj::mv(cancelPromise));
    });
  }
}

kj::Maybe<kj::Promise<void>> WebSocket::tryPumpFrom(WebSocket& other) {
  return kj::none;
}

namespace {

class WebSocketPipeImpl final: public WebSocket, public kj::Refcounted {
  // Represents one direction of a WebSocket pipe.
  //
  // This class behaves as a "loopback" WebSocket: a message sent using send() is received using
  // receive(), on the same object. This is *not* how WebSocket implementations usually behave.
  // But, this object is actually used to implement only one direction of a bidirectional pipe. At
  // another layer above this, the pipe is actually composed of two WebSocketPipeEnd instances,
  // which layer on top of two WebSocketPipeImpl instances representing the two directions. So,
  // send() calls on a WebSocketPipeImpl instance always come from one of the two WebSocketPipeEnds
  // while receive() calls come from the other end.

public:
  ~WebSocketPipeImpl() noexcept(false) {
    KJ_DTOR_REQUIRE(state == kj::none || ownState.get() != nullptr,
        "destroying WebSocketPipe with operation still in-progress; probably going to segfault");
  }

  void abort() override {
    KJ_IF_SOME(s, state) {
      s.abort();
    } else {
      ownState = heap<Aborted>();
      state = *ownState;

      abortedEvent.signal();
    }
  }

  kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
    KJ_IF_SOME(s, state) {
      co_await s.send(message);
    } else {
      co_await newAdaptedPromise<void, BlockedSend>(*this, MessagePtr(message));
    }
    transferredBytes += message.size();
  }

  kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
    KJ_IF_SOME(s, state) {
      co_await s.send(message);
    } else {
      co_await newAdaptedPromise<void, BlockedSend>(*this, MessagePtr(message));
    }
    transferredBytes += message.size();
  }

  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    KJ_IF_SOME(s, state) {
      co_await s.close(code, reason);
    } else {
      co_await newAdaptedPromise<void, BlockedSend>(*this, MessagePtr(ClosePtr { code, reason }));
    }
    transferredBytes += reason.size() + 2;
  }

  void disconnect() override {
    KJ_IF_SOME(s, state) {
      s.disconnect();
    } else {
      ownState = heap<Disconnected>();
      state = *ownState;
    }
  }
  kj::Promise<void> whenAborted() override {
    return abortedEvent.whenSignaled();
  }
  kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
    KJ_IF_SOME(s, state) {
      return s.tryPumpFrom(other);
    } else {
      return newAdaptedPromise<void, BlockedPumpFrom>(*this, other);
    }
  }

  kj::Promise<Message> receive(size_t maxSize) override {
    KJ_IF_SOME(s, state) {
      return s.receive(maxSize);
    } else {
      return newAdaptedPromise<Message, BlockedReceive>(*this, maxSize);
    }
  }
  kj::Promise<void> pumpTo(WebSocket& other) override {
    auto onAbort = other.whenAborted().then([]() -> kj::Promise<void> {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket was aborted");
    });

    return pumpToNoAbort(other).exclusiveJoin(kj::mv(onAbort));
  }

  kj::Promise<void> pumpToNoAbort(WebSocket& other) {
    KJ_IF_SOME(s, state) {
      auto before = other.receivedByteCount();
      KJ_DEFER(transferredBytes += other.receivedByteCount() - before);
      co_await s.pumpTo(other);
    } else {
      co_await newAdaptedPromise<void, BlockedPumpTo>(*this, other);
    }
  }

  uint64_t sentByteCount() override {
    return transferredBytes;
  }
  uint64_t receivedByteCount() override {
    return transferredBytes;
  }

  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    KJ_UNREACHABLE;
  };

  kj::Maybe<WebSocket&> destinationPumpingTo;
  kj::Maybe<WebSocket&> destinationPumpingFrom;
  // Tracks the outstanding pumpTo() and tryPumpFrom() calls currently running on the
  // WebSocketPipeEnd, which is the destination side of this WebSocketPipeImpl. This is used by
  // the source end to implement getPreferredExtensions().
  //
  // getPreferredExtensions() does not fit into the model used by all the other methods because it
  // is not directional (not a read nor a write call).

private:
  kj::Maybe<WebSocket&> state;
  // Object-oriented state! If any method call is blocked waiting on activity from the other end,
  // then `state` is non-null and method calls should be forwarded to it. If no calls are
  // outstanding, `state` is null.

  kj::Own<WebSocket> ownState;

  uint64_t transferredBytes = 0;

  StickyFlag abortedEvent;

  void endState(WebSocket& obj) {
    KJ_IF_SOME(s, state) {
      if (&s == &obj) {
        state = kj::none;
      }
    }
  }

  struct ClosePtr {
    uint16_t code;
    kj::StringPtr reason;
  };
  typedef kj::OneOf<kj::ArrayPtr<const char>, kj::ArrayPtr<const byte>, ClosePtr> MessagePtr;

  class BlockedSend final: public WebSocket {
  public:
    BlockedSend(kj::PromiseFulfiller<void>& fulfiller, WebSocketPipeImpl& pipe, MessagePtr message)
        : fulfiller(fulfiller), pipe(pipe), message(kj::mv(message)) {
      KJ_REQUIRE(pipe.state == kj::none);
      pipe.state = *this;
    }
    ~BlockedSend() noexcept(false) {
      pipe.endState(*this);
    }

    void abort() override {
      canceler.cancel("other end of WebSocketPipe was destroyed");
      fulfiller.reject(KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed"));
      pipe.endState(*this);
      pipe.abort();
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    void disconnect() override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      fulfiller.fulfill();
      pipe.endState(*this);
      KJ_SWITCH_ONEOF(message) {
        KJ_CASE_ONEOF(arr, kj::ArrayPtr<const char>) {
          return Message(kj::str(arr));
        }
        KJ_CASE_ONEOF(arr, kj::ArrayPtr<const byte>) {
          auto copy = kj::heapArray<byte>(arr.size());
          memcpy(copy.begin(), arr.begin(), arr.size());
          return Message(kj::mv(copy));
        }
        KJ_CASE_ONEOF(close, ClosePtr) {
          return Message(Close { close.code, kj::str(close.reason) });
        }
      }
      KJ_UNREACHABLE;
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      kj::Promise<void> promise = nullptr;
      KJ_SWITCH_ONEOF(message) {
        KJ_CASE_ONEOF(arr, kj::ArrayPtr<const char>) {
          promise = other.send(arr);
        }
        KJ_CASE_ONEOF(arr, kj::ArrayPtr<const byte>) {
          promise = other.send(arr);
        }
        KJ_CASE_ONEOF(close, ClosePtr) {
          promise = other.close(close.code, close.reason);
        }
      }
      return canceler.wrap(promise.then([this,&other]() {
        canceler.release();
        fulfiller.fulfill();
        pipe.endState(*this);
        return pipe.pumpTo(other);
      }, [this](kj::Exception&& e) -> kj::Promise<void> {
        canceler.release();
        fulfiller.reject(e.clone());
        pipe.endState(*this);
        return kj::mv(e);
      }));
    }

  uint64_t sentByteCount() override {
    KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
  }
  uint64_t receivedByteCount() override {
    KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
   }

  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    KJ_UNREACHABLE;
  };

  private:
    kj::PromiseFulfiller<void>& fulfiller;
    WebSocketPipeImpl& pipe;
    MessagePtr message;
    Canceler canceler;
  };

  class BlockedPumpFrom final: public WebSocket {
  public:
    BlockedPumpFrom(kj::PromiseFulfiller<void>& fulfiller, WebSocketPipeImpl& pipe,
                    WebSocket& input)
        : fulfiller(fulfiller), pipe(pipe), input(input) {
      KJ_REQUIRE(pipe.state == kj::none);
      pipe.state = *this;
    }
    ~BlockedPumpFrom() noexcept(false) {
      pipe.endState(*this);
    }

    void abort() override {
      canceler.cancel("other end of WebSocketPipe was destroyed");
      fulfiller.reject(KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed"));
      pipe.endState(*this);
      pipe.abort();
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    void disconnect() override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      KJ_FAIL_ASSERT("another message send is already in progress");
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message receive is already in progress");
      return canceler.wrap(input.receive(maxSize)
          .then([this](Message message) {
        if (message.is<Close>()) {
          canceler.release();
          fulfiller.fulfill();
          pipe.endState(*this);
        }
        return kj::mv(message);
      }, [this](kj::Exception&& e) -> Message {
        canceler.release();
        fulfiller.reject(e.clone());
        pipe.endState(*this);
        kj::throwRecoverableException(kj::mv(e));
        return Message(kj::String());
      }));
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message receive is already in progress");
      return canceler.wrap(input.pumpTo(other)
          .then([this]() {
        canceler.release();
        fulfiller.fulfill();
        pipe.endState(*this);
      }, [this](kj::Exception&& e) {
        canceler.release();
        fulfiller.reject(e.clone());
        pipe.endState(*this);
        kj::throwRecoverableException(kj::mv(e));
      }));
    }

    uint64_t sentByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    uint64_t receivedByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }

    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      KJ_UNREACHABLE;
    };

  private:
    kj::PromiseFulfiller<void>& fulfiller;
    WebSocketPipeImpl& pipe;
    WebSocket& input;
    Canceler canceler;
  };

  class BlockedReceive final: public WebSocket {
  public:
    BlockedReceive(kj::PromiseFulfiller<Message>& fulfiller, WebSocketPipeImpl& pipe,
                   size_t maxSize)
        : fulfiller(fulfiller), pipe(pipe), maxSize(maxSize) {
      KJ_REQUIRE(pipe.state == kj::none);
      pipe.state = *this;
    }
    ~BlockedReceive() noexcept(false) {
      pipe.endState(*this);
    }

    void abort() override {
      canceler.cancel("other end of WebSocketPipe was destroyed");
      fulfiller.reject(KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed"));
      pipe.endState(*this);
      pipe.abort();
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      auto copy = kj::heapArray<byte>(message.size());
      memcpy(copy.begin(), message.begin(), message.size());
      fulfiller.fulfill(Message(kj::mv(copy)));
      pipe.endState(*this);
      return kj::READY_NOW;
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      fulfiller.fulfill(Message(kj::str(message)));
      pipe.endState(*this);
      return kj::READY_NOW;
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      fulfiller.fulfill(Message(Close { code, kj::str(reason) }));
      pipe.endState(*this);
      return kj::READY_NOW;
    }
    void disconnect() override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      fulfiller.reject(KJ_EXCEPTION(DISCONNECTED, "WebSocket disconnected"));
      pipe.endState(*this);
      pipe.disconnect();
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      KJ_REQUIRE(canceler.isEmpty(), "already pumping");
      return canceler.wrap(other.receive(maxSize).then([this,&other](Message message) {
        canceler.release();
        fulfiller.fulfill(kj::mv(message));
        pipe.endState(*this);
        return other.pumpTo(pipe);
      }, [this](kj::Exception&& e) -> kj::Promise<void> {
        canceler.release();
        fulfiller.reject(e.clone());
        pipe.endState(*this);
        return kj::mv(e);
      }));
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      KJ_FAIL_ASSERT("another message receive is already in progress");
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      KJ_FAIL_ASSERT("another message receive is already in progress");
    }

    uint64_t sentByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    uint64_t receivedByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }

    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      KJ_UNREACHABLE;
    };

  private:
    kj::PromiseFulfiller<Message>& fulfiller;
    WebSocketPipeImpl& pipe;
    size_t maxSize;
    Canceler canceler;
  };

  class BlockedPumpTo final: public WebSocket {
  public:
    BlockedPumpTo(kj::PromiseFulfiller<void>& fulfiller, WebSocketPipeImpl& pipe, WebSocket& output)
        : fulfiller(fulfiller), pipe(pipe), output(output) {
      KJ_REQUIRE(pipe.state == kj::none);
      pipe.state = *this;
    }
    ~BlockedPumpTo() noexcept(false) {
      pipe.endState(*this);
    }

    void abort() override {
      canceler.cancel("other end of WebSocketPipe was destroyed");

      // abort() is called when the pipe end is dropped. This should be treated as disconnecting,
      // so pumpTo() should complete normally.
      fulfiller.fulfill();

      pipe.endState(*this);
      pipe.abort();
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message send is already in progress");
      return canceler.wrap(output.send(message));
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message send is already in progress");
      return canceler.wrap(output.send(message));
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message send is already in progress");
      return canceler.wrap(output.close(code, reason).then([this]() {
        // A pump is expected to end upon seeing a Close message.
        canceler.release();
        pipe.endState(*this);
        fulfiller.fulfill();
      }, [this](kj::Exception&& e) {
        canceler.release();
        pipe.endState(*this);
        fulfiller.reject(e.clone());
        kj::throwRecoverableException(kj::mv(e));
      }));
    }
    void disconnect() override {
      KJ_REQUIRE(canceler.isEmpty(), "another message send is already in progress");

      output.disconnect();
      pipe.endState(*this);
      fulfiller.reject(KJ_EXCEPTION(DISCONNECTED, "WebSocket::disconnect() ended the pump"));
      pipe.disconnect();
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      KJ_REQUIRE(canceler.isEmpty(), "another message send is already in progress");
      return canceler.wrap(other.pumpTo(output).then([this]() {
        canceler.release();
        pipe.endState(*this);
        fulfiller.fulfill();
      }, [this](kj::Exception&& e) {
        canceler.release();
        pipe.endState(*this);
        fulfiller.reject(e.clone());
        kj::throwRecoverableException(kj::mv(e));
      }));
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      KJ_FAIL_ASSERT("another message receive is already in progress");
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      KJ_FAIL_ASSERT("another message receive is already in progress");
    }

    uint64_t sentByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    uint64_t receivedByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }

    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      KJ_UNREACHABLE;
    };

  private:
    kj::PromiseFulfiller<void>& fulfiller;
    WebSocketPipeImpl& pipe;
    WebSocket& output;
    Canceler canceler;
  };

  class Disconnected final: public WebSocket {
  public:
    void abort() override {
      // can ignore
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      KJ_FAIL_REQUIRE("can't send() after disconnect()");
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      KJ_FAIL_REQUIRE("can't send() after disconnect()");
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      KJ_FAIL_REQUIRE("can't close() after disconnect()");
    }
    void disconnect() override {
      // redundant; ignore
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      KJ_FAIL_REQUIRE("can't tryPumpFrom() after disconnect()");
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      return KJ_EXCEPTION(DISCONNECTED, "WebSocket disconnected");
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      return kj::READY_NOW;
    }

    uint64_t sentByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    uint64_t receivedByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }

    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      KJ_UNREACHABLE;
    };
  };

  class Aborted final: public WebSocket {
  public:
    void abort() override {
      // can ignore
    }
    kj::Promise<void> whenAborted() override {
      KJ_FAIL_ASSERT("can't get here -- implemented by WebSocketPipeImpl");
    }

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      return KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed");
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      return KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed");
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      return KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed");
    }
    void disconnect() override {
      // redundant; ignore
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      return kj::Promise<void>(KJ_EXCEPTION(DISCONNECTED,
          "other end of WebSocketPipe was destroyed"));
    }

    kj::Promise<Message> receive(size_t maxSize) override {
      return KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed");
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      return KJ_EXCEPTION(DISCONNECTED, "other end of WebSocketPipe was destroyed");
    }

    uint64_t sentByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    uint64_t receivedByteCount() override {
      KJ_FAIL_ASSERT("Bytes are not counted for the individual states of WebSocketPipeImpl.");
    }
    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      KJ_UNREACHABLE;
    };
  };
};

class WebSocketPipeEnd final: public WebSocket {
public:
  WebSocketPipeEnd(kj::Rc<WebSocketPipeImpl>&& in, kj::Rc<WebSocketPipeImpl>&& out)
      : in(kj::mv(in)), out(kj::mv(out)) {}
  ~WebSocketPipeEnd() noexcept(false) {
    in->abort();
    out->abort();
  }

  kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
    return out->send(message);
  }
  kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
    return out->send(message);
  }
  kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
    return out->close(code, reason);
  }
  void disconnect() override {
    out->disconnect();
  }
  void abort() override {
    in->abort();
    out->abort();
  }
  kj::Promise<void> whenAborted() override {
    return out->whenAborted();
  }
  kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
    KJ_REQUIRE(in->destinationPumpingFrom == kj::none, "can only call tryPumpFrom() once at a time");
    // By convention, we store the WebSocket reference on `in`.
    in->destinationPumpingFrom = other;
    auto deferredUnregister = kj::defer([this]() { in->destinationPumpingFrom = kj::none; });
    KJ_IF_SOME(p, out->tryPumpFrom(other)) {
      return p.attach(kj::mv(deferredUnregister));
    } else {
      return kj::none;
    }
  }

  kj::Promise<Message> receive(size_t maxSize) override {
    return in->receive(maxSize);
  }
  kj::Promise<void> pumpTo(WebSocket& other) override {
    KJ_REQUIRE(in->destinationPumpingTo == kj::none, "can only call pumpTo() once at a time");
    // By convention, we store the WebSocket reference on `in`.
    in->destinationPumpingTo = other;
    auto deferredUnregister = kj::defer([this]() { in->destinationPumpingTo = kj::none; });
    return in->pumpTo(other).attach(kj::mv(deferredUnregister));
  }

  uint64_t sentByteCount() override { return out->sentByteCount(); }
  uint64_t receivedByteCount() override { return in->sentByteCount(); }

  kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
    // We want to forward this call to whatever WebSocket the other end of the pipe is pumping
    // to/from, if any. We'll check them in an arbitrary order and take the first one we see.
    // But really, the hope is that both destinationPumpingTo and destinationPumpingFrom are in fact
    // the same object. If they aren't the same, then it's not really clear whose extensions we
    // should prefer; the choice here is arbitrary.
    KJ_IF_SOME(ws, out->destinationPumpingTo) {
      KJ_IF_SOME(result, ws.getPreferredExtensions(ctx)) {
        return kj::mv(result);
      }
    }
    KJ_IF_SOME(ws, out->destinationPumpingFrom) {
      KJ_IF_SOME(result, ws.getPreferredExtensions(ctx)) {
        return kj::mv(result);
      }
    }
    return kj::none;
  };

private:
  kj::Rc<WebSocketPipeImpl> in;
  kj::Rc<WebSocketPipeImpl> out;
};

}  // namespace

WebSocketPipe newWebSocketPipe() {
  auto pipe1 = kj::rc<WebSocketPipeImpl>();
  auto pipe2 = kj::rc<WebSocketPipeImpl>();

  auto end1 = kj::heap<WebSocketPipeEnd>(pipe1.addRef(), pipe2.addRef());
  auto end2 = kj::heap<WebSocketPipeEnd>(kj::mv(pipe2), kj::mv(pipe1));

  return { { kj::mv(end1), kj::mv(end2) } };
}

// =======================================================================================
class AsyncIoStreamWithInitialBuffer final: public kj::AsyncIoStream {
  // An AsyncIoStream implementation that accepts an initial buffer of data
  // to be read out first, and is optionally capable of deferring writes
  // until a given waitBeforeSend promise is fulfilled.
  //
  // Instances are created with a leftoverBackingBuffer (a kj::Array<byte>)
  // and a leftover kj::ArrayPtr<byte> that provides a view into the backing
  // buffer representing the queued data that is pending to be read. Calling
  // tryRead will consume the data from the leftover first. Once leftover has
  // been fully consumed, reads will defer to the underlying stream.
public:
  AsyncIoStreamWithInitialBuffer(kj::Own<kj::AsyncIoStream> stream,
                                 kj::Array<byte> leftoverBackingBuffer,
                                 kj::ArrayPtr<byte> leftover)
                                 : stream(kj::mv(stream)),
                                   leftoverBackingBuffer(kj::mv(leftoverBackingBuffer)),
                                   leftover(leftover) {}

  void shutdownWrite() override {
    stream->shutdownWrite();
  }

  // AsyncInputStream
  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    KJ_REQUIRE(maxBytes >= minBytes);
    auto destination = static_cast<byte*>(buffer);

    // If there are at least minBytes available in the leftover buffer...
    if (leftover.size() >= minBytes) {
      // We are going to immediately read up to maxBytes from the leftover buffer...
      auto bytesToCopy = kj::min(maxBytes, leftover.size());
      memcpy(destination, leftover.begin(), bytesToCopy);
      leftover = leftover.slice(bytesToCopy, leftover.size());

      // If we've consumed all of the data in the leftover buffer, drop the view before freeing it.
      if (leftover.size() == 0) {
        leftover = nullptr;
        leftoverBackingBuffer = nullptr;
      }

      return bytesToCopy;
    } else {
      // We know here that leftover.size() is less than minBytes, but it might not
      // be zero. Copy everything from leftover into the destination buffer then read
      // the rest from the underlying stream.
      auto bytesToCopy = leftover.size();
      KJ_DASSERT(bytesToCopy < minBytes);

      if (bytesToCopy > 0) {
        memcpy(destination, leftover.begin(), bytesToCopy);
        leftover = nullptr;
        leftoverBackingBuffer = nullptr;
        minBytes -= bytesToCopy;
        maxBytes -= bytesToCopy;
        KJ_DASSERT(minBytes >= 1);
        KJ_DASSERT(maxBytes >= minBytes);
      }

      return stream->tryRead(destination + bytesToCopy, minBytes, maxBytes)
          .then([bytesToCopy](size_t amount) { return amount + bytesToCopy; });
    }
  }

  Maybe<size_t> tryReadSync(ArrayPtr<byte> buffer, size_t minBytes) override {
    KJ_REQUIRE(buffer.size() >= minBytes);

    if (leftover.size() >= minBytes) {
      // Serve entirely from the leftover buffer.
      auto bytesToCopy = kj::min(buffer.size(), leftover.size());
      buffer.write(leftover.first(bytesToCopy));
      leftover = leftover.slice(bytesToCopy, leftover.size());

      // If we've consumed all of the data in the leftover buffer, drop the view before freeing it.
      if (leftover.size() == 0) {
        leftover = nullptr;
        leftoverBackingBuffer = nullptr;
      }

      return bytesToCopy;
    } else if (leftover.size() == 0) {
      // No leftover data at all; delegate directly to the underlying stream.
      return stream->tryReadSync(buffer, minBytes);
    } else {
      // There is some leftover data, but not enough to satisfy minBytes. We cannot consume the
      // leftover and then ask the underlying stream for the rest: if the underlying stream then
      // declined, we'd have already consumed the leftover, violating the no-side-effects rule.
      return kj::none;
    }
  }

  Maybe<uint64_t> tryGetLength() override {
    // For a CONNECT pipe, we have no idea how much data there is going to be.
    return kj::none;
  }

  kj::Promise<uint64_t> pumpTo(AsyncOutputStream& output,
                               uint64_t amount = kj::maxValue) override {
    return pumpLoop(output, amount, 0);
  }

  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input,
                                               uint64_t amount = kj::maxValue) override {
    return input.pumpTo(*stream, amount);
  }

  // AsyncOutputStream
  Promise<void> write(ArrayPtr<const byte> buffer) override {
    return stream->write(buffer);
  }

  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return stream->write(pieces);
  }

  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    return stream->tryWriteSync(buffer);
  }

  bool tryWriteSync(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    return stream->tryWriteSync(pieces);
  }

  Promise<void> whenWriteDisconnected() override {
    return stream->whenWriteDisconnected();
  }

private:

  kj::Promise<uint64_t> pumpLoop(
      kj::AsyncOutputStream& output,
      uint64_t remaining,
      uint64_t total) {
    // If there is any data remaining in the leftover queue, we'll write it out first to output.
    if (leftover.size() > 0) {
      auto bytesToWrite = kj::min(leftover.size(), remaining);
      return output.write(leftover.first(bytesToWrite)).then(
          [this, &output, remaining, total, bytesToWrite]() mutable -> kj::Promise<uint64_t> {
        leftover = leftover.slice(bytesToWrite, leftover.size());
        // If the leftover buffer has been fully consumed, drop the view before freeing it.
        if (leftover.size() == 0) {
          leftover = nullptr;
          leftoverBackingBuffer = nullptr;
        }
        remaining -= bytesToWrite;
        total += bytesToWrite;

        if (remaining == 0) {
          return total;
        }
        return pumpLoop(output, remaining, total);
      });
    } else {
      // Otherwise, we are just going to defer to stream's pumpTo, making sure to
      // account for the total amount we've already written from the leftover queue.
      return stream->pumpTo(output, remaining).then([total](auto read) {
        return total + read;
      });
    }
  };

  kj::Own<kj::AsyncIoStream> stream;
  kj::Array<byte> leftoverBackingBuffer;
  kj::ArrayPtr<byte> leftover;
};

class AsyncIoStreamWithGuards final: public kj::AsyncIoStream,
                                     private kj::TaskSet::ErrorHandler {
  // This AsyncIoStream adds separate kj::Promise guards to both the input and output,
  // delaying reads and writes until each relevant guard is resolved.
  //
  // When the read guard promise resolves, it may provide a released buffer that will
  // be read out first.
  // The primary use case for this impl is to support pipelined CONNECT calls which
  // optimistically allow outbound writes to happen while establishing the CONNECT
  // tunnel has not yet been completed. If the guard promise rejects, the stream
  // is permanently errored and existing pending calls (reads and writes) are canceled.
public:
  AsyncIoStreamWithGuards(
      kj::Own<kj::AsyncIoStream> inner,
      kj::Promise<kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>> readGuard,
      kj::Promise<void> writeGuard)
      : inner(kj::mv(inner)),
        readGuard(handleReadGuard(kj::mv(readGuard))),
        writeGuard(handleWriteGuard(kj::mv(writeGuard))),
        tasks(*this) {}

  // AsyncInputStream
  Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    if (readGuardReleased) {
      return inner->tryRead(buffer, minBytes, maxBytes);
    }
    return readGuard.addBranch().then([this, buffer, minBytes, maxBytes] {
      return inner->tryRead(buffer, minBytes, maxBytes);
    });
  }

  Maybe<size_t> tryReadSync(ArrayPtr<byte> buffer, size_t minBytes) override {
    if (readGuardReleased) {
      return inner->tryReadSync(buffer, minBytes);
    }
    return kj::none;
  }

  Maybe<uint64_t> tryGetLength() override {
    return kj::none;
  }

  kj::Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount = kj::maxValue) override {
    if (readGuardReleased) {
      return inner->pumpTo(output, amount);
    }
    return readGuard.addBranch().then([this, &output, amount] {
      return inner->pumpTo(output, amount);
    });
  }

  // AsyncOutputStream

  void shutdownWrite() override {
    if (writeGuardReleased) {
      inner->shutdownWrite();
    } else {
      tasks.add(writeGuard.addBranch().then([this]() { inner->shutdownWrite(); }));
    }
  }

  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(AsyncInputStream& input,
                                               uint64_t amount = kj::maxValue) override {
    if (writeGuardReleased) {
      return input.pumpTo(*inner, amount);
    } else {
      return writeGuard.addBranch().then([this,&input,amount]() {
        return input.pumpTo(*inner, amount);
      });
    }
  }

  Promise<void> write(ArrayPtr<const byte> buffer) override {
    if (writeGuardReleased) {
      return inner->write(buffer);
    } else {
      return writeGuard.addBranch().then([this,buffer]() {
        return inner->write(buffer);
      });
    }
  }

  Promise<void> write(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    if (writeGuardReleased) {
      return inner->write(pieces);
    } else {
      return writeGuard.addBranch().then([this, pieces]() {
        return inner->write(pieces);
      });
    }
  }

  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    if (writeGuardReleased) {
      return inner->tryWriteSync(buffer);
    }
    return false;
  }

  bool tryWriteSync(ArrayPtr<const ArrayPtr<const byte>> pieces) override {
    if (writeGuardReleased) {
      return inner->tryWriteSync(pieces);
    }
    return false;
  }

  Promise<void> whenWriteDisconnected() override {
    if (writeGuardReleased) {
      return inner->whenWriteDisconnected();
    } else {
      return writeGuard.addBranch().then([this]() {
        return inner->whenWriteDisconnected();
      }, [](kj::Exception&& e) mutable -> kj::Promise<void> {
        if (e.getType() == kj::Exception::Type::DISCONNECTED) {
          return kj::READY_NOW;
        } else {
          return kj::mv(e);
        }
      });
    }
  }

private:
  kj::Own<kj::AsyncIoStream> inner;
  kj::ForkedPromise<void> readGuard;
  kj::ForkedPromise<void> writeGuard;
  bool readGuardReleased = false;
  bool writeGuardReleased = false;
  kj::TaskSet tasks;
  // Set of tasks used to call `shutdownWrite` after write guard is released.

  void taskFailed(kj::Exception&& exception) override {
    // This `taskFailed` callback is only used when `shutdownWrite` is being called. Because we
    // don't care about DISCONNECTED exceptions when `shutdownWrite` is called we ignore this
    // class of exceptions here.
    if (exception.getType() != kj::Exception::Type::DISCONNECTED) {
      KJ_LOG(ERROR, exception);
    }
  }

  kj::ForkedPromise<void> handleWriteGuard(kj::Promise<void> guard) {
    return guard.then([this]() {
      writeGuardReleased = true;
    }).fork();
  }

  kj::ForkedPromise<void> handleReadGuard(
      kj::Promise<kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>> guard) {
    return guard.then([this](kj::Maybe<HttpInputStreamImpl::ReleasedBuffer> buffer) mutable {
      readGuardReleased = true;
      KJ_IF_SOME(b, buffer) {
        if (b.leftover.size() > 0) {
          // We only need to replace the inner stream if a non-empty buffer is provided.
          inner = heap<AsyncIoStreamWithInitialBuffer>(
              kj::mv(inner),
              kj::mv(b.buffer), b.leftover);
        }
      }
    }).fork();
  }
};

// =======================================================================================

namespace _ { // private implementation details

kj::ArrayPtr<const char> splitNext(kj::ArrayPtr<const char>& cursor, char delimiter) {
  // Consumes and returns the next item in a delimited list.
  //
  // If a delimiter is found:
  //  - `cursor` is updated to point to the rest of the string after the delimiter.
  //  - The text before the delimiter is returned.
  // If no delimiter is found:
  //  - `cursor` is updated to an empty string.
  //  - The text that had been in `cursor` is returned.
  //
  // (It's up to the caller to stop the loop once `cursor` is empty.)
  KJ_IF_SOME(index, cursor.findFirst(delimiter)) {
    auto part = cursor.first(index);
    cursor = cursor.slice(index + 1, cursor.size());
    return part;
  }
  return kj::mv(cursor);
}

void stripLeadingAndTrailingSpace(ArrayPtr<const char>& str) {
  // Remove any leading/trailing spaces from `str`, modifying it in-place.
  while (str.size() > 0 && (str[0] == ' ' || str[0] == '\t')) {
    str = str.slice(1, str.size());
  }
  while (str.size() > 0 && (str.back() == ' ' || str.back() == '\t')) {
    str = str.first(str.size() - 1);
  }
}

kj::Vector<kj::ArrayPtr<const char>> splitParts(kj::ArrayPtr<const char> input, char delim) {
  // Given a string `input` and a delimiter `delim`, split the string into a vector of substrings,
  // separated by the delimiter. Note that leading/trailing whitespace is stripped from each element.
  kj::Vector<kj::ArrayPtr<const char>> parts;

  while (input.size() != 0) {
    auto part = splitNext(input, delim);
    stripLeadingAndTrailingSpace(part);
    parts.add(kj::mv(part));
  }

  return parts;
}

kj::Array<KeyMaybeVal> toKeysAndVals(const kj::ArrayPtr<kj::ArrayPtr<const char>>& params) {
  // Given a collection of parameters (a single offer), parse the parameters into <key, MaybeValue>
  // pairs. If the parameter contains an `=`, we set the `key` to everything before, and the `value`
  // to everything after. Otherwise, we set the `key` to be the entire parameter.
  // Either way, both the key and value (if it exists) are stripped of leading & trailing whitespace.
  auto result = kj::heapArray<KeyMaybeVal>(params.size());
  size_t count = 0;
  for (const auto& param : params) {
    kj::ArrayPtr<const char> key;
    kj::Maybe<kj::ArrayPtr<const char>> value;

    KJ_IF_SOME(index, param.findFirst('=')) {
      // Found '=' so we have a value.
      key = param.first(index);
      stripLeadingAndTrailingSpace(key);
      value = param.slice(index + 1, param.size());
      KJ_IF_SOME(v, value) {
        stripLeadingAndTrailingSpace(v);
      }
    } else {
      key = kj::mv(param);
    }

    result[count].key = kj::mv(key);
    result[count].val = kj::mv(value);
    ++count;
  }
  return kj::mv(result);
}

struct ParamType {
  enum { CLIENT, SERVER } side;
  enum { NO_CONTEXT_TAKEOVER, MAX_WINDOW_BITS } property;
};

inline kj::Maybe<ParamType> parseKeyName(kj::ArrayPtr<const char>& key) {
  // Returns a `ParamType` struct if the `key` is valid and kj::none if invalid.

  if (key == "client_no_context_takeover"_kj) {
    return ParamType { ParamType::CLIENT, ParamType::NO_CONTEXT_TAKEOVER };
  } else if (key == "server_no_context_takeover"_kj) {
    return ParamType { ParamType::SERVER, ParamType::NO_CONTEXT_TAKEOVER };
  } else if (key == "client_max_window_bits"_kj) {
    return ParamType { ParamType::CLIENT, ParamType::MAX_WINDOW_BITS };
  } else if (key == "server_max_window_bits"_kj) {
    return ParamType { ParamType::SERVER, ParamType::MAX_WINDOW_BITS };
  }
  return kj::none;
}

kj::Maybe<UnverifiedConfig> populateUnverifiedConfig(kj::Array<KeyMaybeVal>& params) {
  // Given a collection of <key, MaybeValue> pairs, attempt to populate an `UnverifiedConfig` struct.
  // If the struct cannot be populated, we return null.
  //
  // This function populates the struct with what it finds, it does not perform bounds checking or
  // concern itself with valid `Value`s (so long as the `Value` is non-empty).
  //
  // The following issues would prevent a struct from being populated:
  //  Key issues:
  //    - `Key` is invalid (see `parseKeyName()`).
  //    - `Key` is repeated.
  //  Value issues:
  //    - Got a `Value` when none was expected (only the `max_window_bits` parameters expect values).
  //    - Got an empty `Value` (0 characters, or all whitespace characters).

  if (params.size() > 4) {
    // We expect 4 `Key`s at most, having more implies repeats/invalid keys are present.
    return kj::none;
  }

  UnverifiedConfig config;

  for (auto& param : params) {
    KJ_IF_SOME(paramType, parseKeyName(param.key)) {
      // `Key` is valid, but we still want to check for repeats.
      const auto& side = paramType.side;
      const auto& property = paramType.property;

      if (property == ParamType::NO_CONTEXT_TAKEOVER) {
        auto& takeOverSetting = (side == ParamType::CLIENT) ?
            config.clientNoContextTakeover : config.serverNoContextTakeover;

        if (takeOverSetting == true) {
          // This `Key` is a repeat; invalid config.
          return kj::none;
        }

        if (param.val != kj::none) {
          // The `x_no_context_takeover` parameter shouldn't have a value; invalid config.
          return kj::none;
        }

        takeOverSetting = true;
      } else if (property == ParamType::MAX_WINDOW_BITS) {
        auto& maxBitsSetting =
            (side == ParamType::CLIENT) ? config.clientMaxWindowBits : config.serverMaxWindowBits;

        if (maxBitsSetting != kj::none) {
          // This `Key` is a repeat; invalid config.
          return kj::none;
        }

        KJ_IF_SOME(value, param.val) {
          if (value.size() == 0) {
            // This is equivalent to `x_max_window_bits=`, since we got an "=" we expected a token
            // to follow.
            return kj::none;
          }
          maxBitsSetting = param.val;
        } else {
          // We know we got this `max_window_bits` parameter in a Request/Response, and we also know
          // that it didn't include an "=" (otherwise the value wouldn't be null).
          // It's important to retain the information that the parameter was received *without* a
          // corresponding value, as this may determine whether the offer is valid or not.
          //
          // To retain this information, we'll set `maxBitsSetting` to be an empty ArrayPtr so this
          // can be dealt with properly later.
          maxBitsSetting = ArrayPtr<const char>();
        }
      }
    } else {
      // Invalid parameter.
      return kj::none;
    }
  }
  return kj::mv(config);
}

kj::Maybe<CompressionParameters> validateCompressionConfig(UnverifiedConfig&& config,
    bool isAgreement) {
  // Verifies that the `config` is valid depending on whether we're validating a Request (offer) or
  // a Response (agreement). This essentially consumes the `UnverifiedConfig` and converts it into a
  // `CompressionParameters` struct.
  CompressionParameters result;

  KJ_IF_SOME(serverBits, config.serverMaxWindowBits) {
    if (serverBits.size() == 0) {
      // This means `server_max_window_bits` was passed without a value. Since a value is required,
      // this config is invalid.
      return kj::none;
    } else {
      KJ_IF_SOME(bits, kj::str(serverBits).tryParseAs<size_t>()) {
        if (bits < 8 || 15 < bits) {
          // Out of range -- invalid.
          return kj::none;
        }
        if (isAgreement) {
          result.inboundMaxWindowBits = bits;
        } else {
          result.outboundMaxWindowBits = bits;
        }
      } else {
        // Invalid ABNF, expected 1*DIGIT.
        return kj::none;
      }
    }
  }

  KJ_IF_SOME(clientBits, config.clientMaxWindowBits) {
    if (clientBits.size() == 0) {
      if (!isAgreement) {
        // `client_max_window_bits` does not need to have a value in an offer, let's set it to 15
        // to get the best level of compression.
        result.inboundMaxWindowBits = 15;
      } else {
        // `client_max_window_bits` must have a value in a Response.
        return kj::none;
      }
    } else {
      KJ_IF_SOME(bits, kj::str(clientBits).tryParseAs<size_t>()) {
        if (bits < 8 || 15 < bits) {
          // Out of range -- invalid.
          return kj::none;
        }
        if (isAgreement) {
          result.outboundMaxWindowBits = bits;
        } else {
          result.inboundMaxWindowBits = bits;
        }
      } else {
        // Invalid ABNF, expected 1*DIGIT.
        return kj::none;
      }
    }
  }

  if (isAgreement) {
    result.outboundNoContextTakeover = config.clientNoContextTakeover;
    result.inboundNoContextTakeover = config.serverNoContextTakeover;
  } else {
    result.inboundNoContextTakeover = config.clientNoContextTakeover;
    result.outboundNoContextTakeover = config.serverNoContextTakeover;
  }
  return kj::mv(result);
}

inline kj::Maybe<CompressionParameters> tryExtractParameters(
    kj::Vector<kj::ArrayPtr<const char>>& configuration,
    bool isAgreement) {
  // If the `configuration` is structured correctly and has no invalid parameters/values, we will
  // return a populated `CompressionParameters` struct.
  if (configuration.size() == 1) {
    // Plain `permessage-deflate`.
    return CompressionParameters{};
  }
  auto params = configuration.slice(1, configuration.size());
  auto keyMaybeValuePairs = toKeysAndVals(params);
  // Parse parameter strings into parameter[=value] pairs.
  auto maybeUnverified = populateUnverifiedConfig(keyMaybeValuePairs);
  KJ_IF_SOME(unverified, maybeUnverified) {
    // Parsing succeeded, i.e. the parameter (`key`) names are valid and we don't have
    // values for `x_no_context_takeover` parameters (the configuration is structured correctly).
    // All that's left is to check the `x_max_window_bits` values (if any are present).
    KJ_IF_SOME(validConfig, validateCompressionConfig(kj::mv(unverified), isAgreement)) {
      return kj::mv(validConfig);
    }
  }
  return kj::none;
}

kj::Vector<CompressionParameters> findValidExtensionOffers(StringPtr offers) {
  // A function to be called by the client that wants to offer extensions through
  // `Sec-WebSocket-Extensions`. This function takes the value of the header (a string) and
  // populates a Vector of all the valid offers.
  kj::Vector<CompressionParameters> result;

  auto extensions = splitParts(offers, ',');

  for (const auto& offer : extensions) {
    auto splitOffer = splitParts(offer, ';');
    if (splitOffer.empty() || splitOffer.front() != "permessage-deflate"_kj) {
      continue;
    }
    KJ_IF_SOME(validated, tryExtractParameters(splitOffer, false)) {
      // We need to swap the inbound/outbound properties since `tryExtractParameters` thinks we're
      // parsing as the server (`isAgreement` is false).
      auto tempCtx = validated.inboundNoContextTakeover;
      validated.inboundNoContextTakeover = validated.outboundNoContextTakeover;
      validated.outboundNoContextTakeover = tempCtx;
      auto tempWindow = validated.inboundMaxWindowBits;
      validated.inboundMaxWindowBits = validated.outboundMaxWindowBits;
      validated.outboundMaxWindowBits = tempWindow;
      result.add(kj::mv(validated));
    }
  }

  return kj::mv(result);
}

kj::String generateExtensionRequest(const ArrayPtr<CompressionParameters>& extensions) {
  // Build the `Sec-WebSocket-Extensions` request from the validated parameters.
  constexpr auto EXT = "permessage-deflate"_kj;
  auto offers = kj::heapArray<String>(extensions.size());
  size_t i = 0;
  for (const auto& offer : extensions) {
    offers[i] = kj::str(EXT);
    if (offer.outboundNoContextTakeover) {
      offers[i] = kj::str(offers[i], "; client_no_context_takeover");
    }
    if (offer.inboundNoContextTakeover) {
      offers[i] = kj::str(offers[i], "; server_no_context_takeover");
    }
    if (offer.outboundMaxWindowBits != kj::none) {
      auto w = KJ_ASSERT_NONNULL(offer.outboundMaxWindowBits);
      offers[i] = kj::str(offers[i], "; client_max_window_bits=", w);
    }
    if (offer.inboundMaxWindowBits != kj::none) {
      auto w = KJ_ASSERT_NONNULL(offer.inboundMaxWindowBits);
      offers[i] = kj::str(offers[i], "; server_max_window_bits=", w);
    }
    ++i;
  }
  return kj::strArray(offers, ", ");
}

kj::Maybe<CompressionParameters> tryParseExtensionOffers(StringPtr offers) {
  // Given a string of offers, accept the first valid offer by returning a `CompressionParameters`
  // struct. If there are no valid offers, return `kj::none`.
  auto splitOffers = splitParts(offers, ',');

  for (const auto& offer : splitOffers) {
    auto splitOffer = splitParts(offer, ';');

    if (splitOffer.empty() || splitOffer.front() != "permessage-deflate"_kj) {
      // Extension token was invalid.
      continue;
    }
    KJ_IF_SOME(config, tryExtractParameters(splitOffer, false)) {
      return kj::mv(config);
    }
  }
  return kj::none;
}

kj::Maybe<CompressionParameters> tryParseAllExtensionOffers(StringPtr offers,
    CompressionParameters manualConfig) {
  // Similar to `tryParseExtensionOffers()`, however, this function is called when parsing in
  // `MANUAL_COMPRESSION` mode. In some cases, the server's configuration might not support the
  // `server_no_context_takeover` or `server_max_window_bits` parameters. Essentially, this function
  // will look at all the client's offers, and accept the first one that it can support.
  //
  // We differentiate these functions because in `AUTOMATIC_COMPRESSION` mode, KJ can support these
  // server restricting compression parameters.
  auto splitOffers = splitParts(offers, ',');

  for (const auto& offer : splitOffers) {
    auto splitOffer = splitParts(offer, ';');

    if (splitOffer.empty() || splitOffer.front() != "permessage-deflate"_kj) {
      // Extension token was invalid.
      continue;
    }
    KJ_IF_SOME(config, tryExtractParameters(splitOffer, false)) {
      KJ_IF_SOME(finalConfig, compareClientAndServerConfigs(config, manualConfig)) {
        // Found a compatible configuration between the server's config and client's offer.
        return kj::mv(finalConfig);
      }
    }
  }
  return kj::none;
}

kj::Maybe<CompressionParameters> compareClientAndServerConfigs(CompressionParameters requestConfig,
    CompressionParameters manualConfig) {
  // We start from the `manualConfig` and go through a series of filters to get a compression
  // configuration that both the client and the server can agree upon. If no agreement can be made,
  // we return null.

  CompressionParameters acceptedParameters = manualConfig;

  // We only need to modify `client_no_context_takeover` and `server_no_context_takeover` when
  // `manualConfig` doesn't include them.
  if (manualConfig.inboundNoContextTakeover == false) {
    acceptedParameters.inboundNoContextTakeover = false;
  }

  if (manualConfig.outboundNoContextTakeover == false) {
    acceptedParameters.outboundNoContextTakeover = false;
    if (requestConfig.outboundNoContextTakeover == true) {
      // The client has told the server to not use context takeover. This is not a "hint",
      // rather it is a restriction on the server's configuration. If the server does not support
      // the configuration, it must reject the offer.
      return kj::none;
    }
  }

  // client_max_window_bits
  if (requestConfig.inboundMaxWindowBits != kj::none &&
      manualConfig.inboundMaxWindowBits != kj::none)  {
    // We want `min(requestConfig, manualConfig)` in this case.
    auto reqBits = KJ_ASSERT_NONNULL(requestConfig.inboundMaxWindowBits);
    auto manualBits = KJ_ASSERT_NONNULL(manualConfig.inboundMaxWindowBits);
    if (reqBits < manualBits) {
      acceptedParameters.inboundMaxWindowBits = reqBits;
    }
  } else {
    // We will not reply with `client_max_window_bits`.
    acceptedParameters.inboundMaxWindowBits = kj::none;
  }

  // server_max_window_bits
  if (manualConfig.outboundMaxWindowBits != kj::none) {
    auto manualBits = KJ_ASSERT_NONNULL(manualConfig.outboundMaxWindowBits);
    if (requestConfig.outboundMaxWindowBits != kj::none) {
      // We want `min(requestConfig, manualConfig)` in this case.
      auto reqBits = KJ_ASSERT_NONNULL(requestConfig.outboundMaxWindowBits);
      if (reqBits < manualBits) {
        acceptedParameters.outboundMaxWindowBits = reqBits;
      }
    }
  } else {
    acceptedParameters.outboundMaxWindowBits = kj::none;
    if (requestConfig.outboundMaxWindowBits != kj::none) {
      // The client has told the server to use `server_max_window_bits`. This is not a "hint",
      // rather it is a restriction on the server's configuration. If the server does not support
      // the configuration, it must reject the offer.
      return kj::none;
    }
  }
  return acceptedParameters;
}

kj::String generateExtensionResponse(const CompressionParameters& parameters) {
  // Build the `Sec-WebSocket-Extensions` response from the agreed parameters.
  kj::String response = kj::str("permessage-deflate");
  if (parameters.inboundNoContextTakeover) {
    response = kj::str(response, "; client_no_context_takeover");
  }
  if (parameters.outboundNoContextTakeover) {
    response = kj::str(response, "; server_no_context_takeover");
  }
  if (parameters.inboundMaxWindowBits != kj::none) {
    auto w = KJ_REQUIRE_NONNULL(parameters.inboundMaxWindowBits);
    response = kj::str(response, "; client_max_window_bits=", w);
  }
  if (parameters.outboundMaxWindowBits != kj::none) {
    auto w = KJ_REQUIRE_NONNULL(parameters.outboundMaxWindowBits);
    response = kj::str(response, "; server_max_window_bits=", w);
  }
  return kj::mv(response);
}

kj::OneOf<CompressionParameters, kj::Exception> tryParseExtensionAgreement(
    const Maybe<CompressionParameters>& clientOffer,
    StringPtr agreedParameters) {
  // Like `tryParseExtensionOffers`, but called by the client when parsing the server's Response.
  // If the client must decline the agreement, we want to provide some details about what went wrong
  // (since the client has to fail the connection).
  constexpr auto FAILURE = "Server failed WebSocket handshake: "_kj;
  auto e = KJ_EXCEPTION(FAILED);

  if (clientOffer == kj::none) {
    // We've received extensions when we did not send any in the first place.
    e.setDescription(
        kj::str(FAILURE, "added Sec-WebSocket-Extensions when client did not offer any."));
    return kj::mv(e);
  }

  auto offers = splitParts(agreedParameters, ',');
  if (offers.size() != 1) {
    constexpr auto EXPECT = "expected exactly one extension (permessage-deflate) but received "
                            "more than one."_kj;
    e.setDescription(kj::str(FAILURE, EXPECT));
    return kj::mv(e);
  }
  auto splitOffer = splitParts(offers.front(), ';');

  if (splitOffer.empty() || splitOffer.front() != "permessage-deflate"_kj) {
    e.setDescription(kj::str(FAILURE, "response included a Sec-WebSocket-Extensions value that was "
                                      "not permessage-deflate."));
    return kj::mv(e);
  }

  // Verify the parameters of our single extension, and compare it with the clients original offer.
  KJ_IF_SOME(config, tryExtractParameters(splitOffer, true)) {
    const auto& client = KJ_ASSERT_NONNULL(clientOffer);
    // The server might have ignored the client's hints regarding its compressor's configuration.
    // That's fine, but as the client, we still want to use those outbound compression parameters.
    if (config.outboundMaxWindowBits == kj::none) {
      config.outboundMaxWindowBits = client.outboundMaxWindowBits;
    } else KJ_IF_SOME(value, client.outboundMaxWindowBits) {
      if (value < KJ_ASSERT_NONNULL(config.outboundMaxWindowBits)) {
        // If the client asked for a value smaller than what the server responded with, use the
        // value that the client originally specified.
        config.outboundMaxWindowBits = value;
      }
    }
    if (config.outboundNoContextTakeover == false) {
      config.outboundNoContextTakeover = client.outboundNoContextTakeover;
    }
    return kj::mv(config);
  }

  // There was a problem parsing the server's `Sec-WebSocket-Extensions` response.
  e.setDescription(kj::str(FAILURE, "the Sec-WebSocket-Extensions header in the Response included "
      "an invalid value."));
  return kj::mv(e);
}

} // namespace _ (private)

namespace {

class HeadResponseStream final: public kj::AsyncInputStream {
  // An input stream which returns no data, but `tryGetLength()` returns a specified value. Used
  // for HEAD responses, where the size is known but the body content is not sent.
public:
  HeadResponseStream(kj::Maybe<size_t> expectedLength)
      : expectedLength(expectedLength) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    // TODO(someday): Maybe this should throw? We should not be trying to read the body of a
    // HEAD response.
    return constPromise<size_t, 0>();
  }

  kj::Maybe<size_t> tryReadSync(ArrayPtr<byte> buffer, size_t minBytes) override {
    return size_t(0);
  }

  kj::Maybe<uint64_t> tryGetLength() override {
    return expectedLength;
  }

  kj::Promise<uint64_t> pumpTo(AsyncOutputStream& output, uint64_t amount) override {
    return constPromise<uint64_t, 0>();
  }

private:
  kj::Maybe<size_t> expectedLength;
};

class HttpClientImpl final: public HttpClient,
                            private HttpClientErrorHandler {
public:
  HttpClientImpl(const HttpHeaderTable& responseHeaderTable, kj::Own<kj::AsyncIoStream> rawStream,
                 HttpClientSettings settings)
      : httpInput(*rawStream, responseHeaderTable),
        httpOutput(*rawStream),
        ownStream(kj::mv(rawStream)),
        settings(kj::mv(settings)) {}

  bool canReuse() {
    // Returns true if we can immediately reuse this HttpClient for another message (so all
    // previous messages have been fully read).

    return !upgraded && !closed && httpInput.canReuse() && httpOutput.canReuse();
  }

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    KJ_REQUIRE(method != HttpMethod::CONNECT, "use connect() for CONNECT requests");
    KJ_REQUIRE(!upgraded,
        "can't make further requests on this HttpClient because it has been or is in the process "
        "of being upgraded");
    KJ_REQUIRE(!closed,
        "this HttpClient's connection has been closed by the server or due to an error");
    KJ_REQUIRE(httpOutput.canReuse(),
        "can't start new request until previous request body has been fully written");

    kj::String lengthStr;
    kj::StringPtr connectionHeaders[HttpHeaders::CONNECTION_HEADERS_COUNT];

    bool isGet = method == HttpMethod::GET || method == HttpMethod::HEAD;
    bool hasBody;

    KJ_IF_SOME(s, expectedBodySize) {
      if (isGet && s == 0) {
        // GET with empty body; don't send any Content-Length.
        hasBody = false;
      } else {
        lengthStr = kj::str(s);
        connectionHeaders[HttpHeaders::BuiltinIndices::CONTENT_LENGTH] = lengthStr;
        hasBody = true;
      }
    } else {
      if (isGet && headers.get(HttpHeaderId::TRANSFER_ENCODING) == kj::none) {
        // GET with empty body; don't send any Transfer-Encoding.
        hasBody = false;
      } else {
        // HACK: Normally GET requests shouldn't have bodies. But, if the caller set a
        //   Transfer-Encoding header on a GET, we use this as a special signal that it might
        //   actually want to send a body. This allows pass-through of a GET request with a chunked
        //   body to "just work". We strongly discourage writing any new code that sends
        //   full-bodied GETs.
        connectionHeaders[HttpHeaders::BuiltinIndices::TRANSFER_ENCODING] = "chunked";
        hasBody = true;
      }
    }

    // Serialize before dropping the close watcher: serializeRequest() throws for an invalid URL,
    // and the connection must then stay as usable as it was.
    auto headerText = headers.serializeRequest(method, url, connectionHeaders);
    closeWatcherTask = kj::none;
    httpOutput.writeHeaders(kj::mv(headerText));

    kj::Own<kj::AsyncOutputStream> bodyStream;
    if (!hasBody) {
      // No entity-body.
      httpOutput.finishBody();
      bodyStream = heap<HttpNullEntityWriter>();
    } else KJ_IF_SOME(s, expectedBodySize) {
      bodyStream = heap<HttpFixedLengthEntityWriter>(httpOutput, s);
    } else {
      bodyStream = heap<HttpChunkedEntityWriter>(httpOutput);
    }

    auto id = ++counter;

    auto responsePromise = httpInput.readResponseHeaders().then(
        [this,method,id](HttpHeaders::ResponseOrProtocolError&& responseOrProtocolError)
            -> HttpClient::Response {
      KJ_SWITCH_ONEOF(responseOrProtocolError) {
        KJ_CASE_ONEOF(response, HttpHeaders::Response) {
          auto& responseHeaders = httpInput.getHeaders();
          HttpClient::Response result {
            response.statusCode,
            response.statusText,
            &responseHeaders,
            httpInput.getEntityBody(
                HttpInputStreamImpl::RESPONSE, method, response.statusCode, responseHeaders)
          };

          if (fastCaseCmp<'c', 'l', 'o', 's', 'e'>(
              responseHeaders.get(HttpHeaderId::CONNECTION).orDefault(nullptr).cStr())) {
            closed = true;
          } else if (counter == id) {
            watchForClose();
          } else {
            // Another request was already queued after this one, so we don't want to watch for
            // stream closure because we're fully expecting another response.
          }
          return result;
        }
        KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
          closed = true;
          return settings.errorHandler.orDefault(*this).handleProtocolError(
              kj::mv(protocolError));
        }
      }

      KJ_UNREACHABLE;
    });

    return { kj::mv(bodyStream), kj::mv(responsePromise) };
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const HttpHeaders& headers) override {
    KJ_REQUIRE(!upgraded,
        "can't make further requests on this HttpClient because it has been or is in the process "
        "of being upgraded");
    KJ_REQUIRE(!closed,
        "this HttpClient's connection has been closed by the server or due to an error");
    closeWatcherTask = kj::none;

    // Mark upgraded for now, even though the upgrade could fail, because we can't allow pipelined
    // requests in the meantime.
    upgraded = true;

    byte keyBytes[16]{};
    KJ_ASSERT_NONNULL(settings.entropySource,
        "can't use openWebSocket() because no EntropySource was provided when creating the "
        "HttpClient").generate(keyBytes);
    auto keyBase64 = kj::encodeBase64(keyBytes);
    kj::Maybe<kj::String> offeredExtensions;

    kj::StringPtr connectionHeaders[HttpHeaders::WEBSOCKET_CONNECTION_HEADERS_COUNT];
    connectionHeaders[HttpHeaders::BuiltinIndices::CONNECTION] = "Upgrade";
    connectionHeaders[HttpHeaders::BuiltinIndices::UPGRADE] = "websocket";
    connectionHeaders[HttpHeaders::BuiltinIndices::SEC_WEBSOCKET_VERSION] = "13";
    connectionHeaders[HttpHeaders::BuiltinIndices::SEC_WEBSOCKET_KEY] = keyBase64;

    kj::Maybe<CompressionParameters> clientOffer;
    kj::Vector<CompressionParameters> extensions;
    auto compressionMode = settings.webSocketCompressionMode;

    if (compressionMode == HttpClientSettings::MANUAL_COMPRESSION) {
      KJ_IF_SOME(value, headers.get(HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
        // Strip all `Sec-WebSocket-Extensions` except for `permessage-deflate`.
        extensions = _::findValidExtensionOffers(value);
      }
    } else if (compressionMode == HttpClientSettings::AUTOMATIC_COMPRESSION) {
      // If AUTOMATIC_COMPRESSION is enabled, we send `Sec-WebSocket-Extensions: permessage-deflate`
      // to the server and ignore the `headers` provided by the caller.
      extensions.add(CompressionParameters());
    }

    if (extensions.size() > 0) {
      clientOffer = extensions.front();
      // We hold on to a copy of the client's most preferred offer so even if the server
      // ignores `client_no_context_takeover` or `client_max_window_bits`, we can still refer to
      // the original offer made by the client (thereby allowing the client to use these parameters).
      //
      // It's safe to ignore the remaining offers because:
      //  1. Offers are ordered by preference.
      //  2. `client_x` parameters are hints to the server and do not result in rejections, so the
      //     client is likely to put them in every offer anyways.
      connectionHeaders[HttpHeaders::BuiltinIndices::SEC_WEBSOCKET_EXTENSIONS] =
          offeredExtensions.emplace(_::generateExtensionRequest(extensions.asPtr()));
    }

    httpOutput.writeHeaders(headers.serializeRequest(HttpMethod::GET, url, connectionHeaders));

    // No entity-body.
    httpOutput.finishBody();

    auto id = ++counter;

    return httpInput.readResponseHeaders()
        .then([this,id,keyBase64 = kj::mv(keyBase64),clientOffer = kj::mv(clientOffer)](
            HttpHeaders::ResponseOrProtocolError&& responseOrProtocolError)
            -> HttpClient::WebSocketResponse {
      KJ_SWITCH_ONEOF(responseOrProtocolError) {
        KJ_CASE_ONEOF(response, HttpHeaders::Response) {
          auto& responseHeaders = httpInput.getHeaders();
          if (response.statusCode == 101) {
            if (!fastCaseCmp<'w', 'e', 'b', 's', 'o', 'c', 'k', 'e', 't'>(
                    responseHeaders.get(HttpHeaderId::UPGRADE).orDefault(nullptr).cStr())) {
              kj::String ownMessage;
              kj::StringPtr message;
              KJ_IF_SOME(actual, responseHeaders.get(HttpHeaderId::UPGRADE)) {
                ownMessage = kj::str(
                    "Server failed WebSocket handshake: incorrect Upgrade header: "
                    "expected 'websocket', got '", actual, "'.");
                message = ownMessage;
              } else {
                message = "Server failed WebSocket handshake: missing Upgrade header.";
              }
              return settings.errorHandler.orDefault(*this).handleWebSocketProtocolError({
                502, "Bad Gateway", message, nullptr
              });
            }

            auto expectedAccept = generateWebSocketAccept(keyBase64);
            if (responseHeaders.get(HttpHeaderId::SEC_WEBSOCKET_ACCEPT).orDefault(nullptr)
                  != expectedAccept) {
              kj::String ownMessage;
              kj::StringPtr message;
              KJ_IF_SOME(actual, responseHeaders.get(HttpHeaderId::SEC_WEBSOCKET_ACCEPT)) {
                ownMessage = kj::str(
                    "Server failed WebSocket handshake: incorrect Sec-WebSocket-Accept header: "
                    "expected '", expectedAccept, "', got '", actual, "'.");
                message = ownMessage;
              } else {
                message = "Server failed WebSocket handshake: missing Upgrade header.";
              }
              return settings.errorHandler.orDefault(*this).handleWebSocketProtocolError({
                502, "Bad Gateway", message, nullptr
              });
            }

            kj::Maybe<CompressionParameters> compressionParameters;
            if (settings.webSocketCompressionMode != HttpClientSettings::NO_COMPRESSION) {
              KJ_IF_SOME(agreedParameters, responseHeaders.get(
                  HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {

                auto parseResult = _::tryParseExtensionAgreement(clientOffer,
                    agreedParameters);
                if (parseResult.is<kj::Exception>()) {
                  return settings.errorHandler.orDefault(*this).handleWebSocketProtocolError({
                    502, "Bad Gateway", parseResult.get<kj::Exception>().getDescription(), nullptr});
                }
                compressionParameters.emplace(kj::mv(parseResult.get<CompressionParameters>()));
              }
            }

            return {
              response.statusCode,
              response.statusText,
              &httpInput.getHeaders(),
              upgradeToWebSocket(kj::mv(ownStream), httpInput, httpOutput, settings.entropySource,
                  kj::mv(compressionParameters), settings.webSocketErrorHandler),
            };
          } else {
            upgraded = false;
            HttpClient::WebSocketResponse result {
              response.statusCode,
              response.statusText,
              &responseHeaders,
              httpInput.getEntityBody(HttpInputStreamImpl::RESPONSE, HttpMethod::GET,
                                      response.statusCode, responseHeaders)
            };
            if (fastCaseCmp<'c', 'l', 'o', 's', 'e'>(
                responseHeaders.get(HttpHeaderId::CONNECTION).orDefault(nullptr).cStr())) {
              closed = true;
            } else if (counter == id) {
              watchForClose();
            } else {
              // Another request was already queued after this one, so we don't want to watch for
              // stream closure because we're fully expecting another response.
            }
            return result;
          }
        }
        KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
          return settings.errorHandler.orDefault(*this).handleWebSocketProtocolError(
              kj::mv(protocolError));
        }
      }

      KJ_UNREACHABLE;
    });
  }

  ConnectRequest connect(
      kj::StringPtr host, const HttpHeaders& headers, HttpConnectSettings settings) override {
    KJ_REQUIRE(!upgraded,
        "can't make further requests on this HttpClient because it has been or is in the process "
        "of being upgraded");
    KJ_REQUIRE(!closed,
        "this HttpClient's connection has been closed by the server or due to an error");
    KJ_REQUIRE(httpOutput.canReuse(),
        "can't start new request until previous request body has been fully written");

    if (settings.useTls) {
      KJ_UNIMPLEMENTED("This HttpClient does not support TLS.");
    }

    closeWatcherTask = kj::none;

    // Mark upgraded for now even though the tunnel could fail, because we can't allow pipelined
    // requests in the meantime.
    upgraded = true;

    kj::StringPtr connectionHeaders[HttpHeaders::CONNECTION_HEADERS_COUNT];

    httpOutput.writeHeaders(headers.serializeConnectRequest(host, connectionHeaders));

    auto id = ++counter;

    auto split = httpInput.readResponseHeaders().then(
        [this, id](HttpHeaders::ResponseOrProtocolError&& responseOrProtocolError) mutable
            -> kj::Tuple<kj::Promise<ConnectRequest::Status>,
                         kj::Promise<kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>>> {
      KJ_SWITCH_ONEOF(responseOrProtocolError) {
        KJ_CASE_ONEOF(response, HttpHeaders::Response) {
          auto& responseHeaders = httpInput.getHeaders();
          if (response.statusCode < 200 || response.statusCode >= 300) {
            // Any statusCode that is not in the 2xx range in interpreted
            // as an HTTP response. Any status code in the 2xx range is
            // interpreted as a successful CONNECT response.
            closed = true;
            return kj::tuple(ConnectRequest::Status(
              response.statusCode,
              kj::str(response.statusText),
              kj::heap(responseHeaders.clone()),
              httpInput.getEntityBody(
                  HttpInputStreamImpl::RESPONSE,
                  HttpMethod::CONNECT,
                  response.statusCode,
                  responseHeaders)),
              KJ_EXCEPTION(DISCONNECTED, "the connect request was rejected"));
          }
          KJ_ASSERT(counter == id);
          return kj::tuple(ConnectRequest::Status(
            response.statusCode,
            kj::str(response.statusText),
            kj::heap(responseHeaders.clone())
          ), kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>(httpInput.releaseBuffer()));
        }
        KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
          closed = true;
          auto response = handleProtocolError(protocolError);
          return kj::tuple(ConnectRequest::Status(
            response.statusCode,
            kj::str(response.statusText),
            kj::heap(response.headers->clone()),
            kj::mv(response.body)
          ), KJ_EXCEPTION(DISCONNECTED, "the connect request errored"));
        }
      }
      KJ_UNREACHABLE;
    }).split();

    return ConnectRequest {
      kj::mv(kj::get<0>(split)),  // Promise for the result
      heap<AsyncIoStreamWithGuards>(
          kj::mv(ownStream),
          kj::mv(kj::get<1>(split)) /* read guard (Promise for the ReleasedBuffer) */,
          httpOutput.flush() /* write guard (void Promise) */)
    };
  }

private:
  HttpInputStreamImpl httpInput;
  HttpOutputStream httpOutput;
  kj::Own<AsyncIoStream> ownStream;
  HttpClientSettings settings;
  kj::Maybe<kj::Promise<void>> closeWatcherTask;
  bool upgraded = false;
  bool closed = false;

  uint counter = 0;
  // Counts requests for the sole purpose of detecting if more requests have been made after some
  // point in history.

  void watchForClose() {
    closeWatcherTask = httpInput.awaitNextMessage()
        .then([this](bool hasData) -> kj::Promise<void> {
      if (hasData) {
        // Uhh... The server sent some data before we asked for anything. Perhaps due to properties
        // of this application, the server somehow already knows what the next request will be, and
        // it is trying to optimize. Or maybe this is some sort of test and the server is just
        // replaying a script. In any case, we will humor it -- leave the data in the buffer and
        // let it become the response to the next request.
        return kj::READY_NOW;
      } else {
        // EOF -- server disconnected.
        closed = true;
        if (httpOutput.isInBody()) {
          // Huh, the application is still sending a request. We should let it finish. We do not
          // need to proactively free the socket in this case because we know that we're not
          // sitting in a reusable connection pool, because we know the application is still
          // actively using the connection.
          return kj::READY_NOW;
        } else {
          return httpOutput.flush().then([this]() {
            // We might be sitting in NetworkAddressHttpClient's `availableClients` pool. We don't
            // have a way to notify it to remove this client from the pool; instead, when it tries
            // to pull this client from the pool later, it will notice the client is dead and will
            // discard it then. But, we would like to avoid holding on to a socket forever. So,
            // destroy the socket now.
            // TODO(cleanup): Maybe we should arrange to proactively remove ourselves? Seems
            //   like the code will be awkward.
            ownStream = nullptr;
          });
        }
      }
    }).eagerlyEvaluate(nullptr);
  }
};

}  // namespace

kj::Promise<HttpClient::WebSocketResponse> HttpClient::openWebSocket(
    kj::StringPtr url, const HttpHeaders& headers) {
  return request(HttpMethod::GET, url, headers, kj::none)
      .response.then([](HttpClient::Response&& response) -> WebSocketResponse {
    kj::OneOf<kj::Own<kj::AsyncInputStream>, kj::Own<WebSocket>> body;
    body.init<kj::Own<kj::AsyncInputStream>>(kj::mv(response.body));

    return {
      response.statusCode,
      response.statusText,
      response.headers,
      kj::mv(body)
    };
  });
}

HttpClient::ConnectRequest HttpClient::connect(
    kj::StringPtr host, const HttpHeaders& headers, HttpConnectSettings settings) {
  KJ_UNIMPLEMENTED("CONNECT is not implemented by this HttpClient");
}

kj::Own<HttpClient> newHttpClient(
    const HttpHeaderTable& responseHeaderTable, kj::AsyncIoStream& stream,
    HttpClientSettings settings) {
  return kj::heap<HttpClientImpl>(responseHeaderTable,
      kj::Own<kj::AsyncIoStream>(&stream, kj::NullDisposer::instance),
      kj::mv(settings));
}

HttpClient::Response HttpClientErrorHandler::handleProtocolError(
      HttpHeaders::ProtocolError protocolError) {
  KJ_FAIL_REQUIRE(protocolError.description);
}

HttpClient::WebSocketResponse HttpClientErrorHandler::handleWebSocketProtocolError(
      HttpHeaders::ProtocolError protocolError) {
  auto response = handleProtocolError(protocolError);
  return HttpClient::WebSocketResponse {
    response.statusCode, response.statusText, response.headers, kj::mv(response.body)
  };
}

kj::Exception WebSocketErrorHandler::handleWebSocketProtocolError(
      WebSocket::ProtocolError protocolError) {
  return KJ_EXCEPTION(FAILED, "WebSocket protocol error", protocolError.statusCode, protocolError.description);
}

class PausableReadAsyncIoStream::PausableRead {
public:
  PausableRead(
      kj::PromiseFulfiller<size_t>& fulfiller, PausableReadAsyncIoStream& parent,
      void* buffer, size_t minBytes, size_t maxBytes)
      : fulfiller(fulfiller), parent(parent),
        operationBuffer(buffer), operationMinBytes(minBytes), operationMaxBytes(maxBytes),
        innerRead(parent.tryReadImpl(operationBuffer, operationMinBytes, operationMaxBytes).then(
            [&fulfiller](size_t size) mutable -> kj::Promise<void> {
          fulfiller.fulfill(kj::mv(size));
          return kj::READY_NOW;
        }, [&fulfiller](kj::Exception&& err) {
          fulfiller.reject(kj::mv(err));
        })) {
    KJ_ASSERT(parent.maybePausableRead == kj::none);
    parent.maybePausableRead = *this;
  }

  ~PausableRead() noexcept(false) {
    parent.maybePausableRead = kj::none;
  }

  void pause() {
    innerRead = nullptr;
  }

  void unpause() {
    innerRead = parent.tryReadImpl(operationBuffer, operationMinBytes, operationMaxBytes).then(
        [this](size_t size) -> kj::Promise<void> {
      fulfiller.fulfill(kj::mv(size));
      return kj::READY_NOW;
    }, [this](kj::Exception&& err) {
      fulfiller.reject(kj::mv(err));
    });
  }

  void reject(kj::Exception&& exc) {
    fulfiller.reject(kj::mv(exc));
  }
private:
  kj::PromiseFulfiller<size_t>& fulfiller;
  PausableReadAsyncIoStream& parent;

  void* operationBuffer;
  size_t operationMinBytes;
  size_t operationMaxBytes;
  // The parameters of the current tryRead call. Used to unpause a paused read.

  kj::Promise<void> innerRead;
  // The current pending read.
};

_::Deferred<kj::Function<void()>> PausableReadAsyncIoStream::trackRead() {
  KJ_REQUIRE(!currentlyReading, "only one read is allowed at any one time");
  currentlyReading = true;
  return kj::defer<kj::Function<void()>>([this]() { currentlyReading = false; });
}

_::Deferred<kj::Function<void()>> PausableReadAsyncIoStream::trackWrite() {
  KJ_REQUIRE(!currentlyWriting, "only one write is allowed at any one time");
  currentlyWriting = true;
  return kj::defer<kj::Function<void()>>([this]() { currentlyWriting = false; });
}

kj::Promise<size_t> PausableReadAsyncIoStream::tryRead(
    void* buffer, size_t minBytes, size_t maxBytes) {
  return kj::newAdaptedPromise<size_t, PausableRead>(*this, buffer, minBytes, maxBytes);
}

kj::Promise<size_t> PausableReadAsyncIoStream::tryReadImpl(
    void* buffer, size_t minBytes, size_t maxBytes) {
  // Hack: evalNow used here because `newAdaptedPromise` has a bug. We may need to change
  // `PromiseDisposer::alloc` to not be `noexcept` but in order to do so we'll need to benchmark
  // its performance.
  return kj::evalNow([&]() -> kj::Promise<size_t> {
    return inner->tryRead(buffer, minBytes, maxBytes).attach(trackRead());
  });
}

kj::Maybe<size_t> PausableReadAsyncIoStream::tryReadSync(
    kj::ArrayPtr<byte> buffer, size_t minBytes) {
  if (maybePausableRead != kj::none || currentlyReading) {
    // A read is already pending (possibly paused); can't read synchronously.
    return kj::none;
  }
  // Note: A synchronous read completes immediately, so there is no window during which it could
  // need to be paused; no PausableRead or trackRead() bookkeeping is needed.
  return inner->tryReadSync(buffer, minBytes);
}

kj::Maybe<uint64_t> PausableReadAsyncIoStream::tryGetLength() {
  return inner->tryGetLength();
}

kj::Promise<uint64_t> PausableReadAsyncIoStream::pumpTo(
    kj::AsyncOutputStream& output, uint64_t amount) {
  return kj::unoptimizedPumpTo(*this, output, amount);
}

kj::Promise<void> PausableReadAsyncIoStream::write(ArrayPtr<const byte> buffer) {
  return inner->write(buffer).attach(trackWrite());
}

kj::Promise<void> PausableReadAsyncIoStream::write(
    kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) {
  return inner->write(pieces).attach(trackWrite());
}

bool PausableReadAsyncIoStream::tryWriteSync(kj::ArrayPtr<const byte> buffer) {
  if (currentlyWriting) {
    // A write is already in progress; can't write synchronously.
    return false;
  }
  // Note: A synchronous write completes immediately, so no trackWrite() bookkeeping is needed.
  return inner->tryWriteSync(buffer);
}

bool PausableReadAsyncIoStream::tryWriteSync(
    kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) {
  if (currentlyWriting) {
    // A write is already in progress; can't write synchronously.
    return false;
  }
  return inner->tryWriteSync(pieces);
}

kj::Maybe<kj::Promise<uint64_t>> PausableReadAsyncIoStream::tryPumpFrom(
    kj::AsyncInputStream& input, uint64_t amount) {
  auto result = inner->tryPumpFrom(input, amount);
  KJ_IF_SOME(r, result) {
    return r.attach(trackWrite());
  } else {
    return kj::none;
  }
}

kj::Promise<void> PausableReadAsyncIoStream::whenWriteDisconnected() {
  return inner->whenWriteDisconnected();
}

void PausableReadAsyncIoStream::shutdownWrite() {
  inner->shutdownWrite();
}

void PausableReadAsyncIoStream::abortRead() {
  inner->abortRead();
}

kj::Maybe<int> PausableReadAsyncIoStream::getFd() const {
  return inner->getFd();
}

void PausableReadAsyncIoStream::pause() {
  KJ_IF_SOME(pausable, maybePausableRead) {
    pausable.pause();
  }
}

void PausableReadAsyncIoStream::unpause() {
  KJ_IF_SOME(pausable, maybePausableRead) {
    pausable.unpause();
  }
}

bool PausableReadAsyncIoStream::getCurrentlyReading() {
  return currentlyReading;
}

bool PausableReadAsyncIoStream::getCurrentlyWriting() {
  return currentlyWriting;
}

kj::Own<kj::AsyncIoStream> PausableReadAsyncIoStream::takeStream() {
  return kj::mv(inner);
}

void PausableReadAsyncIoStream::replaceStream(kj::Own<kj::AsyncIoStream> stream) {
  inner = kj::mv(stream);
}

void PausableReadAsyncIoStream::reject(kj::Exception&& exc) {
  KJ_IF_SOME(pausable, maybePausableRead) {
    pausable.reject(kj::mv(exc));
  }
}

// =======================================================================================

namespace {

class NetworkAddressHttpClient final: public HttpClient {
public:
  NetworkAddressHttpClient(kj::Timer& timer, const HttpHeaderTable& responseHeaderTable,
                           kj::Own<kj::NetworkAddress> address, HttpClientSettings settings)
      : timer(timer),
        responseHeaderTable(responseHeaderTable),
        address(kj::mv(address)),
        settings(kj::mv(settings)) {}

  bool isDrained() {
    // Returns true if there are no open connections.
    return activeConnectionCount == 0 && availableClients.empty();
  }

  kj::Promise<void> onDrained() {
    // Returns a promise which resolves the next time isDrained() transitions from false to true.
    auto paf = kj::newPromiseAndFulfiller<void>();
    drainedFulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    auto refcounted = getClient();
    auto result = refcounted->client->request(method, url, headers, expectedBodySize);
    result.body = result.body.attach(refcounted.addRef());
    result.response = result.response.then(
        [refcounted=kj::mv(refcounted)](Response&& response) mutable {
      response.body = response.body.attach(kj::mv(refcounted));
      return kj::mv(response);
    });
    return result;
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const HttpHeaders& headers) override {
    auto refcounted = getClient();
    auto result = refcounted->client->openWebSocket(url, headers);
    return result.then(
        [refcounted=kj::mv(refcounted)](WebSocketResponse&& response) mutable {
      KJ_SWITCH_ONEOF(response.webSocketOrBody) {
        KJ_CASE_ONEOF(body, kj::Own<kj::AsyncInputStream>) {
          response.webSocketOrBody = body.attach(kj::mv(refcounted));
        }
        KJ_CASE_ONEOF(ws, kj::Own<WebSocket>) {
          // The only reason we need to attach the client to the WebSocket is because otherwise
          // the response headers will be deleted prematurely. Otherwise, the WebSocket has taken
          // ownership of the connection.
          //
          // TODO(perf): Maybe we could transfer ownership of the response headers specifically?
          response.webSocketOrBody = ws.attach(kj::mv(refcounted));
        }
      }
      return kj::mv(response);
    });
  }

  ConnectRequest connect(
      kj::StringPtr host, const HttpHeaders& headers, HttpConnectSettings settings) override {
    auto refcounted = getClient();
    auto request = refcounted->client->connect(host, headers, settings);
    return ConnectRequest {
      request.status.attach(refcounted.addRef()),
      request.connection.attach(kj::mv(refcounted))
    };
  }

private:
  kj::Timer& timer;
  const HttpHeaderTable& responseHeaderTable;
  kj::Own<kj::NetworkAddress> address;
  HttpClientSettings settings;

  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> drainedFulfiller;
  uint activeConnectionCount = 0;

  bool timeoutsScheduled = false;
  kj::Promise<void> timeoutTask = nullptr;

  struct AvailableClient {
    kj::Own<HttpClientImpl> client;
    kj::TimePoint expires;
  };

  std::deque<AvailableClient> availableClients;

  struct RefcountedClient final: public kj::Refcounted {
    RefcountedClient(NetworkAddressHttpClient& parent, kj::Own<HttpClientImpl> client)
        : parent(parent), client(kj::mv(client)) {
      ++parent.activeConnectionCount;
    }
    ~RefcountedClient() noexcept(false) {
      --parent.activeConnectionCount;
      KJ_IF_SOME(exception, kj::runCatchingExceptions([&]() {
        parent.returnClientToAvailable(kj::mv(client));
      })) {
        KJ_LOG(ERROR, exception);
      }
    }

    NetworkAddressHttpClient& parent;
    kj::Own<HttpClientImpl> client;
  };

  kj::Rc<RefcountedClient> getClient() {
    for (;;) {
      if (availableClients.empty()) {
        auto stream = newPromisedStream(address->connect());
        return kj::rc<RefcountedClient>(*this,
          kj::heap<HttpClientImpl>(responseHeaderTable, kj::mv(stream), settings));
      } else {
        auto client = kj::mv(availableClients.back().client);
        availableClients.pop_back();
        if (client->canReuse()) {
          return kj::rc<RefcountedClient>(*this, kj::mv(client));
        }
        // Whoops, this client's connection was closed by the server at some point. Discard.
      }
    }
  }

  void returnClientToAvailable(kj::Own<HttpClientImpl> client) {
    // Only return the connection to the pool if it is reusable and if our settings indicate we
    // should reuse connections.
    if (client->canReuse() && settings.idleTimeout > 0 * kj::SECONDS) {
      availableClients.push_back(AvailableClient {
        kj::mv(client), timer.now() + settings.idleTimeout
      });
    }

    // Call this either way because it also signals onDrained().
    if (!timeoutsScheduled) {
      timeoutsScheduled = true;
      timeoutTask = applyTimeouts();
    }
  }

  kj::Promise<void> applyTimeouts() {
    if (availableClients.empty()) {
      timeoutsScheduled = false;
      if (activeConnectionCount == 0) {
        KJ_IF_SOME(f, drainedFulfiller) {
          f->fulfill();
          drainedFulfiller = kj::none;
        }
      }
      return kj::READY_NOW;
    } else {
      auto time = availableClients.front().expires;
      return timer.atTime(time).then([this,time]() {
        while (!availableClients.empty() && availableClients.front().expires <= time) {
          availableClients.pop_front();
        }
        return applyTimeouts();
      });
    }
  }
};

class TransitionaryAsyncIoStream final: public kj::AsyncIoStream {
  // This specialised AsyncIoStream is used by NetworkHttpClient to support startTls.
public:
  TransitionaryAsyncIoStream(kj::Own<kj::AsyncIoStream> unencryptedStream)
      : inner(kj::heap<kj::PausableReadAsyncIoStream>(kj::mv(unencryptedStream))) {}

  kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
    return inner->tryRead(buffer, minBytes, maxBytes);
  }

  kj::Maybe<size_t> tryReadSync(kj::ArrayPtr<byte> buffer, size_t minBytes) override {
    return inner->tryReadSync(buffer, minBytes);
  }

  kj::Maybe<uint64_t> tryGetLength() override {
    return inner->tryGetLength();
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

  bool tryWriteSync(ArrayPtr<const byte> buffer) override {
    return inner->tryWriteSync(buffer);
  }

  bool tryWriteSync(kj::ArrayPtr<const kj::ArrayPtr<const byte>> pieces) override {
    return inner->tryWriteSync(pieces);
  }

  kj::Maybe<kj::Promise<uint64_t>> tryPumpFrom(
      kj::AsyncInputStream& input, uint64_t amount = kj::maxValue) override {
    return inner->tryPumpFrom(input, amount);
  }

  kj::Promise<void> whenWriteDisconnected() override {
    return inner->whenWriteDisconnected();
  }

  void shutdownWrite() override {
    inner->shutdownWrite();
  }

  void abortRead() override {
    inner->abortRead();
  }

  kj::Maybe<int> getFd() const override {
    return inner->getFd();
  }

  void startTls(
      kj::SecureNetworkWrapper* wrapper, kj::StringPtr expectedServerHostname) {
    // Pause any potential pending reads.
    inner->pause();

    KJ_ON_SCOPE_FAILURE({
      inner->reject(KJ_EXCEPTION(FAILED, "StartTls failed."));
    });

    KJ_ASSERT(!inner->getCurrentlyReading() && !inner->getCurrentlyWriting(),
        "Cannot call startTls while reads/writes are outstanding");
    kj::Promise<kj::Own<kj::AsyncIoStream>> secureStream =
        wrapper->wrapClient(inner->takeStream(), expectedServerHostname);
    inner->replaceStream(kj::newPromisedStream(kj::mv(secureStream)));
    // Resume any previous pending reads.
    inner->unpause();
  }

private:
  kj::Own<kj::PausableReadAsyncIoStream> inner;
};

class PromiseNetworkAddressHttpClient final: public HttpClient {
  // An HttpClient which waits for a promise to resolve then forwards all calls to the promised
  // client.

public:
  PromiseNetworkAddressHttpClient(kj::Promise<kj::Own<NetworkAddressHttpClient>> promise)
      : promise(promise.then([this](kj::Own<NetworkAddressHttpClient>&& client) {
          this->client = kj::mv(client);
        }).fork()) {}

  bool isDrained() {
    KJ_IF_SOME(c, client) {
      return c->isDrained();
    } else {
      return failed;
    }
  }

  kj::Promise<void> onDrained() {
    KJ_IF_SOME(c, client) {
      return c->onDrained();
    } else {
      return promise.addBranch().then([this]() {
        return KJ_ASSERT_NONNULL(client)->onDrained();
      }, [this](kj::Exception&& e) {
        // Connecting failed. Treat as immediately drained.
        failed = true;
        return kj::READY_NOW;
      });
    }
  }

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    KJ_IF_SOME(c, client) {
      return c->request(method, url, headers, expectedBodySize);
    } else {
      // This gets complicated since request() returns a pair of a stream and a promise.
      auto urlCopy = kj::str(url);
      auto headersCopy = headers.clone();
      auto combined = promise.addBranch().then(
          [this,method,expectedBodySize,url=kj::mv(urlCopy), headers=kj::mv(headersCopy)]()
          -> kj::Tuple<kj::Own<kj::AsyncOutputStream>, kj::Promise<Response>> {
        auto req = KJ_ASSERT_NONNULL(client)->request(method, url, headers, expectedBodySize);
        return kj::tuple(kj::mv(req.body), kj::mv(req.response));
      });

      auto split = combined.split();
      return {
        newPromisedStream(kj::mv(kj::get<0>(split))),
        kj::mv(kj::get<1>(split))
      };
    }
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const HttpHeaders& headers) override {
    KJ_IF_SOME(c, client) {
      return c->openWebSocket(url, headers);
    } else {
      auto urlCopy = kj::str(url);
      auto headersCopy = headers.clone();
      return promise.addBranch().then(
          [this,url=kj::mv(urlCopy),headers=kj::mv(headersCopy)]() {
        return KJ_ASSERT_NONNULL(client)->openWebSocket(url, headers);
      });
    }
  }

  ConnectRequest connect(
      kj::StringPtr host, const HttpHeaders& headers, HttpConnectSettings settings) override {
    KJ_IF_SOME(c, client) {
      return c->connect(host, headers, settings);
    } else {
      auto split = promise.addBranch().then(
          [this, host=kj::str(host), headers=headers.clone(), settings]() mutable
          -> kj::Tuple<kj::Promise<ConnectRequest::Status>,
                       kj::Promise<kj::Own<kj::AsyncIoStream>>> {
        auto request = KJ_ASSERT_NONNULL(client)->connect(host, headers, kj::mv(settings));
        return kj::tuple(kj::mv(request.status), kj::mv(request.connection));
      }).split();

      return ConnectRequest {
        kj::mv(kj::get<0>(split)),
        kj::newPromisedStream(kj::mv(kj::get<1>(split)))
      };
    }
  }

private:
  kj::ForkedPromise<void> promise;
  kj::Maybe<kj::Own<NetworkAddressHttpClient>> client;
  bool failed = false;
};

class NetworkHttpClient final: public HttpClient, private kj::TaskSet::ErrorHandler {
public:
  NetworkHttpClient(kj::Timer& timer, const HttpHeaderTable& responseHeaderTable,
                    kj::Network& network, kj::Maybe<kj::Network&> tlsNetwork,
                    HttpClientSettings settings)
      : timer(timer),
        responseHeaderTable(responseHeaderTable),
        network(network),
        tlsNetwork(tlsNetwork),
        settings(kj::mv(settings)),
        tasks(*this) {}

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    // We need to parse the proxy-style URL to convert it to host-style.
    // Use URL parsing options that avoid unnecessary rewrites.
    Url::Options urlOptions;
    urlOptions.allowEmpty = true;
    urlOptions.percentDecode = false;

    auto parsed = Url::parse(url, Url::HTTP_PROXY_REQUEST, urlOptions);
    auto path = parsed.toString(Url::HTTP_REQUEST);
    auto headersCopy = headers.clone();
    headersCopy.setPtr(HttpHeaderId::HOST, parsed.host);
    return getClient(parsed).request(method, path, headersCopy, expectedBodySize);
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const HttpHeaders& headers) override {
    // We need to parse the proxy-style URL to convert it to origin-form.
    // https://www.rfc-editor.org/rfc/rfc9112.html#name-origin-form
    // Use URL parsing options that avoid unnecessary rewrites.
    Url::Options urlOptions;
    urlOptions.allowEmpty = true;
    urlOptions.percentDecode = false;

    auto parsed = Url::parse(url, Url::HTTP_PROXY_REQUEST, urlOptions);
    auto path = parsed.toString(Url::HTTP_REQUEST);
    auto headersCopy = headers.clone();
    headersCopy.setPtr(HttpHeaderId::HOST, parsed.host);
    return getClient(parsed).openWebSocket(path, headersCopy);
  }

  ConnectRequest connect(
      kj::StringPtr host, const HttpHeaders& headers,
      HttpConnectSettings connectSettings) override {
    // We want to connect directly instead of going through a proxy here.
    // https://github.com/capnproto/capnproto/pull/1454#discussion_r900414879
    kj::Maybe<kj::Promise<kj::Own<kj::NetworkAddress>>> addr;
    if (connectSettings.useTls) {
      kj::Network& tlsNet = KJ_REQUIRE_NONNULL(tlsNetwork, "this HttpClient doesn't support TLS");
      addr = tlsNet.parseAddress(host);
    } else {
      addr = network.parseAddress(host);
    }

    auto split = KJ_ASSERT_NONNULL(addr).then([this](auto address) {
      return address->connect().then([this](auto connection)
          -> kj::Tuple<kj::Promise<ConnectRequest::Status>,
                       kj::Promise<kj::Own<kj::AsyncIoStream>>> {
        return kj::tuple(
            ConnectRequest::Status(
              200,
              kj::str("OK"),
              kj::heap<kj::HttpHeaders>(responseHeaderTable) // Empty headers
            ),
            kj::mv(connection));
      }).attach(kj::mv(address));
    }).split();

    auto connection = kj::newPromisedStream(kj::mv(kj::get<1>(split)));

    if (!connectSettings.useTls) {
      KJ_IF_SOME(wrapper, settings.tlsContext) {
        KJ_IF_SOME(tlsStarter, connectSettings.tlsStarter) {
          kj::Rc<TransitionaryAsyncIoStream> transitConnectionRef(
              kj::heap<TransitionaryAsyncIoStream>(kj::mv(connection)));
          Function<kj::Promise<void>(kj::StringPtr)> cb =
              [&wrapper, ref1 = transitConnectionRef.addRef()](
              kj::StringPtr expectedServerHostname) mutable {
            ref1->startTls(&wrapper, expectedServerHostname);
            return kj::READY_NOW;
          };
          connection = transitConnectionRef.addRef().toOwn();
          tlsStarter = kj::mv(cb);
        }
      }
    }

    return ConnectRequest {
      kj::mv(kj::get<0>(split)),
      kj::mv(connection)
    };
  }

private:
  kj::Timer& timer;
  const HttpHeaderTable& responseHeaderTable;
  kj::Network& network;
  kj::Maybe<kj::Network&> tlsNetwork;
  HttpClientSettings settings;

  struct Host {
    kj::Own<PromiseNetworkAddressHttpClient> client;
  };

  struct HostnameLess {
    bool operator()(const kj::String& left, const kj::String& right) const {
      return left.asPtr() < right.asPtr();
    }
  };

  using HostMap = std::map<kj::String, Host, HostnameLess>;
  HostMap httpHosts;
  HostMap httpsHosts;

  kj::TaskSet tasks;

  HttpClient& getClient(kj::Url& parsed) {
    bool isHttps = parsed.scheme == "https";
    bool isHttp = parsed.scheme == "http";
    KJ_REQUIRE(isHttp || isHttps);

    auto& hosts = isHttps ? httpsHosts : httpHosts;

    // Look for a cached client for this host.
    // TODO(perf): It would be nice to recognize when different hosts have the same address and
    //   reuse the same connection pool, but:
    //   - We'd need a reliable way to compare NetworkAddresses, e.g. .equals() and .hashCode().
    //     It's very Java... ick.
    //   - Correctly handling TLS would be tricky: we'd need to verify that the new hostname is
    //     on the certificate. When SNI is in use we might have to request an additional
    //     certificate (is that possible?).
    auto iter = hosts.find(parsed.host);

    if (iter == hosts.end()) {
      // Need to open a new connection.
      kj::Network* networkToUse = &network;
      if (isHttps) {
        networkToUse = &KJ_REQUIRE_NONNULL(tlsNetwork, "this HttpClient doesn't support HTTPS");
      }

      auto promise = networkToUse->parseAddress(parsed.host, isHttps ? 443 : 80)
          .then([this](kj::Own<kj::NetworkAddress> addr) {
        return kj::heap<NetworkAddressHttpClient>(
            timer, responseHeaderTable, kj::mv(addr), settings);
      });

      Host host {
        kj::heap<PromiseNetworkAddressHttpClient>(kj::mv(promise))
      };

      auto insertResult = hosts.emplace(kj::mv(parsed.host), kj::mv(host));
      KJ_ASSERT(insertResult.second);
      iter = insertResult.first;

      tasks.add(handleCleanup(hosts, iter));
    }

    return *iter->second.client;
  }

  kj::Promise<void> handleCleanup(HostMap& hosts, HostMap::iterator iter) {
    return iter->second.client->onDrained()
        .then([this,&hosts,iter]() -> kj::Promise<void> {
      // Double-check that it's really drained to avoid race conditions.
      if (iter->second.client->isDrained()) {
        hosts.erase(iter);
        return kj::READY_NOW;
      } else {
        return handleCleanup(hosts, iter);
      }
    });
  }

  void taskFailed(kj::Exception&& exception) override {
    KJ_LOG(ERROR, exception);
  }
};

}  // namespace

kj::Own<HttpClient> newHttpClient(kj::Timer& timer, const HttpHeaderTable& responseHeaderTable,
                                  kj::NetworkAddress& addr, HttpClientSettings settings) {
  return kj::heap<NetworkAddressHttpClient>(timer, responseHeaderTable,
      kj::Own<kj::NetworkAddress>(&addr, kj::NullDisposer::instance), kj::mv(settings));
}

kj::Own<HttpClient> newHttpClient(kj::Timer& timer, const HttpHeaderTable& responseHeaderTable,
                                  kj::Network& network, kj::Maybe<kj::Network&> tlsNetwork,
                                  HttpClientSettings settings) {
  return kj::heap<NetworkHttpClient>(
      timer, responseHeaderTable, network, tlsNetwork, kj::mv(settings));
}

// =======================================================================================

namespace {

class ConcurrencyLimitingHttpClientImpl final: public ConcurrencyLimitingHttpClient {
public:
  KJ_DISALLOW_COPY_AND_MOVE(ConcurrencyLimitingHttpClientImpl);
  ConcurrencyLimitingHttpClientImpl(
      kj::HttpClient& inner, ConcurrencyLimitingHttpClientSettings settings)
      : inner(inner),
        maxConcurrentRequests(settings.maxConcurrentRequests),
        countChangedCallback(kj::mv(settings.countChangedCallback)),
        releaseSlotOnHeadersReceived(settings.releaseSlotOnHeadersReceived) {}

  ~ConcurrencyLimitingHttpClientImpl() noexcept {
    // Crash in this case because otherwise we'll have UAF later on.
    KJ_ASSERT(concurrentRequests == 0,
        "ConcurrencyLimitingHttpClientImpl getting destroyed when concurrent requests "
        "are still active");
  }

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    if (concurrentRequests < maxConcurrentRequests) {
      auto counter = ConnectionCounter(*this);
      auto request = inner.request(method, url, headers, expectedBodySize);
      fireCountChanged();
      auto promise = releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(kj::mv(request.response), kj::mv(counter))
          : attachCounter(kj::mv(request.response), kj::mv(counter));
      return { kj::mv(request.body), kj::mv(promise) };
    }

    auto paf = kj::newPromiseAndFulfiller<ConnectionCounter>();
    auto urlCopy = kj::str(url);
    auto headersCopy = headers.clone();

    auto combined = paf.promise
        .then([this,
               method,
               urlCopy = kj::mv(urlCopy),
               headersCopy = kj::mv(headersCopy),
               expectedBodySize](ConnectionCounter&& counter) mutable {
      auto req = inner.request(method, urlCopy, headersCopy, expectedBodySize);
      auto promise = releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(kj::mv(req.response), kj::mv(counter))
          : attachCounter(kj::mv(req.response), kj::mv(counter));
      return kj::tuple(kj::mv(req.body), kj::mv(promise));
    });
    auto split = combined.split();
    pendingRequests.push(kj::mv(paf.fulfiller));
    fireCountChanged();
    return { newPromisedStream(kj::mv(kj::get<0>(split))), kj::mv(kj::get<1>(split)) };
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const kj::HttpHeaders& headers) override {
    if (concurrentRequests < maxConcurrentRequests) {
      auto counter = ConnectionCounter(*this);
      auto response = inner.openWebSocket(url, headers);
      fireCountChanged();
      return releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(kj::mv(response), kj::mv(counter))
          : attachCounter(kj::mv(response), kj::mv(counter));
    }

    auto paf = kj::newPromiseAndFulfiller<ConnectionCounter>();
    auto urlCopy = kj::str(url);
    auto headersCopy = headers.clone();

    auto promise = paf.promise
        .then([this,
               urlCopy = kj::mv(urlCopy),
               headersCopy = kj::mv(headersCopy)](ConnectionCounter&& counter) mutable {
      return releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(inner.openWebSocket(urlCopy, headersCopy), kj::mv(counter))
          : attachCounter(inner.openWebSocket(urlCopy, headersCopy), kj::mv(counter));
    });

    pendingRequests.push(kj::mv(paf.fulfiller));
    fireCountChanged();
    return kj::mv(promise);
  }

  ConnectRequest connect(
      kj::StringPtr host, const kj::HttpHeaders& headers, HttpConnectSettings settings) override {
    if (concurrentRequests < maxConcurrentRequests) {
      auto counter = ConnectionCounter(*this);
      auto response = inner.connect(host, headers, settings);
      fireCountChanged();
      return releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(kj::mv(response), kj::mv(counter))
          : attachCounter(kj::mv(response), kj::mv(counter));
    }

    auto paf = kj::newPromiseAndFulfiller<ConnectionCounter>();

    auto split = paf.promise
        .then([this, host=kj::str(host), headers=headers.clone(), settings]
              (ConnectionCounter&& counter) mutable
                  -> kj::Tuple<kj::Promise<ConnectRequest::Status>,
                               kj::Promise<kj::Own<kj::AsyncIoStream>>> {
      auto request = releaseSlotOnHeadersReceived
          ? releaseCounterOnHeaders(inner.connect(host, headers, settings), kj::mv(counter))
          : attachCounter(inner.connect(host, headers, settings), kj::mv(counter));
      return kj::tuple(kj::mv(request.status), kj::mv(request.connection));
    }).split();

    pendingRequests.push(kj::mv(paf.fulfiller));
    fireCountChanged();

    return ConnectRequest {
      kj::mv(kj::get<0>(split)),
      kj::newPromisedStream(kj::mv(kj::get<1>(split)))
    };
  }

  kj::Promise<kj::Own<void>> acquireSlot() override {
    if (concurrentRequests < maxConcurrentRequests) {
      auto counter = kj::heap<ConnectionCounter>(*this);
      fireCountChanged();
      return kj::Own<void>(kj::mv(counter));
    }
    auto paf = kj::newPromiseAndFulfiller<ConnectionCounter>();
    pendingRequests.push(kj::mv(paf.fulfiller));
    fireCountChanged();
    return paf.promise.then([](ConnectionCounter&& counter) -> kj::Own<void> {
      return kj::heap<ConnectionCounter>(kj::mv(counter));
    });
  }

private:
  struct ConnectionCounter;

  kj::HttpClient& inner;
  uint maxConcurrentRequests;
  uint concurrentRequests = 0;
  kj::Function<void(uint runningCount, uint pendingCount)> countChangedCallback;
  bool releaseSlotOnHeadersReceived;

  std::queue<kj::Own<kj::PromiseFulfiller<ConnectionCounter>>> pendingRequests;
  // TODO(someday): want maximum cap on queue size?

  struct ConnectionCounter final {
    ConnectionCounter(ConcurrencyLimitingHttpClientImpl& client) : parent(&client) {
      ++parent->concurrentRequests;
    }
    KJ_DISALLOW_COPY(ConnectionCounter);
    ~ConnectionCounter() noexcept(false) {
      if (parent != nullptr) {
        --parent->concurrentRequests;
        parent->serviceQueue();
        parent->fireCountChanged();
      }
    }
    ConnectionCounter(ConnectionCounter&& other) noexcept : parent(other.parent) {
      other.parent = nullptr;
    }

    ConcurrencyLimitingHttpClientImpl* parent;
  };

  void serviceQueue() {
    while (concurrentRequests < maxConcurrentRequests && !pendingRequests.empty()) {
      auto fulfiller = kj::mv(pendingRequests.front());
      pendingRequests.pop();
      // ConnectionCounter's destructor calls this function, so we can avoid unnecessary recursion
      // if we only create a ConnectionCounter when we find a waiting fulfiller.
      if (fulfiller->isWaiting()) {
        fulfiller->fulfill(ConnectionCounter(*this));
      }
    }
  }

  void fireCountChanged() {
    countChangedCallback(concurrentRequests, pendingRequests.size());
  }

  using WebSocketOrBody = kj::OneOf<kj::Own<kj::AsyncInputStream>, kj::Own<WebSocket>>;
  static WebSocketOrBody attachCounter(WebSocketOrBody&& webSocketOrBody,
                                       ConnectionCounter&& counter) {
    KJ_SWITCH_ONEOF(webSocketOrBody) {
      KJ_CASE_ONEOF(ws, kj::Own<WebSocket>) {
        return ws.attach(kj::mv(counter));
      }
      KJ_CASE_ONEOF(body, kj::Own<kj::AsyncInputStream>) {
        return body.attach(kj::mv(counter));
      }
    }
    KJ_UNREACHABLE;
  }

  static kj::Promise<WebSocketResponse> attachCounter(kj::Promise<WebSocketResponse>&& promise,
                                                      ConnectionCounter&& counter) {
    return promise.then([counter = kj::mv(counter)](WebSocketResponse&& response) mutable {
      return WebSocketResponse {
        response.statusCode,
        response.statusText,
        response.headers,
        attachCounter(kj::mv(response.webSocketOrBody), kj::mv(counter))
      };
    });
  }

  static kj::Promise<Response> attachCounter(kj::Promise<Response>&& promise,
                                             ConnectionCounter&& counter) {
    return promise.then([counter = kj::mv(counter)](Response&& response) mutable {
      return Response {
        response.statusCode,
        response.statusText,
        response.headers,
        response.body.attach(kj::mv(counter))
      };
    });
  }

  static ConnectRequest attachCounter(
      ConnectRequest&& request,
      ConnectionCounter&& counter) {
    // Notice here that we are only attaching the counter to the connection stream. In the case
    // where the connect tunnel request is rejected and the status promise resolves with an
    // errorBody, there is a possibility that the consuming code might drop the connection stream
    // and the counter while the error body stream is still be consumed. Technically speaking that
    // means we could potentially exceed our concurrency limit temporarily but we consider that
    // acceptable here since the error body is an exception path (plus not requiring that we
    // attach to the errorBody keeps ConnectionCounter from having to be a refcounted heap
    // allocation).
    request.connection = request.connection.attach(kj::mv(counter));
    return kj::mv(request);
  }

  // The following functions release the concurrency slot when headers are received, rather than
  // when the response body is fully consumed. Used when releaseSlotOnHeadersReceived is true.

  static kj::Promise<Response> releaseCounterOnHeaders(
      kj::Promise<Response>&& promise,
      ConnectionCounter&& counter) {
    return promise.then([counter = kj::mv(counter)](Response&& response) mutable {
      // Counter destroyed here when lambda exits, releasing the slot
      return kj::mv(response);
    });
  }

  static kj::Promise<WebSocketResponse> releaseCounterOnHeaders(
      kj::Promise<WebSocketResponse>&& promise,
      ConnectionCounter&& counter) {
    return promise.then([counter = kj::mv(counter)](WebSocketResponse&& response) mutable {
      // Counter destroyed here when lambda exits, releasing the slot
      return kj::mv(response);
    });
  }

  static ConnectRequest releaseCounterOnHeaders(
      ConnectRequest&& request,
      ConnectionCounter&& counter) {
    // Release the slot when the status promise resolves (headers received)
    request.status = request.status.then(
        [counter = kj::mv(counter)](ConnectRequest::Status&& status) mutable {
      // Counter destroyed here when lambda exits, releasing the slot
      return kj::mv(status);
    });
    return kj::mv(request);
  }
};

}

kj::Own<ConcurrencyLimitingHttpClient> newConcurrencyLimitingHttpClient(
    HttpClient& inner, ConcurrencyLimitingHttpClientSettings settings) {
  return kj::heap<ConcurrencyLimitingHttpClientImpl>(inner, kj::mv(settings));
}

kj::Own<HttpClient> newConcurrencyLimitingHttpClient(
    HttpClient& inner, uint maxConcurrentRequests,
    kj::Function<void(uint runningCount, uint pendingCount)> countChangedCallback) {
  return newConcurrencyLimitingHttpClient(inner, {
    .maxConcurrentRequests = maxConcurrentRequests,
    .countChangedCallback = kj::mv(countChangedCallback)
  });
}

// =======================================================================================

namespace {

class HttpClientAdapter final: public HttpClient {
public:
  HttpClientAdapter(HttpService& service): service(service) {}

  Request request(HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
                  kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
    // We have to clone the URL and headers because HttpService implementation are allowed to
    // assume that they remain valid until the service handler completes whereas HttpClient callers
    // are allowed to destroy them immediately after the call.
    auto urlCopy = kj::str(url);
    auto headersCopy = kj::heap(headers.clone());

    auto pipe = newOneWayPipe(expectedBodySize);

    // TODO(cleanup): The ownership relationships here are a mess. Can we do something better
    //   involving a PromiseAdapter, maybe?
    auto paf = kj::newPromiseAndFulfiller<Response>();
    auto responder = kj::refcounted<ResponseImpl>(method, kj::mv(paf.fulfiller));

    auto requestPaf = kj::newPromiseAndFulfiller<kj::Promise<void>>();
    responder->setPromise(kj::mv(requestPaf.promise));

    auto promise = service.request(method, urlCopy, *headersCopy, *pipe.in, *responder)
        .attach(kj::mv(pipe.in), kj::mv(urlCopy), kj::mv(headersCopy));
    requestPaf.fulfiller->fulfill(kj::mv(promise));

    return {
      kj::mv(pipe.out),
      paf.promise.attach(kj::mv(responder))
    };
  }

  kj::Promise<WebSocketResponse> openWebSocket(
      kj::StringPtr url, const HttpHeaders& headers) override {
    // We have to clone the URL and headers because HttpService implementation are allowed to
    // assume that they remain valid until the service handler completes whereas HttpClient callers
    // are allowed to destroy them immediately after the call. Also we need to add
    // `Upgrade: websocket` so that headers.isWebSocket() returns true on the service side.
    auto urlCopy = kj::str(url);
    auto headersCopy = kj::heap(headers.clone());
    headersCopy->setPtr(HttpHeaderId::UPGRADE, "websocket");
    KJ_DASSERT(headersCopy->isWebSocket());

    auto paf = kj::newPromiseAndFulfiller<WebSocketResponse>();
    auto responder = kj::refcounted<WebSocketResponseImpl>(kj::mv(paf.fulfiller));

    auto requestPaf = kj::newPromiseAndFulfiller<kj::Promise<void>>();
    responder->setPromise(kj::mv(requestPaf.promise));

    auto in = kj::heap<kj::NullStream>();
    auto promise = service.request(HttpMethod::GET, urlCopy, *headersCopy, *in, *responder)
        .attach(kj::mv(in), kj::mv(urlCopy), kj::mv(headersCopy));
    requestPaf.fulfiller->fulfill(kj::mv(promise));

    return paf.promise.attach(kj::mv(responder));
  }

  ConnectRequest connect(
      kj::StringPtr host, const HttpHeaders& headers, HttpConnectSettings settings) override {
    // We have to clone the host and the headers because HttpServer implementation are allowed to
    // assusme that they remain valid until the service handler completes whereas HttpClient callers
    // are allowed to destroy them immediately after the call.
    auto hostCopy = kj::str(host);
    auto headersCopy = kj::heap(headers.clone());

    // 1. Create a new TwoWayPipe, one will be returned with the ConnectRequest,
    //    the other will be held by the ConnectResponseImpl.
    auto pipe = kj::newTwoWayPipe();

    // 2. Create a promise/fulfiller pair for the status. The promise will be
    //    returned with the ConnectResponse, the fulfiller will be held by the
    //    ConnectResponseImpl.
    auto paf = kj::newPromiseAndFulfiller<ConnectRequest::Status>();

    // 3. Create the ConnectResponseImpl
    auto response = kj::refcounted<ConnectResponseImpl>(kj::mv(paf.fulfiller),
                                                        kj::mv(pipe.ends[0]));

    // 5. Call service.connect, passing in the tunnel.
    //    The call to tunnel->getConnectStream() returns a guarded stream that will buffer
    //    writes until the status is indicated by calling accept/reject.
    auto connectStream = response->getConnectStream();
    auto promise = service.connect(hostCopy, *headersCopy, *connectStream, *response, settings)
        .eagerlyEvaluate([response=kj::mv(response),
                          host=kj::mv(hostCopy),
                          headers=kj::mv(headersCopy),
                          connectStream=kj::mv(connectStream)](kj::Exception&& ex) mutable {
      // A few things need to happen here.
      //   1. We'll log the exception.
      //   2. We'll break the pipe.
      //   3. We'll reject the status promise if it is still pending.
      //
      // We'll do all of this within the ConnectResponseImpl, however, since it
      // maintains the state necessary here.
      response->handleException(kj::mv(ex), kj::mv(connectStream));
    });

    // TODO(bug): There's a challenge with attaching the service.connect promise to the
    // connection stream below in that the client will likely drop the connection as soon
    // as it reads EOF, but the promise representing the service connect() call may still
    // be running and want to do some cleanup after it has sent EOF. That cleanup will be
    // canceled. For regular HTTP calls, DelayedEofInputStream was created to address this
    // exact issue but with connect() being bidirectional it's rather more difficult. We
    // want a delay similar to what DelayedEofInputStream adds but only when both directions
    // have been closed. That currently is not possible until we have an alternative to
    // shutdownWrite() that returns a Promise (e.g. Promise<void> end()). For now, we can
    // live with the current limitation.
    return ConnectRequest {
      kj::mv(paf.promise),
      pipe.ends[1].attach(kj::mv(promise)),
    };
  }

private:
  HttpService& service;

  class DelayedEofInputStream final: public kj::AsyncInputStream {
    // An AsyncInputStream wrapper that, when it reaches EOF, delays the final read until some
    // promise completes.

  public:
    DelayedEofInputStream(kj::Own<kj::AsyncInputStream> inner, kj::Promise<void> completionTask)
        : inner(kj::mv(inner)), completionTask(kj::mv(completionTask)) {}

    kj::Promise<size_t> tryRead(void* buffer, size_t minBytes, size_t maxBytes) override {
      return wrap(minBytes, inner->tryRead(buffer, minBytes, maxBytes));
    }

    kj::Maybe<uint64_t> tryGetLength() override {
      return inner->tryGetLength();
    }

    kj::Promise<uint64_t> pumpTo(kj::AsyncOutputStream& output, uint64_t amount) override {
      return wrap(amount, inner->pumpTo(output, amount));
    }

  private:
    kj::Own<kj::AsyncInputStream> inner;
    kj::Maybe<kj::Promise<void>> completionTask;

    template <typename T>
    kj::Promise<T> wrap(T requested, kj::Promise<T> innerPromise) {
      return innerPromise.then([this,requested](T actual) -> kj::Promise<T> {
        if (actual < requested) {
          // Must have reached EOF.
          KJ_IF_SOME(t, completionTask) {
            // Delay until completion.
            auto result = t.then([actual]() { return actual; });
            completionTask = kj::none;
            return result;
          } else {
            // Must have called tryRead() again after we already signaled EOF. Fine.
            return actual;
          }
        } else {
          return actual;
        }
      }, [this](kj::Exception&& e) -> kj::Promise<T> {
        // The stream threw an exception, but this exception is almost certainly just complaining
        // that the other end of the stream was dropped. In all likelihood, the HttpService
        // request() call itself will throw a much more interesting error -- we'd rather propagate
        // that one, if so.
        KJ_IF_SOME(t, completionTask) {
          auto result = t.then([e = kj::mv(e)]() mutable -> kj::Promise<T> {
            // Looks like the service didn't throw. I guess we should propagate the stream error
            // after all.
            return kj::mv(e);
          });
          completionTask = kj::none;
          return result;
        } else {
          // Must have called tryRead() again after we already signaled EOF or threw. Fine.
          return kj::mv(e);
        }
      });
    }
  };

  class ResponseImpl final: public HttpService::Response, public kj::Refcounted {
  public:
    ResponseImpl(kj::HttpMethod method,
                 kj::Own<kj::PromiseFulfiller<HttpClient::Response>> fulfiller)
        : method(method), fulfiller(kj::mv(fulfiller)) {}

    void setPromise(kj::Promise<void> promise) {
      task = promise.eagerlyEvaluate([this](kj::Exception&& exception) {
        if (fulfiller->isWaiting()) {
          fulfiller->reject(kj::mv(exception));
        } else {
          // We need to cause the response stream's read() to throw this, so we should propagate it.
          kj::throwRecoverableException(kj::mv(exception));
        }
      });
    }

    kj::Own<kj::AsyncOutputStream> send(
        uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
      // The caller of HttpClient is allowed to assume that the statusText and headers remain
      // valid until the body stream is dropped, but the HttpService implementation is allowed to
      // send values that are only valid until send() returns, so we have to copy.
      auto statusTextCopy = kj::str(statusText);
      auto headersCopy = kj::heap(headers.clone());

      if (method == kj::HttpMethod::HEAD || expectedBodySize.orDefault(1) == 0) {
        // We're not expecting any body. We need to delay reporting completion to the client until
        // the server side has actually returned from the service method, otherwise we may
        // prematurely cancel it.

        task = task.then([this,statusCode,statusTextCopy=kj::mv(statusTextCopy),
                          headersCopy=kj::mv(headersCopy),expectedBodySize]() mutable {
          fulfiller->fulfill({
            statusCode, kj::mv(statusTextCopy), kj::mv(headersCopy),
            kj::heap<HeadResponseStream>(expectedBodySize)
          });
        }).eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });
        return kj::heap<kj::NullStream>();
      } else {
        auto pipe = newOneWayPipe(expectedBodySize);

        // Wrap the stream in a wrapper that delays the last read (the one that signals EOF) until
        // the service's request promise has finished.
        auto wrapper = kj::heap<DelayedEofInputStream>(
            kj::mv(pipe.in), task.attach(kj::addRef(*this)));

        fulfiller->fulfill({
          statusCode, kj::mv(statusTextCopy), kj::mv(headersCopy), kj::mv(wrapper)
        });
        return kj::mv(pipe.out);
      }
    }

    kj::Own<WebSocket> acceptWebSocket(const HttpHeaders& headers) override {
      KJ_FAIL_REQUIRE("a WebSocket was not requested");
    }

  private:
    kj::HttpMethod method;
    kj::Own<kj::PromiseFulfiller<HttpClient::Response>> fulfiller;
    kj::Promise<void> task = nullptr;
  };

  class DelayedCloseWebSocket final: public WebSocket {
    // A WebSocket wrapper that, when it reaches Close (in both directions), delays the final close
    // operation until some promise completes.

  public:
    DelayedCloseWebSocket(kj::Own<kj::WebSocket> inner, kj::Promise<void> completionTask)
        : inner(kj::mv(inner)), completionTask(kj::mv(completionTask)) {}

    kj::Promise<void> send(kj::ArrayPtr<const byte> message) override {
      return inner->send(message);
    }
    kj::Promise<void> send(kj::ArrayPtr<const char> message) override {
      return inner->send(message);
    }
    kj::Promise<void> close(uint16_t code, kj::StringPtr reason) override {
      co_await inner->close(code, reason);
      co_await afterSendClosed();
    }
    void disconnect() override {
      inner->disconnect();
    }
    void abort() override {
      // Don't need to worry about completion task in this case -- cancelling it is reasonable.
      inner->abort();
    }
    kj::Promise<void> whenAborted() override {
      return inner->whenAborted();
    }
    kj::Promise<Message> receive(size_t maxSize) override {
      auto message = co_await inner->receive(maxSize);
      if (message.is<WebSocket::Close>()) {
        co_await afterReceiveClosed();
      }
      co_return message;
    }
    kj::Promise<void> pumpTo(WebSocket& other) override {
      co_await inner->pumpTo(other);
      co_await afterReceiveClosed();
    }
    kj::Maybe<kj::Promise<void>> tryPumpFrom(WebSocket& other) override {
      return other.pumpTo(*inner).then([this]() {
        return afterSendClosed();
      });
    }

    uint64_t sentByteCount() override { return inner->sentByteCount(); }
    uint64_t receivedByteCount() override { return inner->receivedByteCount(); }

    kj::Maybe<kj::String> getPreferredExtensions(ExtensionsContext ctx) override {
      return inner->getPreferredExtensions(ctx);
    };

  private:
    kj::Own<kj::WebSocket> inner;
    kj::Maybe<kj::Promise<void>> completionTask;

    bool sentClose = false;
    bool receivedClose = false;

    kj::Promise<void> afterSendClosed() {
      sentClose = true;
      if (receivedClose) {
        KJ_IF_SOME(t, completionTask) {
          auto result = kj::mv(t);
          completionTask = kj::none;
          co_await result;
        }
      }
    }

    kj::Promise<void> afterReceiveClosed() {
      receivedClose = true;
      if (sentClose) {
        KJ_IF_SOME(t, completionTask) {
          auto result = kj::mv(t);
          completionTask = kj::none;
          co_await result;
        }
      }
    }
  };

  class WebSocketResponseImpl final: public HttpService::Response, public kj::Refcounted {
  public:
    WebSocketResponseImpl(kj::Own<kj::PromiseFulfiller<HttpClient::WebSocketResponse>> fulfiller)
        : fulfiller(kj::mv(fulfiller)) {}

    void setPromise(kj::Promise<void> promise) {
      task = promise.eagerlyEvaluate([this](kj::Exception&& exception) {
        if (fulfiller->isWaiting()) {
          fulfiller->reject(kj::mv(exception));
        } else {
          // We need to cause the client-side WebSocket to throw on close, so propagate the
          // exception.
          kj::throwRecoverableException(kj::mv(exception));
        }
      });
    }

    kj::Own<kj::AsyncOutputStream> send(
        uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
      // The caller of HttpClient is allowed to assume that the statusText and headers remain
      // valid until the body stream is dropped, but the HttpService implementation is allowed to
      // send values that are only valid until send() returns, so we have to copy.
      auto statusTextCopy = kj::str(statusText);
      auto headersCopy = kj::heap(headers.clone());

      if (expectedBodySize.orDefault(1) == 0) {
        // We're not expecting any body. We need to delay reporting completion to the client until
        // the server side has actually returned from the service method, otherwise we may
        // prematurely cancel it.

        task = task.then([this,statusCode,statusTextCopy=kj::mv(statusTextCopy),
                          headersCopy=kj::mv(headersCopy),expectedBodySize]() mutable {
          fulfiller->fulfill({
            statusCode, kj::mv(statusTextCopy), kj::mv(headersCopy),
            kj::Own<AsyncInputStream>(kj::heap<HeadResponseStream>(expectedBodySize))
          });
        }).eagerlyEvaluate([](kj::Exception&& e) { KJ_LOG(ERROR, e); });
        return kj::heap<kj::NullStream>();
      } else {
        auto pipe = newOneWayPipe(expectedBodySize);

        // Wrap the stream in a wrapper that delays the last read (the one that signals EOF) until
        // the service's request promise has finished.
        kj::Own<AsyncInputStream> wrapper =
            kj::heap<DelayedEofInputStream>(kj::mv(pipe.in), task.attach(kj::addRef(*this)));

        fulfiller->fulfill({
          statusCode, kj::mv(statusTextCopy), kj::mv(headersCopy), kj::mv(wrapper)
        });
        return kj::mv(pipe.out);
      }
    }

    kj::Own<WebSocket> acceptWebSocket(const HttpHeaders& headers) override {
      // The caller of HttpClient is allowed to assume that the headers remain valid until the body
      // stream is dropped, but the HttpService implementation is allowed to send headers that are
      // only valid until acceptWebSocket() returns, so we have to copy.
      auto headersCopy = kj::heap(headers.clone());

      auto pipe = newWebSocketPipe();

      // Wrap the client-side WebSocket in a wrapper that delays clean close of the WebSocket until
      // the service's request promise has finished.
      kj::Own<WebSocket> wrapper =
          kj::heap<DelayedCloseWebSocket>(kj::mv(pipe.ends[0]), task.attach(kj::addRef(*this)));
      fulfiller->fulfill({
        101, "Switching Protocols", kj::mv(headersCopy), kj::mv(wrapper)
      });
      return kj::mv(pipe.ends[1]);
    }

  private:
    kj::Own<kj::PromiseFulfiller<HttpClient::WebSocketResponse>> fulfiller;
    kj::Promise<void> task = nullptr;
  };

  class ConnectResponseImpl final: public HttpService::ConnectResponse, public kj::Refcounted {
  public:
    ConnectResponseImpl(
        kj::Own<kj::PromiseFulfiller<HttpClient::ConnectRequest::Status>> fulfiller,
        kj::Own<kj::AsyncIoStream> stream)
        : fulfiller(kj::mv(fulfiller)),
          streamAndFulfiller(initStreamsAndFulfiller(kj::mv(stream))) {}

    ~ConnectResponseImpl() noexcept(false) {
      if (fulfiller->isWaiting() || streamAndFulfiller.fulfiller->isWaiting()) {
        auto ex = KJ_EXCEPTION(FAILED,
            "service's connect() implementation never called accept() nor reject()");
        if (fulfiller->isWaiting()) {
          fulfiller->reject(ex.clone());
        }
        if (streamAndFulfiller.fulfiller->isWaiting()) {
          streamAndFulfiller.fulfiller->reject(kj::mv(ex));
        }
      }
    }

    void accept(uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers) override {
      KJ_REQUIRE(statusCode >= 200 && statusCode < 300, "the statusCode must be 2xx for accept");
      respond(statusCode, statusText, headers);
    }

    kj::Own<kj::AsyncOutputStream> reject(
        uint statusCode,
        kj::StringPtr statusText,
        const HttpHeaders& headers,
        kj::Maybe<uint64_t> expectedBodySize = kj::none) override {
      KJ_REQUIRE(statusCode < 200 || statusCode >= 300,
          "the statusCode must not be 2xx for reject.");
      auto pipe = kj::newOneWayPipe();
      respond(statusCode, statusText, headers, kj::mv(pipe.in));
      return kj::mv(pipe.out);
    }

  private:
    struct StreamsAndFulfiller {
      // guarded is the wrapped/guarded stream that wraps a reference to
      // the underlying stream but blocks reads until the connection is accepted
      // or rejected.
      // This will be handed off when getConnectStream() is called.
      // The fulfiller is used to resolve the guard for the second stream. This will
      // be fulfilled or rejected when accept/reject is called.
      kj::Own<kj::AsyncIoStream> guarded;
      kj::Own<kj::PromiseFulfiller<void>> fulfiller;
    };

    kj::Own<kj::PromiseFulfiller<HttpClient::ConnectRequest::Status>> fulfiller;
    StreamsAndFulfiller streamAndFulfiller;
    bool connectStreamDetached = false;

    StreamsAndFulfiller initStreamsAndFulfiller(kj::Own<kj::AsyncIoStream> stream) {
      auto paf = kj::newPromiseAndFulfiller<void>();
      auto guarded = kj::heap<AsyncIoStreamWithGuards>(
          kj::mv(stream),
          kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>(kj::none),
          kj::mv(paf.promise));
      return StreamsAndFulfiller {
        kj::mv(guarded),
        kj::mv(paf.fulfiller)
      };
    }

    void handleException(kj::Exception&& ex, kj::Own<kj::AsyncIoStream> connectStream) {
      // Reject the status promise if it is still pending...
      if (fulfiller->isWaiting()) {
        fulfiller->reject(ex.clone());
      }
      if (streamAndFulfiller.fulfiller->isWaiting()) {
        // If the guard hasn't yet ben released, we can fail the pending reads by
        // rejecting the fulfiller here.
        streamAndFulfiller.fulfiller->reject(kj::mv(ex));
      } else {
        // The guard has already been released at this point.
        // TODO(connect): How to properly propagate the actual exception to the
        // connect stream? Here we "simply" shut it down.
        connectStream->abortRead();
        connectStream->shutdownWrite();
      }
    }

    kj::Own<kj::AsyncIoStream> getConnectStream() {
      KJ_ASSERT(!connectStreamDetached, "the connect stream was already detached");
      connectStreamDetached = true;
      return streamAndFulfiller.guarded.attach(kj::addRef(*this));
    }

    void respond(uint statusCode,
                 kj::StringPtr statusText,
                 const HttpHeaders& headers,
                 kj::Maybe<kj::Own<kj::AsyncInputStream>> errorBody = kj::none) {
      if (errorBody == kj::none) {
        streamAndFulfiller.fulfiller->fulfill();
      } else {
        streamAndFulfiller.fulfiller->reject(
            KJ_EXCEPTION(DISCONNECTED, "the connect request was rejected"));
      }
      fulfiller->fulfill(HttpClient::ConnectRequest::Status(
          statusCode,
          kj::str(statusText),
          kj::heap(headers.clone()),
          kj::mv(errorBody)));
    }

    friend class HttpClientAdapter;
  };

};

}  // namespace

kj::Own<HttpClient> newHttpClient(HttpService& service) {
  return kj::heap<HttpClientAdapter>(service);
}

// =======================================================================================

namespace {

class HttpServiceAdapter final: public HttpService {
public:
  HttpServiceAdapter(HttpClient& client): client(client) {}

  kj::Promise<void> request(
      HttpMethod method, kj::StringPtr url, const HttpHeaders& headers,
      kj::AsyncInputStream& requestBody, Response& response) override {
    if (!headers.isWebSocket()) {
      auto innerReq = client.request(method, url, headers, requestBody.tryGetLength());

      auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
      promises.add(requestBody.pumpTo(*innerReq.body).ignoreResult()
          .attach(kj::mv(innerReq.body)).eagerlyEvaluate(nullptr));

      promises.add(innerReq.response
          .then([&response](HttpClient::Response&& innerResponse) {
        auto out = response.send(
            innerResponse.statusCode, innerResponse.statusText, *innerResponse.headers,
            innerResponse.body->tryGetLength());
        auto promise = innerResponse.body->pumpTo(*out);
        return promise.ignoreResult().attach(kj::mv(out), kj::mv(innerResponse.body));
      }));

      return kj::joinPromisesFailFast(promises.finish());
    } else {
      return client.openWebSocket(url, headers)
          .then([&response](HttpClient::WebSocketResponse&& innerResponse) -> kj::Promise<void> {
        KJ_SWITCH_ONEOF(innerResponse.webSocketOrBody) {
          KJ_CASE_ONEOF(ws, kj::Own<WebSocket>) {
            auto ws2 = response.acceptWebSocket(*innerResponse.headers);
            auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);
            promises.add(ws->pumpTo(*ws2));
            promises.add(ws2->pumpTo(*ws));
            return kj::joinPromisesFailFast(promises.finish()).attach(kj::mv(ws), kj::mv(ws2));
          }
          KJ_CASE_ONEOF(body, kj::Own<kj::AsyncInputStream>) {
            auto out = response.send(
                innerResponse.statusCode, innerResponse.statusText, *innerResponse.headers,
                body->tryGetLength());
            auto promise = body->pumpTo(*out);
            return promise.ignoreResult().attach(kj::mv(out), kj::mv(body));
          }
        }
        KJ_UNREACHABLE;
      });
    }
  }

  kj::Promise<void> connect(kj::StringPtr host,
                            const HttpHeaders& headers,
                            kj::AsyncIoStream& connection,
                            ConnectResponse& response,
                            HttpConnectSettings settings) override {
    KJ_REQUIRE(!headers.isWebSocket(), "WebSocket upgrade headers are not permitted in a connect.");

    auto request = client.connect(host, headers, settings);

    // This operates optimistically. In order to support pipelining, we connect the
    // input and outputs streams immediately, even if we're not yet certain that the
    // tunnel can actually be established.
    auto promises = kj::heapArrayBuilder<kj::Promise<void>>(2);

    // For the inbound pipe (from the clients stream to the passed in stream)
    // We want to guard reads pending the acceptance of the tunnel. If the
    // tunnel is not accepted, the guard will be rejected, causing pending
    // reads to fail.
    auto paf = kj::newPromiseAndFulfiller<kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>>();
    auto io = kj::heap<AsyncIoStreamWithGuards>(
        kj::mv(request.connection),
        kj::mv(paf.promise) /* read guard */,
        kj::READY_NOW /* write guard */);

    // Writing from connection to io is unguarded and allowed immediately.
    promises.add(connection.pumpTo(*io).then([&io=*io](uint64_t size) {
      io.shutdownWrite();
    }));

    promises.add(io->pumpTo(connection).then([&connection](uint64_t size) {
      connection.shutdownWrite();
    }));

    auto pumpPromise = kj::joinPromisesFailFast(promises.finish());

    return request.status.then(
        [&response,&connection,fulfiller=kj::mv(paf.fulfiller),
         pumpPromise=kj::mv(pumpPromise)]
        (HttpClient::ConnectRequest::Status status) mutable -> kj::Promise<void> {
      if (status.statusCode >= 200 && status.statusCode < 300) {
        // Release the read guard!
        fulfiller->fulfill(kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>(kj::none));
        response.accept(status.statusCode, status.statusText, *status.headers);
        return kj::mv(pumpPromise);
      } else {
        // If the connect request is rejected, we want to shutdown the tunnel
        // and pipeline the status.errorBody to the AsyncOutputStream returned by
        // reject if it exists.
        pumpPromise = nullptr;
        connection.shutdownWrite();
        fulfiller->reject(KJ_EXCEPTION(DISCONNECTED, "the connect request was rejected"));
        KJ_IF_SOME(errorBody, status.errorBody) {
          auto out = response.reject(status.statusCode, status.statusText, *status.headers,
              errorBody->tryGetLength());
          return errorBody->pumpTo(*out).then([](uint64_t) -> kj::Promise<void> {
            return kj::READY_NOW;
          }).attach(kj::mv(out), kj::mv(errorBody));
        } else {
          response.reject(status.statusCode, status.statusText, *status.headers, (uint64_t)0);
          return kj::READY_NOW;
        }
      }
    }).attach(kj::mv(io));
  }

private:
  HttpClient& client;
};

}  // namespace

kj::Own<HttpService> newHttpService(HttpClient& client) {
  return kj::heap<HttpServiceAdapter>(client);
}

// =======================================================================================

kj::Promise<void> HttpService::Response::sendError(
    uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers) {
  auto stream = send(statusCode, statusText, headers, statusText.size());
  auto promise = stream->write(statusText.asBytes());
  return promise.attach(kj::mv(stream));
}

kj::Promise<void> HttpService::Response::sendError(
    uint statusCode, kj::StringPtr statusText, const HttpHeaderTable& headerTable) {
  return sendError(statusCode, statusText, HttpHeaders(headerTable));
}

kj::Promise<void> HttpService::connect(
    kj::StringPtr host,
    const HttpHeaders& headers,
    kj::AsyncIoStream& connection,
    ConnectResponse& response,
    kj::HttpConnectSettings settings) {
  KJ_UNIMPLEMENTED("CONNECT is not implemented by this HttpService");
}

class HttpServer::Connection final: private HttpService::Response,
                                    private HttpService::ConnectResponse,
                                    private HttpServerErrorHandler {
public:
  Connection(HttpServer& server, kj::AsyncIoStream& stream,
             SuspendableHttpServiceFactory factory, kj::Maybe<SuspendedRequest> suspendedRequest,
             bool wantCleanDrain)
      : server(server),
        stream(stream),
        factory(kj::mv(factory)),
        httpInput(makeHttpInput(stream, server.requestHeaderTable, kj::mv(suspendedRequest),
            server.settings.maxHeaderSize)),
        httpOutput(stream),
        wantCleanDrain(wantCleanDrain) {
    httpInput.setAllowOtherMethods(server.settings.allowOtherMethods);
    ++server.connectionCount;
  }
  ~Connection() noexcept(false) {
    if (--server.connectionCount == 0) {
      KJ_IF_SOME(f, server.zeroConnectionsFulfiller) {
        f->fulfill();
      }
    }
  }

public:
  // Each iteration of the loop decides if it wants to continue, or break the loop and return.
  enum LoopResult {
    CONTINUE_LOOP,
    BREAK_LOOP_CONN_OK,
    BREAK_LOOP_CONN_ERR,
  };

  kj::Promise<bool> startLoop() {
    auto result = co_await startLoopImpl();
    KJ_ASSERT(result != CONTINUE_LOOP);
    co_return result == BREAK_LOOP_CONN_OK ? true : false;
  }

  kj::Promise<LoopResult> startLoopImpl() {
    return loop().catch_([this](kj::Exception&& e) {
      // Exception; report 5xx.

      KJ_IF_SOME(p, webSocketError) {
        // sendWebSocketError() was called. Finish sending and close the connection. Don't log
        // the exception because it's probably a side-effect of this.
        auto promise = kj::mv(p);
        webSocketError = kj::none;
        return kj::mv(promise);
      }

      KJ_IF_SOME(p, tunnelRejected) {
        // reject() was called to reject a CONNECT request. Finish sending and close the connection.
        // Don't log the exception because it's probably a side-effect of this.
        auto promise = kj::mv(p);
        tunnelRejected = kj::none;
        return kj::mv(promise);
      }

      return sendError(kj::mv(e));
    });
  }

  SuspendedRequest suspend(SuspendableRequest& suspendable) {
    KJ_REQUIRE(httpInput.canSuspend(),
        "suspend() may only be called before the request body is consumed");
    KJ_DEFER(suspended = true);
    auto released = httpInput.releaseBuffer();
    auto headers = httpInput.releaseHeaders();
    return {
      kj::mv(released.buffer),
      released.leftover,
      suspendable.method,
      suspendable.url,
      kj::mv(headers),
    };
  }

private:
  HttpServer& server;
  kj::AsyncIoStream& stream;

  SuspendableHttpServiceFactory factory;
  // Creates a new kj::Own<HttpService> for each request we handle on this connection.

  HttpInputStreamImpl httpInput;
  HttpOutputStream httpOutput;
  kj::Maybe<HttpMethod> currentMethod;
  bool timedOut = false;
  bool closed = false;
  bool upgraded = false;
  bool webSocketOrConnectClosed = false;
  bool closeAfterSend = false;  // True if send() should set Connection: close.
  bool wantCleanDrain = false;
  bool suspended = false;
  kj::Maybe<kj::Promise<LoopResult>> webSocketError;
  kj::Maybe<kj::Promise<LoopResult>> tunnelRejected;
  kj::Maybe<kj::Own<kj::PromiseFulfiller<void>>> tunnelWriteGuard;

  static HttpInputStreamImpl makeHttpInput(
      kj::AsyncIoStream& stream,
      const kj::HttpHeaderTable& table,
      kj::Maybe<SuspendedRequest> suspendedRequest,
      size_t maxHeaderSize) {
    // Constructor helper function to create our HttpInputStreamImpl.

    KJ_IF_SOME(sr, suspendedRequest) {
      return HttpInputStreamImpl(stream,
          sr.buffer.releaseAsChars(),
          sr.leftover.asChars(),
          sr.method,
          sr.url,
          kj::mv(sr.headers),
          maxHeaderSize);
    }
    return HttpInputStreamImpl(stream, table, maxHeaderSize);
  }

  kj::Promise<LoopResult> loop() {
    bool firstRequest = true;

    while (true) {
      if (!firstRequest && server.draining && httpInput.isCleanDrain()) {
        // Don't call awaitNextMessage() in this case because that will initiate a read() which will
        // immediately be canceled, losing data.
        co_return BREAK_LOOP_CONN_OK;
      }

      auto firstByte = httpInput.awaitNextMessage();

      if (!firstRequest) {
        // For requests after the first, require that the first byte arrive before the pipeline
        // timeout, otherwise treat it like the connection was simply closed.
        auto timeoutPromise = server.timer.afterDelay(server.settings.pipelineTimeout);

        if (httpInput.isCleanDrain()) {
          // If we haven't buffered any data, then we can safely drain here, so allow the wait to
          // be canceled by the onDrain promise.
          auto cleanDrainPromise = server.onDrain.whenSignaled()
              .then([this]() -> kj::Promise<void> {
            // This is a little tricky... drain() has been called, BUT we could have read some data
            // into the buffer in the meantime, and we don't want to lose that. If any data has
            // arrived, then we have no choice but to read the rest of the request and respond to
            // it.
            if (!httpInput.isCleanDrain()) {
              return kj::NEVER_DONE;
            }

            // OK... As far as we know, no data has arrived in the buffer. However, unfortunately,
            // we don't *really* know that, because read() is asynchronous. It may have already
            // delivered some bytes, but we just haven't received the notification yet, because it's
            // still queued on the event loop. As a horrible hack, we use evalLast(), so that any
            // such pending notifications get a chance to be delivered.
            // TODO(someday): Does this actually work on Windows, where the notification could also
            //   be queued on the IOCP?
            return kj::evalLast([this]() -> kj::Promise<void> {
              if (httpInput.isCleanDrain()) {
                return kj::READY_NOW;
              } else {
                return kj::NEVER_DONE;
              }
            });
          });
          timeoutPromise = timeoutPromise.exclusiveJoin(kj::mv(cleanDrainPromise));
        }

        firstByte = firstByte.exclusiveJoin(timeoutPromise.then([this]() -> bool {
          timedOut = true;
          return false;
        }));
      }

      auto receivedHeaders = firstByte
          .then([this,firstRequest](bool hasData)
              -> kj::Promise<HttpHeaders::RequestConnectOrProtocolError> {
        if (hasData) {
          auto readHeaders = httpInput.readRequestHeaders();
          if (!firstRequest) {
            // On requests other than the first, the header timeout starts ticking when we receive
            // the first byte of a pipeline response.
            readHeaders = readHeaders.exclusiveJoin(
                server.timer.afterDelay(server.settings.headerTimeout)
                .then([this]() -> HttpHeaders::RequestConnectOrProtocolError {
              timedOut = true;
              return HttpHeaders::ProtocolError {
                408, "Request Timeout",
                "Timed out waiting for next request headers.", nullptr
              };
            }));
          }
          return kj::mv(readHeaders);
        } else {
          // Client closed connection or pipeline timed out with no bytes received. This is not an
          // error, so don't report one.
          this->closed = true;
          return HttpHeaders::RequestConnectOrProtocolError(HttpHeaders::ProtocolError {
            408, "Request Timeout",
            "Client closed connection or connection timeout "
            "while waiting for request headers.", nullptr
          });
        }
      });

      if (firstRequest) {
        // On the first request, the header timeout starts ticking immediately upon request opening.
        // NOTE: Since we assume that the client wouldn't have formed a connection if they did not
        //   intend to send a request, we immediately treat this connection as having an active
        //   request, i.e. we do NOT cancel it if drain() is called.
        auto timeoutPromise = server.timer.afterDelay(server.settings.headerTimeout)
            .then([this]() -> HttpHeaders::RequestConnectOrProtocolError {
          timedOut = true;
          return HttpHeaders::ProtocolError {
            408, "Request Timeout",
            "Timed out waiting for initial request headers.", nullptr
          };
        });
        receivedHeaders = receivedHeaders.exclusiveJoin(kj::mv(timeoutPromise));
      }

      auto requestOrProtocolError = co_await receivedHeaders;
      auto loopResult = co_await onHeaders(kj::mv(requestOrProtocolError));

      switch (loopResult) {
        case BREAK_LOOP_CONN_ERR:
        case BREAK_LOOP_CONN_OK: co_return loopResult;
        case CONTINUE_LOOP: {
          firstRequest = false;
        }
      }
    }
  }

  kj::Promise<LoopResult> onHeaders(HttpHeaders::RequestConnectOrProtocolError&& requestOrProtocolError) {
    if (timedOut) {
      // Client took too long to send anything, so we're going to close the connection. In
      // theory, we should send back an HTTP 408 error -- it is designed exactly for this
      // purpose. Alas, in practice, Google Chrome does not have any special handling for 408
      // errors -- it will assume the error is a response to the next request it tries to send,
      // and will happily serve the error to the user. OTOH, if we simply close the connection,
      // Chrome does the "right thing", apparently. (Though I'm not sure what happens if a
      // request is in-flight when we close... if it's a GET, the browser should retry. But if
      // it's a POST, retrying may be dangerous. This is why 408 exists -- it unambiguously
      // tells the client that it should retry.)
      //
      // Also note that if we ever decide to send 408 again, we might want to send some other
      // error in the case that the server is draining, which also sets timedOut = true; see
      // above.

      co_await httpOutput.flush();
      co_return (server.draining && httpInput.isCleanDrain()) ? BREAK_LOOP_CONN_OK : BREAK_LOOP_CONN_ERR;
    }

    if (closed) {
      // Client closed connection. Close our end too.
      co_await httpOutput.flush();
      co_return BREAK_LOOP_CONN_ERR;
    }

    KJ_SWITCH_ONEOF(requestOrProtocolError) {
      KJ_CASE_ONEOF(request, HttpHeaders::ConnectRequest) {
        co_return co_await onConnect(request);
      }
      KJ_CASE_ONEOF(request, HttpHeaders::Request) {
        co_return co_await onRequest(request);
      }
      KJ_CASE_ONEOF(protocolError, HttpHeaders::ProtocolError) {
        // Bad request.

        auto needClientGrace = protocolError.statusCode == 431;
        if (needClientGrace) {
          // We're going to reply with an error and close the connection.
          // The client might not be able to read the error back. Read some data and wait
          // a bit to give client a chance to finish writing.

          auto dummy = kj::heap<HttpDiscardingEntityWriter>();
          auto lengthGrace = kj::evalNow([&]() {
            return httpInput.discard(*dummy, server.settings.canceledUploadGraceBytes);
          }).catch_([](kj::Exception&& e) -> void { })
            .attach(kj::mv(dummy));
          auto timeGrace = server.timer.afterDelay(server.settings.canceledUploadGracePeriod);
          co_await lengthGrace.exclusiveJoin(kj::mv(timeGrace));
        }

        // sendError() uses Response::send(), which requires that we have a currentMethod, but we
        // never read one. GET seems like the correct choice here.
        currentMethod = HttpMethod::GET;
        co_return co_await sendError(kj::mv(protocolError));
      }
    }

    KJ_UNREACHABLE;
  }

  kj::Promise<LoopResult> onConnect(HttpHeaders::ConnectRequest& request) {
    auto& headers = httpInput.getHeaders();

    currentMethod = HttpMethod::CONNECT;

    // The HTTP specification says that CONNECT requests have no meaningful payload
    // but stops short of saying that CONNECT *cannot* have a payload. Implementations
    // can choose to either accept payloads or reject them. We choose to reject it.
    // Specifically, if there are Content-Length or Transfer-Encoding headers in the
    // request headers, we'll automatically reject the CONNECT request.
    //
    // The key implication here is that any data that immediately follows the headers
    // block of the CONNECT request is considered to be part of the tunnel if it is
    // established.

    if (headers.get(HttpHeaderId::CONTENT_LENGTH) != kj::none) {
      co_return co_await sendError(HttpHeaders::ProtocolError {
        400,
        "Bad Request"_kj,
        "Bad Request"_kj,
        nullptr,
      });
    }
    if (headers.get(HttpHeaderId::TRANSFER_ENCODING) != kj::none) {
      co_return co_await sendError(HttpHeaders::ProtocolError {
        400,
        "Bad Request"_kj,
        "Bad Request"_kj,
        nullptr,
      });
    }

    SuspendableRequest suspendable(*this, HttpMethod::CONNECT, request.authority, headers);
    auto maybeService = factory(suspendable);

    if (suspended) {
      co_return BREAK_LOOP_CONN_ERR;
    }

    auto service = KJ_ASSERT_NONNULL(kj::mv(maybeService),
        "SuspendableHttpServiceFactory did not suspend, but returned kj::none.");
    auto connectStream = getConnectStream();
    co_await service->connect(
        request.authority, headers, *connectStream, *this, {})
        .attach(kj::mv(service), kj::mv(connectStream));


    KJ_IF_SOME(p, tunnelRejected) {
      // reject() was called to reject a CONNECT attempt.
      // Finish sending and close the connection.
      auto promise = kj::mv(p);
      tunnelRejected = kj::none;
      co_return co_await promise;
    }

    if (httpOutput.isBroken()) {
      co_return BREAK_LOOP_CONN_ERR;
    }

    co_await httpOutput.flush();
    co_return BREAK_LOOP_CONN_ERR;
  }

  kj::Promise<LoopResult> onRequest(HttpHeaders::Request& request) {
    auto& headers = httpInput.getHeaders();

    currentMethod = request.method;

    SuspendableRequest suspendable(*this, request.method, request.url, headers);
    auto maybeService = factory(suspendable);

    if (suspended) {
      co_return BREAK_LOOP_CONN_ERR;
    }

    auto service = KJ_ASSERT_NONNULL(kj::mv(maybeService),
        "SuspendableHttpServiceFactory did not suspend, but returned kj::none.");

    // TODO(perf): If the client disconnects, should we cancel the response? Probably, to
    //   prevent permanent deadlock. It's slightly weird in that arguably the client should
    //   be able to shutdown the upstream but still wait on the downstream, but I believe many
    //   other HTTP servers do similar things.

    auto body = httpInput.getEntityBody(
        HttpInputStreamImpl::REQUEST, request.method, 0, headers);

    co_await service->request(
        request.method, request.url, headers, *body, *this).attach(kj::mv(service));
    // Response done. Await next request.

    KJ_IF_SOME(p, webSocketError) {
      // sendWebSocketError() was called. Finish sending and close the connection.
      auto promise = kj::mv(p);
      webSocketError = kj::none;
      co_return co_await promise;
    }

    if (upgraded) {
      // We've upgraded to WebSocket, and by now we should have closed the WebSocket.
      if (!webSocketOrConnectClosed) {
        // This is gonna segfault later so abort now instead.
        KJ_LOG(FATAL, "Accepted WebSocket object must be destroyed before HttpService "
                      "request handler completes.");
        abort();
      }

      // Once we start a WebSocket there's no going back to HTTP.
      co_return BREAK_LOOP_CONN_ERR;
    }

    if (currentMethod != kj::none) {
      co_return co_await sendError();
    }

    if (httpOutput.isBroken()) {
      // We started a response but didn't finish it. But HttpService returns success?
      // Perhaps it decided that it doesn't want to finish this response. We'll have to
      // disconnect here. If the response body is not complete (e.g. Content-Length not
      // reached), the client should notice. We don't want to log an error because this
      // condition might be intentional on the service's part.
      co_return BREAK_LOOP_CONN_ERR;
    }

    co_await httpOutput.flush();

    if (httpInput.canReuse()) {
      // Things look clean. Go ahead and accept the next request.

      if (closeAfterSend) {
        // We sent Connection: close, so drop the connection now.
        co_return BREAK_LOOP_CONN_ERR;
      } else {
        // Note that we don't have to handle server.draining here because we'll take care
        // of it the next time around the loop.
        co_return CONTINUE_LOOP;
      }
    } else {
      // Apparently, the application did not read the request body. Maybe this is a bug,
      // or maybe not: maybe the client tried to upload too much data and the application
      // legitimately wants to cancel the upload without reading all it it.
      //
      // We have a problem, though: We did send a response, and we didn't send
      // `Connection: close`, so the client may expect that it can send another request.
      // Perhaps the client has even finished sending the previous request's body, in
      // which case the moment it finishes receiving the response, it could be completely
      // within its rights to start a new request. If we close the socket now, we might
      // interrupt that new request.
      //
      // Or maybe we did send `Connection: close`, as indicated by `closeAfterSend` being
      // true. Even in that case, we should still try to read and ignore the request,
      // otherwise when we close the connection the client may get a "connection reset"
      // error before they get a chance to actually read the response body that we sent
      // them.
      //
      // There's no way we can get out of this perfectly cleanly. HTTP just isn't good
      // enough at connection management. The best we can do is give the client some grace
      // period and then abort the connection.

      auto dummy = kj::heap<HttpDiscardingEntityWriter>();
      auto lengthGrace = kj::evalNow([&]() {
        return body->pumpTo(*dummy, server.settings.canceledUploadGraceBytes);
      }).catch_([](kj::Exception&& e) -> uint64_t {
        // Reading from the input failed in some way. This may actually be the whole
        // reason we got here in the first place so don't propagate this error, just
        // give up on discarding the input.
        return 0;  // This zero is ignored but `canReuse()` will return false below.
      }).then([this](uint64_t amount) {
        if (httpInput.canReuse()) {
          // Success, we can continue.
          return true;
        } else {
          // Still more data. Give up.
          return false;
        }
      });
      lengthGrace = lengthGrace.attach(kj::mv(dummy), kj::mv(body));

      auto timeGrace = server.timer.afterDelay(server.settings.canceledUploadGracePeriod)
          .then([]() { return false; });

      auto clean = co_await lengthGrace.exclusiveJoin(kj::mv(timeGrace));
      if (clean && !closeAfterSend) {
        // We recovered. Continue loop.
        co_return CONTINUE_LOOP;
      } else {
        // Client still not done, or we sent Connection: close and so want to drop the
        // connection anyway. Return broken.
        co_return BREAK_LOOP_CONN_ERR;
      }
    }
  }

  kj::Own<kj::AsyncOutputStream> send(
      uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize) override {
    auto method = KJ_REQUIRE_NONNULL(currentMethod, "already called send()");
    currentMethod = kj::none;

    kj::String lengthStr;
    kj::StringPtr connectionHeaders[HttpHeaders::CONNECTION_HEADERS_COUNT];

    if (!closeAfterSend) {
      // Check if application wants us to close connections.
      //
      // If the application used listenHttpCleanDrain() to listen, then it expects that after a
      // clean drain, the connection is still open and can receive more requests. Otherwise, after
      // receiving drain(), we will close the connection, so we should send a `Connection: close`
      // header.
      if (server.draining && !wantCleanDrain) {
        closeAfterSend = true;
      } else KJ_IF_SOME(c, server.settings.callbacks) {
        // The application has registered its own callback to decide whether to send
        // `Connection: close`.
        if (c.shouldClose()) {
          closeAfterSend = true;
        }
      }
    }

    if (closeAfterSend) {
      connectionHeaders[HttpHeaders::BuiltinIndices::CONNECTION] = "close";
    }

    bool isHeadRequest = method == HttpMethod::HEAD;

    if (statusCode == 204 || statusCode == 304) {
      // No entity-body.
    } else if (statusCode == 205) {
      // Status code 205 also has no body, but unlike 204 and 304, it must explicitly encode an
      // empty body, e.g. using content-length: 0. I'm guessing this is one of those things,
      // where some early clients expected an explicit body while others assumed an empty body,
      // and so the standard had to choose the common denominator.
      //
      // Spec: https://tools.ietf.org/html/rfc7231#section-6.3.6
      connectionHeaders[HttpHeaders::BuiltinIndices::CONTENT_LENGTH] = "0";
    } else KJ_IF_SOME(s, expectedBodySize) {
      // HACK: We interpret a zero-length expected body length on responses to HEAD requests to
      //   mean "don't set a Content-Length header at all." This provides a way to omit a body
      //   header on HEAD responses with non-null-body status codes. This is a hack that *only*
      //   makes sense for HEAD responses.
      if (!isHeadRequest || s > 0) {
        lengthStr = kj::str(s);
        connectionHeaders[HttpHeaders::BuiltinIndices::CONTENT_LENGTH] = lengthStr;
      }
    } else {
      connectionHeaders[HttpHeaders::BuiltinIndices::TRANSFER_ENCODING] = "chunked";
    }

    // For HEAD requests, if the application specified a Content-Length or Transfer-Encoding
    // header, use that instead of whatever we decided above.
    kj::ArrayPtr<kj::StringPtr> connectionHeadersArray = connectionHeaders;
    if (isHeadRequest) {
      if (headers.get(HttpHeaderId::CONTENT_LENGTH) != kj::none ||
          headers.get(HttpHeaderId::TRANSFER_ENCODING) != kj::none) {
        connectionHeadersArray = connectionHeadersArray
            .first(HttpHeaders::HEAD_RESPONSE_CONNECTION_HEADERS_COUNT);
      }
    }

    httpOutput.writeHeaders(headers.serializeResponse(
        statusCode, statusText, connectionHeadersArray));

    if (isHeadRequest) {
      // Ignore entity-body.
      httpOutput.finishBody();
      return heap<HttpDiscardingEntityWriter>();
    } else if (statusCode == 204 || statusCode == 205 || statusCode == 304) {
      // No entity-body.
      httpOutput.finishBody();
      return heap<HttpNullEntityWriter>();
    } else KJ_IF_SOME(s, expectedBodySize) {
      return heap<HttpFixedLengthEntityWriter>(httpOutput, s);
    } else {
      return heap<HttpChunkedEntityWriter>(httpOutput);
    }
  }

  kj::Own<WebSocket> acceptWebSocket(const HttpHeaders& headers) override {
    auto& requestHeaders = httpInput.getHeaders();
    KJ_REQUIRE(requestHeaders.isWebSocket(),
        "can't call acceptWebSocket() if the request headers didn't have Upgrade: WebSocket");

    auto method = KJ_REQUIRE_NONNULL(currentMethod, "already called send()");
    KJ_REQUIRE(method == HttpMethod::GET, "WebSocket must be initiated with a GET request.");

    if (requestHeaders.get(HttpHeaderId::SEC_WEBSOCKET_VERSION).orDefault(nullptr) != "13") {
      return sendWebSocketError("The requested WebSocket version is not supported.");
    }

    kj::String key;
    KJ_IF_SOME(k, requestHeaders.get(HttpHeaderId::SEC_WEBSOCKET_KEY)) {
      key = kj::str(k);
    } else {
      return sendWebSocketError("Missing Sec-WebSocket-Key");
    }

    kj::Maybe<CompressionParameters> acceptedParameters;
    kj::String agreedParameters;
    auto compressionMode = server.settings.webSocketCompressionMode;
    if (compressionMode == HttpServerSettings::AUTOMATIC_COMPRESSION) {
      // If AUTOMATIC_COMPRESSION is enabled, we ignore the `headers` passed by the application and
      // strictly refer to the `requestHeaders` from the client.
      KJ_IF_SOME(value, requestHeaders.get(HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
        // Perform compression parameter negotiation.
        KJ_IF_SOME(config, _::tryParseExtensionOffers(value)) {
          acceptedParameters = kj::mv(config);
        }
      }
    } else if (compressionMode == HttpServerSettings::MANUAL_COMPRESSION) {
      // If MANUAL_COMPRESSION is enabled, we use the `headers` passed in by the application, and
      // try to find a configuration that respects both the server's preferred configuration,
      // as well as the client's requested configuration.
      KJ_IF_SOME(value, headers.get(HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
        // First, we get the manual configuration using `headers`.
        KJ_IF_SOME(manualConfig, _::tryParseExtensionOffers(value)) {
          KJ_IF_SOME(requestOffers, requestHeaders.get(HttpHeaderId::SEC_WEBSOCKET_EXTENSIONS)) {
            // Next, we to find a configuration that both the client and server can accept.
            acceptedParameters = _::tryParseAllExtensionOffers(requestOffers, manualConfig);
          }
        }
      }
    }

    auto websocketAccept = generateWebSocketAccept(key);

    kj::StringPtr connectionHeaders[HttpHeaders::WEBSOCKET_CONNECTION_HEADERS_COUNT];
    connectionHeaders[HttpHeaders::BuiltinIndices::SEC_WEBSOCKET_ACCEPT] = websocketAccept;
    connectionHeaders[HttpHeaders::BuiltinIndices::UPGRADE] = "websocket";
    connectionHeaders[HttpHeaders::BuiltinIndices::CONNECTION] = "Upgrade";
    KJ_IF_SOME(parameters, acceptedParameters) {
      agreedParameters = _::generateExtensionResponse(parameters);
      connectionHeaders[HttpHeaders::BuiltinIndices::SEC_WEBSOCKET_EXTENSIONS] = agreedParameters;
    }

    // Since we're about to write headers, we should nullify `currentMethod`. This tells
    // `sendError(kj::Exception)` (called from `HttpServer::Connection::startLoop()`) not to expose
    // the `HttpService::Response&` reference to the HttpServer's error `handleApplicationError()`
    // callback. This prevents the error handler from inadvertently trying to send another error on
    // the connection.
    currentMethod = kj::none;

    httpOutput.writeHeaders(headers.serializeResponse(
        101, "Switching Protocols", connectionHeaders));

    upgraded = true;
    // We need to give the WebSocket an Own<AsyncIoStream>, but we only have a reference. This is
    // safe because the application is expected to drop the WebSocket object before returning
    // from the request handler. For some extra safety, we check that webSocketOrConnectClosed has
    // been set true when the handler returns.
    auto deferNoteClosed = kj::defer([this]() { webSocketOrConnectClosed = true; });
    kj::Own<kj::AsyncIoStream> ownStream(&stream, kj::NullDisposer::instance);
    return upgradeToWebSocket(ownStream.attach(kj::mv(deferNoteClosed)),
                              httpInput, httpOutput, kj::none, kj::mv(acceptedParameters),
                             server.settings.webSocketErrorHandler);
  }

  kj::Promise<LoopResult> sendError(HttpHeaders::ProtocolError protocolError) {
    closeAfterSend = true;

    // Client protocol errors always happen on request headers parsing, before we call into the
    // HttpService, meaning no response has been sent and we can provide a Response object.
    auto promise = server.settings.errorHandler.orDefault(*this).handleClientProtocolError(
        kj::mv(protocolError), *this);
    return finishSendingError(kj::mv(promise));
  }

  kj::Promise<LoopResult> sendError(kj::Exception&& exception) {
    closeAfterSend = true;

    // We only provide the Response object if we know we haven't already sent a response.
    auto promise = server.settings.errorHandler.orDefault(*this).handleApplicationError(
        kj::mv(exception), currentMethod.map([this](auto&&) -> Response& { return *this; }));
    return finishSendingError(kj::mv(promise));
  }

  kj::Promise<LoopResult> sendError() {
    closeAfterSend = true;

    // We can provide a Response object, since none has already been sent.
    auto promise = server.settings.errorHandler.orDefault(*this).handleNoResponse(*this);
    return finishSendingError(kj::mv(promise));
  }

  kj::Promise<LoopResult> finishSendingError(kj::Promise<void> promise) {
    co_await promise;
    if (!httpOutput.isBroken()) {
      // Skip flush for broken streams, since it will throw an exception that may be worse than
      // the one we just handled.
      co_await httpOutput.flush().catch_([](kj::Exception&& e) {
        // If the client has disconnected, nobody is left to receive what we were flushing, which
        // may be the very write that failed and brought us here. We're closing the connection
        // anyway, and handleApplicationError() deliberately doesn't report disconnects, so don't
        // report this one as an unhandled exception either.
        if (e.getType() != kj::Exception::Type::DISCONNECTED) {
          kj::throwException(kj::mv(e));
        }
      });
    }
    co_return BREAK_LOOP_CONN_ERR;
  }

  kj::Own<WebSocket> sendWebSocketError(StringPtr errorMessage) {
    // The client committed a protocol error during a WebSocket handshake. We will send an error
    // response back to them, and throw an exception from `acceptWebSocket()` to our app. We'll
    // label this as a DISCONNECTED exception, as if the client had simply closed the connection
    // rather than committing a protocol error. This is intended to let the server know that it
    // wasn't an error on the server's part. (This is a big of a hack...)
    kj::Exception exception = KJ_EXCEPTION(DISCONNECTED,
        "received bad WebSocket handshake", errorMessage);
    webSocketError = sendError(
        HttpHeaders::ProtocolError { 400, "Bad Request", errorMessage, nullptr });
    kj::throwException(kj::mv(exception));
  }

  kj::Own<kj::AsyncIoStream> getConnectStream() {
    // Returns an AsyncIoStream over the internal stream but that waits for a Promise to be
    // resolved to allow writes after either accept or reject are called. Reads are allowed
    // immediately.
    KJ_REQUIRE(tunnelWriteGuard == kj::none, "the tunnel stream was already retrieved");
    auto paf = kj::newPromiseAndFulfiller<void>();
    tunnelWriteGuard = kj::mv(paf.fulfiller);

    kj::Own<kj::AsyncIoStream> ownStream(&stream, kj::NullDisposer::instance);
    auto releasedBuffer = httpInput.releaseBuffer();
    auto deferNoteClosed = kj::defer([this]() { webSocketOrConnectClosed = true; });
    return kj::heap<AsyncIoStreamWithGuards>(
        kj::heap<AsyncIoStreamWithInitialBuffer>(
            kj::mv(ownStream),
            kj::mv(releasedBuffer.buffer),
            releasedBuffer.leftover).attach(kj::mv(deferNoteClosed)),
        kj::Maybe<HttpInputStreamImpl::ReleasedBuffer>(kj::none),
        kj::mv(paf.promise));
  }

  void accept(uint statusCode, kj::StringPtr statusText, const HttpHeaders& headers) override {
    auto method = KJ_REQUIRE_NONNULL(currentMethod, "already called send()");
    currentMethod = kj::none;
    KJ_ASSERT(method == HttpMethod::CONNECT, "only use accept() with CONNECT requests");
    KJ_REQUIRE(statusCode >= 200 && statusCode < 300, "the statusCode must be 2xx for accept");
    tunnelRejected = kj::none;

    auto& fulfiller = KJ_ASSERT_NONNULL(tunnelWriteGuard, "the tunnel stream was not initialized");
    httpOutput.writeHeaders(headers.serializeResponse(statusCode, statusText));
    auto promise = httpOutput.flush().then([&fulfiller]() {
      fulfiller->fulfill();
    }).eagerlyEvaluate(nullptr);
    fulfiller = fulfiller.attach(kj::mv(promise));
  }

  kj::Own<kj::AsyncOutputStream> reject(
      uint statusCode,
      kj::StringPtr statusText,
      const HttpHeaders& headers,
      kj::Maybe<uint64_t> expectedBodySize) override {
    auto method = KJ_REQUIRE_NONNULL(currentMethod, "already called send()");
    KJ_REQUIRE(method == HttpMethod::CONNECT, "Only use reject() with CONNECT requests.");
    KJ_REQUIRE(statusCode < 200 || statusCode >= 300, "the statusCode must not be 2xx for reject.");
    tunnelRejected = Maybe<kj::Promise<LoopResult>>(BREAK_LOOP_CONN_OK);

    auto& fulfiller = KJ_ASSERT_NONNULL(tunnelWriteGuard, "the tunnel stream was not initialized");
    fulfiller->reject(KJ_EXCEPTION(DISCONNECTED, "the tunnel request was rejected"));
    closeAfterSend = true;
    return send(statusCode, statusText, headers, expectedBodySize);
  }
};

HttpServer::HttpServer(kj::Timer& timer, const HttpHeaderTable& requestHeaderTable,
                       HttpService& service, Settings settings)
    : HttpServer(timer, requestHeaderTable,
                 kj::OneOf<HttpService*, HttpServiceFactory>(&service), settings) {}

HttpServer::HttpServer(kj::Timer& timer, const HttpHeaderTable& requestHeaderTable,
                       HttpServiceFactory serviceFactory, Settings settings)
    : HttpServer(timer, requestHeaderTable,
                 kj::OneOf<HttpService*, HttpServiceFactory>(kj::mv(serviceFactory)), settings) {}

HttpServer::HttpServer(kj::Timer& timer, const HttpHeaderTable& requestHeaderTable,
                       kj::OneOf<HttpService*, HttpServiceFactory> service, Settings settings)
    : timer(timer), requestHeaderTable(requestHeaderTable), service(kj::mv(service)),
      settings(settings), tasks(*this) {}

kj::Promise<void> HttpServer::drain() {
  KJ_REQUIRE(!draining, "you can only call drain() once");

  draining = true;
  onDrain.signal();

  if (connectionCount == 0) {
    return kj::READY_NOW;
  } else {
    auto paf = kj::newPromiseAndFulfiller<void>();
    zeroConnectionsFulfiller = kj::mv(paf.fulfiller);
    return kj::mv(paf.promise);
  }
}

kj::Promise<void> HttpServer::listenHttp(kj::ConnectionReceiver& port) {
  return listenLoop(port).exclusiveJoin(onDrain.whenSignaled());
}

kj::Promise<void> HttpServer::listenLoop(kj::ConnectionReceiver& port) {
  for (;;) {
    auto connection = co_await port.accept();
    tasks.add(kj::evalNow([&]() { return listenHttp(kj::mv(connection)); }));
  }
}

kj::Promise<void> HttpServer::listenHttp(kj::Own<kj::AsyncIoStream> connection) {
  auto promise = listenHttpImpl(*connection, false /* wantCleanDrain */).ignoreResult();

  // eagerlyEvaluate() to maintain historical guarantee that this method eagerly closes the
  // connection when done.
  return promise.attach(kj::mv(connection)).eagerlyEvaluate(nullptr);
}

kj::Promise<bool> HttpServer::listenHttpCleanDrain(kj::AsyncIoStream& connection) {
  return listenHttpImpl(connection, true /* wantCleanDrain */);
}

kj::Promise<bool> HttpServer::listenHttpImpl(kj::AsyncIoStream& connection, bool wantCleanDrain) {
  kj::Own<HttpService> srv;

  KJ_SWITCH_ONEOF(service) {
    KJ_CASE_ONEOF(ptr, HttpService*) {
      // Fake Own okay because we can assume the HttpService outlives this HttpServer, and we can
      // assume `this` HttpServer outlives the returned `listenHttpCleanDrain()` promise, which will
      // own the fake Own.
      srv = kj::Own<HttpService>(ptr, kj::NullDisposer::instance);
    }
    KJ_CASE_ONEOF(func, HttpServiceFactory) {
      srv = func(connection);
    }
  }

  KJ_ASSERT(srv.get() != nullptr);

  return listenHttpImpl(connection, [srv = kj::mv(srv)](SuspendableRequest&) mutable {
    // This factory function will be owned by the Connection object, meaning the Connection object
    // will own the HttpService. We also know that the Connection object outlives all
    // service.request() promises (service.request() is called from a Connection member function).
    // The Owns we return from this function are attached to the service.request() promises,
    // meaning this factory function will outlive all Owns we return. So, it's safe to return a fake
    // Own.
    return kj::Own<HttpService>(srv.get(), kj::NullDisposer::instance);
  }, kj::none /* suspendedRequest */, wantCleanDrain);
}

kj::Promise<bool> HttpServer::listenHttpCleanDrain(kj::AsyncIoStream& connection,
    SuspendableHttpServiceFactory factory,
    kj::Maybe<SuspendedRequest> suspendedRequest) {
  // Don't close on drain, because a "clean drain" means we return the connection to the
  // application still-open between requests so that it can continue serving future HTTP requests
  // on it.
  return listenHttpImpl(connection, kj::mv(factory), kj::mv(suspendedRequest),
                        true /* wantCleanDrain */);
}

kj::Promise<bool> HttpServer::listenHttpImpl(kj::AsyncIoStream& connection,
    SuspendableHttpServiceFactory factory,
    kj::Maybe<SuspendedRequest> suspendedRequest,
    bool wantCleanDrain) {
  Connection obj(*this, connection, kj::mv(factory), kj::mv(suspendedRequest), wantCleanDrain);

  // Start reading requests and responding to them, but immediately cancel processing if the client
  // disconnects.
  co_return co_await obj
      .startLoop()
      .exclusiveJoin(connection.whenWriteDisconnected().then([]() {return false;}))
      // Eagerly evaluate so that we drop the connection when the promise resolves, even if the caller
      // doesn't eagerly evaluate.
      .eagerlyEvaluate(nullptr);
}

namespace {
void defaultHandleListenLoopException(kj::Exception&& exception) {
  KJ_LOG(ERROR, "unhandled exception in HTTP server", exception);
}
}  // namespace

void HttpServer::taskFailed(kj::Exception&& exception) {
  KJ_IF_SOME(handler, settings.errorHandler) {
    handler.handleListenLoopException(kj::mv(exception));
  } else {
    defaultHandleListenLoopException(kj::mv(exception));
  }
}

HttpServer::SuspendedRequest::SuspendedRequest(
    kj::Array<byte> bufferParam, kj::ArrayPtr<byte> leftoverParam,
    HttpMethod method,
    kj::StringPtr url, HttpHeaders headers)
    : buffer(kj::mv(bufferParam)),
      leftover(leftoverParam),
      method(method),
      url(url),
      headers(kj::mv(headers)) {
  if (leftover.size() > 0) {
    // We have a `leftover`; make sure it is a slice of `buffer`.
    KJ_ASSERT(leftover.begin() >= buffer.begin() && leftover.begin() <= buffer.end());
    KJ_ASSERT(leftover.end() >= buffer.begin() && leftover.end() <= buffer.end());
  } else {
    // We have no `leftover`, but we still expect it to point into `buffer` somewhere. This is
    // important so that `messageHeaderEnd` is initialized correctly in HttpInputStreamImpl's
    // constructor.
    KJ_ASSERT(leftover.begin() >= buffer.begin() && leftover.begin() <= buffer.end());
  }
}

HttpServer::SuspendedRequest HttpServer::SuspendableRequest::suspend() {
  return connection.suspend(*this);
}

kj::Promise<void> HttpServerErrorHandler::handleClientProtocolError(
    HttpHeaders::ProtocolError protocolError, kj::HttpService::Response& response) {
  // Default error handler implementation.

  HttpHeaderTable headerTable {};
  HttpHeaders headers(headerTable);
  headers.setPtr(HttpHeaderId::CONTENT_TYPE, "text/plain");

  auto errorMessage = kj::str("ERROR: ", protocolError.description);
  auto body = response.send(protocolError.statusCode, protocolError.statusMessage,
                            headers, errorMessage.size());

  return body->write(errorMessage.asBytes()).attach(kj::mv(errorMessage), kj::mv(body));
}

kj::Promise<void> HttpServerErrorHandler::handleApplicationError(
    kj::Exception exception, kj::Maybe<kj::HttpService::Response&> response) {
  // Default error handler implementation.

  if (exception.getType() == kj::Exception::Type::DISCONNECTED) {
    // How do we tell an HTTP client that there was a transient network error, and it should
    // try again immediately? There's no HTTP status code for this (503 is meant for "try
    // again later, not now"). Here's an idea: Don't send any response; just close the
    // connection, so that it looks like the connection between the HTTP client and server
    // was dropped. A good client should treat this exactly the way we want.
    //
    // We also bail here to avoid logging the disconnection, which isn't very interesting.
    return kj::READY_NOW;
  }

  KJ_IF_SOME(r, response) {
    KJ_LOG(INFO, "threw exception while serving HTTP response", exception);

    HttpHeaderTable headerTable {};
    HttpHeaders headers(headerTable);
    headers.setPtr(HttpHeaderId::CONTENT_TYPE, "text/plain");

    kj::String errorMessage;
    kj::Own<AsyncOutputStream> body;

    if (exception.getType() == kj::Exception::Type::OVERLOADED) {
      errorMessage = kj::str(
          "ERROR: The server is temporarily unable to handle your request. Details:\n\n", exception);
      body = r.send(503, "Service Unavailable", headers, errorMessage.size());
    } else if (exception.getType() == kj::Exception::Type::UNIMPLEMENTED) {
      errorMessage = kj::str(
          "ERROR: The server does not implement this operation. Details:\n\n", exception);
      body = r.send(501, "Not Implemented", headers, errorMessage.size());
    } else {
      errorMessage = kj::str(
          "ERROR: The server threw an exception. Details:\n\n", exception);
      body = r.send(500, "Internal Server Error", headers, errorMessage.size());
    }

    return body->write(errorMessage.asBytes()).attach(kj::mv(errorMessage), kj::mv(body));
  }

  KJ_LOG(ERROR, "HttpService threw exception after generating a partial response",
                "too late to report error to client", exception);
  return kj::READY_NOW;
}

void HttpServerErrorHandler::handleListenLoopException(kj::Exception&& exception) {
  defaultHandleListenLoopException(kj::mv(exception));
}

kj::Promise<void> HttpServerErrorHandler::handleNoResponse(kj::HttpService::Response& response) {
  HttpHeaderTable headerTable {};
  HttpHeaders headers(headerTable);
  headers.setPtr(HttpHeaderId::CONTENT_TYPE, "text/plain");

  constexpr auto errorMessage = "ERROR: The HttpService did not generate a response."_kj;
  auto body = response.send(500, "Internal Server Error", headers, errorMessage.size());

  return body->write(errorMessage.asBytes()).attach(kj::mv(body));
}

} // namespace kj
