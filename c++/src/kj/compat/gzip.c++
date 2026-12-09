// Copyright (c) 2017 Cloudflare, Inc. and contributors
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

#if KJ_HAS_ZLIB

#include "gzip.h"
#include <kj/debug.h>

namespace kj {

namespace _ {  // private

constexpr size_t MAX_ZLIB_CHUNK = uInt(kj::maxValue);

GzipOutputContext::GzipOutputContext(kj::Maybe<int> compressionLevel) {
  int initResult;

  KJ_IF_SOME(level, compressionLevel) {
    compressing = true;
    initResult =
      deflateInit2(&ctx, level, Z_DEFLATED,
                   15 + 16,  // windowBits = 15 (maximum) + magic value 16 to ask for gzip.
                   8,        // memLevel = 8 (the default)
                   Z_DEFAULT_STRATEGY);
  } else {
    compressing = false;
    initResult = inflateInit2(&ctx, 15 + 16);
  }

  if (initResult != Z_OK) {
    fail(initResult);
  }
}

GzipOutputContext::~GzipOutputContext() noexcept(false) {
  compressing ? deflateEnd(&ctx) : inflateEnd(&ctx);
}

void GzipOutputContext::setInput(const void* in, size_t size) {
  KJ_REQUIRE(size <= MAX_ZLIB_CHUNK, "gzip write size exceeds zlib's input limit", size);
  ctx.next_in = const_cast<byte*>(reinterpret_cast<const byte*>(in));
  ctx.avail_in = static_cast<uInt>(size);
}

kj::Tuple<bool, kj::ArrayPtr<const byte>> GzipOutputContext::pumpOnce(int flush) {
  ctx.next_out = buffer.begin();
  ctx.avail_out = buffer.size();

  auto result = compressing ? deflate(&ctx, flush) : inflate(&ctx, flush);
  if (result != Z_OK && result != Z_BUF_ERROR && result != Z_STREAM_END) {
    fail(result);
  }

  // - Z_STREAM_END means we have finished the stream successfully.
  // - Z_BUF_ERROR means we didn't have any more input to process
  //   (but still have to make a call to write to potentially flush data).
  return kj::tuple(result == Z_OK, buffer.first(buffer.size() - ctx.avail_out));
}

void GzipOutputContext::fail(int result) {
  auto header = compressing ? "gzip compression failed" : "gzip decompression failed";
  if (ctx.msg == nullptr) {
    KJ_FAIL_REQUIRE(header, result);
  } else {
    KJ_FAIL_REQUIRE(header, ctx.msg);
  }
}

}  // namespace _ (private)

GzipInputStream::GzipInputStream(InputStream& inner)
    : inner(inner) {
  // windowBits = 15 (maximum) + magic value 16 to ask for gzip.
  KJ_ASSERT(inflateInit2(&ctx, 15 + 16) == Z_OK);
}

GzipInputStream::~GzipInputStream() noexcept(false) {
  inflateEnd(&ctx);
}

size_t GzipInputStream::tryRead(ArrayPtr<byte> out, size_t minBytes) {
  if (out == nullptr) return size_t(0);

  return readImpl(out, minBytes, 0);
}

size_t GzipInputStream::readImpl(
    ArrayPtr<byte> out, size_t minBytes, size_t alreadyRead) {
  for (;;) {
    if (ctx.avail_in == 0) {
      size_t amount = inner.tryRead(buffer.asPtr(), 1);
      // Note: This check would reject valid streams with a high compression ratio if zlib were to
      // read in the entire input data, getting more decompressed data than fits in the out buffer
      // and subsequently fill the output buffer and internally store some pending data. It turns
      // out that zlib does not maintain pending output during decompression and this is not
      // possible, but this may be a concern when implementing support for other algorithms as e.g.
      // brotli's reference implementation maintains a decompression output buffer.
      if (amount == 0) {
        if (!atValidEndpoint) {
          KJ_FAIL_REQUIRE("gzip compressed stream ended prematurely");
        }
        return alreadyRead;
      } else {
        ctx.next_in = buffer.begin();
        ctx.avail_in = amount;
      }
    }

    size_t maxBytes = kj::min(out.size(), _::MAX_ZLIB_CHUNK);
    ctx.next_out = out.begin();
    ctx.avail_out = static_cast<uInt>(maxBytes);

    auto inflateResult = inflate(&ctx, Z_NO_FLUSH);
    atValidEndpoint = inflateResult == Z_STREAM_END;
    if (inflateResult == Z_OK || inflateResult == Z_STREAM_END) {
      if (atValidEndpoint && ctx.avail_in > 0) {
        // There's more data available. Assume start of new content.
        KJ_ASSERT(inflateReset(&ctx) == Z_OK);
      }

      size_t n = maxBytes - ctx.avail_out;
      if (n >= minBytes) {
        return n + alreadyRead;
      }

      out = out.slice(n);
      minBytes -= n;
      alreadyRead += n;
    } else {
      if (ctx.msg == nullptr) {
        KJ_FAIL_REQUIRE("gzip decompression failed", inflateResult);
      } else {
        KJ_FAIL_REQUIRE("gzip decompression failed", ctx.msg);
      }
    }
  }
}

// =======================================================================================

GzipOutputStream::GzipOutputStream(OutputStream& inner, int compressionLevel)
    : inner(inner), ctx(compressionLevel) {}

GzipOutputStream::GzipOutputStream(OutputStream& inner, decltype(DECOMPRESS))
    : inner(inner), ctx(kj::none) {}

GzipOutputStream::~GzipOutputStream() noexcept(false) {
  pump(Z_FINISH);
}

void GzipOutputStream::write(ArrayPtr<const byte> data) {
  writeInChunks(data, _::MAX_ZLIB_CHUNK);
}

void GzipOutputStream::writeInChunks(ArrayPtr<const byte> data, size_t maxChunkSize) {
  KJ_ASSERT(maxChunkSize > 0);
  do {
    size_t size = kj::min(data.size(), maxChunkSize);
    ctx.setInput(data.begin(), size);
    pump(Z_NO_FLUSH);
    data = data.slice(size);
  } while (data.size() > 0);
}

void GzipOutputStream::pump(int flush) {
  bool ok;
  do {
    auto result = ctx.pumpOnce(flush);
    ok = get<0>(result);
    auto chunk = get<1>(result);
    if (chunk.size() > 0) {
      inner.write(chunk);
    }
  } while (ok);
}

// =======================================================================================

GzipAsyncInputStream::GzipAsyncInputStream(AsyncInputStream& inner)
    : inner(inner), buffer(kj::heapArray<byte>(_::KJ_GZ_BUF_SIZE)) {
  // windowBits = 15 (maximum) + magic value 16 to ask for gzip.
  KJ_ASSERT(inflateInit2(&ctx, 15 + 16) == Z_OK);
}

GzipAsyncInputStream::~GzipAsyncInputStream() noexcept(false) {
  inflateEnd(&ctx);
}

Promise<size_t> GzipAsyncInputStream::tryRead(void* out, size_t minBytes, size_t maxBytes) {
  if (maxBytes == 0) co_return 0;
  readInProgress = true;
  KJ_DEFER(readInProgress = false);
  co_return co_await readImpl(reinterpret_cast<byte*>(out), minBytes, maxBytes, 0);
}

Maybe<size_t> GzipAsyncInputStream::tryReadSync(ArrayPtr<byte> out, size_t minBytes) {
  if (out.size() == 0) return size_t(0);  // mirrors tryRead()
  KJ_REQUIRE(!readInProgress, "concurrent read operations not allowed");
  if (minBytes > 1) {
    // If decompressing the buffered input were to produce more than zero but fewer than
    // `minBytes` bytes, we would be stuck: we can neither return a short count (which would
    // falsely signal EOF) nor undo the decompression. Since the output size of compressed data
    // cannot be predicted, only accept reads that any nonzero amount of output can satisfy.
    // (Performance-sensitive callers, like pump loops, use minBytes == 1.)
    return kj::none;
  }

  while (ctx.avail_in > 0) {
    // Decompress from already-buffered compressed input, mirroring readImpl().
    size_t maxBytes = kj::min(out.size(), _::MAX_ZLIB_CHUNK);
    ctx.next_out = out.begin();
    ctx.avail_out = static_cast<uInt>(maxBytes);

    auto inflateResult = inflate(&ctx, Z_NO_FLUSH);
    atValidEndpoint = inflateResult == Z_STREAM_END;
    if (inflateResult != Z_OK && inflateResult != Z_STREAM_END) {
      // A synchronous read was possible, but the data is corrupt; throw just like the async path
      // would have.
      if (ctx.msg == nullptr) {
        KJ_FAIL_REQUIRE("gzip decompression failed", inflateResult);
      } else {
        KJ_FAIL_REQUIRE("gzip decompression failed", ctx.msg);
      }
    }

    if (atValidEndpoint && ctx.avail_in > 0) {
      // There's more data available. Assume start of new content.
      KJ_ASSERT(inflateReset(&ctx) == Z_OK);
    }

    size_t n = maxBytes - ctx.avail_out;
    if (n >= minBytes) {
      return n;
    }

    // No output was produced (n == 0, since minBytes <= 1). If buffered input remains (e.g. we
    // just reset at a member boundary), try again; otherwise fall back to the async path.
    //
    // Note that having consumed buffered input without producing output is not an observable
    // side effect: the decompressor retains that data internally, and a subsequent tryRead()
    // will return exactly the same bytes it would have returned anyway.
  }

  return kj::none;
}

Promise<size_t> GzipAsyncInputStream::readImpl(
    byte* out, size_t minBytes, size_t maxBytes, size_t alreadyRead) {
  if (ctx.avail_in == 0) {
    return inner.tryRead(buffer.begin(), 1, buffer.size())
        .then([this,out,minBytes,maxBytes,alreadyRead](size_t amount) -> Promise<size_t> {
      if (amount == 0) {
        if (!atValidEndpoint) {
          return KJ_EXCEPTION(DISCONNECTED, "gzip compressed stream ended prematurely");
        }
        return alreadyRead;
      } else {
        ctx.next_in = buffer.begin();
        ctx.avail_in = amount;
        return readImpl(out, minBytes, maxBytes, alreadyRead);
      }
    });
  }

  size_t zlibMaxBytes = kj::min(maxBytes, _::MAX_ZLIB_CHUNK);
  ctx.next_out = out;
  ctx.avail_out = static_cast<uInt>(zlibMaxBytes);

  auto inflateResult = inflate(&ctx, Z_NO_FLUSH);
  atValidEndpoint = inflateResult == Z_STREAM_END;
  if (inflateResult == Z_OK || inflateResult == Z_STREAM_END) {
    if (atValidEndpoint && ctx.avail_in > 0) {
      // There's more data available. Assume start of new content.
      KJ_ASSERT(inflateReset(&ctx) == Z_OK);
    }

    size_t n = zlibMaxBytes - ctx.avail_out;
    if (n >= minBytes) {
      return n + alreadyRead;
    } else {
      return readImpl(out + n, minBytes - n, maxBytes - n, alreadyRead + n);
    }
  } else {
    if (ctx.msg == nullptr) {
      KJ_FAIL_REQUIRE("gzip decompression failed", inflateResult);
    } else {
      KJ_FAIL_REQUIRE("gzip decompression failed", ctx.msg);
    }
  }
}

// =======================================================================================

GzipAsyncOutputStream::GzipAsyncOutputStream(AsyncOutputStream& inner, int compressionLevel)
    : inner(inner), ctx(compressionLevel) {}

GzipAsyncOutputStream::GzipAsyncOutputStream(AsyncOutputStream& inner, decltype(DECOMPRESS))
    : inner(inner), ctx(kj::none) {}

Promise<void> GzipAsyncOutputStream::write(ArrayPtr<const byte> buffer) {
  return writeInChunks(buffer, _::MAX_ZLIB_CHUNK);
}

Promise<void> GzipAsyncOutputStream::writeInChunks(
    ArrayPtr<const byte> buffer, size_t maxChunkSize) {
  KJ_ASSERT(maxChunkSize > 0);
  size_t size = kj::min(buffer.size(), maxChunkSize);
  ctx.setInput(buffer.begin(), size);
  auto promise = pump(Z_NO_FLUSH);
  if (size == buffer.size()) return promise;
  return promise.then([this, remaining = buffer.slice(size), maxChunkSize]() {
    return writeInChunks(remaining, maxChunkSize);
  });
}

Promise<void> GzipAsyncOutputStream::write(ArrayPtr<const ArrayPtr<const byte>> pieces) {
  for (const auto& piece: pieces) co_await write(piece);
}

kj::Promise<void> GzipAsyncOutputStream::pump(int flush) {
  auto result = ctx.pumpOnce(flush);
  auto ok = get<0>(result);
  auto chunk = get<1>(result);

  if (chunk.size() == 0) {
    if (ok) {
      return pump(flush);
    } else {
      return kj::READY_NOW;
    }
  } else {
    auto promise = inner.write(chunk);
    if (ok) {
      promise = promise.then([this, flush]() { return pump(flush); });
    }
    return promise;
  }
}

}  // namespace kj

#endif  // KJ_HAS_ZLIB
